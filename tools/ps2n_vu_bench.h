// Optional VU capture and benchmark on a game's real programs (ps2n_vu_bench.cpp).
#pragma once

#include <filesystem>

void ps2n_vu_capture_start(const std::filesystem::path &file);
int ps2n_vu_bench(const std::filesystem::path &file);
