#include "parallel_gs.h"
#include <fstream>
#include <iterator>
#include "runtime/gs/gs_cpu_backend.h"
#include "runtime/ps2_memory.h"
#include <cstring>
#include <bit>
#include <cstddef>
#include <algorithm>
#include <cstdlib>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <array>
#include <set>
#ifdef PS2N_PARALLEL_GS
#include "gs_command_backend.h"
#include "gs_interface.hpp"
#include "gs_dump_generator.hpp"
#include "context.hpp"
#include "fence.hpp"
#include "gs_direct.h"
#include "gs_enhanced.h"
#include "thread_id.hpp"
#include "ps2x/iop/state_io.h"
#include <chrono>
#include <mutex>
#include <iostream>

namespace {
class ParallelBackend final : public GSRasterBackend, public GSCommandBackend {
    struct DeviceLock : std::unique_lock<std::recursive_mutex> {
        explicit DeviceLock(std::recursive_mutex& mutex) : std::unique_lock<std::recursive_mutex>(mutex) {
            // EE and presentation use one serialized Granite command-pool index.
            Util::register_thread_index(0);
        }
    };
    static constexpr uint32_t vramSize = 4 * 1024 * 1024;
    // Each submission takes one, and a scene has several: with two the GS thread stood waiting for the GPU.
    static constexpr unsigned frameContexts = 4;
    const GSRegisters& registers_;
    bool enhanced_;
    std::filesystem::path pipelineCache_;
    mutable std::recursive_mutex mutex_;
    Vulkan::Context context_;
    Vulkan::Device device_;
    std::unique_ptr<GsDirect> direct_;
    std::unique_ptr<GsEnhanced> effects_;
    bool highResolution_ = false;
    using Clock = std::chrono::steady_clock;
    const bool profile_ = std::getenv("PS2N_GS_HITCH_LOG") != nullptr;
    unsigned reports_ = 0;
    Clock::time_point previous_{};
    mutable Clock::duration reads_{}, uploads_{}, waits_{};
    mutable unsigned readCount_ = 0, uploadCount_ = 0;
    ParallelGS::GSInterface gpu_;
    GSCpuBackend memory_;
    uint8_t* vram_ = nullptr;
    Vulkan::BufferHandle readback_;
    std::vector<uint8_t> retiredPixels_; // Presentation thread only.
    bool directHwreg_ = false;
    bool localTransfer_ = false;
    bool hostUpload_ = false;
    GSTransferSnapshot upload_{};
    uint64_t uploadBits_ = 0;
    uint32_t uploadBpp_ = 32;
    // Savestate inputs: the latched transfer, the bytes an unfinished host->local transfer has received
    // (paraLLEl-GS keeps its copy private) and the local->host FIFO taken from the CPU helper.
    GSTransferCommand transfer_{};
    std::vector<uint8_t> uploadData_;
    std::vector<uint8_t> fifo_;
    size_t fifoRead_ = 0;
    static inline ParallelBackend* stateOwner_ = nullptr;
    static ParallelBackend& stateOwner() {
        if (!stateOwner_) throw std::runtime_error("paraLLEl-GS savestate without an active device");
        return *stateOwner_;
    }
    uint64_t lastTraceTick_ = ~uint64_t(0);
    const bool traceGif_ = std::getenv("PS2N_GS_TRACE") || std::getenv("PS2N_GIF_TRACE");
    uint64_t traceGifTags_[4]{};
    uint64_t traceImageBytes_ = 0, traceIncompletePackets_ = 0;
    uint64_t traceBitbltbuf_ = 0, traceTrxreg_ = 0, traceHwregWords_ = 0, traceHwregNonzero_ = 0;
    std::set<std::array<uint64_t, 3>> traceTransfers_;
    const std::filesystem::path capturePath_ = [] {
#ifdef _WIN32
        const wchar_t* path = _wgetenv(L"PS2N_GS_CAPTURE");
        if (!path || !*path) return std::filesystem::path{};
        auto absolute = std::filesystem::absolute(path).native();
        if (absolute.starts_with(L"\\\\?\\")) return std::filesystem::path(absolute);
        if (absolute.starts_with(L"\\\\")) return std::filesystem::path(L"\\\\?\\UNC\\" + absolute.substr(2));
        return std::filesystem::path(L"\\\\?\\" + absolute);
#else
        const char* path = std::getenv("PS2N_GS_CAPTURE");
        return path ? std::filesystem::u8path(path) : std::filesystem::path{};
#endif
    }();
    std::ofstream capture_;
    bool captureDone_ = false;
    uint64_t captureTick_ = 0;
    unsigned captureFrames_ = 0;

