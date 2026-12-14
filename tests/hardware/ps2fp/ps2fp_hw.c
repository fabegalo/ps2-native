// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026, ps2-native contributors
//
// ps2fp_hw: records EE FPU and VU0 (macro mode) floating point results on a real PS2, for the operations
// whose behaviour has no physical result yet (include/ps2fp.h marks them [inconclusive]).
// Writes host:ps2fp_results.txt through ps2link, one line per operation:
//   <unit> <op> <a> <b> <acc> <result> <flags>      (all hexadecimal; flags = FCR31, or MAC<<16 | status)
// Compare with: ps2n-ps2fp-tests --hardware-log ps2fp_results.txt
#include <stdio.h>
#include <tamtypes.h>

static FILE *out;
static u32 seed = 0x2545F491u;

static u32 next(void)
{
    seed = seed * 1664525u + 1013904223u;
    return seed;
}

// A normal number with a random mantissa and sign, exponent in [lo, hi].
static u32 randomNormal(u32 lo, u32 hi)
{
    return (next() & 0x807FFFFFu) | ((lo + next() % (hi - lo + 1u)) << 23);
}

static void record(const char *unit, const char *op, u32 a, u32 b, u32 acc, u32 result, u32 flags)
{
    fprintf(out, "%s %s %08x %08x %08x %08x %08x\n", unit, op, a, b, acc, result, flags);
}

// ---- EE COP1 ---------------------------------------------------------------------------------------------
#define EE_BINARY(name, insn)                                                                     \
    static u32 ee_##name(u32 a, u32 b, u32 *fcr)                                                  \
    {                                                                                             \
        u32 r, f;                                                                                 \
        __asm__ volatile("ctc1 $0, $31\n mtc1 %2, $f0\n mtc1 %3, $f1\n sync.p\n" insn "\n"         \
                         "mfc1 %0, $f2\n cfc1 %1, $31\n"                                          \
                         : "=r"(r), "=r"(f) : "r"(a), "r"(b) : "$f0", "$f1", "$f2", "memory");    \
        *fcr = f;                                                                                 \
        return r;                                                                                 \
    }
EE_BINARY(add, "add.s $f2, $f0, $f1")
EE_BINARY(sub, "sub.s $f2, $f0, $f1")
EE_BINARY(mul, "mul.s $f2, $f0, $f1")
EE_BINARY(div, "div.s $f2, $f0, $f1")
EE_BINARY(rsqrt, "rsqrt.s $f2, $f0, $f1")
EE_BINARY(sqrt, "sqrt.s $f2, $f1")

static u32 ee_madd(u32 acc, u32 a, u32 b, u32 *fcr)
{
    u32 r, f;
    __asm__ volatile("ctc1 $0, $31\n mtc1 %2, $f0\n mtc1 %3, $f1\n mtc1 %4, $f3\n mtc1 $0, $f4\n"
                     "adda.s $f3, $f4\n madd.s $f2, $f0, $f1\n mfc1 %0, $f2\n cfc1 %1, $31\n"
                     : "=r"(r), "=r"(f) : "r"(a), "r"(b), "r"(acc) : "$f0", "$f1", "$f2", "$f3", "$f4", "memory");
    *fcr = f;
    return r;
}

// ---- VU0 macro mode: four independent lanes per instruction -----------------------------------------------
static u32 va[4] __attribute__((aligned(16)));
static u32 vb[4] __attribute__((aligned(16)));
static u32 vc[4] __attribute__((aligned(16)));
static u32 vr[4] __attribute__((aligned(16)));
static const u32 vone[4] __attribute__((aligned(16))) = {0x3F800000u, 0x3F800000u, 0x3F800000u, 0x3F800000u};

