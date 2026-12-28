#include "ps2native/snr.hpp"

#include <algorithm>
#include <set>
#include <stdexcept>
#include <string_view>

namespace ps2native {
namespace {
constexpr std::uint32_t kHeaderSize = 0x40, kCode = 0x100, kPhysical = 0x1fffffffu, kNone = 0xffffffffu;

struct Bytes {
    std::span<const std::uint8_t> data;
    std::uint32_t u32(std::uint64_t at) const {
        if (at > data.size() || data.size() - at < 4) throw std::runtime_error("SNR2 table outside its file");
        return std::uint32_t(data[at]) | std::uint32_t(data[at + 1]) << 8 | std::uint32_t(data[at + 2]) << 16 |
               std::uint32_t(data[at + 3]) << 24;
    }
    std::uint8_t u8(std::uint64_t at) const {
        if (at >= data.size()) throw std::runtime_error("SNR2 table outside its file");
        return data[at];
    }
    std::string text(std::uint64_t at) const {
        std::string value;
        while (const char c = static_cast<char>(u8(at++))) value += c;
        return value;
    }
    bool magic(std::uint64_t at) const {
        return at + kHeaderSize <= data.size() && data[at] == 'S' && data[at + 1] == 'N' && data[at + 2] == 'R' &&
               (data[at + 3] == '1' || data[at + 3] == '2');
    }
};

// Header words.
enum : std::uint32_t { kRelocations = 0x04, kRelocationCount = 0x08, kSymbols = 0x0c, kSymbolCount = 0x10,
                       kStart = 0x18, kStop = 0x1c, kAlignment = 0x28, kSize = 0x2c, kOwnWords = 0x34 };
enum : std::uint8_t { kImported = 1 };  // symbol kinds: 1 is taken from another module or the program
enum : std::uint32_t { kWord = 2, kJump = 4, kHigh = 5, kLow = 6 };  // MIPS relocation types

// Words that hold the module's own addresses: a byte stream, each byte the distance from the last word with its kind in
// the low two bits, or a zero distance and a four-byte offset. Offset zero ends it.
struct OwnWord { std::uint32_t at, type; };
std::vector<OwnWord> own_words(const Bytes& file) {
    constexpr std::uint32_t types[] = {kLow, kHigh, kJump, kWord};
    std::vector<OwnWord> words;
    std::uint64_t in = file.u32(kOwnWords);
    if (!in) return words;
    for (std::uint32_t at = 0;;) {
        const auto code = file.u8(in++);
        if (code & 0xfcu) at += code & 0xfcu;
        else {
            at = file.u32(in);
            in += 4;
            if (!at) return words;
        }
        if (at < kHeaderSize || (at & 3u) || at > file.data.size() - 4) throw std::runtime_error("SNR2 own address is outside its file");
        words.push_back({at, types[code & 3u]});
    }
}

bool conditional(std::uint32_t word) {
    const auto op = word >> 26, rs = (word >> 21) & 31u, rt = (word >> 16) & 31u;
    return (op >= 4 && op <= 7) || (op >= 20 && op <= 23) || (op == 1 && rt != 24 && rt != 25) || ((op >= 16 && op <= 18) && rs == 8);
}
bool instruction(std::uint32_t word) {
    const auto op = word >> 26, low = word & 63u, rt = (word >> 16) & 31u;
    if (op == 0) {
        constexpr std::uint64_t valid = 0xDD50FFFF0FDFBFDDull;
        return (valid >> low & 1u) && (low != 8 || !(word & 0x001fffc0u));
    }
    if (op == 1) return rt <= 3 || (rt >= 16 && rt <= 19) || rt == 24 || rt == 25;
    constexpr std::uint64_t valid = 0xC2CAFFFFDFF7FFFFull;  // the opcodes of the R5900
    return valid >> op & 1u;
}

// The code reached from `entry` without calls: false when a path leaves [kCode, limit) or meets data.
bool follow(const Bytes& file, std::uint32_t entry, std::uint32_t limit, const std::map<std::uint32_t, std::uint32_t>& jumps,
            std::set<std::uint32_t>& reached) {
    std::set<std::uint32_t> path;
    std::vector<std::uint32_t> pending{entry};
    bool ends = false;
    const auto usable = [&](std::uint32_t at) { return !(at & 3u) && at >= kCode && at < limit && instruction(file.u32(at)); };
    while (!pending.empty()) {
        auto at = pending.back();
        pending.pop_back();
        for (; !path.contains(at) && !reached.contains(at); at += 4) {
            if (!usable(at)) return false;
            const auto word = file.u32(at);
            path.insert(at);
            const bool branch = conditional(word);
            if (branch) pending.push_back(at + 4 + static_cast<std::uint32_t>(std::int32_t(std::int16_t(word & 0xffffu)) * 4));
            const bool jump = word >> 26 == 2;
            const bool always = jump || (word >> 26 == 0 && (word & 63u) == 8) || (word >> 26 == 4 && !(word & 0x03ff0000u));
            if (!always) continue;
            if (!usable(at + 4)) return false;
            path.insert(at + 4);
            if (const auto target = jumps.find(at); jump && target != jumps.end()) pending.push_back(target->second);
            ends = true;
            break;
        }
        ends = ends || reached.contains(at);
    }
    reached.insert(path.begin(), path.end());
    return ends;
}
} // namespace

std::optional<SnrProgram> read_snr_program(const ElfImage& program) {
    for (const auto& segment : program.segments) {
        const Bytes file{std::span(program.bytes).subspan(segment.file_offset, segment.file_size)};
        const auto at = [&](std::uint32_t address) {
            return address >= segment.vaddr && address - segment.vaddr < segment.file_size ? address - segment.vaddr : kNone;
        };
        for (std::uint32_t header = 0; header + kHeaderSize <= file.data.size(); header += 4) {
            if (!file.magic(header)) continue;
            const auto symbols = at(file.u32(header + kSymbols)), relocations = at(file.u32(header + kRelocations));
            const auto symbolCount = file.u32(header + kSymbolCount), relocationCount = file.u32(header + kRelocationCount);
            if (symbols == kNone || !symbolCount || (relocations == kNone && relocationCount) ||
                file.data.size() - symbols < symbolCount * 12ull ||
                (relocationCount && file.data.size() - relocations < relocationCount * 12ull)) continue;
            SnrProgram found;
            for (std::uint32_t i = 0; i < symbolCount; ++i) {
                const auto symbol = symbols + i * 12;
                const auto name = at(file.u32(symbol));
                const auto kind = file.u8(symbol + 10);
                if (name != kNone && kind && kind != kImported) found.exports.emplace(file.text(name), file.u32(symbol + 4));
            }
            for (std::uint32_t i = 0; i < relocationCount; ++i) {
                const auto entry = relocations + i * 12;
                const auto type = file.u32(entry + 4) & 0xffu;
                if (type == kJump || type == kHigh || type == kLow)
                    found.live.push_back({file.u32(entry), static_cast<std::uint8_t>(type)});
            }
            std::sort(found.live.begin(), found.live.end(), [](const auto& a, const auto& b) { return a.address < b.address; });
            return found;
        }
    }
    return std::nullopt;
}

std::span<const std::uint8_t> snr_module_at(std::span<const std::uint8_t> data) {
    const Bytes file{data};
    if (!file.magic(0)) return {};
    const std::uint64_t size = file.u32(kSize), relocations = file.u32(kRelocations), symbols = file.u32(kSymbols);
    const auto alignment = file.u32(kAlignment);
    if (size <= kCode || size > data.size() || size > 0x01000000u || !alignment || (alignment & (alignment - 1)) ||
        relocations < kCode || relocations + file.u32(kRelocationCount) * 12ull > size ||
        symbols < kCode || symbols + file.u32(kSymbolCount) * 12ull > size || file.u32(kOwnWords) >= size) return {};
    return data.first(static_cast<std::size_t>(size));
}

LinkedXffModule link_snr_module(std::span<const std::uint8_t> data, std::uint32_t header, const SnrProgram& program) {
    if (snr_module_at(data).size() != data.size() || data.empty()) throw std::runtime_error("not an SNR2 module file");
    if (header & (Bytes{data}.u32(kAlignment) - 1)) throw std::runtime_error("SNR2 link address is not aligned");
    const Bytes file{data};
    for (auto at = kHeaderSize; at < kCode; at += 4)
        if (file.u32(at)) throw std::runtime_error("SNR2 module has an unknown layout");

    LinkedXffModule linked;
    auto& module = linked.module;
    module.header = header;
    const auto own = own_words(file);
    // The data starts at the first address word that is no instruction, at the latest: the linker puts code first.
    std::uint32_t limit = file.u32(kRelocations), last = 0;
    std::map<std::uint32_t, std::uint32_t> jumps;
    for (const auto& word : own) {
        if (word.type == kWord) limit = std::min(limit, word.at);
        else last = std::max(last, word.at);
        if (word.type == kJump) jumps.emplace(word.at, (file.u32(word.at) & 0x03ffffffu) << 2);
    }
    std::set<std::uint32_t> called;
    for (std::uint32_t i = 0; i < file.u32(kRelocationCount); ++i) {
        const auto entry = file.u32(kRelocations) + i * 12;
        const auto at = file.u32(entry), info = file.u32(entry + 4), type = info & 0xffu;
        if ((at & 3u) || at < kCode || (info >> 8) >= file.u32(kSymbolCount) ||
            (type != kWord && type != kJump && type != kHigh && type != kLow))
            throw std::runtime_error("SNR2 relocation entry is invalid");
        if (type == kWord) { limit = std::min(limit, at); continue; }
        last = std::max(last, at);
        module.live.push_back({at, static_cast<std::uint8_t>(type)});
        if (type != kJump) continue;
        const auto symbol = program.exports.find(file.text(file.u32(file.u32(kSymbols) + (info >> 8) * 12)));
        if (symbol != program.exports.end()) called.insert(symbol->second);
    }
    module.imports.assign(called.begin(), called.end());

    // Everything the module calls in itself is code, and so is what directly follows it and runs to a return.
    std::set<std::uint32_t> reached;
    std::vector<std::uint32_t> starts{file.u32(kStart), file.u32(kStop)};
    for (const auto& [site, target] : jumps) starts.push_back(target);
    for (const auto start : starts)
        if (start && !reached.contains(start) && !follow(file, start, limit, jumps, reached))
            throw std::runtime_error("SNR2 function at " + std::to_string(start) + " runs into data");
    if (reached.empty()) throw std::runtime_error("SNR2 module has no code");
    std::uint32_t end = *reached.rbegin() + 4;
    for (auto next = end;; next = end) {
        while (next < limit && !file.u32(next)) next += 4;
        if (next >= limit || !follow(file, next, limit, jumps, reached)) break;
        end = *reached.rbegin() + 4;
    }
    if (last >= end) throw std::runtime_error("SNR2 module relocates instructions outside its code");

    const auto inside = [&](std::uint32_t at) { return at >= kCode && at < end; };
    linked.text.assign(data.begin() + kCode, data.begin() + end);
    const auto put = [&](std::uint32_t at, std::uint32_t mask, std::uint32_t value) {
        const auto word = (file.u32(at) & ~mask) | (value & mask);
        for (int i = 0; i < 4; ++i) linked.text[at - kCode + i] = static_cast<std::uint8_t>(word >> (i * 8));
    };
    module.code.push_back({header + kCode, end - kCode});
    module.entry = header + file.u32(kStart);
    for (std::size_t i = 0; i < own.size(); ++i) {
        const auto [at, type] = own[i];
        const auto word = file.u32(at);
        std::uint32_t target = kNone;
        if (type == kWord) target = word;
        else if (type == kJump) put(at, 0x03ffffffu, (header + ((word & 0x03ffffffu) << 2)) >> 2);
        else if (type == kLow) put(at, 0xffffu, header + word);
        else {
            // A high half is completed by the next low half in the list.
            const auto low = std::find_if(own.begin() + static_cast<std::ptrdiff_t>(i), own.end(),
                                          [](const OwnWord& other) { return other.type == kLow; });
            if (low == own.end()) throw std::runtime_error("SNR2 high half has no low half");
            target = (word << 16) + static_cast<std::uint32_t>(std::int32_t(std::int16_t(file.u32(low->at) & 0xffffu)));
            put(at, 0xffffu, (header + target + 0x8000u) >> 16);
        }
        if (type != kWord) module.relocated.push_back({header + at, static_cast<std::uint8_t>(type)});
        if (target != kNone && !(target & 3u) && inside(target)) module.pointers.push_back(header + target);
    }
    for (const auto start : starts) if (start) module.functions.push_back(header + start);
    for (std::uint32_t i = 0; i < file.u32(kSymbolCount); ++i) {
        const auto symbol = file.u32(kSymbols) + i * 12;
        const auto value = file.u32(symbol + 4), kind = std::uint32_t(file.u8(symbol + 10));
        if (kind && kind != kImported && !(value & 3u) && inside(value)) module.functions.push_back(header + value);
    }
    for (auto& site : module.live) site.address += header;
    const auto unique = [](auto& list) {
        std::sort(list.begin(), list.end());
        list.erase(std::unique(list.begin(), list.end()), list.end());
    };
    unique(module.functions);
    unique(module.pointers);
    std::sort(module.live.begin(), module.live.end(), [](const auto& a, const auto& b) { return a.address < b.address; });
    return linked;
}

std::vector<std::uint32_t> loaded_snr_code(std::span<const std::uint8_t> ram, std::uint32_t target) {
    std::vector<std::uint32_t> found;
    const Bytes file{ram};
    target &= kPhysical;
    for (std::uint32_t at = 0; at + kCode <= ram.size() && at + kCode <= target; at += 4)
        if (ram[at] == 'S' && file.magic(at) && target - at < file.u32(at + kSize)) found.push_back(at + kCode);
    return found;
}
} // namespace ps2native
