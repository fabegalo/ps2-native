#include "pcsx2_audio.h"
#include "kzspu2.h"
#include "ps2x/iop/state_io.h"
#include <SDL3/SDL.h>
#include <string>
#include <algorithm>
#include <cstring>
#include <cstdlib>
#include <iostream>
#include <stdexcept>

namespace {
// Audio-clock pacing: the SPU2 waits while this much PCM (~43 ms at 48 kHz) is queued.
constexpr uint32_t kTargetFrames = 2048;
std::atomic<bool> deviceActive{false};
PCSX2Audio* stateDevice = nullptr; // the active device, for the savestate component

PCSX2Audio& requireStateDevice() {
    if (!stateDevice) throw std::runtime_error("SPU2 savestate without an active SPU2 device");
    return *stateDevice;
}
}

PCSX2Audio::PCSX2Audio() {
    if (deviceActive.exchange(true)) throw std::logic_error("Only one console SPU2 may be active");
    struct ReleaseOnFailure {
        bool committed = false;
        ~ReleaseOnFailure() { if (!committed) deviceActive = false; }
    } ownership;
    trace_ = std::getenv("PS2N_DEVICE_TRACE") != nullptr || std::getenv("PS2N_AUDIO_TRACE") != nullptr;
    reportPcm_ = trace_ || std::getenv("PS2X_PERF_LOG") != nullptr;
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) throw std::runtime_error(std::string("SDL audio: ") + SDL_GetError());
    try { initializeSpu2(); }
    catch (...) { SDL_QuitSubSystem(SDL_INIT_AUDIO); throw; }
    // The SPU2 outputs signed 16-bit stereo at 48 kHz; SDL receives it unchanged.
    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "256");
    const SDL_AudioSpec spec{SDL_AUDIO_S16, 2, 48000};
    stream_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec,
        [](void* p, SDL_AudioStream* stream, int additional, int) {
            auto& device = *static_cast<PCSX2Audio*>(p);
            if (additional <= 0) return;
            int16_t buffer[512 * 2];
            for (uint32_t wanted = static_cast<uint32_t>(additional) / 4u; wanted;) {
                const auto copied = kzspu2ReadSamples(buffer, std::min<uint32_t>(wanted, 512u));
                if (!copied) {
                    device.underrunFrames_.fetch_add(wanted, std::memory_order_relaxed);
                    break;
                }
                if (!SDL_PutAudioStreamData(stream, buffer, static_cast<int>(copied * 4u)))
                    device.failOutput(OutputFailure::Submission);
                // Pair notification with the producer's predicate check, including spurious wakes.
                { std::lock_guard lock(device.pcmMutex_); }
                device.pcmConsumed_.notify_one();
                wanted -= copied;
            }
        }, this);
    if (!stream_) {
        const std::string error = SDL_GetError();
        kzspu2Shutdown();
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        throw std::runtime_error("Could not open SPU2 PCM output: " + error);
    }
    ownership.committed = true;
    if (reportPcm_) {
        SDL_AudioSpec output{};
        int frames = 0;
        const auto* driver = SDL_GetCurrentAudioDriver();
        if (SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(stream_), &output, &frames))
            std::cerr << "[SPU2] driver=" << (driver ? driver : "unknown") << " output_hz=" << output.freq
                      << " device_frames=" << frames << '\n';
    }
    stateDevice = this;
    ps2x::state::registerHostComponent(ps2x::state::tag("SPU2"),
        [](ps2x::state::Writer& out) { requireStateDevice().saveState(out); },
        [](ps2x::state::Reader& in) { requireStateDevice().loadState(in); });
}
void PCSX2Audio::initializeSpu2() {
    KzSpu2Config config;
    config.user = this;
    config.samples = [](void* p, const int16_t*, uint32_t frames) {
        auto& device = *static_cast<PCSX2Audio*>(p);
        std::unique_lock lock(device.pcmMutex_);
        // Backpressure never advances guest time or silently drops a block on a stalled device.
        if (!device.pcmConsumed_.wait_for(lock, std::chrono::milliseconds(250), [&] {
                return device.outputFailure_.load(std::memory_order_relaxed) != OutputFailure::None ||
                       kzspu2AvailableFrames() + frames <= kTargetFrames;
            }))
            device.failOutput(OutputFailure::Stalled);
        device.checkOutput();
    };
    config.irq = [](void* p) { static_cast<PCSX2Audio*>(p)->events_ |= 1u; };
    config.dmaComplete = [](void* p, int core) { static_cast<PCSX2Audio*>(p)->events_ |= 2u << core; };
    config.log = [](void*, int level, const char* text) {
        if (level) std::cerr << "[SPU2] " << text << '\n';
    };
    if (!kzspu2Init(config)) {
        throw std::runtime_error("PCSX2 SPU2 initialization failed");
    }
}
void PCSX2Audio::setFailureHandler(void* context, FailureHandler handler) {
    // Clearing waits for an in-flight notification before its session owner can be destroyed.
    std::lock_guard lock(failureMutex_);
    failureContext_ = context;
    failureHandler_ = handler;
}
void PCSX2Audio::failOutput(OutputFailure failure) noexcept {
    auto expected = OutputFailure::None;
    if (!outputFailure_.compare_exchange_strong(expected, failure)) return;
    std::lock_guard lock(failureMutex_);
    if (failureHandler_) failureHandler_(failureContext_);
}
void PCSX2Audio::checkOutput() const {
    switch (outputFailure_.load()) {
    case OutputFailure::Submission: throw std::runtime_error("SDL SPU2 PCM submission failed");
    case OutputFailure::Stalled: throw std::runtime_error("SPU2 PCM output stalled for 250 ms");
    case OutputFailure::None: break;
    }
}
PCSX2Audio::~PCSX2Audio() {
    SDL_DestroyAudioStream(stream_);
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    const auto status = kzspu2GetStatus();
    std::cerr << "[SPU2] frames=" << status.framesMixed << " dropped=" << status.framesDropped
              << " underrun=" << underrunFrames_.load() << " dma=" << status.dmaCount[0] << ',' << status.dmaCount[1]
              << " peak=" << status.peak[0] << ',' << status.peak[1] << '\n';
    kzspu2Shutdown();
    stateDevice = nullptr;
    deviceActive = false;
}
void PCSX2Audio::reset(uint8_t* ram, uint32_t size, uint64_t cycle) {
    // SDL holds this same lock while invoking the consumer. Reset requires a quiescent ring.
    {
        if (!SDL_LockAudioStream(stream_)) throw std::runtime_error(SDL_GetError());
        struct Unlock { SDL_AudioStream* stream; ~Unlock() { SDL_UnlockAudioStream(stream); } } unlock{stream_};
        if (!SDL_ClearAudioStream(stream_)) throw std::runtime_error(SDL_GetError());
        kzspu2Shutdown();
        initializeSpu2(); // Also resets the monotonic clock and both ring positions for an IOP reboot.
        kzspu2Reset(cycle);
        kzspu2SetIopRam(ram, size);
        iopRam_ = ram;
        iopRamSize_ = size;
        events_ = 0;
        underrunFrames_ = 0;
        outputFailure_ = OutputFailure::None;
    }
    if (!SDL_ResumeAudioStreamDevice(stream_)) throw std::runtime_error(SDL_GetError());
    nextTrace_ = cycle + 36864000;
    lastAdvance_ = cycle; maxAdvance_ = 0;
    traceTime_ = std::chrono::steady_clock::now();
}
uint16_t PCSX2Audio::read16(uint32_t a, uint64_t c) { return kzspu2Read16(a, c); }
void PCSX2Audio::write16(uint32_t a, uint16_t v, uint64_t c) { kzspu2Write16(a, v, c); }
void PCSX2Audio::dma(int core, uint16_t* ram, uint32_t words, uint32_t address, bool write, uint64_t c) {
    if (trace_) {
        const uint32_t base = 0x1f900000u + uint32_t(core) * 0x400u;
        const uint32_t tsa = (uint32_t(kzspu2Read16(base + 0x1a8u,c)) << 16u) | kzspu2Read16(base + 0x1aau,c);
        std::cerr << "[SPU2-dma] core=" << core << " cycle=" << c << " write=" << write
                  << " halfwords=" << words << " source=" << std::hex << address << " target=" << tsa;
        if (write) {
            std::cerr << " first=";
            for (uint32_t i=0;i<std::min(words,8u);++i) std::cerr << ram[i] << ',';
            if (words>=40u) {
                std::cerr << " at_64bytes=";
                for (uint32_t i=32;i<40;++i) std::cerr << ram[i] << ',';
            }
        }
        std::cerr << std::dec << '\n';
    }
    if (write) kzspu2DmaWrite(core, ram, words, address, c);
    else kzspu2DmaRead(core, ram, words, address, c);
}
uint32_t PCSX2Audio::madr(int core) { return kzspu2DmaMadr(core); }
void PCSX2Audio::advance(uint64_t c) {
    if (reportPcm_) {
        if (c >= lastAdvance_) maxAdvance_ = std::max(maxAdvance_, c - lastAdvance_);
        lastAdvance_ = c;
    }
    kzspu2Advance(c);
    if (reportPcm_ && c >= nextTrace_) {
        nextTrace_ = c + 36864000;
        const auto now = std::chrono::steady_clock::now();
        const auto wallMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - traceTime_).count();
        traceTime_ = now;
        const auto s = kzspu2GetStatus();
        std::cerr << "[SPU2] cycle=" << c << " frames=" << s.framesMixed
                  << " dropped=" << s.framesDropped << " dma=" << s.dmaCount[0] << ',' << s.dmaCount[1]
                  << " voices=" << s.keyedOnVoices[0] << ',' << s.keyedOnVoices[1]
                  << " attr=" << std::hex << s.coreAttr[0] << ',' << s.coreAttr[1] << std::dec
                  << " peak=" << s.peak[0] << ',' << s.peak[1]
                  << " underrun=" << underrunFrames_.load(std::memory_order_relaxed)
                  << " queued=" << kzspu2AvailableFrames() << " max_step=" << maxAdvance_
                  << " wall_ms=" << wallMs << '\n';
        maxAdvance_ = 0;
        // Per-DMA and per-voice dumps distort real-time audio measurements.
        if (!trace_) return;
        for (int core = 0; core < 2; ++core) {
            for (int voice = 0; voice < 24; ++voice) {
                const auto v = kzspu2VoiceInfo(core, voice);
                if (!v.phase) continue;
                std::cerr << "[SPU2-voice] core=" << core << " voice=" << voice << " phase=" << v.phase
                          << " start=" << std::hex << v.startA << " next=" << v.nextA << " loop=" << v.loopA
                          << " pitch=" << v.pitch << " env=" << v.envx << " volume=" << v.volL << ',' << v.volR;
                if (v.loopA <= 0x100000u - 8u) {
                    std::cerr << " loop_block=";
                    for (unsigned i = 0; i < 8; ++i) std::cerr << kzspu2Memory()[v.loopA + i] << ',';
                }
                std::cerr << std::dec << '\n';
            }
        }
    }
}
uint64_t PCSX2Audio::nextEvent() { return kzspu2NextEventCycle(); }
uint32_t PCSX2Audio::takeEvents() { const auto e = events_; events_ = 0; return e; }