    void stopCapture(const char* reason) {
        if (!capture_.is_open()) return;
        capture_.close();
        captureDone_ = true;
        std::fprintf(stderr, "[ps2n-gs-capture] incomplete: %s; partial file retained\n", reason);
    }
    void captureWrite(const void* data, size_t size) {
        if (!capture_.is_open()) return;
        if (capture_.tellp() < 0 || uint64_t(capture_.tellp()) + size > 64u * 1024u * 1024u) {
            stopCapture("64 MiB limit reached");
            return;
        }
        if (!capture_.write(static_cast<const char*>(data), std::streamsize(size))) stopCapture("write failed");
    }
    void sendPacket(const void* data, uint32_t size) {
        gpu_.gif_transfer(0, data, size);
        if (!capture_.is_open() || !size) return;
        const uint8_t header[] = {0, 0}; // Transfer, original GIF path.
        captureWrite(header, sizeof(header));
        captureWrite(&size, sizeof(size));
        captureWrite(data, size);
    }
    void captureBoundary(const GSPresentationRequest& request) {
        if (capturePath_.empty() || captureDone_) return;
        auto partial = capturePath_; partial += ".partial";
        if (!capture_.is_open()) {
            auto trigger = capturePath_; trigger += ".trigger";
            if (!std::filesystem::exists(trigger)) return;
            captureDone_ = true;
            if (std::filesystem::exists(capturePath_) || std::filesystem::exists(partial)) {
                std::fprintf(stderr, "[ps2n-gs-capture] output already exists; not overwritten\n");
                return;
            }
            bool initialized;
            {
                ParallelGS::GSDumpGenerator initial;
#ifdef _WIN32
                auto* output = _wfopen(partial.c_str(), L"wb");
#else
                auto* output = std::fopen(partial.c_str(), "wb");
#endif
                initialized = initial.init_file(output, vramSize, gpu_);
            }
            if (!initialized) {
                std::fprintf(stderr, "[ps2n-gs-capture] initial state could not be recorded\n");
                return;
            }
            capture_.open(partial, std::ios::binary | std::ios::app);
            if (!capture_) {
                std::fprintf(stderr, "[ps2n-gs-capture] append failed\n");
                return;
            }
            captureDone_ = false;
            captureTick_ = request.vsyncTick;
            std::fprintf(stderr, "[ps2n-gs-capture] started at vsync %llu\n",
                         static_cast<unsigned long long>(captureTick_));
            return;
        }
        if (captureTick_ == request.vsyncTick) return;
        captureTick_ = request.vsyncTick;
        const uint8_t registers = 3;
        captureWrite(&registers, sizeof(registers));
        const auto& state = gpu_.get_priv_register_state();
        captureWrite(&state, sizeof(state));
        const uint8_t vsync[] = {1, static_cast<uint8_t>(request.vsyncTick & 1u)};
        captureWrite(vsync, sizeof(vsync));
        if (capture_.is_open() && ++captureFrames_ == 2) {
            capture_.close();
            captureDone_ = true;
            if (capture_.fail()) {
                std::fprintf(stderr, "[ps2n-gs-capture] close failed; partial file retained\n");
                return;
            }
            std::filesystem::rename(partial, capturePath_);
            std::fprintf(stderr, "[ps2n-gs-capture] completed: 2 frames, %llu bytes\n",
                         static_cast<unsigned long long>(std::filesystem::file_size(capturePath_)));
        }
    }

    void traceRegister(uint8_t address, uint64_t value) {
        if (address == GS_REG_BITBLTBUF) traceBitbltbuf_ = value;
        else if (address == GS_REG_TRXREG) traceTrxreg_ = value;
        else if (address == GS_REG_HWREG) {
            ++traceHwregWords_;
            traceHwregNonzero_ += value != 0;
        } else if (address == GS_REG_TRXDIR && traceTransfers_.size() < 64 &&
                   traceTransfers_.insert({traceBitbltbuf_, traceTrxreg_, value}).second) {
            std::printf("[ps2n-gif-xfer] bitbltbuf=%llx trxreg=%llx dir=%llu\n",
                static_cast<unsigned long long>(traceBitbltbuf_), static_cast<unsigned long long>(traceTrxreg_),
                static_cast<unsigned long long>(value));
            if (traceTransfers_.size() == 64) std::puts("[ps2n-gif-xfer] 64-shape limit reached; further shapes omitted");
        }
    }

    void readMemory(size_t offset = 0, size_t size = vramSize) const {
        auto start = profile_ ? Clock::now() : Clock::time_point{};
        std::memcpy(vram_ + offset, const_cast<ParallelGS::GSInterface&>(gpu_).map_vram_read(offset, size), size);
        if (profile_) { reads_ += Clock::now() - start; ++readCount_; }
    }
    // A local->host transfer needs the pages under its source rectangle. Asking for all of VRAM would wait for
    // every draw of the frame and copy 4 MiB, for a game that samples a few pixels of the screen each frame.
    void readTransferSource(const GSTransferCommand& command) const {
        const auto& source = command.bitbltbuf;
        const auto pages = ps2n_gs_page_span(source.sbp, source.sbw, source.spsm, command.trxpos.ssax,
                                             command.trxpos.ssay, command.trxreg.rrw, command.trxreg.rrh);
        if (!pages.count) return;
        const uint32_t beforeWrap = std::min(pages.count, ps2n_gs_pages - pages.first);
        readMemory(size_t(pages.first) * ps2n_gs_page_bytes, size_t(beforeWrap) * ps2n_gs_page_bytes);
        if (beforeWrap < pages.count) readMemory(0, size_t(pages.count - beforeWrap) * ps2n_gs_page_bytes);
    }
    void writeMemory() {
        auto start = profile_ ? Clock::now() : Clock::time_point{};
        std::memcpy(gpu_.map_vram_write(0, vramSize), vram_, vramSize);
        gpu_.end_vram_write(0, vramSize);
        if (profile_) { uploads_ += Clock::now() - start; ++uploadCount_; }
    }
    void takeFifo(std::vector<uint8_t>& out) {
        out.resize(memory_.GetTransferSnapshot().localToHostPendingBytes);
        if (!out.empty()) memory_.ConsumeLocalToHostBytes(out.data(), uint32_t(out.size()));
    }

