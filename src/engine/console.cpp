#include "ps2native/engine/console.hpp"
#include "ps2native/elf.hpp"
#include "iop_cdvd.hpp"
#include "engine_audio.hpp"
#include <fstream>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <format>
#include <stdexcept>
#include <algorithm>
#include <bit>
#include <cstring>

namespace ps2native::engine {
namespace { Console* active{}; }
Console& active_console() {
    if (!active) throw std::runtime_error("No active console");
    return *active;
}
Console::Console() : ram(ps2::kRamSize), scratchpad(ps2::kScratchpadSize), iop_ram(2u << 20), iop_bus(*this), iop_core(iop_bus) {
    if (active) throw std::runtime_error("The AOT ABI supports one active console per process");
    active = this;
    cdvd=std::make_unique<IopCdvd>(*this);
    ps2::g_live_tlb_enabled=false;
    ee.vu0.vf[0].w[3]=0x3f800000;vu1_regs.vf[0].w[3]=0x3f800000;
    ee.budget = 100000;
    gs_private[11]=0x551B4000;gs_private[12]=0x7f00;
    graphics_events[2]={294912000u/60u,[this]{graphics_vblank();}};
    ps2::g_live_ram = ram.data();
    ps2::g_live_spr = scratchpad.data();
}
Console::~Console() { audio.reset(); ps2::g_live_tlb_enabled=false; active = nullptr; ps2::g_live_ram = ps2::g_live_spr = nullptr; }
// Expected bytes are derived from the authoritative checks; every FlushCache still compares every word.
void Console::record_code_word(std::uint32_t pc,std::uint32_t word){
    auto [it,inserted]=code_words.try_emplace(pc,word);
    if(!inserted && it->second==word)return;
    it->second=word;code_checks.clear();expected_code.clear();
}
void Console::verify_code_words(){
    if(expected_code.empty() && !code_words.empty()){
        std::vector<CodeCheck> checks;std::vector<std::uint32_t> expected;expected.reserve(code_words.size());
        for(const auto& [pc,word]:code_words){
            if(checks.empty() || std::uint64_t{checks.back().pc}+checks.back().count*4!=pc || (pc>>12)!=(checks.back().pc>>12))
                checks.push_back({pc,expected.size(),0});
            expected.push_back(word);++checks.back().count;
        }
        code_checks.swap(checks);expected_code.swap(expected);
    }
    for(const auto& check:code_checks){
        const auto bytes=check.count*4;
        if constexpr(std::endian::native==std::endian::little){
            if(!ps2::g_live_tlb_enabled || !(check.pc&3)){
                auto physical=check.pc;
                if(ps2::g_live_tlb_enabled)physical=translate(check.pc,bytes,false);
                else if(physical>=0x80000000 && physical<0xc0000000)physical&=0x1fffffff;
                if(physical<ram.size() && bytes<=ram.size()-physical &&
                   std::memcmp(ram.data()+physical,expected_code.data()+check.first,bytes)==0)continue;
            }
        }
        // Device reads, unaligned TLB spans and changed blocks retain the original checks and first failing address.
        for(std::size_t i=0;i<check.count;++i){const auto pc=check.pc+static_cast<std::uint32_t>(i*4);
            if(ps2::ld32(pc)!=expected_code[check.first+i])throw std::runtime_error(std::format("Unsupported modified AOT instruction at 0x{:08X}",pc));
        }
    }
}
void Console::reset_iop() {
    if(audio && (audio->dmaBusy(0) || audio->dmaBusy(1)))throw std::runtime_error("IOP reboot with active SPU2 DMA cancellation is not integrated");
    iop_alarms.clear();iop_alarm_next=1;iop_alarm_active=0;
    iop_pending_irqs=0;iop_irq_cause=0;
    iop_bus_registers.clear();
    iop_vblank_handlers.clear();iop_vblank_jobs.clear();iop_vblank_active.reset();iop_vblank_pending=0;iop_in_vblank=false;
    iop_timers={};for(auto& t:iop_timers)t.base=ticks;iop_modload_callbacks={};iop_sio2_send={};iop_sio2_control=0x3bc;iop_sio2_status=0x1d100;iop_sio2_interrupt=iop_sio2_command=iop_sio2_received=iop_sio2_block_size=0;iop_sio2_dma_due={~0ull,~0ull};iop_sio2_input.clear();iop_sio2_output.clear();iop_module_waiters.clear();
    iop_boot_modules.clear();iop_boot_waiting=0;iop_boot_active=false;
    std::fill(iop_ram.begin(),iop_ram.end(),0);
    iop={}; iop_suspended={}; iop_active=false;
    iop_callback_active=false; iop_suspended_active=false; iop_import_slot=0;
    iop_instructions=0; iop_next_tick=0; iop_first_tick=0; iop_last_tick=0;
    iop_threads.clear(); iop_semas.clear(); iop_events.clear(); iop_mailboxes.clear();
    iop_current=0; iop_next_thread=1; iop_next_object=1; iop_dispatch_depth=0; iop_order=0; iop_reschedule=false;iop_module_returned=false;
    {auto mounted=std::move(cdvd->media);const auto medium=cdvd->medium;const auto* hardware=cdvd->hardware;const auto rtc=cdvd->rtc_epoch;cdvd=std::make_unique<IopCdvd>(*this);cdvd->media=std::move(mounted);cdvd->medium=medium;cdvd->hardware=hardware;cdvd->rtc_epoch=rtc;if(cdvd->media)cdvd->status=0x0a;}
    iop_irq_active=false;
    iop_native_calls.clear();iop_drivers.clear();iop_irqs.clear();iop_irq_lines=0;iop_intr_enabled=true;
    rpc_missing_server.reset();
    rpc_servers.clear();rpc_queues.clear();rpc_calls.clear();
    iop_modules.clear();iop_libraries.clear();iop_allocations.clear();
    iop_heap_top=0x10000; iop_imports.clear();iop_import_versions.clear(); iop_output.clear(); iop_result=0; iop_strtok_next=0;
    const auto main=sif.main_address,receive=sif.ee_receive,msflag=sif.msflag,transfer=sif.transfer_id;
    sif={};sif.main_address=main;sif.ee_receive=receive;sif.msflag=msflag;
    sif.transfer_id=sif.completed_id=transfer;
    dmac_status &= ~(1u<<5);
}
void Console::load(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("Cannot open ELF");
    std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(file), {}};
    const auto elf = parse_ee_elf(bytes);
    audio.reset();audio_sample_due=~0ull;
    std::fill(ram.begin(), ram.end(), 0);
    for (const auto& s : elf.segments) std::copy_n(bytes.data() + s.file_offset, s.file_size, ram.data() + s.vaddr);
    ee = {};
    vu0_memory.fill(0); vu0_code.fill(0);vu1_memory.fill(0);vu1_code.fill(0);
    vu1_regs={};vu1_regs.vf[0].w[3]=0x3f800000;vu={};vu_aot_pairs={};vu_interpreted_pairs={};vu_programs.clear();vu_selected={};vu_vi24=0;
    reset_iop();
    advancing=false;
    threads.clear(); semaphores.clear(); handlers.clear();interrupt_order.clear();in_interrupt=false;
    aot.clear(); aot_modules.clear(); code_words.clear(); code_checks.clear(); expected_code.clear(); dma_registers.clear(); sif_registers.clear();
    dma_registers[0x1000e000]=1; // Standalone ELF kernel environment starts with DMA enabled.
    boot_path.clear();output.clear(); current=1; order=0; ticks=0; stack_base=0; heap_end=0;
    exited=false; exit_code=0; intc_mask=0; intc_status=0; dmac_status=0;
    vif_state={};gif_paths={};gif_scans={};gif_held={};gif_status=0;graphic_dma={};graphics_events.clear();
    graphics_initialized=false;graphics_frames=0;gs_state={};gs_private={};gs_display={};gs_buffers={};gs_finish_pending=gs_finish_queued=0;gs_odd_field=false;
    gs_private[11]=0x551B4000;gs_private[12]=0x7f00;
    graphics_events[2]={294912000u/(gs_options.pal?50u:60u),[this]{graphics_vblank();}};
    std::fill(gs_vram.begin(),gs_vram.end(),0);
    for (auto& timer : timers) timer = {};
    for (auto& entry : tlb) entry = {};
    ps2::g_live_tlb_enabled=false;
    initialize_sif();
    ee.pc = elf.entry;
    ee.cop0[12] = 0x70010C01; // ExecPS2 user Status: COP0-2 usable, EIE, INTC/DMAC lines, IE (as the pinned MIT kernel)
    ee.vu0.vf[0].w[3]=0x3f800000;
    ee.budget = 100000;
    ee.r[29].w[0] = ps2::kRamSize - 4096;
}
// Adapted from Memory::translate_tlb before b2959c8; one console owns mappings and backing bytes.
std::uint32_t Console::translate(std::uint32_t address, std::size_t size, bool write) const {
    if (address>=0x80000000 && address<0xc0000000) return address&0x1fffffff;
    const TlbEntry* match=nullptr;
    bool covered=false;
    for (const auto& entry : tlb) {
        if (!entry.defined) continue;
        const auto mask=(entry.entry_lo0&0x80000000) ? ~0x3fffu : ~(entry.page_mask|0x1fffu);
        const bool global=(entry.entry_lo0&entry.entry_lo1&1)!=0;
        if ((address^entry.entry_hi)&mask) continue;
        covered=true;
        if (!global && (entry.entry_hi&255)!=(ee.cop0[10]&255)) continue;
        if (match) throw std::runtime_error("TLB multiple match exception is not integrated");
        match=&entry;
    }
    if (match) {
        if (match->entry_lo0&0x80000000) {
            if (size>0x4000-(address&0x3fff)) throw std::runtime_error("TLB scratchpad span crosses its end");
            return ps2::kScratchpadBase+(address&0x3fff);
        }
        const auto half=((match->page_mask|0x1fffu)+1)>>1;
        if (size>half-(address&(half-1))) throw std::runtime_error("TLB access crosses a page boundary");
        const auto lo=(address&half) ? match->entry_lo1 : match->entry_lo0;
        if (!(lo&2)) throw std::runtime_error("TLB invalid exception is not integrated");
        if (write && !(lo&4)) throw std::runtime_error("TLB modified exception is not integrated");
        const auto frame=((lo>>6)&0xfffff)<<12;
        return (frame&~(half-1))|(address&(half-1));
    }
    if (covered || (ps2::g_live_tlb_enabled && address>=ps2::kScratchpadBase && address-ps2::kScratchpadBase<ps2::kScratchpadSize))
        throw std::runtime_error("TLB refill exception is not integrated");
    // The standalone ELF HLE environment provides direct RAM/IO and uncached aliases before firmware initializes TLB.
    if ((address>>28)==2 || (address>>28)==3) return address&0xfffffff;
    if (address<0x80000000) return address;
    throw std::runtime_error("TLB refill exception is not integrated");
}
std::uint32_t Console::ee_timer_count(unsigned index) const {
    const auto& t=timers[index];if(!(t.mode&0x80))return t.count;
    if(t.mode&0x3c)throw std::runtime_error("EE gated timer is not integrated");
    const auto divider=(t.mode&3)==3 ? (294912000ull/(gs_options.pal?50:60))*2/(gs_options.pal?625:525) : 2ull<<(4*(t.mode&3));
    const auto elapsed=(t.mode&3)==3 ? now()/divider-t.base/divider : (now()-t.base)/divider;
    return static_cast<std::uint32_t>(t.count+elapsed)&0xffff;
}
void Console::refresh_ee_timer(unsigned index) {
    auto& t=timers[index];t.due=~0ull;if(!(t.mode&0x80))return;
    if(t.mode&0x3c)throw std::runtime_error("EE gated timer is not integrated");
    const auto divider=(t.mode&3)==3 ? (294912000ull/(gs_options.pal?50:60))*2/(gs_options.pal?625:525) : 2ull<<(4*(t.mode&3));
    auto compare=(t.compare-t.count)&0xffffu;if(!compare)compare=0x10000;
    const auto delta=std::min(compare,0x10000u-t.count);
    t.due=(t.mode&3)==3 ? (t.base/divider+delta)*divider : t.base+delta*divider;
}
std::uint64_t Console::now() const { return ticks + static_cast<std::uint64_t>(100000ll - ee.budget); }
std::uint64_t Console::next_event_tick() const {
    std::uint64_t event=std::min(cdvd->due,audio_next_tick());
    for(const auto due:iop_sio2_dma_due)event=std::min(event,due);
    for(const auto& [id,a]:iop_alarms)if(!a.pending)event=std::min(event,std::max(ticks,a.target));
    for(const auto& t:iop_timers)event=std::min(event,t.due);
    for(const auto& t:timers)event=std::min(event,t.due);
    if(iop_work_pending() || iop_boot_active)event=std::min(event,iop_next_tick);
    for(const auto& [id,e]:graphics_events)event=std::min(event,e.first);
    for(const auto& v:vu)if(v.busy)event=std::min(event,v.next_tick);
    return event;
}
void Console::advance_to(std::uint64_t target) {
    if (target<ticks) throw std::runtime_error("Logical clock cannot move backwards");
    if (target>execution_limit) throw std::runtime_error("Console execution limit reached");
    advancing=true;
    try {
        for (;;) {
            const auto event=next_event_tick();
            if(event>target)break;
            if(event<ticks)throw std::runtime_error("Console event moved backwards");
            const bool audio_event=audio_next_tick()==event;
            ticks=event;
            if(audio_event)advance_audio();
            const bool boot_event=iop_boot_active && iop_next_tick==event;
            for(auto& [id,a]:iop_alarms)if(!a.pending && a.target<=event){const bool idle=!iop_work_pending();a.pending=true;if(idle)iop_next_tick=std::max(iop_next_tick,ticks+8);}
            constexpr unsigned timer_irq[]={4,5,6,14,15,16};
            for(unsigned k=0;k<6;++k)if(iop_timers[k].due==event){
                auto& t=iop_timers[k];t.due=~0ull;t.count=0;t.base=ticks;t.mode|=0x800;iop_pending_irqs|=1u<<timer_irq[k];
                if(iop_next_tick<ticks)iop_next_tick=ticks+8;
            }
            if(cdvd->due==event)cdvd->complete();
            for(unsigned n=0;n<2;++n)if(iop_sio2_dma_due[n]==event)complete_sio2_dma(n);
            for(auto it=graphics_events.begin();it!=graphics_events.end();) {
                if(it->second.first!=event){++it;continue;}
                auto action=std::move(it->second.second);it=graphics_events.erase(it);action();
            }
            for(unsigned n=0;n<4;++n)if(timers[n].due==ticks){
                auto& t=timers[n];const auto count=ee_timer_count(n);
                const bool overflow=count<t.count || (!count && t.count==0);
                const bool equal=count==t.compare;
                if(overflow){if((t.mode&0x200) && !(t.mode&0x800))intc_status|=1u<<(9+n);t.mode|=0x800;}
                if(equal){if((t.mode&0x100) && !(t.mode&0x400))intc_status|=1u<<(9+n);t.mode|=0x400;}
                t.count=equal && (t.mode&0x40)?0:count;t.base=ticks;refresh_ee_timer(n);
            }
            if(iop_work_pending() && iop_next_tick==event) {step_iop();iop_next_tick+=8;}
            if(boot_event){if(!iop_work_pending())iop_next_tick=event+8;iop_boot_step();}
            for(unsigned n=0;n<2;++n)if(vu[n].busy && vu[n].next_tick==event)step_vu(n);
        }
        ticks=target;
        if(audio)advance_audio();

    } catch (...) { advancing=false; throw; }
    advancing=false;
}
void Console::account() {
    if (advancing) return;
    const auto target=now();
    ee.budget=100000;
    advance_to(target);
}
void Console::schedule() {
    account();
    reschedule_requested=false;
    auto& old = threads.at(current);
    ee.pc &= ~ps2::kUnwind;
    old.context = ee;
    if (old.state == ThreadState::Running) { old.state = ThreadState::Ready; old.order = ++order; }
    const auto ready=[&] {
        auto best=threads.end();
        for (auto it=threads.begin();it!=threads.end();++it)
            if (it->second.state==ThreadState::Ready && (best==threads.end() ||
                std::pair(it->second.priority,it->second.order)<std::pair(best->second.priority,best->second.order))) best=it;
        return best;
    };
    const auto retired=[&]{return std::all_of(threads.begin(),threads.end(),[](const auto& item){return item.second.state==ThreadState::Dormant;});};
    auto best=ready();
    while (best==threads.end() && !retired() && next_event_tick()!=~0ull) {
        advance_to(std::max(ticks,next_event_tick()));
        service_interrupts();
        best=ready();
    }
    if (best == threads.end() && retired()) {
        // The ELF has retired every runnable thread; the host session may end.
        exited=true; exit_code=0; return;
    }
    if (best == threads.end()) {
        std::string detail="EE scheduler deadlock:";
        for (const auto& [id,t] : threads) detail += std::format(" t{} state={} pc={:08X} wait={}",id,static_cast<int>(t.state),t.context.pc,t.wait);
        throw std::runtime_error(detail);
    }
    current = best->first;
    best->second.state = ThreadState::Running;
    const auto shared_vu0=ee.vu0;
    const auto shared_cop0=std::to_array(ee.cop0);const auto shared_pcr_at=ee.pcr_at;
    const auto shared_pcr=std::to_array(ee.pcr);
    ee = best->second.context;ee.vu0=shared_vu0;
    std::copy(shared_cop0.begin(),shared_cop0.end(),ee.cop0);
    std::copy(shared_pcr.begin(),shared_pcr.end(),ee.pcr);ee.pcr_at=shared_pcr_at;
}
void Console::run() {
    threads.emplace(1, Thread{.state=ThreadState::Running, .entry=ee.pc, .priority=64, .initial_priority=64});
    while (!exited) {
        ee.pc &= ~ps2::kUnwind;
        ps2::dispatch(ee, 0, 0);
        ee.pc &= ~ps2::kUnwind;
        service_interrupts();
        if (!exited && reschedule_requested) schedule();
        else account();
    }
}
}

