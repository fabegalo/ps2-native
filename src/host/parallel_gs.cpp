#include "parallel_gs.h"
#include <fstream>
#include <iterator>
#include "runtime/gs/gs_cpu_backend.h"
#include "runtime/ps2_memory.h"
#include <cstring>
#include <algorithm>
#include <cstdlib>
#include <cstdio>
#include <stdexcept>
#include <string>
#ifdef PS2N_PARALLEL_GS
#include "gs_command_backend.h"
#include "gs_interface.hpp"
#include "context.hpp"
#include "fence.hpp"
#include "thread_id.hpp"
#include <mutex>
#include <iostream>

namespace {
class ParallelBackend final : public GSRasterBackend, public GSCommandBackend {
    struct DeviceLock : std::lock_guard<std::recursive_mutex> {
        explicit DeviceLock(std::recursive_mutex& mutex) : std::lock_guard<std::recursive_mutex>(mutex) {
            // EE and presentation use one serialized Granite command-pool index.
            Util::register_thread_index(0);
        }
    };
    static constexpr uint32_t vramSize = 4 * 1024 * 1024;
    const GSRegisters& registers_;
    bool enhanced_;
    std::filesystem::path pipelineCache_;
    mutable std::recursive_mutex mutex_;
    Vulkan::Context context_;
    Vulkan::Device device_;
    ParallelGS::GSInterface gpu_;
    GSCpuBackend memory_;
    uint8_t* vram_ = nullptr;
    Vulkan::BufferHandle readback_;
    bool directHwreg_ = false;
    bool localTransfer_ = false;
    bool hostUpload_ = false;
    GSTransferSnapshot upload_{};
    uint64_t uploadBits_ = 0;
    uint32_t uploadBpp_ = 32;
    uint64_t lastTraceTick_ = ~uint64_t(0);

