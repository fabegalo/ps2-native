#pragma once
#include <cstdint>
#include <istream>
#include <optional>
#include "Kernel/Stubs/Pad.h"

namespace ps2native::testing {
struct PadInput {
    uint16_t buttons = 0xffff;
    uint8_t lx = 0x80, ly = 0x80, rx = 0x80, ry = 0x80;
    bool operator==(const PadInput&) const = default;
};

inline void applyPadInput(std::optional<PadInput> state, bool keepConnected = false) {
    if (!state || (*state == PadInput{} && !keepConnected))
        ps2_stubs::clearPadOverrideState();
    else
        ps2_stubs::setPadOverrideState(state->buttons, state->lx, state->ly, state->rx, state->ry);
}

// PS2N_TEST_PAD_INPUT: active-low buttons, optionally followed by LX LY RX RY, all hex.
inline std::optional<PadInput> readPadInput(std::istream& input) {
    input >> std::ws >> std::hex;
    PadInput state;
    if (input.peek() == '-' || !(input >> state.buttons)) return {};
    input >> std::ws;
    if (input.eof()) return state;
    for (auto* axis : {&state.lx, &state.ly, &state.rx, &state.ry}) {
        unsigned value;
        if (input.peek() == '-' || input.peek() == '+' || !(input >> value) || value > 0xffu) return {};
        *axis = static_cast<uint8_t>(value);
        input >> std::ws;
    }
    if (!input.eof()) return {};
    return state;
}
}
