// Optional VU capture and benchmark on a game's real programs (ps2n_vu_bench.cpp).
#pragma once

#include <filesystem>

void ps2n_vu_capture_start(const std::filesystem::path &file);
int ps2n_vu_bench(const std::filesystem::path &file);
// PS2N_VU_INTERP_LOG: counts the pairs the VU core interprets by starting PC and reason; printed at exit.
void ps2n_vu_interp_log_start();
void ps2n_vu_interp_log_print(); // no-op unless started
