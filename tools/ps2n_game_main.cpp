// Host entry point of a game recompiled by PS2Recomp: the runtime, kernel,
// IOP and video belong to the pinned PS2Recomp; SPU2 uses its device boundary.
//
//   ps2n-game-<id> <boot-elf> <cd-image>
// The working directory is the extracted disc (cdrom0:); <cd-image> holds the
// 2048-byte user sectors for raw LBN reads.
#include "ps2_runtime.h"
#ifdef PS2N_ACHIEVEMENTS
#include "ps2native/achievements.hpp"
#include <functional>
void ps2SetHostFieldObserver(std::function<void()>);
#endif
#include "pcsx2_audio.h"
#include "parallel_gs.h"
#include "pcsx2_gs_dump.h"
#include "pad_test_input.h"
#include "sdl_pad.h"
#include "runtime/host_devices.h"
#include "runtime/ee_scheduler.h"
#include "runtime/ee_missing_code.h"
#include "runtime/ps2_savestate.h"
#include "runtime/guest_executable_request.h"
#include "runtime/gs/gs_cpu_backend.h"
#include "Kernel/Syscalls/Helpers/State.h"
#include "Kernel/Stubs/MemoryCard.h"
#include "Kernel/Stubs/Ps2CardImage.h"
#include "Kernel/Stubs/Pad.h"
#include "ps2native/bios.hpp"
#include "ps2native/io.hpp"
#include "ps2native/process.hpp"
#include "ps2native/sha256.hpp"
#include "ps2native/snr.hpp"
#include "ps2native/xff.hpp"
#include "ps2n_vu_programs.h"
#include "ps2n_vu_bench.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <memory>
#include <mutex>
#include <unordered_set>
#include <filesystem>
#include <iostream>
#include <map>
#include <string>
#include <thread>

void ps2n_register_iop_modules();
void ps2n_register_ee_modules(EeScheduler& scheduler);
void ps2n_register_vu_programs();
#include <vector>
#include <iterator>
#include "ps2n_console_session.hpp"
void ps2n_register_console_iop_modules();

void ps2n_hw_watch(uint8_t* rdram, uint32_t guest, std::vector<std::pair<uintptr_t, uint32_t>> functions, PS2Runtime* runtime);

namespace {
// Whether EE RAM holds this executable's code: its executable sections (section headers of an ELF32 MIPS file)
// compared word by word, allowing one word in fifty the game wrote itself (SWAT keeps display lists and a texture
// there). Empty when it does; also empty for an executable without section headers, which nothing here can compare.
std::string ps2n_state_holds_elf(const std::vector<uint8_t>& elf, const uint8_t* rdram) {
    const auto read = [&](size_t at, size_t size) {
        uint32_t value = 0;
        if (at + size <= elf.size()) std::memcpy(&value, elf.data() + at, size);
        return value;
    };
    if (elf.size() < 0x34 || read(0, 4) != 0x464C457Fu) return "the executable is not an ELF file";
    const uint32_t sections = read(0x20, 4), entrySize = read(0x2E, 2), count = read(0x30, 2);
    uint64_t compared = 0, differing = 0;
    for (uint32_t index = 0; index < count && entrySize >= 0x28; ++index) {
        const size_t header = sections + size_t(index) * entrySize;
        const uint32_t type = read(header + 4, 4), flags = read(header + 8, 4), address = read(header + 12, 4);
        const uint32_t offset = read(header + 16, 4), size = read(header + 20, 4);
        constexpr uint32_t kProgBits = 1, kExecInstr = 4, kRamBytes = 32u * 1024u * 1024u;
        if (type != kProgBits || !(flags & kExecInstr) || address < 0x100000u || size_t(offset) + size > elf.size() ||
            (address & 0x1FFFFFFFu) + uint64_t(size) > kRamBytes)
            continue;
        const uint32_t base = address & 0x1FFFFFFFu;
        for (uint32_t at = 0; at + 4 <= size; at += 4) {
            ++compared;
            differing += std::memcmp(elf.data() + offset + at, rdram + base + at, 4) != 0;
        }
    }
    if (compared != 0 && differing * 50 > compared)
        return "RAM does not hold this executable's code (" + std::to_string(differing) + " of " +
               std::to_string(compared) + " words differ)";
    return {};
}

// PS2N_GS_TRACE: forwards to the PS2Recomp CPU backend and summarizes the
// image transfers it receives (destination, size, non-zero bytes).
class TracingBackend final : public GSRasterBackend {
public:
    void Initialize(uint8_t* vram, uint32_t size) override { inner_.Initialize(vram, size); }
    void Reset() override { inner_.Reset(); }
    void Submit(const GSPrimitiveBatch& batch) override {
        const auto start = std::chrono::steady_clock::now();
        inner_.Submit(batch);
        submitUs_.fetch_add(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count(), std::memory_order_relaxed);
    }
    void LoadClut(const GSTex0Reg& tex0, const GSTexClutReg& clut) override { inner_.LoadClut(tex0, clut); }
    void BeginTransfer(const GSTransferCommand& command) override {
        report();
        current_ = command;
        bytes_ = nonzero_ = 0;
        inner_.BeginTransfer(command);
    }
    void UploadImage(const uint8_t* data, uint32_t size) override {
        bytes_ += size;
        for (uint32_t i = 0; i < size; ++i) nonzero_ += data[i] != 0;
        const auto start = std::chrono::steady_clock::now();
        inner_.UploadImage(data, size);
        uploadUs_.fetch_add(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count(), std::memory_order_relaxed);
    }
    void Flush() override { inner_.Flush(); }
    void TextureFlush() override { inner_.TextureFlush(); }
    void Sync(GSSyncReason reason) override { inner_.Sync(reason); }
    PresentationFrame Present(const GSPresentationRequest& request) override {
        const auto start = std::chrono::steady_clock::now();
        if (std::getenv("PS2N_GS_COMPARE") && (request.vsyncTick == 127 || request.vsyncTick == 239)) {
            std::vector<uint8_t> snapshot;
            inner_.SnapshotVram(snapshot);
            ps2n_trace_vram(snapshot, request.vsyncTick);
        }
        auto frame = inner_.Present(request);
        ps2n_trace_scanout(frame, request);
        presentUs_.fetch_add(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count(), std::memory_order_relaxed);
        if (frame && ++presents_ % 30 == 0) {
            std::size_t lit = 0;
            for (std::size_t i = 0; i + 3 < frame.pixels.size(); i += 4) lit += (frame.pixels[i] | frame.pixels[i + 1] | frame.pixels[i + 2]) != 0;
            const unsigned rows = frame.width ? static_cast<unsigned>(frame.pixels.size() / 4 / frame.width) : 0;
            std::printf("[ps2n-present] %u display=%x source=%x %ux%u rows=%u lit=%zu dispfb1=%llx display1=%llx pmode=%llx\n",
                        presents_, frame.displayFbp, frame.sourceFbp, frame.width, frame.height, rows, lit,
                        static_cast<unsigned long long>(request.dispfb1), static_cast<unsigned long long>(request.display1),
                        static_cast<unsigned long long>(request.pmode));
            std::fflush(stdout);
            if (lit && std::getenv("PS2N_GS_DUMP")) {
                const auto name = "present-" + std::to_string(presents_ / 30) + ".ppm";
                if (auto* f = std::fopen(name.c_str(), "wb")) {
                    std::fprintf(f, "P6\n%u %u\n255\n", frame.width, rows);
                    for (std::size_t i = 0; i + 3 < frame.pixels.size(); i += 4) std::fwrite(&frame.pixels[i], 1, 3, f);
                    std::fclose(f);
                }
            }
        }
        return frame;
    }
    bool ClearFramebuffer(const GSContext& context, uint32_t rgba) override { return inner_.ClearFramebuffer(context, rgba); }
    uint32_t ConsumeLocalToHostBytes(uint8_t* dst, uint32_t max) override { return inner_.ConsumeLocalToHostBytes(dst, max); }
    uint32_t ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const override {
        return inner_.ReadVram(psm, base, bw, x, y);
    }
    void WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value) override {
        inner_.WriteVram(psm, base, bw, x, y, value);
    }
    void SnapshotVram(std::vector<uint8_t>& out) const override { inner_.SnapshotVram(out); }
    GSTransferSnapshot GetTransferSnapshot() const override { return inner_.GetTransferSnapshot(); }

private:
    void report() {
        if (bytes_ == 0 && current_.direction != 2) return;
        const auto& b = current_.bitbltbuf;
        std::printf("[ps2n-xfer] dir=%u sbp=%x spsm=%x dbp=%x dbw=%u dpsm=%x at %u,%u size %ux%u bytes=%u nonzero=%u submit_us=%llu upload_us=%llu present_us=%llu\n",
                    current_.direction, b.sbp, b.spsm, b.dbp, b.dbw, b.dpsm, current_.trxpos.dsax,
                    current_.trxpos.dsay, current_.trxreg.rrw, current_.trxreg.rrh, bytes_, nonzero_,
                    static_cast<unsigned long long>(submitUs_.exchange(0, std::memory_order_relaxed)),
                    static_cast<unsigned long long>(uploadUs_.exchange(0, std::memory_order_relaxed)),
                    static_cast<unsigned long long>(presentUs_.exchange(0, std::memory_order_relaxed)));
        std::fflush(stdout);
    }
    GSCpuBackend inner_;
    GSTransferCommand current_{};
    uint32_t bytes_{}, nonzero_{}, presents_{};
    std::atomic<uint64_t> submitUs_{0}, uploadUs_{0}, presentUs_{0};
};

