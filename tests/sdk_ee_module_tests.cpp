#include "branch/fixture.h"
#include "likely/fixture.h"
#include "moved/fixture.h"
#include "nested/fixture.h"
#include "quad/fixture.h"
#include "vector/fixture.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "ps2_syscalls.h"
#include "ps2_stubs.h"
#include "runtime/ee_scheduler.h"

#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <utility>
#include <algorithm>

static void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

static void execute(const EeAotModule& module, PS2Runtime& runtime) {
    auto& context = runtime.cpu();
    for (unsigned step = 0; step < 8 && context.pc != 0x1000; ++step) {
        require(runtime.hasFunction(context.pc), "Generated module omitted a reachable branch target");
        runtime.lookupFunction(context.pc)(runtime.memory().getRDRAM(), &context, &runtime);
    }
    require(context.pc == 0x1000, "Generated module did not return");
}

template<class F> static void rejects(F action, const char* message) {
    bool failed = false;
    try { action(); } catch (const std::runtime_error&) { failed = true; }
    require(failed, message);
}

static uint32_t word(const uint8_t* data) {
    uint32_t result;
    std::memcpy(&result, data, 4);
    return result;
}

static struct {
    bool unwound = false, reached = false, oldTail = false;
    uint32_t count = 0, iopAddress = 0, iopEndpoint = 0;
    uint64_t cycle = 0, vsync = 0, deadline = 0;
    int thread = 1, mode = 0;
} execState;

static void exec_target(uint8_t* ram, R5900Context* context, PS2Runtime* runtime) {
    auto& scheduler = runtime->eeScheduler();
    require(execState.unwound && !execState.oldTail, "ExecPS2 retained the previous native stack");
    require(scheduler.currentThreadId() == execState.thread && scheduler.mainThreadId() == execState.thread,
            "ExecPS2 changed the retained thread identity");
    require(getRegU32(context, 28) == 0x55667788 && getRegU32(context, 4) == 2 &&
            getRegU32(context, 5) == 0x4000 && context->fcr31 == 0x01000001,
            "ExecPS2 lost GP, entry arguments or FPU initialization");
    require(scheduler.readCop0Count() >= execState.count && scheduler.currentVSyncTick() == execState.vsync,
            "ExecPS2 restarted the EE clock or physical VBlank sequence");
    scheduler.publishSnapshot();
    const auto snapshot = scheduler.snapshot();
    require(snapshot.eeCycle >= execState.cycle && snapshot.nextEventCycle == execState.deadline,
            "ExecPS2 changed the physical event phase");
    require(snapshot.threads.size() == 1 && snapshot.semaphores.empty() && snapshot.eventFlags.empty(),
            "ExecPS2 retained obsolete EE kernel objects");
    uint8_t iopByte = 0;
    require(runtime->readIopMemory(execState.iopAddress, &iopByte, 1) && iopByte == 0x6a,
            "ExecPS2 reset the shared IOP memory");
    require(runtime->memory().getGSVRAM()[0x100] == 0x7b, "ExecPS2 cleared GS VRAM");
    R5900Context query;
    SET_GPR_U32(&query, 4, 8u);
    ps2_stubs::sceSifGetSreg(ram, &query, runtime);
    require(getRegU32(&query, 2) == 0u, "ExecPS2 retained the previous EE library's SIF sregs");
    for (uint32_t reg : {0x80000001u, 0x80000002u, 0x80000000u}) {
        SET_GPR_U32(&query, 4, reg);
        ps2_stubs::sceSifGetReg(ram, &query, runtime);
        require(getRegU32(&query, 2) == 0u, "ExecPS2 retained stale EE SIF registration");
    }
    SET_GPR_U32(&query, 4, 2u);
    ps2_stubs::sceSifGetReg(ram, &query, runtime);
    require(getRegU32(&query, 2) == execState.iopEndpoint, "ExecPS2 replaced the IOP command endpoint");
    SET_GPR_U32(context, 4, 0x55667788);
    SET_GPR_U32(context, 5, 0xffffffff);
    SET_GPR_U32(context, 6, 0x1000);
    SET_GPR_U32(context, 7, 0x5000);
    ps2_syscalls::SetupThread(ram, context, runtime);
    require(word(ram + 0x5000) == 2 && std::strcmp(reinterpret_cast<char*>(ram + 0x5044), "rom0:OSDSYS") == 0 &&
            std::strcmp(reinterpret_cast<char*>(ram + 0x5050), "second argument") == 0,
            "ExecPS2 did not carry argv through the new CRT");
    ps2_syscalls::InitThread(ram, context, runtime);
    require(getRegU32(context, 2) == static_cast<uint32_t>(execState.thread), "InitThread used the previous main ID");
    execState.reached = true;
    runtime->requestStop();
}

