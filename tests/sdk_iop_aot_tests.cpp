#include "iop_compat_test_support.h"
#include "emulator/core/iop_cpu.h"
#include "emulator/core/iop_memory.h"
#include "emulator/services/iop_aot_registry.h"
#include "emulator/services/iop_aot_frame.h"
#include "ps2x/iop/state_io.h"

using namespace iop_test;
using namespace ps2x::iop::detail;

namespace {
unsigned nativeCalls = 0;
std::vector<uint32_t> bases;
uint32_t residentStartupBlock = 0;
bool startupArguments(IopCpuState& cpu, IopMemory& memory, uint32_t) {
    require(cpu.gpr[4] == 2 && cpu.gpr[5] >= cpu.gpr[29] + 32u,
            "Module startup arguments must live above the callee stack frame");
    require(memory.readString(memory.read32(cpu.gpr[5] + 4u)) == "mode=test" &&
            memory.read32(cpu.gpr[5] + 8u) == 0,
            "Stack-staged module argv lost its strings or terminator");
    residentStartupBlock = memory.allocate(0x2000);
    require(residentStartupBlock != 0, "Cannot allocate resident startup state");
    cpu.gpr[2] = 0;
    cpu.pc += 4;
    return true;
}
// Compiled three-instruction IRX fixture: addiu v0,zero,0; jr ra; nop.
bool returnZero(IopCpuState& cpu, IopMemory&, uint32_t base) {
    require(!cpu.pendingLoad && !cpu.branchPending, "Unexpected initial pipeline state");
    ++nativeCalls;
    bases.push_back(base);
    cpu.gpr[2] = 0;
    cpu.pc += 4;
    return true;
}
bool copyImmediate(IopCpuState& cpu, IopMemory& memory, uint32_t) {
    IopAotFrame frame(cpu, memory);
    frame.write(2, uint32_t(int32_t(int16_t(memory.read32(cpu.pc)))));
    return frame.finish();
}
bool jumpRa(IopCpuState& cpu, IopMemory&, uint32_t) {
    ++nativeCalls;
    cpu.branchPending = true;
    cpu.branchTarget = cpu.gpr[31];
    cpu.pc += 4;
    return true;
}
bool delayNop(IopCpuState& cpu, IopMemory&, uint32_t) {
    ++nativeCalls;
    require(cpu.branchPending, "Lost native branch delay slot");
    cpu.pc = cpu.branchTarget;
    cpu.branchPending = false;
    return true;
}
template<class F> void rejects(F operation, const char* message) {
    bool rejected = false;
    try { operation(); } catch (const std::exception&) { rejected = true; }
    require(rejected, message);
}
}