    // Savestates (EE thread, at a safe point after the runtime drained the GS queue). Privileged registers
    // are not stored: Present() rewrites every field paraLLEl-GS reads from GSRegisters before each vsync.
    // Field by field where structs have padding, so equal states give equal bytes.
    static constexpr uint32_t stateVersion = 1;
    static constexpr size_t registerBytes = offsetof(ParallelGS::RegisterState, cached_cbp) +
                                            sizeof(ParallelGS::RegisterState::cached_cbp);
    template <typename Io, typename Command> static void transferFields(Io& io, Command& c) {
        io.pod(c.bitbltbuf.sbp); io.pod(c.bitbltbuf.sbw); io.pod(c.bitbltbuf.spsm);
        io.pod(c.bitbltbuf.dbp); io.pod(c.bitbltbuf.dbw); io.pod(c.bitbltbuf.dpsm);
        io.pod(c.trxpos.ssax); io.pod(c.trxpos.ssay); io.pod(c.trxpos.dsax); io.pod(c.trxpos.dsay);
        io.pod(c.trxpos.dir); io.pod(c.trxreg.rrw); io.pod(c.trxreg.rrh); io.pod(c.direction);
    }
    template <typename Io, typename Snapshot> static void snapshotFields(Io& io, Snapshot& s) {
        io.pod(s.x); io.pod(s.y); io.pod(s.totalPixels); io.pod(s.copiedPixels); io.pod(s.direction);
        io.pod(s.localToHostPendingBytes);
    }
    void saveState(ps2x::state::Writer& out) {
        DeviceLock lock(mutex_);
        if (!vram_) throw std::runtime_error("paraLLEl-GS savestate before Initialize");
        gpu_.flush();
        device_.wait_idle();
        readMemory();
        out.pod(stateVersion);
        out.bytes(vram_, vramSize);
        out.bytes(&gpu_.get_register_state(), registerBytes);
        for (uint32_t path = 0; path < 4; ++path) out.pod(gpu_.get_gif_path(path));
        transferFields(out, transfer_);
        out.pod(directHwreg_);
        out.pod(localTransfer_);
        out.pod(hostUpload_);
        snapshotFields(out, upload_);
        out.pod(uploadBits_);
        out.pod(uploadBpp_);
        out.podVector(uploadData_);
        out.podVector(fifo_);
        out.pod(uint64_t(fifoRead_));
    }
    void loadState(ps2x::state::Reader& in) {
        using ParallelGS::RegisterAddr;
        DeviceLock lock(mutex_);
        if (!vram_) throw std::runtime_error("paraLLEl-GS savestate before Initialize");
        if (in.pod<uint32_t>() != stateVersion) throw std::runtime_error("paraLLEl-GS savestate version mismatch");
        stopCapture("savestate loaded during capture");
        in.bytes(vram_, vramSize);
        ParallelGS::RegisterState registers;
        in.bytes(&registers, registerBytes);
        ParallelGS::GIFPath paths[4];
        for (auto& path : paths) in.pod(path);
        transferFields(in, transfer_);
        in.pod(directHwreg_);
        in.pod(localTransfer_);
        in.pod(hostUpload_);
        snapshotFields(in, upload_);
        in.pod(uploadBits_);
        in.pod(uploadBpp_);
        in.podVector(uploadData_);
        in.podVector(fifo_);
        fifoRead_ = size_t(in.pod<uint64_t>());
        if (fifoRead_ > fifo_.size() || uploadData_.size() % 8)
            throw std::runtime_error("paraLLEl-GS savestate transfer data is corrupt");

        gpu_.flush();
        device_.wait_idle();
        gpu_.write_register(RegisterAddr::TRXDIR, uint64_t(3)); // ends this session's transfer before VRAM changes
        gpu_.reset_context_state();
        writeMemory();
        gpu_.write_register(RegisterAddr::TEXFLUSH, uint64_t(0));
        auto& live = gpu_.get_register_state();
        live = registers;
        // The CLUT buffer is GPU-private: reload it from the restored VRAM through the last TEX0 of each context
        // that requested a load, the active context last. Exact unless the palette's VRAM changed since then.
        const uint32_t active = registers.prim.desc.CTXT;
        for (uint32_t context : {active ^ 1u, active}) {
            auto tex0 = registers.ctx[context].tex0;
            if (!tex0.desc.CLD) continue;
            tex0.desc.CLD = ParallelGS::TEX0Bits::CLD_LOAD;
            gpu_.write_register(context ? RegisterAddr::TEX0_2 : RegisterAddr::TEX0_1, tex0.bits);
        }
        if (hostUpload_ && upload_.direction == 0) {
            // Resume the unfinished host->local transfer: latch it again and replay the bytes it received.
            live.bitbltbuf.desc.SBP = transfer_.bitbltbuf.sbp;
            live.bitbltbuf.desc.SBW = transfer_.bitbltbuf.sbw;
            live.bitbltbuf.desc.SPSM = transfer_.bitbltbuf.spsm;
            live.bitbltbuf.desc.DBP = transfer_.bitbltbuf.dbp;
            live.bitbltbuf.desc.DBW = transfer_.bitbltbuf.dbw;
            live.bitbltbuf.desc.DPSM = transfer_.bitbltbuf.dpsm;
            live.trxpos.desc.SSAX = transfer_.trxpos.ssax;
            live.trxpos.desc.SSAY = transfer_.trxpos.ssay;
            live.trxpos.desc.DSAX = transfer_.trxpos.dsax;
            live.trxpos.desc.DSAY = transfer_.trxpos.dsay;
            live.trxpos.desc.DIR = transfer_.trxpos.dir;
            live.trxreg.desc.RRW = transfer_.trxreg.rrw;
            live.trxreg.desc.RRH = transfer_.trxreg.rrh;
            gpu_.write_register(RegisterAddr::TRXDIR, uint64_t(0));
            size_t offset = 0;
            while (uploadData_.size() - offset >= 16) {
                const auto bytes = std::min<size_t>((uploadData_.size() - offset) & ~size_t(15), 0x7fff * 16);
                const uint64_t tag[2] = {uint64_t(bytes / 16) | (2ull << 58), 0};
                gpu_.gif_transfer(0, tag, sizeof tag);
                gpu_.gif_transfer(0, uploadData_.data() + offset, bytes);
                offset += bytes;
            }
            if (offset < uploadData_.size()) {
                uint64_t word;
                std::memcpy(&word, uploadData_.data() + offset, sizeof word);
                gpu_.write_register(RegisterAddr::HWREG, word);
            }
        }
        live = registers;
        for (uint32_t path = 0; path < 4; ++path) gpu_.get_gif_path(path) = paths[path];
        gpu_.clobber_register_state();
        gpu_.flush();
        if (effects_) effects_->reset();
        // The CPU helper's transfer bookkeeping follows from the last command; its FIFO copy lives in fifo_.
        memory_.Reset();
        auto bookkeeping = transfer_;
        if (bookkeeping.direction == 2) bookkeeping.direction = 3;
        memory_.BeginTransfer(bookkeeping);
        std::vector<uint8_t> replaced;
        takeFifo(replaced);
    }
public:
    ParallelBackend(const GSRegisters& registers, bool enhanced, std::filesystem::path pipelineCache)
        : registers_(registers), enhanced_(enhanced), pipelineCache_(std::move(pipelineCache)) {
        if (!Vulkan::Context::init_loader(nullptr)) throw std::runtime_error("Vulkan loader unavailable");
        context_.set_num_thread_indices(1);
        const auto* mode = std::getenv("PS2N_GS_DIRECT");
        if (mode && std::strcmp(mode, "1") && std::strcmp(mode, "0"))
            throw std::runtime_error("PS2N_GS_DIRECT must be 0 or 1");
        const bool direct = mode && *mode == '1';
        const char* instanceExtensions[] = {VK_KHR_SURFACE_EXTENSION_NAME, direct ? GsSurface::extension() : nullptr};
        const char* swapchain = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
        if (!context_.init_instance_and_device(direct ? instanceExtensions : nullptr, direct ? 2 : 0,
            direct ? &swapchain : nullptr, direct ? 1 : 0,
            Vulkan::CONTEXT_CREATION_ENABLE_PUSH_DESCRIPTOR_BIT |
            Vulkan::CONTEXT_CREATION_ENABLE_DESCRIPTOR_HEAP_BIT |
            Vulkan::CONTEXT_CREATION_ENABLE_DESCRIPTOR_BUFFER_BIT))
            throw std::runtime_error("paraLLEl-GS Vulkan device initialization failed");
        device_.set_context(context_);
        device_.init_frame_contexts(frameContexts);
        if (direct) {
            direct_ = std::make_unique<GsDirect>(context_, device_);
            std::cerr << "[ps2n-gpu] direct presentation via " << instanceExtensions[1] << '\n';
        }
        // gpu_.init precompiles thousands of ubershader variants; reuse the previous session's pipelines.
        // Granite rejects a cache from another GPU/driver (UUID) or a corrupt one (hash) and starts fresh.
        std::vector<uint8_t> cache;
        if (std::ifstream file{pipelineCache_, std::ios::binary})
            cache.assign(std::istreambuf_iterator<char>(file), {});
        if (!device_.init_pipeline_cache(cache.data(), cache.size()))
            throw std::runtime_error("paraLLEl-GS pipeline cache creation failed");
        ParallelGS::GSOptions options{};
        options.super_sampling = enhanced ? GsEnhanced::sampling() : ParallelGS::SuperSampling::X1;
        // Precompiling every variant saturated eight CPU cores throughout the GoW menu, even with a saved cache.
        // Compile used pipelines on demand; the upstream override still enables bulk precompilation with "0".
        if (!std::getenv("PGS_SKIP_COMPILATION_TASKS")) {
#ifdef _WIN32
            _putenv_s("PGS_SKIP_COMPILATION_TASKS", "1");
#else
            setenv("PGS_SKIP_COMPILATION_TASKS", "1", 0);
#endif
        }
        if (!gpu_.init(&device_, options)) throw std::runtime_error("paraLLEl-GS requirements unavailable");
        if (options.super_sampling > gpu_.max_sampling())
            throw std::runtime_error("Requested GS SSAA exceeds the device limit");
        highResolution_ = options.super_sampling >= ParallelGS::SuperSampling::X4;
        if (enhanced) {
            effects_ = std::make_unique<GsEnhanced>();
            if (effects_->active()) gpu_.set_draw_observer(effects_.get());
            else effects_.reset();
        }
        std::cout << "[ps2n-gpu] paraLLEl-GS Vulkan " << device_.get_gpu_properties().deviceName
                  << " mode=" << (enhanced ? "Enhanced" : "Fidelity")
                  << " ssaa=" << unsigned(options.super_sampling) << " effects=" << bool(effects_) << '\n';
        stateOwner_ = this;
        ps2x::state::registerHostComponent(ps2x::state::tag("GSHW"),
            [](ps2x::state::Writer& out) { stateOwner().saveState(out); },
            [](ps2x::state::Reader& in) { stateOwner().loadState(in); });
    }
    ~ParallelBackend() override {
        if (stateOwner_ == this) stateOwner_ = nullptr;
        stopCapture("session ended before two frames completed");
        gpu_.flush();
        device_.wait_idle();
        try {
            std::vector<uint8_t> cache(device_.get_pipeline_cache_size());
            if (!cache.empty() && device_.get_pipeline_cache_data(cache.data(), cache.size())) {
                std::filesystem::create_directories(pipelineCache_.parent_path());
                auto temporary = pipelineCache_;
                temporary += ".tmp";
                std::ofstream(temporary, std::ios::binary | std::ios::trunc)
                    .write(reinterpret_cast<const char*>(cache.data()), std::streamsize(cache.size()));
                std::filesystem::rename(temporary, pipelineCache_);
            }
        } catch (const std::exception& error) {
            std::cerr << "[ps2n-gpu] pipeline cache not saved: " << error.what() << std::endl;
        }
    }
    void Initialize(uint8_t* vram, uint32_t size) override {
        DeviceLock lock(mutex_);
        if (!vram || size != vramSize) throw std::runtime_error("paraLLEl-GS requires 4 MiB console VRAM");
        vram_ = vram;
        memory_.Initialize(vram, size);
        writeMemory();
    }
    void Reset() override {
        DeviceLock lock(mutex_);
        stopCapture("GS reset during capture");
        gpu_.flush();
        device_.wait_idle();
        readMemory();
        gpu_.reset_context_state();
        if (effects_) effects_->reset();
        memory_.Reset();
        directHwreg_ = false;
        localTransfer_ = false;
        hostUpload_ = false;
        transfer_ = {};
        uploadData_.clear();
        fifo_.clear();
        fifoRead_ = 0;
        writeMemory();
    }
    void submitGsPacket(const uint8_t* data, uint32_t size) override {
        DeviceLock lock(mutex_);
        // The frontend parses every packet from a tag boundary and drops what a
        // last tag lacks (PATH2 sends an IMAGE tag alone, then re-tags its data).
        // paraLLEl-GS keeps tag state across calls, so give it the same view.
        const uint32_t whole = ps2n_whole_gif_tags(data, size);
        if (traceGif_) {
            for (uint32_t offset = 0; offset < whole;) {
                uint64_t tag;
                std::memcpy(&tag, data + offset, sizeof tag);
                const auto format = (tag >> 58) & 3;
                const auto payload = ps2n_gif_payload_bytes(tag);
                ++traceGifTags_[format];
                if (format >= 2) traceImageBytes_ += payload;
                if (format == 0) {
                    uint64_t regs;
                    std::memcpy(&regs, data + offset + 8, sizeof regs);
                    const auto nreg = ((tag >> 60) & 15) ? ((tag >> 60) & 15) : 16;
                    for (uint32_t q = 0; q < payload / 16; ++q) {
                        if (((regs >> ((q % nreg) * 4)) & 15) != 0xE) continue;
                        uint64_t value, address;
                        std::memcpy(&value, data + offset + 16 + q * 16, sizeof value);
                        std::memcpy(&address, data + offset + 24 + q * 16, sizeof address);
                        traceRegister(static_cast<uint8_t>(address), value);
                    }
                }
                offset += 16 + payload;
            }
            traceIncompletePackets_ += whole != size;
        }
        sendPacket(data, whole);
        if (size - whole < 16) return;
        uint64_t tag[2];
        std::memcpy(tag, data + whole, sizeof tag);
        const uint32_t loops = ps2n_gif_loops_in(tag[0], size - whole - 16);
        tag[0] = (tag[0] & ~0x7fffull) | loops;
        sendPacket(tag, sizeof tag);
        sendPacket(data + whole + 16, ps2n_gif_payload_bytes(tag[0]));
    }
    void writeGsRegister(uint8_t address, uint64_t value) override {
        DeviceLock lock(mutex_);
        if (traceGif_ && !mirroringGsPacket()) traceRegister(address, value);
        if (capture_.is_open()) {
            const uint64_t packet[] = {1ull | (1ull << 15) | (1ull << 60), 0xe, value, address};
            const uint8_t header[] = {0, 0};
            const uint32_t size = sizeof(packet);
            captureWrite(header, sizeof(header));
            captureWrite(&size, sizeof(size));
            captureWrite(packet, size);
        }
        gpu_.write_register(static_cast<ParallelGS::RegisterAddr>(address), value);
        directHwreg_ = address == GS_REG_HWREG;
    }
    // These notifications mirror commands already delivered above, including direct writes.
    bool needsRasterNotifications() const override { return false; }
    void Submit(const GSPrimitiveBatch&) override {}
    void LoadClut(const GSTex0Reg&, const GSTexClutReg&) override {}
    void TextureFlush() override {}
    void BeginTransfer(const GSTransferCommand& command) override {
        DeviceLock lock(mutex_);
        transfer_ = command;
        uploadData_.clear();
        localTransfer_ = command.direction == 2;
        // The CPU helper only packs FIFO data and tracks transfer progress; never rasterizes.
        if (command.direction == 1) readTransferSource(command);
        if (command.direction == 1) stopCapture("GS readback is not implemented by the upstream replayer");
        auto bookkeeping = command;
        if (bookkeeping.direction == 2) bookkeeping.direction = 3;
        memory_.BeginTransfer(bookkeeping);
        fifoRead_ = 0;
        if (command.direction == 1) takeFifo(fifo_);
        else fifo_.clear();
        // Host-to-local data reaches VRAM through paraLLEl-GS; the CPU copy is replaced by readMemory()
        // before anything reads it, so uploads only count transferred pixels.
        hostUpload_ = command.direction == 0;
        if (hostUpload_) {
            upload_ = {};
            upload_.x = command.trxpos.dsax;
            upload_.y = command.trxpos.dsay;
            upload_.totalPixels = uint32_t(command.trxreg.rrw) * command.trxreg.rrh;
            upload_.direction = upload_.totalPixels ? 0 : 3;
            uploadBits_ = 0;
            switch (command.bitbltbuf.dpsm) {
            case 0x01: case 0x31: uploadBpp_ = 24; break;
            case 0x02: case 0x0a: case 0x32: case 0x3a: uploadBpp_ = 16; break;
            case 0x13: case 0x1b: uploadBpp_ = 8; break;
            case 0x14: case 0x24: case 0x2c: uploadBpp_ = 4; break;
            default: uploadBpp_ = 32; break;
            }
        }
    }
    void UploadImage(const uint8_t* data, uint32_t size) override {
        DeviceLock lock(mutex_);
        if (!mirroringGsPacket() && !directHwreg_) {
            // Native HLE image uploads have no original IMAGE tag.
            if (size % 16) throw std::runtime_error("unaligned native GS image upload");
            uint32_t offset = 0;
            while (offset < size) {
                const auto bytes = std::min<uint32_t>(size - offset, 0x7fff * 16);
                const uint64_t tag[2] = {uint64_t(bytes / 16) | (2ull << 58), 0};
                sendPacket(tag, sizeof tag);
                sendPacket(data + offset, bytes);
                offset += bytes;
            }
        }
        directHwreg_ = false;
        if (!hostUpload_) return memory_.UploadImage(data, size);
        if (upload_.direction != 0) return;
        uploadData_.insert(uploadData_.end(), data, data + size);
        uploadBits_ += uint64_t(size) * 8;
        upload_.copiedPixels = uint32_t(std::min<uint64_t>(upload_.totalPixels, uploadBits_ / uploadBpp_));
        if (upload_.copiedPixels == upload_.totalPixels) {
            upload_ = {};
            uploadData_.clear();
        }
    }
    void Flush() override { DeviceLock lock(mutex_); gpu_.flush(); }
    void Sync(GSSyncReason reason) override {
        DeviceLock lock(mutex_);
        gpu_.flush();
        if (reason == GSSyncReason::Finish || reason == GSSyncReason::Reset) {
            const auto start = profile_ ? Clock::now() : Clock::time_point{};
            device_.wait_idle();
            if (profile_) waits_ += Clock::now() - start;
        }
    }
    void recycleHostPixels(std::vector<uint8_t>& pixels) noexcept override {
        retiredPixels_.swap(pixels);
    }
    PresentationFrame Present(const GSPresentationRequest& request) override {
        auto now = [&] { return profile_ ? Clock::now() : Clock::time_point{}; };
        const auto begin = now();
        DeviceLock lock(mutex_);
        const auto locked = now();
        if (std::getenv("PS2N_GS_COMPARE") && (request.vsyncTick == 127 || request.vsyncTick == 239)) {
            readMemory();
            std::vector<uint8_t> snapshot;
            memory_.SnapshotVram(snapshot);
            ps2n_trace_vram(snapshot, request.vsyncTick);
        }
        auto& p = gpu_.get_priv_register_state();
        const uint64_t values[] = {request.pmode, registers_.smode1, request.smode2,
            registers_.srfsh, registers_.synch1, registers_.synch2, registers_.syncv,
            request.dispfb1, request.display1, request.dispfb2, request.display2,
            registers_.extbuf, registers_.extdata, registers_.extwrite, request.bgcolor};
        for (unsigned i = 0; i < 15; ++i) p.qwords_lo[2 * i] = values[i];
        p.qwords_hi[0] = registers_.csr.load(std::memory_order_acquire);
        p.qwords_hi[2] = registers_.imr;
        p.qwords_hi[8] = registers_.busdir;
        p.qwords_hi[16] = registers_.siglblid;
        ParallelGS::VSyncInfo info{};
        // CSR may already describe a later field after the GS queue drains.
        info.phase = static_cast<uint32_t>(request.vsyncTick & 1u);
        info.dst_layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        info.dst_stage = direct_ ? VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT : VK_PIPELINE_STAGE_2_COPY_BIT;
        info.dst_access = VK_ACCESS_2_TRANSFER_READ_BIT;
        info.high_resolution_scanout = highResolution_;
        // A frame-mode interlaced game (INT=1, FFMD=0) draws every line each frame; scanning out half of
        // them per field combs on motion, and two circuits blended over one buffer are field-blur filters.
        info.force_progressive = true;
        info.anti_blur = true;
        auto scanout = gpu_.vsync(info);
        if (effects_) {
            effects_->process(device_, gpu_, scanout);
            effects_->reset();
        }
        captureBoundary(request);
        const auto rendered = now();
        PresentationFrame frame;
        if (scanout.image) {
            frame.width = scanout.image->get_width();
            frame.height = scanout.image->get_height();
            frame.displayFbp = frame.sourceFbp = (request.pmode & 1 ? request.dispfb1 : request.dispfb2) & 0x1ff;
        }
        if (direct_ && request.window) {
            direct_->present(request.window, request.windowWidth, request.windowHeight, scanout.image.get());
            frame.presentedDirectly = true;
        }
        const auto presented = now();
        if (scanout.image && (!frame.presentedDirectly || std::getenv("PS2N_GS_SHOT") ||
                              std::getenv("PS2N_GS_COMPARE") || std::getenv("PS2X_PERF_LOG"))) {
            frame.pixels.swap(retiredPixels_);
            frame.pixels.resize(size_t(frame.width) * frame.height * 4);
            if (!readback_ || readback_->get_create_info().size != frame.pixels.size()) {
                Vulkan::BufferCreateInfo buffer{};
                buffer.size = frame.pixels.size();
                buffer.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
                buffer.domain = Vulkan::BufferDomain::CachedHost;
                readback_ = device_.create_buffer(buffer);
                if (!readback_) throw std::runtime_error("GS scanout readback allocation failed");
            }
            auto cmd = device_.request_command_buffer();
            cmd->copy_image_to_buffer(*readback_, *scanout.image, 0, {},
                {frame.width, frame.height, 1}, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1});
            cmd->barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
            Vulkan::Fence completion;
            device_.submit(cmd, &completion);
            if (!completion) throw std::runtime_error("GS scanout submission fence missing");
            // The copy is queued: later packets cannot reach it, so they need not wait for the pixels.
            scanout.image.reset();
            device_.next_frame_context();
            lock.unlock();
            if (request.captured) request.captured();
            const auto submitted = now();
            completion->wait();
            const auto waited = now();
            const void* pixels = device_.map_host_buffer(*readback_, Vulkan::MEMORY_ACCESS_READ_BIT);
            if (!pixels) throw std::runtime_error("GS scanout mapping failed");
            // CRT output is opaque. Set alpha while copying the mapped RGBA rows, without a
            // second pass or alignment assumptions about the mapped bytes.
            constexpr uint32_t opaque = std::endian::native == std::endian::little ? 0xff000000u : 0xffu;
            for (size_t i = 0; i < frame.pixels.size(); i += 4) {
                uint32_t rgba;
                std::memcpy(&rgba, static_cast<const uint8_t*>(pixels) + i, sizeof rgba);
                rgba |= opaque;
                std::memcpy(frame.pixels.data() + i, &rgba, sizeof rgba);
            }
            device_.unmap_host_buffer(*readback_, Vulkan::MEMORY_ACCESS_READ_BIT);
            lock.lock();
            if (profile_) waits_ += waited - submitted;
        } else {
            scanout.image.reset();
            device_.next_frame_context();
        }
        if (profile_) {
            const auto end = now();
            const auto interval = end - (previous_ == Clock::time_point{} ? begin : previous_);
            auto ms = [](Clock::duration value) { return std::chrono::duration<double, std::milli>(value).count(); };
            if (reports_ < 256 && (!reports_ || ms(interval) >= 25.0)) {
                std::fprintf(stderr, "[ps2n-hitch] tick=%llu interval=%.3f lock=%.3f scanout=%.3f present=%.3f "
                    "readback_and_retire=%.3f gpu_wait=%.3f vram_reads=%u/%.3f vram_uploads=%u/%.3f ms\n",
                    static_cast<unsigned long long>(request.vsyncTick), ms(interval), ms(locked-begin),
                    ms(rendered-locked), ms(presented-rendered), ms(end-presented), ms(waits_),
                    readCount_, ms(reads_), uploadCount_, ms(uploads_));
                if (++reports_ == 256) std::fputs("[ps2n-hitch] report limit reached\n", stderr);
            }
            previous_ = end;
            waits_ = reads_ = uploads_ = {};
            readCount_ = uploadCount_ = 0;
        }
        ps2n_trace_scanout(frame, request);
        if (traceGif_ && (lastTraceTick_ == ~uint64_t(0) || request.vsyncTick >= lastTraceTick_ + 60)) {
            lastTraceTick_ = request.vsyncTick;
            std::printf("[ps2n-scanout] guest=%llu smode1=%llx smode2=%llx pmode=%llx %ux%u enhanced=%d\n",
                static_cast<unsigned long long>(request.vsyncTick),
                static_cast<unsigned long long>(values[1]), static_cast<unsigned long long>(request.smode2),
                static_cast<unsigned long long>(request.pmode), frame.width, frame.height, enhanced_);
            std::fflush(stdout);
            std::printf("[ps2n-gif] packed=%llu reglist=%llu image=%llu image3=%llu image_bytes=%llu incomplete=%llu\n",
                static_cast<unsigned long long>(traceGifTags_[0]), static_cast<unsigned long long>(traceGifTags_[1]),
                static_cast<unsigned long long>(traceGifTags_[2]), static_cast<unsigned long long>(traceGifTags_[3]),
                static_cast<unsigned long long>(traceImageBytes_), static_cast<unsigned long long>(traceIncompletePackets_));
            std::printf("[ps2n-gif-hwreg] words=%llu nonzero=%llu\n",
                static_cast<unsigned long long>(traceHwregWords_), static_cast<unsigned long long>(traceHwregNonzero_));
        }
        return frame;
    }
    bool ClearFramebuffer(const GSContext& context, uint32_t rgba) override {
        DeviceLock lock(mutex_);
        if (!mirroringGsPacket()) stopCapture("direct framebuffer mutation outside the command stream");
        readMemory();
        const bool result = memory_.ClearFramebuffer(context, rgba);
        if (result) writeMemory();
        return result;
    }
    uint32_t ConsumeLocalToHostBytes(uint8_t* dst, uint32_t size) override {
        DeviceLock lock(mutex_);
        const auto count = uint32_t(std::min<size_t>(size, fifo_.size() - fifoRead_));
        if (!dst || !count) return 0;
        std::memcpy(dst, fifo_.data() + fifoRead_, count);
        fifoRead_ += count;
        return count;
    }
    uint32_t ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const override {
        DeviceLock lock(mutex_);
        readMemory();
        return memory_.ReadVram(psm, base, bw, x, y);
    }
    void WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value) override {
        DeviceLock lock(mutex_);
        stopCapture("direct VRAM mutation outside the command stream");
        readMemory();
        memory_.WriteVram(psm, base, bw, x, y, value);
        writeMemory();
    }
    void SnapshotVram(std::vector<uint8_t>& out) const override {
        DeviceLock lock(mutex_);
        readMemory();
        memory_.SnapshotVram(out);
    }
    GSTransferSnapshot GetTransferSnapshot() const override {
        DeviceLock lock(mutex_);
        if (hostUpload_) return upload_;
        auto snapshot = memory_.GetTransferSnapshot();
        if (localTransfer_) snapshot.copiedPixels = snapshot.totalPixels;
        snapshot.localToHostPendingBytes = fifo_.size() - fifoRead_;
        return snapshot;
    }
};
}
#endif

