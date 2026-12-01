// VU1 on PCSX2's microVU JIT, compiled from the locked external/pcsx2 tree.
//
// The bridge (pcsx2vu1::run) hands each MSCAL/MSCNT here. microVU owns the VU1 register file; this file provides the
// PCSX2 state microVU reads (VU registers, VIF1 TOP/ITOP, EmuConfig defaults), the code cache, and a GIF unit whose
// completed PATH1 packets go to the runtime's PATH1. MTVU and the EE recompiler (VU0 macro mode) are not used: their
// entry points only stop the process if ever reached.
// SPDX-License-Identifier: GPL-3.0+
#include "pcsx2_microvu.h"

#include "vu_pcsx2/pcsx2_vu1_bridge.h"

#include "Common.h"
#include "Config.h"
#include "GS/MultiISA.h"
#include "Gif_Unit.h"
#include "Memory.h"
#include "MTVU.h"
#include "VU.h"
#include "VUmicro.h"
#include "vtlb.h"
#include "x86/iCore.h"
#include "x86/iR5900.h"
#include "common/Console.h"
#include "common/FileSystem.h"
#include "common/Path.h"
#include "common/Perf.h"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <intrin.h>
#include <windows.h>

// ---- PCSX2 state microVU reads ------------------------------------------------------------------------------------
alignas(16) VURegs vuRegs[2];
alignas(16) cpuRegistersPack _cpuRegistersPack;
namespace
{
    // VU memories microVU addresses directly from generated code, so they live in the image, next to the code cache.
    alignas(64) u8 s_vu1Micro[0x4000];
    alignas(64) u8 s_vu1Mem[0x4000];
    alignas(64) u8 s_vu0Micro[0x1000];
    alignas(64) u8 s_vu0Mem[0x1000];
    u8 *s_codeBase = nullptr;
    const pcsx2vu1::SubmitPath1 *s_submit = nullptr;

    bool withinCodeReach(const u8 *data)
    {
        // Every displacement from the code cache to [data, data + 16 KB) must fit in 32 bits, with margin.
        constexpr int64_t kReach = 0x70000000;
        const int64_t first = reinterpret_cast<intptr_t>(data) - reinterpret_cast<intptr_t>(s_codeBase);
        const int64_t last = first + 0x4000 - static_cast<int64_t>(HostMemoryMap::mVU1recSize);
        return s_codeBase && first < kReach && first > -kReach && last < kReach && last > -kReach;
    }

    [[noreturn]] void unreachable(const char *what)
    {
        std::fprintf(stderr, "[microVU] unsupported PCSX2 path reached: %s\n", what);
        std::abort();
    }

    ProcessorFeatures detectProcessor()
    {
        int info[4] = {};
        __cpuid(info, 0);
        const int maxLeaf = info[0];
        __cpuid(info, 1);
        const bool osAvx = (info[2] & (1 << 27)) && (info[2] & (1 << 28)) && ((_xgetbv(0) & 6) == 6);
        const bool fma = (info[2] & (1 << 12)) != 0;
        int ext[4] = {};
        if (maxLeaf >= 7)
            __cpuidex(ext, 7, 0);
        ProcessorFeatures features{};
        features.vectorISA = !osAvx ? ProcessorFeatures::VectorISA::SSE4
                             : (ext[1] & (1 << 5)) ? ProcessorFeatures::VectorISA::AVX2
                                                   : ProcessorFeatures::VectorISA::AVX;
        features.hasFMA = osAvx && fma;
        features.hasBMI2 = (ext[1] & (1 << 8)) != 0;
        features.hasSlowGather = false;
        return features;
    }
}
// EE hardware registers: only the GIF and VIF1 blocks are used (gifRegs, vif1Regs.top/itop/stat).
alignas(__pagealignsize) u8 eeHw[Ps2MemSize::Hardware];
const ProcessorFeatures g_cpu = detectProcessor();
Gif_Unit gifUnit;
VU_Thread vu1Thread;