static void exec_source(uint8_t* ram, R5900Context* context, PS2Runtime* runtime) {
    struct Unwind { ~Unwind() { execState.unwound = true; } } unwind;
    runtime->eeScheduler().accountCycles(12345);
    runtime->eeScheduler().publishSnapshot();
    const auto snapshot = runtime->eeScheduler().snapshot();
    execState.count = runtime->eeScheduler().readCop0Count();
    execState.cycle = snapshot.eeCycle;
    execState.deadline = snapshot.nextEventCycle;
    execState.vsync = runtime->eeScheduler().currentVSyncTick();
    SET_GPR_U32(context, 4, branch_module().linkedBase);
    SET_GPR_U32(context, 5, 0x55667788);
    SET_GPR_U32(context, 6, execState.mode == 1 ? 17 : 2);
    SET_GPR_U32(context, 7, 0x4000);
    ps2_syscalls::dispatchNumericSyscall(7, ram, context, runtime);
    execState.oldTail = true;
    runtime->requestStop();
}

static void exec_test(int thread, int mode = 0) {
    execState = {};
    execState.thread = thread; execState.mode = mode;
    auto runtime = std::make_unique<PS2Runtime>();
    require(runtime->memory().initialize(), "Exec fixture RAM initialization");
    auto* ram = runtime->memory().getRDRAM();
    std::memcpy(ram + branch_module().linkedBase, branch_module().image, branch_module().imageSize);
    const EeAotBinding entry{0, 1, exec_target};
    EeAotModule module = branch_module();
    module.bindings = &entry; module.bindingCount = 1;
    auto& scheduler = runtime->eeScheduler();
    scheduler.registerAotModule(module);
    scheduler.setFunctionOverride(0x1200, exec_source);
    runtime->cpu().pc = thread == 1 ? 0x1200 : 0;
    scheduler.reset(ram, runtime->cpu());
    require(scheduler.createSemaphore(0, 1, 0, 0) > 0 && scheduler.createEventFlag(0, 0, 0) > 0,
            "Exec fixture kernel object creation");
    if (thread != 1) {
        EeThreadCreateParams params;
        params.entry = 0x1200; params.priority = 1; params.stack = 0x180000; params.stackSize = 0x1000;
        const auto id = scheduler.createThread(params);
        require(id == thread && scheduler.startThread(id, 0, runtime->cpu(), false) == 0,
                "Exec fixture secondary thread creation");
    }
    const uint32_t pointers[] = {0x4100, 0x4200};
    std::memcpy(ram + 0x4000, pointers, sizeof(pointers));
    std::memcpy(ram + 0x4100, "rom0:OSDSYS", 12);
    std::memcpy(ram + 0x4200, "second argument", 16);
    execState.iopAddress = runtime->allocateIopMemory(64);
    const uint8_t iopByte = 0x6a;
    require(execState.iopAddress && runtime->writeIopMemory(execState.iopAddress, &iopByte, 1), "Exec fixture IOP allocation");
    SET_GPR_U32(&runtime->cpu(), 4, 2u);
    ps2_stubs::sceSifGetReg(ram, &runtime->cpu(), runtime.get());
    execState.iopEndpoint = getRegU32(&runtime->cpu(), 2);
    require(execState.iopEndpoint != 0, "Exec fixture IOP command endpoint allocation");
    for (const auto [reg, value] : {std::pair{0x80000000u, execState.iopAddress},
            std::pair{0x80000001u, 0x123400u}, std::pair{0x80000002u, 1u}}) {
        SET_GPR_U32(&runtime->cpu(), 4, reg);
        SET_GPR_U32(&runtime->cpu(), 5, value);
        ps2_stubs::sceSifSetReg(ram, &runtime->cpu(), runtime.get());
    }
    SET_GPR_U32(&runtime->cpu(), 4, 8u); SET_GPR_U32(&runtime->cpu(), 5, 0x123400u);
    ps2_stubs::sceSifSetSreg(ram, &runtime->cpu(), runtime.get());
    runtime->memory().getGSVRAM()[0x100] = 0x7b;
    scheduler.accountCycles(9000000);
    if (mode == 2) {
        runtime->memory().writeIORegister(0x1000e000, 0);
        runtime->memory().writeIORegister(0x10008000, 0x100);
    }
    if (mode) {
        rejects([&] { scheduler.run(); }, "Invalid ExecPS2 returned success");
        require(execState.unwound && !execState.reached && !execState.oldTail &&
                !scheduler.snapshot().semaphores.empty(), "Rejected ExecPS2 changed the old kernel");
        R5900Context query;
        SET_GPR_U32(&query, 4, 8u); ps2_stubs::sceSifGetSreg(ram, &query, runtime.get());
        require(getRegU32(&query, 2) == 0x123400u, "Rejected ExecPS2 changed the active SIF library");
    } else {
        scheduler.run();
        require(execState.reached, "Prepared ExecPS2 did not enter the new native program");
        require(runtime->allocateIopMemory(64) != execState.iopAddress, "ExecPS2 discarded IOP allocation ownership");
    }
}

