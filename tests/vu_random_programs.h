// Random VU1 microprograms from random register and memory states, shared by the VU differential tests.
#pragma once

#include "runtime/ps2_vu1.h"
#include "runtime/gs/gs_frontend.h"

#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <random>
#include <vector>

namespace vu_random
{
constexpr uint32_t kCodeSize = 0x4000, kDataSize = 0x4000;
constexpr uint32_t kLowerNop = 0x8000033Cu, kUpperNop = 0x000002FFu;

inline std::mt19937 rng(0x5eed1234u);
inline uint32_t pick(uint32_t n) { return std::uniform_int_distribution<uint32_t>(0, n - 1)(rng); }

inline uint32_t randomFloatBits()
{
    switch (pick(10))
    {
    case 0: return 0u;
    case 1: return 0x80000000u;
    case 2: return pick(0x800000u) | (pick(2) << 31);                            // denormal
    case 3: return 0x7F800000u | pick(0x800000u) | (pick(2) << 31);             // exponent 255
    case 4: { float f = static_cast<float>(static_cast<int>(pick(64)) - 32); uint32_t b; std::memcpy(&b, &f, 4); return b; }
    case 5: return (pick(2) << 31) | ((1u + pick(30)) << 23) | pick(0x800000u);  // tiny
    case 6: return (pick(2) << 31) | ((224u + pick(31)) << 23) | pick(0x800000u); // huge
    case 7: return pick(0x10000u);                                               // small integer
    default: return (pick(2) << 31) | ((100u + pick(56)) << 23) | pick(0x800000u);
    }
}

inline uint32_t upperSpecial(uint32_t code) { return (code & 3u) | ((code >> 2) << 6) | 0x3Cu; }
inline uint32_t lowerSpecial(uint32_t code) { return 0x80000000u | (code & 3u) | ((code >> 2) << 6) | 0x3Cu; }
inline uint32_t reg() { return pick(32); }
inline uint32_t vi() { return pick(16); }
inline uint32_t dest() { return 1u + pick(15); }

inline uint32_t randomUpper()
{
    const uint32_t fields = (dest() << 21) | (reg() << 16) | (reg() << 11);
    if (pick(8) == 0)
        return kUpperNop;
    if (pick(3) == 0)
    {
        static constexpr uint32_t special[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 0x10, 0x11,
                                               0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B, 0x1C,
                                               0x1D, 0x1E, 0x1F, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27,
                                               0x28, 0x29, 0x2A, 0x2C, 0x2D, 0x2E, 0x2F};
        return fields | upperSpecial(special[pick(std::size(special))]);
    }
    static constexpr uint32_t ops[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 0x10, 0x11, 0x12,
                                       0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E,
                                       0x1F, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2A,
                                       0x2B, 0x2C, 0x2D, 0x2E, 0x2F};
    return fields | (reg() << 6) | ops[pick(std::size(ops))];
}

inline uint32_t randomLower(uint32_t pc, uint32_t end)
{
    const uint32_t imm11 = pick(0x800u);
    switch (pick(14))
    {
    case 0: return kLowerNop;
    case 1: return (0x00u << 25) | (dest() << 21) | (reg() << 16) | (vi() << 11) | imm11;     // LQ
    case 2: return (0x01u << 25) | (dest() << 21) | (vi() << 16) | (reg() << 11) | imm11;     // SQ
    case 3: return ((0x04u + pick(2)) << 25) | (dest() << 21) | (vi() << 16) | (vi() << 11) | imm11; // ILW/ISW
    case 4: return ((0x08u + pick(2)) << 25) | (pick(16) << 21) | (vi() << 16) | (vi() << 11) | imm11; // IADDIU/ISUBIU
    case 5: { static constexpr uint32_t f[] = {0x10, 0x11, 0x12, 0x13}; return (f[pick(4)] << 25) | pick(0x1000000u); }
    case 6: { static constexpr uint32_t f[] = {0x14, 0x15, 0x16, 0x17}; return (f[pick(4)] << 25) | (pick(2) << 21) | (vi() << 16) | pick(0x800u); }
    case 7: { static constexpr uint32_t f[] = {0x18, 0x1A, 0x1B, 0x1C}; return (f[pick(4)] << 25) | (vi() << 16) | (vi() << 11); }
    case 8: { static constexpr uint32_t f[] = {0x30, 0x31, 0x32, 0x34, 0x35}; return 0x80000000u | (vi() << 16) | (vi() << 11) | (pick(32) << 6) | f[pick(5)]; }
    case 9: { static constexpr uint32_t s[] = {0x30, 0x31, 0x34, 0x35, 0x36, 0x37, 0x3C, 0x3D, 0x3E, 0x3F, 0x40, 0x41, 0x42, 0x43};
              return lowerSpecial(s[pick(std::size(s))]) | (dest() << 21) | (reg() << 16) | (reg() << 11); }
    case 10: { static constexpr uint32_t s[] = {0x38, 0x39, 0x3A, 0x3B};
               return lowerSpecial(s[pick(4)]) | (pick(16) << 21) | (reg() << 16) | (reg() << 11); }
    case 11: { static constexpr uint32_t s[] = {0x64, 0x70, 0x71, 0x72, 0x73, 0x74, 0x75, 0x76, 0x78, 0x79, 0x7A, 0x7B, 0x7C, 0x7D, 0x7E};
               return lowerSpecial(s[pick(std::size(s))]) | (pick(16) << 21) | (reg() << 16) | (reg() << 11); }
    default:
    {
        // A forward branch that stays inside the program.
        const uint32_t room = (end - pc) / 8u;
        if (room < 3u)
            return kLowerNop;
        static constexpr uint32_t b[] = {0x20, 0x28, 0x29, 0x2C, 0x2D, 0x2E, 0x2F};
        return (b[pick(std::size(b))] << 25) | (vi() << 16) | (vi() << 11) | pick(room - 2u);
    }
    }
}

struct Trial
{
    uint32_t pairs = 0;
    uint32_t budget = 0;
    std::vector<uint8_t> code, data;
    VU1State seed{};
    uint32_t bodyPairs = 0; // makeComposedTrial: the leading pairs compiled alone, as a routine body
};

inline Trial makeTrial()
{
    const uint32_t pairs = 4u + pick(40);
    std::vector<uint8_t> code(kCodeSize), data(kDataSize);
    for (auto &byte : data)
        byte = static_cast<uint8_t>(pick(256));
    for (uint32_t index = 0; index < kDataSize; index += 4)
    {
        const uint32_t bits = randomFloatBits();
        std::memcpy(&data[index], &bits, 4);
    }
    const uint32_t end = pairs * 8u;
    for (uint32_t index = 0; index < pairs; ++index)
    {
        uint32_t upper = randomUpper(), lower = randomLower(index * 8u, end);
        if (pick(16) == 0)
        {
            upper |= 0x80000000u; // I bit: the lower word is the immediate
            lower = randomFloatBits();
        }
        if (index + 2u == pairs)
        {
            if (upper & 0x80000000u)
                lower = kLowerNop; // the immediate would become an instruction
            upper = (upper & ~0x80000000u) | 0x40000000u;
            if ((lower >> 25) >= 0x20u && (lower >> 25) <= 0x2Fu)
                lower = kLowerNop;
        }
        if (index + 1u == pairs)
        {
            upper = kUpperNop;
            lower = kLowerNop;
        }
        std::memcpy(&code[index * 8u], &lower, 4);
        std::memcpy(&code[index * 8u + 4u], &upper, 4);
    }
    VU1State seed{};
    for (auto &vector : seed.vf)
        for (float &lane : vector)
        {
            const uint32_t bits = randomFloatBits();
            std::memcpy(&lane, &bits, 4);
        }
    for (int32_t &value : seed.vi)
        value = static_cast<int16_t>(pick(2) ? pick(64) : pick(0x10000u));
    for (float &lane : seed.acc)
    {
        const uint32_t bits = randomFloatBits();
        std::memcpy(&lane, &bits, 4);
    }
    const auto scalar = [] { float f; const uint32_t bits = randomFloatBits(); std::memcpy(&f, &bits, 4); return f; };
    seed.q = scalar();
    seed.p = scalar();
    seed.i = scalar();
    seed.r = 0x3F800000u | pick(0x800000u);
    seed.mac = pick(0x10000u);
    seed.status = pick(0x1000u);
    seed.clip = pick(0x1000000u);

    const uint32_t budget = pick(4) == 0 ? 3u + pick(60) : 4096u;
    return {pairs, budget, std::move(code), std::move(data), seed};
}

// A program with control flow the plain trials lack: a counted loop with a backward branch, calls to a
// subroutine by BAL or JALR that returns by JR, and D/T bits. VI 12 (count), 13 (call address) and 15 (link)
// are written only by the skeleton, so every program ends. With waits, the pairs a register jump lands on read what
// the pair of the JALR wrote, over several turns of the loop: the core stalls there, with younger writes in flight.
inline Trial makeControlTrial(bool waits = false)
{
    constexpr uint32_t kCount = 12, kAddress = 13, kLink = 15;
    constexpr uint32_t kAdd = 0x01E00028u; // ADD.xyzw fd, fs, ft
    struct Pair
    {
        uint32_t lower, upper;
    };
    const auto body = [] {
        for (;;)
        {
            Pair pair{randomLower(0, 0), randomUpper()};
            if (pick(16) == 0)
            {
                pair.upper |= 0x80000000u;
                pair.lower = randomFloatBits();
            }
            if (pick(24) == 0)
                pair.upper |= pick(2) ? 0x10000000u : 0x08000000u; // D or T bit
            const auto decoded = ps2x::vu::decodePair(ps2x::vu::Unit::VU1, pair.lower, pair.upper);
            if (((decoded.lowerUsage.viWrite | decoded.upperUsage.viWrite) &
                 ((1u << kCount) | (1u << kAddress) | (1u << kLink))) == 0u)
                return pair;
        }
    };
    const auto iaddiu = [](uint32_t it, uint32_t is, uint32_t imm) {
        return (0x08u << 25) | ((imm >> 11) << 21) | (it << 16) | (is << 11) | (imm & 0x7FFu);
    };
    std::vector<Pair> pairs;
    std::vector<size_t> calls; // pairs whose lower word gets the subroutine's address
    pairs.push_back({iaddiu(kCount, 0, waits ? 3u + pick(4) : 1u + pick(6)), kUpperNop});
    const uint32_t loop = static_cast<uint32_t>(pairs.size());
    for (uint32_t count = 1u + pick(8); count; --count)
    {
        if (pick(waits ? 2 : 4) == 0)
        {
            if (!waits && pick(2))
            {
                calls.push_back(pairs.size());
                pairs.push_back({0x21u << 25 | (kLink << 16), randomUpper()}); // BAL
            }
            else
            {
                calls.push_back(pairs.size());
                pairs.push_back({0, randomUpper()}); // IADDIU vi13, vi0, subroutine
                pairs.push_back({(0x25u << 25) | (kLink << 16) | (kAddress << 11),
                                 waits ? kAdd | (20u << 6) | (21u << 11) | (22u << 16) : randomUpper()}); // JALR
            }
            if (waits && pick(2)) // a clip write, which lands a cycle after the wait
                pairs.push_back({kLowerNop, 0x01C001FFu | (pick(32) << 11) | (pick(32) << 16)});
            else
                pairs.push_back(body()); // delay slot
        }
        else
            pairs.push_back(body());
    }
    pairs.push_back({(0x09u << 25) | (kCount << 16) | (kCount << 11) | 1u, randomUpper()}); // ISUBIU
    const uint32_t back = static_cast<uint32_t>(pairs.size());
    pairs.push_back({(0x2Du << 25) | (kCount << 11) | ((loop - back - 1u) & 0x7FFu), randomUpper()}); // IBGTZ
    pairs.push_back(body());
    for (uint32_t count = pick(4); count; --count)
        pairs.push_back(body());
    Pair last = body();
    if (last.upper & 0x80000000u)
        last.lower = kLowerNop;
    last.upper = (last.upper & ~0x80000000u) | 0x40000000u; // E bit
    pairs.push_back(last);
    pairs.push_back({kLowerNop, kUpperNop});
    const uint32_t subroutine = static_cast<uint32_t>(pairs.size());
    if (waits)
    {
        pairs.push_back({kLowerNop, kAdd | (21u << 6) | (20u << 11) | (pick(32) << 16)});
        pairs.push_back({(0x1Cu << 25) | (11u << 16), kUpperNop});                              // FCGET vi11
        pairs.push_back({0x80000030u | (11u << 16) | (10u << 11) | (10u << 6), kUpperNop}); // IADD vi10, vi10, vi11
    }
    for (uint32_t count = 1u + pick(5); count; --count)
        pairs.push_back(body());
    pairs.push_back({(0x24u << 25) | (kLink << 11), randomUpper()}); // JR
    pairs.push_back(body());
    for (const size_t call : calls)
    {
        if (pairs[call].lower >> 25 == 0x21u)
            pairs[call].lower |= (subroutine - static_cast<uint32_t>(call) - 1u) & 0x7FFu;
        else
            pairs[call].lower = iaddiu(kAddress, 0, subroutine);
    }

    Trial trial = makeTrial(); // data and registers; its code is replaced
    std::fill(trial.code.begin(), trial.code.end(), uint8_t{0});
    for (size_t index = 0; index < pairs.size(); ++index)
    {
        std::memcpy(&trial.code[index * 8u], &pairs[index].lower, 4);
        std::memcpy(&trial.code[index * 8u + 4u], &pairs[index].upper, 4);
    }
    trial.pairs = static_cast<uint32_t>(pairs.size());
    trial.seed.vi[kCount] = trial.seed.vi[kAddress] = trial.seed.vi[kLink] = 0;
    return trial;
}

// A program whose leading pairs are compiled alone, the way a routine body a game copies into a program it
// assembles is: compiled code runs them and leaves where they end, often with writes in flight, and the core runs
// the rest. The body is at least two pairs and stops before the E bit.
inline Trial makeComposedTrial()
{
    Trial trial = makeTrial();
    trial.bodyPairs = 2u + pick(trial.pairs - 3u);
    return trial;
}

struct Snapshot
{
    VU1State state;
    std::vector<uint8_t> data;
    uint64_t aotPrograms = 0, aotPairs = 0, interpretedPairs = 0, budgetPairs = 0;
};

// configure(vu) picks the mode before the run. A budget-limited run resumes until the program ends.
template<typename Configure>
Snapshot run(const Trial &trial, GS &gs, Configure &&configure)
{
    auto vu = std::make_unique<VU1Interpreter>(VU1Interpreter::Unit::VU1);
    configure(*vu);
    vu->reset();
    std::vector<uint8_t> code = trial.code, data = trial.data;
    VU1State &state = vu->state();
    const VU1State &seed = trial.seed;
    std::memcpy(state.vf, seed.vf, sizeof state.vf);
    std::memcpy(state.vi, seed.vi, sizeof state.vi);
    std::memcpy(state.acc, seed.acc, sizeof state.acc);
    state.q = seed.q;
    state.p = seed.p;
    state.i = seed.i;
    state.r = seed.r;
    state.mac = seed.mac;
    state.status = seed.status;
    state.clip = seed.clip;
    vu->execute(code.data(), kCodeSize, data.data(), kDataSize, gs, nullptr, 0, 0, 0, trial.budget);
    for (int call = 0; call < 200 && !vu->lastRunEnded(); ++call)
        vu->resume(code.data(), kCodeSize, data.data(), kDataSize, gs, nullptr, 0, 0, trial.budget);
    return {vu->state(), std::move(data), vu->aotPrograms, vu->aotPairs, vu->interpretedPairs, vu->budgetPairs};
}

// Prints and returns true when the two runs differ.
inline bool differs(uint32_t index, const Trial &trial, const Snapshot &reference, const Snapshot &fast)
{
    const VU1State &a = reference.state, &b = fast.state;
    const char *what = nullptr;
    if (std::memcmp(a.vf, b.vf, sizeof a.vf)) what = "vf";
    else if (std::memcmp(a.vi, b.vi, sizeof a.vi)) what = "vi";
    else if (std::memcmp(a.acc, b.acc, sizeof a.acc)) what = "acc";
    else if (std::memcmp(&a.q, &b.q, 4) || std::memcmp(&a.p, &b.p, 4) || std::memcmp(&a.i, &b.i, 4) || a.r != b.r) what = "q/p/i/r";
    else if (a.mac != b.mac || a.status != b.status || a.clip != b.clip) what = "flags";
    else if (a.pc != b.pc || a.cycles != b.cycles) what = "pc/cycles";
    else if (reference.data != fast.data) what = "data";
    if (what)
    {
        std::printf("trial %u (%u pairs, budget %u): %s differs; mac %x/%x status %x/%x clip %x/%x pc %x/%x cycles %llu/%llu\n",
                    index, trial.pairs, trial.budget, what, a.mac, b.mac, a.status, b.status, a.clip, b.clip, a.pc, b.pc,
                    static_cast<unsigned long long>(a.cycles), static_cast<unsigned long long>(b.cycles));
        for (uint32_t pair = 0; pair < trial.pairs; ++pair)
        {
            uint32_t lower, upper;
            std::memcpy(&lower, &trial.code[pair * 8u], 4);
            std::memcpy(&upper, &trial.code[pair * 8u + 4u], 4);
            std::printf("  %03x: %08x %08x\n", pair * 8u, upper, lower);
        }
        std::printf("  acc ref %08x %08x %08x %08x fast %08x %08x %08x %08x q %08x/%08x\n",
                    std::bit_cast<uint32_t>(a.acc[0]), std::bit_cast<uint32_t>(a.acc[1]),
                    std::bit_cast<uint32_t>(a.acc[2]), std::bit_cast<uint32_t>(a.acc[3]),
                    std::bit_cast<uint32_t>(b.acc[0]), std::bit_cast<uint32_t>(b.acc[1]),
                    std::bit_cast<uint32_t>(b.acc[2]), std::bit_cast<uint32_t>(b.acc[3]),
                    std::bit_cast<uint32_t>(a.q), std::bit_cast<uint32_t>(b.q));
        for (uint32_t r = 0; r < 16; ++r)
            if (a.vi[r] != b.vi[r])
                std::printf("  vi%u ref %08x fast %08x\n", r, static_cast<uint32_t>(a.vi[r]), static_cast<uint32_t>(b.vi[r]));
        for (size_t at = 0, shown = 0; at < reference.data.size() && shown < 4; at += 16)
            if (std::memcmp(&reference.data[at], &fast.data[at], 16))
            {
                uint32_t x[4], y[4];
                std::memcpy(x, &reference.data[at], 16);
                std::memcpy(y, &fast.data[at], 16);
                std::printf("  data %04zx ref %08x %08x %08x %08x fast %08x %08x %08x %08x\n", at, x[0], x[1], x[2], x[3],
                            y[0], y[1], y[2], y[3]);
                ++shown;
            }
        for (uint32_t r = 0; r < 32; ++r)
            if (std::memcmp(a.vf[r], b.vf[r], 16))
                std::printf("  vf%u ref %08x %08x %08x %08x fast %08x %08x %08x %08x\n", r,
                            std::bit_cast<uint32_t>(a.vf[r][0]), std::bit_cast<uint32_t>(a.vf[r][1]),
                            std::bit_cast<uint32_t>(a.vf[r][2]), std::bit_cast<uint32_t>(a.vf[r][3]),
                            std::bit_cast<uint32_t>(b.vf[r][0]), std::bit_cast<uint32_t>(b.vf[r][1]),
                            std::bit_cast<uint32_t>(b.vf[r][2]), std::bit_cast<uint32_t>(b.vf[r][3]));
    }
    return what != nullptr;
}
} // namespace vu_random
