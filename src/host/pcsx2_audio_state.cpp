// SPU2 savestate: the guest-visible state of PCSX2's SPU2 as kzspu2 runs it, field by field. The field list and
// the post-load fixups follow PCSX2's SPU2/spu2freeze.cpp, which kzspu2 does not compile. This file reads PCSX2's
// (renamed) globals, so it is compiled with kzspu2's flags and forced include.
// SPDX-License-Identifier: GPL-3.0+

#include "pcsx2_audio.h"
#include "kzspu2.h"
#include "ps2x/iop/state_io.h"

#include <array>
#include <cstddef>
#include <stdexcept>

extern float DCFilterIn[2], DCFilterOut[2]; // kzspu2.cpp

namespace {
constexpr uint64_t kNoPointer = ~uint64_t{0};
constexpr uint32_t kNoCacheLine = ~uint32_t{0};
constexpr uint32_t kDmaRegs[2] = {0x10c0, 0x1500}; // IOP DMA4/7 MADR, BCR, CHCR, TADR

// spu2sys.cpp keeps has_to_call_irq_dma[] file-static. CheckDMAProgress() consumes both flags when a core's DMA
// interrupt counter expires, raising each flagged core's SPU2 IRQ through Spdif.Info. Run that path on scratch
// state (no elapsed sample, no transfer, no host callback), read the flags from Spdif.Info, and put back
// everything it touched. The flags are left clear.
std::array<bool, 2> takeIrqDmaFlags() {
    alignas(V_Core) u8 cores[sizeof(Cores)];
    std::memcpy(cores, Cores, sizeof(Cores));
    const V_SPDIF spdif = Spdif;
    const u64 cycle = psxRegs.cycle, clocks = lClocks;
    u8 dma[2][16];
    for (int c = 0; c < 2; ++c) std::memcpy(dma[c], &iopHw[kDmaRegs[c]], 16);
    const auto host = kzspu2::g_host;
    const u32 irqCount = kzspu2::g_irqCount;

    kzspu2::g_host.irq = nullptr;
    kzspu2::g_host.dmaComplete = nullptr;
    psxRegs.cycle = lClocks = 1; // TimeUpdate(1) mixes nothing
    Spdif.Info = 0;
    for (auto& core : Cores) { core.IRQEnable = true; core.DMAICounter = 0; }
    Cores[0].DMAICounter = 1;      // expires at cycle 1
    Cores[0].LastClock = 0;
    Cores[0].AdmaInProgress = true; // leaves MADR alone
    Cores[0].AutoDMACtrl = 1;       // skips FinishDMAwrite/read
    Cores[0].ReadSize = 0;
    HW_DMA4_CHCR = 0;               // no DMA-end callback
    kzspu2Advance(1);
    const std::array<bool, 2> flags{(Spdif.Info & 4) != 0, (Spdif.Info & 8) != 0};

    std::memcpy(Cores, cores, sizeof(Cores));
    Spdif = spdif;
    psxRegs.cycle = cycle;
    lClocks = clocks;
    for (int c = 0; c < 2; ++c) std::memcpy(&iopHw[kDmaRegs[c]], dma[c], 16);
    kzspu2::g_host = host;
    kzspu2::g_irqCount = irqCount;
    return flags;
}

uint32_t cacheLineOf(const s16* buffer) {
    if (!buffer) return kNoCacheLine;
    const auto offset = reinterpret_cast<const u8*>(buffer) - offsetof(PcmCacheEntry, Sampledata) -
                        reinterpret_cast<const u8*>(pcm_cache_data);
    const auto line = static_cast<size_t>(offset) / sizeof(PcmCacheEntry);
    if (offset < 0 || line >= pcm_BlockCount || pcm_cache_data[line].Sampledata != buffer)
        throw std::runtime_error("SPU2 voice buffer outside the ADPCM cache");
    return static_cast<uint32_t>(line);
}
} // namespace

