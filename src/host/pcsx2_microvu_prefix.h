// Forced include for the microVU sources (PCSX2's x86/microVU.cpp, common/emitter) and pcsx2_microvu.cpp.
//
// PS2Recomp's vu_pcsx2 interpreter links into the same executable with its own trimmed copies of PCSX2's VU types and
// globals. Renaming every shared name keeps the two apart: same-named types with inline members would otherwise be
// merged silently by the linker.
// SPDX-License-Identifier: GPL-3.0+
#pragma once

#define VURegs ps2n_mvu_VURegs
#define vuRegs ps2n_mvu_vuRegs
#define VECTOR ps2n_mvu_VECTOR
#define REG_VI ps2n_mvu_REG_VI
#define _VURegsNum ps2n_mvu_VURegsNum
#define fdivPipe ps2n_mvu_fdivPipe
#define efuPipe ps2n_mvu_efuPipe
#define fmacPipe ps2n_mvu_fmacPipe
#define ialuPipe ps2n_mvu_ialuPipe
#define VIFregisters ps2n_mvu_VIFregisters
#define gifUnit ps2n_mvu_gifUnit
#define vu1Thread ps2n_mvu_vu1Thread
#define vu1Exec ps2n_mvu_vu1Exec
#define hwIntcIrq ps2n_mvu_hwIntcIrq
