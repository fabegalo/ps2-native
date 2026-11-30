#pragma once
#include <cstdint>
#include <istream>
#include <optional>

namespace ps2native::testing {
inline std::optional<uint16_t> readPadButtons(std::istream& input) {
    input >> std::ws;
    if (input.peek() == '-') return {};
    uint32_t buttons;
    if (!(input >> std::hex >> buttons) || buttons > 0xffffu) return {};
    input >> std::ws;
    if (!input.eof()) return {};
    return static_cast<uint16_t>(buttons);
}
}