void PCSX2Audio::saveState(ps2x::state::Writer& out) {
    // Every kzspu2 entry point ends with FlushBlock(), so no staged PCM exists between calls. The output ring,
    // the SDL stream and the frame counters are host output, not console state.
    const auto ramOffset = [&](const u16* pointer) {
        if (!pointer) return kNoPointer;
        const auto offset = reinterpret_cast<const u8*>(pointer) - iopRam_;
        if (!iopRam_ || offset < 0 || static_cast<uint64_t>(offset) > iopRamSize_)
            throw std::runtime_error("SPU2 DMA pointer outside IOP RAM");
        return static_cast<uint64_t>(offset);
    };
    struct Pointers { u16 *dma, *dmar; s16* voice[24]; } pointers[2];
    for (int c = 0; c < 2; ++c) {
        pointers[c].dma = Cores[c].DMAPtr;
        pointers[c].dmar = Cores[c].DMARPtr;
        for (int v = 0; v < 24; ++v) pointers[c].voice[v] = Cores[c].Voices[v].SBuffer;
    }
    const auto irqDma = takeIrqDmaFlags();
    for (int c = 0; c < 2; ++c)
        if (irqDma[c]) SetIrqCallDMA(c);

    out.bytes(spu2regs, sizeof(spu2regs));
    out.bytes(_spu2mem, sizeof(_spu2mem));
    {
        // Host pointers are written as IOP RAM offsets and ADPCM cache lines; the core images hold none.
        struct Restore {
            Pointers (&pointers)[2];
            ~Restore() {
                for (int c = 0; c < 2; ++c) {
                    Cores[c].DMAPtr = pointers[c].dma;
                    Cores[c].DMARPtr = pointers[c].dmar;
                    for (int v = 0; v < 24; ++v) Cores[c].Voices[v].SBuffer = pointers[c].voice[v];
                }
            }
        } restore{pointers};
        for (auto& core : Cores) {
            core.DMAPtr = core.DMARPtr = nullptr;
            for (auto& voice : core.Voices) voice.SBuffer = nullptr;
        }
        out.bytes(Cores, sizeof(Cores));
    }
    for (int c = 0; c < 2; ++c) {
        out.pod(ramOffset(pointers[c].dma));
        out.pod(ramOffset(pointers[c].dmar));
        // A voice inside an ADPCM block reads its decoded samples from the cache; keep them, as the cache
        // itself is not saved.
        for (const s16* buffer : pointers[c].voice) {
            out.pod(cacheLineOf(buffer));
            if (buffer) out.bytes(buffer, sizeof(PcmCacheEntry::Sampledata));
        }
    }
    out.pod(Spdif);
    out.pod(OutPos);
    out.pod(InputPos);
    out.pod(Cycles);
    out.pod(PlayMode);
    out.pod(lClocks);
    out.bytes(DCFilterIn, sizeof(DCFilterIn));
    out.bytes(DCFilterOut, sizeof(DCFilterOut));
    out.pod(psxRegs.cycle);
    out.bytes(psxCounters, sizeof(psxCounters));
    out.pod(psxNextDeltaCounter);
    out.pod(psxNextStartCounter);
    for (const auto base : kDmaRegs) out.bytes(&iopHw[base], 16);
    out.pod(irqDma);
    out.pod(events_);
}

void PCSX2Audio::loadState(ps2x::state::Reader& in) {
    primeOutput();
    idleUntil_ = 0;
    // Only host PCM from the abandoned timeline is invalid. The restored
    // guest state supplies the next sample. Keep the diagnostic counters.
    kzspu2SkipFrames(kzspu2AvailableFrames());
    takeIrqDmaFlags(); // clear this process's flags
    in.bytes(spu2regs, sizeof(spu2regs));
    in.bytes(_spu2mem, sizeof(_spu2mem));
    in.bytes(Cores, sizeof(Cores));
    // The ADPCM cache describes the old SPU2 memory: drop it, as PCSX2 does on load.
    for (auto& line : pcm_cache_data) line.Validated = false;
    for (auto& core : Cores) {
        for (u16** pointer : {&core.DMAPtr, &core.DMARPtr}) {
            const auto offset = in.pod<uint64_t>();
            if (offset == kNoPointer) continue;
            if (!iopRam_ || offset > iopRamSize_) throw std::runtime_error("SPU2 savestate DMA pointer outside IOP RAM");
            *pointer = reinterpret_cast<u16*>(iopRam_ + offset);
        }
        for (auto& voice : core.Voices) {
            const auto line = in.pod<uint32_t>();
            if (line == kNoCacheLine) continue;
            if (line >= pcm_BlockCount) throw std::runtime_error("SPU2 savestate voice buffer out of range");
            voice.SBuffer = pcm_cache_data[line].Sampledata;
            in.bytes(voice.SBuffer, sizeof(PcmCacheEntry::Sampledata));
        }
    }
    in.pod(Spdif);
    in.pod(OutPos);
    in.pod(InputPos);
    in.pod(Cycles);
    in.pod(PlayMode);
    in.pod(lClocks);
    in.bytes(DCFilterIn, sizeof(DCFilterIn));
    in.bytes(DCFilterOut, sizeof(DCFilterOut));
    in.pod(psxRegs.cycle);
    in.bytes(psxCounters, sizeof(psxCounters));
    in.pod(psxNextDeltaCounter);
    in.pod(psxNextStartCounter);
    for (const auto base : kDmaRegs) in.bytes(&iopHw[base], 16);
    const auto irqDma = in.pod<std::array<bool, 2>>();
    for (int c = 0; c < 2; ++c)
        if (irqDma[c]) SetIrqCallDMA(c);
    in.pod(events_);
}
