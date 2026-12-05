#pragma once
#include <cstdint>
#include <istream>
#include <optional>
#include "Kernel/Stubs/Pad.h"

namespace ps2native::testing {
inline void applyPadButtons(std::optional<uint16_t> buttons, bool keepConnected = false) {
    if (!buttons || (*buttons == 0xffffu && !keepConnected))
        ps2_stubs::clearPadOverrideState();
    else
        ps2_stubs::setPadOverrideState(*buttons, 0x80, 0x80, 0x80, 0x80);
}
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
