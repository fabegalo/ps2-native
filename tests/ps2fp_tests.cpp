// ps2fp reference against results recorded on a real PS2, plus model self-checks.
#include "ps2fp.h"
#include "ps2_runtime_macros.h"
#include "runtime/ps2_vu_ops.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cfenv>
#include <fstream>
#include <sstream>
#include <map>
#include <random>
#include <string>

namespace
{
    struct Vector
    {
        const char *op;
        uint32_t acc, a, b, expected;
    };

    const Vector kHardware[] = {
#include "data/ps2fp_ee_fpu_vectors.inc"
#include "data/ps2fp_console_vectors.inc"
    };

    struct EfuVector
    {
        uint32_t code, fs[4], expected;
    };

    const EfuVector kEfu[] = {
#include "data/vu_efu_vectors.inc"
    };

    bool evaluate(const Vector &v, uint32_t &actual)
    {
        const std::string op = v.op;
        if (op == "abs") actual = v.a & 0x7FFFFFFFu;
        else if (op == "mov") actual = v.a;
        else if (op == "neg") actual = v.a ^ 0x80000000u;
        else if (op == "add" || op == "adda") actual = ps2fp::add(v.a, v.b).value;
        else if (op == "sub" || op == "suba") actual = ps2fp::sub(v.a, v.b).value;
        else if (op == "max") actual = ps2fp::max(v.a, v.b);
        else if (op == "min") actual = ps2fp::min(v.a, v.b);
        else if (op == "mul" || op == "mula") actual = ps2fp::mul(v.a, v.b).value;
        else if (op == "div") actual = ps2fp::div(v.a, v.b).value;
        else if (op == "madd" || op == "madda") actual = ps2fp::madd(v.acc, v.a, v.b).value;
        else if (op == "msub" || op == "msuba") actual = ps2fp::msub(v.acc, v.a, v.b).value;
        else if (op == "sqrt") actual = ps2fp::sqrt(v.a).value;
        else if (op == "rsqrt") actual = ps2fp::rsqrt(v.a, v.b).value;
        else if (op == "cvt.w.s") actual = static_cast<uint32_t>(ps2fp::toInt(v.a));
        else if (op == "cvt.s.w") actual = ps2fp::fromInt(static_cast<int32_t>(v.a));
        else if (op == "eq") actual = ps2fp::equal(v.a, v.b);
        else if (op == "lt") actual = ps2fp::less(v.a, v.b);
        else if (op == "le") actual = ps2fp::lessEqual(v.a, v.b);
        else if (op == "f") actual = 0u;
        else return false;
        return true;
    }

    int failures = 0;

    void check(bool ok, const char *what)
    {
        if (!ok)
        {
            std::printf("FAIL: %s\n", what);
            ++failures;
        }
    }

    // The four-lane VU operation against the reference, value and flags, on ordinary and edge operands.
    template <ps2x::vu::FmacOp Op>
    long fmacMismatches(std::mt19937 &random, int count)
    {
        using namespace ps2x::vu;
        const auto word = [&random](uint32_t kind) {
            uint32_t x = random();
            if (kind & 1u)
                x = (x & 0x807FFFFFu) | ((110u + random() % 36u) << 23);
            if (kind & 2u)
                x &= ~((1u << (random() % 24u)) - 1u); // short mantissas, as constants have
            const uint32_t edge = random() & 127u;
            return edge < 4u ? x & 0x80000000u : edge < 6u ? x & 0x807FFFFFu : edge < 8u ? x | 0x7F800000u : x;
        };
        long bad = 0;
        for (int i = 0; i < count; ++i)
        {
            alignas(16) uint32_t a[4], b[4], c[4], fast[4], exact[4];
            const uint32_t kind = random();
            for (int k = 0; k < 4; ++k)
            {
                a[k] = word(kind);
                b[k] = word(kind >> 2);
                c[k] = word(kind >> 4);
                if ((random() & 31u) == 0u) // cancellation
                    c[k] = ps2fp::mul(a[k], b[k]).value ^ (random() << 31);
                if ((random() & 31u) == 0u)
                    b[k] = a[k] ^ (random() << 31);
            }
            const auto load = [](const uint32_t *p) { return _mm_castsi128_ps(_mm_load_si128(reinterpret_cast<const __m128i *>(p))); };
            const uint32_t components = (kind >> 8) & 15u;
            FmacFlags f, g;
            _mm_store_ps(reinterpret_cast<float *>(fast), fmac<Op>(load(a), load(b), load(c), components, f));
            _mm_store_ps(reinterpret_cast<float *>(exact), detail::fmacExact<Op>(load(a), load(b), load(c), components, g));
            bool same = f.zero == g.zero && f.sign == g.sign && f.under == g.under && f.over == g.over && f.sticky == g.sticky;
            for (uint32_t k = 0; k < 4u; ++k)
                same = same && (!(components & (1u << k)) || fast[k] == exact[k]);
            if constexpr (Op == FmacOp::Add || Op == FmacOp::Sub || Op == FmacOp::Mul) // the EE's VU0 macros
            {
                _mm_store_ps(reinterpret_cast<float *>(fast), Op == FmacOp::Add   ? ps2_vadd(load(a), load(b))
                                                              : Op == FmacOp::Sub ? ps2_vsub(load(a), load(b))
                                                                                  : ps2_vmul(load(a), load(b)));
                same = same && std::memcmp(fast, exact, sizeof fast) == 0;
            }
            if (!same && bad++ < 2)
                for (int k = 0; k < 4; ++k)
                    std::printf("  op %d a=%08X b=%08X acc=%08X fast=%08X reference=%08X\n", static_cast<int>(Op), a[k], b[k], c[k], fast[k], exact[k]);
        }
        return bad;
    }

