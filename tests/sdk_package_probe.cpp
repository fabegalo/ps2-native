#include "ps2_runtime.h"
#include "runtime/ps2_memory.h"
#include "ps2native/sha256.hpp"
#include <iostream>
#include <memory>
// The same content-free EE table used by the SDK regression executables.
#include "../external/ps2recomp/ps2xTest/src/test_function_table.cpp"

int main() {
    auto runtime = std::make_unique<PS2Runtime>();
    if (!runtime->memory().initialize()) return 1;
    std::cout << "SDK runtime and content linked: "
              << ps2native::sha256_hex({}).size() << '\n';
}
