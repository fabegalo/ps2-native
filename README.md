# ps2-native

[Português (Brasil)](README.pt-BR.md) · [Setup guide](https://fabegalo.github.io/native-projects/tutorials/#ps2-native) · [Downloads](https://github.com/fabegalo/ps2-native/releases) · [Test results](STATUS.md)

Boot the original PlayStation 2 Browser and run games compiled locally from your BIOS and discs.

<p align="center">
  <img src="docs/assets/screens/browser.png" alt="Original Browser with a Memory Card" width="49%" />
  <img src="docs/assets/screens/god-of-war-gameplay.png" alt="God of War on deck" width="49%" />
</p>

<p align="center">
  <img src="docs/assets/screens/shadow-of-the-colossus.png" alt="Shadow of the Colossus in play" width="49%" />
  <img src="docs/assets/screens/super-bust-a-move.png" alt="Super Bust-A-Move in play" width="49%" />
</p>

## Current status

Experimental alpha. The original Browser and a small set of games have run on Windows x64. Fidelity mode needs Vulkan. Speed and graphics vary by scene.

## Getting started

1. Extract the entire release archive. Check [platform requirements](docs/LAUNCHER.md) before the first run.
2. Open `ps2-native.exe` on Windows, `./ps2-native` on Linux or `ps2-native.app` on macOS. Import your BIOS and choose the matching console profile.
3. Start the console to try the Browser, or import a disc and choose **Play**. The first preparation can take several minutes and several GiB.

Open **Settings → RetroAchievements → Account** to enable casual achievements for supported discs. You can play without signing in.

Use only files you have permission to use. Games, console firmware and keys are not included.

<details>
<summary>Build from source</summary>

## Build and test

To include RetroAchievements in a source build, use [Native Achievements](https://github.com/fabegalo/native-achievements). The desktop packaging workflow selects both commits from `deps.lock.json`.

Requirements: **Python 3.12+** (downloads and verifies CMake 4.5.2 and CTest locally), **Ninja** and, on Windows, **Visual Studio Build Tools** (MSVC STL, CRT and Windows SDK; the compiler is the pinned LLVM described below). No AVX instruction-set requirement.

```sh
git submodule update --init external/ps2recomp
pwsh scripts/apply-sdk-patches.ps1
python scripts/bootstrap_cmake.py cmake -S . -B out/build -G Ninja -DCMAKE_BUILD_TYPE=Release -DPS2X_RELEASE_LTCG=OFF -DPS2N_PARALLEL_GS=ON
python scripts/bootstrap_cmake.py cmake --build out/build --parallel
python scripts/bootstrap_cmake.py ctest --test-dir out/build --output-on-failure
```

ps2-native has one compiler, the same as x360-native: on Windows (x64/ARM64) and Linux (x64/ARM64) the pinned official LLVM 23.1.7 `clang`/`clang++` with `lld`, which configure installs once (verified by SHA-256) into `out/dependencies/toolchains`; on macOS, Xcode's Apple clang. On Windows, run CMake from the Visual Studio developer environment, which provides the MSVC STL, CRT and Windows SDK the compiler targets. MSVC `cl`, clang-cl, GCC and the Visual Studio generators are not supported; a tree configured with them must be configured anew.

For the desktop launcher, provide Qt 6.12.1 through `CMAKE_PREFIX_PATH`, configure with `-DPS2N_LAUNCHER=ON`, and build `ps2-native`. Qt runtime libraries and plugins must be available to the executable. Import a BIOS, choose its profile under **BIOS → Console & NVM**, then select **Enter PS2 Browser** or a disc's **Play** action. With no NVM attached, supported profiles use persistent virtual NVM; an attached missing or invalid dump is refused. The launcher and CLI share console storage; `--data-dir` selects the launcher's library, settings and cover cache.

GitHub Actions builds and tests **Windows x86-64/ARM64, Linux x86-64/ARM64 (including the Steam Deck architecture) and macOS Intel/Apple Silicon**. Builds on all six targets are not evidence that real PS2 games work on those hosts.

The launcher fetches missing PS2 covers by disc serial from [xlenore/ps2-covers](https://github.com/xlenore/ps2-covers), without an API key. Local artwork takes priority. Downloaded images stay in a bounded 64 MiB cache under the launcher data directory and remain usable offline; unavailable covers keep the generated artwork. Cover images are not bundled with the project.

</details>

[Launcher](docs/LAUNCHER.md) · [Developer tools](docs/DEV-TOOLS.md) · [Documentation](docs/README.md) · [Contributing](CONTRIBUTING.md)

Original ps2-native code retains **[BSD-3-Clause](LICENSE)**. The directly compiled [PS2Recomp HLE kernel](licenses/PS2Recomp/NOTICE) is **[GPL-3.0](licenses/PS2Recomp/LICENSE)**; combined binaries must comply with GPL-3.0, including corresponding source. The PCSX2 SPU2 component compiled into the games is GPL-3.0 as well; the PCSX2 microVU was removed on 2026-12-13, and VU microcode now runs through PS2Recomp's own offline VU recompiler. Firmware, games, device-specific NVM and proprietary translated code are not included. See [licensing decisions](docs/LICENSE-DECISION.md).
