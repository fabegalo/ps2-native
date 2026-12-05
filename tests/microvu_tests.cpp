// Synthetic VU1 programs exercise the same bridge used by MSCAL/MSCNT in games.
#include "pcsx2_microvu.h"
#include "vu_pcsx2/pcsx2_vu1_bridge.h"
#include <array>
#include <cstdint>
#include <cfenv>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
constexpr uint32_t lowerNop = 0x8000033c, upperNop = 0x000002ff;
alignas(16) std::array<uint8_t, 0x4000> micro{}, memory{};
uint64_t generation = 0;
size_t pc = 0;
std::vector<uint8_t> packets;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
void begin() { micro.fill(0); pc = 0; ++generation; packets.clear(); }
void pair(uint32_t lower = lowerNop, uint32_t upper = upperNop) {
    const uint32_t words[]{lower, upper};
    require(pc + sizeof words <= micro.size(), "fixture microcode overflow");
    std::memcpy(micro.data() + pc, words, sizeof words);
    pc += sizeof words;
}
void end() { pair(lowerNop, upperNop | 0x40000000); pair(); }
pcsx2vu1::RunResult run(int64_t start = 0, uint64_t budget = 65536, bool d = false, bool t = false) {
    return pcsx2vu1::run(micro.data(), memory.data(), start, 0x123, 0x234, d, t, budget,
        [](const uint8_t* data, uint32_t size) { packets.insert(packets.end(), data, data + size); }, generation);
}
uint32_t word(size_t offset) {
    uint32_t value; std::memcpy(&value, memory.data() + offset, sizeof value); return value;
}
}

