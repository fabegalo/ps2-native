// Optional VU measurements on a game's real programs, off by default.
//
// PS2N_VU_CAPTURE=file: samples VU0/VU1 program starts while the game runs: the core's state, code and data
// before execute(). PS2N_VU_CAPTURE_AFTER (seconds, default 120) skips the boot and the load; one VU0 start in
// PS2N_VU_CAPTURE_EVERY_VU0 (default 97) and one VU1 start in PS2N_VU_CAPTURE_EVERY_VU1 (default 3) are kept, at
// most 100 VU0 and 300 VU1 records or 64 MiB.
//
// PS2N_VU_BENCH=file: replays every record with the game's compiled programs and in the VU core alone, from the
// same state, code and data, PS2N_VU_BENCH_REPEAT times each (default 5); prints the time per pair both ways,
// the heaviest programs, and any record whose results (registers, flags, Q/P/I/R, cycles, data) differ between
// the compiled programs, the core's fast mode and its cycle-stepped reference. PS2N_VU_BENCH_PROFILE=n then replays
// the compiled path alone n more times, for a sampling profiler.
//
// PS2N_VU_INTERP_LOG=1: counts the pairs the core interprets in fast mode, by unit, starting PC and the reason
// the core runs them (a lookup miss, compiled code leaving to the core, ...); the largest are printed at exit.
#include "ps2n_vu_bench.h"

#include "runtime/ps2_vu1.h"
#include "runtime/ps2_vu_capture.h"
#include "runtime/gs/gs_frontend.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <tuple>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <vector>

namespace
{
struct RecordHeader
{
    char magic[4];
    uint32_t unit, codeSize, dataSize, startPc, top, itop, maxCycles, stateSize;
};

struct Record
{
    RecordHeader header{};
    VU1State state{};
    std::vector<uint8_t> code, data;
};

constexpr uint32_t kMaxRecords[2] = {100, 300}; // VU0, VU1
constexpr uint64_t kMaxBytes = 64ull << 20;

struct Capture
{
    std::mutex mutex;
    std::ofstream out;
    std::chrono::steady_clock::time_point start;
    double after = 120.0;
    uint64_t every[2] = {97, 3}, seen[2] = {};
    uint32_t records[2] = {};
    uint64_t bytes = 0;
};
Capture *g_capture = nullptr;

uint64_t envNumber(const char *name, uint64_t fallback)
{
    const char *value = std::getenv(name);
    return value && *value ? std::strtoull(value, nullptr, 10) : fallback;
}

void capture(VU1Interpreter &vu, ps2x::vu::Unit unit, const uint8_t *code, uint32_t codeSize, const uint8_t *data,
             uint32_t dataSize, uint32_t startPc, uint32_t top, uint32_t itop, uint32_t maxCycles)
{
    Capture &c = *g_capture;
    const std::lock_guard lock(c.mutex);
    const uint32_t u = unit == ps2x::vu::Unit::VU1 ? 1u : 0u;
    if (c.records[u] >= kMaxRecords[u] ||
        std::chrono::duration<double>(std::chrono::steady_clock::now() - c.start).count() < c.after ||
        c.seen[u]++ % c.every[u] != 0u)
        return;
    const uint64_t size = sizeof(RecordHeader) + sizeof(VU1State) + codeSize + dataSize;
    if (c.bytes + size > kMaxBytes)
        return;
    RecordHeader header{{'V', 'U', 'C', 'P'}, u, codeSize, dataSize, startPc,
                        top, itop, maxCycles, static_cast<uint32_t>(sizeof(VU1State))};
    c.out.write(reinterpret_cast<const char *>(&header), sizeof header);
    c.out.write(reinterpret_cast<const char *>(&vu.state()), sizeof(VU1State));
    c.out.write(reinterpret_cast<const char *>(code), codeSize);
    c.out.write(reinterpret_cast<const char *>(data), dataSize);
    c.out.flush();
    c.bytes += size;
    if (++c.records[u] == kMaxRecords[u])
        std::fprintf(stderr, "[vu-capture] vu%u: %u records written\n", u, c.records[u]);
}

std::vector<Record> load(const std::filesystem::path &file)
{
    std::ifstream in(file, std::ios::binary);
    if (!in)
        throw std::runtime_error("cannot open VU capture " + file.string());
    std::vector<Record> records;
    for (Record r; in.read(reinterpret_cast<char *>(&r.header), sizeof r.header);)
    {
        if (std::memcmp(r.header.magic, "VUCP", 4) != 0 || r.header.stateSize != sizeof(VU1State))
            throw std::runtime_error("VU capture format mismatch");
        r.code.resize(r.header.codeSize);
        r.data.resize(r.header.dataSize);
        in.read(reinterpret_cast<char *>(&r.state), sizeof r.state);
        in.read(reinterpret_cast<char *>(r.code.data()), r.code.size());
        in.read(reinterpret_cast<char *>(r.data.data()), r.data.size());
        if (!in)
            throw std::runtime_error("truncated VU capture");
        records.push_back(std::move(r));
    }
    return records;
}

struct Outcome
{
    VU1State state{};
    std::vector<uint8_t> data;
    uint64_t compiled = 0, interpreted = 0, slice = 0;
    double seconds = 0.0;
};

Outcome replay(const Record &r, bool aot, GS &gs, bool fast = true)
{
    // One core per unit for the whole bench: what it knows about the microcode stays, as in a game.
    static VU1Interpreter cores[2]{VU1Interpreter(ps2x::vu::Unit::VU0), VU1Interpreter(ps2x::vu::Unit::VU1)};
    VU1Interpreter *const vu = &cores[r.header.unit ? 1 : 0];
    vu->aotPairs = vu->interpretedPairs = vu->budgetPairs = 0;
    vu->setAotEnabled(aot);
    vu->setFastMode(fast);
    vu->reset();
    vu->state() = r.state;
    std::vector<uint8_t> code = r.code;
    Outcome o;
    o.data = r.data;
    const auto start = std::chrono::steady_clock::now();
    vu->execute(code.data(), r.header.codeSize, o.data.data(), r.header.dataSize, gs, nullptr, r.header.startPc,
                r.header.top, r.header.itop, r.header.maxCycles);
    for (int call = 0; call < 4096 && !vu->lastRunEnded(); ++call)
        vu->resume(code.data(), r.header.codeSize, o.data.data(), r.header.dataSize, gs, nullptr, r.header.top,
                   r.header.itop, r.header.maxCycles);
    o.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    o.state = vu->state();
    o.compiled = vu->aotPairs;
    o.interpreted = vu->interpretedPairs;
    o.slice = vu->budgetPairs;
    return o;
}

const char *difference(const Outcome &a, const Outcome &b)
{
    const VU1State &x = a.state, &y = b.state;
    if (std::memcmp(x.vf, y.vf, sizeof x.vf)) return "vf";
    if (std::memcmp(x.vi, y.vi, sizeof x.vi)) return "vi";
    if (std::memcmp(x.acc, y.acc, sizeof x.acc)) return "acc";
    if (std::memcmp(&x.q, &y.q, 4) || std::memcmp(&x.p, &y.p, 4) || std::memcmp(&x.i, &y.i, 4) || x.r != y.r) return "q/p/i/r";
    if (x.mac != y.mac || x.status != y.status || x.clip != y.clip) return "flags";
    if (x.cycles != y.cycles || x.pc != y.pc) return "cycles/pc";
    if (a.data != b.data) return "data";
    return nullptr;
}
} // namespace