static void argument_tests(PS2Runtime& runtime) {
    auto& scheduler = runtime.eeScheduler();
    auto* ram = runtime.memory().getRDRAM();
    constexpr uint32_t address = PS2_RAM_SIZE - 0x144;
    scheduler.writeExecutableArguments(ram, address, "cdrom0:\\ORIGINAL;1");
    require(word(ram + address) == 1 && std::strcmp(reinterpret_cast<char*>(ram + address + 0x44), "cdrom0:\\ORIGINAL;1") == 0,
            "Default game argument changed");
    scheduler.setExecutableArguments({"rom0:OSDSYS", "argument with spaces"});
    auto& context = runtime.cpu();
    SET_GPR_U32(&context, 4, 0);
    SET_GPR_U32(&context, 5, 0xffffffff);
    SET_GPR_U32(&context, 6, 0x1000);
    SET_GPR_U32(&context, 7, address | 0x80000000u);
    ps2_syscalls::SetupThread(ram, &context, &runtime);
    require(word(ram + address) == 2 && word(ram + address + 4) == (address | 0x80000000u) + 0x44,
            "SetupThread lost argc or guest pointer alias");
    require(std::strcmp(reinterpret_cast<char*>(ram + address + 0x44), "rom0:OSDSYS") == 0 &&
            std::strcmp(reinterpret_cast<char*>(ram + address + 0x50), "argument with spaces") == 0,
            "SetupThread replaced the executable arguments");
    std::array<uint8_t, 0x144> before;
    std::memcpy(before.data(), ram + address, before.size());
    rejects([&] { scheduler.writeExecutableArguments(ram, address + 4, ""); }, "Straddling CRT args were accepted");
    require(std::memcmp(before.data(), ram + address, before.size()) == 0, "Rejected args changed RAM");
    rejects([&] { scheduler.writeExecutableArguments(ram, 0x10003000, ""); }, "MMIO CRT args were accepted");
    rejects([&] { scheduler.setExecutableArguments(std::vector<std::string>(17, "")); }, "Too many arguments accepted");
    rejects([&] { scheduler.setExecutableArguments({std::string(255, 'a'), ""}); }, "Oversized payload accepted");
    rejects([&] { scheduler.setExecutableArguments({std::string("a\0b", 3)}); }, "Embedded NUL accepted");
    scheduler.writeExecutableArguments(ram, address | 0x80000000u, "");
    require(std::memcmp(before.data(), ram + address, before.size()) == 0, "Rejected arguments replaced the valid set");
    scheduler.setExecutableArguments({std::string(254, 'a'), ""});
    scheduler.writeExecutableArguments(ram, address, "");
    require(word(ram + address) == 2 && ram[PS2_RAM_SIZE - 1] == 0, "Exact payload limit failed");
    scheduler.setExecutableArguments({});
    scheduler.writeExecutableArguments(ram, address, "ignored");
    require(word(ram + address) == 0 && word(ram + address + 4) == 0, "Empty argv reused the default path");
}