uint32_t ps2n_gif_payload_bytes(uint64_t tag) {
    const uint64_t loops = tag & 0x7fff, format = (tag >> 58) & 3, regs = ((tag >> 60) & 15) ? ((tag >> 60) & 15) : 16;
    return uint32_t(format == 0 ? loops * regs * 16 : format == 1 ? ((loops * regs * 8 + 15) & ~15ull) : loops * 16);
}

uint32_t ps2n_gif_loops_in(uint64_t tag, uint32_t bytes) {
    const uint64_t format = (tag >> 58) & 3, regs = ((tag >> 60) & 15) ? ((tag >> 60) & 15) : 16;
    return std::min<uint32_t>(tag & 0x7fff, uint32_t(format == 0 ? bytes / (regs * 16) : format == 1 ? bytes / (regs * 8) : bytes / 16));
}

uint32_t ps2n_whole_gif_tags(const uint8_t* data, uint32_t size) {
    uint32_t offset = 0;
    while (size - offset >= 16) {
        uint64_t tag;
        std::memcpy(&tag, data + offset, sizeof tag);
        const uint32_t payload = ps2n_gif_payload_bytes(tag);
        if (size - offset - 16 < payload) break;
        offset += 16 + payload;
    }
    return offset;
}

GsPageSpan ps2n_gs_page_span(uint32_t base, uint32_t bufferWidth, uint32_t psm, uint32_t x, uint32_t y,
                             uint32_t width, uint32_t height) {
    if (!width || !height) return {};
    uint32_t pageWidth = 64, pageHeight = 32;
    switch (psm) {
    case 0x02: case 0x0a: case 0x32: case 0x3a: pageHeight = 64; break; // 16-bit colour and depth
    case 0x13: pageWidth = 128; pageHeight = 64; break;                 // PSMT8
    case 0x14: pageWidth = pageHeight = 128; break;                     // PSMT4
    default: break;                                                     // 32 and 24 bits, and indices in their top byte
    }
    // Coordinates wrap at 2048 inside the buffer: such a rectangle is not one run of pages.
    if (x + width > 2048 || y + height > 2048) return {0, ps2n_gs_pages};
    const uint32_t stride = std::max(bufferWidth, 1u) * 64 / pageWidth;
    const uint32_t first = base / 32 + y / pageHeight * stride + x / pageWidth;
    const uint32_t last = base / 32 + (y + height - 1) / pageHeight * stride + (x + width - 1) / pageWidth +
                          (base % 32 ? 1 : 0); // an unaligned base spills into the next page
    return {first % ps2n_gs_pages, std::min(last - first + 1, ps2n_gs_pages)};
}

