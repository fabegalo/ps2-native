#include "iop_compat_test_support.h"
#include "emulator/services/iop_module_loader.h"
#include "emulator/iop_emulator.h"
#include "emulator/core/iop_memory.h"
#include "emulator/services/iop_aot_frame.h"
#include "ps2x/iop/iop_aot.h"
#include "emulator/core/iop_kernel.h"
#include "emulator/services/iop_rpc.h"
#include "emulator/imports/iop_imports.h"
#include "emulator/imports/iop_loadcore.h"
#include "emulator/imports/iop_vblank.h"
#include "emulator/imports/iop_intrman.h"
#include "emulator/iop_emulator_const.h"
#include "ps2x/iop/state_io.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>

using namespace iop_test;

static void modload_test() {
    using namespace ps2x::iop::detail;
    const auto client = [](std::string_view path, unsigned ordinal) {
        Irx image;
        constexpr char args[] = "mode=test\0extra=two";
        require(path.size() < 0x80, "MODLOAD path fixture overflow");
        image.words(0, {0x27bdffe0, 0xafbf001c, 0x3c040001, 0x34840300,
            0x24050000u | sizeof(args), 0x3c060001, 0x34c60380,
            0x3c070001, 0x34e70400, 0x0c004025, 0,
            0x8fbf001c, 0x27bd0020, 0x03e00008, 0});
        image.words(0x80, {0x41e00000, 0, 0x101, 0x6c646f6d, 0x0064616f,
            0x03e00008, 0x24000000u | ordinal, 0});
        std::memcpy(image.bytes.data() + 0x400, path.data(), path.size());
        std::memcpy(image.bytes.data() + 0x480, args, sizeof(args));
        image.words(0x400, {0xfeedface});
        return image;
    };
    // Verified MODLOAD 1.1 classification, including its exact separator range.
    for (const auto& [path, expected] : std::initializer_list<std::pair<std::string_view, int>>{
            {"rom0:HDDLOAD", 0}, {"host:module.irx", 0}, {"cdrom0:MODULE;1", 0},
            {"mc0:/module", 1}, {"  MC1:/module", 1}, {"mc:", 1}, {"mc;", 0},
            {"mc", 0}, {"hd0:/module", 1}, {"hdd0:/module", 0},
            {"NET9:/module", 1}, {"Dev:/module", 1}, {"devx:", 0}, {"\tmc0:", 0}, {"", 0}}) {
        Host host;
        IopEmulator iop(host);
        client(path, 15).install(host);
        require(iop.loadModuleBuffer(0x1000, nullptr, 0).startResult == expected,
                "MODLOAD changed original boot-device classification");
    }
    struct ModuleHost : Host {
        unsigned opens = 0;
        uint64_t openHostFile(std::string_view path) override {
            ++opens;
            return path == "rom0:CHILD" ? Host::openHostFile(path) : 0;
        }
    };
    Irx child(0x20000);
    child.words(0, {0x3c030002, 0xac640300, 0x8ca20004, 0,
        0x90420000, 0, 0xac620304, 0x24020001, 0x03e00008, 0});
    for (const auto& [path, start] : std::initializer_list<std::pair<std::string_view, unsigned>>{
            {"rom0:CHILD", 0}, {"rom0:CHILD", 1}, {"rom0:CHILD", 2},
            {"rom0:MISSING", 0}, {"mc0:/CHILD", 0}}) {
        ModuleHost host;
        child.words(0x1c, {0x24020000u | start});
        host.file = child.bytes;
        IopEmulator iop(host);
        client(path, 7).install(host);
        const auto loaded = iop.loadModuleBuffer(0x1000, nullptr, 0);
        uint32_t result = 0;
        require(iop.readMemory(0x10400, &result, sizeof(result)), "Cannot read MODLOAD result");
        if (std::string_view(path) == "rom0:CHILD") {
            uint32_t args[2]{};
            require(loaded.startResult == 2 && result == start && iop.loadedModuleCount() == 2 &&
                    iop.readMemory(0x20300, args, sizeof(args)) && args[0] == 3 && args[1] == 'm',
                    "MODLOAD lost real module ID, start return, arguments or caller context");
        } else {
            require(loaded.startResult == (std::string_view(path).starts_with("mc") ? -201 : -1) &&
                    result == 0xfeedface && iop.loadedModuleCount() == 1 &&
                    host.opens == (std::string_view(path).starts_with("mc") ? 0u : 1u),
                    "MODLOAD acknowledged a missing/illegal module or changed its result buffer");
        }
    }
    ModuleHost host;
    child.words(0, {0x0000000d}); // initializer raises an exception instead of returning
    host.file = child.bytes;
    IopEmulator iop(host);
    client("rom0:CHILD", 7).install(host);
    bool rejected = false;
    try { (void)iop.loadModuleBuffer(0x1000, nullptr, 0); }
    catch (const std::runtime_error&) { rejected = true; }
    require(rejected, "MODLOAD acknowledged an initializer that did not return");
}

static void clock_carry_state_test() {
    using namespace ps2x::iop::detail;
    Host host;
    IopEmulator machine(host);
    machine.runEeCycles(8);
    // Locate the serialized carry by changing only the three fractional bits.
    // The chunk contains variable-length module data, so its offset is not fixed.
    ps2x::state::Writer zero, partial;
    machine.saveState(zero);
    machine.runEeCycles(7);
    machine.saveState(partial);
    auto bytes = partial.data();
    require(bytes.size() == zero.data().size(), "Saving a subcycle changed state size");
    const auto first = std::mismatch(bytes.begin(), bytes.end(), zero.data().begin());
    const auto offset = size_t(first.first - bytes.begin());
    require(offset + sizeof(uint64_t) <= bytes.size() && *first.first == 7 && *first.second == 0,
            "No fractional tick in the IOP clock state");

    const auto load = [&](uint64_t carry) {
        std::memcpy(bytes.data() + offset, &carry, sizeof(carry));
        ps2x::state::Reader reader(bytes.data(), bytes.size());
        machine.loadState(reader);
        require(reader.atEnd(), "Unread IOP state data");
    };
    load(7); // Legacy state: only a fractional tick.
    machine.runEeCycles(1);
    require(machine.cycles() == 2, "Legacy IOP subcycle was lost");
    load(15); // One cycle ahead after running exactly one cycle.
    machine.runEeCycles(1);
    require(machine.cycles() == 1, "IOP advanced before the EE caught up");
    machine.runEeCycles(8);
    require(machine.cycles() == 2, "IOP did not resume once the EE caught up");
    for (const uint64_t carry : {uint64_t(16), UINT64_MAX}) {
        bool rejected = false;
        try { load(carry); }
        catch (const std::runtime_error& e) {
            rejected = std::string_view(e.what()) == "Saved IOP clock lead exceeds elapsed cycles";
        }
        require(rejected, "Impossible saved IOP clock lead accepted");
    }
}

static void interrupt_clock_test() {
    using namespace ps2x::iop::detail;
    Host host;
    IopEmulator iop(host);
    Irx timer;
    // RegisterVblankHandler(0, 16, 0x10100, 0x10400). The handler increments
    // its counter and stays registered. Its first call straddles a slice boundary.
    timer.words(0, {0x03e08021, 0x24040000, 0x24050010, 0x3c060001,
                    0x34c60100, 0x3c070001, 0x34e70400, 0x0c004025, 0, 0x02000008, 0});
    timer.words(0x80, {0x41e00000, 0, 0x101, 0x616c6276, 0x00006b6e, 0x03e00008, 0x24000008, 0, 0});
    timer.words(0x100, {0x8c880000, 0, 0x25080001, 0xac880000, 0x03e00008, 0x24020001});
    timer.words(0x400, {0});
    timer.install(host);
    require(iop.loadModuleBuffer(0x1000, nullptr, 0).startResult == 0, "IOP clock fixture failed");
    const auto counter = [](IopEmulator& machine) {
        uint32_t count = 0;
        require(machine.readMemory(0x10400, &count, sizeof(count)), "Cannot read VBlank count");
        return count;
    };
    iop.runEeCycles((kVblankPeriodCycles - iop.cycles()) * 8);
    require(iop.cycles() == kVblankPeriodCycles && counter(iop) == 0, "Interrupt ran before its boundary");
    iop.runEeCycles(11); // One IOP cycle and three EE subcycles.
    const auto after = iop.cycles();
    require(after > kVblankPeriodCycles + 1 && counter(iop) == 1, "VBlank handler was cut short");

    ps2x::state::Writer saved;
    iop.saveState(saved);
    IopEmulator restored(host);
    ps2x::state::Reader reader(saved.data().data(), saved.data().size());
    restored.loadState(reader);
    for (auto* machine : {&iop, &restored}) {
        machine->runEeCycles(8);
        require(machine->cycles() == after, "Interrupt cycles counted again by the next EE slice");
        machine->runEeCycles((after - kVblankPeriodCycles - 2) * 8 + 4);
        require(machine->cycles() == after, "Partial EE tick advanced the IOP");
        machine->runEeCycles(1);
        require(machine->cycles() == after + 1, "Lost EE subcycles after interrupt");
        machine->runEeCycles((2 * kVblankPeriodCycles + 128 - machine->cycles()) * 8);
        require(machine->cycles() == 2 * kVblankPeriodCycles + 128 && counter(*machine) == 2,
                "Second interrupt missing, duplicated or late");
    }
}