    void readMemory() const {
        std::memcpy(vram_, const_cast<ParallelGS::GSInterface&>(gpu_).map_vram_read(0, vramSize), vramSize);
    }
    void writeMemory() {
        std::memcpy(gpu_.map_vram_write(0, vramSize), vram_, vramSize);
        gpu_.end_vram_write(0, vramSize);
    }
public:
    ParallelBackend(const GSRegisters& registers, bool enhanced, std::filesystem::path pipelineCache)
        : registers_(registers), enhanced_(enhanced), pipelineCache_(std::move(pipelineCache)) {
        if (!Vulkan::Context::init_loader(nullptr)) throw std::runtime_error("Vulkan loader unavailable");
        context_.set_num_thread_indices(1);
        if (!context_.init_instance_and_device(nullptr, 0, nullptr, 0,
            Vulkan::CONTEXT_CREATION_ENABLE_PUSH_DESCRIPTOR_BIT |
            Vulkan::CONTEXT_CREATION_ENABLE_DESCRIPTOR_HEAP_BIT |
            Vulkan::CONTEXT_CREATION_ENABLE_DESCRIPTOR_BUFFER_BIT))
            throw std::runtime_error("paraLLEl-GS Vulkan device initialization failed");
        device_.set_context(context_);
        device_.init_frame_contexts(2);
        // gpu_.init precompiles thousands of ubershader variants; reuse the previous session's pipelines.
        // Granite rejects a cache from another GPU/driver (UUID) or a corrupt one (hash) and starts fresh.
        std::vector<uint8_t> cache;
        if (std::ifstream file{pipelineCache_, std::ios::binary})
            cache.assign(std::istreambuf_iterator<char>(file), {});
        if (!device_.init_pipeline_cache(cache.data(), cache.size()))
            throw std::runtime_error("paraLLEl-GS pipeline cache creation failed");
        ParallelGS::GSOptions options{};
        options.super_sampling = enhanced ? ParallelGS::SuperSampling::X4 : ParallelGS::SuperSampling::X1;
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
        std::cout << "[ps2n-gpu] paraLLEl-GS Vulkan " << device_.get_gpu_properties().deviceName
                  << " mode=" << (enhanced ? "Enhanced" : "Fidelity") << '\n';
    }
    ~ParallelBackend() override {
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
        gpu_.flush();
        device_.wait_idle();
        readMemory();
        gpu_.reset_context_state();
        memory_.Reset();
        directHwreg_ = false;
        localTransfer_ = false;
        hostUpload_ = false;
        writeMemory();
    }
    void submitGsPacket(const uint8_t* data, uint32_t size) override {
        DeviceLock lock(mutex_);
        // The frontend parses every packet from a tag boundary and drops what a
        // last tag lacks (PATH2 sends an IMAGE tag alone, then re-tags its data).
        // paraLLEl-GS keeps tag state across calls, so give it the same view.
        const uint32_t whole = ps2n_whole_gif_tags(data, size);
        gpu_.gif_transfer(0, data, whole);
        if (size - whole < 16) return;
        uint64_t tag[2];
        std::memcpy(tag, data + whole, sizeof tag);
        const uint32_t loops = ps2n_gif_loops_in(tag[0], size - whole - 16);
        tag[0] = (tag[0] & ~0x7fffull) | loops;
        gpu_.gif_transfer(0, tag, sizeof tag);
        gpu_.gif_transfer(0, data + whole + 16, ps2n_gif_payload_bytes(tag[0]));
    }
    void writeGsRegister(uint8_t address, uint64_t value) override {
        DeviceLock lock(mutex_);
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
        localTransfer_ = command.direction == 2;
        // The CPU helper only packs FIFO data and tracks transfer progress; never rasterizes.
        if (command.direction == 1) readMemory();
        auto bookkeeping = command;
        if (bookkeeping.direction == 2) bookkeeping.direction = 3;
        memory_.BeginTransfer(bookkeeping);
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
                gpu_.gif_transfer(0, tag, sizeof tag);
                gpu_.gif_transfer(0, data + offset, bytes);
                offset += bytes;
            }
        }
        directHwreg_ = false;
        if (!hostUpload_) return memory_.UploadImage(data, size);
        if (upload_.direction != 0) return;
        uploadBits_ += uint64_t(size) * 8;
        upload_.copiedPixels = uint32_t(std::min<uint64_t>(upload_.totalPixels, uploadBits_ / uploadBpp_));
        if (upload_.copiedPixels == upload_.totalPixels) upload_ = {};
    }
    void Flush() override { DeviceLock lock(mutex_); gpu_.flush(); }
    void Sync(GSSyncReason reason) override {
        DeviceLock lock(mutex_);
        gpu_.flush();
        if (reason == GSSyncReason::Finish || reason == GSSyncReason::Reset) device_.wait_idle();
    }
    PresentationFrame Present(const GSPresentationRequest& request) override {
        DeviceLock lock(mutex_);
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
        info.dst_stage = VK_PIPELINE_STAGE_2_COPY_BIT;
        info.dst_access = VK_ACCESS_2_TRANSFER_READ_BIT;
        info.high_resolution_scanout = enhanced_;
        // A frame-mode interlaced game (INT=1, FFMD=0) draws every line each frame; scanning out half of
        // them per field combs on motion, and two circuits blended over one buffer are field-blur filters.
        info.force_progressive = true;
        info.anti_blur = true;
        auto scanout = gpu_.vsync(info);
        PresentationFrame frame;
        if (scanout.image) {
            frame.width = scanout.image->get_width();
            frame.height = scanout.image->get_height();
            frame.displayFbp = frame.sourceFbp = (request.pmode & 1 ? request.dispfb1 : request.dispfb2) & 0x1ff;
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
            completion->wait();
            const void* pixels = device_.map_host_buffer(*readback_, Vulkan::MEMORY_ACCESS_READ_BIT);
            if (!pixels) throw std::runtime_error("GS scanout mapping failed");
            std::memcpy(frame.pixels.data(), pixels, frame.pixels.size());
            device_.unmap_host_buffer(*readback_, Vulkan::MEMORY_ACCESS_READ_BIT);
            // CRT output is opaque; GS framebuffer alpha must not become window transparency.
            for (size_t i = 3; i < frame.pixels.size(); i += 4)
                frame.pixels[i] = 255;
        }
        scanout.image.reset();
        device_.next_frame_context();
        ps2n_trace_scanout(frame, request);
        if (std::getenv("PS2N_GS_TRACE") && (lastTraceTick_ == ~uint64_t(0) || request.vsyncTick >= lastTraceTick_ + 60)) {
            lastTraceTick_ = request.vsyncTick;
            std::printf("[ps2n-scanout] guest=%llu smode1=%llx smode2=%llx pmode=%llx %ux%u enhanced=%d\n",
                static_cast<unsigned long long>(request.vsyncTick),
                static_cast<unsigned long long>(values[1]), static_cast<unsigned long long>(request.smode2),
                static_cast<unsigned long long>(request.pmode), frame.width, frame.height, enhanced_);
            std::fflush(stdout);
        }
        return frame;
    }
    bool ClearFramebuffer(const GSContext& context, uint32_t rgba) override {
        DeviceLock lock(mutex_);
        readMemory();
        const bool result = memory_.ClearFramebuffer(context, rgba);
        if (result) writeMemory();
        return result;
    }
    uint32_t ConsumeLocalToHostBytes(uint8_t* dst, uint32_t size) override {
        DeviceLock lock(mutex_);
        return memory_.ConsumeLocalToHostBytes(dst, size);
    }
    uint32_t ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const override {
        DeviceLock lock(mutex_);
        readMemory();
        return memory_.ReadVram(psm, base, bw, x, y);
    }
    void WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value) override {
        DeviceLock lock(mutex_);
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
    static const char* from = std::getenv("PS2N_GS_SHOT_FROM"); // first guest vsync to capture
    static uint64_t nextShot = from ? std::strtoull(from, nullptr, 10) : 0;
    static const bool trace = std::getenv("PS2N_GS_COMPARE") != nullptr;
    const bool capture = shots && frame && request.vsyncTick >= nextShot && shotCount < 12;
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
        nextShot = request.vsyncTick + 90;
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
    std::printf("[ps2n-frame] guest=%llu size=%ux%u rgb=%llx lit=%zu pmode=%llx smode2=%llx dispfb1=%llx display1=%llx\n",
        static_cast<unsigned long long>(request.vsyncTick), frame.width, frame.height,
        static_cast<unsigned long long>(hash), lit, static_cast<unsigned long long>(request.pmode),
        static_cast<unsigned long long>(request.smode2), static_cast<unsigned long long>(request.dispfb1),
        static_cast<unsigned long long>(request.display1));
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