namespace ps2 {
// EE kernel context frame, as used by the upstream kernel.cpp and PS2SDK startup ABI.
static constexpr std::uint32_t context_reserve = 0x2a0;
std::uint8_t *g_live_ram{}, *g_live_spr{};
bool g_live_tlb_enabled{};
bool g_watch_on{};
std::uint32_t g_watch_base{}, g_watch_end{};
using ps2native::engine::active_console;
[[noreturn]] static void unsupported(const char* what, std::uint32_t at) {
    throw std::runtime_error(std::format("Unsupported {} at 0x{:08X}", what, at));
}
void watch_hit(std::uint32_t a, std::uint32_t, const char*) { unsupported("write watch", a); }
void watch_span(std::uint32_t a, std::uint32_t, const char*) { unsupported("write watch", a); }
void init_watch() {}
static std::uint8_t* mapped_physical(std::uint32_t physical, std::size_t size) {
    auto& c=active_console();
    if (physical < c.ram.size() && size <= c.ram.size()-physical) return c.ram.data()+physical;
    if (physical>=kScratchpadBase && physical-kScratchpadBase<c.scratchpad.size() && size<=c.scratchpad.size()-(physical-kScratchpadBase))
        return c.scratchpad.data()+physical-kScratchpadBase;
    if (physical>=0x11000000 && physical-0x11000000<c.vu0_code.size() && size<=c.vu0_code.size()-(physical-0x11000000))
        return c.vu0_code.data()+physical-0x11000000;
    if (physical>=0x11008000 && physical-0x11008000<c.vu1_code.size() && size<=c.vu1_code.size()-(physical-0x11008000))
        return c.vu1_code.data()+physical-0x11008000;
    if (physical>=0x1100c000 && physical-0x1100c000<c.vu1_memory.size() && size<=c.vu1_memory.size()-(physical-0x1100c000))
        return c.vu1_memory.data()+physical-0x1100c000;
    if (physical>=0x11004000 && physical-0x11004000<c.vu0_memory.size() && size<=c.vu0_memory.size()-(physical-0x11004000))
        return c.vu0_memory.data()+physical-0x11004000;
    if (physical>=0x1c000000 && physical-0x1c000000<0x800000) {
        const auto offset=(physical-0x1c000000)&0x1fffff;
        c.account();
        if (size<=c.iop_ram.size()-offset) return c.iop_ram.data()+offset;
    }
    unsupported("memory/MMIO",physical);
}
static std::uint8_t* mapped(std::uint32_t address, std::size_t size, bool write=false) {
    auto& c=active_console();const auto p=c.translate(address,size,write);
    if(p>=0x11000000 && p<0x11010000) {
        c.account();
        if(write && (p<0x11001000 || (p>=0x11008000 && p<0x1100c000)))c.invalidate_vu(p>=0x11008000);
    }
    return mapped_physical(p,size);
}
#define LOAD(bits, type) type slow_ld##bits(std::uint32_t a) { return load<type>(mapped(a, sizeof(type))); }
std::uint8_t slow_ld8(std::uint32_t a){auto& c=active_console();const auto p=c.translate(a,1,false);if(p>=0x1f402000 && p<0x1f402020){c.account();return c.cdvd->read(p,1);}return load<std::uint8_t>(mapped(a,1));}
LOAD(16, std::uint16_t)
static bool dma_register(std::uint32_t a) {
    constexpr std::uint32_t bases[] = {0x10008000,0x10009000,0x1000a000,0x1000b000,0x1000b400,0x1000c000,0x1000c400,0x1000c800,0x1000d000,0x1000d400};
    for (auto base : bases) if (a >= base && a <= base + 0x80 && !(a & 15)) {
        const auto offset = a - base;
        return offset <= 0x50 || offset == 0x80;
    }
    return a >= 0x1000e000 && a <= 0x1000e060 && !(a & 15);
}
static std::uint32_t read32_physical(std::uint32_t a) {
    auto& s = active_console();
    if(a>=0x11000000 && a<0x11010000)s.account();
    if(a>=0x12000000 && a<0x12002000){s.account();s.initialize_graphics();return static_cast<std::uint32_t>(gs::read_privileged(a&~7u)>>((a&4)*8));}
    if(a>=0x10003800 && a<0x10004000){s.account();return vif::read(a>=0x10003c00,a&0x3ff);}
    if(a>=0x10003000 && a<0x10003100){s.account();return gif::read(a);}
    if(a==0x1000f520)return s.dma_registers[a];
    if (a == 0x1000e010) return s.dmac_status;
    if (a == 0x1000f000) return s.intc_status;
    if (a == 0x1000f010) return s.intc_mask;
    if (dma_register(a)) return s.dma_registers[a];
    if (a >= 0x10000000 && a < 0x10002000 && !(a & 15) && (a & 0x7ff) < 0x40) {
        s.account();auto& t=s.timers[(a>>11)&3];
        switch(a&0x30){case 0:return s.ee_timer_count((a>>11)&3);case 0x10:return t.mode;case 0x20:return t.compare;default:return t.hold;}
    }

    return load<std::uint32_t>(mapped_physical(a, 4));
}
std::uint32_t slow_ld32(std::uint32_t a) { return read32_physical(active_console().translate(a,4,false)); }
std::uint64_t slow_ld64(std::uint32_t a) {
    a=active_console().translate(a,8,false);
    if(a>=0x12000000 && a<0x12002000){auto& c=active_console();c.account();c.initialize_graphics();return gs::read_privileged(a);}

    if ((a >= 0x10000000 && a < 0x10002000) || dma_register(a) || a == 0x1000f000 || a == 0x1000f010) return read32_physical(a);
    if(a>=0x11000000 && a<0x11010000)active_console().account();
    return load<std::uint64_t>(mapped_physical(a,8));
}
#undef LOAD
void slow_ld128(std::uint32_t a, Reg128& v) { std::memcpy(&v, mapped(a, 16), 16); }
#define STORE(bits, type) void slow_st##bits(std::uint32_t a, type v) { store(mapped(a, sizeof(type),true), v); }
void slow_st8(std::uint32_t a,std::uint8_t value){auto& c=active_console();const auto p=c.translate(a,1,true);if(p>=0x1f402000 && p<0x1f402020){c.account();c.cdvd->write(p,value,1);return;}store(mapped(a,1,true),value);}
STORE(16, std::uint16_t)
// Timer register masks follow exoteric33 hw.cpp (MIT), adapted to console-owned state.
static void write32_physical(std::uint32_t a, std::uint32_t v) {
    auto& s = active_console();
    if (a == 0x1000e010) { s.dmac_status &= ~(v & 0xffff); s.dmac_status ^= v & 0xffff0000; return; }
    if (a == 0x1000f000) { s.intc_status &= ~v; return; }
    if (a == 0x1000f010) { s.intc_mask ^= v & 0x7fff; return; }
    if(a>=0x12000000 && a<0x12002000){s.account();s.initialize_graphics();gs::write_privileged32(a,v);return;}
    if(a>=0x10003800 && a<0x10004000){s.account();vif::write(a>=0x10003c00,a&0x3ff,v);return;}
    if(a>=0x10003000 && a<0x10003100){s.account();gif::write(a,v);return;}
    if(a==0x1000f590){s.account();s.dma_registers[0x1000f520]=v;for(unsigned ch:{0u,1u,2u,8u,9u})s.graphics_dma_resume(ch);return;}
    if (dma_register(a)) {
        s.account();
        const std::uint32_t bases[]={0x10008000,0x10009000,0x1000a000,0x1000b000,0x1000b400,0x1000c000,0x1000c400,0x1000c800,0x1000d000,0x1000d400};
        for(unsigned ch=0;ch<10;++ch)if(a==bases[ch] && (v&0x100)) {
            s.dma_registers[a]=v;s.graphics_dma(ch);return;
        }
        if ((a & 0xff) == 0x20 && a < 0x1000e000) v &= 0xffff;
        for(unsigned ch:{8u,9u}) {
            if(a==bases[ch]+0x80)v&=0x3ff0;
            if(a==bases[ch]+0x10)v&=0x7fffffffu;
        }
        s.dma_registers[a] = v;
        if(a==0x1000e000 && (v&1))for(unsigned ch:{0u,1u,2u,8u,9u})s.graphics_dma_resume(ch);
        return;
    }
    if (a >= 0x10000000 && a < 0x10002000 && !(a & 15) && (a & 0x7ff) < 0x40) {
        s.account();auto& t = s.timers[(a >> 11) & 3];
        const auto count = read32_physical(a & ~0x30u);
        t.count = count;
        switch (a & 0x30) {
        case 0: t.count = v & 0xffff; break;
        case 0x10: t.count = count; t.mode = (t.mode & 0xc00 & ~(v & 0xc00)) | (v & 0x3ff); break;
        case 0x20: t.compare = v & 0xffff; break;
        default: t.hold = v & 0xffff; break;
        }
        t.base=s.now();s.refresh_ee_timer((a>>11)&3);
        return;
    }
    store(mapped_physical(a, 4), v);
}
void slow_st32(std::uint32_t a, std::uint32_t v) {
    const auto p=active_console().translate(a,4,true);
    if(p>=0x11000000 && p<0x11010000)store(mapped(a,4,true),v);
    else write32_physical(p,v);
}
void slow_st64(std::uint32_t a, std::uint64_t v) {
    a=active_console().translate(a,8,true);
    if(a>=0x12000000 && a<0x12002000){auto& c=active_console();c.account();c.initialize_graphics();gs::write_privileged(a,v);return;}

    if ((a >= 0x10000000 && a < 0x10002000) || dma_register(a) || a == 0x1000f000 || a == 0x1000f010) { write32_physical(a, static_cast<std::uint32_t>(v)); return; }
    if(a>=0x11000000 && a<0x11010000) {
        active_console().account();
        if(a<0x11001000 || (a>=0x11008000 && a<0x1100c000))active_console().invalidate_vu(a>=0x11008000);
    }
    store(mapped_physical(a,8), v);
}
#undef STORE
void slow_st128(std::uint32_t a, const Reg128& v) {
    auto& c=active_console();const auto p=c.translate(a,16,true);
    if(p==0x10004000 || p==0x10005000){c.account();vif::transfer(p==0x10005000,reinterpret_cast<const std::uint8_t*>(&v),1);return;}
    if(p==0x10006000){c.account();c.initialize_graphics();gif::transfer(3,reinterpret_cast<const std::uint8_t*>(&v),1);return;}
    if(p>=0x12000000 && p<0x12002000){c.account();c.initialize_graphics();gs::write_privileged(p,v.d[0]);return;}
    std::memcpy(mapped(a,16,true), &v, 16);
}
void register_units(const UnitInfo* units, std::uint32_t count) {
    auto& table = active_console().aot;
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto& u = units[i];
        if (!u.function || !u.entries || !u.size || (u.base & 3) || (u.size & 3) || u.base >= kRamSize || u.size > kRamSize - u.base) throw std::runtime_error("Invalid AOT unit");
        for (std::uint32_t offset = 0; offset < u.size; offset += 4)
            if (u.entries[offset / 4] && !table.emplace(u.base + offset, &u).second) throw std::runtime_error("Duplicate AOT entry");
    }
}
static bool module_matches(const ModuleInfo& m) {
    for (std::uint32_t i=0; i<m.check_count; ++i)
        if (ld32(m.fixed_base+m.checks[i*2]) != m.checks[i*2+1]) return false;
    return true;
}
void register_modules(const ModuleInfo* modules, std::uint32_t count) {
    for (std::uint32_t i=0; i<count; ++i) {
        const auto& m=modules[i];
        const auto physical=m.fixed_base & 0x1fffffff;
        if (!m.fixed_base || (m.fixed_base&3) || m.size<4 || (m.size&3) || m.check_count>m.size/4 || physical >= kRamSize || m.size > kRamSize-physical || !m.check_count || !m.checks || !m.units)
            throw std::runtime_error("Invalid fixed AOT module");
        for (std::uint32_t k=0; k<m.check_count; ++k)
            if ((m.checks[k*2]&3) || m.checks[k*2] > m.size-4) throw std::runtime_error("AOT module check outside image");
        for (std::uint32_t k=0; k<m.count; ++k) {
            const auto& u=m.units[k];
            if (!u.function || !u.entries || !u.size || (u.base&3) || (u.size&3) || u.base>=m.size || u.size>m.size-u.base)
                throw std::runtime_error("AOT module unit outside image");
        }
        active_console().aot_modules.push_back(&m);
    }
}
void add_modules(const ModuleInfo* modules, std::uint32_t count) { register_modules(modules,count); }
bool window_module_in_place(std::uint32_t pc) {
    for (const auto* m : active_console().aot_modules)
        if (pc>=m->fixed_base && pc-m->fixed_base<m->size && module_matches(*m)) return true;
    return false;
}
void dispatch(Cpu& c, std::uint32_t, std::uint32_t depth) {
    if (c.pc == 0xfffffff0u) {
        active_console().threads.at(active_console().current).state = ps2native::engine::Console::ThreadState::Dormant;
        active_console().reschedule_requested=true;
        c.pc |= kUnwind;
        return;
    }
    const auto& table = active_console().aot;
    const auto it = table.find(c.pc);
    if (it == table.end()) {
        for (const auto* module : active_console().aot_modules) {
            if (c.pc < module->fixed_base || c.pc-module->fixed_base >= module->size || !module_matches(*module)) continue;
            const auto offset=c.pc-module->fixed_base;
            for (std::uint32_t i=0; i<module->count; ++i) {
                const auto& u=module->units[i];
                if (offset<u.base || offset-u.base>=u.size || !u.entries[(offset-u.base)/4]) continue;
                for (std::uint32_t k=0; k<module->check_count; ++k)
                    active_console().record_code_word(module->fixed_base+module->checks[k*2],module->checks[k*2+1]);
                c.base=module->fixed_base;
                u.function(c,u.entries[(offset-u.base)/4],depth);
                return;
            }
        }
        throw ps2native::engine::MissingAotEntry(c.pc);
    }
    const auto& u = *it->second;
    u.function(c, u.entries[(c.pc - u.base) / 4], depth);
}
void call(Cpu& c, std::uint32_t target, std::uint32_t depth) { c.pc = target; dispatch(c, 0, depth); }
void bad_entry(Cpu& c, std::uint32_t) { unsupported("AOT unit entry", c.pc); }
bool preempt(Cpu& c) {
    active_console().account();
    c.budget = 100000;
    return active_console().interrupt_ready();
}
void syscall(Cpu& c, std::uint32_t pc) {
    auto& s = active_console();
    const auto a0 = c.r[4].w[0], a1 = c.r[5].w[0], a2 = c.r[6].w[0];
    const auto raw = c.r[3].w[0];
    auto n = (raw & 0x80000000) ? 0u - raw : raw;
    if (n == 0x43) n = 0x42;
    if (n == 0x68) n = 0x64;
    if (std::getenv("PS2N_ENGINE_TRACE"))
        std::fprintf(stderr,"[sys] t%u %02X pc=%08X a=%08X %08X %08X\n",s.current,n,pc,a0,a1,a2);
    constexpr auto table_base=ps2native::engine::Console::syscall_table&0x1fffffff;
    constexpr auto table_limit=ps2native::engine::Console::kernel_data_limit;
    const auto handler=n<(table_limit-table_base)/4 ? load<std::uint32_t>(s.ram.data()+table_base+n*4) : 0;
    if (handler) {
        if(handler&3)throw std::runtime_error("Unaligned registered syscall handler");
        const auto resume=c.pc,base=c.base,sa=c.sa;const auto regs=std::to_array(c.r);const auto hi=c.hi,lo=c.lo;
        const auto restore=[&]{std::copy(regs.begin(),regs.end(),c.r);c.hi=hi;c.lo=lo;c.sa=sa;c.pc=resume;c.base=base;};
        c.pc=handler; c.r[31].w[0]=0xffffffe4;
        try {
            do {
                c.pc &= ~kUnwind;
                dispatch(c,0,0);
                if (s.reschedule_requested) throw std::runtime_error("Blocking custom syscall is not supported");
            } while ((c.pc & ~kUnwind) != 0xffffffe4);
        } catch (...) {restore();throw;}
        const auto result=c.r[2];restore();c.r[2]=result;
        return;
    }
    std::int64_t result{};
    switch (n) {
    case 0x02: {
        if((a1!=2 && a1!=3) || a0>1 || a2>1)unsupported("CRT mode",a1);
        s.account();
        for(unsigned k=0;k<4;++k)if((s.timers[k].mode&0x83)==0x83){s.timers[k].count=s.ee_timer_count(k);s.timers[k].base=s.ticks;}
        s.gs_crt_mode=a1;s.gs_options.pal=a1==3;s.initialize_graphics();
        gs::write_privileged(0x20,(a0&1)|((a2&1)<<1));
        for(unsigned k=0;k<4;++k)if((s.timers[k].mode&0x83)==0x83)s.refresh_ee_timer(k);
        const auto period=294912000u/(s.gs_options.pal?50:60);
        s.graphics_events[2]={(s.ticks/period+1)*period,[&s]{s.graphics_vblank();}};
        break;
    }
    case 0x04: s.exited = true; s.exit_code = static_cast<int>(a0); c.pc = 0; break;
    case 0x10: case 0x12: {
        if (a0 >= 15 || !s.aot.contains(a1)) { result = -1; break; }
        std::uint32_t id = 1; while(s.handlers.contains(id)) ++id;
        auto position=s.interrupt_order.end();
        const auto next=static_cast<std::int32_t>(a2);
        if(next==0)position=s.interrupt_order.begin();
        else if(next!=-1) {
            position=std::find(s.interrupt_order.begin(),s.interrupt_order.end(),a2);
            if(position==s.interrupt_order.end()){result=-1;break;}
        }
        s.interrupt_order.insert(position,id);
        s.handlers.emplace(id, ps2native::engine::Console::InterruptHandler{a0 | (n == 0x12 ? 0x100u : 0u),a1,c.r[28].w[0],c.r[7].w[0]});
        result = id; break;
    }
    case 0x11: case 0x13: {
        const auto it=s.handlers.find(a1);
        const auto cause=a0 | (n == 0x13 ? 0x100u : 0u);
        if (it == s.handlers.end() || it->second.cause != cause) { result=-1; break; }
        s.handlers.erase(it);std::erase(s.interrupt_order,a1);result=a1;break;
    }
    case 0x14: case 0x15: {
        if (a0 >= 15) { result = -1; break; }
        const auto mask = 1u << a0;
        result = (s.intc_mask & mask) ? 1 : 0;
        if (n == 0x14) s.intc_mask |= mask; else s.intc_mask &= ~mask;
        break;
    }
    case 0x16: case 0x17: {
        if (a0 >= 10) { result = -1; break; }
        const auto mask = 1u << (a0 + 16);
        result = (s.dmac_status & mask) ? 1 : 0;
        if (n == 0x16) s.dmac_status |= mask; else s.dmac_status &= ~mask;
        break;
    }
    case 0x20: {
        (void)mapped(a0,36);
        const auto entry = ld32(a0 + 4), stack = ld32(a0 + 8), size = ld32(a0 + 12), gp = ld32(a0 + 16), priority = ld32(a0 + 20);
        if (!s.aot.contains(entry) || stack > kRamSize || size > kRamSize - stack || size < context_reserve || priority > 127) { // 0 is the highest valid EE priority
            if (std::getenv("PS2N_ENGINE_TRACE")) std::fprintf(stderr,"[thread] rejected entry=%08X aot=%d stack=%08X size=%08X priority=%u\n",entry,s.aot.contains(entry),stack,size,priority);
            result = -1; break;
        }
        std::uint32_t id = 1; while (id < 256 && s.threads.contains(id)) ++id;
        if (id == 256) { result = -1; break; }
        auto& t = s.threads[id];
        t.entry = entry; t.stack = stack; t.size = size; t.gp = gp; t.priority = t.initial_priority = priority; t.attr = ld32(a0 + 28); t.option = ld32(a0 + 32);
        result = id; break;
    }
    case 0x22: {
        const auto it = s.threads.find(a0);
        if (it == s.threads.end() || it->second.state != ps2native::engine::Console::ThreadState::Dormant) { result = -1; break; }
        auto& t = it->second;
        t.context = {};
        t.context.pc = t.entry; t.context.budget = 100000;
        t.context.vu0.vf[0].w[3]=0x3f800000;
        t.context.r[4].w[0] = a1; t.context.r[28].w[0] = t.gp;
        t.context.r[29].w[0] = (t.stack + t.size - context_reserve) & ~15u;
        t.context.r[31].w[0] = 0xfffffff0u;
        t.state = ps2native::engine::Console::ThreadState::Ready; t.order = ++s.order;
        result = a0; s.reschedule_requested=true; c.pc |= kUnwind; break;
    }
    case 0x23: case 0x24:
        s.threads.at(s.current).state = ps2native::engine::Console::ThreadState::Dormant;
        s.reschedule_requested=true; c.pc |= kUnwind; break;
    // Priority/ready-order contract adapted from the pinned MIT kernel; priority 0 is valid on EE.
    case 0x29: case 0x2a: {
        const auto it=s.threads.find(a0 ? a0 : s.current);
        if(it==s.threads.end() || it->second.state==ps2native::engine::Console::ThreadState::Dormant){result=-1;break;}
        auto& t=it->second;result=t.priority;t.priority=a1&127;
        if(t.state==ps2native::engine::Console::ThreadState::Ready)t.order=++s.order;
        s.reschedule_requested=true;
        if(n==0x29 && !s.in_interrupt)c.pc|=kUnwind;
        break;
    }
    case 0x2b: case 0x2c: {
        const auto priority=a0&127;result=priority;
        const auto current=s.threads.find(s.current);
        if(current==s.threads.end() || current->second.priority!=priority){
            auto first=s.threads.end();
            for(auto it=s.threads.begin();it!=s.threads.end();++it)
                if(it->second.state==ps2native::engine::Console::ThreadState::Ready && it->second.priority==priority && (first==s.threads.end() || it->second.order<first->second.order))first=it;
            if(first!=s.threads.end())first->second.order=++s.order;
        }
        s.reschedule_requested=true;
        if(n==0x2b && !s.in_interrupt)c.pc|=kUnwind;
        break;
    }
    case 0x2f: result = s.current; break;
    case 0x30: case 0x31: {
        const auto it=s.threads.find(a0 ? a0 : s.current);
        if(it==s.threads.end()) { result=a0<256 ? 0 : -1; break; }
        const auto& t=it->second;
        const auto status=t.state==ps2native::engine::Console::ThreadState::Running ? 1u :
            t.state==ps2native::engine::Console::ThreadState::Ready ? 2u :
            t.state==ps2native::engine::Console::ThreadState::Waiting ? 4u : 16u;
        if(a1) {
            auto* out=mapped(a1,48,true);
            const std::uint32_t fields[]={status,t.entry,t.stack,t.size,t.gp,t.initial_priority,
                t.priority,t.attr,t.option,t.wait ? 2u : 0u,t.wait,0};
            std::memcpy(out,fields,sizeof(fields));
        }
        result=status; break;
    }
    case 0x40: {
        (void)mapped(a0,24);
        const auto count = ld32(a0 + 8), maximum = ld32(a0 + 4);
        if (std::getenv("PS2N_ENGINE_TRACE")) std::fprintf(stderr,"[sema] %u %u %u %u %u %u\n",count,maximum,ld32(a0+8),ld32(a0+12),ld32(a0+16),ld32(a0+20));
        if (!maximum || count > maximum || maximum > 0x7fffffff) { result = -1; break; }
        std::uint32_t id = 1; while (id < 256 && s.semaphores.contains(id)) ++id;
        if (id == 256) { result = -1; break; }
        s.semaphores.emplace(id, ps2native::engine::Console::Semaphore{static_cast<int>(count), static_cast<int>(maximum), {},count,ld32(a0+16),ld32(a0+20)});
        result = id; break;
    }
    case 0x41: {
        const auto it=s.semaphores.find(a0);
        if (it == s.semaphores.end()) { result=-1; break; }
        for (auto id : it->second.waiters) {
            auto& t=s.threads.at(id);
            t.wait=0; t.context.r[2].sd[0]=-425;
            t.state=ps2native::engine::Console::ThreadState::Ready; t.order=++s.order;
        }
        s.semaphores.erase(it); result=a0;
        if (!s.in_interrupt) { s.reschedule_requested=true; c.pc |= kUnwind; }
        break;
    }
    case 0x42: case 0x44: case 0x45: {
        const auto it = s.semaphores.find(a0);
        if (it == s.semaphores.end()) { result = -1; break; }
        auto& sema = it->second;
        if (n == 0x42) {
            if (!sema.waiters.empty()) {
                auto& t = s.threads.at(sema.waiters.front());
                sema.waiters.erase(sema.waiters.begin());
                t.context.r[2].sd[0] = a0; t.wait = 0;
                t.state = ps2native::engine::Console::ThreadState::Ready; t.order = ++s.order;
                if (!s.in_interrupt) { s.reschedule_requested=true; c.pc |= kUnwind; }
            } else if (sema.count < sema.maximum) ++sema.count;
            else { result = -420; break; }
        } else if (sema.count) --sema.count;
        else if (n == 0x45) { result = -419; break; }
        else {
            auto& t = s.threads.at(s.current);
            t.state = ps2native::engine::Console::ThreadState::Waiting; t.wait = a0;
            sema.waiters.push_back(s.current); s.reschedule_requested=true; c.pc |= kUnwind;
        }
        result = a0; break;
    }
    case 0x47: case 0x48: {
        const auto it=s.semaphores.find(a0);if(it==s.semaphores.end()){result=-1;break;}
        auto* out=mapped(a1,24,true);const auto& sema=it->second;
        const std::uint32_t fields[]={static_cast<std::uint32_t>(sema.count),static_cast<std::uint32_t>(sema.maximum),sema.initial,static_cast<std::uint32_t>(sema.waiters.size()),sema.attr,sema.option};
        std::memcpy(out,fields,sizeof(fields));result=a0;break;
    }
    case 0x3c: {
        const auto a3=c.r[7].w[0];
        const auto top = a1 == 0xffffffff ? kRamSize - 4096 : a1 + a2;
        if (a2 > top || top > kRamSize || top < context_reserve) throw std::runtime_error("Invalid thread stack");
        if(a3 && !s.boot_path.empty()){
            if(s.boot_path.size()>255)throw std::runtime_error("Boot argument exceeds CRT payload");
            auto* args=mapped(a3,0x144,true);std::memset(args,0,0x144);
            store(args,1u);store(args+4,a3+0x44);std::memcpy(args+0x44,s.boot_path.c_str(),s.boot_path.size()+1);
        }
        s.stack_base = top - a2;
        auto& t=s.threads.at(s.current);
        t.stack=s.stack_base; t.size=a2; t.gp=a0; t.initial_priority=t.priority;
        result = top - context_reserve;
        break;
    }
    case 0x3d: s.heap_end = a1 == 0xffffffff ? s.stack_base : a0 + a1; result = s.heap_end; break;
    case 0x3e: result = s.heap_end; break;
    case 0x4a: s.osd_config=ld32(a0); break;
    case 0x4b: st32(a0,s.osd_config); break;
    case 0x64: // Unified host memory: reject stale translations before completing FlushCache.
        s.verify_code_words();
        break;
    case 0x74:
        {const auto offset=std::int64_t{table_base}+std::int64_t{static_cast<std::int32_t>(a0)}*4;
        if(offset<0 || offset>table_limit-4 || (a0<256 && (a1&3)))throw std::runtime_error("Invalid SetSyscall slot/address");
        const auto address=0x80000000u|static_cast<std::uint32_t>(offset);result=ld32(address);st32(address,a1);break;}
    case 0x79: s.sif_setreg(a0,a1); break;
    case 0x7a: result=s.sif_getreg(a0); break;
    case 0x77: result=s.sif_dma(a0,a1); break;
    case 0x76: result=s.sif.dma_status(a0); break;
    case 0x78:
        s.sif.armed=true; s.dma_registers[0x1000c000]=0x184; s.sif_pump(); break;
    case 0x6b:
        s.sif.armed=false;
        for (const auto base : {0x1000c000u,0x1000c400u}) s.dma_registers[base] &= ~0x100u;
        break;
    case 0x70: case 0x71:
        s.account();s.initialize_graphics();result=static_cast<std::int64_t>(gs::read_privileged(0x1010));
        if(n==0x71)gs::write_privileged(0x1010,c.r[4].d[0]);
        break;
    case 0x7c:
        // No DECI2 debugger transport is attached; socket operations fail without callbacks.
        if(a0<1 || a0>6)unsupported("DECI2 operation",a0);
        result=-1;break;
    case 0x7f: result = kRamSize; break;
    default: throw std::runtime_error(std::format("Unsupported syscall 0x{:02X} at 0x{:08X} args {:08X} {:08X} {:08X}", n, pc, a0, a1, a2));
    }
    c.r[2].sd[0] = result;
    if (s.interrupt_ready()) c.pc |= kUnwind;
}
void stop(Cpu&, std::uint32_t pc, const char* what) { unsupported(what, pc); }
void trap(Cpu&, std::uint32_t pc) { unsupported("trap", pc); }
void breakpoint(Cpu&, std::uint32_t pc) { unsupported("break", pc); }
void probe(Cpu&, std::uint32_t pc) { unsupported("probe", pc); }
void tlbwi(Cpu& c) {
    auto& s=active_console();
    const auto index=c.cop0[0]&63u;
    if (index>=48) unsupported("TLB index",index);
    // Masks and entry layout reused from this repository's pre-migration Memory::tlb_write.
    s.tlb[index]={c.cop0[5]&0x01ffe000u,c.cop0[10]&0xffffe0ffu,c.cop0[2]&0x83ffffffu,c.cop0[3]&0x03ffffffu,true};
    g_live_tlb_enabled=true;
}
void set_interrupts(Cpu& c, bool enabled) { c.cop0[12] = (c.cop0[12] & ~0x10000u) | (enabled ? 0x10000u : 0); }
// Performance counter behavior adapted from exoteric33 a50471a (MIT).
// PCCR (COP0 register 25) holds CTE (bit 31) and, for counter n, the modes EXL, K, S and U (bits 1 to 4, 11 to 14) and
// the event (bits 5 to 9, 15 to 19); everything else reads 0. The counters are not stepped: every access first adds the
// cycles that passed since the last one (now(), the clock of the Count register) to the counters that are running.
// A cycle is also an instruction here, so the events "processor cycle" (1) and "instruction completed" (12, 13) count
// them all; event 16 counts nothing. Other enabled event sources are explicit gaps.
constexpr std::uint32_t kPccrWritable = 0x800FFBFEu;

