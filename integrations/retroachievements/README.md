# RetroAchievements on Windows

Optional host integration for Native Projects, using the [official rcheevos client](https://github.com/RetroAchievements/rcheevos/tree/1433173220a7eaede6a9ed7a18e94117be1821e0).
The [recompilation rules](https://docs.retroachievements.org/general/recomps-and-decomps)
allow existing sets in casual mode only. Each project identifies itself separately.
Unregistered clients can show an "Unknown Emulator" warning.

## Build once per compiler runtime

From this directory in a Visual Studio developer shell, choose a new build folder and a local install prefix.

```powershell
git clone --depth 1 --branch v12.5.0 https://github.com/RetroAchievements/rcheevos.git "$env:TEMP/rcheevos-12.5.0"
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release "-DRCHEEVOS_SOURCE_DIR=$env:TEMP/rcheevos-12.5.0" "-DCMAKE_INSTALL_PREFIX=$env:LOCALAPPDATA/NativeProjects/achievements"
cmake --build build
ctest --test-dir build --output-on-failure
cmake --install build
```

Pass `"-DNativeAchievements_DIR=$env:LOCALAPPDATA/NativeProjects/achievements"` to CMake when configuring the launcher and runtime.
For a static CRT consumer build the SDK in a separate directory with `-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded` and a different install prefix.
Rebuild linked host binaries after changing the SDK. Keep the installed `LICENSE-rcheevos.txt` with all binaries linked to this SDK.
Ordinary source builds without the option need no additional dependency.

## Play

In Settings select RetroAchievements and sign in. Windows Credential Manager keeps the login token separately for each console. Use the same button to sign out before the next session.
The game identifies its original media locally. Only supported hashes can earn achievements.
During play the client sends the game identifier, account session, presence and achievement events over HTTPS.
The host reads the original console memory each field, including skipped presentations.
A notification shows progress when the game loads and when an achievement triggers.
Network failure leaves the game running. Pending unlocks cannot be guaranteed after closing the process.

The default test uses an in-process HTTP fixture and synthetic memory. To check a local image without login or network, run `build/achievements_test.exe 21 "path/to/disc.iso"` and compare the result to the game's supported hashes.