#define VU_BINARY(name, insn)                                                                     \
    static u32 vu_##name(void)                                                                    \
    {                                                                                             \
        u32 mac, status;                                                                          \
        __asm__ volatile("ctc2 $0, $vi16\n lqc2 $vf1, 0(%2)\n lqc2 $vf2, 0(%3)\n lqc2 $vf4, 0(%4)\n" \
                         "lqc2 $vf5, 0(%6)\n vmula.xyzw $ACC, $vf4, $vf5\n vnop\n" insn             \
                         "\n vnop\n vnop\n vnop\n"                                                \
                         "sqc2 $vf3, 0(%5)\n cfc2 %0, $vi17\n cfc2 %1, $vi16\n"                    \
                         : "=r"(mac), "=r"(status)                                               \
                         : "r"(va), "r"(vb), "r"(vc), "r"(vr), "r"(vone) : "memory");            \
        return (mac << 16) | (status & 0xFFFFu);                                                  \
    }
// ACC is preloaded with vc * 1.0, which a power-of-two multiplier leaves exact.
VU_BINARY(add, "vadd.xyzw $vf3, $vf1, $vf2")
VU_BINARY(sub, "vsub.xyzw $vf3, $vf1, $vf2")
VU_BINARY(mul, "vmul.xyzw $vf3, $vf1, $vf2")
VU_BINARY(madd, "vmadd.xyzw $vf3, $vf1, $vf2")
VU_BINARY(max, "vmax.xyzw $vf3, $vf1, $vf2")
VU_BINARY(min, "vmini.xyzw $vf3, $vf1, $vf2")
VU_BINARY(ftoi0, "vftoi0.xyzw $vf3, $vf1")
VU_BINARY(ftoi4, "vftoi4.xyzw $vf3, $vf1")
VU_BINARY(ftoi12, "vftoi12.xyzw $vf3, $vf1")
VU_BINARY(ftoi15, "vftoi15.xyzw $vf3, $vf1")
VU_BINARY(itof0, "vitof0.xyzw $vf3, $vf1")
VU_BINARY(itof4, "vitof4.xyzw $vf3, $vf1")

static u32 vu_q(int op, u32 a, u32 b, u32 *status)
{
    u32 q, s;
    va[0] = a;
    vb[0] = b;
    if (op == 0)
        __asm__ volatile("ctc2 $0, $vi16\n lqc2 $vf1, 0(%2)\n lqc2 $vf2, 0(%3)\n vdiv $Q, $vf1x, $vf2x\n vwaitq\n"
                         "cfc2 %0, $vi22\n cfc2 %1, $vi16\n" : "=r"(q), "=r"(s) : "r"(va), "r"(vb) : "memory");
    else if (op == 1)
        __asm__ volatile("ctc2 $0, $vi16\n lqc2 $vf2, 0(%3)\n vsqrt $Q, $vf2x\n vwaitq\n"
                         "cfc2 %0, $vi22\n cfc2 %1, $vi16\n" : "=r"(q), "=r"(s) : "r"(va), "r"(vb) : "memory");
    else
        __asm__ volatile("ctc2 $0, $vi16\n lqc2 $vf1, 0(%2)\n lqc2 $vf2, 0(%3)\n vrsqrt $Q, $vf1x, $vf2x\n vwaitq\n"
                         "cfc2 %0, $vi22\n cfc2 %1, $vi16\n" : "=r"(q), "=r"(s) : "r"(va), "r"(vb) : "memory");
    *status = s & 0xFFFFu;
    return q;
}

static void vuVector(const char *op, u32 (*run)(void))
{
    const u32 flags = run();
    int lane;
    for (lane = 0; lane < 4; ++lane)
        record("vu0", op, va[lane], vb[lane], vc[lane], vr[lane], flags);
}