namespace {

bool perf_running(const Cpu &c, std::uint32_t n) {
    const std::uint32_t pccr = c.cop0[25], status = c.cop0[12], modes = (pccr >> (n * 10)) & 0x1Eu, event = (pccr >> (5 + n * 10)) & 31u;
    if (modes && event!=1 && event!=12 && event!=13 && event!=16)
        unsupported("performance counter event",event);
    // Exception level, else kernel (also at error level), supervisor or user mode.
    const std::uint32_t mode = status & 2u ? 2u : status & 4u ? 4u : 4u << ((status >> 3) & 3u);
    return (modes & mode) && (event == 1 || event == 12 || event == 13);
}

void perf_update(Cpu &c) {
    const std::uint64_t at = active_console().now();
    const std::uint32_t cycles = static_cast<std::uint32_t>(at - c.pcr_at);
    c.pcr_at = at;
    if (!(c.cop0[25] >> 31)) return;
    for (std::uint32_t n = 0; cycles && n < 2; ++n)
        if (perf_running(c, n)) c.pcr[n] += cycles;
}

}

// The low bits of the instruction word: bit 0 picks the counters (mfpc, mtpc) over PCCR (mfps, mtps), bits 5 to 1 are
// the register number, of which only the lowest bit matters for a counter and only 0 for writing PCCR.
std::uint32_t mfperf(Cpu &c, std::uint32_t spec) {
    if (!(spec & 1u)) return c.cop0[25];
    perf_update(c);
    return c.pcr[(spec >> 1) & 1u];
}