static void vblank_callback_test() {
    using namespace ps2x::iop::detail;
    IopMemory memory;
    IopKernel kernel(memory);
    IopVblank vblank(kernel, memory);
    struct Executor : IopGuestExecutor {
        IopMemory &memory;
        IopVblank &vblank;
        std::vector<uint32_t> calls;
        bool fail = false;
        Executor(IopMemory &m, IopVblank &v) : memory(m), vblank(v) {}
        uint32_t executeGuestFunction(uint32_t address, uint32_t a0, uint32_t a1,
                                     uint32_t a2, uint32_t a3, uint32_t gp) override {
            require(!memory.interruptControl() && a0 == address + 4 && gp == 0x12340000 && !(a1 | a2 | a3),
                    "VBlank callback lost its interrupt context, argument or GP");
            IopCpuState cpu{};
            require(vblank.dispatchImport(8, cpu, 0) && int32_t(cpu.gpr[2]) == -100,
                    "VBlank registration accepted interrupt context");
            vblank.serviceDue(kVblankPeriodCycles * 100, *this);
            if (fail) throw std::runtime_error("callback failure");
            calls.push_back(address);
            return address != 0x1000;
        }
    } executor(memory, vblank);
    const auto change = [&](unsigned ordinal, unsigned phase, uint32_t function, int priority = 16, uint64_t cycle = 0) {
        IopCpuState cpu{};
        cpu.gpr[4] = phase; cpu.gpr[5] = ordinal == 8 ? uint32_t(priority) : function;
        cpu.gpr[6] = function; cpu.gpr[7] = function + 4; cpu.gpr[28] = 0x12340000;
        require(vblank.dispatchImport(ordinal, cpu, cycle), "VBlank import rejected");
        return int32_t(cpu.gpr[2]);
    };
    require(change(8, 0, 0x2000, 32) == 0 && change(8, 0, 0x1000, 16) == 0 &&
            change(8, 0, 0x3000, 32) == 0 && change(8, 1, 0x4000) == 0,
            "VBlank registration failed");
    require(change(8, 0, 0x2000) == -104 && change(9, 1, 0x2000) == -105,
            "VBlank duplicate or wrong-phase release returned success");
    vblank.serviceDue(kVblankEndPhaseCycles - 1, executor);
    require(executor.calls.empty(), "VBlank callback ran before its phase");
    vblank.serviceDue(kVblankEndPhaseCycles, executor);
    require(executor.calls == std::vector<uint32_t>{0x4000}, "VBlank end callback was not delivered");
    memory.setInterruptControl(0);
    vblank.serviceDue(kVblankPeriodCycles, executor);
    require(executor.calls.size() == 1, "VBlank callback ignored suspended interrupts");
    memory.setInterruptControl(1);
    vblank.serviceDue(kVblankPeriodCycles, executor);
    require(executor.calls == std::vector<uint32_t>({0x4000, 0x1000, 0x2000, 0x3000}),
            "VBlank callback priority/order changed");
    require(change(9, 0, 0x1000) == -105, "Zero-return callback was retained");
    const auto enabled = memory.interruptMask();
    memory.setInterruptMask(0);
    vblank.serviceDue(kVblankPeriodCycles * 4, executor);
    require(executor.calls.size() == 4 && vblank.nextEventCycle(999) == 999,
            "VBlank callback ignored I_MASK");
    memory.setInterruptMask(enabled);
    vblank.serviceDue(kVblankPeriodCycles * 4, executor);
    require(executor.calls.size() == 7, "Unmasking lost callbacks or replayed missed fields");
    require(change(9, 0, 0x3000) == 0, "VBlank callback release failed");
    vblank.eraseRange(0x4000, 4);
    executor.fail = true;
    bool failed = false;
    try { vblank.serviceDue(kVblankPeriodCycles * 5, executor); }
    catch (const std::runtime_error&) { failed = true; }
    require(failed && memory.interruptControl(), "Failed VBlank callback left interrupts suspended");
    executor.fail = false;
    vblank.reset();
    const auto count = executor.calls.size();
    vblank.serviceDue(kVblankPeriodCycles * 6, executor);
    require(executor.calls.size() == count && vblank.nextEventCycle(UINT64_MAX) == UINT64_MAX,
            "Reset retained a stale VBlank handler");
    for (unsigned i = 0; i < 14; ++i)
        require(change(8, 0, 0x5000 + 4 * i, 16, kVblankPeriodCycles * 6) == 0, "VBlank slots unavailable after reset");
    require(change(8, 1, 0x6000) == -400, "VBlank handler capacity silently exceeded");
    vblank.reset();
}

static void duplicate_library_test() {
    using namespace ps2x::iop::detail;
    IopMemory memory;
    IopImportRegistry imports(memory);
    IopLoadcore loadcore(memory, imports);
    const auto install = [&](uint32_t address, uint16_t version, uint32_t target, uint16_t ordinal = 6u) {
        require(memory.zeroRam(address, 28u), "Library table destination");
        memory.write32(address, 0x41c00000u);
        memory.write16(address + 8u, version);
        const char name[8] = "tstlib";
        require(memory.writeRam(address + 12u, name, sizeof name), "Library name destination");
        memory.write32(address + 20u, target);
        memory.write32(address + 24u, 0u);
        IopCpuState cpu{}; cpu.gpr[4] = address;
        require(loadcore.dispatchImport(ordinal, cpu), "LOADCORE registration dispatch");
        return static_cast<int32_t>(cpu.gpr[2]);
    };
    require(install(0x1000, 0x0101, 0x20000) == 0, "Initial library registration failed");
    require(install(0x1100, 0x0101, 0x30000) == -212 &&
            imports.resolve("tstlib", 0, 0x0101) == 0x20000,
            "Duplicate library replaced a resident instance");
    require(install(0x1200, 0x0100, 0x40000) == -212, "Older library minor was accepted");
    require(install(0x1300, 0x0102, 0x50000) == 0 &&
            imports.resolve("tstlib", 0, 0x0101) == 0x50000, "Newer library minor did not supersede exports");
    require(install(0x1400, 0x0201, 0x60000) == 0 &&
            imports.resolve("tstlib", 0, 0x0201) == 0x60000, "Library majors were not isolated");
    require(install(0x1500, 0x0102, 0x70000, 10) == 0, "Non-auto-link registration was rejected");
    IopCpuState invalid{}; invalid.gpr[4] = 0x1800;
    require(loadcore.dispatchImport(6, invalid) && static_cast<int32_t>(invalid.gpr[2]) == -214,
            "Malformed library returned the wrong error");
}

struct WireHost : Host {
    std::vector<std::array<uint32_t,16>> commands;
    bool receiveReady = true;
    bool sendSifCommand(uint32_t command, const void* packet, size_t size) override {
        if (!receiveReady) return false;
        require(command == 0x80000008u && size == 64u, "Unexpected native RPC response framing");
        commands.emplace_back();
        std::memcpy(commands.back().data(), packet, size);
        return true;
    }
};

