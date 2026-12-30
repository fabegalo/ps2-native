// Fast VU mode against the cycle-stepped reference scheduler: random microprograms from random register and
// memory states must leave identical registers, flags, Q/P/I/R, data memory and cycle counts.
// --write-digest FILE / --check-digest FILE record or compare a digest of every final state, so a refactor of
// the core can be shown to leave its results bit for bit unchanged.
#include "vu_random_programs.h"
#include "ps2_runtime_macros.h"
#include "runtime/ps2_memory.h"
#include "runtime/ps2_vu_aot_kernels.h"
#include "runtime/ps2_vu_ops.h"

#include <cstring>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#if defined(_WIN32) && defined(__clang__) && defined(_M_X64)
#include "runtime/ps2_vu_avx2.h"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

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

// A register word for the kernels: every exponent, the ends of the range often, and mantissas with few bits.
uint32_t kernelWord(std::mt19937_64 &random)
{
    const uint64_t bits = random();
    uint32_t mantissa = static_cast<uint32_t>(bits) & 0x007FFFFFu;
    switch ((bits >> 40) & 7u)
    {
    case 0: mantissa &= ~0x7FFFu; break;
    case 1: mantissa &= 0x007F0000u; break;
    case 2: mantissa = 0u; break;
    case 3: mantissa |= 0x007FFF00u; break;
    default: break;
    }
    const uint32_t any = (bits >> 52) & 0xFFu;
    const uint32_t kind = (bits >> 48) & 7u;
    const uint32_t exponent = kind == 0u ? any : kind == 1u ? 0u : kind == 2u ? 253u + any % 3u : 120u + (any & 15u);
    return (static_cast<uint32_t>(bits >> 63) << 31) | (exponent << 23) | mantissa;
}

// One form of the compiled FMAC, inline (Status) and shared (SharedStatus), against the scalar reference lane by
// lane: value, MAC and sticky STATUS.
template <uint32_t Op, uint32_t Source, uint32_t Known, uint32_t Components>
int fmacDiffers(std::mt19937_64 &random)
{
    using namespace ps2x::vu;
    int failures = 0;
    VU1State state{};
    for (int trial = 0; trial < 20000 && failures < 3; ++trial)
    {
        alignas(16) uint32_t fs[4], ft[4], acc[4], old[4], expected[4], results[2][4];
        for (int lane = 0; lane < 4; ++lane)
        {
            fs[lane] = kernelWord(random);
            ft[lane] = kernelWord(random);
            old[lane] = kernelWord(random);
        }
        const uint32_t vf0[4] = {0u, 0u, 0u, 0x3F800000u};
        if (Known & aot::kFsVf0)
            std::memcpy(fs, vf0, 16);
        if (Known & aot::kFtVf0)
            std::memcpy(ft, vf0, 16);
        if (Known & aot::kSameRegister)
            std::memcpy(ft, fs, 16);
        // The accumulator cancels the product now and then.
        for (int lane = 0; lane < 4; ++lane)
            acc[lane] = trial % 8 ? kernelWord(random)
                                  : ps2fp::mul(fs[lane], ft[Source < 4u ? Source : lane]).value ^ ((trial & 8) ? 0x80000000u : 0u);
        const auto load = [](const uint32_t *words) { return _mm_load_ps(reinterpret_cast<const float *>(words)); };
        const __m128 a = load(fs), b = load(ft), c = load(acc), before = load(old);
        FmacFlags flags;
        const __m128 exact = detail::fmacExact<static_cast<FmacOp>(Op)>(a, aot::second<Source>(b, state), Op >= 3u ? c : _mm_setzero_ps(), Components, flags);
        _mm_store_ps(reinterpret_cast<float *>(expected), aot::merge(before, exact, Components));
        const uint32_t lanes = fmacLanes(flags), sticky = lanesToStatus(lanes | statusToLanes(flags.sticky));
        VuAot::Pending pending{};
        uint32_t got[2] = {}, seen[2] = {};
        aot::Status local{0u, 0u, 0u};
        aot::SharedStatus shared{0u, 0u, pending.statusSeen};
        _mm_store_ps(reinterpret_cast<float *>(results[0]),
                     aot::fmac<Op, Source, Known, Components, true>(before, a, b, c, state, pending, local, got[0], seen[0]));
        uint32_t unused = 0;
        _mm_store_ps(reinterpret_cast<float *>(results[1]),
                     aot::fmac<Op, Source, Known, Components, false>(before, a, b, c, state, pending, shared, got[1], unused));
        seen[1] = pending.statusSeen;
        for (int kind = 0; kind < 2; ++kind)
            if (std::memcmp(results[kind], expected, 16) != 0 || got[kind] != lanes || lanesToStatus(seen[kind]) != sticky ||
                macToLanes(lanesToMac(lanes)) != lanes)
            {
                ++failures;
                std::printf("FMAC op %u source %u known %u components %u, trial %d: differs from the reference (%s)\n",
                            Op, Source, Known, Components, trial, kind ? "shared" : "inline");
            }
    }
    return failures;
}

