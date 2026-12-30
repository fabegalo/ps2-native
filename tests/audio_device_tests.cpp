#include "pcsx2_audio.h"
#include "kzspu2.h"
#include "emulator/core/iop_memory.h"
#include "ps2x/iop/state_io.h"
#include <SDL3/SDL_audio.h>
#include <chrono>
#include <memory>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

static void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

// The IOP advances the SPU2 a few cycles at a time, with register accesses between: each sample is mixed on its cycle.
static void samplesOnTheirCycle() {
    PCSX2Audio audio;
    ps2x::iop::detail::IopMemory memory;
    uint64_t cycle = 0;
    memory.attachSpu2(&audio, &cycle);
    memory.reset();
    while (cycle < 64 * 768) {
        cycle += 5;
        if (cycle % 1000 == 0) (void)memory.read16(0xbf90019au);
        memory.advanceSpu2();
        require(kzspu2GetStatus().framesMixed == cycle / 768, "An SPU2 sample was not mixed on its cycle");
    }
}

// Savestate: save in the middle of a DMA (pending DMA IRQ, IOP RAM pointer) with a voice inside an ADPCM block,
// run on, then restore into a reset SPU2 whose ADPCM cache holds other data and require the same state and events.
static void savestateRoundTrip() {
    PCSX2Audio audio;
    ps2x::iop::detail::IopMemory memory;
    uint64_t cycle = 0;
    memory.attachSpu2(&audio, &cycle);
    const ps2x::state::HostComponent* component = nullptr;
    for (const auto& c : ps2x::state::hostComponents())
        if (c.tag == ps2x::state::tag("SPU2")) component = &c;
    require(component, "SPU2 savestate component not registered");
    const auto save = [&] { ps2x::state::Writer out; component->save(out); return out.data(); };
    const uint32_t regs = 0xbf900000u;
    const auto fill = [&](uint32_t address, uint32_t seed) { // 64 ADPCM blocks: header 0 (no end/loop), random nibbles
        for (uint32_t i = 0; i < 256; ++i)
            memory.write32(address + i * 4u, (i & 3u) ? seed * (i + 1u) : (seed * (i + 1u)) & 0xffff0000u);
    };
    const auto dma = [&](uint32_t source, uint16_t target) { // 256 words from IOP RAM to SPU2 core 0
        memory.write16(regs + 0x1a8, 0);
        memory.write16(regs + 0x1aa, target);
        memory.write32(0x1f8010c0u, source);
        memory.write32(0x1f8010c4u, 0x00010100u);
        memory.write32(0x1f8010c8u, 0x01000201u);
    };
    const auto run = [&](int samples) {
        uint32_t events = 0;
        for (int i = 0; i < samples; ++i) { cycle += 768; events |= memory.advanceSpu2(); }
        return events;
    };
    const auto playVoice = [&](uint32_t seed) { // voice 0 plays 0x6000 at the output rate
        fill(0x11000u, seed);
        dma(0x11000u, 0x6000);
        run(32);
        require(!(memory.read32(0x1f8010c8u) & 0x01000000u), "Sample upload DMA did not finish");
        memory.write16(regs + 0x1c0, 0);
        memory.write16(regs + 0x1c2, 0x6000);
        memory.write16(regs + 0x004, 0x1000);
        memory.write16(regs + 0x000, 0x3fff);
        memory.write16(regs + 0x002, 0x3fff);
        memory.write16(regs + 0x006, 0x000f);
        memory.write16(regs + 0x008, 0x1fc0);
        memory.write16(regs + 0x1a0, 1);
        run(45); // inside an ADPCM block
    };

    memory.write16(regs + 0x19a, 0x8000);
    playVoice(0x9e3779b9u);
    fill(0x10000u, 0x85ebca6bu);
    memory.write16(regs + 0x19c, 0);
    memory.write16(regs + 0x19e, 0x5008); // IRQ inside the first DMA chunk: raised when the transfer ends
    memory.write16(regs + 0x19a, 0x8040);
    dma(0x10000u, 0x5000);
    require(memory.read32(0x1f8010c8u) & 0x01000000u, "DMA finished before the savestate");
    const auto saved = save();
    const uint64_t savedCycle = cycle;
    require(save() == saved, "Saving changed the SPU2 state");
    const auto events = run(512);
    require(events & 1u, "DMA IRQ missing after the savestate point");
    const auto expected = save();

    memory.reset(cycle); // zeroes IOP RAM and resets the SPU2
    memory.write16(regs + 0x19a, 0x8000);
    playVoice(0xc2b2ae35u); // other samples in the same ADPCM cache lines
    fill(0x10000u, 0x85ebca6bu); // the IOP RAM the pending DMA still reads (restored by the IOP state)
    require(kzspu2AvailableFrames() > 0, "Test did not queue old PCM before state load");
    ps2x::state::Reader in(saved.data(), saved.size());
    component->load(in);
    require(in.atEnd(), "SPU2 savestate not fully read");
    require(kzspu2AvailableFrames() == 0, "State load retained old PCM");
    const auto before = audio.underrunFrames();
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    require(audio.underrunFrames() == before, "State load started playback with no new samples");
    cycle = savedCycle;
    require(save() == saved, "SPU2 savestate did not round-trip");
    require(run(512) == events, "Restored SPU2 raised different events");
    require(save() == expected, "Restored SPU2 diverged from the original");
    std::puts("SPU2 savestate round trip passed");
}

