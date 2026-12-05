#pragma once
#include <cstdint>

// Installs PCSX2's microVU for VU0/VU1 (Windows x64); PS2N_VU0_MICROVU=0 / PS2N_VU1_MICROVU=0
// select each existing interpreter. Returns false when both are disabled or host requirements are unavailable.
// VU0 microVU requires VU1 microVU for its mapped VU1 register window; otherwise VU0 stays interpreted with a notice.
bool ps2n_microvu_install();

// Read the entry key used by microVU's program cache.
uint32_t ps2n_microvu_entry(unsigned unit);