template <uint32_t Op>
int fmacFormsDiffer(std::mt19937_64 &random)
{
    return fmacDiffers<Op, 6, 0, 15>(random) + fmacDiffers<Op, 0, 0, 15>(random) + fmacDiffers<Op, 6, 0, 7>(random) +
           fmacDiffers<Op, 6, 0, 1>(random) + fmacDiffers<Op, 6, 1, 15>(random) + fmacDiffers<Op, 6, 1, 8>(random) +
           fmacDiffers<Op, 6, 2, 7>(random) + fmacDiffers<Op, 3, 2, 15>(random) + fmacDiffers<Op, 0, 2, 15>(random) +
           fmacDiffers<Op, 3, 1, 7>(random) + fmacDiffers<Op, 6, 4, 15>(random) + fmacDiffers<Op, 6, 7, 15>(random);
}

#if defined(_WIN32) && defined(__clang__) && defined(_M_X64) && defined(PF_AVX2_INSTRUCTIONS_AVAILABLE)
// The AVX2 converter must present the same finite operands to the host even
// when a console float would be a host infinity or a signaling NaN.
template <uint32_t Shift>
__attribute__((target("avx2"))) int ftoiDiffers()
{
    const unsigned int saved = _mm_getcsr();
    const unsigned int clean = saved & ~0x3Fu;
    std::mt19937 random(20261230u);
    constexpr uint32_t edge[] = {0u, 1u, 0x3FFFFFu, 0x400000u, 0x400001u, 0x7FFFFEu, 0x7FFFFFu};
    for (unsigned sign = 0; sign < 2; ++sign)
        for (unsigned exponent = 0; exponent < 256; ++exponent)
            for (unsigned trial = 0; trial < 32; ++trial)
            {
                alignas(16) uint32_t in[4], expected[4], out[4];
                for (unsigned lane = 0; lane < 4; ++lane)
                {
                    const uint32_t mantissa = trial < 7 ? edge[trial] : random() & 0x7FFFFFu;
                    in[lane] = (sign << 31) | (exponent << 23) | mantissa;
                    expected[lane] = static_cast<uint32_t>(ps2fp::toFixed(in[lane], Shift));
                }
                const __m128 x = _mm_castsi128_ps(_mm_load_si128(reinterpret_cast<const __m128i *>(in)));
                _mm_setcsr(clean);
                const auto before = ps2x::vu::ftoi(x, Shift);
                const unsigned flags = _mm_getcsr();
                _mm_setcsr(clean);
                const auto after = ps2x_vu_avx2::ps2x::vu::aot::ftoi(x, Shift);
                const unsigned now = _mm_getcsr();
                _mm_store_si128(reinterpret_cast<__m128i *>(out), _mm_castps_si128(after));
                const __m128 old = _mm_set1_ps(1.5f);
                const unsigned mask = trial & 15u;
                if (std::memcmp(expected, out, 16) != 0 || std::memcmp(&before, &after, 16) != 0 ||
                    flags != now || _mm_movemask_epi8(_mm_cmpeq_epi32(
                        _mm_castps_si128(ps2x::vu::merge(old, before, mask)),
                        _mm_castps_si128(ps2x::vu::merge(old, after, mask)))) != 0xFFFF)
                {
                    _mm_setcsr(saved);
                    std::printf("FTOI%u differs at %08x (got %08x, expected %08x, MXCSR %x vs %x)\n",
                                Shift, in[0], out[0], expected[0], flags, now);
                    return 1;
                }
            }
    _mm_setcsr(saved);
    return 0;
}