// Exercise the SDL contract used by finishOutput: a flushed stream ends at
// the last converted frame, which need not coincide with the last input byte.
static void convertedTail() {
    const SDL_AudioSpec input{SDL_AUDIO_S16, 2, 48000};
    for (const int rate : {32000, 44100, 88200, 96000}) {
        const SDL_AudioSpec output{SDL_AUDIO_S16, 2, rate};
        std::unique_ptr<SDL_AudioStream, decltype(&SDL_DestroyAudioStream)> stream(
            SDL_CreateAudioStream(&input, &output), SDL_DestroyAudioStream);
        require(stream != nullptr, "Cannot create test resampler");
        int16_t pcm[70 * 2]{};
        pcm[138] = 12000;
        pcm[139] = -12000;
        require(SDL_PutAudioStreamData(stream.get(), pcm, sizeof(pcm)), "Cannot submit test PCM");
        require(SDL_FlushAudioStream(stream.get()), "Cannot flush test PCM");
        const int bytes = SDL_GetAudioStreamAvailable(stream.get());
        int16_t out[140 * 2]{};
        require(bytes > 4 && bytes <= static_cast<int>(sizeof(out)), "Bad resampled length");
        require(SDL_GetAudioStreamData(stream.get(), out, bytes - 4) == bytes - 4,
                "Converted prefix missing");
        require(SDL_GetAudioStreamAvailable(stream.get()) == 4 &&
                SDL_GetAudioStreamData(stream.get(), out, 4) == 4 && out[0] && out[1],
                "Missing final resampled stereo frame");
        require(SDL_GetAudioStreamAvailable(stream.get()) == 0, "Trailing resampled frames");
    }
}

static void pcmFinish() {
    for (const uint64_t frames : {0u, 64u, 1024u, 4096u}) {
        PCSX2Audio audio;
        ps2x::iop::detail::IopMemory memory;
        uint64_t cycle = 0;
        memory.attachSpu2(&audio, &cycle);
        memory.reset();
        cycle += frames * 768;
        memory.advanceSpu2();
        audio.finishOutput();
        const auto stopped = audio.underrunFrames();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        require(kzspu2AvailableFrames() == 0, "Session ended with unsubmitted PCM");
        require(kzspu2GetStatus().framesMixed == frames && kzspu2GetStatus().framesDropped == 0,
                "Finishing generated or discarded PCM");
        require(stopped == audio.underrunFrames(), "Output still requested PCM after the guest exited");
        if (frames <= 64) require(!stopped, "Short session requested nonexistent PCM");
        audio.checkOutput();
    }
}

