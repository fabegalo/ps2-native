#include "ps2native/xff.hpp"
#include <array>
#include <iostream>
#include <stdexcept>
#include <vector>

// A synthetic xff2 module as the game's loader leaves it in EE RAM: header pointers and
// symbol values already absolute. No game data.
namespace {
void put(std::vector<std::uint8_t>& ram, std::size_t at, std::uint32_t value, unsigned size = 4) {
    for (unsigned i = 0; i < size; ++i) ram.at(at + i) = static_cast<std::uint8_t>(value >> (8 * i));
}
void require(bool value, const char* reason) { if (!value) throw std::runtime_error(reason); }

constexpr std::uint32_t header = 0x1000, text = 0x2000, data = 0x3000;
std::vector<std::uint8_t> loaded(std::uint32_t functionValue) {
    std::vector<std::uint8_t> ram(0x4000);
    ram[header] = 'x'; ram[header + 1] = 'f'; ram[header + 2] = 'f'; ram[header + 3] = '2';
    put(ram, header + 0x10, text);  // entry
    // Pointer fields and the file offsets the loader rebased them from.
    constexpr std::uint32_t fields[] = {0x20, 0x28, 0x2c, 0x30, 0x34, 0x3c, 0x44, 0x48},
        offsets[] = {0x80, 0x100, 0x180, 0x200, 0x280, 0x300, 0x340, 0x360};
    for (int i = 0; i < 8; ++i) {
        put(ram, header + 0x50 + i * 4, offsets[i]);
        put(ram, header + fields[i], 0x80000000u | (header + offsets[i]));  // kseg0 alias
    }
    put(ram, header + 0x24, 3);  // symbols
    put(ram, header + 0x38, 2);  // relocation tables
    put(ram, header + 0x40, 3);  // sections: null, .text, .data
    put(ram, header + 0x200 + 32 + 0, text);
    put(ram, header + 0x200 + 32 + 8, 0x100);
    put(ram, header + 0x200 + 32 + 16, 1);  // PROGBITS
    put(ram, header + 0x200 + 64 + 0, data);
    put(ram, header + 0x200 + 64 + 8, 0x100);
    put(ram, header + 0x200 + 64 + 16, 1);
    put(ram, header + 0x340 + 4, 1);
    put(ram, header + 0x340 + 8, 7);
    const char names[] = ".text\0.data";
    for (std::size_t i = 0; i < sizeof names; ++i) ram[header + 0x361 + i] = static_cast<std::uint8_t>(names[i]);
    // Relocations the loader already applied against function symbol 1: a data word holding a
    // code address (a vtable slot) and a lui/addiu pair in code building another one.
    put(ram, header + 0x300, 9); put(ram, header + 0x304, 1); put(ram, header + 0x308, 2); put(ram, header + 0x314, 0x3a0);
    put(ram, header + 0x3a0, 0x10); put(ram, header + 0x3a4, 1u << 8 | 2u);
    put(ram, data + 0x10, 0x80000000u | (text + 0x80));
    put(ram, header + 0x31c, 9); put(ram, header + 0x320, 2); put(ram, header + 0x324, 1); put(ram, header + 0x330, 0x3c0);
    put(ram, header + 0x3c0, 0x20); put(ram, header + 0x3c4, 1u << 8 | 5u);
    put(ram, header + 0x3c8, 0x24); put(ram, header + 0x3cc, 1u << 8 | 6u);
    put(ram, text + 0x20, 0x3c020000u | ((text + 0xc0) >> 16));
    put(ram, text + 0x24, 0x24420000u | ((text + 0xc0) & 0xffffu));
    const auto symbol = header + 0x100 + 16;
    put(ram, symbol, 0x7fff);  // st_name: a string offset larger than the section
    put(ram, symbol + 4, functionValue);
    ram[symbol + 12] = 0x12;  // STB_GLOBAL | STT_FUNC
    put(ram, symbol + 14, 1, 2);
    put(ram, symbol + 16 + 4, 0x103110);  // a function of the program the module links against
    ram[symbol + 16 + 12] = 0x12;
    put(ram, symbol + 16 + 14, 0xfff1, 2);  // SHN_ABS
    return ram;
}

// The same kind of module as its file on disc: offsets instead of addresses, addends in place.
std::vector<std::uint8_t> file() {
    std::vector<std::uint8_t> bytes(0x600);
    bytes[0] = 'x'; bytes[1] = 'f'; bytes[2] = 'f'; bytes[3] = '2';
    constexpr std::uint32_t fields[] = {0x20, 0x28, 0x2c, 0x30, 0x34, 0x3c, 0x44, 0x48},
        offsets[] = {0x80, 0x100, 0x180, 0x200, 0x280, 0x300, 0x340, 0x360};
    for (int i = 0; i < 8; ++i) {
        put(bytes, 0x50 + i * 4, offsets[i]);
        put(bytes, fields[i], 0x40000000u | offsets[i]);
    }
    put(bytes, 0x24, 4);  // symbols
    put(bytes, 0x38, 2);  // relocation tables
    put(bytes, 0x40, 4);  // sections: null, .text, .data, .bss
    const auto section = [&](std::uint32_t index, std::uint32_t offset, std::uint32_t type, std::uint32_t name) {
        const auto at = 0x200 + index * 32;
        if (type == 1) { put(bytes, at + 4, 0x40000000u | offset); put(bytes, at + 28, offset); }
        put(bytes, at + 8, type == 8 ? 0x40 : 0x100);
        put(bytes, at + 12, 16);
        put(bytes, at + 16, type);
        put(bytes, 0x340 + index * 4, name);
    };
    section(1, 0x400, 1, 1); section(2, 0x500, 1, 7); section(3, 0, 8, 13);
    const char names[] = "\0.text\0.data\0.bss";
    for (std::size_t i = 0; i < sizeof names; ++i) bytes[0x360 + i] = static_cast<std::uint8_t>(names[i]);
    const auto symbol = [&](std::uint32_t index, std::uint32_t value, std::uint8_t info, std::uint16_t shndx) {
        put(bytes, 0x100 + index * 16 + 4, value);
        bytes[0x100 + index * 16 + 12] = info;
        put(bytes, 0x100 + index * 16 + 14, shndx, 2);
    };
    symbol(1, 0x40, 0x12, 1);       // a function, section-relative
    symbol(2, 0, 0x12, 0xfff1);     // an import the game binds by name
    symbol(3, 0, 0x03, 3);          // .bss section symbol
    const auto table = [&](std::uint32_t index, std::uint32_t target, std::uint32_t at,
                           std::initializer_list<std::array<std::uint32_t, 3>> entries) {
        const auto descriptor = 0x300 + index * 28;
        put(bytes, descriptor, 9); put(bytes, descriptor + 4, static_cast<std::uint32_t>(entries.size()));
        put(bytes, descriptor + 8, target); put(bytes, descriptor + 20, at);
        for (const auto& [offset, sym, kind] : entries) { put(bytes, at, offset); put(bytes, at + 4, sym << 8 | kind); at += 8; }
    };
    table(0, 2, 0x3a0, {{0x10, 1, 2}});
    table(1, 1, 0x3c0, {{0x20, 1, 5}, {0x24, 1, 6}, {0x28, 3, 5}, {0x2c, 3, 6}, {0x30, 1, 4}, {0x38, 2, 4}});
    put(bytes, 0x500 + 0x10, 0x40);                // vtable slot: function + 0x40
    put(bytes, 0x400 + 0x20, 0x3c020000u);         // lui/addiu: function + 0x80
    put(bytes, 0x400 + 0x24, 0x24420080u);
    put(bytes, 0x400 + 0x28, 0x3c030000u);         // lui/lw of .bss + 0x18
    put(bytes, 0x400 + 0x2c, 0x8c640018u);
    put(bytes, 0x400 + 0x30, 0x0c000000u);         // jal function
    put(bytes, 0x400 + 0x38, 0x0c000000u);         // jal import
    return bytes;
}
} // namespace