// PS2N_GS_DUMP=tbp,tbw,psm,width,height,cbp: writes that texture, through
// its CT32 CSM1 CLUT for T4/T8, once to gs-dump-0.ppm after PS2N_GS_SHOT_FROM.
void dump_texture(PS2Runtime& runtime, const char* spec) {
    static bool captured = false;
    if (captured) return;
    const char* from = std::getenv("PS2N_GS_SHOT_FROM");
    if (from && runtime.eeScheduler().currentVSyncTick() < std::strtoull(from, nullptr, 10)) return;
    unsigned tbp = 0, tbw = 0, psm = 0, w = 0, h = 0, cbp = 0;
    if (std::sscanf(spec, "%x,%u,%x,%u,%u,%x", &tbp, &tbw, &psm, &w, &h, &cbp) != 6 || !w || !h) return;
    std::vector<unsigned char> rgb(static_cast<std::size_t>(w) * h * 3);
    std::vector<uint8_t> vram(PS2_GS_VRAM_SIZE);
    runtime.gs().refreshDisplaySnapshot();
    uint32_t bytes = 0;
    const auto* snapshot = runtime.gs().lockDisplaySnapshot(bytes);
    if (snapshot && bytes == vram.size()) std::memcpy(vram.data(), snapshot, bytes);
    runtime.gs().unlockDisplaySnapshot();
    if (!snapshot || bytes != vram.size()) return;
    GSCpuBackend gs;
    gs.Initialize(vram.data(), static_cast<uint32_t>(vram.size()));
    for (unsigned y = 0; y < h; ++y)
        for (unsigned x = 0; x < w; ++x) {
            std::uint32_t c = gs.ReadVram(psm, tbp, tbw, x, y);
            if (psm == 0x14 || psm == 0x13) {
                // CSM1 CT32: entries 8-15 and 16-23 of each 32-entry group are swapped.
                const unsigned i = psm == 0x14 ? (c & 15u) : (c & 255u);
                const unsigned s = (i & ~0x18u) | ((i & 0x08u) << 1) | ((i & 0x10u) >> 1);
                c = gs.ReadVram(0, cbp, 1, s & 15u, s >> 4);
            }
            const auto p = (static_cast<std::size_t>(y) * w + x) * 3;
            rgb[p] = c & 0xFF; rgb[p + 1] = (c >> 8) & 0xFF; rgb[p + 2] = (c >> 16) & 0xFF;
        }
    const auto name = std::string("gs-dump-0.ppm");
    if (auto* f = std::fopen(name.c_str(), "wb")) {
        std::fprintf(f, "P6\n%u %u\n255\n", w, h);
        std::fwrite(rgb.data(), 1, rgb.size(), f);
        std::fclose(f);
        captured = true;
    }
}