int main() {
    try {
        Irx image(0);
        image.bytes[16] = 1; // ET_REL: LOADCORE chooses the runtime load address.
        image.words(0, {0x24020000u, 0x03E00008u, 0u});
        registerIopAotModule({image.bytes, {{0, returnZero, 0x24020000u, 0, copyImmediate, 0xffffu}, {4, jumpRa, 0x03E00008u}, {8, delayNop, 0u}}});
        rejects([&] { registerIopAotModule({image.bytes, {{0, returnZero}}}); }, "Duplicate identity accepted");
        rejects([&] { registerIopAotModule({{1}, {{0, returnZero}, {0, jumpRa}}}); }, "Duplicate offset accepted");
        rejects([&] { registerIopAotModule({{7}, {{0, returnZero, 0x24020000u}},
                    {{0, 0x34020001u, 0x24020000u}}}); }, "Firmware fixup changed opcode or registers");
        rejects([&] { registerIopAotModule({{8}, {{0, returnZero, 0x24020000u}},
                    {{0, 0x24020001u, 0x24020002u}}}); }, "Firmware fixup retained a different native operation");
        rejects([&] { registerIopAotModule({{9}, {{0, returnZero, 0x24020000u}},
                    {{0, 0x24020001u, 0x24020000u}, {0, 0x24020001u, 0x24020000u}}}); }, "Duplicate firmware fixup accepted");

        // Actual module loader, two relocations of identical content, one preparation.
        Host host;
        IopSubsystem iop(host);
        image.install(host);
        const auto first = iop.loadModuleBuffer(0x1000);
        const auto second = iop.loadModuleBuffer(0x1000);
        require(first.moduleId > 0 && second.moduleId > 0 && first.startResult == 0 && second.startResult == 0,
                "Native IRX entry did not return through the existing executor");
        require(nativeCalls == 6 && bases.size() == 2 && bases[0] != bases[1], "Same prepared module not reused after relocation");
        require(iop.stopModule(first.moduleId), "Native module unload failed");
        iop.reset();
        image.install(host);
        require(iop.loadModuleBuffer(0x1000).startResult == 0 && nativeCalls == 9,
                "Reset did not release and rebind native module addresses");
        Host otherHost;
        IopSubsystem other(otherHost);
        image.install(otherHost);
        require(other.loadModuleBuffer(0x1000).startResult == 0 && nativeCalls == 12,
                "Second console could not share immutable prepared content");

        // Corruption and incomplete preparation must never run stale native code.
        IopMemory memory;
        IopAotRegistry registry;
        const uint32_t code[] = {0x24020000u, 0x03E00008u, 0u};
        require(memory.writeRam(0x10000, code, sizeof(code)), "Cannot install native code fixture");
        auto different = image.bytes;
        different.back() ^= 1;
        require(registry.bind(different, 0x10000, 0x100, true, memory) == 0, "Different content bound to stale translation");
        rejects([&] { registry.bind(image.bytes, 0x10000, 0x100, false, memory); }, "Incomplete relocation accepted");
        rejects([&] { registry.bind(image.bytes, 0x10000, 4, true, memory); }, "Entry outside loaded image accepted");
        memory.write32(0x10004, 0u);
        rejects([&] { registry.bind(image.bytes, 0x10000, 0x100, true, memory); }, "Wrong instruction accepted before binding");
        memory.write32(0x10004, code[1]);
        require(registry.bind(image.bytes, 0x10000, 0x100, true, memory) == 3, "Failed bind left partial entries");
        memory.attachAot(&registry);
        IopCpuState copier;
        { IopAotFrame f(copier, memory); f.load32(1, 0x80010000); f.finish(); }
        { IopAotFrame f(copier, memory); f.store32(1, 0x80); f.finish(); }
        IopCpuState vector;
        vector.pc = 0x80000080;
        require(!registry.execute(vector, memory), "Load delay leaked code provenance before the register was committed");
        { IopAotFrame f(copier, memory); f.move(2, 1); f.finish(); }
        { IopAotFrame f(copier, memory); f.store32(2, 0x80000080); f.finish(); }
        const auto savedOrigin = copier.codeOrigins[2];
        require(registry.execute(vector, memory).value_or(false), "Verified original code copy has no native translation");
        { IopAotFrame f(copier, memory); f.writeFrom(2, code[0] | 42u, 2); f.finish(); }
        { IopAotFrame f(copier, memory); f.store32(2, 0xa8); f.finish(); }
        vector = {}; vector.pc = 0xa8;
        require(registry.execute(vector, memory).value_or(false) && vector.gpr[2] == 42,
                "Offline copied-code variant lost the firmware's patched immediate");
        { IopAotFrame f(copier, memory); f.writeFrom(2, code[0] ^ 0x04000000u, 2); f.finish(); }
        { IopAotFrame f(copier, memory); f.store32(2, 0xac); f.finish(); }
        vector = {}; vector.pc = 0xac;
        require(!registry.execute(vector, memory), "Copied code changed an opcode outside its prepared relocation mask");
        { IopAotFrame f(copier, memory); f.write(2, code[0]); f.finish(); }
        { IopAotFrame f(copier, memory); f.store32(2, 0x90); f.finish(); }
        vector = {}; vector.pc = 0x90;
        require(!registry.execute(vector, memory), "An equal constant fabricated an original code copy");
        memory.write32(0x80, code[0] ^ 1u);
        vector.pc = 0x80;
        rejects([&] { registry.execute(vector, memory); }, "Modified copied code reused a stale translation");
        rejects([&] { registry.bind(image.bytes, 0x10000, 0x100, true, memory); }, "Overlapping bindings accepted");
        IopCpuState cpu;
        cpu.pc = 0x80010000;
        require(registry.execute(cpu, memory).value_or(false), "Cached/uncached address alias missed native code");
        memory.write32(0x10004, 0u);
        std::string mismatch;
        try { registry.execute(cpu, memory); }
        catch (const std::runtime_error& error) { mismatch = error.what(); }
        require(mismatch.find("pc=0x80010004") != std::string::npos &&
                mismatch.find("base=0x00010000") != std::string::npos &&
                mismatch.find("source=0x00010004") != std::string::npos &&
                mismatch.find("expected=0x03e00008 actual=0x00000000") != std::string::npos,
                "Modified native code was not rejected with its prepared and actual instruction");
        registry.eraseRange(0x10000, 0x100);
        vector = {}; vector.pc = 0x80;
        require(!registry.execute(vector, memory), "Unloading the source module retained a copied translation");
        require(!registry.execute(cpu, memory).has_value(), "Unload left stale native entry");
        memory.write32(0x10004, code[1]);
        require(registry.bind(image.bytes, 0x10000, 0x100, true, memory) == 3, "Reload failed");
        memory.write32(0x80, code[0]);
        memory.copyCode(savedOrigin, 0x80, code[0]);
        require(!registry.execute(vector, memory), "Reload reused provenance from an unloaded generation");
        registry.clear();
        require(!registry.execute(cpu, memory).has_value(), "Reset left stale native entry");
        require(memory.writeRam(0x1ffc, code, sizeof(code)) && memory.writeRam(0x2010, code, sizeof(code)),
                "Cannot install cross-page module fixtures");
        require(registry.bind(image.bytes, 0x1ffc, 0xcu, true, memory) == 3 &&
                registry.bind(image.bytes, 0x2010, 0xcu, true, memory) == 3, "Cross-page bindings failed");
        registry.eraseRange(0x1ffc, 0xcu);
        cpu = {}; cpu.pc = 0x2010;
        require(registry.execute(cpu, memory).value_or(false), "Unload removed a neighboring module in the same page");
        cpu = {}; cpu.pc = 0x2000;
        require(!registry.execute(cpu, memory).has_value(), "Cross-page unload left a stale entry");
        Irx startup(0);
        startup.bytes[16] = 1;
        startup.words(0, {0x34020000u, 0x03E00008u, 0u});
        registerIopAotModule({startup.bytes, {{0, startupArguments, 0x34020000u},
                                             {4, jumpRa, 0x03E00008u}, {8, delayNop, 0u}}});
        Host startupHost;
        IopSubsystem startupIop(startupHost);
        startup.install(startupHost);
        const char args[] = "mode=test";
        require(startupIop.loadModuleBuffer(0x1000, args, sizeof(args)).startResult == 0,
                "Module with stack arguments did not start");
        require(startupIop.allocateMemory(80) == residentStartupBlock + 0x2000u,
                "Temporary module argv left a hole ahead of resident IOP state");
        Host oversizedHost;
        IopSubsystem oversizedIop(oversizedHost);
        startup.install(oversizedHost);
        std::string oversizedArgs(0x3000, 'x');
        oversizedArgs.push_back('\0');
        require(oversizedIop.loadModuleBuffer(0x1000, oversizedArgs.data(),
                                             static_cast<uint32_t>(oversizedArgs.size())).moduleId < 0 &&
                oversizedIop.debugSnapshot().emulatorLoadedModules == 0 &&
                oversizedIop.allocateMemory(16) == IopMemory::HeapBase,
                "Oversized module arguments consumed memory or published a module");
        {
            // Savestate: a fresh console with other modules takes over AOT code, a thread blocked on a
            // semaphore, an RPC server and their memory, and continues exactly like the one that saved.
            constexpr uint32_t sid = 0x5a7e0001u;
            Host savedHost;
            IopSubsystem saved(savedHost);
            rpcServer(sid, 0x12345678u).install(savedHost);
            require(saved.loadModuleBuffer(0x1000).startResult == 0, "Savestate RPC fixture did not start");
            image.install(savedHost);
            const auto callsBefore = nativeCalls;
            require(saved.loadModuleBuffer(0x1000).startResult == 0 && nativeCalls == callsBefore + 3,
                    "Savestate AOT fixture did not run natively");
            const uint32_t aotBase = bases.back();
            const uint32_t intoAot[] = {0x08000000u | (aotBase >> 2), 0u}; // server function: j aotBase; nop
            require(saved.writeMemory(0x10300u, intoAot, sizeof(intoAot)), "Cannot route the RPC server into AOT code");
            Irx threads(0x30000);
            threads.words(0x00, {0x27bdffe0, 0xafbf001c, 0x3c040003, 0x34840200, 0x0c00c01d, 0, // CreateSema(0x30200)
                                 0x3c080003, 0xad0202f0, 0x3c040003, 0x34840220, 0x0c00c029, 0, // CreateThread(0x30220)
                                 0x00402025, 0x0c00c02b, 0x00002825,                            // StartThread(id, 0)
                                 0x8fbf001c, 0x00001025, 0x03e00008, 0x27bd0020});
            threads.words(0x60, {0x41e00000, 0, 0x101, 0x65736874, 0x0070616d, // thsemap: CreateSema, WaitSema
                                 0x03e00008, 0x24000004, 0x03e00008, 0x24000008, 0, 0});
            threads.words(0x90, {0x41e00000, 0, 0x101, 0x61626874, 0x00006573, // thbase: CreateThread, StartThread
                                 0x03e00008, 0x24000004, 0x03e00008, 0x24000006, 0, 0});
            threads.words(0x100, {0x3c080003, 0x8d0402f0, 0x0c00c01f, 0, 0x0800c040, 0}); // for (;;) WaitSema(id)
            threads.words(0x200, {0, 0, 0, 1});                                         // semaphore: count 0, max 1
            threads.words(0x220, {0x02000000, 0, 0x30100, 0x800, 0x20});                  // thread at priority 0x20
            threads.install(savedHost);
            require(saved.loadModuleBuffer(0x1000).startResult == 0, "Savestate thread fixture did not start");
            saved.runEeCycles(80000);
            const auto before = saved.debugSnapshot();
            require(before.emulatorLoadedModules == 3 && before.emulatorThreads == 1 && before.emulatorRpcServers == 1,
                    "Savestate fixture did not build its IOP state");

            ps2x::state::Writer first;
            saved.saveState(first);
            Host freshHost;
            IopSubsystem fresh(freshHost);
            require(fresh.loadModule("rom0:HEAPLIB").moduleId > 0, "Fresh console could not load a different module");
            ps2x::state::Reader reader(first.data().data(), first.data().size());
            fresh.loadState(reader);
            require(reader.atEnd(), "IOP savestate load left unread data");
            ps2x::state::Writer second;
            fresh.saveState(second);
            require(first.data() == second.data(), "IOP savestate did not round-trip byte for byte");

            const auto after = fresh.debugSnapshot();
            uint32_t semaphore = 0;
            require(after.emulatorCycles == before.emulatorCycles && after.emulatorLoadedModules == 3 &&
                    after.emulatorThreads == 1 && fresh.canBindRpc(sid) &&
                    fresh.readMemory(0x302f0u, &semaphore, sizeof(semaphore)) && semaphore == 1u,
                    "Restored IOP lost modules, threads, servers or memory");
            ps2x::state::Writer continuedSaved, continuedFresh;
            saved.runEeCycles(40000);
            fresh.runEeCycles(40000);
            saved.saveState(continuedSaved);
            fresh.saveState(continuedFresh);
            require(continuedSaved.data() == continuedFresh.data(), "Restored IOP diverged from the console that saved");
            const auto rebound = nativeCalls;
            require(fresh.handleRpc(request(sid, 1)).handled && nativeCalls == rebound + 3 && bases.back() == aotBase,
                    "Restored IOP did not rebind AOT code at its saved base");
        }
        std::cout << "PASS IOP AOT content identity, relocation, loader, consoles, reset, unload, invalidation and startup stack\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