void ps2n_vu_capture_start(const std::filesystem::path &file)
{
    static Capture c;
    c.out.open(file, std::ios::binary | std::ios::trunc);
    if (!c.out)
        throw std::runtime_error("cannot write VU capture " + file.string());
    c.start = std::chrono::steady_clock::now();
    c.after = static_cast<double>(envNumber("PS2N_VU_CAPTURE_AFTER", 120));
    c.every[0] = std::max<uint64_t>(1, envNumber("PS2N_VU_CAPTURE_EVERY_VU0", 97));
    c.every[1] = std::max<uint64_t>(1, envNumber("PS2N_VU_CAPTURE_EVERY_VU1", 3));
    g_capture = &c;
    setVuRunCapture(capture);
}

int ps2n_vu_bench(const std::filesystem::path &file)
{
    const std::vector<Record> records = load(file);
    const uint64_t repeat = std::max<uint64_t>(1, envNumber("PS2N_VU_BENCH_REPEAT", 5));
    GS gs;
    struct Program
    {
        uint32_t runs = 0;
        uint64_t pairs = 0, compiled = 0;
        double aot = 0.0, core = 0.0;
    };
    std::map<std::pair<uint32_t, uint32_t>, Program> programs;
    double aotTotal = 0.0, coreTotal = 0.0;
    uint64_t pairsTotal = 0, compiledTotal = 0, sliceTotal = 0;
    uint32_t mismatches = 0;
    for (size_t index = 0; index < records.size(); ++index)
    {
        const Record &r = records[index];
        double aotBest = 1e30, coreBest = 1e30;
        Outcome aot, core;
        for (uint64_t round = 0; round < repeat; ++round)
        {
            aot = replay(r, true, gs);
            core = replay(r, false, gs);
            aotBest = std::min(aotBest, aot.seconds);
            coreBest = std::min(coreBest, core.seconds);
        }
        if (const char *what = difference(core, aot))
        {
            if (mismatches++ < 10)
                std::fprintf(stderr, "[vu-bench] record %zu (vu%u pc %04x): compiled and core differ in %s\n", index,
                             r.header.unit, r.header.startPc, what);
        }
        else if (const Outcome reference = replay(r, false, gs, false); const char *what = difference(reference, core))
        {
            if (mismatches++ < 10)
                std::fprintf(stderr,
                             "[vu-bench] record %zu (vu%u pc %04x): fast core and reference differ in %s"
                             " (cycles %llu/%llu, pc %04x/%04x, max cycles %u)\n",
                             index, r.header.unit, r.header.startPc, what,
                             static_cast<unsigned long long>(core.state.cycles),
                             static_cast<unsigned long long>(reference.state.cycles), core.state.pc,
                             reference.state.pc, r.header.maxCycles);
        }
        const uint64_t pairs = core.interpreted + core.slice;
        Program &p = programs[{r.header.unit, r.header.startPc}];
        ++p.runs;
        p.pairs += pairs;
        p.compiled += aot.compiled;
        p.aot += aotBest;
        p.core += coreBest;
        aotTotal += aotBest;
        coreTotal += coreBest;
        pairsTotal += pairs;
        compiledTotal += aot.compiled;
        sliceTotal += aot.slice;
    }
    // PS2N_VU_BENCH_PROFILE=n: n more rounds of the compiled path alone, for a sampling profiler.
    for (uint64_t round = 0, rounds = envNumber("PS2N_VU_BENCH_PROFILE", 0); round < rounds; ++round)
        for (const Record &r : records)
            replay(r, true, gs);
    std::fprintf(stderr,
                 "[vu-bench] records=%zu pairs=%llu compiled=%.1f%% slice-end=%llu | compiled path %.2f ms (%.2f ns/pair) | "
                 "core %.2f ms (%.2f ns/pair) | speedup %.2fx | mismatches=%u\n",
                 records.size(), static_cast<unsigned long long>(pairsTotal),
                 pairsTotal ? 100.0 * compiledTotal / pairsTotal : 0.0, static_cast<unsigned long long>(sliceTotal),
                 aotTotal * 1e3, pairsTotal ? aotTotal * 1e9 / pairsTotal : 0.0, coreTotal * 1e3,
                 pairsTotal ? coreTotal * 1e9 / pairsTotal : 0.0, aotTotal > 0 ? coreTotal / aotTotal : 0.0, mismatches);
    std::vector<std::pair<std::pair<uint32_t, uint32_t>, Program>> sorted(programs.begin(), programs.end());
    std::sort(sorted.begin(), sorted.end(), [](const auto &a, const auto &b) { return a.second.aot > b.second.aot; });
    for (size_t i = 0; i < sorted.size() && i < 15; ++i)
    {
        const auto &[key, p] = sorted[i];
        std::fprintf(stderr,
                     "[vu-bench]   vu%u pc=%04x runs=%u pairs/run=%llu compiled=%.0f%% share=%.1f%% compiled %.1f ns/pair, core %.1f ns/pair\n",
                     key.first, key.second, p.runs, static_cast<unsigned long long>(p.pairs / p.runs),
                     p.pairs ? 100.0 * p.compiled / p.pairs : 0.0, aotTotal > 0 ? 100.0 * p.aot / aotTotal : 0.0,
                     p.pairs ? p.aot * 1e9 / p.pairs : 0.0, p.pairs ? p.core * 1e9 / p.pairs : 0.0);
    }
    return mismatches ? 1 : 0;
}

