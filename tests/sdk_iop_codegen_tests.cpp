#include "fixture.h"
#include "emulator/core/iop_cpu.h"
#include "emulator/core/iop_memory.h"
#include "emulator/services/iop_aot_registry.h"
#include "emulator/services/iop_module_loader.h"
#include <cstring>
#include <iostream>
#include <stdexcept>

using namespace ps2x::iop::detail;
namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
bool equal(const IopCpuState& a, const IopCpuState& b) {
    return a.gpr == b.gpr && a.hi == b.hi && a.lo == b.lo && a.pc == b.pc && a.cop0 == b.cop0 &&
        a.pendingLoadReg == b.pendingLoadReg && a.pendingLoadValue == b.pendingLoadValue &&
        a.pendingLoad == b.pendingLoad && a.branchPending == b.branchPending && a.branchTarget == b.branchTarget &&
        a.stopped == b.stopped && a.yielded == b.yielded && a.exception == b.exception;
}
}
int main() {
    try {
        registerFixture();
        IopMemory reference, native;
        const auto refModule = IopModuleLoader::load(kImage, reference);
        const auto nativeModule = IopModuleLoader::load(kImage, native);
        require(refModule && nativeModule && refModule.base == nativeModule.base && nativeModule.relocationsComplete,
                "Relocatable fixture did not load");
        IopAotRegistry registry;
        const auto& firstPatch = kPatches[0];
        const auto& secondPatch = kPatches[1];
        native.write32(nativeModule.base + secondPatch.offset, secondPatch.expected ^ 4u);
        bool rejectedPatch = false;
        try { registry.bind(kImage, nativeModule.base, nativeModule.size, true, native); }
        catch (const std::runtime_error&) { rejectedPatch = true; }
        require(rejectedPatch && registry.empty() &&
                native.read32(nativeModule.base + firstPatch.offset) == firstPatch.expected,
                "Failed fixup validation modified or published partially prepared code");
        native.write32(nativeModule.base + secondPatch.offset, secondPatch.expected);
        require(registry.bind(kImage, nativeModule.base, nativeModule.size, true, native) == kInstructionCount,
                "Generated module did not bind all executable instructions");
        for (const auto& patch : kPatches) {
            require(native.read32(nativeModule.base + patch.offset) == patch.replacement &&
                    reference.read32(refModule.base + patch.offset) == patch.expected,
                    "Fixup changed original content or failed to specialize loaded code");
            reference.write32(refModule.base + patch.offset, patch.replacement);
        }
        IopCpuCore core(reference);
        for (uint32_t address = 0x20000; address < 0x20100; address += 4) {
            reference.write32(address, 0xa5a5a5a5u);
            native.write32(address, 0xa5a5a5a5u);
        }
        IopCpuState clearing;
        clearing.pc = nativeModule.base;
        auto expectedClearing = clearing;
        unsigned clearSteps = 0;
        while (clearing.pc != nativeModule.base + kClearLoopBytes && clearSteps++ < 200) {
            const auto ran = registry.execute(clearing, native);
            require(ran && *ran == core.executeInstruction(expectedClearing) && equal(clearing, expectedClearing),
                    "Prepared clear loop diverged from the corrected R3000A operations");
        }
        require(clearSteps < 200, "Prepared clear loop failed to finish");
        for (uint32_t address = 0x20000; address < 0x20100; address += 4)
            require(native.read32(address) == (address < 0x20040 ? 0u : 0xa5a5a5a5u) &&
                    native.read32(address) == reference.read32(address),
                    "Prepared clear loop missed its buffer or overwrote its neighbor");
        unsigned compared = 0, copiedCompared = 0;
        for (unsigned index = 0; index < kComparableInstructionCount; ++index) {
            for (unsigned seed = 0; seed < 32; ++seed) {
                IopCpuState cpu;
                for (unsigned r = 1; r < 32; ++r) cpu.gpr[r] = 0x9e3779b9u * (seed + r);
                cpu.gpr[1] = 0x18000 + (seed & 3);
                if (seed < 4) {
                    cpu.gpr[2] = std::array<uint32_t,4>{0, 1, 0xffffffff, 0x80000000}[seed];
                    if ((reference.read32(nativeModule.base + index * 4) >> 26) < 0x20)
                        cpu.gpr[1] = std::array<uint32_t,4>{0x80000000, 0x7fffffff, 0x80000000, 1}[seed];
                }
                cpu.pc = nativeModule.base + index * 4;
                cpu.hi = 0xabcdef01;
                cpu.lo = 0x12345678;
                cpu.cop0[12] = seed * 0x11111111;
                cpu.cop0[13] = 0x8000ff00;
                cpu.pendingLoad = seed & 1;
                cpu.pendingLoadReg = 2;
                cpu.pendingLoadValue = 0x11223344;
                cpu.branchPending = seed & 2;
                cpu.branchTarget = 0x11000;
                const auto initial = cpu;
                auto actual = cpu;
                for (unsigned off = 0x17ff0; off < 0x18010; off += 4) {
                    reference.write32(off, 0xfedcba98u ^ off);
                    native.write32(off, 0xfedcba98u ^ off);
                }
                const bool running = core.executeInstruction(cpu);
                const auto emitted = registry.execute(actual, native);
                // Independent byte model for forwarded unaligned loads. The core
                // and emitter can agree with each other on a wrong merge mask.
                const auto instruction = reference.read32(initial.pc);
                const auto op = instruction >> 26;
                if ((op == 34 || op == 38) && ((instruction >> 16) & 31) == 2) {
                    const uint32_t ea = initial.gpr[1] + int16_t(instruction);
                    const unsigned lane = ea & 3;
                    uint32_t merged = initial.pendingLoad ? initial.pendingLoadValue : initial.gpr[2];
                    for (unsigned byte = 0; byte < 4; ++byte) {
                        if (op == 34 ? byte > lane : byte < lane) continue;
                        const unsigned shift = 8 * (op == 34 ? byte + 3 - lane : byte - lane);
                        const uint32_t value = reference.read8((ea & ~3u) + byte);
                        merged = (merged & ~(255u << shift)) | (value << shift);
                    }
                    require(actual.pendingLoad && actual.pendingLoadReg == 2 && actual.pendingLoadValue == merged,
                            "Unaligned IOP load diverged from byte reference");
                }
                if (!emitted || *emitted != running || !equal(cpu, actual)) {
                    std::cerr << "Mismatch index=" << index << " seed=" << seed << " word=0x" << std::hex
                              << reference.read32(nativeModule.base + index * 4) << '\n';
                    throw std::runtime_error("Emitted instruction diverged from IOP core");
                }
                for (unsigned off = 0x17ff0; off < 0x18010; off += 4)
                    require(reference.read32(off) == native.read32(off), "Emitted store changed RAM differently");
                ++compared;
                const uint32_t source = nativeModule.base + index * 4;
                const uint32_t word = native.read32(source);
                registry.eraseRange(0x80, 4);
                reference.write32(0x80, word ^ 4u);
                native.write32(0x80, word ^ 4u);
                registry.copy(registry.origin(source, word), 0x80, word ^ 4u);
                auto copied = initial;
                copied.pc = 0x80;
                auto expectedCopy = copied;
                const auto copiedResult = registry.execute(copied, native);
                if ((word >> 26) == 35u) require(copiedResult.has_value(), "Generated LW copy variant is missing");
                if (copiedResult) {
                    require(*copiedResult == core.executeInstruction(expectedCopy) && equal(copied, expectedCopy),
                            "Patched copied instruction diverged from the IOP core");
                    require(std::equal(native.ram().begin(), native.ram().end(), reference.ram().begin()),
                            "Patched copied instruction changed RAM differently");
                    ++copiedCompared;
                }
            }
        }
        for (unsigned index = kComparableInstructionCount; index < kInstructionCount; ++index) {
            IopCpuState unsupported;
            unsupported.pc = nativeModule.base + index * 4;
            unsupported.branchPending = true;
            const auto untouched = unsupported;
            bool rejected = false;
            try { (void)registry.execute(unsupported, native); }
            catch (const std::runtime_error&) { rejected = true; }
            require(rejected && equal(unsupported, untouched), "Mutable decoding fields executed guessed code");
        }
        IopCpuState tampered;
        tampered.pc = nativeModule.base + firstPatch.offset;
        native.write32(tampered.pc, firstPatch.expected);
        bool rejectedTamper = false;
        try { registry.execute(tampered, native); }
        catch (const std::runtime_error&) { rejectedTamper = true; }
        require(rejectedTamper, "Firmware fixup disabled later instruction validation");
        IopMemory anotherConsole;
        IopAotRegistry anotherRegistry;
        for (unsigned reset = 0; reset < 2; ++reset) {
            anotherRegistry.clear();
            anotherConsole.reset();
            const auto loaded = IopModuleLoader::load(kImage, anotherConsole);
            require(loaded && anotherRegistry.bind(kImage, loaded.base, loaded.size, true, anotherConsole) == kInstructionCount,
                    "Firmware fixup mutated shared source identity across consoles or resets");
            for (const auto& patch : kPatches)
                require(anotherConsole.read32(loaded.base + patch.offset) == patch.replacement,
                        "Firmware fixup was lost after reset");
        }
        // Hardware-contract checks independent of the differential reference.
        IopCpuState cpu;
        cpu.pc = 0x10000;
        reference.write32(0x10000, 0x40027800); // mfc0 v0,PRId
        reference.write32(0x10004, 0);
        require(core.executeInstruction(cpu) && core.executeInstruction(cpu) && cpu.gpr[2] == 0x1f,
                "IOP PRId does not identify the original R3000A");
        cpu.pc = 0x10000; cpu.gpr[2] = 0;
        reference.write32(0x10000, 0x40827800); // mtc0 v0,PRId (read-only)
        reference.write32(0x10004, 0x40027800);
        reference.write32(0x10008, 0);
        require(core.executeInstruction(cpu) && core.executeInstruction(cpu) && core.executeInstruction(cpu) && cpu.gpr[2] == 0x1f,
                "Guest code overwrote the read-only IOP processor identity");
        cpu = {};
        cpu.pc = 0x10000; cpu.gpr[1] = 0x12340; cpu.gpr[31] = 0xabcdef;
        reference.write32(cpu.pc, (1u << 21) | 9u); // jalr zero,r1
        require(core.executeInstruction(cpu) && cpu.gpr[31] == 0xabcdef && cpu.branchTarget == 0x12340,
                "JALR zero overwrote the return register");
        cpu = {}; cpu.pc = 0x10000; cpu.gpr[1] = 1; cpu.gpr[2] = 2;
        reference.write32(0x10000, 0x10220001); // beq r1,r2: not taken
        reference.write32(0x10004, 0x0000000c); // syscall in delay slot
        require(core.executeInstruction(cpu) && core.executeInstruction(cpu) &&
                cpu.cop0[14] == 0x10000 && (cpu.cop0[13] & 0x80000000), "Untaken branch lost BD/EPC");
        cpu = {}; cpu.pc = 0x10000; cpu.gpr[1] = 0x18000;
        reference.write32(0x10000, 0x88220004); // lwl r2,4(r1)
        reference.write32(0x10004, 0x98220001); // lwr r2,1(r1)
        reference.write32(0x10008, 0);
        reference.write32(0x18000, 0x44332211); reference.write32(0x18004, 0x88776655);
        require(core.executeInstruction(cpu) && core.executeInstruction(cpu) && core.executeInstruction(cpu) &&
                cpu.gpr[2] == 0x55443322, "Paired unaligned loads lost forwarded bytes");
        require(copiedCompared != 0, "No generated copied-code variants were exercised");
        std::cout << "PASS " << compared << " emitted + " << copiedCompared
                  << " copied IOP state/RAM comparisons and relocation/exception/load-delay contracts\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n'; return 1;
    }
}