static unsigned invocationCompletions = 0;
static std::vector<uint32_t> invocationTops;

static void stack_inner(uint8_t* ram, R5900Context* context, PS2Runtime*) {
    const auto top = getRegU32(context, 29), parent = getRegU32(context, 4);
    require(top != parent && word(ram + parent - 32) == 0x12345678,
            "Nested invocation reused a live parent stack");
    const uint32_t marker = 0xabcdef01;
    std::memcpy(ram + top - 32, &marker, sizeof marker);
    invocationTops.push_back(top);
    context->pc = 0;
}

static void stack_outer(uint8_t* ram, R5900Context* context, PS2Runtime* runtime) {
    const auto top = getRegU32(context, 29);
    const uint32_t marker = 0x12345678;
    std::memcpy(ram + top - 32, &marker, sizeof marker);
    invocationTops.push_back(top);
    GuestInvocation nested{};
    nested.context.pc = 0x1400;
    SET_GPR_U32(&nested.context, 4, top);
    nested.onComplete = [ram, top](const R5900Context&, R5900Context& parent) {
        require(getRegU32(&parent, 29) == top && word(ram + top - 32) == 0x12345678,
                "Returning from a nested invocation damaged its parent stack");
        parent.pc = 0;
    };
    runtime->eeScheduler().invokeCurrent(std::move(nested));
}

static void stack_source(uint8_t*, R5900Context*, PS2Runtime* runtime) {
    GuestInvocation invocation{};
    invocation.context.pc = 0x1300;
    invocation.onComplete = [runtime](const R5900Context&, R5900Context&) {
        if (++invocationCompletions == 32) runtime->requestStop();
        else runtime->eeScheduler().exitCurrent(false);
    };
    runtime->eeScheduler().invokeCurrent(std::move(invocation));
}

static void invocation_stack_reuse_test() {
    auto runtime = std::make_unique<PS2Runtime>();
    require(runtime->memory().initialize(), "Invocation fixture RAM initialization");
    auto& scheduler = runtime->eeScheduler();
    scheduler.setFunctionOverride(0x1200, stack_source);
    scheduler.setFunctionOverride(0x1300, stack_outer);
    scheduler.setFunctionOverride(0x1400, stack_inner);
    runtime->cpu().pc = 0;
    scheduler.reset(runtime->memory().getRDRAM(), runtime->cpu());
    // Guest-owned high RAM leaves only the existing bounded kernel arena available.
    runtime->excludeAsyncCallbackStackRange(0x01f00000, PS2_RAM_SIZE);
    invocationCompletions = 0;
    invocationTops.clear();
    for (unsigned i = 0; i < 32; ++i) {
        EeThreadCreateParams params;
        params.entry = 0x1200; params.priority = 1;
        params.stack = 0x180000 + i * 0x1000; params.stackSize = 0x1000;
        const int id = scheduler.createThread(params);
        require(id > 0 && scheduler.startThread(id, 0, runtime->cpu(), false) == 0,
                "Invocation fixture thread creation");
    }
    scheduler.run();
    std::sort(invocationTops.begin(), invocationTops.end());
    invocationTops.erase(std::unique(invocationTops.begin(), invocationTops.end()), invocationTops.end());
    require(invocationCompletions == 32 && invocationTops.size() == 2,
            "Completed invocation stacks were retained per thread instead of reused");
}