int main(int argc, char**) {
    try {
        if (argc == 1) require(ps2n_microvu_install(), "microVU installation failed");
        else {
            _putenv_s("PS2N_VU1_MICROVU", "0");
            _putenv_s("PS2N_VU0_MICROVU", "0");
            require(!ps2n_microvu_install(), "forced interpreter fallback was ignored");
        }

        // Different MSCAL entry points must have independent compiled-range caches.
        begin();
        pc = 0x100;
        pair(0x10020001); pair(0x0b020000); end(); // vi2=1; ISW.x vi2,0(vi0).
        pc = 0x200;
        pair(0x10020002); pair(0x0b020001); end(); // vi2=2; ISW.x vi2,1(vi0).
        require(run(0x100).finished && word(0) == 1, "MSCAL entry A failed");
        require(run(0x200).finished && word(16) == 2, "MSCAL entry B failed");
        if (argc == 1) {
            require(ps2n_microvu_entry(1) == 0x200, "VU1 cache retained another MSCAL entry");
            for (uint32_t value = 3; value < 10; ++value) {
                const uint32_t instruction = 0x10020000 | value;
                std::memcpy(micro.data() + 0x200, &instruction, sizeof instruction);
                ++generation;
                require(run(0x100).finished && word(0) == 1, "unmodified MSCAL entry changed");
                require(ps2n_microvu_entry(1) == 0x100, "MSCAL did not select entry A's cache");
                require(run(0x200).finished && word(16) == value, "modified MSCAL entry stayed stale");
            }
            begin(); pc = 0x300; pair(0x400007ff); pair();
            require(!run(0x300, 128).finished && ps2n_microvu_entry(1) == 0x300,
                    "nonzero bounded MSCAL entry failed");
            require(!run(-1, 128).finished && ps2n_microvu_entry(1) == 0x300,
                    "MSCNT replaced the existing program cache entry");
        }

        // A long not-taken branch chain makes microVU recursively compile the fallthroughs.
        // Windows' default 1 MiB thread stack is too small for commercial microprograms.
        begin();
        pair(0x800106bc); // XTOP vi1
        constexpr unsigned branches = 600;
        const unsigned destination = 1 + branches * 2;
        for (unsigned i = 0; i < branches; ++i) {
            const unsigned at = 1 + i * 2;
            pair(0x50000800 | (destination - at - 1)); // IBEQ vi1, vi0, end
            pair(); // delay slot
        }
        pair(0x0b010000); // ISW.x vi1, 0(vi0)
        end();
        require(run().finished && word(0) == 0x123, "recursive branch program failed");

        begin();
        pair(0x01e10004); // LQ.xyzw vf1, 4(vi0)
        pair(lowerNop, 0x01e108a8); // ADD.xyzw vf2, vf1, vf1
        pair(0x03e01005); // SQ.xyzw vf2, 5(vi0)
        pair(0x800206bd); // XITOP vi2
        pair(0x0b020001); // ISW.x vi2, 1(vi0)
        end();
        const float input[]{1.0f, -2.0f, 0.5f, 4.0f};
        std::memcpy(memory.data() + 64, input, sizeof input);
        require(run().finished && word(16) == 0x234, "VU1 TOP/ITOP mapping failed");
        const float expected[]{2.0f, -4.0f, 1.0f, 8.0f};
        require(!std::memcmp(memory.data() + 80, expected, sizeof expected), "VU1 vector result failed");
        const float changed[]{2.0f, 3.0f, -1.0f, -0.5f};
        std::memcpy(memory.data() + 64, changed, sizeof changed);
        require(run().finished && word(80) == 0x40800000, "VIF data update was not visible");

        begin();
        pair(0x01e10004); // LQ.xyzw vf1, 4(vi0)
        pair(0x01e20005); // LQ.xyzw vf2, 5(vi0)
        pair(lowerNop, 0x01e208e8); // ADD.xyzw vf3, vf1, vf2
        pair(0x03e01806); // SQ.xyzw vf3, 6(vi0)
        end();
        const uint32_t roundingInput[]{0x3f800000, 0xbf800000, 0x3f800000, 0xbf800000,
            0x33c00000, 0xb3c00000, 0x33c00000, 0xb3c00000};
        std::memcpy(memory.data() + 64, roundingInput, sizeof roundingInput);
        std::fesetround(FE_TONEAREST);
        require(run().finished, "VU1 rounding program failed");
        require(std::fegetround() == FE_TONEAREST, "VU1 changed host rounding mode");
        require(!std::memcmp(memory.data() + 96, roundingInput, 16), "VU1 did not round toward zero");

        begin();
        pair(0x10030010); // IADDIU vi3, vi0, 16
        pair(0x80001efc); // XGKICK vi3
        end();
        const std::array<uint64_t, 4> packet{0x1000000000008001ull, 0xfull, 0x12345678, 0};
        std::memcpy(memory.data() + 256, packet.data(), sizeof packet);
        require(run().finished, "XGKICK program failed");
        require(packets.size() == sizeof packet && !std::memcmp(packets.data(), packet.data(), sizeof packet),
            "PATH1 packet differs");

        // Same entry address, new generation: old compiled instructions must not survive.
        begin(); pair(0x10010055); pair(0x0b010002); end();
        require(run().finished && word(32) == 0x55, "microcode invalidation failed");
        begin(); pair(0x10010066); pair(0x0b010002); end();
        require(run().finished && word(32) == 0x66, "stale compiled microcode reused");

        // A bounded infinite loop must return unfinished and allow MSCNT to resume.
        begin(); pair(0x400007ff); pair();
        require(!run(0, 128).finished && !run(-1, 128).finished, "VU1 cycle budget/MSCNT failed");
        begin();
        pair(0x80020bbc); // DIV Q, vf1.x, vf2.x
        pair(0x2c010000); // FSAND vi1, 0: exact incoming flag state
        pair(0x500007fd); // IBEQ vi0, vi0, start
        pair();
        require(!run(0, 128).finished, "VU1 flag-dependent loop failed");
        begin(); end();
        require(run().finished, "MSCAL after bounded execution failed");

        begin(); pair(lowerNop, upperNop | 0x08000000); end();
        const auto stopped = run(0, 128, false, true);
        require(stopped.finished && stopped.stoppedByT, "VU1 T-bit stop was lost");
        require(run(-1).finished, "MSCNT after T-bit failed");
        begin(); pair(lowerNop, upperNop | 0x10000000); end();
        require(run(0, 128, false).finished, "disabled VU1 D-bit did not finish");
        const auto debugStop = run(0, 128, true);
        require(debugStop.finished && debugStop.stoppedByD, "VU1 D-bit stop failed");
        require(run(-1, 128, true).finished, "MSCNT after D-bit failed");
        std::cout << "VU1 bridge programs passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n'; return 1;
    }
}