void mtperf(Cpu &c, std::uint32_t spec, std::uint32_t value) {
    perf_update(c);
    if (spec & 1u) c.pcr[(spec >> 1) & 1u] = value;
    else if (!(spec >> 1)) c.cop0[25] = value & kPccrWritable;
}

// Register masks adapted from exoteric33 a50471a (MIT); micro execution stays explicit.
std::uint32_t cfc2(Cpu &c, std::uint32_t reg) {
    Vu0Regs &v = c.vu0;
    switch (reg) {
    case 16: return v.status;
    case 17: return v.mac;
    case 18: return v.clip;
    case 19: return 0x2E30u;
    case 20: return v.r;
    case 21: return v.i;
    case 22: return v.q;
    case 24: return active_console().vu_vi24;
    case 26: return v.tpc >> 3;
    case 27: return v.cmsar0;
    case 29: active_console().account();return (active_console().vu[0].busy ? 1u : 0u)|(active_console().vu[1].busy ? 0x100u : 0u);
    case 31: return active_console().vu[1].cmsar;
    default: return 0;
    }
}

void ctc2(Cpu &c, std::uint32_t reg, std::uint32_t value) {
    Vu0Regs &v = c.vu0;
    switch (reg) {
    case 16: v.status = (v.status & 0x3Fu) | (value & 0xFC0u); break;
    case 18: v.clip = value & 0xFFFFFFu; break;
    case 20: v.r = value & 0x7FFFFFu; break;
    case 21: v.i = value; break;
    case 22: v.q = value; break;
    case 24: active_console().vu_vi24 = value & 0x0C0Cu; break;
    case 27: v.cmsar0 = value & 0xFFFFu; break;
    case 28:
        if(value && (active_console().vu[0].busy || active_console().vu[1].busy))unsupported("VU reset/control while running",value);
        break;
    case 31: active_console().vu[1].cmsar=value&0xffff;active_console().start_vu(1,(value&0x7ff)*8);break;
    // MAC (17), the constant in 19, TPC (26) and VPU_STAT (29) are read only; the reserved registers
    // (23, 25, 30) take no value. FBRST currently accepts idle-unit writes only.
    default: break;
    }
}

