// ps2fp reference against results recorded on a real PS2, plus model self-checks.
#include "ps2fp.h"
#include "ps2_runtime_macros.h"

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

    // Compares a log written by tests/hardware/ps2fp/ps2fp_hw.elf on a real PS2 with the reference and
    // with the candidate models of the operations still marked [inconclusive].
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
            long agree = 0, total = 0, candidate = 0, flags = 0, flagsTotal = 0;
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
            uint32_t candidate = 0u;
            bool hasCandidate = false;
            if (op == "add") model = ps2fp::add(a, b);
            else if (op == "sub") model = ps2fp::sub(a, b);
            else if (op == "mul")
            {
                model = ps2fp::mul(a, b);
                if (!ps2fp::isZero(a) && !ps2fp::isZero(b))
                {
                    // The candidate row-cut model through the same packing as mul.
                    const uint64_t p = ps2fp::boothRowCutProduct((a & 0x7FFFFFu) | 0x800000u, (b & 0x7FFFFFu) | 0x800000u);
                    const uint64_t e = ps2fp::mantissaProduct((a & 0x7FFFFFu) | 0x800000u, (b & 0x7FFFFFu) | 0x800000u);
                    const int shift = (e >> 47) ? 24 : 23;
                    candidate = model.value - static_cast<uint32_t>((e >> shift) - (p >> shift));
                    hasCandidate = !model.flags;
                }
            }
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
            if (hasCandidate && candidate == result)
                ++c.candidate;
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
            if (key.find("mul") != std::string::npos)
                std::printf("  row-cut candidate %ld", c.candidate);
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

    // Model self-checks: with no row below the cut the Booth sum is the exact product.
    std::mt19937 random(12345u);
    for (int i = 0; i < 200000; ++i)
    {
        const uint32_t a = (random() & 0x7FFFFFu) | 0x800000u;
        const uint32_t b = (random() & 0x7FFFFFu) | 0x800000u;
        const uint64_t exact = static_cast<uint64_t>(a) * b;
        const uint64_t model = ps2fp::boothRowCutProduct(a, b);
        if (model > exact || exact - model >= (uint64_t{1} << 19))
        {
            std::printf("FAIL: Booth product %06X*%06X model=%012llX exact=%012llX\n", a, b,
                        static_cast<unsigned long long>(model), static_cast<unsigned long long>(exact));
            ++failures;
            break;
        }
    }
    check(ps2fp::mantissaProduct(0x800000u, 0x800000u) == (uint64_t{1} << 46), "power-of-two product is exact");
    check(ps2fp::mantissaProduct(0xC00001u, 0x800001u) == uint64_t{0xC00001u} * 0x800001u, "other multiplicands stay exact");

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

    if (failures)
    {
        std::printf("%d failure(s)\n", failures);
        return 1;
    }
    std::printf("ps2fp: all checks passed\n");
    return 0;
}
