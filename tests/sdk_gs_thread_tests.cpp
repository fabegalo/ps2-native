// The GS raster thread must leave VRAM, readbacks and transfers identical to
// the synchronous CPU backend for the same call sequence.
#include "gs_async_backend.h"
#include "runtime/gs/gs_cpu_backend.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/gs/gs_packet_thread.h"
#include "runtime/ps2_memory.h"
#include <atomic>
#include <chrono>
#include <cstring>
#include <future>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {
class HeldPresentation final : public GSRasterBackend {
public:
    std::promise<void> entered, release;
    std::shared_future<void> released = release.get_future().share();
    std::atomic<int> writes{0};
    bool failWrites = false, failPresent = false;
    int writesAwaited = 0; // nonzero: the frame is captured at once, and Present waits for this many writes
    void Initialize(uint8_t*, uint32_t) override {}
    void Reset() override {}
    void Submit(const GSPrimitiveBatch&) override {}
    void LoadClut(const GSTex0Reg&, const GSTexClutReg&) override {}
    void BeginTransfer(const GSTransferCommand&) override {}
    void UploadImage(const uint8_t*, uint32_t) override {}
    void Flush() override {}
    void TextureFlush() override {}
    void Sync(GSSyncReason) override {}
    PresentationFrame Present(const GSPresentationRequest& request) override {
        if (writesAwaited) {
            request.captured();
            const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (writes < writesAwaited && std::chrono::steady_clock::now() < limit) std::this_thread::yield();
            return {};
        }
        entered.set_value();
        released.wait();
        if (failPresent) throw std::runtime_error("present");
        return {};
    }
    bool ClearFramebuffer(const GSContext&, uint32_t) override { return false; }
    uint32_t ConsumeLocalToHostBytes(uint8_t*, uint32_t) override { return 0; }
    uint32_t ReadVram(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) const override { return 0; }
    void WriteVram(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override {
        if (failWrites) throw std::runtime_error("write");
        ++writes;
    }
    void SnapshotVram(std::vector<uint8_t>& out) const override { out.clear(); }
    GSTransferSnapshot GetTransferSnapshot() const override { return {}; }
};

void check(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
}

GSPrimitiveBatch sprite(unsigned psm, bool filtered, bool blend, uint16_t x1) {
    GSPrimitiveBatch batch{};
    batch.vertexCount = 2;
    auto& state = batch.state;
    state.prim.type = GS_PRIM_SPRITE;
    state.prim.tme = true;
    state.prim.fst = true;
    state.prim.abe = blend;
    state.linearFilter = filtered;
    state.textureWidth = state.textureHeight = 512;
    auto& ctx = state.context;
    ctx.frame = {1, 10, 0, 0};
    ctx.zbuf.zmask = true;
    ctx.scissor = {0, 639, 0, 511};
    ctx.test = 1u << 17;
    ctx.alpha = 0x44;
    ctx.tex0.tbp0 = 0x2000;
    ctx.tex0.tbw = 8;
    ctx.tex0.psm = psm;
    ctx.tex0.cbp = 0x1000;
    ctx.tex0.cld = 1;
    ctx.tex0.tcc = 1;
    batch.vertices[1].x = x1;
    batch.vertices[1].y = 512;
    batch.vertices[1].u = 500 * 16;
    batch.vertices[1].v = 400 * 16;
    batch.vertices[1].r = 180;
    batch.vertices[1].g = 90;
    batch.vertices[1].b = 45;
    batch.vertices[1].a = 128;
    return batch;
}

// Drives one backend through draws, a host->local upload, direct writes and a
// readback that must observe every earlier command.
std::vector<uint32_t> drive(GSRasterBackend& backend) {
    std::vector<uint32_t> reads;
    for (unsigned psm : {0u, 19u, 20u})
        for (bool filtered : {false, true})
            for (bool blend : {false, true}) {
                const auto batch = sprite(psm, filtered, blend, static_cast<uint16_t>(320 + psm * 8));
                backend.LoadClut(batch.state.context.tex0, batch.state.texclut);
                backend.TextureFlush();
                backend.Submit(batch);
                reads.push_back(backend.ReadVram(0, 0, 10, 100 + psm, 200));
            }
    GSTransferCommand upload{};
    upload.bitbltbuf.dbp = 0x3000;
    upload.bitbltbuf.dbw = 1;
    upload.bitbltbuf.dpsm = 0;
    upload.trxreg.rrw = 16;
    upload.trxreg.rrh = 16;
    upload.direction = 0;
    backend.BeginTransfer(upload);
    std::vector<uint8_t> pixels(16 * 16 * 4);
    for (size_t i = 0; i < pixels.size(); ++i) pixels[i] = static_cast<uint8_t>(i * 7);
    backend.UploadImage(pixels.data(), static_cast<uint32_t>(pixels.size()));
    for (uint32_t i = 0; i < 64; ++i) backend.WriteVram(0, 0x3800, 1, i, i / 8, 0xA5000000u | i);
    reads.push_back(backend.ReadVram(0, 0x3000, 1, 5, 7));
    reads.push_back(backend.ReadVram(0, 0x3800, 1, 9, 1));
    reads.push_back(backend.GetTransferSnapshot().totalPixels);
    backend.Sync(GSSyncReason::DebugReadback);
    return reads;
}

std::vector<uint8_t> seeded() {
    std::vector<uint8_t> vram(4 * 1024 * 1024);
    uint32_t seed = 0x12345678;
    for (auto& byte : vram) { seed = seed * 1664525u + 1013904223u; byte = seed >> 24; }
    return vram;
}

// Uploads that overlap the ones before them, so a lost or reordered packet shows in VRAM: 4 pixels each, and
// now and then a large one. The register writes in front keep the decoding slower than the posting.
std::vector<uint8_t> uploadPacket(uint32_t index) {
    const bool large = index % 1500 == 0;
    const uint64_t width = large ? 512 : 4, height = large ? 248 : 1;
    const uint64_t x = large ? 0 : index % 61, y = large ? 0 : (index / 7) % 64;
    const uint64_t qwords = width * height / 4;
    std::vector<uint64_t> words{256 | 1ull << 60, 0xE};
    for (uint32_t i = 0; i < 256; ++i) words.insert(words.end(), {i, 0x3D}); // FOGCOL
    words.insert(words.end(), {4 | 1ull << 60, 0xE,
        (large ? 0x2000ull << 32 | 8ull << 48 : 0x3000ull << 32 | 2ull << 48), 0x50, x << 32 | y << 48, 0x51, width | height << 32, 0x52, 0, 0x53,
        qwords | 1ull << 15 | 2ull << 58, 0});
    for (uint64_t i = 0; i < qwords * 2; ++i) words.push_back((index + 1) * 0x9E3779B97F4A7C15ull + i);
    std::vector<uint8_t> packet(words.size() * 8);
    std::memcpy(packet.data(), words.data(), packet.size());
    return packet;
}

// Packets posted to the packet thread, faster than it decodes them and after pauses, leave what decoding them in
// place leaves.
void packetThread() {
    constexpr uint32_t packets = 6000;
    std::vector<std::vector<uint8_t>> uploads; // made first: posting must outrun the decoding and fill the queue
    for (uint32_t i = 0; i < packets; ++i) uploads.push_back(uploadPacket(i));
    const auto pixels = [&](bool threaded) {
        GS gs;
        GSRegisters registers{};
        std::vector<uint8_t> vram(4 * 1024 * 1024);
        gs.init(vram.data(), static_cast<uint32_t>(vram.size()), &registers);
        for (uint32_t i = 0; i < packets; ++i) {
            auto packet = uploads[i];
            if (!threaded) {
                gs.processGIFPacket(packet.data(), static_cast<uint32_t>(packet.size()));
                continue;
            }
            if (i % 2) ps2gspackets::post(gs, packet);
            else ps2gspackets::post(gs, packet.data(), static_cast<uint32_t>(packet.size()));
            if (i % 4000 == 3999) ps2gspackets::wait(gs);
            if (i % 2000 == 1999) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        if (threaded) ps2gspackets::wait(gs);
        std::vector<uint32_t> out;
        for (uint32_t y = 0; y < 96; ++y)
            for (uint32_t x = 0; x < 128; ++x) out.push_back(gs.ReadVram(0, 0x3000, 2, x, y));
        if (threaded) ps2gspackets::shutdown(gs);
        return out;
    };
    const auto expected = pixels(false);
    check(expected != std::vector<uint32_t>(expected.size()), "The uploads did not reach VRAM");
    check(pixels(true) == expected, "GS packet thread lost or reordered packets");
}
}

int main() try {
    packetThread();
    // A later draw must not reach the backend during scanout, after its display registers were latched. The
    // thread that sends it goes on: only the GS command queue waits.
    {
        GS frontend;
        GSRegisters registers{};
        auto vram = seeded();
        frontend.init(vram.data(), static_cast<uint32_t>(vram.size()), &registers);
        auto backend = std::make_unique<HeldPresentation>();
        auto* held = backend.get();
        auto entered = held->entered.get_future();
        frontend.setRasterBackend(std::move(backend));
        frontend.WriteVram(0, 0, 1, 0, 0, 1);
        auto presentation = std::async(std::launch::async, [&] { frontend.latchHostPresentationFrame(); });
        entered.wait();
        const int before = held->writes;
        auto producer = std::async(std::launch::async, [&] { frontend.WriteVram(0, 0, 1, 0, 0, 0x12345678); });
        const bool blocked = producer.wait_for(std::chrono::seconds(5)) != std::future_status::ready;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        const int during = held->writes;
        held->release.set_value();
        presentation.get();
        producer.get();
        (void)frontend.ReadVram(0, 0, 1, 0, 0);
        check(before == 1, "A presentation started before the earlier GS writes");
        check(during == 1, "Later GS writes overtook a latched presentation");
        check(!blocked, "A presentation blocked the thread that sends GS commands");
        check(held->writes == 2, "A GS write sent during a presentation was lost");
    }
    // Errors reach the presenting thread, and neither leaves the GS thread or the presenter waiting.
    for (const bool present : {false, true}) {
        auto backend = std::make_unique<HeldPresentation>();
        auto* held = backend.get();
        (present ? held->failPresent : held->failWrites) = true;
        held->release.set_value();
        GSAsyncBackend async(std::move(backend));
        if (!present) async.WriteVram(0, 0, 1, 0, 0, 1);
        bool failed = false;
        try {
            async.MarkPresentation();
            (void)async.PresentAtMark({});
        } catch (const std::runtime_error&) { failed = true; }
        check(failed, "A GS failure did not reach the presenting thread");
        if (present) {
            async.WriteVram(0, 0, 1, 0, 0, 1);
            async.Sync(GSSyncReason::DebugReadback);
            check(held->writes == 1, "The GS thread stopped after a failed presentation");
        }
    }
    // Once the backend has the frame, the GS thread runs the next commands while the presenter still waits for pixels.
    {
        auto backend = std::make_unique<HeldPresentation>();
        auto* held = backend.get();
        GSAsyncBackend async(std::move(backend));
        for (int frame = 1; frame <= 3; ++frame) {
            held->writesAwaited = frame;
            async.MarkPresentation();
            async.WriteVram(0, 0, 1, 0, 0, 1);
            (void)async.PresentAtMark({});
            check(held->writes == frame, "A captured frame still held the GS thread");
        }
    }
    // Session startup may configure the default CPU renderer, but must keep an attached backend across resets.
    {
        GS frontend;
        auto vram = seeded();
        frontend.init(vram.data(), static_cast<uint32_t>(vram.size()));
        check(!frontend.hasSelectedRasterBackend(), "Default GS backend treated as host-selected");
        frontend.setRasterBackend(std::make_unique<GSCpuBackend>());
        frontend.reset();
        check(frontend.hasSelectedRasterBackend(), "GS reset forgot the selected backend");
        frontend.setRasterBackend(nullptr);
        check(!frontend.hasSelectedRasterBackend(), "Default GS selection was not restored");
    }
    auto syncVram = seeded();
    GSCpuBackend sync;
    sync.Initialize(syncVram.data(), static_cast<uint32_t>(syncVram.size()));
    const auto syncReads = drive(sync);

    auto asyncVram = seeded();
    std::vector<uint8_t> snapshot;
    std::vector<uint32_t> asyncReads;
    {
        GSAsyncBackend async(std::make_unique<GSCpuBackend>());
        async.Initialize(asyncVram.data(), static_cast<uint32_t>(asyncVram.size()));
        const auto start = std::chrono::steady_clock::now();
        asyncReads = drive(async);
        async.SnapshotVram(snapshot);
        std::cout << "async_ms=" << std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start).count() << '\n';
    }
    check(asyncReads == syncReads, "GS thread readbacks differ from the synchronous backend");
    check(asyncVram == syncVram, "GS thread VRAM differs from the synchronous backend");
    check(snapshot.size() == asyncVram.size() && std::memcmp(snapshot.data(), asyncVram.data(), snapshot.size()) == 0,
          "GS thread snapshot misses queued commands");