    // Compares a log written by tests/hardware/ps2fp/ps2fp_hw.elf on a real PS2 with the reference.
    int checkHardwareLog(const char *path)
    {
        std::ifstream in(path);
        if (!in)
        {
            std::printf("cannot read %s\n", path);
            return 2;
        }
        struct Count
        {
            long agree = 0, total = 0, flags = 0, flagsTotal = 0;
        };
        std::map<std::string, Count> counts;
        std::map<std::string, int> shown;
        std::string line, lastKey;
        unsigned lane = 0;
        while (std::getline(in, line))
        {
            if (line.empty() || line[0] == '#')
                continue;
            std::istringstream fields(line);
            std::string unit, op;
            uint32_t a, b, acc, result, flags;
            fields >> unit >> op >> std::hex >> a >> b >> acc >> result >> flags;
            if (!fields)
                continue;
            const std::string key = unit + " " + op;
            lane = key == lastKey ? (lane + 1u) & 3u : 0u;
            lastKey = key;
            ps2fp::Result model{0u, 0u};
            if (op == "add") model = ps2fp::add(a, b);
            else if (op == "sub") model = ps2fp::sub(a, b);
            else if (op == "mul")
                model = ps2fp::mul(a, b);
            else if (op == "madd") model = ps2fp::madd(acc, a, b);
            else if (op == "div") model = ps2fp::div(a, b);
            else if (op == "sqrt") model = ps2fp::sqrt(b);
            else if (op == "rsqrt") model = ps2fp::rsqrt(a, b);
            else if (op == "max") model = {ps2fp::max(a, b), 0u};
            else if (op == "min") model = {ps2fp::min(a, b), 0u};
            else if (op.rfind("ftoi", 0) == 0) model = {static_cast<uint32_t>(ps2fp::toFixed(a, std::stoi(op.substr(4)))), 0u};
            else if (op.rfind("itof", 0) == 0) model = {ps2fp::fromFixed(static_cast<int32_t>(a), std::stoi(op.substr(4))), 0u};
            else continue;
            Count &c = counts[key];
            ++c.total;
            if (model.value == result)
                ++c.agree;
            else if (shown[key]++ < 4)
                std::printf("  %s a=%08X b=%08X acc=%08X hardware=%08X ps2fp=%08X\n", key.c_str(), a, b, acc, result, model.value);
            if (unit == "ee")
            {
                ++c.flagsTotal;
                if ((flags & 0x0003C078u) == ps2fp::eeFcr31Bits(model.flags))
                    ++c.flags;
            }
            else if (op == "add" || op == "sub" || op == "mul" || op == "madd")
            {
                const uint32_t laneMask = 0x1111u << (3u - lane);
                ++c.flagsTotal;
                if (((flags >> 16) & laneMask) == ps2fp::vuMacBits(model, lane))
                    ++c.flags;
            }
        }
        for (const auto &[key, c] : counts)
        {
            std::printf("%-12s ps2fp %ld/%ld", key.c_str(), c.agree, c.total);
            if (c.flagsTotal)
                std::printf("  flags %ld/%ld", c.flags, c.flagsTotal);
            std::printf("\n");
        }
        return 0;
    }
}

