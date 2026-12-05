// PS2N_EE_HWWATCH=addr: a hardware write breakpoint on one guest RAM word.
// The first writes report the recompiled guest functions on the host stack,
// which finds the guest code behind a memory corruption.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>
#include <vector>
#include <stdexcept>
class PS2Runtime;

#ifdef _WIN32
#include "ps2_runtime.h"
#include "runtime/ee_scheduler.h"
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <atomic>
#include <thread>

namespace {
std::vector<std::pair<uintptr_t, uint32_t>> g_functions; // host entry -> guest address, sorted
uintptr_t g_watch = 0;
uint8_t* g_ram = nullptr;
uint32_t g_guest = 0;
bool g_execute = false;
std::atomic<int> g_hits{0};
PS2Runtime* g_runtime = nullptr;

uint32_t guest_function(uintptr_t host) {
    auto it = std::upper_bound(g_functions.begin(), g_functions.end(), std::make_pair(host, UINT32_MAX));
    return it == g_functions.begin() ? 0u : std::prev(it)->second;
}

LONG CALLBACK on_exception(EXCEPTION_POINTERS* info) {
    if (info->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP || !(info->ContextRecord->Dr6 & 1u))
        return EXCEPTION_CONTINUE_SEARCH;
    info->ContextRecord->Dr6 = 0;
    if (g_execute) info->ContextRecord->EFlags |= (1u << 16); // resume the watched instruction once
    uint32_t value = 0;
    std::memcpy(&value, reinterpret_cast<const void*>(g_watch), sizeof value);
    // Optional value filter keeps normal ring-buffer updates out of corruption logs.
    static const uint32_t minimum = [] { const auto* v = std::getenv("PS2N_EE_HWWATCH_MIN"); return v ? static_cast<uint32_t>(std::strtoul(v, nullptr, 16)) : 0u; }();
    if (value < minimum) return EXCEPTION_CONTINUE_EXECUTION;
    const int hit = ++g_hits;
    void* frames[48];
    const USHORT count = CaptureStackBackTrace(0, 48, frames, nullptr);
    std::fprintf(stderr, "[EE-hwwatch] %x=%x hit=%d guest:", g_guest, value, hit);
    if (g_execute && g_runtime) std::fprintf(stderr, " path3mask=%d", g_runtime->memory().isPath3Masked());
    if (g_execute && g_runtime) {
        const auto& memory = g_runtime->memory();
        for (uint32_t address : {0x1000e000u, 0x1000e010u, 0x1000e020u, 0x1000f000u, 0x1000f010u,
                                 0x1000f590u, 0x10009000u, 0x10009010u,
                                 0x10009020u, 0x10009030u}) {
            const auto value = memory.m_ioRegisters.find(address);
            if (value == memory.m_ioRegisters.end()) std::fprintf(stderr, " io%x=unset", address);
            else std::fprintf(stderr, " io%x=%x", address, value->second);
        }
        std::fprintf(stderr, " vif1.stat=%x err=%x code=%x", memory.vif1_regs.stat,
                     memory.vif1_regs.err, memory.vif1_regs.code);

    }
    const auto* ctx = g_runtime ? g_runtime->eeScheduler().currentContext() : nullptr;
    if (ctx) {
        std::fprintf(stderr, " pc=%x hi=%llx lo=%llx", ctx->pc, static_cast<unsigned long long>(ctx->hi), static_cast<unsigned long long>(ctx->lo));
        for (int reg : {2, 3, 4, 5, 6, 7, 8, 16, 17, 18, 19, 20, 29, 31})
            std::fprintf(stderr, " r%d=%x", reg, getRegU32(ctx, reg));
    }
    uint32_t last = 0;
    for (USHORT i = 0; i < count; ++i) {
        const uint32_t guest = guest_function(reinterpret_cast<uintptr_t>(frames[i]));
        if (guest && guest != last) std::fprintf(stderr, " %x", guest);
        last = guest;
    }
    // PS2N_EE_HWDUMP=addr,*addr,r4+offset: absolute words, pointer contents, or register-relative contents.
    if (const char* dump = std::getenv("PS2N_EE_HWDUMP")) {
        const auto* ram = g_ram;
        const auto word = [&](uint32_t address) {
            uint32_t v = 0;
            const auto* source = address >= 0x70000000u && address < 0x70004000u
                ? g_runtime->memory().getScratchpad() + (address & 0x3FFCu)
                : ram + (address & 0x1FFFFFCu);
            std::memcpy(&v, source, sizeof v);
            return v;
        };
        for (const char* p = dump; *p;) {
            if (*p == 'r') {
                char* end = nullptr;
                const auto reg = std::strtoul(p + 1, &end, 10);
                if (!ctx || end == p + 1 || reg > 31) break;
                uint32_t offset = 0;
                if (*end == '+') {
                    char* start = end + 1;
                    offset = static_cast<uint32_t>(std::strtoul(start, &end, 16));
                    if (end == start) break;
                }
                const uint32_t address = getRegU32(ctx, static_cast<int>(reg)) + offset;
                std::fprintf(stderr, " r%lu+%x=%x:", reg, offset, address);
                for (uint32_t i = 0; i < 8; ++i) std::fprintf(stderr, " %x", word(address + i * 4));
                p = *end == ',' ? end + 1 : end;
                continue;
            }
            const bool follow = *p == '*';
            char* end = nullptr;
            const uint32_t address = static_cast<uint32_t>(std::strtoul(p + (follow ? 1 : 0), &end, 16));
            if (end == p) break;
            if (follow) {
                const uint32_t target = word(address);
                std::fprintf(stderr, " *%x=%x:", address, target);
                for (uint32_t i = 0; i < 8u; ++i) std::fprintf(stderr, " %x", word(target + 4u * i));
            } else {
                std::fprintf(stderr, " %x=%x", address, word(address));
            }
            p = *end == ',' ? end + 1 : end;
        }
    }
    std::fprintf(stderr, "\n");
    if (hit >= 200) info->ContextRecord->Dr7 = 0;
    return EXCEPTION_CONTINUE_EXECUTION;
}

void arm_all_threads() {
    const DWORD self = GetCurrentThreadId(), process = GetCurrentProcessId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    THREADENTRY32 entry{sizeof entry};
    for (BOOL ok = Thread32First(snap, &entry); ok; ok = Thread32Next(snap, &entry)) {
        if (entry.th32OwnerProcessID != process || entry.th32ThreadID == self) continue;
        HANDLE thread = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, entry.th32ThreadID);
        if (!thread) continue;
        if (SuspendThread(thread) != static_cast<DWORD>(-1)) {
            CONTEXT context{};
            context.ContextFlags = CONTEXT_DEBUG_REGISTERS;
            if (GetThreadContext(thread, &context) && context.Dr0 != g_watch) {
                context.Dr0 = g_watch;
                context.Dr7 = g_execute ? 1u : 1u | (1u << 16) | (3u << 18);
                SetThreadContext(thread, &context);
            }
            ResumeThread(thread);
        }
        CloseHandle(thread);
    }
    CloseHandle(snap);
}
} // namespace

void ps2n_hw_watch(uint8_t* rdram, uint32_t guest, std::vector<std::pair<uintptr_t, uint32_t>> functions, PS2Runtime* runtime) {
    std::sort(functions.begin(), functions.end());
    g_functions = std::move(functions);
    g_guest = guest & 0x1FFFFFCu;
    g_ram = rdram;
    const auto* execute = std::getenv("PS2N_EE_HWWATCH_EXEC");
    g_execute = execute && execute[0] == '1';
    if (g_execute) {
        auto entry = std::find_if(g_functions.begin(), g_functions.end(), [](const auto& f) { return f.second == g_guest; });
        if (entry == g_functions.end()) throw std::runtime_error("Hardware execution watch requires a registered EE entry");
        g_watch = entry->first;
    } else g_watch = reinterpret_cast<uintptr_t>(rdram + g_guest);
    g_runtime = runtime;
    AddVectoredExceptionHandler(1, on_exception);
    std::thread([] {
        while (g_hits < 200) {
            arm_all_threads();
            Sleep(20);
        }
    }).detach();
}
#else
void ps2n_hw_watch(uint8_t*, uint32_t, std::vector<std::pair<uintptr_t, uint32_t>>, PS2Runtime*) {}
#endif
