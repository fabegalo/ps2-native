// SDL3 is the approved host input boundary (maintainer decision 2026-11-17): it reads DualShock 2
// buttons, sticks, analog pressure and rumble for ports 1-2; DS2 packets remain owned by the runtime.
#include "sdl_pad.h"
#include "runtime/ps2_pad_host.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

namespace {
constexpr SDL_GamepadButton kButtons[16] = {
    SDL_GAMEPAD_BUTTON_BACK, SDL_GAMEPAD_BUTTON_LEFT_STICK, SDL_GAMEPAD_BUTTON_RIGHT_STICK, SDL_GAMEPAD_BUTTON_START,
    SDL_GAMEPAD_BUTTON_DPAD_UP, SDL_GAMEPAD_BUTTON_DPAD_RIGHT, SDL_GAMEPAD_BUTTON_DPAD_DOWN, SDL_GAMEPAD_BUTTON_DPAD_LEFT,
    SDL_GAMEPAD_BUTTON_INVALID, SDL_GAMEPAD_BUTTON_INVALID, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER,
    SDL_GAMEPAD_BUTTON_NORTH, SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_WEST};
// Packet pressure order (right, left, up, down, triangle, circle, cross, square, L1, R1, L2, R2) as button bits.
constexpr unsigned kPressureBits[12] = {5, 7, 4, 6, 12, 13, 14, 15, 10, 11, 8, 9};

struct Port {
    bool connected = false;
    PS2HostPadState state;
};

std::mutex g_lock;
Port g_ports[2];
std::atomic<uint16_t> g_rumble[2]{};  // small << 8 | large
std::atomic<bool> g_run{false};
std::thread g_thread;

void readPad(SDL_Gamepad* pad, const std::vector<SDL_GamepadBinding>& bindings, PS2HostPadState& p) {
    p = {};
    uint16_t analog = 0;
    for (unsigned bit = 0; bit < 16; ++bit)
        if (kButtons[bit] != SDL_GAMEPAD_BUTTON_INVALID && SDL_GetGamepadButton(pad, kButtons[bit]))
            p.buttons &= static_cast<uint16_t>(~(1u << bit));
    constexpr SDL_GamepadAxis axes[4] = {SDL_GAMEPAD_AXIS_RIGHTX, SDL_GAMEPAD_AXIS_RIGHTY, SDL_GAMEPAD_AXIS_LEFTX, SDL_GAMEPAD_AXIS_LEFTY};
    for (unsigned i = 0; i < 4; ++i)
        if (SDL_GamepadHasAxis(pad, axes[i]))
            p.sticks[i] = static_cast<uint8_t>((static_cast<int>(SDL_GetGamepadAxis(pad, axes[i])) + 32768) / 256);
    for (unsigned i = 0; i < 2; ++i) {  // L2/R2 are analog triggers on modern pads
        const auto axis = i ? SDL_GAMEPAD_AXIS_RIGHT_TRIGGER : SDL_GAMEPAD_AXIS_LEFT_TRIGGER;
        if (!SDL_GamepadHasAxis(pad, axis)) continue;
        const int value = std::max<int>(0, SDL_GetGamepadAxis(pad, axis)) * 255 / 32767;
        p.pressure[10 + i] = static_cast<uint8_t>(value);
        analog |= 1u << (10 + i);
        if (value) p.buttons &= static_cast<uint16_t>(~(1u << (8 + i)));
    }
    for (unsigned i = 0; i < 12; ++i)
        if (!(analog & (1u << i))) p.pressure[i] = (p.buttons & (1u << kPressureBits[i])) ? 0 : 255;
    // Buttons that a mapping reads from an axis report that axis as pressure.
    SDL_Joystick* joy = SDL_GetGamepadJoystick(pad);
    for (const auto& b : bindings)
        if (b.input_type == SDL_GAMEPAD_BINDTYPE_AXIS && b.output_type == SDL_GAMEPAD_BINDTYPE_BUTTON)
            for (unsigned i = 0; i < 12; ++i)
                if (kButtons[kPressureBits[i]] == b.output.button && b.input.axis.axis_min != b.input.axis.axis_max) {
                    const int lo = b.input.axis.axis_min, hi = b.input.axis.axis_max;
                    p.pressure[i] = static_cast<uint8_t>(std::clamp((SDL_GetJoystickAxis(joy, b.input.axis.axis) - lo) * 255 / (hi - lo), 0, 255));
                }
    // SDL's HIDAPI PS3 driver exposes ten real pressure axes after the six standard ones.
    if (SDL_GetGamepadType(pad) == SDL_GAMEPAD_TYPE_PS3 && SDL_GetNumJoystickAxes(joy) >= 16) {
        constexpr unsigned pressureAxes[12] = {15, 14, 12, 13, 9, 7, 6, 8, 10, 11, 4, 5};
        for (unsigned i = 0; i < 12; ++i)
            p.pressure[i] = static_cast<uint8_t>((static_cast<int>(SDL_GetJoystickAxis(joy, pressureAxes[i])) + 32768) / 256);
    }
}

void inputThread() {
    SDL_Gamepad* devices[2]{};
    std::vector<SDL_GamepadBinding> bindings[2];
    uint16_t lastRumble[2]{};
    while (g_run.load(std::memory_order_relaxed)) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {}
        SDL_UpdateGamepads();
        for (unsigned port = 0; port < 2; ++port)
            if (devices[port] && !SDL_GamepadConnected(devices[port])) {
                std::fprintf(stderr, "[input] port %u disconnected\n", port + 1);
                SDL_CloseGamepad(devices[port]);
                devices[port] = nullptr;
                bindings[port].clear();
                lastRumble[port] = 0;
            }
        int count = 0;
        if (SDL_JoystickID* ids = SDL_GetGamepads(&count)) {
            for (int i = 0; i < count; ++i) {
                if (std::any_of(std::begin(devices), std::end(devices), [&](SDL_Gamepad* d) { return d && SDL_GetGamepadID(d) == ids[i]; }))
                    continue;
                for (unsigned port = 0; port < 2; ++port) {
                    if (devices[port]) continue;
                    if (SDL_Gamepad* d = SDL_OpenGamepad(ids[i])) {
                        devices[port] = d;
                        int n = 0;
                        if (SDL_GamepadBinding** b = SDL_GetGamepadBindings(d, &n)) {
                            for (int j = 0; j < n; ++j) bindings[port].push_back(*b[j]);
                            SDL_free(b);
                        }
                        std::fprintf(stderr, "[input] port %u SDL %s\n", port + 1, SDL_GetGamepadName(d));
                    }
                    break;
                }
            }
            SDL_free(ids);
        }
        Port next[2];
        for (unsigned port = 0; port < 2; ++port) {
            if (!devices[port]) continue;
            next[port].connected = true;
            readPad(devices[port], bindings[port], next[port].state);
            const uint16_t rumble = g_rumble[port].load(std::memory_order_relaxed);
            if (rumble != lastRumble[port]) {
                SDL_RumbleGamepad(devices[port], static_cast<uint16_t>((rumble & 0xFF) * 257), (rumble >> 8) ? 0xFFFF : 0, 200);
                lastRumble[port] = rumble;
            }
        }
        {
            std::lock_guard<std::mutex> guard(g_lock);
            g_ports[0] = next[0];
            g_ports[1] = next[1];
        }
        SDL_Delay(2);  // ~500 Hz, well above the game's per-frame pad reads
    }
    for (auto* d : devices)
        if (d) SDL_CloseGamepad(d);
}