// Compare all normal/zero exponent pairs, both orders, four sign combinations
// and independent gaps per lane. Exponent 255 takes the scalar FMAC fallback.
__attribute__((target("avx2"))) int adderDiffers()
{
    std::mt19937 random(20261229u);
    for (unsigned e = 0; e < 255; ++e)
        for (unsigned f = 0; f < 255; ++f)
            for (unsigned trial = 0; trial < 4; ++trial)
            {
                alignas(16) uint32_t a[4], b[4];
                for (unsigned lane = 0; lane < 4; ++lane)
                {
                    const auto mantissa = [&]() -> uint32_t {
                        return trial == 0 ? 0u : trial == 1 ? 1u : trial == 2 ? 0x7FFFFFu : random() & 0x7FFFFFu;
                    };
                    a[lane] = ((lane & 1u) << 31) | (((e + 7 * lane) % 255) << 23) | mantissa();
                    b[lane] = ((lane >> 1) << 31) | (((f + 31 * lane) % 255) << 23) | mantissa();
                }
                const __m128 x = _mm_castsi128_ps(_mm_load_si128(reinterpret_cast<const __m128i *>(a)));
                const __m128 y = _mm_castsi128_ps(_mm_load_si128(reinterpret_cast<const __m128i *>(b)));
                // Both FMAC paths restore the sign of two negative operands after alignment.
                const __m128 sign = _mm_and_ps(_mm_and_ps(x, y), _mm_set1_ps(-0.0f));
                const __m128 got = _mm_or_ps(ps2x_vu_avx2::ps2fp::simd::sum(x, y), sign);
                const __m128 expected = ps2fp::simd::add(x, y);
                if (std::memcmp(&got, &expected, sizeof(got)) != 0)
                {
                    std::printf("VU AVX2 sum differs at exponents %u, %u, trial %u\\n", e, f, trial);
                    return 1;
                }
            }
    return 0;
}
#endif

