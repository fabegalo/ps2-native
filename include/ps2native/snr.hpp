#pragma once
#include "ps2native/elf.hpp"
#include "ps2native/xff.hpp"
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

// "SNR2" modules: EE code that SN Systems' loader, part of the game, links into RAM. A module is one flat image
// linked at zero, with a list of its own load-address words, and names what it takes from the boot program, which
// carries the same tables for what it offers and for the calls it makes into modules.
namespace ps2native {
struct SnrProgram {
    std::map<std::string, std::uint32_t> exports;
    // Instructions of the program that the loader rewrites as modules come and go.
    std::vector<LoadedXffModule::LiveSite> live;
};
// The tables of a boot program that loads such modules, or nullopt.
[[nodiscard]] std::optional<SnrProgram> read_snr_program(const ElfImage& program);

// The module at the start of `data`, as long as its header says; empty when there is none.
[[nodiscard]] std::span<const std::uint8_t> snr_module_at(std::span<const std::uint8_t> data);

// Links the module at `header` as the loader does, leaving imports as the file has them. Throws when its code
// cannot be told from its data with certainty.
[[nodiscard]] LinkedXffModule link_snr_module(std::span<const std::uint8_t> file, std::uint32_t header,
                                              const SnrProgram& program);

// Where the code of the modules in `ram` that may contain `target` starts, as link_snr_module places it.
[[nodiscard]] std::vector<std::uint32_t> loaded_snr_code(std::span<const std::uint8_t> ram, std::uint32_t target);
} // namespace ps2native