// ---- EmuConfig: PCSX2's defaults for everything microVU consults --------------------------------------------------
static constexpr FPControlRegister kVuFpcr =
    FPControlRegister::GetDefault().DisableExceptions().SetDenormalsAreZero(true).SetFlushToZero(true).SetRoundMode(FPRoundMode::ChopZero);

Pcsx2Config::ProfilerOptions::ProfilerOptions() : bitset(0xfffffffe) {}
Pcsx2Config::RecompilerOptions::RecompilerOptions()
{
    bitset = 0;
    EnableEE = true;
    EnableIOP = true;
    EnableVU0 = true;
    EnableVU1 = true;
    EnableFastmem = true;
    vu0Overflow = true;
    vu1Overflow = true;
    fpuOverflow = true;
}
Pcsx2Config::CpuOptions::CpuOptions()
{
    bitset = 0;
    FPUFPCR = kVuFpcr;
    FPUDivFPCR = FPControlRegister(kVuFpcr).SetRoundMode(FPRoundMode::Nearest);
    VU0FPCR = kVuFpcr;
    VU1FPCR = kVuFpcr;
}
Pcsx2Config::GSOptions::GSOptions() {}
Pcsx2Config::SPU2Options::SPU2Options() {}
Pcsx2Config::DEV9Options::DEV9Options() {}
Pcsx2Config::GamefixOptions::GamefixOptions() { bitset = 0; }
Pcsx2Config::SpeedhackOptions::SpeedhackOptions()
{
    bitset = 0;
    vuFlagHack = true;
    vu1Instant = true;
    EECycleRate = 0;
    EECycleSkip = 0;
}
Pcsx2Config::EmulationSpeedOptions::EmulationSpeedOptions() {}
Pcsx2Config::FilenameOptions::FilenameOptions() {}
Pcsx2Config::USBOptions::USBOptions() {}
Pcsx2Config::PadOptions::PadOptions() {}
Pcsx2Config::AchievementsOptions::AchievementsOptions() {}
Pcsx2Config::SavestateOptions::SavestateOptions() {}
Pcsx2Config::Pcsx2Config() { bitset = 0; }
Pcsx2Config EmuConfig;

// ---- Code cache ----------------------------------------------------------------------------------------------------
u8 *SysMemory::GetCodePtr(size_t offset)
{
    // Only microVU1 is initialised; its range maps onto the block reserved by ps2n_microvu_install().
    return s_codeBase + (offset - HostMemoryMap::mVU1recOffset);
}

// ---- GIF: completed PATH1 packets go to the runtime; no MTGS, no GIF interrupts ---------------------------------------
void Gif_AddCompletedGSPacket(GS_Packet &gsPack, GIF_PATH path)
{
    if (path == GIF_PATH_1 && s_submit && gsPack.size)
        (*s_submit)(&gifUnit.gifPath[path].buffer[gsPack.offset], gsPack.size);
}
void Gif_AddBlankGSPacket(u32, GIF_PATH) {}
void Gif_AddGSPacketMTVU(GS_Packet &, GIF_PATH) { unreachable("Gif_AddGSPacketMTVU"); }
void Gif_MTGS_Wait(bool) {}
bool Gif_HandlerAD(u8 *) { return false; } // the runtime's GS handles SIGNAL/FINISH/LABEL in the packet
void Gif_HandlerAD_MTVU(u8 *) { unreachable("Gif_HandlerAD_MTVU"); }
void Gif_FinishIRQ() {}
void gifCheckPathStatus(bool) {}
void CPU_INT(EE_EventType, int) {}
void hwIntcIrq(int) {}