// The compiled kernels against ps2fp: every FMAC operation, DIV by a numerator of 1.0 in its two steps, SQRT and RSQRT.
int kernelsDiffer()
{
    using namespace ps2x::vu;
    const unsigned int mode = _mm_getcsr();
    _mm_setcsr(mode | 0xE040u); // chopped, denormals as zeros: the mode programs run in
    std::mt19937_64 random(20261222u);
    int failures = fmacFormsDiffer<0>(random) + fmacFormsDiffer<1>(random) + fmacFormsDiffer<2>(random) +
                   fmacFormsDiffer<3>(random) + fmacFormsDiffer<4>(random);
#if defined(_WIN32) && defined(__clang__) && defined(_M_X64) && defined(PF_AVX2_INSTRUCTIONS_AVAILABLE)
    if (IsProcessorFeaturePresent(PF_AVX2_INSTRUCTIONS_AVAILABLE))
        failures += adderDiffers() + ftoiDiffers<0>() + ftoiDiffers<4>() + ftoiDiffers<12>() + ftoiDiffers<15>();
#endif
    const auto status = [](uint32_t flags) {
        return ((flags & ps2fp::kInvalid) ? 0x10u : 0u) | ((flags & ps2fp::kDivideByZero) ? 0x20u : 0u);
    };
    for (int trial = 0; trial < 2000000 && failures < 10; ++trial)
    {
        const uint32_t x = kernelWord(random), a = trial % 4 ? 0x3F800000u : kernelWord(random);
        const auto check = [&](const char *name, float value, uint32_t di, ps2fp::Result expected, uint32_t extra) {
            if (floatToBits(value) == expected.value && di == (status(expected.flags) | extra))
                return;
            ++failures;
            std::printf("%s of %08X, %08X: %08X/%02X, reference %08X/%02X\n", name, a, x, floatToBits(value), di,
                        expected.value, status(expected.flags) | extra);
        };
        VuAot::Pending pending{};
        uint32_t mantissa = 0u, di = 0u;
        aot::inverseInto(bitsToFloat(x), pending, mantissa);
        aot::finishInverse(pending, mantissa);
        check("1/x", pending.q, pending.qStatus, ps2fp::div(0x3F800000u, x), 0u);
        float value = 0.0f;
        sqrtInto(bitsToFloat(x), value, di);
        check("SQRT", value, di, ps2fp::sqrt(x), 0u);
        rsqrtInto(bitsToFloat(a), bitsToFloat(x), value, di);
        check("RSQRT", value, di, ps2fp::rsqrt(a, x), (x >> 31) << 4);
    }
    _mm_setcsr(mode);
    return failures;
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

// XGKICK sends the packet at its address, reading on from the start of data memory past the end, in both modes.
int kicksDiffer(GS &gs)
{
    std::vector<uint8_t> code(PS2_VU1_CODE_SIZE), data(PS2_VU1_DATA_SIZE);
    const uint32_t program[] = {0x80000EFCu, 0x000002FFu, 0x8000033Cu, 0x400002FFu, 0x8000033Cu, 0x000002FFu};
    std::memcpy(code.data(), program, sizeof program); // XGKICK VI01; the end
    PS2Memory memory;
    std::vector<uint8_t> sent;
    GifArbiter arbiter([&](const uint8_t *bytes, uint32_t size) { sent.insert(sent.end(), bytes, bytes + size); });
    memory.setGifArbiter(&arbiter);
    const uint32_t qwords = PS2_VU1_DATA_SIZE / 16u;
    int failures = 0;
    for (const bool fast : {false, true})
    {
        VU1Interpreter vu(VU1Interpreter::Unit::VU1);
        vu.setAotEnabled(false);
        vu.setFastMode(fast);
        // Address and the NLOOP of each tag (one register, PACKED); a long packet comes before shorter ones.
        const struct { uint32_t address; std::vector<uint32_t> loops; } kicks[] = {
            {5, {300}}, {5, {3}}, {qwords - 4, {3}}, {qwords - 2, {3}}, {qwords - 1, {2}}, {qwords - 5, {1, 2, 4}},
            {qwords - 4, {3, 5}}, {qwords - 3, {0, 1, 0, 2}}, {qwords + 7, {2, 2}}, {0, {qwords - 1}}};
        for (const auto &kick : kicks)
        {
            for (uint32_t i = 0; i < data.size(); ++i)
                data[i] = static_cast<uint8_t>(i * 31u + (i >> 8));
            uint32_t at = kick.address;
            for (size_t tag = 0; tag < kick.loops.size(); ++tag)
            {
                const uint64_t words[2] = {kick.loops[tag] | (tag + 1 == kick.loops.size() ? 1ull << 15 : 0) | 1ull << 60, 0xE};
                std::memcpy(data.data() + at % qwords * 16u, words, 16);
                at += 1u + kick.loops[tag];
            }
            std::vector<uint8_t> expected;
            for (uint32_t qword = kick.address; qword < at; ++qword)
                expected.insert(expected.end(), data.begin() + qword % qwords * 16u, data.begin() + qword % qwords * 16u + 16);
            sent.clear();
            vu.state().vi[1] = static_cast<int16_t>(kick.address);
            vu.execute(code.data(), PS2_VU1_CODE_SIZE, data.data(), PS2_VU1_DATA_SIZE, gs, &memory, 0, 0, 0, 65536);
            if (sent != expected)
            {
                std::printf("XGKICK at %u (%s): %zu bytes sent, %zu expected\n", kick.address,
                            fast ? "fast" : "reference", sent.size(), expected.size());
                ++failures;
            }
        }
    }
    return failures;
}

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
    failures += kernelsDiffer();
    failures += kicksDiffer(gs);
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