// Two threads of equal priority that only hand the processor to each other: the EE clock has to move by at least
// what the original kernel spends on each call and switch, or waits on time spin without bound.
static struct { uint32_t calls = 0, count = 0; } handoff;

static void handoff_thread(uint8_t* ram, R5900Context* context, PS2Runtime* runtime) {
    auto& scheduler = runtime->eeScheduler();
    if (handoff.calls == 0) handoff.count = scheduler.readCop0Count();
    if (handoff.calls++ == 100) {
        require(scheduler.readCop0Count() - handoff.count >= 100 * (244 + 90), "Thread switches cost no EE time");
        runtime->requestStop();
        return;
    }
    SET_GPR_U32(context, 4, 1u);
    ps2_syscalls::dispatchNumericSyscall(0x2B, ram, context, runtime); // RotateThreadReadyQueue
}

static void kernel_call_test() {
    auto runtime = std::make_unique<PS2Runtime>();
    require(runtime->memory().initialize(), "Kernel call fixture RAM initialization");
    auto* ram = runtime->memory().getRDRAM();
    auto& scheduler = runtime->eeScheduler();
    scheduler.setFunctionOverride(0x1200, handoff_thread);
    runtime->cpu().pc = 0;
    scheduler.reset(ram, runtime->cpu());
    for (uint32_t n = 0; n < 2; ++n) {
        EeThreadCreateParams params;
        params.entry = 0x1200; params.priority = 1; params.stack = 0x180000 + n * 0x1000; params.stackSize = 0x1000;
        require(scheduler.startThread(scheduler.createThread(params), 0, runtime->cpu(), false) == 0,
                "Kernel call fixture thread creation");
    }
    handoff = {};
    scheduler.run();
    require(handoff.calls == 101, "Equal priority threads did not hand over");

    // Lookups are cached per thread: every change has to be seen at once, for one runtime and for the next.
    uint32_t handler = 0;
    require(!runtime->findEeSyscallOverride(0x83, handler), "System call replaced before any request");
    runtime->setEeSyscallOverride(ram, 0x83, 0x1234);
    require(runtime->findEeSyscallOverride(0x83, handler) && handler == 0x1234, "Replaced system call not seen");
    require(!runtime->findEeSyscallOverride(0x183, handler), "Another number answered from the same cache line");
    runtime->setEeSyscallOverride(ram, 0x83, 0x5678);
    require(runtime->findEeSyscallOverride(0x83, handler) && handler == 0x5678, "Second replacement not seen");
    runtime->setEeSyscallOverride(ram, 0x83, 0);
    require(!runtime->findEeSyscallOverride(0x83, handler), "Removed replacement still answers");
    runtime->setEeSyscallOverride(ram, 0x83, 0x1234);
    runtime->findEeSyscallOverride(0x83, handler);
    runtime.reset();
    runtime = std::make_unique<PS2Runtime>();
    require(!runtime->findEeSyscallOverride(0x83, handler), "A new runtime kept the previous one's replacement");
}