// PS2N_PERF_TRACE: read only the scheduler's published snapshot, without GS tracing or readbacks.
void trace_progress(PS2Runtime& runtime, std::stop_token stop) {
    while (!stop.stop_requested()) {
        std::this_thread::sleep_for(std::chrono::seconds(2));
        if (stop.stop_requested()) return;
        const auto kernel = runtime.eeScheduler().snapshot();
        std::cout << "[ps2n-perf] cycle=" << kernel.eeCycle
                  << " running=" << kernel.runningThreadId;
        // Blocked threads name the kernel object they wait on (status/reason/id, pc, ra).
        for (const auto& t : kernel.threads)
            std::cout << " t" << t.id << ':' << int(t.status) << '/' << int(t.waitReason) << '/' << t.waitId
                      << std::hex << "@0x" << t.pc << ",ra=0x" << t.ra << std::dec;
        std::cout << std::endl;
    }
}

// PS2N_GS_TRACE: every 2 s, a summary of the PS2Recomp GS debug history
// (its last 512 events), for diagnosing what a game draws.
void trace_gs(PS2Runtime& runtime, std::stop_token stop) {
    while (!stop.stop_requested()) {
        runtime.gs().clearDebugHistory();
        runtime.gs().setDebugHistoryPaused(false);
        std::this_thread::sleep_for(std::chrono::seconds(2));
        if (stop.stop_requested()) return;
        runtime.gs().setDebugHistoryPaused(true);
        const auto history = runtime.gs().getDebugHistory();
        std::map<int, int> kinds;
        int textured = 0;
        std::map<std::string, int> detail;
        for (const auto& e : history) {
            ++kinds[static_cast<int>(e.kind)];
            char line[160]{};
            if (e.kind == GSDebugEventKind::GifTag) {
                std::snprintf(line, sizeof line, "gif bytes=%u loops=%u format=%u regs=%u",
                              e.gifSizeBytes, e.gifNloop, +e.gifFlg, +e.gifNreg);
            } else if (e.kind == GSDebugEventKind::Draw) {
                textured += e.prim.tme;
                std::snprintf(line, sizeof line, "draw prim=%d tme=%d fbp=%x psm=%x tbp=%x tpsm=%x %.0f-%.0f,%.0f-%.0f",
                              static_cast<int>(e.prim.type), e.prim.tme, e.frame.fbp, e.frame.psm, e.tex0.tbp0,
                              e.tex0.psm, e.xMin, e.xMax, e.yMin, e.yMax);
            } else if (e.kind == GSDebugEventKind::Transfer) {
                std::snprintf(line, sizeof line, "xfer dir=%u dbp=%x dpsm=%x %ux%u px=%u", e.trxdir, e.bitbltbuf.dbp,
                              e.bitbltbuf.dpsm, e.trxreg.rrw, e.trxreg.rrh, e.transferPixels);
            } else if (e.kind == GSDebugEventKind::Present) {
                std::snprintf(line, sizeof line, "present display=%x source=%x %ux%u", e.displayFbp, e.sourceFbp,
                              e.width, e.height);
            } else {
                continue;
            }
            ++detail[line];
        }
        std::cout << "[ps2n-gs] events=" << history.size() << " gif=" << kinds[0] << " reg=" << kinds[1]
                  << " draw=" << kinds[2] << " textured=" << textured << " xfer=" << kinds[3]
                  << " present=" << kinds[4] << " uploads=" << runtime.gs().nativeImageUploadCount() << "\n";
        // Guest threads: status (0 running .. 5 dormant), wait reason (1 sleep,
        // 2 sema, 3 event flag, 4 vsync, 5 external) and where each one is.
        const auto kernel = runtime.eeScheduler().snapshot();
        std::cout << "[ps2n-ee] cycle=" << kernel.eeCycle << " vsync=" << runtime.eeScheduler().currentVSyncTick()
                  << " running=" << kernel.runningThreadId << std::hex << " cpu.pc=" << runtime.cpu().pc
                  << " heap=" << runtime.guestHeapBase() << "-" << runtime.guestHeapEnd();
        for (const auto& t : kernel.threads)
            std::cout << " t" << t.id << ":s" << +static_cast<int>(t.status) << "w" << +static_cast<int>(t.waitReason)
                      << "/" << t.waitId << "p" << std::dec << t.currentPriority << "i" << t.invocationDepth << std::hex << "@" << t.pc << "<" << t.ra << "^" << t.sp;
        std::cout << std::dec << "\n";
        if (std::getenv("PS2N_TEST_PAD_INPUT")) {
            const auto pad = ps2_stubs::getPadDebugSnapshot();
            const auto& port = pad.ports[0][0];
            std::cout << "[ps2n-pad] override=" << pad.overrideEnabled << " open=" << port.open
                      << " reads=" << port.readCount << " ok=" << port.lastReadOk
                      << " injected=" << port.lastUsedOverride << std::hex << " buttons=" << port.lastButtons
                      << " data=" << port.lastReadDataAddr << " mode=" << +port.lastData[1] << std::dec << "\n";
        }
        // PS2N_EE_WORDS=addr[,addr...]: guest RAM words, for following game data structures.
        if (const char* words = std::getenv("PS2N_EE_WORDS")) {
            const uint8_t* ram = runtime.memory().getRDRAM();
            std::cout << "[ps2n-ram]" << std::hex;
            for (const char* p = words; *p;) {
                char* end = nullptr;
                const unsigned long addr = std::strtoul(p, &end, 16) & 0x1FFFFFCu;
                if (end == p) break;
                uint32_t value = 0;
                std::memcpy(&value, ram + addr, sizeof value);
                std::cout << " " << addr << "=" << value;
                p = *end == ',' ? end + 1 : end;
            }
            std::cout << std::dec << "\n";
        }
        // PS2N_RPC_TRACE: SIF RPC calls since the last report.
        if (std::getenv("PS2N_RPC_TRACE")) {
            static uint64_t lastSeq = 0;
            std::vector<SifRpcDebugEvent> events;
            {
                std::lock_guard lock(g_rpc_mutex);
                for (const auto& e : g_sif_rpc_debug_history)
                    if (e.seq > lastSeq) events.push_back(e);
            }
            std::sort(events.begin(), events.end(), [](const auto& a, const auto& b) { return a.seq < b.seq; });
            for (const auto& e : events) {
                lastSeq = std::max(lastSeq, e.seq);
                std::cout << "[ps2n-rpc] " << e.op << std::hex << " sid=" << e.sid << " fn=" << e.rpcNum
                          << " flags=" << e.flags << " send=" << e.sendSize << ":";
                for (uint32_t i = 0; i < e.sendPreviewSize; ++i) std::cout << " " << +e.sendPreview[i];
                std::cout << " recv=" << e.recvSize << ":";
                for (uint32_t i = 0; i < e.recvPreviewSize; ++i) std::cout << " " << +e.recvPreview[i];
                std::cout << std::dec << " res=" << e.result << "\n";
            }
        }
        for (const auto& [line, count] : detail) std::cout << "[ps2n-gs]   " << count << "x " << line << "\n";
        // First textured draw: its TEX0, a row of texels and its CLUT block from VRAM.
        for (const auto& e : history) {
            if (e.kind != GSDebugEventKind::Draw || !e.prim.tme) continue;
            const auto& t = e.tex0;
            std::cout << "[ps2n-gs] tex0 tbp=" << std::hex << t.tbp0 << " tbw=" << +t.tbw << " psm=" << +t.psm
                      << " tw=" << +t.tw << " th=" << +t.th << " tcc=" << +t.tcc << " tfx=" << +t.tfx << " cbp=" << t.cbp
                      << " cpsm=" << +t.cpsm << " csm=" << +t.csm << " csa=" << +t.csa << " cld=" << +t.cld
                      << " fst=" << e.prim.fst << " abe=" << e.prim.abe << " alpha=" << e.alpha << " test=" << e.test
                      << "\n[ps2n-gs] texels";
            const int h = 1 << t.th, w = 1 << t.tw;
            for (int i = 0; i < 16; ++i)
                std::cout << ' ' << runtime.gs().ReadVram(t.psm, t.tbp0, t.tbw, (w * i) / 16, h / 2);
            std::cout << "\n[ps2n-gs] clut";
            for (int i = 0; i < 16; ++i) std::cout << ' ' << runtime.gs().ReadVram(t.cpsm, t.cbp, 1, i, 0);
            std::cout << std::dec << "\n";
            break;
        }
        std::cout.flush();
        if (const char* spec = std::getenv("PS2N_GS_DUMP")) dump_texture(runtime, spec);
    }
}
} // namespace