bool reader(int port, PS2HostPadState& state) {
    std::lock_guard<std::mutex> guard(g_lock);
    if (port < 0 || port > 1 || !g_ports[port].connected) return false;
    state = g_ports[port].state;
    return true;
}

void rumble(int port, uint8_t small, uint8_t large) {
    g_rumble[port].store(static_cast<uint16_t>((small ? 1u : 0u) << 8 | large), std::memory_order_relaxed);
}
}  // namespace

namespace ps2native::host {
bool startSdlPad() {
    if (g_run.load()) return true;
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");  // the game window is raylib's, not SDL's
    std::atomic<int> ready{0};
    g_run = true;
    // SDL joystick backends pump device notifications on the thread that initialised them.
    g_thread = std::thread([&ready] {
        if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
            std::fprintf(stderr, "[input] SDL gamepad unavailable: %s\n", SDL_GetError());
            ready = -1;
            return;
        }
        ready = 1;
        inputThread();
        SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
    });
    while (!ready.load()) std::this_thread::yield();
    if (ready.load() < 0) {
        g_run = false;
        g_thread.join();
        return false;
    }
    ps2SetHostPad(reader, rumble);
    return true;
}

void stopSdlPad() {
    if (!g_run.exchange(false)) return;
    ps2SetHostPad(nullptr, nullptr);
    g_thread.join();
}
}  // namespace ps2native::host