void ps2n_trace_vram(const std::vector<uint8_t>& vram, uint64_t tick) {
    for (size_t page = 0; page < vram.size(); page += 256 * 1024) {
        uint64_t hash = 14695981039346656037ull;
        size_t nonzero = 0;
        for (size_t i = page; i < std::min(vram.size(), page + 256 * 1024); ++i) {
            hash ^= vram[i]; hash *= 1099511628211ull;
            nonzero += vram[i] != 0;
        }
        std::printf("[ps2n-vram] guest=%llu offset=%zx hash=%llx nonzero=%zu\n",
            static_cast<unsigned long long>(tick), page, static_cast<unsigned long long>(hash), nonzero);
    }
}

void ps2n_trace_scanout(const PresentationFrame& frame, const GSPresentationRequest& request) {
    // Optional bounded captures, shared by every backend for visual comparison.
    static const char* shots = std::getenv("PS2N_GS_SHOT");
    static unsigned shotCount = 0;
    static const char* count = std::getenv("PS2N_GS_SHOT_COUNT");
    static const uint64_t shotLimit = count ? std::clamp<uint64_t>(std::strtoull(count, nullptr, 10), 1, 128) : 12;
    static const char* interval = std::getenv("PS2N_GS_SHOT_INTERVAL");
    static const uint64_t shotInterval = interval ? std::clamp<uint64_t>(std::strtoull(interval, nullptr, 10), 1, 60000) : 90;
    static const char* from = std::getenv("PS2N_GS_SHOT_FROM"); // first guest vsync to capture
    static uint64_t nextShot = from ? std::strtoull(from, nullptr, 10) : 0;
    static uint64_t previousTick = 0;
    if (request.vsyncTick < previousTick) nextShot = 0;
    previousTick = request.vsyncTick;
    static const bool trace = std::getenv("PS2N_GS_COMPARE") != nullptr;
    const bool capture = shots && frame && request.vsyncTick >= nextShot && shotCount < shotLimit;
    if (!frame || (!trace && !capture)) return;
    size_t stride = static_cast<size_t>(frame.width) * 4u;
    if (frame.pixels.size() != stride * frame.height) {
        // GSCpuBackend::CopyFrameToHostRgba uses a fixed 640x512 host allocation.
        if (frame.pixels.size() != 640u * 512u * 4u || frame.width > 640 || frame.height > 512)
            throw std::runtime_error("Unknown GS capture row layout");
        stride = 640u * 4u;
    }
    const auto anyLit = [&] {
        for (uint32_t y = 0; y < frame.height; ++y)
            for (uint32_t x = 0; x < frame.width; ++x) {
                const auto i = y * stride + x * 4u;
                if (frame.pixels[i] | frame.pixels[i + 1] | frame.pixels[i + 2]) return true;
            }
        return false;
    };
    if (capture && anyLit()) {
        const auto path = std::string(shots) + "/shot-" + std::to_string(request.vsyncTick) + ".ppm";
        if (auto* file = std::fopen(path.c_str(), "wb")) {
            std::fprintf(file, "P6\n%u %u\n255\n", frame.width, frame.height);
            std::vector<uint8_t> row(static_cast<size_t>(frame.width) * 3u);
            for (uint32_t y = 0; y < frame.height; ++y) {
                for (uint32_t x = 0; x < frame.width; ++x)
                    std::memcpy(row.data() + x * 3u, frame.pixels.data() + y * stride + x * 4u, 3);
                if (std::fwrite(row.data(), 1, row.size(), file) != row.size()) {
                    std::fclose(file);
                    throw std::runtime_error("GS capture write failed");
                }
            }
            if (std::fclose(file) != 0) throw std::runtime_error("GS capture close failed");
            ++shotCount;
            nextShot = request.vsyncTick + shotInterval;
        }
    }
    if (!trace) return;
    uint64_t hash = 14695981039346656037ull;
    size_t lit = 0;
    for (uint32_t y = 0; y < frame.height; ++y) for (uint32_t x = 0; x < frame.width; ++x) {
        const auto i = y * stride + x * 4u;
        for (unsigned c = 0; c < 3; ++c) { hash ^= frame.pixels[i + c]; hash *= 1099511628211ull; }
        lit += (frame.pixels[i] | frame.pixels[i + 1] | frame.pixels[i + 2]) != 0;
    }
    std::printf("[ps2n-frame] guest=%llu size=%ux%u rgb=%llx lit=%zu pmode=%llx smode2=%llx dispfb1=%llx display1=%llx dispfb2=%llx display2=%llx\n",
        static_cast<unsigned long long>(request.vsyncTick), frame.width, frame.height,
        static_cast<unsigned long long>(hash), lit, static_cast<unsigned long long>(request.pmode),
        static_cast<unsigned long long>(request.smode2), static_cast<unsigned long long>(request.dispfb1),
        static_cast<unsigned long long>(request.display1), static_cast<unsigned long long>(request.dispfb2),
        static_cast<unsigned long long>(request.display2));
    std::fflush(stdout);
}

bool ps2n_parallel_gs_available() {
#ifdef PS2N_PARALLEL_GS
    return true;
#else
    return false;
#endif
}

std::unique_ptr<GSRasterBackend> ps2n_parallel_gs(const GSRegisters& registers, bool enhanced,
                                                  const std::filesystem::path& pipelineCache) {
#ifdef PS2N_PARALLEL_GS
    return std::make_unique<ParallelBackend>(registers, enhanced, pipelineCache);
#else
    throw std::runtime_error("paraLLEl-GS is unavailable in this build (PS2N_PARALLEL_GS=OFF)");
#endif
}
