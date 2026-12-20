#include "ps2_runtime.h"
#include "runtime/ps2_memory.h"
#include "ps2native/sha256.hpp"
#include <iostream>
#include <memory>
// The same content-free EE table used by the SDK regression executables.
#include "../external/ps2recomp/ps2xTest/src/test_function_table.cpp"

#ifdef PS2N_ACHIEVEMENTS
#include "ps2native/achievements.hpp"
static_assert(static_cast<unsigned>(ps2native::achievement_console) == 21);
#endif

int main() {
#ifdef PS2N_ACHIEVEMENTS
    // Exercise the same session boundary as a newly prepared game, without login or media.
    native_ra::Session session;
    session.frame({});
    std::cout << "RetroAchievements offline session linked\n";
#endif
    auto runtime = std::make_unique<PS2Runtime>();
    if (!runtime->memory().initialize()) return 1;
    std::cout << "SDK runtime and content linked: "
              << ps2native::sha256_hex({}).size() << '\n';
}
