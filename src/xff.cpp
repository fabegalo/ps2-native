#include "ps2native/xff.hpp"

#include <algorithm>
#include <stdexcept>
#include <string>
#include <string_view>

// Layout facts (header fields, 32-byte section headers, 28-byte REL descriptors) follow the
// xff2 description in volstants/recomp-ShadowOfTheColossus-pc Docs/XFF_FORMAT.md; this is an
// independent implementation that checks each table against the others before trusting it.
namespace ps2native {
namespace {
constexpr std::uint32_t kPhysical = 0x1fffffffu;

struct Ram {
    std::span<const std::uint8_t> bytes;
    std::uint32_t u32(std::uint64_t at) const {
        if (at > bytes.size() || bytes.size() - at < 4) throw std::runtime_error("xff2 table outside EE RAM");
        return std::uint32_t(bytes[at]) | std::uint32_t(bytes[at + 1]) << 8 |
               std::uint32_t(bytes[at + 2]) << 16 | std::uint32_t(bytes[at + 3]) << 24;
    }
    std::uint16_t u16(std::uint64_t at) const {
        if (at > bytes.size() || bytes.size() - at < 2) throw std::runtime_error("xff2 table outside EE RAM");
        return std::uint16_t(bytes[at] | bytes[at + 1] << 8);
    }
    std::uint8_t u8(std::uint64_t at) const {
        if (at >= bytes.size()) throw std::runtime_error("xff2 table outside EE RAM");
        return bytes[at];
    }
};

LoadedXffModule read_module(const Ram& ram, std::uint32_t header) {
    // Pointer fields 0x20..0x48 are rebased by the loader to header + the file offsets kept at 0x50..0x6c.
    constexpr std::uint32_t pointers[] = {0x20, 0x28, 0x2c, 0x30, 0x34, 0x3c, 0x44, 0x48};
    for (std::uint32_t i = 0; i < 8; ++i)
        if ((ram.u32(header + pointers[i]) & kPhysical) != header + ram.u32(header + 0x50 + i * 4))
            throw std::runtime_error("xff2 header pointers disagree with its file offsets");
    const std::uint64_t sections = header + ram.u32(header + 0x5c), symbols = header + ram.u32(header + 0x54),
        relocations = header + ram.u32(header + 0x64);
    const auto sectionCount = ram.u32(header + 0x40), symbolCount = ram.u32(header + 0x24),
        relocationCount = ram.u32(header + 0x38);
    if (sectionCount == 0 || sectionCount > 256 || symbolCount > 0x100000 || relocationCount > 4096)
        throw std::runtime_error("xff2 table counts are out of range");

    LoadedXffModule module;
    module.header = header;
    module.entry = ram.u32(header + 0x10) & kPhysical;
    std::vector<std::uint32_t> base(sectionCount), size(sectionCount);
    std::vector<bool> code(sectionCount);
    const std::uint64_t nameIndex = header + ram.u32(header + 0x68), names = header + ram.u32(header + 0x6c);
    const auto named = [&](std::uint32_t section, std::string_view wanted) {
        const auto name = names + ram.u32(nameIndex + section * 4ull);
        for (std::size_t i = 0; i <= wanted.size(); ++i)
            if (ram.u8(name + i) != (i < wanted.size() ? static_cast<std::uint8_t>(wanted[i]) : 0u)) return false;
        return true;
    };
    for (std::uint32_t i = 0; i < sectionCount; ++i) {
        const auto at = sections + i * 32ull;
        base[i] = ram.u32(at) & kPhysical;
        size[i] = ram.u32(at + 8);
        // The file keeps no ELF section flags; EE code lives in PROGBITS .text (.vutext is VU code).
        code[i] = ram.u32(at + 16) == 1 && size[i] != 0 && named(i, ".text");
        if (!code[i]) continue;
        if ((base[i] & 3u) || (size[i] & 3u) || std::uint64_t(base[i]) + size[i] > ram.bytes.size())
            throw std::runtime_error("xff2 code section is outside EE RAM");
        module.code.push_back({base[i], size[i]});
    }
    if (module.code.empty()) throw std::runtime_error("xff2 module has no executable section");
    const auto inCode = [&](std::uint32_t address) {
        return std::any_of(module.code.begin(), module.code.end(), [&](const auto& s) {
            return address >= s.address && address - s.address < s.size; });
    };
    if (!inCode(module.entry)) throw std::runtime_error("xff2 entry is outside its executable sections");

    const auto symbol = [&](std::uint32_t index) { return symbols + index * 16ull; };
    for (std::uint32_t i = 0; i < symbolCount; ++i) {
        const auto shndx = ram.u16(symbol(i) + 14);
        if ((ram.u8(symbol(i) + 12) & 0xfu) != 2) continue;  // STT_FUNC
        // Elf32_Sym is st_name, st_value, st_size, st_info; in RAM the loader has made st_value absolute.
        const auto value = ram.u32(symbol(i) + 4) & kPhysical;
        if (shndx == 0xfff1u) {  // SHN_ABS
            if (value & 3u) throw std::runtime_error("xff2 imported function is not word aligned");
            module.imports.push_back(value);
            continue;
        }
        if (shndx >= sectionCount || !code[shndx]) continue;
        if (value - base[shndx] >= size[shndx] || (value & 3u))
            throw std::runtime_error("xff2 function symbol " + std::to_string(i) + " at " + std::to_string(value) +
                " is outside its section " + std::to_string(shndx));
        module.functions.push_back(value);
    }
    std::sort(module.functions.begin(), module.functions.end());
    module.functions.erase(std::unique(module.functions.begin(), module.functions.end()), module.functions.end());
    std::sort(module.imports.begin(), module.imports.end());
    module.imports.erase(std::unique(module.imports.begin(), module.imports.end()), module.imports.end());

    const auto takeAddress = [&](std::uint32_t value) {
        value &= kPhysical;
        if (!(value & 3u) && inCode(value)) module.pointers.push_back(value);
    };
    for (std::uint32_t i = 0; i < relocationCount; ++i) {
        const auto at = relocations + i * 28ull;
        const auto type = ram.u32(at), count = ram.u32(at + 4), target = ram.u32(at + 8);
        if (type != 9 || target >= sectionCount || count > 0x400000)
            throw std::runtime_error("xff2 relocation descriptor is not a REL table");
        const std::uint64_t entries = header + ram.u32(at + 20);
        std::uint32_t hiSymbol = 0, hiWord = 0;
        bool hiPending = false;
        for (std::uint32_t j = 0; j < count; ++j) {
            const auto offset = ram.u32(entries + j * 8ull), info = ram.u32(entries + j * 8ull + 4);
            const auto kind = info & 0xffu, index = info >> 8;
            if (offset >= size[target] || index >= symbolCount || (kind != 2 && kind != 4 && kind != 5 && kind != 6))
                throw std::runtime_error("xff2 relocation entry is invalid");
            // Only symbols of the module's own sections are fixed at load; undefined and absolute ones
            // (the program it links against) are bound by name and may be rebound later.
            const auto shndx = index ? ram.u16(symbol(index) + 14) : 0u;
            const bool defined = shndx != 0 && shndx < sectionCount;
            const std::uint64_t site = std::uint64_t(base[target]) + offset;
            // Defined relocations were applied by the loader, so the words in RAM hold final addresses.
            if (defined && site + 4 <= ram.bytes.size() && !(site & 3u)) {
                if (kind == 2) takeAddress(ram.u32(site));
                else if (code[target] && kind == 5) { hiSymbol = index; hiWord = ram.u32(site); hiPending = true; }
                else if (code[target] && kind == 6 && hiPending && index == hiSymbol)
                    takeAddress((hiWord << 16) + std::uint32_t(std::int32_t(std::int16_t(ram.u32(site) & 0xffffu))));
            }
            if (code[target] && defined) {
                if (offset & 3u) throw std::runtime_error("xff2 relocation in code is not word aligned");
                module.relocated.push_back({base[target] + offset, static_cast<std::uint8_t>(kind)});
            }
            if (!code[target] || defined) continue;  // imports in code are rewritten whenever the game relinks
            if (kind == 2 || (offset & 3u)) throw std::runtime_error("xff2 import relocates a data word in code");
            module.live.push_back({base[target] + offset, static_cast<std::uint8_t>(kind)});
        }
    }
    std::sort(module.pointers.begin(), module.pointers.end());
    module.pointers.erase(std::unique(module.pointers.begin(), module.pointers.end()), module.pointers.end());
    std::sort(module.live.begin(), module.live.end(), [](const auto& a, const auto& b) { return a.address < b.address; });
    for (std::size_t i = 1; i < module.live.size(); ++i)
        if (module.live[i].address == module.live[i - 1].address && module.live[i].type != module.live[i - 1].type)
            throw std::runtime_error("xff2 import site has conflicting relocation types");
    module.live.erase(std::unique(module.live.begin(), module.live.end(),
        [](const auto& a, const auto& b) { return a.address == b.address; }), module.live.end());
    std::sort(module.relocated.begin(), module.relocated.end(), [](const auto& a, const auto& b) { return a.address < b.address; });
    module.relocated.erase(std::unique(module.relocated.begin(), module.relocated.end(),
        [](const auto& a, const auto& b) { return a.address == b.address; }), module.relocated.end());
    return module;
}

struct Writable {
    std::vector<std::uint8_t>& bytes;
    void put(std::uint64_t at, std::uint32_t value) {
        if (at > bytes.size() || bytes.size() - at < 4) throw std::runtime_error("xff2 table outside its file");
        for (int i = 0; i < 4; ++i) bytes[at + i] = static_cast<std::uint8_t>(value >> (i * 8));
    }
};
} // namespace

LinkedXffModule link_xff_file(std::span<const std::uint8_t> file, std::uint32_t header) {
    constexpr std::size_t kRam = 0x02000000u;
    if (file.size() < 0x70 || file[0] != 'x' || file[1] != 'f' || file[2] != 'f' || file[3] != '2')
        throw std::runtime_error("not an xff2 module file");
    if ((header & 63u) || header >= kRam || kRam - header < file.size())
        throw std::runtime_error("xff2 link address leaves no room for the file");
    std::vector<std::uint8_t> bytes(kRam);
    std::copy(file.begin(), file.end(), bytes.begin() + header);
    const Ram ram{bytes};
    Writable out{bytes};
    const std::uint64_t fileEnd = std::uint64_t(header) + file.size();
    const auto inFile = [&](std::uint64_t at, std::uint64_t size) { return at >= header && at <= fileEnd && fileEnd - at >= size; };

    constexpr std::uint32_t pointers[] = {0x20, 0x28, 0x2c, 0x30, 0x34, 0x3c, 0x44, 0x48};
    for (std::uint32_t i = 0; i < 8; ++i) out.put(header + pointers[i], header + ram.u32(header + 0x50 + i * 4));
    const std::uint64_t sections = header + ram.u32(header + 0x5c), symbols = header + ram.u32(header + 0x54),
        relocations = header + ram.u32(header + 0x64);
    const auto sectionCount = ram.u32(header + 0x40), symbolCount = ram.u32(header + 0x24),
        relocationCount = ram.u32(header + 0x38);
    if (sectionCount == 0 || sectionCount > 256 || symbolCount > 0x100000 || relocationCount > 4096 ||
        !inFile(sections, sectionCount * 32ull) || !inFile(symbols, symbolCount * 16ull) ||
        !inFile(relocations, relocationCount * 28ull))
        throw std::runtime_error("xff2 file tables are out of range");

    // The loader keeps PROGBITS data where the file has it and allocates NOBITS after the file.
    std::vector<std::uint32_t> base(sectionCount);
    std::uint64_t end = (fileEnd + 63u) & ~std::uint64_t(63u);
    std::uint32_t text = 0;
    for (std::uint32_t i = 0; i < sectionCount; ++i) {
        const auto at = sections + i * 32ull;
        const auto filePointer = ram.u32(at + 4), size = ram.u32(at + 8), type = ram.u32(at + 16);
        const auto alignment = std::max<std::uint32_t>(ram.u32(at + 12), 1u);
        if (filePointer && size) {
            const auto offset = ram.u32(at + 28);
            if (!inFile(std::uint64_t(header) + offset, size)) throw std::runtime_error("xff2 section is outside its file");
            base[i] = header + offset;
            if (type == 1 && !text) text = base[i];
        } else if (type == 8 && size) {
            if (alignment & (alignment - 1)) throw std::runtime_error("xff2 section alignment is not a power of two");
            end = (end + alignment - 1) & ~std::uint64_t(alignment - 1);
            base[i] = static_cast<std::uint32_t>(end);
            end += size;
            if (end > kRam) throw std::runtime_error("xff2 sections do not fit in EE RAM");
        }
        out.put(at, base[i]);
    }
    if (!text) throw std::runtime_error("xff2 file has no executable section");
    out.put(header + 0x10, text + ram.u32(header + 0x10));

    const auto symbol = [&](std::uint32_t index) { return symbols + index * 16ull; };
    const auto section = [&](std::uint32_t index) { return ram.u16(symbol(index) + 14); };
    for (std::uint32_t i = 0; i < symbolCount; ++i)
        if (section(i) != 0 && section(i) < sectionCount) out.put(symbol(i) + 4, ram.u32(symbol(i) + 4) + base[section(i)]);

    // REL entries keep their addend in place. A HI16 waits for the LO16 that completes its addend.
    for (std::uint32_t i = 0; i < relocationCount; ++i) {
        const auto at = relocations + i * 28ull;
        const auto type = ram.u32(at), count = ram.u32(at + 4), target = ram.u32(at + 8);
        const std::uint64_t entries = header + ram.u32(at + 20);
        if (type != 9 || target >= sectionCount || !inFile(entries, count * 8ull))
            throw std::runtime_error("xff2 relocation descriptor is not a REL table");
        std::vector<std::uint64_t> pendingHi;
        for (std::uint32_t j = 0; j < count; ++j) {
            const auto offset = ram.u32(entries + j * 8ull), info = ram.u32(entries + j * 8ull + 4);
            const auto kind = info & 0xffu, index = info >> 8;
            if (index >= symbolCount) throw std::runtime_error("xff2 relocation names no symbol");
            const auto shndx = index ? section(index) : 0u;
            if (shndx == 0 || shndx >= sectionCount) continue;  // imports: the game binds them at run time
            const std::uint64_t site = std::uint64_t(base[target]) + offset;
            if (!base[target] || (site & 3u) || site + 4 > kRam) throw std::runtime_error("xff2 relocation site is invalid");
            const auto value = ram.u32(symbol(index) + 4), word = ram.u32(site);
            if (kind == 2) out.put(site, word + value);
            else if (kind == 4)
                out.put(site, (word & 0xfc000000u) | ((((word & 0x3ffffffu) << 2) + value) >> 2 & 0x3ffffffu));
            else if (kind == 5) pendingHi.push_back(site);
            else if (kind == 6) {
                const auto low = static_cast<std::uint32_t>(std::int32_t(std::int16_t(word & 0xffffu)));
                for (const auto hi : pendingHi) {
                    const auto full = ((ram.u32(hi) & 0xffffu) << 16) + low + value;
                    out.put(hi, (ram.u32(hi) & 0xffff0000u) | (((full + 0x8000u) >> 16) & 0xffffu));
                }
                pendingHi.clear();
                out.put(site, (word & 0xffff0000u) | ((low + value) & 0xffffu));
            } else throw std::runtime_error("xff2 relocation type is unsupported");
        }
    }

    LinkedXffModule linked{read_module(ram, header), {}};
    if (linked.module.code.size() != 1) throw std::runtime_error("xff2 file has several executable sections");
    const auto& code = linked.module.code.front();
    linked.text.assign(bytes.begin() + code.address, bytes.begin() + code.address + code.size);
    return linked;
}

std::optional<LoadedXffModule> find_loaded_xff(std::span<const std::uint8_t> bytes, std::uint32_t entry) {
    const Ram ram{bytes};
    entry &= kPhysical;
    std::optional<LoadedXffModule> found;
    for (std::size_t at = 0; at + 0x70 <= bytes.size(); at += 4) {
        if (bytes[at] != 'x' || bytes[at + 1] != 'f' || bytes[at + 2] != 'f' || bytes[at + 3] != '2' ||
            (ram.u32(at + 0x10) & kPhysical) != entry)
            continue;
        if (found) throw std::runtime_error("several xff2 modules claim the same entry");
        found = read_module(ram, static_cast<std::uint32_t>(at));
    }
    return found;
}
} // namespace ps2native