// Code the game links into RAM itself (xff2 modules) is captured when control first reaches it:
// the executable sections at their final addresses, their function symbols and the import sites
// the game's linker rewrites later. `ps2n` translates each capture into an EE module; the next
// session binds that module when the same image is in RAM at the same address.
void install_loaded_code_capture(const std::filesystem::path& content) {
    ps2SetEeMissingCodeHook([content](PS2Runtime& runtime, uint32_t target) {
        auto& scheduler = runtime.eeScheduler();
        const uint8_t* ram = runtime.memory().getRDRAM();
        const auto directory = content / "ee-load";
        bool bound = false;
        if (const auto* module = scheduler.executableModule(target, ram)) {
            scheduler.bindAotModule(*module, module->linkedBase, ram);
            std::cerr << "[guest-load:bound] module=" << module->identity << " base=0x" << std::hex
                      << module->linkedBase << " target=0x" << target << std::dec << '\n';
            // A translated module whose capture files are gone is described again, so ps2n sees
            // starts a newer reader finds (code pointers) without translating it from scratch.
            if (std::filesystem::exists(directory / (std::string(module->identity) + ".txt"))) return true;
            bound = true;
        }
        // Modules ps2n translated from the disc files, wherever the game's loader placed them.
        if (!bound)
            for (const auto base : ps2native::loaded_snr_code(std::span(ram, PS2_RAM_SIZE), target))
                if (const auto* module = scheduler.relocatableModule(base, ram); module && target - base < module->imageSize) {
                    scheduler.bindAotModule(*module, base, ram);
                    std::cerr << "[guest-load:bound] module=" << module->identity << " base=0x" << std::hex << base
                              << " linked=0x" << module->linkedBase << " target=0x" << target << std::dec << '\n';
                    return true;
                }
        if (!bound && runtime.memory().isCodeAddress(target)) return false;
        const auto loaded = ps2native::find_loaded_xff(std::span(ram, PS2_RAM_SIZE), target);
        if (!loaded) return bound;
        // A module ps2n translated from the disc files binds wherever the game's loader placed it.
        if (!bound) {
            for (const auto& section : loaded->code)
                if (const auto* module = scheduler.relocatableModule(section.address, ram)) {
                    scheduler.bindAotModule(*module, section.address, ram);
                    std::cerr << "[guest-load:bound] module=" << module->identity << " base=0x" << std::hex
                              << section.address << " linked=0x" << module->linkedBase << " target=0x" << target
                              << std::dec << '\n';
                    bound = true;
                }
            if (bound) return true;
        }
        ps2native::create_directories(directory);
        for (const auto& section : loaded->code) {
            const std::span image(ram + section.address, section.size);
            const auto identity = ps2native::sha256_hex(image);
            const auto inside = [&](uint32_t address) { return address - section.address < section.size; };
            uint32_t entry = inside(loaded->entry) ? loaded->entry : 0;
            std::string functions, live;
            for (const auto address : loaded->functions)
                if (inside(address)) {
                    if (!entry) entry = address;
                    functions += std::to_string(address) + '\n';
                }
            // Addresses the module stores as code pointers: reached only through indirect jumps.
            for (const auto address : loaded->pointers)
                if (inside(address) && !std::binary_search(loaded->functions.begin(), loaded->functions.end(), address))
                    functions += std::to_string(address) + '\n';
            if (!entry) continue;  // no reachable function in this section
            for (const auto& site : loaded->live)
                if (inside(site.address)) live += std::to_string(site.address) + ' ' + std::to_string(site.type) + '\n';
            // Untranslated functions of registered images this module calls: ps2n declares them in one round.
            std::string imports;
            for (const auto address : loaded->imports)
                if (!inside(address) && runtime.memory().isCodeAddress(address) && !runtime.hasFunction(address))
                    imports += std::to_string(address) + '\n';
            const auto text = [](const std::string& value) {
                return std::span(reinterpret_cast<const uint8_t*>(value.data()), value.size());
            };
            ps2native::write_file_atomically(directory / (identity + ".bin"), image);
            ps2native::write_file_atomically(directory / (identity + ".functions"), text(functions));
            ps2native::write_file_atomically(directory / (identity + ".live"), text(live));
            ps2native::write_file_atomically(directory / (identity + ".imports"), text(imports));
            const auto receipt = "ps2n-loaded-image-v1\nsha256=" + identity + "\nload_address=" +
                std::to_string(section.address) + "\nsize=" + std::to_string(section.size) +
                "\nentry=" + std::to_string(entry) + "\n";
            ps2native::write_file_atomically(directory / (identity + ".txt"), text(receipt));
            std::cerr << "[guest-load:captured] sha256=" << identity << " base=0x" << std::hex << section.address
                      << " size=0x" << section.size << " entry=0x" << entry << std::dec << " functions="
                      << std::count(functions.begin(), functions.end(), '\n') << " live="
                      << std::count(live.begin(), live.end(), '\n') << " imports="
                      << std::count(imports.begin(), imports.end(), '\n') << '\n';
        }
        return bound;
    });
}

