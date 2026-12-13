// VU0/VU1 on PCSX2's microVU JIT, compiled from the locked external/pcsx2 tree.
//
// The bridge (pcsx2vu1::run) hands each MSCAL/MSCNT here. microVU owns the VU1 register file; this file provides the
// PCSX2 state microVU reads (VU registers, VIF1 TOP/ITOP, EmuConfig defaults), the code cache, and a GIF unit whose
// completed PATH1 packets go to the runtime's PATH1. VU0 imports/exports the EE's registers at each micro call.
// MTVU and the EE recompiler (VU0 macro mode) are not used: their
// entry points only stop the process if ever reached. VU1 still runs on the runtime's VIF1 thread, so VU0
// waits for it the way it does under MTVU: only when its code touches VU1 registers (VU_Thread::WaitVU).
// SPDX-License-Identifier: GPL-3.0+
#include "pcsx2_microvu.h"

#include "vu_pcsx2/pcsx2_vu1_bridge.h"
#include "runtime/ps2_vu1.h"
#include "ps2x/iop/state_io.h"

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
#include <mutex>
#include <stdexcept>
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
    std::mutex s_executionMutex; // Both VUs use PCSX2's global emitter and shared register mapping.
    thread_local std::unique_lock<std::mutex> *t_vu0Lock = nullptr; // held by a running VU0 program
    uint64_t s_vu0Generation = ~0ull;
    const u8 *s_vu0Source = nullptr;
    const pcsx2vu1::SubmitPath1 *s_submit = nullptr;

    bool withinCodeReach(const u8 *data)
    {
        // Every displacement from the code cache to [data, data + 16 KB) must fit in 32 bits, with margin.
        constexpr int64_t kReach = 0x70000000;
        const int64_t first = reinterpret_cast<intptr_t>(data) - reinterpret_cast<intptr_t>(s_codeBase);
        const int64_t last = first + 0x4000 - static_cast<int64_t>(HostMemoryMap::mVU0recSize + HostMemoryMap::mVU1recSize);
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
extern bool g_mVUvu0WaitsForVu1Thread; // patches/pcsx2/0003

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
    return s_codeBase + (offset - HostMemoryMap::mVU0recOffset);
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
// microVU0 calls this before it reads or writes VU1 registers. VU1 needs the execution lock to finish,
// so release it while waiting; the JIT has saved its registers.
void VU_Thread::WaitVU()
{
    if (!t_vu0Lock)
        return;
    t_vu0Lock->unlock();
    pcsx2vu0::waitForVu1();
    t_vu0Lock->lock();
}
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
void mVU0clearlpStateJIT();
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
    void resetVu0()
    {
        const std::lock_guard lock(s_executionMutex);
        CpuMicroVU0.Reset();
        s_vu0Generation = ~0ull;
        s_vu0Source = nullptr;
    }

    void runVu0(uint8_t *microMem, uint8_t *dataMem, uint32_t startPc, VU1State &state,
                uint64_t codeGeneration, uint32_t maxCycles)
    {
        std::unique_lock lock(s_executionMutex);
        t_vu0Lock = &lock;
        struct Release { ~Release() { t_vu0Lock = nullptr; } } release;
        VURegs &vu = vuRegs[0];
        if (s_vu0Source != microMem || s_vu0Generation != codeGeneration)
        {
            std::memcpy(s_vu0Micro, microMem, sizeof(s_vu0Micro));
            CpuMicroVU0.Clear(0, sizeof(s_vu0Micro));
            s_vu0Source = microMem;
            s_vu0Generation = codeGeneration;
        }
        u8 *const memory = withinCodeReach(dataMem) ? dataMem : s_vu0Mem;
        if (vu.Mem != memory)
        {
            vu.Mem = memory;
            CpuMicroVU0.Clear(0, sizeof(s_vu0Micro));
        }
        const bool copied = memory != dataMem;
        if (copied) std::memcpy(s_vu0Mem, dataMem, sizeof(s_vu0Mem));
        std::memcpy(vu.VF, state.vf, sizeof(state.vf));
        for (unsigned i = 0; i < 16; ++i)
        {
            vu.VI[i] = {};
            vu.VI[i].UL = static_cast<uint16_t>(state.vi[i]);
        }
        vu.VF[0] = {};
        vu.VF[0].f.w = 1.0f;
        vu.VI[0].UL = 0;
        std::memcpy(&vu.ACC, state.acc, sizeof(state.acc));
        vu.VI[REG_Q].F = state.q;
        vu.pending_q = vu.VI[REG_Q].UL;
        vu.VI[REG_P].F = state.p;
        vu.pending_p = vu.VI[REG_P].UL;
        vu.VI[REG_I].F = state.i;
        vu.VI[REG_R].UL = state.r;
        vu.VI[REG_MAC_FLAG].UL = vu.macflag = state.mac;
        vu.VI[REG_STATUS_FLAG].UL = vu.statusflag = state.status;
        vu.VI[REG_CLIP_FLAG].UL = vu.clipflag = state.clip;
        // The JIT's four flag instances use mVUallocSFLAGd's denormalized layout.
        const uint32_t status = ((state.status >> 3) & 0x18u) | ((state.status << 11) & 0x1800u) |
                                ((state.status << 14) & 0x3cf0000u);
        for (unsigned i = 0; i < 4; ++i)
        {
            vu.micro_macflags[i] = state.mac;
            vu.micro_clipflags[i] = state.clip;
            vu.micro_statusflags[i] = status;
        }
        vu.VI[REG_FBRST].UL = (vu.VI[REG_FBRST].UL & ~0xcu) | (state.dBitEnabled ? 4u : 0u) | (state.tBitEnabled ? 8u : 0u);
        vu.VI[REG_VPU_STAT].UL = (vu.VI[REG_VPU_STAT].UL & ~0xffu) | 1u;
        vu.VI[REG_TPC].UL = (startPc & 0xff8u) >> 3;
        vu.flags = 0;
        vu.cycle = 0;
        vu.nextBlockCycles = 0;
        mVU0clearlpStateJIT();
        vif0Regs.itop = state.itop & 0xffu;
        CpuMicroVU0.SetStartPC(startPc & 0xff8u);
        const FPControlRegisterBackup fpcr(kVuFpcr);
        while ((vu.VI[REG_VPU_STAT].UL & 1u) && vu.cycle < maxCycles)
            CpuMicroVU0.Execute(static_cast<u32>(maxCycles - vu.cycle));
        if (copied) std::memcpy(dataMem, s_vu0Mem, sizeof(s_vu0Mem));
        std::memcpy(state.vf, vu.VF, sizeof(state.vf));
        for (unsigned i = 0; i < 16; ++i) state.vi[i] = static_cast<int16_t>(vu.VI[i].UL);
        std::memcpy(state.acc, &vu.ACC, sizeof(state.acc));
        state.q = vu.VI[REG_Q].F;
        state.i = vu.VI[REG_I].F;
        state.r = vu.VI[REG_R].UL;
        state.mac = vu.VI[REG_MAC_FLAG].UL;
        state.status = vu.VI[REG_STATUS_FLAG].UL;
        state.clip = vu.VI[REG_CLIP_FLAG].UL;
        state.pc = vu.VI[REG_TPC].UL << 3;
        state.cycles = vu.cycle;
        state.stoppedByD = (vu.VI[REG_VPU_STAT].UL & 2u) != 0;
        state.stoppedByT = (vu.VI[REG_VPU_STAT].UL & 4u) != 0;
        state.ebit = !(vu.VI[REG_VPU_STAT].UL & 1u) && !state.stoppedByD && !state.stoppedByT;
    }

    pcsx2vu1::RunResult run(uint8_t *microMem, uint8_t *dataMem, int64_t startPc, uint32_t top, uint32_t itop,
                            bool dBitEnabled, bool tBitEnabled, uint64_t maxCycles, const pcsx2vu1::SubmitPath1 &submit,
                            uint64_t codeGeneration)
    {
        const std::lock_guard lock(s_executionMutex);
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
        {
            const u32 entry = static_cast<u32>(startPc) & 0x3FF8u;
            vu1.VI[REG_TPC].UL = entry >> 3; // microVU keeps TPC in instruction units.
            CpuMicroVU1.SetStartPC(entry);
        }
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

namespace
{
    // Savestate: microVU owns the VU1 register file (and the VU0/VU1 status in VU0's VPU_STAT/FBRST) between
    // calls; VU0's registers travel with the EE context. Programs and code caches are rebuilt: the runtime
    // bumps its VU code generations on load, so the next call copies micro memory and clears the cache.
    // A save waits until VU1 is not mid-program, since the pipeline state of an unfinished block is not stored.
    void saveMicroVu(ps2x::state::Writer &out)
    {
        const std::lock_guard lock(s_executionMutex);
        for (const VURegs &vu : vuRegs)
        {
            VURegs copy = vu;
            copy.Mem = copy.Micro = nullptr;
            out.bytes(&copy, sizeof(copy));
        }
    }

    void loadMicroVu(ps2x::state::Reader &in)
    {
        const std::lock_guard lock(s_executionMutex);
        for (VURegs &vu : vuRegs)
        {
            u8 *const mem = vu.Mem;
            u8 *const micro = vu.Micro;
            const uint idx = vu.idx;
            in.bytes(&vu, sizeof(vu));
            vu.Mem = mem;
            vu.Micro = micro;
            vu.idx = idx;
        }
        mVU0clearlpStateJIT();
    }

    bool microVuIdle(std::string &why)
    {
        const std::lock_guard lock(s_executionMutex);
        if ((vuRegs[0].VI[REG_VPU_STAT].UL & 0x100u) == 0u)
            return true;
        why = "VU1 microprogram still running";
        return false;
    }
}

uint32_t ps2n_microvu_entry(unsigned unit)
{
    const std::lock_guard lock(s_executionMutex);
    if (unit > 1) throw std::invalid_argument("Invalid microVU unit");
    return vuRegs[unit].start_pc;
}

bool ps2n_microvu_install()
{
    const char *vu0Option = std::getenv("PS2N_VU0_MICROVU");
    const char *vu1Option = std::getenv("PS2N_VU1_MICROVU");
    const char *pcsx2Option = std::getenv("PS2N_VU1_PCSX2");
    const bool useVu1 = (!vu1Option || vu1Option[0] != '0') && (!pcsx2Option || pcsx2Option[0] != '0');
    // VU0's 0x4xx register window must see the same VU1 registers used by MSCAL/MSCNT.
    const bool requestedVu0 = !vu0Option || vu0Option[0] != '0';
    const bool useVu0 = requestedVu0 && useVu1;
    if (requestedVu0 && !useVu1)
        std::fprintf(stderr, "[microVU] VU0 stays on the interpreter: shared microVU VU1 registers unavailable\n");
    if (!useVu0 && !useVu1)
        return false;
    int features[4] = {};
    __cpuid(features, 1);
    if (!(features[2] & (1 << 19)))
    {
        std::fprintf(stderr, "[microVU] SSE4.1 unavailable; VU0/VU1 stay on the interpreters\n");
        return false;
    }
    s_codeBase = reserveCodeNearImage(HostMemoryMap::mVU0recSize + HostMemoryMap::mVU1recSize);
    if (!s_codeBase)
    {
        std::fprintf(stderr, "[microVU] no code memory near the executable; VU0/VU1 stay on the interpreters\n");
        return false;
    }
    vuRegs[0].Micro = s_vu0Micro;
    vuRegs[0].Mem = s_vu0Mem;
    vuRegs[0].idx = 0;
    vuRegs[1].Micro = s_vu1Micro;
    vuRegs[1].Mem = s_vu1Mem;
    vuRegs[1].idx = 1;
    vuRegs[1].VF[0].f.w = 1.0f;
    vuRegs[0].VF[0].f.w = 1.0f;
    CpuVU0 = &CpuMicroVU0;
    CpuVU1 = &CpuMicroVU1;
    // Keep the emitter's encoding mode consistent with microVU's SIMD selection (VMManager does this in PCSX2).
    x86Emitter::use_avx = g_cpu.vectorISA >= ProcessorFeatures::VectorISA::AVX;
    if (useVu0)
    {
        g_mVUvu0WaitsForVu1Thread = true; // before the first VU0 program compiles
        CpuMicroVU0.Reserve();
        CpuMicroVU0.Reset();
        pcsx2vu0::setRunner(&runVu0, &resetVu0);
        std::fprintf(stderr, "[microVU] VU0 runs on PCSX2 microVU\n");
    }
    if (useVu1)
    {
        CpuMicroVU1.Reserve();
        CpuMicroVU1.Reset();
        pcsx2vu1::setRunner(&run);
        std::fprintf(stderr, "[microVU] VU1 runs on PCSX2 microVU\n");
    }
    ps2x::state::registerHostComponent(ps2x::state::tag("MVU_"), &saveMicroVu, &loadMicroVu);
    ps2x::state::registerHostSafePoint(&microVuIdle);
    return true;
}