    // A burst larger than the queue bounds must block the producer, not drop work.
    auto burstVram = seeded();
    {
        GSAsyncBackend async(std::make_unique<GSCpuBackend>());
        async.Initialize(burstVram.data(), static_cast<uint32_t>(burstVram.size()));
        for (uint32_t i = 0; i < 70000; ++i) async.WriteVram(0, 0x3C00, 4, i % 256, (i / 256) % 256, i);
        check(async.ReadVram(0, 0x3C00, 4, 69999 % 256, (69999 / 256) % 256) == 69999u, "Bounded queue dropped writes");
    }
    // Threads that wait for different points of the queue each wake up once theirs is reached, while another posts.
    {
        auto backend = std::make_unique<HeldPresentation>();
        auto* held = backend.get();
        GSAsyncBackend async(std::move(backend));
        std::vector<std::future<bool>> waiting;
        for (int thread = 0; thread < 4; ++thread)
            waiting.push_back(std::async(std::launch::async, [&] {
                for (int i = 0; i < 5000; ++i) {
                    const int before = held->writes;
                    async.WriteVram(0, 0, 1, 0, 0, 1);
                    (void)async.ReadVram(0, 0, 1, 0, 0);
                    if (held->writes <= before) return false;
                }
                return true;
            }));
        const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        for (auto& done : waiting)
            if (done.wait_until(limit) != std::future_status::ready) {
                std::cerr << "FAIL a thread waiting for the GS queue was never woken\n";
                std::_Exit(1); // the threads cannot be joined
            }
        for (auto& done : waiting) check(done.get(), "A GS queue wait ended before its commands ran");
        check(held->writes == 20000, "Concurrent GS writes were lost");
    }
    std::cout << "PASS GS thread: VRAM, readbacks, transfers and bounded queue match the synchronous backend\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << "FAIL " << error.what() << '\n';
    return 1;
}