// ---- MTVU is off ------------------------------------------------------------------------------------------------------
// VU_Thread embeds a Threading::Thread and semaphores that are never started with MTVU off.
Threading::ThreadHandle::ThreadHandle() = default;
Threading::ThreadHandle::~ThreadHandle() = default;
Threading::Thread::Thread() = default;
Threading::Thread::~Thread() = default;
Threading::KernelSemaphore::KernelSemaphore() : m_sema(nullptr) {}
Threading::KernelSemaphore::~KernelSemaphore() {}
VU_Thread::VU_Thread() {}
VU_Thread::~VU_Thread() {}
void VU_Thread::Open() {}
void VU_Thread::WaitVU() {}
void VU_Thread::Get_MTVUChanges() {}

TraceLogsEE::TraceLogsEE() { bitset = 0; }
TraceLogsIOP::TraceLogsIOP() { bitset = 0; }
TraceLogsMISC::TraceLogsMISC() { bitset = 0; }
TraceLogFilters::TraceLogFilters() { Enabled = false; }
const char *Pcsx2Config::GSOptions::DEFAULT_CAPTURE_CONTAINER = "mp4";

// ---- Logging, asserts, perf map ----------------------------------------------------------------------------------------
void Log::Writev(LOGLEVEL level, ConsoleColors, const char *format, va_list ap)
{
    if (level > LOGLEVEL_INFO)
        return;
    std::fputs("[microVU] ", stderr);
    std::vfprintf(stderr, format, ap);
    std::fputc(10, stderr);
}
void pxOnAssertFail(const char *file, int line, const char *func, const char *msg)
{
    std::fprintf(stderr, "[microVU] assertion failed at %s:%d (%s): %s\n", file, line, func ? func : "", msg ? msg : "");
    std::abort();
}
namespace Perf
{
    Group any("");
    Group vu0("");
    Group vu1("");
    void Group::Register(const void *, size_t, const char *) {}
    void Group::RegisterPC(const void *, size_t, u32) {}
}
std::string EmuFolders::Logs;
std::string Path::Combine(std::string_view base, std::string_view next)
{
    return std::string(base) + "/" + std::string(next);
}
std::FILE *FileSystem::OpenCFile(const char *, const char *, Error *) { return nullptr; }