namespace
{
struct InterpretedLog
{
    std::mutex mutex;
    bool started = false;
    std::map<std::tuple<uint32_t, uint32_t, uint32_t>, std::pair<uint64_t, uint64_t>> stretches; // pairs, count

    void print()
    {
        const std::lock_guard lock(mutex);
        if (!started)
            return;
        std::vector<std::pair<std::tuple<uint32_t, uint32_t, uint32_t>, std::pair<uint64_t, uint64_t>>> sorted(
            stretches.begin(), stretches.end());
        std::sort(sorted.begin(), sorted.end(), [](const auto &a, const auto &b) { return a.second.first > b.second.first; });
        static const char *const reasons[] = {"missing", "ended", "exited", "budget", "unsupported"};
        uint64_t total = 0;
        for (const auto &entry : sorted)
            total += entry.second.first;
        std::fprintf(stderr, "[vu-interp] %llu pairs interpreted in %zu places\n", static_cast<unsigned long long>(total),
                     sorted.size());
        for (size_t index = 0; index < sorted.size() && index < 20u; ++index)
        {
            const auto &[key, value] = sorted[index];
            const uint32_t reason = std::get<2>(key);
            std::fprintf(stderr, "[vu-interp]   vu%u pc=%04x %s%s: %llu pairs in %llu stretches\n", std::get<0>(key),
                         std::get<1>(key), (reason & 15u) < 5u ? reasons[reason & 15u] : "no lookup", (reason & 0x10u) ? " (region not walkable)" : "",
                         static_cast<unsigned long long>(value.first), static_cast<unsigned long long>(value.second));
        }
    }
};

InterpretedLog &interpretedLog()
{
    static InterpretedLog log;
    return log;
}
} // namespace

void ps2n_vu_interp_log_print()
{
    interpretedLog().print();
}

void ps2n_vu_interp_log_start()
{
    interpretedLog().started = true;
    setVuInterpretedRun([](ps2x::vu::Unit unit, uint32_t pc, uint32_t reason, uint64_t pairs) {
        InterpretedLog &log = interpretedLog();
        const std::lock_guard lock(log.mutex);
        auto &entry = log.stretches[{unit == ps2x::vu::Unit::VU1 ? 1u : 0u, pc, reason}];
        entry.first += pairs;
        ++entry.second;
    });
}
