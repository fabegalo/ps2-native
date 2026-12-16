<div align="center">

<img src="docs/assets/ps2-native-banner.png" alt="ps2-native — PlayStation 2 native recompilation banner" width="100%" />

# ps2-native

**An open research project for running original PlayStation 2 software through native ahead-of-time recompilation.**

[![CI](https://img.shields.io/github/actions/workflow/status/fabegalo/ps2-native/build.yml?branch=main&label=CI)](https://github.com/fabegalo/ps2-native/actions/workflows/build.yml)
[![Experimental](https://img.shields.io/badge/status-experimental-orange)](STATUS.md)
[![License](https://img.shields.io/badge/license-BSD--3--Clause%20%2B%20GPL--3.0-blue)](docs/LICENSE-DECISION.md)

[English](README.md) · [Português (Brasil)](README.pt-BR.md) · [Current status](STATUS.md) · [Documentation](docs/README.md) · [Contributing](CONTRIBUTING.md)

</div>

> **Experimental, but already running commercial games.** God of War, Shadow of the Colossus and Super Bust-A-Move boot from the user's own disc, are recompiled ahead of time and run natively with picture, sound and controller input. Compatibility is still narrow and speed varies by scene. The first release is an experimental alpha; passing CI does not prove gameplay on every platform.

## Native alpha 0.1.0-alpha.2

[Download the alpha](https://github.com/fabegalo/ps2-native/releases/tag/v0.1.0-alpha.2). Choose the archive for your operating system and CPU in Assets.

CI prepares `0.1.0-alpha.2` for Windows, Linux and macOS on x64 and ARM64, using the same launcher, PS2Recomp tools and precompiled runtime SDK. Windows packages include CMake, Ninja and Python. Linux/macOS use native CMake, Ninja, Python 3, pkg-config, a C++20 compiler and FFmpeg development packages; required ABIs are recorded in `sdk/ps2n-sdk.json`. See [Launcher](docs/LAUNCHER.md) for dependencies and archive formats. Use your own authorized BIOS and disc images; none are included. A Vulkan-capable GPU and its driver are required for Fidelity mode; the hardware validation is Windows 11 x64 / RTX 4070.

Extract the entire package. On Linux use `./ps2n --check-setup` and `./ps2-native`; on macOS use `ps2-native.app/Contents/MacOS/ps2n --check-setup` and open the app. On Windows open `ps2-native.exe`. Import a BIOS and disc, select the matching console profile, and use Play or the console actions. The first preparation compiles the original software and may take several minutes and multiple GiB. Verify its files with `tools\python\python.exe verify-package.py .`.

Windows packages check prerequisites in the launcher. If components are missing, choose **Configure and continue** to download the verified official Microsoft installer with MSVC and Windows SDK selected and, for x64 packages, the pinned official LLVM compiler (verified by SHA-256, shared by all games, not needed to play). Microsoft handles administrator approval and license terms; preparation resumes only after a successful check. Complete installation on a clean Windows system has not yet been validated.

The default data root is `%LOCALAPPDATA%/ps2-native` on Windows, `$XDG_DATA_HOME/ps2-native` (or `~/.local/share/ps2-native`) on Linux and `~/Library/Application Support/ps2-native` on macOS. Prepared content uses `native/`; cards and NVM use `console/`. `PS2N_DATA_DIR` selects an explicit shared data root. The launcher's `--data-dir` changes its library/settings, not the console's persistent storage. Never delete the console directory to clear a build cache.

This is experimental software with narrow compatibility. Killzone runs below original speed and its fog fix has only been verified offline; it is outside the verified alpha set. A reported Browser formatting failure remains unexplained despite successful isolated retries. Other platforms, all firmware revisions, DVD9 console boot, complete games and stable frame rates are not certified. See [the current evidence and limitations](docs/NEXT-TASK.md). Packages include source archives, dependency notices, a file manifest and its verifier.

## What is ps2-native?

The goal is to run the **original PlayStation 2 games and BIOS/Browser** on modern computers, following the x360-native model: the game's code is translated statically (**AOT**) into native code, and the rest of the console is provided by a shared runtime with native HLE services. Each game is one generic pipeline (**Import → Prepare → Play**), not a per-game port: when a new title fails, the fix goes into the shared component.

## What runs today

<table>
<tr>
<td width="50%"><img src="docs/assets/screens/god-of-war-title.png" alt="God of War title screen running natively" /></td>
<td width="50%"><img src="docs/assets/screens/god-of-war-intro.png" alt="God of War opening cinematic running natively" /></td>
</tr>
<tr>
<td><b>God of War</b> (SCUS-97399): menu, opening and the ship level playable; close to 60 VBlank/s in most scenes on an RTX 4070.</td>
<td>The opening cinematic, rendered by paraLLEl-GS.</td>
</tr>
<tr>
<td><img src="docs/assets/screens/shadow-of-the-colossus.png" alt="Shadow of the Colossus gameplay running natively" /></td>
<td><img src="docs/assets/screens/super-bust-a-move.png" alt="Super Bust-A-Move gameplay running natively" /></td>
</tr>
<tr>
<td><b>Shadow of the Colossus</b> (SCUS-97472): reaches gameplay, including the overlay modules the game links itself; VU0 macro fixes removed the rendering artifacts.</td>
<td><b>Super Bust-A-Move</b> (SLUS-20115): title, menus and matches at full speed.</td>
</tr>
</table>

Screenshots are from the native executables built by `ps2n` from the user's own discs (Windows x64, Fidelity mode). Games, firmware and generated translations are never distributed.

## Current status

| Subsystem | Today | Still missing |
|---|---|---|
| **EE (R5900)** | [PS2Recomp](https://github.com/ran-j/PS2Recomp) static recompilation with ~170 versioned patches; code the game loads or relinks itself is captured and prepared as native modules | Wider game coverage; ps2autotests output for ELFs started without a disc |
| **VU0 / VU1** | VU0 macro mode translated with the EE; VU0/VU1 microprograms found in the executable and compiled offline by PS2Recomp's own VU recompiler, the own scalar core only for code not yet prepared; VU1 on its own thread by default (`PS2N_VU1_THREAD=0` for synchronous diagnostics) | VU1 native path for ARM64 |
| **Graphics** | [paraLLEl-GS](https://github.com/Arntzen-Software/parallel-gs) on Vulkan (Fidelity and Enhanced modes), GS on its own thread, PATH1/2/3 and IPU video | D3D12/Metal; per-scene speed tuning |
| **IOP, sound and devices** | ps2xIOP with HLE and original disc modules, PCSX2 SPU2 at 48 kHz, CDVD/DVD-9, shared memory cards, IPU | More IOP services; audio and save certification |
| **Input** | DualShock 2 through SDL3 (buttons, sticks, analog pressure, rumble, hotplug), keyboard fallback | Remapping in the launcher |
| **BIOS / Browser** | Original OSDSYS prepared and started in the same runtime | Validate more firmware revisions and the system → game → system cycle |

**The maintained, evidence-based record is [STATUS.md](STATUS.md)**; active work is in [the next engineering task](docs/NEXT-TASK.md).

## How it works

1. `ps2n prepare` reads a legally obtained disc, verifies the BIOS/NVM revision, extracts the boot ELF and the overlay modules it can find, and analyzes reachable code.
2. PS2Recomp translates the EE code to C++20; the project's patches and generic analysis cover delay slots, jump tables, relocatable modules and VU0 macro instructions.
3. The generated code is compiled into one native executable per game, linked with the shared runtime (kernel/IOP HLE, GS, VU1, SPU2, IPU, devices).
4. While playing, code the first build did not see is reported, added as an entry point and recompiled automatically. Nothing is silently skipped.

**Performance-first, correctness-preserving:** optimize the measured bottleneck without dropping effects or changing game logic, physics or timing.

## Build and test

Requirements: **CMake 3.21+**, a **C++20 compiler** and **Ninja** (or a supported native build generator). No mandatory external SDK or AVX instruction-set requirement.

```sh
git submodule update --init external/ps2recomp
pwsh scripts/apply-sdk-patches.ps1
cmake -S . -B out/build -G Ninja -DCMAKE_BUILD_TYPE=Release -DPS2X_RELEASE_LTCG=OFF -DPS2N_PARALLEL_GS=ON
cmake --build out/build --parallel
ctest --test-dir out/build --output-on-failure
```

On Windows x64, a new Ninja tree compiles with clang-cl from the pinned official LLVM, which configure installs once (verified by SHA-256) into `out/dependencies/toolchains`; run it from the MSVC developer environment, which still provides the STL, CRT and Windows SDK. Add `-DPS2N_COMPILER=msvc` to use MSVC instead; an existing tree keeps its compiler. The Visual Studio CMake generator is also supported (MSVC, or `-T ClangCL`); pass `--config Release` when building and testing a multi-configuration build.

For the desktop launcher, provide Qt 6.4+ through `CMAKE_PREFIX_PATH`, configure with `-DPS2N_LAUNCHER=ON`, and build `ps2-native`. Qt runtime libraries and plugins must be available to the executable. Import a BIOS, choose its profile under **BIOS → Console & NVM**, then select **Enter PS2 Browser** or a disc's **Play** action. With no NVM attached, supported profiles use persistent virtual NVM; an attached missing or invalid dump is refused. The launcher and CLI share console storage; `--data-dir` selects the launcher's library, settings and cover cache.

GitHub Actions builds and tests **Windows x86-64/ARM64, Linux x86-64/ARM64 (including the Steam Deck architecture) and macOS Intel/Apple Silicon**. Builds on all six targets are not evidence that real PS2 games work on those hosts.

The launcher fetches missing PS2 covers by disc serial from [xlenore/ps2-covers](https://github.com/xlenore/ps2-covers), without an API key. Local artwork takes priority. Downloaded images stay in a bounded 64 MiB cache under the launcher data directory and remain usable offline; unavailable covers keep the generated artwork. Cover images are not bundled with the project.

### Developer tools

Execution uses the pinned [PS2Recomp](https://github.com/ran-j/PS2Recomp) submodule with versioned patches authenticated by `deps.lock.json`. On Windows, `scripts/apply-sdk-patches.ps1` applies them idempotently (`-Check` verifies, `-Revert` restores the pin). Release without LTCG avoids very long MSVC links for large games; other upstream Release flags remain unchanged.

```sh
# Extract a legally obtained disc, recompile it with PS2Recomp, build and run it.
./out/build/ps2n play your-disc.cue
```

VIF1/VU1 and GS output run on their own thread by default; no environment variable is required. Set `PS2N_VU1_THREAD=0` only for synchronous diagnostics. `ps2n play` keeps each prepared game under `out/build/games/<id>`. Preparation is entirely offline and never runs the game: it finds EE routines and VU microprograms by analysis, including VU routine libraries the game copies into programs it assembles itself. A missing EE entry stops the session as a reported preparation gap instead of being learned; VU microcode not found runs in the own VU core. `PS2N_VU_RECORD=1` writes `vu/programs.txt` as a diagnostic only. EE modules in formats other than xff2 are still captured during a session, a recorded gap in [NEXT-TASK](docs/NEXT-TASK.md). The first preparation takes several minutes; compatibility depends on PS2Recomp and on the game.

Experimental firmware path: `ps2n prepare-bios <ROM0> <console-profile> <NVM|--virtual-nvm>` prepares the original OSDSYS ELF with revision/profile/NVM checks; `ps2n bios` with the same arguments also starts it. For supported packed payloads, the first run captures and verifies the original loader output, prepares the decompressed OSDSYS module by content hash, and relaunches automatically; later runs reuse it. Browser boot and navigation must be validated for each revision. Originals remain read-only.

The launcher's **Enter PS2 Browser** starts the original console without a disc. **Start console with disc** boots through the original firmware into the selected game; an active console offers **Insert disc**, **Eject disc** and **RESET**. RESET boots the inserted disc or returns to the original menu when empty. **Play** retains direct game startup. Closing the game window ends the session.

The CLI equivalent is `ps2n console <ROM0> <console-profile> <NVM|--virtual-nvm> --control <new-session-file> [--disc <image>] [--available-disc <image>]...`. Available discs and firmware modules are prepared before execution; this mode reports missing AOT coverage without restarting the session. Use a new control-file path for each session. DVD frames currently require verified single-layer geometry; dual-layer geometry is explicitly unsupported.

Use the explicit `--virtual-nvm` argument instead of a dump to create a persistent virtual EEPROM for a supported, verified console profile. Both imported and virtual EEPROMs keep writable state under `console/nvm`, isolated by ROM, hardware profile and source; settings never modify the original dump. A missing or invalid dump does not select virtual mode automatically. The original Browser performs first-time configuration when needed, and unsupported profiles remain explicit errors. `ps2n use-bios` accepts the same argument for games.

Select the console firmware for games with `ps2n use-bios <ROM0> <console-profile> <NVM>`; the launcher passes its selected BIOS/profile/NVM to preparation and Play. Games share cards in `console/mc0` and `console/mc1` under `PS2N_DATA_DIR` (beside the CLI's games directory by default); `PS2N_CONSOLE_STATE_ROOT` overrides this location. Each card uses one `.ps2n-card.raw` image for both file services and SIO2. Existing save folders are imported on first use and retained. A nonempty former per-game card directory requires an explicit migration before switching roots; it is never silently merged or deleted. Original SECRMAN integration remains experimental and does not establish working card authentication or gameplay.

The user's original ROM0, ROM1/ROM2, NVM, games and generated proprietary translations are **not provided**. Keep them local and do not commit or redistribute them. A BIOS/NVM match must be verified, not inferred from filenames.

## Roadmap

The direction is **generic EE/IOP/VU AOT + native HLE services → original BIOS/Browser and games, with faithful GS/DMA/SPU2, controls and timing → cross-platform launcher and measured original speed**. BIOS and games are required targets; completing hardware boot is not a prerequisite for progress on a game path. This is a technical direction, not a release schedule or a compatibility promise. Follow [the next engineering task](docs/NEXT-TASK.md) for active work.

## Contributing and documentation

Contributions should include focused tests and evidence, keep a shared C++20 core across platforms and avoid per-game hacks, silent fallbacks and unnecessary file copies. See [CONTRIBUTING.md](CONTRIBUTING.md), [architecture](docs/ARCHITECTURE.md), [technical documentation](docs/README.md) and [project status](STATUS.md).

## License

Original ps2-native code retains **[BSD-3-Clause](LICENSE)**. The directly compiled [PS2Recomp HLE kernel](licenses/PS2Recomp/NOTICE) is **[GPL-3.0](licenses/PS2Recomp/LICENSE)**; combined binaries must comply with GPL-3.0, including corresponding source. The PCSX2 SPU2 component compiled into the games is GPL-3.0 as well; the PCSX2 microVU was removed on 2026-12-13, and VU microcode now runs through PS2Recomp's own offline VU recompiler. Firmware, games, device-specific NVM and proprietary translated code are not included. See [licensing decisions](docs/LICENSE-DECISION.md).