int main() {
    try {
        invocation_stack_reuse_test();
        // Thread and handler contexts start from R5900Context{}; COP2 code relies on VF0 = (0,0,0,1).
        alignas(16) float vf0[4];
        _mm_store_ps(vf0, R5900Context{}.vu0_vf[0]);
        require(vf0[0] == 0.0f && vf0[1] == 0.0f && vf0[2] == 0.0f && vf0[3] == 1.0f, "Fresh EE context VF0 is not (0,0,0,1)");
        auto runtime = std::make_unique<PS2Runtime>();
        require(runtime->memory().initialize(), "Fixture RAM initialization");
        auto* ram = runtime->memory().getRDRAM();
        auto& context = runtime->cpu();
        auto& scheduler = runtime->eeScheduler();
        scheduler.registerAotModule(branch_module());
        scheduler.registerAotModule(likely_module());
        scheduler.registerAotModule(branch_module());
        const auto reset = [&](const EeAotModule& module) {
            std::memcpy(ram + module.linkedBase, module.image, module.imageSize);
            scheduler.bindAotModule(module, module.linkedBase, ram);
            context = {};
            context.pc = module.linkedBase + module.entryOffset;
            SET_GPR_U32(&context, 31, 0x1000);
            SET_GPR_U32(&context, 2, 5);
        };
        reset(branch_module());
        auto second = std::make_unique<PS2Runtime>();
        require(!second->hasFunction(context.pc), "EE module binding leaked to another console");
        require(scheduler.executableModule(context.pc, ram) == &branch_module(), "Prepared module was not matched to live RAM");
        const uint32_t hole = branch_module().linkedBase + 8;
        struct RestoreDenseBinding {
            uint32_t slot;
            PS2Runtime::RecompiledFunction previous;
            ~RestoreDenseBinding() { g_ps2RecompiledFunctionTable[slot] = previous; }
        } restore{hole / 4, g_ps2RecompiledFunctionTable[hole / 4]};
        g_ps2RecompiledFunctionTable[hole / 4] = runtime->lookupFunction(context.pc);
        require(!runtime->hasFunction(branch_module().linkedBase + 8), "Untranslated data acquired a native binding");
        require(second->hasFunction(hole), "Dense table negative control did not expose the old binding");
        const auto entryFunction = runtime->lookupFunction(context.pc);
        rejects([&] { scheduler.bindAotModule(branch_module(), branch_module().linkedBase + 0x1000, ram); }, "Unrelocatable EE module moved silently");
        ram[branch_module().linkedBase + 8] ^= 1;
        require(!scheduler.executableModule(context.pc, ram), "Changed image matched the native catalog");
        rejects([&] { scheduler.bindAotModule(branch_module(), branch_module().linkedBase, ram); }, "Changed image was bound");
        require(runtime->lookupFunction(context.pc) == entryFunction, "Rejected binding changed the active module");
        reset(branch_module());
        EeAotModule invalid = branch_module();
        EeAotBinding overlapping[] = {{0, 2, entryFunction}, {4, 1, entryFunction}};
        invalid.bindings = overlapping; invalid.bindingCount = 2;
        rejects([&] { scheduler.registerAotModule(invalid); }, "Overlapping native bindings accepted");
        invalid = branch_module(); invalid.imageSize = PS2_RAM_SIZE;
        rejects([&] { scheduler.registerAotModule(invalid); }, "Module beyond physical RAM accepted");
        invalid = branch_module();
        rejects([&] { scheduler.registerAotModule(invalid); }, "Conflicting module identity accepted");
        execute(branch_module(), *runtime);
        require(getRegU32(&context, 2) == 42, "Branch crossed embedded data or lost its target");
        reset(branch_module());
        ram[branch_module().linkedBase] ^= 1;
        bool changed = false;
        try { execute(branch_module(), *runtime); } catch (const std::runtime_error& error) {
            changed = std::string_view(error.what()).find("EE AOT code changed") != std::string_view::npos;
        }
        require(changed && getRegU32(&context, 2) == 5, "Modified entry executed stale native code");
        reset(likely_module());
        SET_GPR_U32(&context, 4, 1);
        SET_GPR_U32(&context, 5, 2);
        ram[likely_module().linkedBase + 4] ^= 1;
        execute(likely_module(), *runtime);
        require(getRegU32(&context, 2) == 5, "Annulled delay slot was checked or executed");
        reset(likely_module());
        SET_GPR_U32(&context, 4, 1);
        SET_GPR_U32(&context, 5, 1);
        execute(likely_module(), *runtime);
        require(getRegU32(&context, 2) == 42, "Taken likely branch lost its native continuation");
        scheduler.registerAotModule(nested_module());
        for (const uint32_t outer : {0u, 1u}) {
            for (const uint32_t inner : {0u, 1u}) {
                reset(nested_module());
                SET_GPR_U32(&context, 2, 0);
                SET_GPR_U32(&context, 3, 0);
                SET_GPR_U32(&context, 4, outer);
                SET_GPR_U32(&context, 5, inner);
                execute(nested_module(), *runtime);
                const uint32_t first = outer == 0 ? 2 : 1;
                require(getRegU32(&context, 2) == first + (inner ? 4 : 0),
                        "Nested branch lost or repeated the first destination's delay instruction");
                require(getRegU32(&context, 3) == (inner ? 4 : first),
                        "Nested branch selected the wrong taken or untaken continuation");
            }
        }
        scheduler.registerAotModule(vector_module());
        constexpr uint32_t bits[] = {0, 0x80000000, 0x3f800000, 0xbf800000, 0x7fc00001, 0xffffffff,
                                     1, 0x80000001, 0x7f800000, 0xff800000};
        for (uint32_t left : bits) for (uint32_t right : bits) {
            reset(vector_module());
            const int16_t a[] = {-32768, -1, 3, 32767, 9, -8, int16_t(left), int16_t(right)};
            const int16_t b[] = {32767, 1, -4, -32768, -5, 7, int16_t(right), int16_t(left)};
            std::memcpy(&context.r[1], a, sizeof a);
            std::memcpy(&context.r[2], b, sizeof b);
            context.vu0_vf[1] = _mm_castsi128_ps(_mm_set1_epi32(int32_t(left)));
            context.vu0_vf[2] = _mm_castsi128_ps(_mm_set1_epi32(int32_t(right)));
            std::memcpy(&context.vu0_i, &right, 4);
            context.vu0_q = 5.f;
            context.vu0_vf[9] = _mm_set1_ps(12.f);
            context.vu0_vf[10] = _mm_set1_ps(3.f);
            context.vu0_vf[15] = _mm_set1_ps(2.f);
            execute(vector_module(), *runtime);
            uint32_t p[8], rd[4];
            std::memcpy(rd, &context.r[3], sizeof rd);
            for (int k = 0; k < 8; ++k) p[k] = uint32_t(int32_t(a[k]) * b[k]);
            for (int k = 0; k < 4; ++k) require(rd[k] == p[2*k], "PMULTH destination lane");
            auto pair = [&](int k) { return p[k] | (uint64_t(p[k+1]) << 32); };
            require(context.lo == pair(0) && context.hi == pair(2) &&
                    context.lo1 == pair(4) && context.hi1 == pair(6), "PMULTH accumulator lanes");
            const bool less = (left & right & 0x80000000) ? left > right : int32_t(left) < int32_t(right);
            for (unsigned vf = 3; vf <= 8; ++vf) {
                uint32_t lanes[4];
                std::memcpy(lanes, &context.vu0_vf[vf], sizeof lanes);
                for (auto lane : lanes)
                    require(lane == (less == bool(vf & 1) ? right : left), "VU0 MAX/MINI changed operand bits");
            }
            require(_mm_cvtss_f32(context.vu0_vf[11]) == 5.f && _mm_cvtss_f32(context.vu0_vf[12]) == 4.f &&
                    _mm_cvtss_f32(context.vu0_vf[13]) == 4.f && _mm_cvtss_f32(context.vu0_vf[14]) == 6.f,
                    "VU0 Q visibility at issue, VWAITQ or divide latency boundary");
        }
        {
            R5900Context pending{};
            pending.vu0_q = 1.f;
            pending.issueVu0Q(2.f, 13);
            pending.advanceVu0Q(12);
            require(pending.vu0_q == 1.f, "VRSQRT became visible a slot early");
            auto resumed = pending;
            resumed.advanceVu0Q(1);
            require(resumed.vu0_q == 2.f && pending.vu0_q == 1.f, "Q lost at an EE context switch");
            pending.issueVu0Q(3.f, 7);
            require(pending.vu0_q == 2.f && pending.vu0_q_remaining == 7,
                    "Back-to-back divides overwrote the pending result");
            pending.advanceVu0Q(UINT32_MAX);
            require(pending.vu0_q == 3.f && !pending.vu0_q_remaining, "VWAITQ left a pending divide");
        }
        scheduler.registerAotModule(quad_module());
        reset(quad_module());
        uint8_t quadExpected[64];
        for (unsigned i = 0; i < sizeof(quadExpected); ++i) quadExpected[i] = static_cast<uint8_t>(i + 1);
        std::memcpy(ram + 0x10000, quadExpected, sizeof(quadExpected));
        std::memcpy(quadExpected + 32, quadExpected, 16);
        execute(quad_module(), *runtime);
        require(std::memcmp(ram + 0x10000, quadExpected, sizeof(quadExpected)) == 0,
                "Constant-address LQ/SQ did not align to 16 bytes or overwrote adjacent bytes");
        // A relocatable module placed where the game's loader would put it, with that loader's
        // relocations applied: bound there by content, it calls its own function and reads its address.
        const auto& moved = moved_module();
        scheduler.registerAotModule(moved);
        const auto place = [&](uint32_t base) {
            std::memset(ram + moved.linkedBase, 0, moved.imageSize);
            std::memcpy(ram + base, moved.image, moved.imageSize);
            const uint32_t function = base + 0x10;
            const uint32_t words[] = {0x0c000000u | (function >> 2), 0x3c020000u | ((function + 0x8000u) >> 16),
                                      0x24420000u | (function & 0xffffu)};
            std::memcpy(ram + base, &words[0], 4);
            std::memcpy(ram + base + 0x10, &words[1], 8);
        };
        for (const uint32_t base : {0x300000u, 0x417ff0u}) {
            place(base);
            require(!scheduler.executableModule(base, ram), "Relocatable module matched as a flat executable");
            require(scheduler.relocatableModule(base, ram) == &moved, "Relocated image was not recognized");
            scheduler.bindAotModule(moved, base, ram);
            require(!runtime->hasFunction(0x300000u + 0x417ff0u - base), "Binding at a new base kept the old one");
            context = {};
            context.pc = base;
            SET_GPR_U32(&context, 16, 0x1000);  // the outer function returns through $s0: jal reused $ra
            execute(moved, *runtime);
            require(getRegU32(&context, 2) == base + 0x10, "Relocated module lost its load address");
        }
        ps2_syscalls::FlushCache(ram, &context, runtime.get());
        require(runtime->hasFunction(0x417ff0u), "A cache flush unbound a module that is still in RAM");
        ram[0x417ff0u + 0x18] ^= 1;
        ps2_syscalls::FlushCache(ram, &context, runtime.get());
        require(!runtime->hasFunction(0x417ff0u), "Code the guest replaced stayed bound after the cache flush");
        require(!scheduler.relocatableModule(0x417ff0u, ram), "Relocatable image with changed code was recognized");
        rejects([&] { scheduler.bindAotModule(moved, 0x417ff0u, ram); }, "Changed relocatable image was bound");
        argument_tests(*runtime);
        require(second->memory().initialize(), "Second fixture RAM initialization");
        second->eeScheduler().writeExecutableArguments(second->memory().getRDRAM(), 0x4000, "default");
        require(word(second->memory().getRDRAM() + 0x4000) == 1, "Executable argv leaked to another console");
        kernel_call_test();
        exec_test(1);
        exec_test(2);
        exec_test(1, 1);
        exec_test(1, 2);
        std::cout << "PASS console-owned EE binding, live image validation, native execution and CRT arguments\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
