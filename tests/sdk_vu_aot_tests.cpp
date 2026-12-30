// Programs compiled by the offline VU recompiler (ps2xVu) against the VU core. The emitter build
// (PS2N_VU_AOT_EMIT) runs random microprograms in the core, records the programs and entry states it meets
// without a translation, the way a game does, and compiles them as ps2n would; the test build links that C++
// and runs the same programs both ways: registers, flags, Q/P/I/R, data memory and cycle counts must match,
// and compiled code must run most of the pairs. Composed trials compile only a program's leading pairs, as a
// routine body found in an executable is: compiled code leaves where the body ends and the core runs the rest.
#include "vu_random_programs.h"

#include <cstdlib>
#include <functional>
#include <fstream>
#include <iterator>
#include <map>
#include <string>

namespace
{
constexpr uint32_t kTrials = 2000;
constexpr uint32_t kControlTrials = 1000; // loops and calls (vu_random::makeControlTrial)
constexpr uint32_t kComposedTrials = 500; // a compiled body, then code it does not hold (makeComposedTrial)
constexpr uint32_t kJumpTrials = 300;     // register jumps to a pair that waits for a write in flight
constexpr uint32_t kAllTrials = kTrials + kControlTrials + kComposedTrials + kJumpTrials;
inline vu_random::Trial makeAnyTrial(uint32_t index)
{
    return index < kTrials ? vu_random::makeTrial()
           : index < kTrials + kControlTrials ? vu_random::makeControlTrial()
           : index < kTrials + kControlTrials + kComposedTrials ? vu_random::makeComposedTrial()
                                                                 : vu_random::makeControlTrial(true);
}
constexpr uint32_t kFiles = 8; // translation units the programs are spread over
}

#ifdef PS2N_VU_AOT_EMIT
#include "ps2xVu/vu_recompiler.h"

int main(int argc, char **argv)
{
    if (argc != 2)
        return 2; // the directory the sources go to
    GS gs;
    std::map<std::string, ps2x::vu::ProgramSource> programs;
    std::map<std::string, std::vector<std::string>> seen;
    for (uint32_t index = 0; index < kAllTrials; ++index)
    {
        const vu_random::Trial trial = makeAnyTrial(index);
        if (trial.bodyPairs)
        {
            ps2x::vu::ProgramSource source;
            source.unit = ps2x::vu::Unit::VU1;
            source.words.resize(trial.bodyPairs * 2u);
            std::memcpy(source.words.data(), trial.code.data(), trial.bodyPairs * 8u);
            source.entries.push_back({0u, std::string()});
            programs.emplace(ps2x::vu::programId(source) + "body", std::move(source));
            continue;
        }
        vu_random::run(trial, gs, [&](VU1Interpreter &vu) {
            vu.recordProgramMiss = [&](VU1Interpreter::Unit unit, uint32_t pc, uint32_t lo, const uint8_t *words, uint32_t bytes,
                                       const std::string &missState) {
                // Register and flag writes in flight only (VF, VI, ACC, drain, MAC/status/clip) and a branch backup:
                // compiled as a settled entry, which the core enters with them when nothing reads them before they
                // land (VuAotEntry::firstVf...). The comparison below checks that equivalence, cycles included.
                // Flag writes are read early in most such states: one in four of those keeps the settled entry only,
                // so the rest stay compiled.
                std::string state = missState;
                bool timingOnly = !state.empty(), flags = false;
                for (size_t at = 0; at < state.size() && timingOnly;)
                {
                    const uint8_t tag = static_cast<uint8_t>(state[at]);
                    const size_t size = tag == 1u ? 4u : tag == 2u || tag == 3u || tag == 5u ? 3u : tag == 4u || tag == 9u ? 2u : 0u;
                    timingOnly = size != 0u;
                    flags = flags || tag == 5u;
                    at += size;
                }
                if (timingOnly && (!flags || std::hash<std::string>{}(state + std::to_string(pc)) % 4u == 0u))
                    state.clear();
                ps2x::vu::ProgramSource source;
                source.unit = unit;
                source.lo = lo;
                source.words.resize(bytes / 4u);
                std::memcpy(source.words.data(), words, bytes);
                const std::string key = ps2x::vu::programId(source) + std::to_string(lo);
                auto [it, added] = programs.emplace(key, std::move(source));
                for (const auto &entry : it->second.entries)
                    if (entry.pc == pc && entry.state == state)
                        return;
                it->second.entries.push_back({pc, state});
            };
        });
    }
    std::vector<std::string> files(kFiles, ps2x::vu::translationUnitPrologue());
    std::vector<std::string> registrations(kFiles);
    uint32_t index = 0, failed = 0, nodes = 0, entries = 0, pairs = 0, exits = 0;
    for (const auto &[key, source] : programs)
    {
        const std::string symbol = "vu_test_" + std::to_string(index);
        const ps2x::vu::CompiledProgram compiled = ps2x::vu::compileProgram(source, symbol);
        if (!compiled.ok)
        {
            ++failed;
            continue;
        }
        nodes += compiled.nodes;
        entries += compiled.entries;
        pairs += compiled.pairs;
        exits += compiled.exits;
        files[index % kFiles] += compiled.code;
        registrations[index % kFiles] += "    VuAot::registerProgram(" + compiled.program + ");\n";
        ++index;
    }
    for (uint32_t file = 0; file < kFiles; ++file)
    {
        // Unchanged sources keep their time stamps, so the build does not compile them again.
        const std::string path = std::string(argv[1]) + "/sdk-vu-aot-programs-" + std::to_string(file) + ".cpp";
        const std::string text =
            files[file] + "void register_test_programs_" + std::to_string(file) + "()\n{\n" + registrations[file] + "}\n";
        std::ifstream existing(path, std::ios::binary);
        const std::string old{std::istreambuf_iterator<char>(existing), std::istreambuf_iterator<char>()};
        existing.close();
        if (old != text)
            std::ofstream(path, std::ios::binary) << text;
    }
    std::printf("%u programs (%u not compiled), %u entries, %u blocks, %u pairs, %u exits\n", index, failed, entries, nodes,
                pairs, exits);
    return index == 0 ? 1 : 0;
}
#else
void register_test_programs_0();
void register_test_programs_1();
void register_test_programs_2();
void register_test_programs_3();
void register_test_programs_4();
void register_test_programs_5();
void register_test_programs_6();
void register_test_programs_7();