void vcallms(Cpu&,std::uint32_t address) {active_console().wait_vu(0);active_console().start_vu(0,address);}
bool vu0_busy(Cpu&) {active_console().account();return active_console().vu[0].busy;}
void vu0_wait(Cpu&) {active_console().wait_vu(0);}
std::uint8_t* vu0_data() { return active_console().vu0_memory.data(); }

bool cpcond0(Cpu&) {auto& c=active_console();const auto selected=c.dma_registers[0x1000e020]&0x3ff;return (c.dmac_status&selected)==selected;}
std::uint32_t mfc0(Cpu& c, std::uint32_t reg, std::uint32_t sel) { if (sel) unsupported("COP0 select", reg); return c.cop0[reg]; }
void mtc0(Cpu& c, std::uint32_t reg, std::uint32_t value) { c.cop0[reg] = value; }
// R5900 ERET: ERL/ErrorEPC takes priority; otherwise clear EXL and return to EPC.
std::uint32_t eret(Cpu& c) {
    if(c.cop0[12]&4u){c.cop0[12]&=~4u;return c.cop0[30];}
    c.cop0[12]&=~2u;return c.cop0[14];
}
// FCR aliases and masks from exoteric33 cop.cpp at the pinned MIT revision.
std::uint32_t cfc1(Cpu& c, std::uint32_t reg) { return reg<16 ? 0x2e30u : c.fcr31|0x01000001u; }
void ctc1(Cpu& c, std::uint32_t reg, std::uint32_t v) { if (reg==31) c.fcr31=v&0x0083c078u; }

}
