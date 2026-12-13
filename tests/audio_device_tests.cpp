#include "pcsx2_audio.h"
#include "kzspu2.h"
#include "emulator/core/iop_memory.h"
#include "ps2x/iop/state_io.h"
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

static void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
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
    ps2x::state::Reader in(saved.data(), saved.size());
    component->load(in);
    require(in.atEnd(), "SPU2 savestate not fully read");
    cycle = savedCycle;
    require(save() == saved, "SPU2 savestate did not round-trip");
    require(run(512) == events, "Restored SPU2 raised different events");
    require(save() == expected, "Restored SPU2 diverged from the original");
    std::puts("SPU2 savestate round trip passed");
}

int main() {
    try {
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
            rejected = false;
            try { audio.checkOutput(); } catch (const std::runtime_error&) { rejected = true; }
            require(rejected,"Output failure was lost before session shutdown");
            require(kzspu2GetStatus().framesDropped == 0,"Output failure silently dropped PCM");
            audio.setFailureHandler(nullptr, nullptr);
        }
        std::puts("SDL/SPU2/IOP lifecycle passed (dummy output)");
        savestateRoundTrip();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
