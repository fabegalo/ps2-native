#pragma once

namespace ps2native::host {
// Starts the SDL3 DualShock 2 input thread and registers it as the runtime's host pad source.
// Returns false (keeping the built-in raylib input) when SDL's gamepad subsystem is unavailable.
bool startSdlPad();
void stopSdlPad();
}