int main() {
    try {
        const auto ram = loaded(0x80000000u | (text + 0x40));
        const auto module = ps2native::find_loaded_xff(ram, text);
        require(module && module->header == header && module->entry == text, "module not found by its entry");
        require(module->code.size() == 1 && module->code[0].address == text && module->code[0].size == 0x100,
            "code section");
        require(module->functions == std::vector<std::uint32_t>{text + 0x40}, "function read from st_value");
        require(module->imports == std::vector<std::uint32_t>{0x103110}, "absolute function import");
        require(module->pointers == std::vector<std::uint32_t>{text + 0x80, text + 0xc0},
            "code addresses taken by a relocated data word and a lui/addiu pair");
        require(!ps2native::find_loaded_xff(ram, text + 4), "a non-entry address matched");
        bool rejected = false;
        try { (void)ps2native::find_loaded_xff(loaded(text + 0x100), text); }
        catch (const std::runtime_error&) { rejected = true; }
        require(rejected, "a function outside its section was accepted");

        constexpr std::uint32_t at = 0x10000, linkedText = at + 0x400, bss = at + 0x600;
        const auto linked = ps2native::link_xff_file(file(), at);
        const auto& placed = linked.module;
        require(placed.code.size() == 1 && placed.code[0].address == linkedText && linked.text.size() == 0x100,
            "linked code section at header + file offset");
        require(placed.functions == std::vector<std::uint32_t>{linkedText + 0x40}, "linked function symbol");
        require(placed.pointers == std::vector<std::uint32_t>{linkedText + 0x80, linkedText + 0xc0},
            "linked data word and lui/addiu pair");
        require(placed.live.size() == 1 && placed.live[0].address == linkedText + 0x38 && placed.live[0].type == 4,
            "the import call stays live");
        const std::uint32_t relocated[][2] = {{0x20, 5}, {0x24, 6}, {0x28, 5}, {0x2c, 6}, {0x30, 4}};
        require(placed.relocated.size() == 5, "relocated words in code");
        for (std::size_t i = 0; i < 5; ++i)
            require(placed.relocated[i].address == linkedText + relocated[i][0] && placed.relocated[i].type == relocated[i][1],
                "relocated word address and type");
        const auto word = [&](std::uint32_t offset) {
            return std::uint32_t(linked.text[offset]) | std::uint32_t(linked.text[offset + 1]) << 8 |
                   std::uint32_t(linked.text[offset + 2]) << 16 | std::uint32_t(linked.text[offset + 3]) << 24;
        };
        require(word(0x28) == (0x3c030000u | ((bss + 0x18 + 0x8000) >> 16)) &&
                word(0x2c) == (0x8c640000u | ((bss + 0x18) & 0xffffu)), "HI16/LO16 against .bss after the file");
        require(word(0x30) == (0x0c000000u | (linkedText + 0x40) >> 2), "call linked to its function");
        require(word(0x38) == 0x0c000000u, "import left as the file has it");
        rejected = false;
        try { (void)ps2native::link_xff_file(std::vector<std::uint8_t>(0x80), at); }
        catch (const std::runtime_error&) { rejected = true; }
        require(rejected, "a file without the xff2 magic was linked");
    } catch (const std::exception& error) {
        std::cerr << "xff tests failed: " << error.what() << '\n';
        return 1;
    }
    std::cout << "xff tests passed\n";
    return 0;
}