int main(int argc, char **argv)
{
    if (argc == 3 && std::strcmp(argv[1], "--hardware-log") == 0)
        return checkHardwareLog(argv[2]);
    std::map<std::string, std::pair<int, int>> perOp; // passed, total
    for (const Vector &v : kHardware)
    {
        uint32_t actual = 0;
        if (!evaluate(v, actual))
        {
            std::printf("FAIL: no model for recorded op %s\n", v.op);
            ++failures;
            continue;
        }
        auto &count = perOp[v.op];
        ++count.second;
        if (actual == v.expected)
            ++count.first;
        else
        {
            std::printf("FAIL: %s acc=%08X a=%08X b=%08X hardware=%08X model=%08X\n", v.op, v.acc, v.a, v.b, v.expected, actual);
            ++failures;
        }
    }
    for (const auto &[op, count] : perOp)
        std::printf("%-8s %d/%d hardware results\n", op.c_str(), count.first, count.second);

    // F0bes, VU VMUL on hardware: 1.0 (multiplicand) * n.5 for n in 128..255 is one ulp low, the other order exact.
    for (int n = 128; n < 256; ++n)
    {
        float y = static_cast<float>(n) + 0.5f;
        uint32_t bits;
        std::memcpy(&bits, &y, sizeof bits);
        check(ps2fp::mul(0x3F800000u, bits).value == bits - 1u, "1.0 * n.5 is one ulp low");
        check(ps2fp::mul(bits, 0x3F800000u).value == bits, "n.5 * 1.0 is exact");
    }

    // The array product is the exact one or 2^15 less.
    std::mt19937 random(12345u);
    for (int i = 0; i < 200000; ++i)
    {
        const uint32_t a = (random() & 0x7FFFFFu) | 0x800000u;
        const uint32_t b = (random() & 0x7FFFFFu) | 0x800000u;
        const uint64_t exact = static_cast<uint64_t>(a) * b;
        const uint64_t model = ps2fp::mantissaProduct(a, b);
        if (model != exact && model != exact - 0x8000u)
        {
            std::printf("FAIL: array product %06X*%06X model=%012llX exact=%012llX\n", a, b,
                        static_cast<unsigned long long>(model), static_cast<unsigned long long>(exact));
            ++failures;
            break;
        }
    }
    check(ps2fp::mantissaProduct(0x800000u, 0x800000u) == (uint64_t{1} << 46), "power-of-two product is exact");

    // The VU's EFU functions and RSQRT's flags (issue 197: 1 / sqrt(-0) reads I and D), in the mode VU1Interpreter::run
    // sets: the host's chopped division and square root give all but the last digit.
    const unsigned hostMode = _mm_getcsr();
    _mm_setcsr(hostMode | 0xE040u);
    int efuPassed = 0;
    for (const EfuVector &v : kEfu)
    {
        float fs[4];
        std::memcpy(fs, v.fs, sizeof fs);
        const uint32_t p = ps2x::vu::floatToBits(ps2x::vu::efu(v.code, fs, 2u).value);
        efuPassed += p == v.expected;
        if (p != v.expected)
        {
            std::printf("FAIL: EFU %02X %08X %08X %08X %08X hardware=%08X model=%08X\n", v.code, v.fs[0], v.fs[1], v.fs[2], v.fs[3], v.expected, p);
            ++failures;
        }
    }
    std::printf("EFU      %d/%d hardware results\n", efuPassed, static_cast<int>(std::size(kEfu)));
    check(ps2x::vu::rsqrt(1.0f, -0.0f).statusDi == 0x30u, "RSQRT of -0 sets I and D");
    check(ps2x::vu::rsqrt(1.0f, 0.0f).statusDi == 0x20u, "RSQRT of +0 sets D");
    check(ps2x::vu::rsqrt(0.0f, 0.0f).statusDi == 0x10u, "0 / sqrt(0) sets I");
    check(ps2x::vu::rsqrt(1.0f, -4.0f).statusDi == 0x10u, "RSQRT of a negative sets I");
    _mm_setcsr(hostMode);

    // Flags.
    check(ps2fp::div(0x3F800000u, 0u).flags == ps2fp::kDivideByZero, "1/0 sets D");
    check(ps2fp::div(0u, 0u).flags == ps2fp::kInvalid, "0/0 sets I");
    check(ps2fp::sqrt(0xBF800000u).flags == ps2fp::kInvalid, "sqrt(-1) sets I");
    check(ps2fp::mul(0x7F800000u, 0x7F800000u).flags == ps2fp::kOverflow, "overflow sets O");
    check(ps2fp::mul(0x00800000u, 0x00800000u).flags == ps2fp::kUnderflow, "underflow sets U");
    check(ps2fp::eeFcr31Bits(ps2fp::kInvalid) == 0x00020040u, "FCR31 I matches fcr.expected (01020041)");
    check(ps2fp::eeFcr31Bits(ps2fp::kDivideByZero) == 0x00010020u, "FCR31 D matches fcr.expected (01010021)");
    check(ps2fp::eeFcr31Bits(ps2fp::kOverflow) == 0x00008010u, "FCR31 O matches fcr.expected (01008011)");

    // Fixed-point conversions agree with the EE conversion at n = 0.
    for (int32_t value : {0, 1, -1, 12345, -98765, INT32_MAX, INT32_MIN})
        check(ps2fp::fromFixed(value, 0) == ps2fp::fromInt(value), "ITOF0 equals CVT.S.W");
    check(ps2fp::toFixed(0x3F800000u, 4) == 16, "FTOI4 of 1.0 is 16");
    check(ps2fp::fromFixed(16, 4) == 0x3F800000u, "ITOF4 of 16 is 1.0");

    // The translated code's host fast paths give the reference value and flags. ADD, SUB and MUL rely on the
    // EE thread's round-toward-zero mode; DIV, SQRT and RSQRT hold in either mode.
    {
        const int saved = std::fegetround();
        std::mt19937 random(7);
        for (int mode = 0; mode < 2; ++mode)
        {
            std::fesetround(mode ? FE_TONEAREST : FE_TOWARDZERO);
            long mismatches = 0;
            for (int i = 0; i < 2000000; ++i)
            {
                uint32_t a = random(), b = random();
                if (i & 1)
                {
                    a = (a & 0x807FFFFFu) | ((100u + random() % 55u) << 23);
                    b = (b & 0x807FFFFFu) | ((100u + random() % 55u) << 23);
                }
                if (i % 7 == 3)
                    a &= 0x80000000u; // zero operands take the fast path too
                if (i % 11 == 5)
                    b &= 0x80000000u;
                const float fa = std::bit_cast<float>(a), fb = std::bit_cast<float>(b);
                if (static_cast<uint32_t>(ps2_cvt_w_s(fa)) != static_cast<uint32_t>(ps2fp::toInt(a)) ||
                    std::bit_cast<uint32_t>(ps2_fmax(fa, fb)) != ps2fp::max(a, b) ||
                    std::bit_cast<uint32_t>(ps2_fmin(fa, fb)) != ps2fp::min(a, b))
                    ++mismatches;
                const auto same = [&](float fast, uint32_t fcr, ps2fp::Result ref) {
                    if (std::bit_cast<uint32_t>(fast) == ref.value && fcr == ps2fp::eeFcr31Bits(ref.flags))
                        return;
                    if (mismatches++ < 4)
                        std::printf("  a=%08X b=%08X fast=%08X/%08X reference=%08X/%08X\n", a, b,
                                    std::bit_cast<uint32_t>(fast), fcr, ref.value, ps2fp::eeFcr31Bits(ref.flags));
                };
                uint32_t fcr = 0;
                float r = 0.0f;
                if (mode == 0)
                {
                    fcr = 0; r = ps2_fadd(fa, fb, &fcr); same(r, fcr, ps2fp::add(a, b));
                    fcr = 0; r = ps2_fsub(fa, fb, &fcr); same(r, fcr, ps2fp::sub(a, b));
                    fcr = 0; r = ps2_fmul(fa, fb, &fcr); same(r, fcr, ps2fp::mul(a, b));
                }
                fcr = 0; r = ps2_fdiv(fa, fb, &fcr); same(r, fcr, ps2fp::div(a, b));
                fcr = 0; r = ps2_fsqrt(fb, &fcr); same(r, fcr, ps2fp::sqrt(b));
                fcr = 0; r = ps2_frsqrt(fa, fb, &fcr); same(r, fcr, ps2fp::rsqrt(a, b));
            }
            if (mismatches)
                std::printf("  host fast path (%s): %ld mismatches\n", mode ? "nearest" : "chop", mismatches);
            check(mismatches == 0, "host fast paths equal the reference");
        }
        std::fesetround(saved);
    }

    // The VU's fast path, in the mode VU1Interpreter::run sets: chop, FTZ and DAZ.
    {
        using ps2x::vu::FmacOp;
        const unsigned saved = _mm_getcsr();
        _mm_setcsr(saved | 0xE040u);
        std::mt19937 random(99);
        const long mismatches = fmacMismatches<FmacOp::Add>(random, 1000000) + fmacMismatches<FmacOp::Sub>(random, 1000000) +
                                fmacMismatches<FmacOp::Mul>(random, 1000000) + fmacMismatches<FmacOp::Madd>(random, 1000000) +
                                fmacMismatches<FmacOp::Msub>(random, 1000000);
        _mm_setcsr(saved);
        check(mismatches == 0, "VU fast path equals the reference");
    }

    if (failures)
    {
        std::printf("%d failure(s)\n", failures);
        return 1;
    }
    std::printf("ps2fp: all checks passed\n");
    return 0;
}