// ---- VU0 / EE recompiler entry points microVU's macro mode references (never used for VU1) -------------------------------
BaseVUmicroCPU *CpuVU0 = nullptr;
BaseVUmicroCPU *CpuVU1 = nullptr;
void BaseVUmicroCPU::ExecuteBlockJIT(BaseVUmicroCPU *, bool) { unreachable("ExecuteBlockJIT"); }
void VCALLMS() { unreachable("VCALLMS"); }
void VCALLMSR() { unreachable("VCALLMSR"); }
void _vu0FinishMicro() { unreachable("_vu0FinishMicro"); }
void _vu0WaitMicro() { unreachable("_vu0WaitMicro"); }
void vu0ResetRegs() {}
void vu1ResetRegs() {}
void vu1ExecMicro(u32) { unreachable("vu1ExecMicro"); }
void vu1Finish(bool) {}
u32 pc;
bool s_nBlockInterlocked;
u32 g_cpuHasConstReg;
u32 g_cpuFlushedConstReg;
u16 g_x86AllocCounter;
EEINST *g_pCurInstInfo;
GPR_reg64 g_cpuConstRegs[32];
_x86regs x86regs[iREGCNT_GPR];
_xmmregs xmmregs[iREGCNT_XMM];
u32 scaleblockcycles_clear() { unreachable("scaleblockcycles_clear"); }
bool TrySwapDelaySlot(u32, u32, u32, bool) { unreachable("TrySwapDelaySlot"); }
bool _hasX86reg(int, int, int) { unreachable("_hasX86reg"); }
int _allocGPRtoXMMreg(int, int) { unreachable("_allocGPRtoXMMreg"); }
int _allocIfUsedGPRtoX86(int, int) { unreachable("_allocIfUsedGPRtoX86"); }
int _allocIfUsedGPRtoXMM(int, int) { unreachable("_allocIfUsedGPRtoXMM"); }
int _allocIfUsedVItoX86(int, int) { unreachable("_allocIfUsedVItoX86"); }
int _allocTempXMMreg(XMMSSEType) { unreachable("_allocTempXMMreg"); }
int _allocVFtoXMMreg(int, int) { unreachable("_allocVFtoXMMreg"); }
int _allocX86reg(int, int, int) { unreachable("_allocX86reg"); }
int _checkXMMreg(int, int, int) { unreachable("_checkXMMreg"); }
void _deleteEEreg128(int) { unreachable("_deleteEEreg128"); }
void _eeFlushAllDirty() { unreachable("_eeFlushAllDirty"); }
void _eeMoveGPRtoM(uptr, int) { unreachable("_eeMoveGPRtoM"); }
void _eeMoveGPRtoR(const x86Emitter::xRegister32 &, int, bool) { unreachable("_eeMoveGPRtoR"); }
void _freeX86reg(const x86Emitter::xRegister32 &) { unreachable("_freeX86reg"); }
void _freeX86reg(int) { unreachable("_freeX86reg"); }
void _freeX86regWithoutWriteback(int) { unreachable("_freeX86regWithoutWriteback"); }
void _freeXMMreg(int) { unreachable("_freeXMMreg"); }
void _freeXMMregWithoutWriteback(int) { unreachable("_freeXMMregWithoutWriteback"); }
void _reallocateXMMreg(int, int, int, int, bool) { unreachable("_reallocateXMMreg"); }
void iFlushCall(int) { unreachable("iFlushCall"); }
void recCall(void (*)()) { unreachable("recCall"); }
int vtlb_DynGenReadQuad(u32, int, vtlb_ReadRegAllocCallback) { unreachable("vtlb_DynGenReadQuad"); }
int vtlb_DynGenReadQuad_Const(u32, u32, vtlb_ReadRegAllocCallback) { unreachable("vtlb_DynGenReadQuad_Const"); }
void vtlb_DynGenWrite(u32, bool, int, int) { unreachable("vtlb_DynGenWrite"); }
void vtlb_DynGenWrite_Const(u32, bool, u32, int) { unreachable("vtlb_DynGenWrite_Const"); }
namespace R5900::Dynarec
{
    void recDoBranchImm(u32, u32 *, bool, bool) { unreachable("recDoBranchImm"); }
}

