#pragma once
#include "ps2x/iop/iop_spu2.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>

struct SDL_AudioStream;
namespace ps2x::state { class Writer; class Reader; }

// One device instance belongs to one supervised console session.
class PCSX2Audio final : public ps2x::iop::IopSpu2Backend {
public:
    PCSX2Audio();
    ~PCSX2Audio() override;
    using FailureHandler = void (*)(void*) noexcept;
    void setFailureHandler(void*, FailureHandler);
    void checkOutput() const;
    void finishOutput() noexcept; // Terminal only, after the SPU2 producer has joined.
    uint64_t underrunFrames() const { return underrunFrames_.load(std::memory_order_relaxed); }
    void reset(uint8_t*, uint32_t, uint64_t) override;
    uint16_t read16(uint32_t, uint64_t) override;
    void write16(uint32_t, uint16_t, uint64_t) override;
    void dma(int, uint16_t*, uint32_t, uint32_t, bool, uint64_t) override;
    uint32_t madr(int) override;
    void advance(uint64_t) override;
    uint64_t nextEvent() override;
    uint32_t takeEvents() override;
    // Savestate (registered as host component "SPU2"); EE thread only, like every other SPU2 call.
    void saveState(ps2x::state::Writer&);
    void loadState(ps2x::state::Reader&);
private:
    enum class OutputFailure { None, Submission, Stalled };
    void failOutput(OutputFailure) noexcept;
    void initializeSpu2();
    void primeOutput();
    void startOutputIfReady(uint32_t pendingFrames);
    std::mutex pcmMutex_;
    std::condition_variable pcmConsumed_;
    std::atomic<OutputFailure> outputFailure_{OutputFailure::None};
    std::mutex failureMutex_;
    void* failureContext_ = nullptr;
    FailureHandler failureHandler_ = nullptr;
    SDL_AudioStream* stream_ = nullptr;
    uint32_t startupFrames_ = 0; // IOP thread only. Armed by reset or state load.
    std::atomic<uint64_t> underrunFrames_{0};
    uint32_t events_ = 0;
    uint64_t idleUntil_ = 0; // advance() has nothing to do before this IOP cycle; any register access or DMA clears it
    uint8_t* iopRam_ = nullptr; // from reset(); the base of the SPU2 DMA pointers
    uint32_t iopRamSize_ = 0;
    bool trace_ = false;
    bool reportPcm_ = false;
    uint64_t nextTrace_ = 36864000;
    uint64_t lastAdvance_ = 0, maxAdvance_ = 0;
    std::chrono::steady_clock::time_point traceTime_ = std::chrono::steady_clock::now();
};