int main()
{
    using namespace vu_random;
    for (const auto registerPrograms : {register_test_programs_0, register_test_programs_1, register_test_programs_2,
                                        register_test_programs_3, register_test_programs_4, register_test_programs_5,
                                        register_test_programs_6, register_test_programs_7})
        registerPrograms();
    GS gs;
    int failures = 0;
    uint64_t programs = 0, compiledPairs = 0, interpreted = 0, budget = 0, composedPairs = 0;
    for (uint32_t index = 0; index < kAllTrials && failures < 10; ++index)
    {
        const Trial trial = makeAnyTrial(index);
        const Snapshot reference = run(trial, gs, [](VU1Interpreter &vu) { vu.setAotEnabled(false); });
        const Snapshot compiled = run(trial, gs, [](VU1Interpreter &) {});
        failures += differs(index, trial, reference, compiled);
        if (trial.bodyPairs)
        {
            composedPairs += compiled.aotPairs; // the tail is the core's by design
            continue;
        }
        programs += compiled.aotPrograms;
        compiledPairs += compiled.aotPairs;
        interpreted += compiled.interpretedPairs;
        budget += compiled.budgetPairs;
        if (index + 1u == kTrials || index + 1u == kTrials + kControlTrials)
            std::printf("%s trials: pairs compiled %llu, interpreted %llu\n", index < kTrials ? "plain" : "control",
                        static_cast<unsigned long long>(compiledPairs), static_cast<unsigned long long>(interpreted));
    }
    std::printf("all trials: compiled programs entered %llu, pairs compiled %llu, interpreted %llu, to end a slice %llu\n",
                static_cast<unsigned long long>(programs), static_cast<unsigned long long>(compiledPairs),
                static_cast<unsigned long long>(interpreted), static_cast<unsigned long long>(budget));
    std::printf("composed trials: body pairs compiled %llu\n", static_cast<unsigned long long>(composedPairs));
    if (compiledPairs == 0 || interpreted > compiledPairs / 10u || composedPairs == 0)
        failures += 1;
    std::printf(failures ? "VU AOT: %d failures\n" : "VU AOT programs match the core%.0d\n", failures);
    return failures ? 1 : 0;
}
#endif