int run_game(int argc, char** argv) {
    const char* stateRootArgument = nullptr;
    if (argc >= 3 && std::string_view(argv[argc - 2]) == "--state-root") {
        stateRootArgument = argv[argc - 1];
        argc -= 2;
    }
    const bool consoleMode = argc >= 4 && std::string_view(argv[argc - 3]) == "--console";
    const std::string controlArgument = consoleMode ? argv[argc - 2] : "";
    const std::string initialDisc = consoleMode ? argv[argc - 1] : "";
    if (consoleMode) argc -= 3;
    const bool prepareExec = argc == 9 && std::string_view(argv[8]) == "--prepare-exec";
    const bool browser = (argc == 8 || prepareExec) && std::string_view(argv[2]) == "--bios";
    const bool gameFirmware = argc == 9 && std::string_view(argv[3]) == "--firmware";
    if (argc != 3 && !browser && !gameFirmware) {
        std::cerr << "Usage: " << (argc ? argv[0] : "ps2n-game") << " <boot-elf> <cd-image> [--state-root <directory>]\n";
        return 2;
    }
    try {
        const auto path = [](const char* value) { return std::filesystem::path(std::u8string(value, value + std::strlen(value))); };
        if (stateRootArgument && !*stateRootArgument) throw std::runtime_error("--state-root requires a nonempty directory");
        const std::filesystem::path elf = std::filesystem::absolute(path(argv[1]));
        std::optional<ps2native::BrowserFirmware> sourceFirmware;
        if (browser || gameFirmware) {
            const auto biosArgs = argv + (gameFirmware ? 1 : 0);
            sourceFirmware.emplace(ps2native::load_browser_firmware_files(path(biosArgs[3]), biosArgs[5],
                path(biosArgs[6]), {std::string(biosArgs[4])}, {std::string(biosArgs[7])}));
            const auto& firmware = *sourceFirmware;
            if (browser && ps2native::sha256_file(elf) != ps2native::sha256_hex(firmware.program.bytes))
                throw std::runtime_error("OSDSYS executable does not belong to the selected ROM0");
            PS2RomProfile profile;
            profile.id = firmware.bios.sha256;
            profile.provider = "ps2-native ROM0";
            profile.matcher.elfName = elf.filename().string();
            profile.matcher.entryPoint = browser ? firmware.program.entry : 0;
            for (const auto& module : firmware.bios.modules) {
                const auto first = firmware.bios.rom0.begin() + module.offset;
                profile.files[module.name] = std::vector<std::uint8_t>(first, first + module.size);
            }
            PS2RomDevice::registerProfile(std::move(profile));
            std::cerr << "[firmware] original console ROM0=" << firmware.bios.sha256
                      << " profile=" << firmware.console_profile << " NVM=" << firmware.nvm.sha256 << '\n';
        }
        if (std::getenv("PS2N_DIAGNOSTIC_IOP_DECODED"))
            std::cerr << "[IOP-AOT] diagnostic control: using existing decoded executor\n";
        else {
            ps2n_register_iop_modules();
            if (consoleMode) ps2n_register_console_iop_modules();
        }
        auto paths = PS2Runtime::getIoPaths();
        const auto stateRoot = stateRootArgument ? std::filesystem::absolute(path(stateRootArgument)) :
            ps2native::console_state_root(std::filesystem::absolute(path(argv[0])).parent_path() / "console");
        const auto cardRoot = stateRoot / "mc0";
        ps2native::check_memory_card_root_transition(elf.parent_path() / "mc0", cardRoot);
        paths.elfPath = elf; paths.elfDirectory = elf.parent_path();
        paths.hostRoot = paths.cdRoot = elf.parent_path();
        paths.mcRoot = cardRoot;
        paths.cdImage = browser ? std::filesystem::path{} : std::filesystem::absolute(path(argv[2]));
        PS2Runtime::setIoPaths(paths);
        std::cerr << "[storage] console=" << ps2native::path_utf8(stateRoot) << "\n";
        std::unique_ptr<ps2native::PersistentNvm> persistentNvm;
        PCSX2Audio audio;
        PS2Runtime runtime;
        // VU programs compiled by ps2n; a program started without a translation runs in the VU core. With
        // PS2N_VU_RECORD=1 it is also recorded (vu/programs.txt) as a diagnostic: preparation never reads it.
        auto vuRecordMutex = std::make_shared<std::mutex>();
        const char* vuAot = std::getenv("PS2N_VU_AOT");
        if (!vuAot || std::strcmp(vuAot, "0")) {
            ps2n_register_vu_programs();
            const char* vuRecord = std::getenv("PS2N_VU_RECORD");
            if (vuRecord && *vuRecord == '1' && elf.parent_path().filename() == "cd") {
                const auto dir = elf.parent_path().parent_path() / "vu";
                ps2native::create_directories(dir);
                const auto log = dir / "programs.txt";
                constexpr uintmax_t limit = 32 * 1024 * 1024;
                if (std::filesystem::exists(log) && std::filesystem::file_size(log) > limit)
                    throw std::runtime_error("VU program recording exceeds limit");
                auto known = std::make_shared<std::unordered_set<std::string>>();
                auto bytes = std::make_shared<uintmax_t>(0);
                std::ifstream input(log);
                for (std::string line; std::getline(input, line);) {
                    *bytes += line.size() + 1;
                    known->insert(line + '\n');
                }
                // The core reports a miss again whenever the game uploads its microcode anew. Formatting the line
                // (every word through snprintf) took ~15% of the VU1 worker in scenes running uncompiled programs,
                // so repeats are found first by their raw bytes.
                auto seen = std::make_shared<std::unordered_set<std::string>>();
                const auto record = [log, known, seen, bytes, vuRecordMutex](VU1Interpreter::Unit unit, uint32_t pc, uint32_t lo,
                                                                              const uint8_t* words, uint32_t size,
                                                                              const std::string& state) {
                    const uint32_t head[4] = {unit == VU1Interpreter::Unit::VU1 ? 1u : 0u, lo, pc, static_cast<uint32_t>(state.size())};
                    std::string key(reinterpret_cast<const char*>(head), sizeof head);
                    key.append(state).append(reinterpret_cast<const char*>(words), size);
                    {
                        const std::lock_guard lock(*vuRecordMutex);
                        if (!seen->insert(std::move(key)).second) return;
                    }
                    const auto line = ps2n_vu::record_line(head[0], lo, pc, state, words, size);
                    const std::lock_guard lock(*vuRecordMutex);
                    if (*bytes + line.size() > limit || !known->insert(line).second) return;
                    if (!std::ofstream(log, std::ios::app | std::ios::binary).write(line.data(), line.size()).flush())
                        throw std::runtime_error("Cannot append VU program");
                    *bytes += line.size();
                    if (*bytes + 64 * 1024 > limit) std::cerr << "[vu-aot] recording limit reached\n";
                };
                runtime.vu0().recordProgramMiss = record;
                runtime.vu1().recordProgramMiss = record;
            }
        } else {
            runtime.vu0().setAotEnabled(false);
            runtime.vu1().setAotEnabled(false);
        }
        // Optional VU measurements on real programs (tools/ps2n_vu_bench.cpp).
        if (const char* bench = std::getenv("PS2N_VU_BENCH"); bench && *bench)
            return ps2n_vu_bench(path(bench));
        if (const char* capture = std::getenv("PS2N_VU_CAPTURE"); capture && *capture)
            ps2n_vu_capture_start(path(capture));
        if (const char* interp = std::getenv("PS2N_VU_INTERP_LOG"); interp && *interp == '1')
            ps2n_vu_interp_log_start();
        PS2HostDevices devices{&audio};
        if (sourceFirmware) {
            const auto& nvm = sourceFirmware->nvm;
            const auto& layout = ps2native::nvm_layout_info(nvm.layout);
            const auto* hardware = ps2native::find_console_hardware(sourceFirmware->console_profile);
            if (!hardware || !hardware->mechacon) throw std::runtime_error("Console profile has no MECHACON version");
            std::array<uint8_t, 10> identity{};
            if (nvm.virtualized) ps2card::Image::secureRandom(identity);
            persistentNvm = std::make_unique<ps2native::PersistentNvm>(stateRoot, sourceFirmware->bios.sha256,
                *hardware, nvm, identity);
            devices.nvm.bytes = persistentNvm->bytes().data();
            devices.nvm.size = persistentNvm->bytes().size();
            devices.nvm.writeOwner = persistentNvm.get();
            devices.nvm.write = [](void* owner, size_t offset, const uint8_t* data, size_t size) {
                try { return static_cast<ps2native::PersistentNvm*>(owner)->write(offset, {data, size}); }
                catch (const std::exception& error) {
                    std::cerr << "[nvm] persistence failed: " << error.what() << '\n';
                    return false;
                }
            };
            std::cerr << "[nvm] source=" << (nvm.virtualized ? "virtual" : "imported")
                      << " state=" << ps2native::path_utf8(persistentNvm->path()) << '\n';
            std::copy(hardware->mechacon->version.begin(), hardware->mechacon->version.end(), devices.nvm.version.begin());
            devices.nvm.modelName = layout.model_name;
            devices.nvm.ilinkId = layout.ilink_id;
            devices.nvm.consoleId = layout.console_id;
            for (unsigned area = 0; area < ps2native::kNvmConfigAreas; ++area) {
                devices.nvm.configOffset[area] = layout.config[area].offset;
                devices.nvm.configBlocks[area] = layout.config[area].blocks;
            }
        }
        ps2SetHostDevices(&runtime, &devices);
        struct DetachDevices {
            PS2Runtime& runtime;
            PCSX2Audio& audio;
            ~DetachDevices() {
                audio.setFailureHandler(nullptr, nullptr);
                ps2SetHostDevices(&runtime, nullptr);
            }
        } detach{runtime, audio};
        audio.setFailureHandler(&runtime, [](void* owner) noexcept {
            static_cast<PS2Runtime*>(owner)->requestStop();
        });
        ps2native::keep_timer_resolution();
        if (!runtime.initialize(("ps2-native | " + elf.filename().string()).c_str())) {
            std::cerr << "PS2Recomp runtime initialization failed\n";
            return 1;
        }
        if (!runtime.loadELF(elf.string())) {
            std::cerr << "PS2Recomp could not load " << elf.string() << "\n";
            return 1;
        }
        if (const char* watch = std::getenv("PS2N_EE_HWWATCH")) {
            std::vector<std::pair<uintptr_t, uint32_t>> functions;
            for (uint32_t address = 0x100000u; address < 0x01000000u; address += 4u)
                if (runtime.hasFunction(address))
                    functions.emplace_back(reinterpret_cast<uintptr_t>(runtime.lookupFunction(address)), address);
            ps2n_hw_watch(runtime.memory().getRDRAM(), static_cast<uint32_t>(std::strtoul(watch, nullptr, 16)), std::move(functions), &runtime);
        }
        // Savestates (docs/ARCHITECTURE.md): a state belongs to the console content, this executable by its bytes;
        // a rebuilt runtime or recompiler keeps it usable while the build has code where its EE threads resume.
        // PS2N_STATE_LOAD restores one at the first safe point; PS2N_STATE_DIR takes "save NAME" / "load NAME"
        // written to <dir>/request.
        {
            std::ifstream image(elf, std::ios::binary);
            auto bytes = std::make_shared<const std::vector<uint8_t>>(std::istreambuf_iterator<char>(image),
                                                                      std::istreambuf_iterator<char>());
            ps2SetStateIdentity(elf.filename().string() + "|elf-sha256=" + ps2native::sha256_hex(*bytes));
            // Earlier states of a game named the executable and the generation receipt: the content check tells
            // whether one holds this executable. Not for the Browser, whose RAM holds whatever disc it started,
            // and whose executable has the same name in every firmware.
            if (!browser) {
                ps2AddStateIdentityPrefix(elf.filename().string() + "|");
                ps2SetStateContentCheck([bytes](PS2Runtime& loaded) { return ps2n_state_holds_elf(*bytes, loaded.memory().getRDRAM()); });
            }
        }
        if (const char* load = std::getenv("PS2N_STATE_LOAD"); load && *load) ps2RequestStateLoad(path(load));
        std::jthread stateRequests;
        if (const char* stateDir = std::getenv("PS2N_STATE_DIR"); stateDir && *stateDir) {
            stateRequests = std::jthread([root = path(stateDir)](std::stop_token stop) {
                std::filesystem::create_directories(root);
                const auto request = root / "request";
                while (!stop.stop_requested()) {
                    std::error_code ec;
                    if (std::filesystem::exists(request, ec)) {
                        std::string operation, name;
                        { std::ifstream input(request); input >> operation >> name; }
                        std::filesystem::remove(request, ec);
                        const bool safeName = !name.empty() && name.find_first_of("/\\:.") == std::string::npos;
                        if (safeName && operation == "save") ps2RequestStateSave(root / (name + ".ps2state"));
                        else if (safeName && operation == "load") ps2RequestStateLoad(root / (name + ".ps2state"));
                        else std::cerr << "[state] ignored request: " << operation << ' ' << name << '\n';
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(200));
                }
            });
        }
        if (browser) runtime.eeScheduler().setExecutableArguments({"rom0:OSDSYS"});
        if (!prepareExec) ps2n_register_ee_modules(runtime.eeScheduler());
        std::unique_ptr<ps2native::host::ConsoleSession> console;
        if (consoleMode) {
            if (!browser || prepareExec) throw std::runtime_error("Console mode requires prepared original firmware");
            console = std::make_unique<ps2native::host::ConsoleSession>(elf.parent_path().parent_path(), path(controlArgument.c_str()));
            console->attach(runtime, devices, initialDisc);
            runtime.setMissingFunctionPolicy(PS2Runtime::MissingFunctionPolicy::Stop);
        }
        std::optional<ps2native::host::DiscPrograms> discPrograms;
        if (!browser && elf.parent_path().filename() == "cd") {
            install_loaded_code_capture(elf.parent_path().parent_path());
            discPrograms.emplace(elf.parent_path().parent_path(), elf);
        }
        std::jthread diagnostics;
        const char* gsBackend = std::getenv("PS2N_GS_BACKEND");
        const char* gsMode = std::getenv("PS2N_GS_MODE");
        const bool enhanced = gsMode && std::strcmp(gsMode, "enhanced") == 0;
        if (gsMode && !enhanced && std::strcmp(gsMode, "fidelity") != 0)
            throw std::runtime_error("PS2N_GS_MODE must be fidelity or enhanced");
        // paraLLEl-GS is the default; PS2N_GS_BACKEND=cpu selects the CPU rasterizer (also the default for a GS dump).
        const bool parallel = gsBackend ? std::strcmp(gsBackend, "parallel") == 0 :
            ps2n_parallel_gs_available() && !std::getenv("PS2N_GS_PCSX2_DUMP");
        if (gsBackend && !parallel && std::strcmp(gsBackend, "cpu") != 0)
            throw std::runtime_error("PS2N_GS_BACKEND must be cpu or parallel");
        if (enhanced && !parallel) throw std::runtime_error("Enhanced requires the optional paraLLEl-GS device");
        if (parallel)
            runtime.gs().setRasterBackend(ps2n_parallel_gs(runtime.memory().gs(), enhanced,
                stateRoot / "cache" / "parallel-gs-pipelines.bin"));
        if (!parallel && (std::getenv("PS2N_GS_TRACE") || std::getenv("PS2N_GS_COMPARE")))
            runtime.gs().setRasterBackend(std::make_unique<TracingBackend>());
        if (const char* dump = std::getenv("PS2N_GS_PCSX2_DUMP")) {
            if (parallel) throw std::runtime_error("PS2N_GS_PCSX2_DUMP records the CPU backend stream");
            const char* at = std::getenv("PS2N_GS_PCSX2_DUMP_AT");
            const char* frames = std::getenv("PS2N_GS_PCSX2_DUMP_FRAMES");
            runtime.gs().setRasterBackend(ps2n_pcsx2_gs_dump(runtime.memory().gs(), dump,
                at ? std::strtoull(at, nullptr, 10) : 0, frames ? std::strtoull(frames, nullptr, 10) : 8));
        }
        if (std::getenv("PS2N_GS_TRACE")) {
            diagnostics = std::jthread([&](std::stop_token stop) { trace_gs(runtime, stop); });
        } else if (std::getenv("PS2N_PERF_TRACE")) {
            diagnostics = std::jthread([&](std::stop_token stop) { trace_progress(runtime, stop); });
        }
        struct SdlPad {
            SdlPad() { ps2native::host::startSdlPad(); }
            ~SdlPad() { ps2native::host::stopSdlPad(); }
        } sdlPad;
        std::jthread padInput;
        if (const char* inputPath = std::getenv("PS2N_TEST_PAD_INPUT")) {
            if (!*inputPath) throw std::runtime_error("PS2N_TEST_PAD_INPUT requires a file path");
            const bool keepConnected = std::getenv("PS2N_TEST_PAD_CONNECTED") != nullptr;
            padInput = std::jthread([input = path(inputPath), keepConnected](std::stop_token stop) {
                struct RestorePad {
                    ~RestorePad() { ps2_stubs::clearPadOverrideState(); }
                } restore;
                std::optional<ps2native::testing::PadInput> previous;
                bool first = true;
                while (!stop.stop_requested()) {
                    std::ifstream file(input);
                    if (!file) {
                        std::error_code error;
                        if (!std::filesystem::exists(input, error) && !error) break;
                        // A writer may briefly deny reads; only removal ends the channel.
                    }
                    const auto state = ps2native::testing::readPadInput(file);
                    file.close();
                    if (first || state != previous) {
                        ps2native::testing::applyPadInput(state, keepConnected);
                        if (state) {
                            std::fprintf(stderr, "[pad-test] buttons=%04x lx=%02x ly=%02x rx=%02x ry=%02x\n",
                                         unsigned(state->buttons), unsigned(state->lx), unsigned(state->ly),
                                         unsigned(state->rx), unsigned(state->ry));
                        } else {
                            std::fprintf(stderr, "[pad-test] invalid input; host pad restored\n");
                        }
                        previous = state;
                        first = false;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                }
                std::fprintf(stderr, "[pad-test] input ended; host pad restored\n");
            });
        }
#ifdef PS2N_ACHIEVEMENTS
        native_ra::Session achievements;
        struct ClearFieldObserver {
            ~ClearFieldObserver() { ps2SetHostFieldObserver({}); }
        } clearFieldObserver;
        auto selectDisc = [&](const std::filesystem::path& image) {
            ps2SetHostFieldObserver({});
            achievements.stop();
            if (image.empty() || prepareExec || std::getenv("PS2N_PREPARE_EXEC")) return;
            achievements.start(ps2native::achievement_console, ps2native::path_utf8(image).c_str());
            ps2SetHostFieldObserver([&] {
                achievements.frame({runtime.memory().getRDRAM(), PS2_RAM_SIZE,
                                    ps2GetScratchpadHostPtr(), PS2_SCRATCHPAD_SIZE});
            });
        };
        if (!browser) selectDisc(paths.cdImage);
#endif
        bool initializeSystem = true;
        for (;;) try {
            runtime.run(initializeSystem);
            for (const auto* vu : {&runtime.vu0(), &runtime.vu1()})
                std::cerr << "[vu-aot] " << (vu == &runtime.vu0() ? "vu0" : "vu1") << " programs=" << vu->aotPrograms
                          << " compiled pairs=" << vu->aotPairs << " interpreted pairs=" << vu->interpretedPairs
                          << " slice-end pairs=" << vu->budgetPairs << '\n';
            ps2n_vu_interp_log_print();
            break;
        } catch (const ps2native::host::ConsoleResetRequest&) {
            if (!console) throw;
            ps2_stubs::mcFlushStorage();
            ps2SetEeMissingCodeHook({});
            const auto mediaPaths = PS2Runtime::getIoPaths();
#ifdef PS2N_ACHIEVEMENTS
            selectDisc({});
#endif
            runtime.resetConsole();
            if (!runtime.loadELF(elf.string())) throw std::runtime_error("RESET could not reload the original OSDSYS");
            auto paths = PS2Runtime::getIoPaths();
            paths.cdRoot = mediaPaths.cdRoot; paths.cdImage = mediaPaths.cdImage;
            PS2Runtime::setIoPaths(paths);
            runtime.eeScheduler().setExecutableArguments({"rom0:OSDSYS"});
            initializeSystem = true;
            std::cerr << "[console:reset] original firmware reloaded in the same runtime\n";
        } catch (const GuestExecutableRequest& request) {
            if (console && request.syscall == 6) {
                console->loadExecutable(runtime, request);
#ifdef PS2N_ACHIEVEMENTS
                selectDisc(console->activeContent().empty() ? std::filesystem::path{} : PS2Runtime::getIoPaths().cdImage);
#endif
                if (console->activeContent().empty()) ps2SetEeMissingCodeHook({});
                else install_loaded_code_capture(console->activeContent());
                initializeSystem = false;
                continue;
            }
            if (discPrograms && request.syscall == 6) {
                discPrograms->loadExecutable(runtime, request);
                initializeSystem = false;
                continue;
            }
            if (request.syscall == 7 && sourceFirmware && sourceFirmware->unpacked) {
                const auto& image = *sourceFirmware->unpacked;
                const auto entry = request.arguments[0];
                const auto* ram = runtime.memory().getRDRAM();
                ps2native::verify_ee_payload(image, entry, std::span(ram, PS2_RAM_SIZE));
                const auto identity = ps2native::sha256_hex(image.bytes);
                std::cerr << "[guest-exec:verified] sha256=" << identity << " bytes=" << image.bytes.size()
                          << " base=" << image.load_address << " entry=" << entry << '\n';
                if (prepareExec || std::getenv("PS2N_PREPARE_EXEC")) {
                    const auto prepared = elf.parent_path().parent_path();
                    if (elf.parent_path().filename() != "cd" || prepared.filename() != "bios-" + sourceFirmware->bios.sha256)
                        throw std::runtime_error("Executable preparation requires a revision-isolated prepared content directory");
                    const auto directory = prepared / "exec";
                    ps2native::create_directories(directory);
                    const auto binary = directory / (identity + ".bin");
                    if (!std::filesystem::exists(binary) || ps2native::sha256_file(binary) != identity)
                        ps2native::write_file_atomically(binary, image.bytes);
                    const auto metadata = "ps2n-exec-image-v1\nsha256=" + identity +
                        "\nparent_sha256=" + sourceFirmware->bios.sha256 +
                        "\nload_address=" + std::to_string(image.load_address) +
                        "\nsize=" + std::to_string(image.bytes.size()) + "\nentry=" + std::to_string(entry) + "\n";
                    ps2native::write_file_atomically(directory / "current.txt",
                        std::span(reinterpret_cast<const std::uint8_t*>(metadata.data()), metadata.size()));
                    std::cerr << "[guest-exec:prepared] sha256=" << identity << '\n';
                    if (prepareExec) break;
                }
            }
            throw;
        }
        // The guest joined. Drain before storage and graphics teardown, and
        // still flush the cards if the final audio submission fails.
        audio.finishOutput();
        ps2_stubs::mcFlushStorage();
        audio.checkOutput();
    } catch (const std::exception& error) {
        std::cerr << "ps2n-game: " << error.what() << "\n";
        std::cerr.flush();
        std::_Exit(1);
    }
    // Device/session destructors have run after the guest thread joined.
    std::cout.flush();
    std::cerr.flush();
    std::_Exit(0);
}

#ifdef _WIN32
int wmain(int argc, wchar_t** wide) {
    try {
        std::vector<std::string> arguments;
        for (int i = 0; i < argc; ++i) {
            const auto value = std::filesystem::path(wide[i]).u8string();
            arguments.emplace_back(value.begin(), value.end());
        }
        std::vector<char*> pointers;
        for (auto& value : arguments) pointers.push_back(value.data());
        pointers.push_back(nullptr);
        return run_game(argc, pointers.data());
    } catch (const std::exception& error) {
        std::cerr << "ps2n-game: " << error.what() << '\n';
        return 1;
    }
}
#else
int main(int argc, char** argv) { return run_game(argc, argv); }
#endif