static void pcmStartup() {
    PCSX2Audio audio;
    ps2x::iop::detail::IopMemory memory;
    uint64_t cycle = 0;
    memory.attachSpu2(&audio, &cycle);
    for (int boot = 0; boot < 2; ++boot) {
        cycle = 0;
        memory.reset();
        SDL_AudioSpec spec{};
        int period = 0;
        require(SDL_GetAudioDeviceFormat(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, &period) &&
                spec.freq > 0 && period > 0, "Missing output period");
        const auto needed = (144000ull * period + spec.freq - 1) / spec.freq;
        const auto target = needed < 2048 ? needed : 2048;
        // The tap runs before publication. One frame below the boundary,
        // even an immediate device callback must leave the ring untouched.
        cycle += (target - 1) * 768;
        memory.advanceSpu2();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        require(kzspu2AvailableFrames() == target - 1 && audio.underrunFrames() == 0,
                "Audio device consumed an unprimed ring");
        cycle += 768;
        memory.advanceSpu2();
        cycle += 768;
        memory.advanceSpu2();
        const auto started = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        while (kzspu2AvailableFrames() >= target && std::chrono::steady_clock::now() < started)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        require(kzspu2AvailableFrames() < target, "Primed device did not start at its threshold");
        // One advance larger than the pacing limit must wake the consumer.
        cycle += 4096 * 768;
        memory.advanceSpu2();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        while (audio.underrunFrames() == 0 && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        require(audio.underrunFrames() > 0, "A genuine post-start underrun went unreported");
        cycle += 64 * 768;
        memory.advanceSpu2();
        const auto recovered = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        while (kzspu2AvailableFrames() && std::chrono::steady_clock::now() < recovered)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        require(!kzspu2AvailableFrames(), "Post-start shortage rearmed priming");
        require(kzspu2GetStatus().framesDropped == 0, "Priming discarded live PCM");
    }
}

int main() {
    try {
        pcmStartup();
        pcmFinish();
        convertedTail();
        for (int session = 0; session < 2; ++session) {
            PCSX2Audio audio;
            bool rejected = false;
            try { PCSX2Audio duplicate; }
            catch (const std::logic_error&) { rejected = true; }
            require(rejected, "Duplicate global SPU2 accepted");
            ps2x::iop::detail::IopMemory memory;
            uint64_t cycle = 0;
            memory.attachSpu2(&audio, &cycle);
            const auto started = std::chrono::steady_clock::now();
            for (int reboot = 0; reboot < 4; ++reboot) {
                memory.reset();
                cycle = 0;
                require(kzspu2GetStatus().iopCycle == 0 && kzspu2AvailableFrames() == 0,
                        "Reset retained the old clock or queued PCM");
                require(audio.takeEvents() == 0, "Reset retained interrupts");
                uint32_t events = 0;
                for (uint32_t core = 0; core < 2; ++core) {
                    const uint32_t regs = 0xbf900000u + core * 0x400u;
                    memory.write16(regs + 0x19c, 0);
                    memory.write16(regs + 0x19e, 0x5008); // IRQ inside the DMA destination range.
                    memory.write16(regs + 0x19a, 0x8040); // Enable SPU2 and this core's IRQ.
                    memory.write16(regs + 0x1a8, 0);
                    memory.write16(regs + 0x1aa, 0x5000);
                    require(memory.read16(regs + 0x1aa) == 0x5000, "IOP register readback failed");
                    const uint32_t dma = core ? 0x1f801500u : 0x1f8010c0u;
                    memory.write32(0x10000u + core * 0x100u, 0x12345678u + core);
                    memory.write32(dma, 0x10000u + core * 0x100u);
                    memory.write32(dma + 4, 0x00010010);
                    memory.write32(dma + 8, 0x01000201);
                    cycle += 128 * 768;
                    const auto coreEvents = memory.advanceSpu2();
                    require(coreEvents & 1u, "Real SPU2 IRQ missing from an enabled core");
                    events |= coreEvents;
                    memory.write16(regs + 0x19a, 0x8000); // Acknowledge before testing the other core.
                }
                for (int block = 2; block < 100; ++block) {
                    cycle += 128 * 768;
                    events |= memory.advanceSpu2();
                }
                require((events & 6u) == 6u, "Real DMA completion missing from an SPU2 core");
                require(kzspu2Memory()[0x5000] == 0x5679, "DMA did not read the shared IOP RAM");
                require(!(memory.read32(0x1f8010c8u) & 0x01000000u) &&
                        !(memory.read32(0x1f801508u) & 0x01000000u), "IOP DMA remained busy");
                require(kzspu2GetStatus().framesDropped == 0, "SDL backpressure dropped PCM");
            }
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - started).count();
            std::printf("session=%d frames=51200 elapsed_ms=%lld dropped=0\n", session, (long long)ms);
            require(ms >= 700 && ms < 5000, "Audio pacing did not follow the output clock");
        }
        {
            // SDL_OpenAudioDeviceStream starts paused: deliberately leave this owned stream paused.
            PCSX2Audio audio;
            unsigned failures = 0;
            audio.setFailureHandler(&failures, [](void* value) noexcept { ++*static_cast<unsigned*>(value); });
            const auto started = std::chrono::steady_clock::now();
            bool rejected = false;
            try { audio.advance(36864000); }
            catch (const std::runtime_error& error) {
                rejected = std::string(error.what()).find("stalled for 250 ms") != std::string::npos;
            }
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - started).count();
            require(rejected && failures == 1 && ms >= 200 && ms < 3000,
                    "Stalled output did not notify its owner once within the bounded timeout");
            audio.finishOutput();
            require(failures == 1, "Draining repeated the device failure notification");
            rejected = false;
            try { audio.checkOutput(); } catch (const std::runtime_error&) { rejected = true; }
            require(rejected,"Output failure was lost before session shutdown");
            require(kzspu2GetStatus().framesDropped == 0,"Output failure silently dropped PCM");
            audio.setFailureHandler(nullptr, nullptr);
        }
        std::puts("SDL/SPU2/IOP lifecycle passed (dummy output)");
        savestateRoundTrip();
        samplesOnTheirCycle();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