static void duplicate_rpc_test() {
    using namespace ps2x::iop::detail;
    WireHost host;
    IopMemory memory;
    IopKernel kernel(memory);
    kernel.reset();
    IopRpcBridge rpc(host, memory, kernel);
    rpc.reset();
    require(memory.zeroRam(0x1000, 0x6000), "RPC fixture memory");
    struct Executor : IopGuestExecutor {
        IopMemory& memory;
        explicit Executor(IopMemory& m) : memory(m) {}
        uint32_t executeGuestFunction(uint32_t address, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override {
            memory.write32(0x6000, address); return 0x6000;
        }
    } executor(memory);
    const auto queue = [&](uint32_t address) {
        IopCpuState cpu{}; cpu.gpr[4]=address; cpu.gpr[5]=1;
        require(rpc.dispatchSifCmdImport(19, cpu), "RPC queue creation");
    };
    const auto server = [&](uint32_t data, uint32_t q, uint32_t function) {
        IopCpuState cpu{}; cpu.gpr[4]=data; cpu.gpr[5]=0xa11ce055;
        cpu.gpr[6]=function; cpu.gpr[7]=data+0x80; cpu.gpr[29]=0x1000;
        memory.write32(0x1018, q);
        require(rpc.dispatchSifCmdImport(17, cpu), "RPC registration");
    };
    const auto call = [&](uint32_t expected) {
        RpcRequest request{}; request.sid=0xa11ce055; request.receive={0x800,4};
        require(rpc.handleRpc(request, executor).handled && host.word(0x800)==expected,
                "Duplicate RPC SID replaced the first server in queue order");
    };
    const uint32_t mailbox = rpc.readSifRegister(2);
    const auto packet = [&](std::array<uint32_t,16> words, uint32_t bytes) {
        words[0] = bytes;
        require(memory.writeRam(mailbox, words.data(), bytes), "RPC mailbox write");
        SifTransfer transfer{}; transfer.kind=SifTransferKind::SetDma;
        transfer.phase=SifTransferPhase::AfterCopy; transfer.destinationAddress=mailbox; transfer.size=bytes;
        rpc.onSifTransfer(transfer); rpc.flushSifCommands();
    };
    std::array<uint32_t,16> init{}; init[2]=0x80000002; init[4]=0x900;
    packet(init,20);
    const auto bind = [&](uint32_t expected) {
        std::array<uint32_t,16> words{}; words[2]=0x80000009;
        words[5]=0xa00; words[7]=0xb00; words[8]=0xa11ce055;
        require(host.writeGuest(0xa00, words.data(), sizeof words), "RPC bind original packet");
        const auto before=host.commands.size(); packet(words,sizeof words);
        require(host.commands.size()==before+1 && host.commands.back()[9]==expected &&
                host.commands.back()[10]==expected+0x80,
                "Native bind selected a different duplicate RPC endpoint");
    };
    queue(0x2000); queue(0x2100);
    server(0x4000, 0x2000, 0x10000);
    server(0x4100, 0x2100, 0x20000);
    call(0x10000); bind(0x4000);
    require(rpc.serverCount()==2, "Duplicate RPC endpoint was discarded");
    IopCpuState remove{}; remove.gpr[4]=0x4000;
    require(rpc.dispatchSifCmdImport(24, remove), "RPC removal");
    call(0x20000); bind(0x4100);
    // A later registration on the older queue precedes the newer queue.
    server(0x4200, 0x2000, 0x30000);
    call(0x30000); bind(0x4200);
    rpc.removeServersInRange(0x30000, 4);
    call(0x20000); bind(0x4100);
    rpc.reset();
    require(!rpc.hasServer(0xa11ce055) && rpc.serverCount()==0, "RPC reset retained an endpoint");
}

// Small offline-compiled fixture; no runtime instruction decoder is used after reboot.
template <uint32_t Word>
static bool boot_instruction(ps2x::iop::detail::IopCpuState& cpu,
                             ps2x::iop::detail::IopMemory& memory, uint32_t) {
    ps2x::iop::detail::IopAotFrame f(cpu, memory);
    constexpr unsigned op = Word >> 26, rs = Word >> 21 & 31, rt = Word >> 16 & 31;
    constexpr int32_t imm = int16_t(Word);
    if constexpr (Word == 0) {}
    else if constexpr (op == 9) f.write(rt, cpu.gpr[rs] + uint32_t(imm));
    else if constexpr (op == 15) f.write(rt, (Word & 0xffff) << 16);
    else if constexpr (op == 13) f.write(rt, cpu.gpr[rs] | (Word & 0xffff));
    else if constexpr (op == 43) f.store32(rt, cpu.gpr[rs] + uint32_t(imm));
    else if constexpr (op == 35) f.load32(rt, cpu.gpr[rs] + uint32_t(imm));
    else if constexpr (op == 3) { f.write(31, cpu.pc + 8); f.jump((Word & 0x3ffffff) << 2); }
    else if constexpr (op == 0 && (Word & 63) == 8) f.jump(cpu.gpr[rs]);
    else if constexpr (op == 0 && (Word & 63) == 0) f.write(Word >> 11 & 31, cpu.gpr[rt] << (Word >> 6 & 31));
    else static_assert(Word == 0, "Fixture needs another offline-compiled instruction");
    return f.finish();
}

template <uint32_t... Words>
static void boot_code(Irx& image, IopAotModule& module, uint32_t offset) {
    image.words(offset, {Words...});
    ((module.entries.push_back({offset, boot_instruction<Words>, Words}), offset += 4), ...);
}

static void user_command_test() {
    using namespace ps2x::iop::detail;
    std::array<uint8_t,116> image{};
    std::memcpy(image.data(), "RESET", 5);
    std::memcpy(image.data()+16, "ROMDIR", 6);
    image[28]=64;
    std::memcpy(image.data()+32, "SIFCMD", 6);
    image[44]=52;
    std::memcpy(image.data()+64, "\x7f" "ELF", 4);
    require(sifReplacements(image)->command.data()==image.data()+64, "Wrong SIFCMD image offset");
    std::memcpy(image.data()+32, "SIFMAN", 6);
    require(sifReplacements(image)->manager.size() == 52 && sifReplacements(image)->command.empty(),
            "A partial firmware image must retain ROM services");
    image[44]=53;
    bool rejected = false;
    try { (void)sifReplacements(image); } catch (const std::runtime_error&) { rejected = true; }
    require(rejected, "Truncated SIFCMD image was accepted");
    struct Client : Host {
        std::vector<uint32_t> received;
        bool ready = false;
        uint32_t allocateGuest(uint32_t size, uint32_t alignment) override {
            return size == 128 && alignment == 64 ? 0x800 : 0;
        }
        bool sendSifCommand(uint32_t cid, const void* packet, size_t bytes) override {
            if (!ready) return false;
            require(cid == 0 && bytes == 20, "SIF0 framing");
            uint32_t value;
            std::memcpy(&value, static_cast<const uint8_t*>(packet)+16, 4);
            received.push_back(value);
            return true;
        }
    } host;
    IopMemory memory;
    IopKernel kernel(memory);
    kernel.reset();
    IopRpcBridge rpc(host, memory, kernel);
    rpc.reset();
    IopIntrman intrman(memory);
    require(memory.zeroRam(0x1200,0x500), "Reserve IOP command and DMA buffers");
    struct Interrupt : IopGuestExecutor {
        IopMemory& memory;
        IopRpcBridge& rpc;
        uint32_t destination = 0;
        Interrupt(IopMemory& m, IopRpcBridge& r) : memory(m), rpc(r) {}
        uint32_t executeGuestFunction(uint32_t address, uint32_t arg, uint32_t, uint32_t, uint32_t, uint32_t gp) override {
            require(!memory.interruptControl() && address == 0x8000 && arg == 0x1200 && gp == 0x7000,
                    "SIF1 interrupt context");
            require(!(memory.read32(0x1f801538) & 0x1000000), "SIF1 remained armed in interrupt");
            memory.write32(0x1f801538, 0x41000300);
            if (memory.read32(arg+8) == 0x80000002u) {
                destination = memory.read32(arg+16);
                return 1;
            }
            require(destination == 0x800 && memory.read32(arg+8) == 0, "SIF1 route");
            const uint32_t reply[] = {20,0,0,0,memory.read32(arg+16) + 1};
            const uint32_t desc[] = {0x1410,1,0x10000001,0x600, 0x80001400,5,0x90000002,destination};
            require(memory.writeRam(0x1400,reply,sizeof(reply)) && memory.writeRam(0x150c,desc,sizeof(desc)),
                    "SIF0 fixture");
            memory.write32(0x1f80152c,0x150c);
            memory.write32(0x1f801528,0x01000701);
            const auto event = memory.takeDmaStart();
            require(event && event->irq == 0x2a && event->delayCycles && rpc.completeSif0() &&
                    !rpc.completeSif0(), "SIF0 completion must run once per DMA");
            return 1;
        }
    } executor(memory,rpc);
    IopCpuState cpu{};
    rpc.beginCommandClient();
    require(memory.read32(0xbd000020) & 0x10000, "EE handshake did not reach SIFMAN");
    memory.write32(0xbd000010,0x1200);
    memory.write32(0x1f801538,0x41000300);
    require(rpc.readSifRegister(2)==0x1200, "SIF1 endpoint");
    cpu.gpr[4]=0x2b; cpu.gpr[6]=0x8000; cpu.gpr[7]=0x1200; cpu.gpr[28]=0x7000;
    require(intrman.dispatchImport(4,cpu,executor), "SIF1 interrupt registration");
    rpc.initializeCommandClient();
    const auto send = [&](uint32_t value, uint32_t bytes) {
        const uint32_t packet[] = {bytes,0x1600,0,0,value};
        require(memory.writeRam(0x1200,packet,sizeof(packet)), "SIF1 transfer");
        rpc.onSifTransfer({SifTransferKind::SetDma,SifTransferPhase::AfterCopy,0x400,0x1200,sizeof(packet)});
    };
    send(41,20); send(42,20 | (4 << 8)); send(43,21);
    memory.setInterruptControl(1);
    rpc.serviceCommandInterrupt(intrman,executor);
    require(!executor.destination, "Disabled SIF1 interrupt was delivered");
    cpu.gpr[4]=0x22b;
    require(intrman.dispatchImport(6,cpu,executor), "Enable SIF1 DMA interrupt");
    memory.setInterruptControl(0);
    rpc.serviceCommandInterrupt(intrman,executor);
    require(!executor.destination, "Suspended SIF1 interrupt was delivered");
    memory.setInterruptControl(1);
    for (int n=0;n<4;++n) rpc.serviceCommandInterrupt(intrman,executor);
    uint32_t payload = 0, last = 0;
    require(host.readGuest(0x600, &payload, 4) && host.readGuest(0x810, &last, 4) &&
            payload == 43 && last == payload && memory.read32(0x1f80152c) == 0x152c,
            "SIF0 chain did not deliver data and command to EE RAM");
    rpc.flushSifCommands();
    require(host.received.empty() && !rpc.quiescent(), "SIF0 lost a pending response");
    host.ready = true;
    rpc.flushSifCommands();
    require(host.received == std::vector<uint32_t>{42,43} && rpc.quiescent(), "SIF command round trip");
    // SIFMAN may end a chain with the IOP tag's end-of-transfer bit alone; nothing after it is read.
    const auto startSif0 = [&](uint32_t tag) {
        const uint32_t chain[] = {tag,5,0x90000002,0x800, 0,0,0,0};
        require(memory.writeRam(0x1540,chain,sizeof(chain)), "SIF0 chain fixture");
        memory.write32(0x1f80152c,0x1540);
        memory.write32(0x1f801528,0x01000701);
        (void)memory.takeDmaStart();
    };
    startSif0(0x40001400);
    require(rpc.completeSif0() && memory.read32(0x1f80152c) == 0x1550 &&
            !(memory.read32(0x1f801528) & 0x1000000), "SIF0 end-of-transfer tag did not end the chain");
    rpc.flushSifCommands();
    // An EE that has not drained its commands holds further SIF0 chains instead of losing them.
    host.ready = false;
    int queued = 0;
    while (!rpc.sif0Blocked() && queued < 100) { startSif0(0x80001400); require(rpc.completeSif0(), "SIF0 backlog"); ++queued; }
    require(queued == 48, "SIF0 backlog limit");
    host.ready = true;
    rpc.flushSifCommands();
    require(!rpc.sif0Blocked() && rpc.quiescent() && host.received.size() == 51, "SIF0 backlog was not delivered");
    memory.write32(0x150c, 0x80001400);
    memory.write32(0x1510, 8); // Two quadwords of input, destination tag allows one.
    memory.write32(0x1f80152c, 0x150c);
    memory.write32(0x1f801528, 0x01000701);
    rejected = false;
    try { (void)rpc.completeSif0(); } catch (const std::runtime_error&) { rejected = true; }
    require(rejected && (memory.read32(0x1f801528) & 0x1000000), "Invalid SIF0 tag completed");
    memory.write32(0x1f801528, 0);
    send(44,20);
    rpc.reset();
    rpc.serviceCommandInterrupt(intrman,executor);
    require(rpc.quiescent() && !rpc.firmwareEndpoint(), "SIF reset retained a stale request");
}

static void post_boot_test() {
    using ps2x::iop::detail::IopEmulator;
    Irx image;
    IopAotModule module;
    boot_code<0x3c080001,0xad040450,0xad050454,0xad1d0458,
        0x27bdfff0,0xafbf000c,0x3c1c3344,0x379c5566,0x3c040001,
        0x34840280,0x24050002,0x3c060001,0x34c60440,0x0c004065,0,
        0x3c040001,0x34840200,0x24050000,0x0c004065,0,
        0x3c040001,0x348402c0,0x24050003,0x0c004065,0,
        0x3c040001,0x34840240,0x24050001,0x0c004065,0,
        0x8fbf000c,0x24020000,0x27bd0010,0x03e00008,0>(image,module,0);
    image.words(0x180,{0x41e00000,0,0x101,0x64616f6c,0x65726f63,0x03e00008,0x24000014,0,0});
    // Each callback appends its priority, records GP/delayed/next and returns a distinct status.
#define BOOT_CALLBACK(P) boot_code<0x3c080001,0x8d090400,0,0x00094900,0x35290000u|(P+1), \
    0xad090400,0xad1c0404u+(P*4),0xad050414u+(P*4),0x8c8a0000,0, \
    0xad0a0424u+(P*4),0x03e00008,0x24020010u+P>(image,module,0x200+P*0x40)
    BOOT_CALLBACK(0); BOOT_CALLBACK(1); BOOT_CALLBACK(2); BOOT_CALLBACK(3);
#undef BOOT_CALLBACK
    image.words(0x440,{0xaabbccdd});
    module.image = image.bytes;
    registerIopAotModule(std::move(module));
    Host host;
    IopEmulator iop(host);
    const auto word = [&](uint32_t address) { uint32_t v; require(iop.readMemory(address,&v,4),"Cannot read callback result"); return v; };
    const auto install = [&] { image.install(host); require(iop.loadModuleBuffer(0x1000,nullptr,0).startResult == 0,"Callback initializer failed"); };
    iop.reboot();
    host.file = image.bytes;
    iop.beginBootstrapModule("rom0:CALLBACK-TEST");
    require(!iop.pollBootstrapModule(),"Prepared initializer was reported complete before running");
    bool initialized = false;
    for (unsigned i=0;i<1000;++i) {
        iop.runEeCycles(8);
        if (const auto result=iop.pollBootstrapModule()) {
            require(result->startResult==0,"Resumable initializer returned the wrong result");
            initialized=true; break;
        }
    }
    require(initialized,"Resumable initializer did not progress on the IOP clock");
    require(word(0x10450)==1 && word(0x10454)>=word(0x10458)+32u && word(0x10454)<0x200000u,
            "Deferred module initializer lost argc or its stack-owned argv");
    const auto allocation=iop.allocateMemory(32);
    require(allocation>=0x10500 && iop.freeMemory(allocation),"Shared sysmem allocated over a fixed native module");
    bool overlap=false;
    try { iop.beginBootstrapModule("rom0:OVERLAP"); } catch(const std::runtime_error&) { overlap=true; }
    require(overlap,"Overlapping fixed-address module replaced live native code");
    require(word(0x10400) == 0 && word(0x10440) == 0xaabbccdd,"Callback ran before boot completed or changed deferred status");
    iop.finishBootstrap();
    require(word(0x10400) == 0x1234,"Post-boot callbacks did not run in priority order");
    for (unsigned p=0;p<4;++p) {
        require(word(0x10404+p*4) == 0x33445566 && word(0x10414+p*4) == 1,"Callback lost GP or deferred flag");
        require(word(0x10424+p*4) == (p==3 ? 0x102c3 : 0x10282),"Callback received the wrong next entry");
    }
    iop.finishBootstrap();
    require(word(0x10400) == 0x1234,"Boot completion ran callbacks twice");
    iop.reboot(); install(); iop.reboot(); iop.finishBootstrap();
    require(!(iop.readSifRegister(4)&0x40000),"Reset retained a callback or fabricated BOOTEND");
    iop.reset(); install();
    require(word(0x10400)==0x3142 && word(0x10440)==0x11 && word(0x10414)==0,
            "Post-bootstrap registration did not run immediately with status and delayed=0");
    iop.reboot(); install();
    const uint32_t corrupt=0;
    require(iop.writeMemory(0x10200,&corrupt,4),"Cannot set callback negative control");
    bool failed=false;
    try { iop.finishBootstrap(); } catch(const std::runtime_error&) { failed=true; }
    require(failed && !(iop.readSifRegister(4)&0x40000),"Invalid callback falsely completed boot");
    failed=false;
    try { iop.finishBootstrap(); } catch(const std::runtime_error&) { failed=true; }
    require(failed,"Failed callback boot was treated as complete on retry");

    Irx handshake;
    IopAotModule handshakeModule;
    boot_code<0x27bdfff0,0xafbf000c,0x0c004025,0,0x24080001,0x3c090001,
        0xad280400,0x8fbf000c,0x24020000,0x27bd0010,0x03e00008,0>(handshake,handshakeModule,0);
    handshake.words(0x80,{0x41e00000,0,0x101,0x6d666973,0x00006e61,0x03e00008,0x24000005,0,0});
    handshakeModule.image=handshake.bytes;
    registerIopAotModule(std::move(handshakeModule));
    iop.reset(); iop.reboot(); host.file=handshake.bytes;
    iop.beginBootstrapModule("rom0:SIF-TEST");
    iop.runEeCycles(8000);
    require(!iop.pollBootstrapModule() && word(0x10400)==0 && !(iop.readSifRegister(4)&0x10000),
            "SIF initializer ran past the missing EE handshake");
    // PS2SDK SIFINIT is 0x10000; CMDINIT alone must not satisfy the transport handshake.
    iop.writeSifRegister(3,0x20000);
    iop.runEeCycles(8000);
    require(!iop.pollBootstrapModule() && word(0x10400)==0,"CMDINIT incorrectly satisfied SIFINIT");
    iop.writeSifRegister(3,0x10000);
    initialized=false;
    for(unsigned i=0;i<1000;++i) {
        iop.runEeCycles(8);
        if(const auto result=iop.pollBootstrapModule()) {
            require(result->startResult==0,"Resumed SIF initializer returned the wrong result");
            initialized=true;break;
        }
    }
    require(initialized && word(0x10400)==1 && (iop.readSifRegister(4)&0x10000),
            "EE handshake did not resume the original SIF initializer");
    iop.reboot();
    require((iop.readSifRegister(3)&0x10000)!=0,"IOP reboot erased EE-owned MSFLAG");
    iop.reset();iop.reboot();
    iop.beginBootstrapModule("rom0:SIF-TEST");iop.runEeCycles(8000);
    iop.reboot();
    failed=false;
    try { (void)iop.pollBootstrapModule(); } catch(const std::runtime_error&) {failed=true;}
    require(failed && iop.threadCount()==0 && !(iop.readSifRegister(4)&0x40000),
            "Reset retained a suspended initializer or fabricated BOOTEND");

    Irx commands;
    IopAotModule commandModule;
    boot_code<0x27bdfff0,0xafbf000c,0x0c004025,0,0x0c004035,0,
        0x24080001,0x3c090001,0xad280400,0x8fbf000c,0x24020000,0x27bd0010,0x03e00008,0>(commands,commandModule,0);
    commands.words(0x80,{0x41e00000,0,0x101,0x6d666973,0x00006e61,0x03e00008,0x24000005,0,0});
    commands.words(0xc0,{0x41e00000,0,0x101,0x63666973,0x0000646d,0x03e00008,0x24000004,0,0});
    commandModule.image=commands.bytes;
    registerIopAotModule(std::move(commandModule));
    iop.reset();iop.reboot();iop.writeSifRegister(3,0x10000);host.file=commands.bytes;
    iop.beginBootstrapModule("rom0:CMD-TEST");iop.runEeCycles(8000);
    require(!iop.pollBootstrapModule() && word(0x10400)==0 && (iop.readSifRegister(4)&0x30000)==0x30000,
            "Command initializer did not advertise its real endpoint while waiting for the EE address");
    const uint32_t packet[]={20,0,0x80000002,0,0x800};
    host.fill(0x800,112,0);
    const auto mailbox=iop.readSifRegister(2);
    require(iop.writeMemory(mailbox,packet,sizeof packet),"Cannot deliver command initialization packet");
    SifTransfer transfer{};transfer.kind=SifTransferKind::SetDma;transfer.phase=SifTransferPhase::AfterCopy;
    transfer.destinationAddress=mailbox;transfer.size=sizeof packet;
    iop.onSifTransfer(transfer);
    initialized=false;
    for(unsigned i=0;i<1000;++i) {
        iop.runEeCycles(8);
        if(const auto result=iop.pollBootstrapModule()) {
            require(result->startResult==0,"Command initializer returned the wrong result");
            initialized=true;break;
        }
    }
    require(initialized && word(0x10400)==1,"EE command packet did not resume the original initializer");
}

static void boot_primitives_test() {
    using namespace ps2x::iop::detail;
    Host host;
    IopMemory memory;
    IopKernel kernel(memory);
    kernel.reset();
    IopRpcBridge rpc(host,memory,kernel);
    rpc.reset();
    IopCpuState cpu;
    rpc.holdBootEnd(true);
    cpu.gpr[4]=0x40000;
    require(rpc.dispatchSifManImport(24,cpu) && cpu.gpr[2]==0x60000,
            "IOP SMFLAG write did not set BOOTEND");
    require(!(rpc.readSifRegister(4)&0x40000),"EE saw BOOTEND before callbacks completed");
    require(rpc.dispatchSifManImport(23,cpu) && cpu.gpr[2]==0x60000,"IOP could not see its own pending SMFLAG");
    cpu.gpr[4]=0x10;
    require(rpc.dispatchSifManImport(24,cpu) && cpu.gpr[2]==0x60010,"Second SMFLAG write erased pending BOOTEND");
    rpc.holdBootEnd(false);
    require(rpc.readSifRegister(4)==0x60010,"EE did not see the actual EESYNC flag after boot completion");
    rpc.writeSifRegister(4,0x10000);
    rpc.writeSifRegister(4,0x20000);
    require(rpc.readSifRegister(4)==0x40010,"OSDSYS clearing init flags erased EESYNC BOOTEND");
    rpc.writeSifRegister(4,0x40000);
    require(rpc.readSifRegister(4)==0x10,"EE could not acknowledge actual BOOTEND");
    rpc.writeSifRegister(3,0xff);
    rpc.writeSifRegister(3,0x100);
    require(rpc.readSifRegister(3)==0x1ff,"EE MSFLAG write erased earlier bits");
    cpu.gpr[4]=0x5;
    require(rpc.dispatchSifManImport(22,cpu) && cpu.gpr[2]==0x1fa && rpc.readSifRegister(3)==0x1fa,
            "IOP MSFLAG write did not clear the requested bits");
    require(kernel.dispatchThreadImport(41,cpu,0) && int32_t(cpu.gpr[2])>0,"System-status event is invalid");
    const auto flag=cpu.gpr[2];
    require(kernel.dispatchThreadImport(41,cpu,0) && cpu.gpr[2]==flag,"System-status event is not shared");
    cpu.gpr[4]=flag;cpu.gpr[5]=0x400;cpu.gpr[6]=0;cpu.gpr[7]=0;
    require(kernel.dispatchEventImport(11,cpu) && int32_t(cpu.gpr[2])==-418,"REBOOT event completed without a request");
    require(kernel.setInternalEventFlag(flag,0x400),"Cannot signal actual reboot event");
    require(kernel.dispatchEventImport(11,cpu) && cpu.gpr[2]==0,"REBOOT event did not observe the real request");
    kernel.reset();
    require(kernel.dispatchThreadImport(41,cpu,0),"System-status event unavailable after reset");
    cpu.gpr[4]=cpu.gpr[2];
    require(kernel.dispatchEventImport(11,cpu) && int32_t(cpu.gpr[2])==-418,"Reset retained the reboot event bits");
}

static void boot_contract_test() {
    Host host;
    {
        IopSubsystem clockProbe(host);
        clockProbe.runEeCycles(7);
        require(clockProbe.debugSnapshot().emulatorCycles == 0, "IOP advanced before a complete clock tick");
        clockProbe.runEeCycles(1);
        require(clockProbe.debugSnapshot().emulatorCycles == 1, "IOP clock deferred an EE-visible tick");
    }
    const auto configuration = [&](std::string text) { host.file.assign(text.begin(), text.end()); };
    configuration("@800\nSYSMEM\nLOADCORE\nEXCEPMAN\n");
    using ps2x::iop::detail::IopModuleLoader;
    const auto direct = IopModuleLoader::readBootModules(host, {});
    require(direct == std::vector<std::string>({"SYSMEM", "LOADCORE", "EXCEPMAN"}),
        "Original boot module order changed");
    const auto text = host.file;
    host.file.assign(64 + text.size(), 0);
    const auto entry = [&](unsigned at, const char* name, uint32_t size) {
        std::memcpy(host.file.data() + at, name, std::strlen(name));
        std::memcpy(host.file.data() + at + 12, &size, 4);
    };
    entry(0, "RESET", 0); entry(16, "ROMDIR", 64);
    entry(32, "IOPBTCONF", static_cast<uint32_t>(text.size()));
    std::copy(text.begin(), text.end(), host.file.begin() + 64);
    const auto image = host.file;
    require(IopModuleLoader::readBootModules(host, "rom0:UDNL rom0:OSDCNF") == direct,
        "OSDCNF overlay ignored its original IOPBTCONF");
    const auto rejected = [&](std::string_view args) {
        bool failed = false;
        try { (void)IopModuleLoader::readBootModules(host, args); }
        catch (const std::runtime_error&) { failed = true; }
        require(failed, "Malformed or unsupported bootstrap configuration accepted");
    };
    host.file[12] = 16; rejected("rom0:UDNL rom0:OSDCNF");
    host.file = image; host.file[44] = 0xff; rejected("rom0:UDNL rom0:OSDCNF");
    host.file = image; host.file[16] = 'X'; rejected("rom0:UDNL rom0:OSDCNF");
    configuration("@800\nSYSMEM\nSYSMEM\n"); rejected({});
    configuration("@800\nSYSMEM\n!CUSTOM\n"); rejected({});
    configuration("@900\nSYSMEM\n"); rejected({});
    configuration("@800\nSYSMEM\n"); rejected("rom0:UDNL host:config");
    host.file = image;
    IopSubsystem iop(host);
    iop.runEeCycles(8000);
    const auto cycles = iop.debugSnapshot().emulatorCycles;
    const auto sendReset = [&](uint32_t mode, bool terminated) {
        const std::string args = "rom0:UDNL rom0:OSDCNF";
        std::array<uint32_t, 26> packet{};
        packet[0] = sizeof(packet); packet[2] = 0x80000003;
        packet[4] = static_cast<uint32_t>(args.size()); packet[5] = mode;
        std::memcpy(reinterpret_cast<char*>(packet.data()) + 24, args.c_str(), args.size() + 1);
        if (!terminated) reinterpret_cast<char*>(packet.data())[27] = 0;
        const auto mailbox = iop.readSifRegister(2);
        require(iop.writeMemory(mailbox, packet.data(), sizeof(packet)), "Cannot DMA reset packet to IOP mailbox");
        SifTransfer transfer{};
        transfer.kind = SifTransferKind::SetDma; transfer.phase = SifTransferPhase::AfterCopy;
        transfer.destinationAddress = mailbox; transfer.size = sizeof(packet);
        iop.onSifTransfer(transfer);
    };
    for (const auto [mode, terminated] : {std::pair{1u, true}, std::pair{0u, false}}) {
        bool failed = false;
        try { sendReset(mode, terminated); } catch (const std::runtime_error&) { failed = true; }
        require(failed && iop.debugSnapshot().emulatorCycles == cycles, "Malformed RESET altered live IOP state");
    }
    sendReset(0, true);
    require(iop.debugSnapshot().emulatorCycles == cycles, "IOP reboot restarted the shared hardware clock");
    bool incomplete = false;
    for(unsigned i=0;i<16 && !incomplete;++i) {
        iop.runEeCycles(8);
        try { require(!(iop.readSifRegister(4)&0x40000),"Pending bootstrap exposed BOOTEND"); }
        catch(const std::runtime_error& error) {
            incomplete=std::string(error.what()).find("rom0:EXCEPMAN")!=std::string::npos;
            if(!incomplete) throw;
        }
    }
    require(incomplete, "Missing original module falsely completed bootstrap");
    iop.writeSifRegister(4, 0x60000);
    bool failedRead=false;
    try { (void)iop.readSifRegister(4); } catch(const std::runtime_error&) {failedRead=true;}
    require(failedRead,"Failed bootstrap error did not propagate to the EE boundary");
    // Original BIOS execution must never fall back to the SDK interpreter.
    ps2x::iop::detail::IopEmulator nativeOnly(host);
    nativeOnly.reboot();
    Irx untranslated;
    untranslated.words(0, {0x03e00008, 0});
    untranslated.install(host);
    bool refusedDecode = false;
    try { (void)nativeOnly.loadModuleBuffer(0x1000, nullptr, 0); }
    catch (const std::runtime_error& error) {
        refusedDecode = std::string(error.what()).find("AOT entry missing") != std::string::npos;
    }
    require(refusedDecode, "BIOS bootstrap interpreted untranslated IOP code");
    require(nativeOnly.instructions() == 0, "Rejected IOP entry executed guest instructions");
    struct SpuClock final : IopSpu2Backend {
        uint64_t resetCycle = 0;
        void reset(uint8_t*, uint32_t, uint64_t cycle) override { resetCycle = cycle; }
        uint16_t read16(uint32_t, uint64_t) override { return 0; }
        void write16(uint32_t, uint16_t, uint64_t) override {}
        void dma(int, uint16_t*, uint32_t, uint32_t, bool, uint64_t) override {}
        uint32_t madr(int) override { return 0; }
        void advance(uint64_t) override {}
        uint64_t nextEvent() override { return UINT64_MAX; }
        uint32_t takeEvents() override { return 0; }
    } spu;
    uint64_t clock = 8000;
    ps2x::iop::detail::IopMemory memory;
    memory.attachSpu2(&spu, &clock);
    memory.reset(clock);
    require(spu.resetCycle == clock, "IOP reboot reset the SPU2 clock to a different epoch");
    iop.reset();
    require(iop.debugSnapshot().emulatorCycles == 0 && !(iop.readSifRegister(4) & 0x40000), "Session reset retained failed bootstrap state");
}

static void resident_loadfile_test() {
    Host host;
    IopSubsystem iop(host);
    host.file = rpcServer(0x80000006u, 0x12345678u).bytes;
    require(!iop.canBindRpc(0x80000007u), "An unrelated missing service was acknowledged");
    for (unsigned reset = 0; reset < 2; ++reset) {
        iop.reset();
        require(iop.canBindRpc(0x80000006u), "Disc startup did not start original resident LOADFILE");
        const auto modules = iop.debugSnapshot().emulatorLoadedModules;
        require(iop.canBindRpc(0x80000006u) && iop.debugSnapshot().emulatorLoadedModules == modules,
                "Repeated LOADFILE bind loaded another resident copy");
        require(iop.handleRpc(request(0x80000006u, 255)).handled && host.word(0x800u) == 0x12345678u,
                "Resident LOADFILE did not execute its original RPC handler");
    }
    iop.reset();
    uint32_t packet[16]{};
    packet[0] = 64u;
    packet[2] = 0x80000009u;
    packet[8] = 0x80000006u;
    require(iop.writeMemory(0x800u, packet, sizeof(packet)), "Cannot stage native LOADFILE bind");
    SifTransfer bind{};
    bind.kind = SifTransferKind::SetDma;
    bind.phase = SifTransferPhase::AfterCopy;
    bind.destinationAddress = 0x800u;
    bind.size = sizeof(packet);
    iop.onSifTransfer(bind);
    require(iop.debugSnapshot().emulatorLoadedModules == 1 && iop.canBindRpc(0x80000006u),
            "Native SIF bind did not start the same resident LOADFILE service");
    iop.reset();
    host.file.clear();
    require(!iop.canBindRpc(0x80000006u), "Missing LOADFILE falsely published a server");
}

int main() {
    try {
        modload_test();
        vblank_callback_test();
        interrupt_clock_test();
        clock_carry_state_test();
        duplicate_library_test();
        duplicate_rpc_test();
        user_command_test();
        resident_loadfile_test();
        post_boot_test();
        boot_primitives_test();
        boot_contract_test();
        constexpr uint32_t sid = 0xA11CE055u;
        WireHost host;
        IopSubsystem iop(host);
        const auto heaplib = iop.loadModule("rom0:HEAPLIB");
        require(heaplib.moduleId > 0 && heaplib.startResult == 0 &&
                iop.loadModule("rom0:HEAPLIB").moduleId == heaplib.moduleId,
                "The existing heaplib HLE was not recognized or initialized more than once");
        auto image = rpcServer(sid, 0x12345678u);
        // Three instructions per iteration, beyond the former two-million cap.
        image.words(0x300u, {0x3C08000Bu, 0x2508FFFFu, 0x1500FFFEu, 0u,
                            0x3C020001u, 0x34420400u, 0x03E00008u, 0u});
        image.install(host);
        require(iop.loadModuleBuffer(0x1000u).startResult == 0, "IRX did not start");
        RpcRequest request{};
        request.sid = sid;
        request.receive = {0x800u, 4u};
        require(iop.handleRpc(request).handled, "Long RPC was not handled");
        require(host.word(0x800u) == 0x12345678u, "Long RPC published an incomplete reply");
        const uint32_t spin[] = {0x080040C0u, 0u}; // j 0x10300; nop
        require(iop.writeMemory(0x10300u, spin, sizeof(spin)), "Cannot install timeout control");
        const uint32_t untouched = 0xAABBCCDDu;
        require(host.writeGuest(0x800u, &untouched, sizeof(untouched)), "Cannot set reply sentinel");
        bool rejected = false;
        try { (void)iop.handleRpc(request); }
        catch (const std::runtime_error& error) {
            rejected = std::string(error.what()).find("guest function did not return") != std::string::npos;
        }
        require(rejected, "Nonreturning RPC falsely completed");
        require(host.word(0x800u) == untouched, "Incomplete RPC overwrote the reply");
        iop.reset();
        require(iop.canBindRpc(0x80000003u), "Original IOP heap client cannot bind");
        request.sid = 0x80000003u;
        request.send = {0x900u, 4u};
        uint32_t previousAddress = 0u;
        for (unsigned iteration = 0; iteration < 100u; ++iteration) {
            uint32_t size = 0x10000u;
            require(host.writeGuest(0x900u, &size, 4u), "Cannot write heap request");
            request.function = 1;
            require(iop.handleRpc(request).handled, "IOP heap allocation failed");
            const uint32_t address = host.word(0x800u);
            require(address != 0u && (iteration == 0u || address == previousAddress), "IOP heap did not reuse the released allocation");
            previousAddress = address;
            require(host.writeGuest(0x900u, &address, 4u), "Cannot write heap release");
            request.function = 2;
            require(iop.handleRpc(request).handled && host.word(0x800u) == 0u, "Original IOP heap RPC cannot release allocation");
        }
        iop.reset();
        Irx delayedArgument;
        delayedArgument.words(0, {0x27bdffe0, 0xafbf001c, 0x3c080001,
            0x35040400, 0x24050011, 0x24060004,
            0x0c004025, 0x8d050420, // jal memset; lw a1,0x420(t0)
            0x8fbf001c, 0x00001021, 0x27bd0020, 0x03e00008, 0});
        delayedArgument.words(0x80, {0x41e00000, 0, 0x101, 0x63737973, 0x0062696c,
            0x03e00008, 0x2400000e, 0, 0});
        delayedArgument.words(0x420, {0x5a});
        delayedArgument.install(host);
        require(iop.loadModuleBuffer(0x1000).startResult == 0, "Delayed import fixture did not start");
        uint32_t filled = 0;
        require(iop.readMemory(0x10400, &filled, sizeof filled) && filled == 0x5a5a5a5a,
            "IOP import consumed a stale argument from the caller's load delay slot");
        // A device exception must not strand later RPCs outside their registered IOP thread.
        iop.reset();
        constexpr uint32_t threadedSid=0xa11ce056;
        Irx threaded(0x10000,0x900);
        threaded.words(0,{0x27bdffe0,0xafbf001c,0x3c040001,0x34840540,
            0x0c004185,0,0x00402021,0x0c004187,0x00002821,
            0x8fbf001c,0x00001021,0x27bd0020,0x03e00008,0});
        threaded.words(0x100,{0x27bdffe0,0xafbf001c,0x0c004189,0,
            0x00402821,0x3c040001,0x34840500,0x0c004199,0,
            0x3c040001,0x34840440,0x3c05a11c,0x34a5e056,
            0x3c060001,0x34c60300,0x3c070001,0x34e70400,
            0xafa00010,0xafa00014,0x3c080001,0x35080500,0xafa80018,
            0x0c00419b,0,0x3c040001,0x34840500,0x0c00419d,0,
            0x8fbf001c,0x00001021,0x27bd0020,0x03e00008,0});
        threaded.words(0x300,{0x27bdffe0,0xafbf001c,0x0c004189,0,
            0x3c080001,0xad020400,0x3c020001,0x34420400,
            0x8fbf001c,0,0x27bd0020,0x03e00008,0});
        threaded.words(0x540,{0,0,0x10100,0x1000,0x20});
        threaded.words(0x600,{0x41e00000,0,0x101,0x61626874,0x00006573,
            0x03e00008,0x24000004,0x03e00008,0x24000006,0x03e00008,0x24000014,0,0});
        threaded.words(0x650,{0x41e00000,0,0x101,0x63666973,0x0000646d,
            0x03e00008,0x24000013,0x03e00008,0x24000011,0x03e00008,0x24000016,0,0});
        threaded.install(host);
        require(iop.loadModuleBuffer(0x1000).startResult==0,"Threaded RPC fixture did not start");
        iop.runEeCycles(8192);
        RpcRequest threadedRequest{}; threadedRequest.sid=threadedSid; threadedRequest.receive={0x800,4};
        require(iop.handleRpc(threadedRequest).handled&&host.word(0x800)==1,"RPC did not run on its registered IOP thread");
        const uint32_t delayedRpc[] = {0x27bdffe0,0xafbf001c,0x24040064,0x0c00418b,0,
            0x0c004189,0,0x3c080001,0xad020400,0x3c020001,0x34420400,
            0x8fbf001c,0,0x27bd0020,0x03e00008,0};
        const uint32_t delayImport[] = {0x03e00008,0x24000021,0,0};
        require(iop.writeMemory(0x10300, delayedRpc, sizeof delayedRpc) &&
                iop.writeMemory(0x1062c, delayImport, sizeof delayImport), "Cannot install delayed RPC fixture");
        require(host.writeGuest(0x800, &untouched, 4), "Cannot seed async RPC destination");
        threadedRequest.mode=1; threadedRequest.clientAddress=0x900;
        threadedRequest.callToken=0x8877665544332211ull;
        const auto beforeAsync=host.commands.size();
        const auto pending=iop.handleRpc(threadedRequest);
        require(pending.handled && !pending.signalCompletion && !pending.signalNowaitCompletion &&
                host.word(0x800)==untouched, "NOWAIT RPC completed synchronously");
        iop.runEeCycles(8);
        require(host.word(0x800)==untouched && host.commands.size()==beforeAsync,
                "NOWAIT RPC replied before the server delay elapsed");
        iop.runEeCycles(100000);
        require(host.word(0x800)==1 && host.commands.size()==beforeAsync+1 &&
                host.commands.back()[5]==0 && host.commands.back()[7]==0x900 &&
                host.commands.back()[4]==0x44332211 && host.commands.back()[6]==0x88776655,
                "NOWAIT RPC lost its real completion or client token");
        iop.runEeCycles(100000);
        require(host.commands.size()==beforeAsync+1, "NOWAIT completion was duplicated");
        const uint32_t nullReply[] = {0x00001021,0};
        require(iop.writeMemory(0x10324,nullReply,sizeof nullReply),"Cannot install null RPC reply control");
        require(host.writeGuest(0x800,&untouched,4),"Cannot seed null RPC destination");
        ++threadedRequest.callToken;
        require(iop.handleRpc(threadedRequest).handled,"Null-result RPC was not accepted");
        iop.runEeCycles(100000);
        require(host.word(0x800)==untouched && host.commands.size()==beforeAsync+2,
                "NOWAIT null result copied the request buffer into the caller");
        threadedRequest.mode=0;
        require(iop.handleRpc(threadedRequest).handled && host.word(0x800)==untouched,
                "Synchronous null RPC result copied the request buffer into the caller");
        // A server that starts a SIF0 transfer and returns: its data reaches the EE before the reply.
        const uint32_t sif0Server[] = {0x3c081f80,0x3c090001,0x35290460,0xad09152c, // tag chain
            0x3c090100,0x35290701,0xad091528, // start
            0x3c020001,0x34420400,0x03e00008,0};
        const uint32_t sif0Chain[] = {0x80010470,4,0x10000001,0xa00,0x5e4d3c2b,2,3,4};
        require(iop.writeMemory(0x10300,sif0Server,sizeof sif0Server) &&
                iop.writeMemory(0x10460,sif0Chain,sizeof sif0Chain), "Cannot install SIF0 server fixture");
        for (const uint32_t mode : {1u,0u}) {
            require(host.writeGuest(0xa00,&untouched,4), "Cannot seed SIF0 destination");
            threadedRequest.mode=mode; ++threadedRequest.callToken;
            const auto before=host.commands.size();
            require(iop.handleRpc(threadedRequest).handled, "SIF0 server call was not accepted");
            for (int step=0; mode && host.commands.size()==before && step<100000; ++step) iop.runEeCycles(8);
            require(host.commands.size()==before+mode && host.word(0xa00)==0x5e4d3c2b,
                    "RPC reply overtook the server's SIF0 transfer");
        }
        host.commands.pop_back();
        threadedRequest.mode=1;
        require(host.writeGuest(0x800,&untouched,4), "Cannot seed reset destination");
        ++threadedRequest.callToken;
        require(iop.handleRpc(threadedRequest).handled, "Cannot queue reset control");
        iop.reset(); iop.runEeCycles(100000);
        require(host.word(0x800)==untouched && host.commands.size()==beforeAsync+2,
                "Reset published a stale NOWAIT result");
        host.commands.clear(); threaded.install(host);
        require(iop.loadModuleBuffer(0x1000).startResult==0, "Cannot restore threaded RPC fixture");
        iop.runEeCycles(8192);
        threadedRequest.mode=0; threadedRequest.callToken=0; threadedRequest.clientAddress=0;
        Irx fault(0x18000);
        fault.words(0,{0x3c081f80,0x35081548,0x3c090100,0x35290001,0xad090000,0x03e00008,0});
        fault.install(host); bool deviceRejected=false;
        try { (void)iop.loadModuleBuffer(0x1000); }
        catch(const std::runtime_error& error) { deviceRejected=std::string(error.what()).find("Unsupported SIO2 DMA mode")!=std::string::npos; }
        require(deviceRejected,"Invalid device operation did not raise the expected fault");
        require(iop.handleRpc(threadedRequest).handled&&host.word(0x800)==1,
            "Device exception left a stale active CPU and moved RPC execution outside its IOP thread");
        const auto mailbox = iop.readSifRegister(2);
        const uint32_t init[] = {20,0,0x80000002,0,0x800};
        require(iop.writeMemory(mailbox,init,sizeof(init)), "Cannot initialize native RPC command endpoint");
        SifTransfer transfer{};
        transfer.kind=SifTransferKind::SetDma;transfer.phase=SifTransferPhase::AfterCopy;
        transfer.destinationAddress=mailbox;transfer.size=sizeof(init);
        iop.onSifTransfer(transfer);
        std::array<uint32_t,16> packet{64,0,0x80000009,0,5,0xa00,9,0xb00,threadedSid};
        const auto send = [&] {
            require(host.writeGuest(packet[5],packet.data(),sizeof(packet)) &&
                    iop.writeMemory(mailbox,packet.data(),sizeof(packet)), "Cannot deliver native RPC request");
            transfer.size=sizeof(packet);iop.onSifTransfer(transfer);
        };
        host.receiveReady=false;send();iop.runEeCycles(8192);
        require(host.commands.empty(), "RPC_END ignored SIF receive backpressure");
        host.receiveReady=true;iop.runEeCycles(8);
        require(host.commands.size()==1 && host.commands.back()[7]==0xb00 &&
                host.commands.back()[8]==0x80000009 && host.commands.back()[9]==0x10440 &&
                host.commands.back()[10]==0x10400, "Native bind did not return the registered physical server");
        packet[8]=0xf00d;send();iop.runEeCycles(8);
        require(host.commands.size()==2 && host.commands.back()[9]==0 && host.commands.back()[10]==0,
                "Missing RPC server fabricated a binding");
        packet[0]=63;send();iop.runEeCycles(8);
        require(host.commands.size()==2,"Malformed native bind size produced a completion");
        packet[0]=64;
        packet[2]=0x8000000a;packet[8]=0;packet[9]=0;packet[10]=0xc00;packet[11]=4;packet[12]=1;packet[13]=0x10440;
        const uint32_t marker=0xaabbccdd;host.writeGuest(0xc00,&marker,4);
        send();
        require(host.word(0xc00)==marker && host.commands.size()==2,"Native RPC returned before its IOP server ran");
        iop.runEeCycles(8192);
        require(host.word(0xc00)==1 && host.commands.size()==3 && host.commands.back()[8]==0x8000000a,
                "Native call did not run on its registered thread or deliver RPC_END");
        packet[12]=0;send();iop.runEeCycles(8192);
        require(host.commands.size()==3 && host.word(0xa10)==0 && host.word(0xa18)==0,
                "Polling RPC fabricated an interrupt or retained its allocation token");
        packet[12]=1;packet[13]=0xdeadbeef;
        bool invalidServer=false;try {send();} catch(const std::runtime_error&) {invalidServer=true;}
        require(invalidServer && host.commands.size()==3,"Unregistered native server was acknowledged");
        packet[13]=0x10440;packet[10]=0xfffffffe;
        bool invalidReceive=false;try {send();} catch(const std::runtime_error&) {invalidReceive=true;}
        require(invalidReceive && host.commands.size()==3,"Overflowing native receive buffer was acknowledged");
        packet[10]=0xc00;
        packet[2]=0x80000009;packet[8]=0x80000003;send();iop.runEeCycles(8);
        const auto heap=host.commands.back();
        require(heap[9] && heap[10],"Existing HLE heap service has no native endpoint");
        packet[2]=0x8000000a;packet[8]=1;packet[9]=4;packet[10]=0xc00;packet[11]=4;packet[12]=1;packet[13]=heap[9];
        packet[0]=64|(4u<<8);packet[1]=heap[10];
        uint32_t argument=256;require(iop.writeMemory(heap[10],&argument,4),"Cannot write native heap argument");
        const auto heapReplies=host.commands.size();
        send();iop.runEeCycles(8);argument=host.word(0xc00);
        require(argument!=0 && host.commands.size()==heapReplies+1,"Native heap call with extra DMA data was discarded");
        packet[8]=2;require(iop.writeMemory(heap[10],&argument,4),"Cannot write native heap release");
        send();iop.runEeCycles(8);require(host.word(0xc00)==0,"Native heap release failed");
        packet[8]=0;packet[9]=0;packet[13]=0x10440;
        send();iop.runEeCycles(8);
        // Like the server's own queue, the HLE request waits for the native call in progress to finish.
        const auto beforeHle=host.commands.size();
        require(iop.handleRpc(threadedRequest).handled && host.commands.size()==beforeHle+1,
                "HLE RPC did not wait for the active native server call");
        iop.reset();const auto replies=host.commands.size();iop.runEeCycles(8192);
        require(host.commands.size()==replies,"Reset delivered a stale native RPC completion");
        // A firmware dependency must own even the callback-registration exports, and reload after reset.
        Irx firmware(0x18000);
        firmware.words(0,{0x27bdffe0,0xafbf001c,0x3c040001,0x34848200,0x0c006025,0,
            0x8fbf001c,0x00001021,0x27bd0020,0x03e00008,0});
        firmware.words(0x80,{0x41e00000,0,0x101,0x64616f6c,0x65726f63,0x03e00008,0x24000006,0,0});
        firmware.words(0x100,{0x24820001,0x03e00008,0});
        firmware.words(0x120,{0x00001021,0x03e00008,0});
        firmware.words(0x200,{0x41c00000,0,0x103,0x72636573,0x006e616d,
            0x18120,0x18120,0x18120,0x18120,0x18100,0x18100,0x18100,0});
        Irx client;
        client.words(0,{0x27bdffe0,0xafbf001c,0x24040033,0x0c004025,0,
            0x8fbf001c,0,0x27bd0020,0x03e00008,0});
        client.words(0x80,{0x41e00000,0,0x103,0x72636573,0x006e616d,0x03e00008,0x24000004,0,0});
        host.file=firmware.bytes;
        for(unsigned reset=0;reset<2;++reset) {
            iop.reset(); client.install(host);
            require(iop.loadModuleBuffer(0x1000).startResult==0x34,
                "SECRMAN import bypassed the firmware export or failed to reload after IOP reset");
        }
        iop.reset(); host.file.clear(); client.install(host); bool firmwareRejected=false;
        try { (void)iop.loadModuleBuffer(0x1000); }
        catch(const std::runtime_error& error) { firmwareRejected=std::string(error.what()).find("Original SECRMAN is unavailable")!=std::string::npos; }
        require(firmwareRejected,"Missing firmware dependency falsely acknowledged callback registration");
        std::cout << "PASS native/API RPC, resumable boot, load delay, reset and firmware dependency\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
