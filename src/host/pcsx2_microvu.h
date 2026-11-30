#pragma once

// Installs PCSX2's microVU JIT as the VU1 engine behind pcsx2vu1::run (x86-64 builds only).
// Returns false, leaving the vu_pcsx2 interpreter in place, when PS2N_VU1_MICROVU=0, SSE4.1 is absent or no code memory can be
// reserved near the executable.
bool ps2n_microvu_install();
