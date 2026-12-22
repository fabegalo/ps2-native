// Fast VU mode against the cycle-stepped reference scheduler: random microprograms from random register and
// memory states must leave identical registers, flags, Q/P/I/R, data memory and cycle counts.
// --write-digest FILE / --check-digest FILE record or compare a digest of every final state, so a refactor of
// the core can be shown to leave its results bit for bit unchanged.
#include "vu_random_programs.h"
#include "ps2_runtime_macros.h"
#include "runtime/ps2_vu_ops.h"

#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace
{
uint64_t digest(const vu_random::Snapshot &snapshot)
{
    uint64_t hash = 0xcbf29ce484222325ull;
    const auto mix = [&](const void *data, size_t size) {
        const auto *bytes = static_cast<const uint8_t *>(data);
        for (size_t index = 0; index < size; ++index)
            hash = (hash ^ bytes[index]) * 0x100000001b3ull;
    };
    const VU1State &s = snapshot.state;
    mix(s.vf, sizeof s.vf);
    mix(s.vi, sizeof s.vi);
    mix(s.acc, sizeof s.acc);
    mix(&s.q, 4);
    mix(&s.p, 4);
    mix(&s.i, 4);
    mix(&s.r, 4);
    mix(&s.pc, 4);
    mix(&s.mac, 4);
    mix(&s.clip, 4);
    mix(&s.status, 4);
    mix(&s.cycles, 8);
    mix(snapshot.data.data(), snapshot.data.size());
    return hash;
}

// An EE COP2 macro must leave the registers and flags of the same instruction in a VU microprogram.
bool macroDiffers(uint32_t index, GS &gs)
{
    using namespace vu_random;
    Trial trial = makeTrial();
    uint32_t code = 0, upper = kUpperNop, lower = kLowerNop;
    if (index % 8u == 0u)
        lower = lowerSpecial(0x38u + pick(3)) | (rng() & 0x01FFF800u), code = lower & 0x01FFFFFFu;
    else
    {
        do code = rng() & 0x01FFFFFFu;
        while (!ps2x::vu::fmacForm(code).valid || ps2x::vu::fieldDest(code) == 0u);
        upper = code;
    }
    const uint32_t program[] = {lower, upper, lowerSpecial(0x3Bu), kUpperNop, kLowerNop, kUpperNop | 0x40000000u, kLowerNop, kUpperNop};
    std::memcpy(trial.code.data(), program, sizeof program); // the instruction, WAITQ, then the E bit and its delay slot
    trial.seed.status &= 0xFFFu;
    const Snapshot expected = run(trial, gs, [](VU1Interpreter &vu) { vu.setAotEnabled(false); vu.setFastMode(false); });

    const auto ctx = std::make_unique<R5900Context>();
    for (uint32_t reg = 1; reg < 32u; ++reg) ctx->vu0_vf[reg] = _mm_loadu_ps(trial.seed.vf[reg]);
    ctx->vu0_acc = _mm_loadu_ps(trial.seed.acc);
    ctx->vu0_q = trial.seed.q;
    ctx->vu0_i = trial.seed.i;
    ctx->vu0_mac_flags = trial.seed.mac;
    ctx->vu0_status = static_cast<uint16_t>(trial.seed.status);
    const uint32_t hostCsr = _mm_getcsr();
    _mm_setcsr(hostCsr | 0xE040u); // EE threads chop and flush denormals (EeScheduler)
    ps2_vu0_macro(ctx.get(), code);
    _mm_setcsr(hostCsr);
    ctx->advanceVu0Q(UINT32_MAX);
    const VU1State &state = expected.state;
    if (!std::memcmp(&ctx->vu0_vf[1], state.vf[1], 31 * 16) && !std::memcmp(&ctx->vu0_acc, state.acc, 16) &&
        !std::memcmp(&ctx->vu0_q, &state.q, 4) && ctx->vu0_mac_flags == state.mac && ctx->vu0_status == state.status)
        return false;
    std::printf("macro %08X differs: mac %x/%x status %x/%x\n", code, state.mac, ctx->vu0_mac_flags, state.status, ctx->vu0_status);
    return true;
}
} // namespace

int main(int argc, char **argv)
{
    using namespace vu_random;
    const std::string mode = argc == 3 ? argv[1] : "";
    std::vector<uint64_t> digests;
    GS gs;
    int failures = 0;
    for (uint32_t index = 0; index < 20000 && failures < 10; ++index)
    {
        const Trial trial = makeTrial();
        const auto noAot = [](VU1Interpreter &vu) { vu.setAotEnabled(false); };
        const Snapshot reference = run(trial, gs, [&](VU1Interpreter &vu) { noAot(vu); vu.setFastMode(false); });
        const Snapshot fast = run(trial, gs, noAot);
        failures += differs(index, trial, reference, fast);
        digests.push_back(digest(reference));
        digests.push_back(digest(fast));
    }
    // Loops, calls and D/T bits; after the plain trials, so the digest above keeps its meaning.
    for (uint32_t index = 0; index < 5000 && failures < 10; ++index)
    {
        const Trial trial = makeControlTrial();
        const auto noAot = [](VU1Interpreter &vu) { vu.setAotEnabled(false); };
        const Snapshot reference = run(trial, gs, [&](VU1Interpreter &vu) { noAot(vu); vu.setFastMode(false); });
        failures += differs(20000 + index, trial, reference, run(trial, gs, noAot));
    }
    for (uint32_t index = 0; index < 20000 && failures < 10; ++index)
        failures += macroDiffers(index, gs);
    if (mode == "--write-digest")
        std::ofstream(argv[2], std::ios::binary).write(reinterpret_cast<const char *>(digests.data()),
                                                       static_cast<std::streamsize>(digests.size() * 8));
    else if (mode == "--check-digest")
    {
        std::ifstream input(argv[2], std::ios::binary);
        std::vector<uint64_t> recorded(digests.size());
        input.read(reinterpret_cast<char *>(recorded.data()), static_cast<std::streamsize>(recorded.size() * 8));
        size_t changed = 0;
        for (size_t index = 0; index < digests.size(); ++index)
            if (!input || recorded[index] != digests[index])
            {
                if (changed++ < 5)
                    std::printf("trial %zu (%s) changed\n", index / 2, index % 2 ? "fast" : "reference");
            }
        if (changed)
        {
            std::printf("%zu of %zu results differ from the recorded digest\n", changed, digests.size());
            ++failures;
        }
        else
            std::printf("all %zu results match the recorded digest\n", digests.size());
    }
    std::printf(failures ? "VU fast mode: %d mismatches\n" : "VU fast mode matches the reference%.0d\n", failures);
    return failures ? 1 : 0;
}
