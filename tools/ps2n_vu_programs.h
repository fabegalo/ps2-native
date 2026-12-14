// VU programs the game executable met without a translation (vu/programs.txt) and their grouping for the
// offline VU recompiler. A record is "<unit> <lo> <pc> <state> <words>": unit 0 (VU0) or 1 (VU1), the region
// start and the entry PC in hex, the encoded pipeline state at entry in hex ("-" when settled), and the
// region's words in hex as they sit in micro memory. Shared by ps2n and the game executable.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace ps2n_vu {

struct Record {
    uint32_t unit = 0;
    uint32_t lo = 0;
    uint32_t pc = 0;
    std::string state;
    std::vector<uint32_t> words;
};

inline std::string record_line(uint32_t unit, uint32_t lo, uint32_t pc, const std::string& state, const uint8_t* code,
                               uint32_t bytes) {
    char text[12];
    std::string line = std::to_string(unit);
    std::snprintf(text, sizeof text, " %x %x ", lo, pc);
    line += text;
    if (state.empty()) line += '-';
    for (const char byte : state) {
        std::snprintf(text, sizeof text, "%02x", static_cast<unsigned>(static_cast<uint8_t>(byte)));
        line += text;
    }
    line += ' ';
    for (uint32_t index = 0; index < bytes / 4u; ++index) {
        uint32_t word = 0;
        std::memcpy(&word, code + index * 4u, 4);
        std::snprintf(text, sizeof text, "%08x", word);
        line += text;
    }
    return line + '\n';
}

inline bool is_hex(const std::string& text) {
    return !text.empty() && text.find_first_not_of("0123456789abcdef") == std::string::npos;
}

inline Record parse_line(const std::string& line) {
    std::istringstream fields(line);
    std::string unit, lo, pc, state, words;
    if (!(fields >> unit >> lo >> pc >> state >> words) || (unit != "0" && unit != "1") || !is_hex(lo) || lo.size() > 4 ||
        !is_hex(pc) || pc.size() > 4 || (state != "-" && (!is_hex(state) || state.size() % 2 || state.size() > 1024)) ||
        !is_hex(words) || words.size() % 16)
        throw std::runtime_error("Invalid VU program record");
    Record record;
    record.unit = unit == "1" ? 1u : 0u;
    record.lo = static_cast<uint32_t>(std::stoul(lo, nullptr, 16));
    record.pc = static_cast<uint32_t>(std::stoul(pc, nullptr, 16));
    const uint32_t size = record.unit ? 0x4000u : 0x1000u;
    if (record.lo % 8 || record.pc % 8 || record.pc < record.lo || record.lo + words.size() / 2 > size ||
        record.pc + 8 > record.lo + words.size() / 2)
        throw std::runtime_error("Invalid VU program address");
    if (state != "-")
        for (size_t offset = 0; offset < state.size(); offset += 2)
            record.state.push_back(static_cast<char>(std::stoul(state.substr(offset, 2), nullptr, 16)));
    for (size_t offset = 0; offset < words.size(); offset += 8)
        record.words.push_back(static_cast<uint32_t>(std::stoul(words.substr(offset, 8), nullptr, 16)));
    return record;
}

// Records of one program: the same unit and words, wherever they were loaded; entries as offsets in the region.
struct Program {
    uint32_t unit = 0;
    uint32_t lo = 0;
    std::vector<uint32_t> words;
    std::vector<std::pair<uint32_t, std::string>> entries; // offset, state
};

inline std::vector<Program> group(const std::vector<Record>& records) {
    std::map<std::pair<uint32_t, std::vector<uint32_t>>, size_t> index;
    std::vector<Program> programs;
    for (const auto& record : records) {
        auto [it, added] = index.emplace(std::make_pair(record.unit, record.words), programs.size());
        if (added) programs.push_back({record.unit, record.lo, record.words, {}});
        auto& program = programs[it->second];
        const std::pair<uint32_t, std::string> entry{record.pc - record.lo, record.state};
        bool known = false;
        for (const auto& existing : program.entries) known = known || existing == entry;
        if (!known) program.entries.push_back(entry);
    }
    return programs;
}

}  // namespace ps2n_vu