// ---- The VU1 engine ---------------------------------------------------------------------------------------------------
namespace
{
    pcsx2vu1::RunResult run(uint8_t *microMem, uint8_t *dataMem, int64_t startPc, uint32_t top, uint32_t itop,
                            bool dBitEnabled, bool tBitEnabled, uint64_t maxCycles, const pcsx2vu1::SubmitPath1 &submit,
                            uint64_t codeGeneration)
    {
        // The pinned microVU explicitly disables doDBitHandling; do not silently ignore enabled debug stops.
        if (dBitEnabled)
            throw std::runtime_error("microVU does not support VU1 D-bit stops; use PS2N_VU1_MICROVU=0");
        static uint64_t s_generation = ~0ull;
        VURegs &vu0 = vuRegs[0];
        VURegs &vu1 = vuRegs[1];
        if (codeGeneration != s_generation)
        {
            std::memcpy(s_vu1Micro, microMem, sizeof(s_vu1Micro));
            CpuMicroVU1.Clear(0, sizeof(s_vu1Micro));
            s_generation = codeGeneration;
        }
        // microVU bakes the data address into its code. When the runtime's VU1 memory is within RIP reach it
        // runs there in place; otherwise it works on the copy next to its code, refreshed around each call.
        u8 *const memory = withinCodeReach(dataMem) ? dataMem : s_vu1Mem;
        if (vu1.Mem != memory)
        {
            vu1.Mem = memory;
            CpuMicroVU1.Clear(0, sizeof(s_vu1Micro));
        }
        const bool copied = memory != dataMem;
        if (copied)
            std::memcpy(s_vu1Mem, dataMem, sizeof(s_vu1Mem));
        vif1Regs.top = top & 0x3FFu;
        vif1Regs.itop = itop & 0x3FFu;
        u32 &fbrst = vu0.VI[REG_FBRST].UL;
        fbrst = (fbrst & ~0xC00u) | (dBitEnabled ? 0x400u : 0u) | (tBitEnabled ? 0x800u : 0u);
        u32 &vpuStat = vu0.VI[REG_VPU_STAT].UL;
        vpuStat &= ~0x600u;
        if (startPc >= 0)
            vu1.VI[REG_TPC].UL = (static_cast<u32>(startPc) & 0x3FF8u) >> 3; // microVU keeps TPC in instruction units
        vpuStat |= 0x100u;

        const FPControlRegisterBackup fpcr(kVuFpcr);
        s_submit = &submit;
        const u64 begin = vu1.cycle;
        while ((vpuStat & 0x100u) != 0u && vu1.cycle - begin < maxCycles)
            CpuMicroVU1.Execute(static_cast<u32>(maxCycles - (vu1.cycle - begin)));
        s_submit = nullptr;
        if (copied)
            std::memcpy(dataMem, s_vu1Mem, sizeof(s_vu1Mem));

        pcsx2vu1::RunResult result;
        result.finished = (vpuStat & 0x100u) == 0u;
        result.stoppedByD = (vpuStat & 0x200u) != 0u;
        result.stoppedByT = (vpuStat & 0x400u) != 0u;
        return result;
    }

    u8 *reserveCodeNearImage(size_t size)
    {
        // Generated code reaches the VU registers, VU memories and microVU state RIP-relatively (+-2 GB).
        const uintptr_t anchor = reinterpret_cast<uintptr_t>(&vuRegs[0]);
        constexpr uintptr_t kStep = 0x1000000u;
        for (uintptr_t distance = kStep; distance < 0x60000000u; distance += kStep)
        {
            for (const uintptr_t at : {anchor - distance, anchor + distance})
            {
                const uintptr_t aligned = at & ~(kStep - 1u);
                if (void *p = VirtualAlloc(reinterpret_cast<void *>(aligned), size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE))
                    return static_cast<u8 *>(p);
            }
        }
        return nullptr;
    }
}

bool ps2n_microvu_install()
{
    if (const char *v = std::getenv("PS2N_VU1_MICROVU"); v && v[0] == '0')
        return false;
    int features[4] = {};
    __cpuid(features, 1);
    if (!(features[2] & (1 << 19)))
    {
        std::fprintf(stderr, "[microVU] SSE4.1 unavailable; VU1 stays on the interpreter\n");
        return false;
    }
    s_codeBase = reserveCodeNearImage(HostMemoryMap::mVU1recSize);
    if (!s_codeBase)
    {
        std::fprintf(stderr, "[microVU] no code memory near the executable; VU1 stays on the interpreter\n");
        return false;
    }
    vuRegs[0].Micro = s_vu0Micro;
    vuRegs[0].Mem = s_vu0Mem;
    vuRegs[1].Micro = s_vu1Micro;
    vuRegs[1].Mem = s_vu1Mem;
    vuRegs[1].VF[0].f.w = 1.0f;
    vuRegs[0].VF[0].f.w = 1.0f;
    CpuVU1 = &CpuMicroVU1;
    // Keep the emitter's encoding mode consistent with microVU's SIMD selection (VMManager does this in PCSX2).
    x86Emitter::use_avx = g_cpu.vectorISA >= ProcessorFeatures::VectorISA::AVX;
    CpuMicroVU1.Reserve();
    CpuMicroVU1.Reset();
    pcsx2vu1::setRunner(&run);
    std::fprintf(stderr, "[microVU] VU1 runs on PCSX2 microVU\n");
    return true;
}
