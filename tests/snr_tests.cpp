#include "ps2native/snr.hpp"
#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <vector>

// A synthetic SNR2 module and the tables of a boot program that loads it. No game data.
namespace {
void put(std::vector<std::uint8_t>& bytes, std::size_t at, std::uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) bytes.at(at + i) = static_cast<std::uint8_t>(value >> (8 * i));
}
void text(std::vector<std::uint8_t>& bytes, std::size_t at, std::string_view value) {
    std::copy(value.begin(), value.end(), bytes.begin() + static_cast<std::ptrdiff_t>(at));
}
void require(bool value, const char* reason) { if (!value) throw std::runtime_error(reason); }

std::vector<std::uint8_t> module_file() {
    std::vector<std::uint8_t> file(0x300);
    text(file, 0, "SNR2");
    put(file, 0x04, 0x200); put(file, 0x08, 1);  // relocations against symbols
    put(file, 0x0c, 0x240); put(file, 0x10, 2);  // symbols
    put(file, 0x18, 0x100);                      // start
    put(file, 0x28, 0x80); put(file, 0x2c, 0x300); put(file, 0x34, 0x2c0);
    constexpr std::uint32_t code[] = {
        0x0c000046, 0, 0x0c000000, 0,            // 0x100: calls 0x118, then the import
        0x03e00008, 0, 0x3c020000, 0x24420140,   // 0x110: returns; 0x118: takes the address of 0x140
        0x03e00008, 0, 0, 0, 0, 0, 0, 0,         // 0x120: returns
        0x03e00008, 0x24020001,                  // 0x140: reached through that address only
        1, 0, 0x118};                            // 0x148: data, with the address of a function
    for (std::size_t i = 0; i < std::size(code); ++i) put(file, 0x100 + i * 4, code[i]);
    put(file, 0x200, 0x108); put(file, 0x204, 1u << 8 | 4u);
    put(file, 0x240 + 12, 0x280); file[0x240 + 12 + 10] = 1;
    text(file, 0x280, "import");
    // Own addresses: a call at 0x100, a high and low pair at 0x118, a word at 0x150.
    file[0x2c0] = 2; put(file, 0x2c1, 0x100);
    file[0x2c5] = 0x18 | 1; file[0x2c6] = 4; file[0x2c7] = 0x34 | 3;
    return file;
}

ps2native::ElfImage program() {
    ps2native::ElfImage elf;
    elf.bytes.resize(0x400);
    elf.segments.push_back({0x100000, 0x100, 0x300, 0x300, 7});
    text(elf.bytes, 0x140, "SNR2");
    put(elf.bytes, 0x144, 0x1000a0); put(elf.bytes, 0x148, 2);
    put(elf.bytes, 0x14c, 0x1000c0); put(elf.bytes, 0x150, 2);
    put(elf.bytes, 0x1a0, 0x100020); put(elf.bytes, 0x1a4, 1u << 8 | 4u);  // a call into a module
    put(elf.bytes, 0x1ac, 0x100200); put(elf.bytes, 0x1b0, 1u << 8 | 2u);  // a data word
    put(elf.bytes, 0x1c0, 0x100100); put(elf.bytes, 0x1c4, 0x103110); elf.bytes[0x1ca] = 2;
    put(elf.bytes, 0x1cc, 0x100108); elf.bytes[0x1d6] = 1;
    text(elf.bytes, 0x200, "import");
    text(elf.bytes, 0x208, "stage");
    return elf;
}
} // namespace

int main() {
    try {
        constexpr std::uint32_t header = 0x1000000, code = header + 0x100;
        const auto tables = ps2native::read_snr_program(program());
        require(tables && tables->exports.size() == 1 && tables->exports.at("import") == 0x103110,
                "The program's exports were not read");
        require(tables->live.size() == 1 && tables->live[0].address == 0x100020 && tables->live[0].type == 4,
                "The program's call into a module is not live");
        require(!ps2native::read_snr_program(ps2native::ElfImage{}), "A program without tables loads modules");

        const auto file = module_file();
        auto packed = file;
        packed.resize(0x800);
        require(ps2native::snr_module_at(packed).size() == file.size(), "The module's extent was not read");
        const auto linked = ps2native::link_snr_module(file, header, *tables);
        const auto& found = linked.module;
        require(found.code.size() == 1 && found.code[0].address == code && found.code[0].size == 0x48,
                "The code does not end with the last function");
        const auto word = [&](std::uint32_t at) {
            return linked.text[at] | linked.text[at + 1] << 8 | linked.text[at + 2] << 16 | std::uint32_t(linked.text[at + 3]) << 24;
        };
        require(word(0) == (0x0c000000u | (header + 0x118) >> 2), "The module's own call was not linked");
        require(word(0x18) == (0x3c020000u | (header + 0x140) >> 16) && word(0x1c) == 0x24420140u,
                "The module's own address was not linked");
        require(found.functions == std::vector<std::uint32_t>{code, header + 0x118}, "Functions were missed");
        require(found.pointers == std::vector<std::uint32_t>{header + 0x118, header + 0x140}, "Function addresses were missed");
        require(found.live.size() == 1 && found.live[0].address == header + 0x108 && found.live[0].type == 4 &&
                found.imports == std::vector<std::uint32_t>{0x103110}, "The import was not kept live");
        require(found.relocated.size() == 3, "The loader's own rewrites were not recorded");

        std::vector<std::uint8_t> ram(0x4000);
        std::copy(file.begin(), file.end(), ram.begin() + 0x2000);
        require(ps2native::loaded_snr_code(ram, 0x80002118u) == std::vector<std::uint32_t>{0x2100}, "The loaded module was not found");
        require(ps2native::loaded_snr_code(ram, 0x2300).empty(), "An address past the module belongs to it");

        auto broken = file;
        put(broken, 0x120, 1);  // no instruction where the function goes on
        try {
            (void)ps2native::link_snr_module(broken, header, *tables);
            throw std::logic_error("A function that runs into data was accepted");
        } catch (const std::runtime_error&) {}
        std::cout << "PASS SNR2 module linking\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