// ---- operand sets --------------------------------------------------------------------------------------
// Pairs that separate the candidate models: random normals, multiplicands with low bits against multipliers
// with negative Booth rows below column 15, exponent gaps 1..30 for add/sub, and range edges.
static void operands(int i, u32 *a, u32 *b)
{
    switch (i & 7)
    {
    case 0:
    case 1:
        *a = randomNormal(100, 154);
        *b = randomNormal(100, 154);
        break;
    case 2: // multiplicand with low bits set, multiplier with many 1-0 Booth patterns in bits 0..15
        *a = randomNormal(120, 134) | (next() & 0x7Fu);
        *b = (randomNormal(120, 134) & 0xFFFF0000u) | 0xAAAAu ^ (next() & 0x0F0Fu);
        break;
    case 3: // effective subtraction across an exponent gap of 1..30
    {
        const u32 gap = 1u + next() % 30u;
        *a = randomNormal(140, 150);
        *b = ((*a ^ 0x80000000u) & 0x80000000u) | (next() & 0x007FFFFFu) | ((((*a >> 23) & 0xFFu) - gap) << 23);
        break;
    }
    case 4: // near the overflow edge, exponent 255 included
        *a = randomNormal(200, 255);
        *b = randomNormal(120, 140);
        break;
    case 5: // near the underflow edge
        *a = randomNormal(1, 30);
        *b = randomNormal(90, 127);
        break;
    case 6: // denormal patterns and zeros
        *a = next() & 0x807FFFFFu;
        *b = randomNormal(110, 140);
        break;
    default:
        *a = randomNormal(126, 128);
        *b = randomNormal(126, 128);
        break;
    }
}

int main(void)
{
    int i, lane;
    u32 a, b, acc, r, flags;
    out = fopen("host:ps2fp_results.txt", "w");
    if (!out)
    {
        printf("ps2fp_hw: cannot open host:ps2fp_results.txt\n");
        return 1;
    }
    fprintf(out, "# ps2fp_hw 1\n");
    for (i = 0; i < 4096; ++i)
    {
        operands(i, &a, &b);
        acc = randomNormal(110, 150);
        r = ee_add(a, b, &flags); record("ee", "add", a, b, 0, r, flags);
        r = ee_sub(a, b, &flags); record("ee", "sub", a, b, 0, r, flags);
        r = ee_mul(a, b, &flags); record("ee", "mul", a, b, 0, r, flags);
        r = ee_mul(b, a, &flags); record("ee", "mul", b, a, 0, r, flags);
        r = ee_div(a, b, &flags); record("ee", "div", a, b, 0, r, flags);
        r = ee_sqrt(0, b, &flags); record("ee", "sqrt", 0, b, 0, r, flags);
        r = ee_rsqrt(a, b, &flags); record("ee", "rsqrt", a, b, 0, r, flags);
        r = ee_madd(acc, a, b, &flags); record("ee", "madd", a, b, acc, r, flags);
        r = vu_q(0, a, b, &flags); record("vu0", "div", a, b, 0, r, flags);
        r = vu_q(1, a, b, &flags); record("vu0", "sqrt", 0, b, 0, r, flags);
        r = vu_q(2, a, b, &flags); record("vu0", "rsqrt", a, b, 0, r, flags);
        if ((i & 3) == 3)
        {
            for (lane = 0; lane < 4; ++lane)
            {
                operands(i - lane, &va[lane], &vb[lane]);
                vc[lane] = randomNormal(110, 150);
            }
            vuVector("add", vu_add);
            vuVector("sub", vu_sub);
            vuVector("mul", vu_mul);
            vuVector("madd", vu_madd);
            vuVector("max", vu_max);
            vuVector("min", vu_min);
            vuVector("ftoi0", vu_ftoi0);
            vuVector("ftoi4", vu_ftoi4);
            vuVector("ftoi12", vu_ftoi12);
            vuVector("ftoi15", vu_ftoi15);
            for (lane = 0; lane < 4; ++lane)
                va[lane] = next();
            vuVector("itof0", vu_itof0);
            vuVector("itof4", vu_itof4);
        }
    }
    fprintf(out, "# end\n");
    fclose(out);
    printf("ps2fp_hw: done\n");
    return 0;
}
