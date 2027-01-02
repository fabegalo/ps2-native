// ps2n: prepares a PS2 disc with the pinned PS2Recomp tools and runs the
// resulting native executable, which links the PS2Recomp runtime unchanged.
//
//   ps2n prepare <disc.bin|.cue|.iso|program.elf>   extract, analyze, recompile, build
//   ps2n run <game-id|game-dir>          run; missing entry points are reported, not learned
//   ps2n play <disc>                     prepare when needed, then run
#include "ps2native/disc.hpp"
#include "ps2native/io.hpp"
#include "ps2native/process.hpp"
#include "ps2native/sha256.hpp"
#include "ps2native/bios.hpp"
#include "ps2native/snr.hpp"
#include "ps2native/xff.hpp"
#include "ps2x/iop/iop_subsystem.h"
#include "ps2n_build_environment.hpp"
#include "ps2n_vu_discover.h"
#include "ps2n_vu_programs.h"
#include "ps2xVu/vu_recompiler.h"

#include <algorithm>
#include <cstring>
#include <array>
#include <chrono>
#include <cstdlib>
#include <cwctype>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#ifndef _WIN32
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#endif

namespace fs = std::filesystem;
using namespace ps2native;

namespace {
constexpr int kMaxPreparationRounds = 32; // sessions that capture code the game loads itself

fs::path from_utf8(const std::string& text) { return fs::path(std::u8string(text.begin(), text.end())); }
fs::path package_root;
fs::path package_data;
std::string read_text(const fs::path& path);
// The packaged SDK's compiler builds every game: on Windows and Linux the pinned LLVM clang++ it names, installed into
// <data>/toolchains and shared by all games (setup-llvm.ps1 from the launcher on Windows, cmake/InstallLLVM.cmake on
// Linux); on macOS Xcode's Apple clang. Each compiler version builds in a tree of its own: flags are in each object's
// command line (Ninja rebuilds on any change), and executables prepared by an earlier package's compiler stay where
// they are until the game is prepared again.
struct Toolchain { std::string id, version; };
const Toolchain& sdk_toolchain() {
    static const Toolchain toolchain = [] {
        Toolchain result;
        const auto sdk = package_root / "sdk/ps2n-sdk.json";
        if (package_root.empty() || !fs::exists(sdk)) return result;
        const auto text = read_text(sdk);
        std::smatch match;
        if (std::regex_search(text, match, std::regex(R"re("compiler_id"\s*:\s*"([^"]+)")re"))) result.id = match[1];
        if (std::regex_search(text, match, std::regex(R"re("compiler_version"\s*:\s*"([^"]+)")re"))) result.version = match[1];
        return result;
    }();
    return toolchain;
}
bool clang_sdk() { return !package_root.empty() && sdk_toolchain().id == "Clang"; }  // not Apple clang
#if defined(_M_ARM64) || defined(__aarch64__)
constexpr const char* kHostArchitecture = "arm64";
#else
constexpr const char* kHostArchitecture = "x64";
#endif
fs::path toolchain_root() { return package_data / "toolchains"; }
fs::path llvm_bin() {
    return toolchain_root() / from_utf8("llvm-" + sdk_toolchain().version + "-" + kHostArchitecture) / "bin";
}
fs::path previous_build_root() { return package_data / "native/build"; }  // macOS, and every build before the pinned LLVM
fs::path build_root() {
    if (package_root.empty()) return from_utf8(PS2N_BINARY_DIR);
    return clang_sdk() ? package_data / "native" / from_utf8("build-clang-" + sdk_toolchain().version) : previous_build_root();
}
fs::path games_root() { return package_root.empty() ? from_utf8(PS2N_GAMES_DIR) : package_data / "native/games"; }
fs::path recompiler() { return package_root.empty() ? from_utf8(PS2N_RECOMP_EXE) : package_root / from_utf8("tools/ps2_recomp" PS2N_EXE_SUFFIX); }
fs::path analyzer() { return package_root.empty() ? from_utf8(PS2N_ANALYZER_EXE) : package_root / from_utf8("tools/ps2_analyzer" PS2N_EXE_SUFFIX); }
#ifndef _WIN32
fs::path host_tool(std::string_view name) {
    std::istringstream paths(std::getenv("PATH") ? std::getenv("PATH") : "");
    for (std::string directory; std::getline(paths, directory, ':');) {
        auto path = from_utf8(directory) / from_utf8(std::string(name));
        if (from_utf8(directory).is_absolute() && fs::is_regular_file(path) && access(path.c_str(), X_OK) == 0)
            return fs::absolute(path);
    }
    throw std::runtime_error("Install the native build prerequisites; missing tool: " + std::string(name));
}
#endif
fs::path cmake_tool() {
    if (package_root.empty()) return from_utf8(PS2N_CMAKE_COMMAND);
#ifdef _WIN32
    return package_root / "tools/cmake/bin/cmake.exe";
#elif defined(__APPLE__)
    return package_root.parent_path() / "Resources/tools/cmake/bin/cmake";
#else
    return package_root / "tools/cmake/bin/cmake";
#endif
}
fs::path runtime_directory() { return package_root.empty() ? from_utf8(PS2N_RUNTIME_DIR) : build_root() / "bin"; }

void initialize_package() {
    fs::path executable_path;
#ifdef _WIN32
    wchar_t* executable = nullptr;
    if (_get_wpgmptr(&executable) != 0 || !executable)
        throw std::runtime_error("cannot locate the running executable");
    executable_path = executable;
#elif defined(__APPLE__)
    uint32_t size = 1024;
    std::vector<char> buffer(size);
    if (_NSGetExecutablePath(buffer.data(), &size) != 0) {
        buffer.resize(size);
        if (_NSGetExecutablePath(buffer.data(), &size) != 0)
            throw std::runtime_error("cannot locate the running executable");
    }
    executable_path = fs::canonical(buffer.data());
#else
    executable_path = fs::canonical("/proc/self/exe");
#endif
    const auto root = executable_path.parent_path();
    std::error_code error;
    if (!fs::exists(root / "sdk/ps2n-sdk.json") && fs::equivalent(root, from_utf8(PS2N_RUNTIME_DIR), error)) return;
    package_root = root;
#ifdef _WIN32
    if (const auto* data = _wgetenv(L"PS2N_DATA_DIR"); data && *data) package_data = data;
    else if (const auto* local = _wgetenv(L"LOCALAPPDATA"); local && *local)
        package_data = fs::path(local) / "ps2-native";
    else throw std::runtime_error("LOCALAPPDATA is unavailable; set PS2N_DATA_DIR to a writable directory");
#else
    if (const auto* data = std::getenv("PS2N_DATA_DIR"); data && *data) package_data = from_utf8(data);
    else {
        const auto* home = std::getenv("HOME");
        if (!home || !*home) throw std::runtime_error("HOME is unavailable; set PS2N_DATA_DIR");
#ifdef __APPLE__
        package_data = from_utf8(home) / "Library/Application Support/ps2-native";
#else
        const auto* xdg = std::getenv("XDG_DATA_HOME");
        package_data = (xdg && *xdg ? from_utf8(xdg) : from_utf8(home) / ".local/share") / "ps2-native";
#endif
    }
#endif
    package_data = fs::absolute(package_data).lexically_normal();
    std::vector<fs::path> required{recompiler(), analyzer(), cmake_tool(), root / "sdk/CMakeLists.txt", root / "sdk/ps2n-sdk.json"};
#ifdef _WIN32
    required.insert(required.end(), {root / "tools/ninja.exe", root / "tools/python/python.exe", root / "sdk/scripts/setup-windows.ps1"});
#endif
    for (const auto& file : required)
        if (!fs::is_regular_file(file)) throw std::runtime_error("Incomplete alpha package: " + path_utf8(file));
}

std::string read_text(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("cannot read " + path_utf8(path));
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

// Text equal to what the file holds is not written again: its time stamp stays, and a build that reads it at
// configure time (game.txt) does not configure again.
void write_text(const fs::path& path, const std::string& text) {
    std::error_code error;
    if (fs::is_regular_file(path, error) && fs::file_size(path, error) == text.size() && !error) {
        std::ifstream in(path, std::ios::binary);
        std::string held(text.size(), '\0');
        if (in.read(held.data(), static_cast<std::streamsize>(held.size())) && held == text) return;
    }
    write_file_atomically(path, std::span(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
}

// A CUE sheet names the raw image of its first data track.
fs::path disc_image(const fs::path& input) {
    auto extension = path_utf8(input.extension());
    std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return std::tolower(c); });
    if (extension != ".cue") return input;
    const std::regex file_line(R"re(^\s*FILE\s+"([^"]+)")re", std::regex::icase);
    std::istringstream cue(read_text(input));
    for (std::string line; std::getline(cue, line);) {
        std::smatch match;
        if (std::regex_search(line, match, file_line)) return input.parent_path() / from_utf8(match[1].str());
    }
    throw std::runtime_error("CUE sheet names no image file");
}

std::string game_id(std::string boot) {
    boot = boot.substr(boot.find_last_of("\\/") + 1);
    boot = boot.substr(0, boot.find(';'));
    std::string id;
    for (const unsigned char c : boot)
        if (std::isalnum(c)) id += static_cast<char>(std::tolower(c));
    if (id.empty()) throw std::runtime_error("boot executable has no usable name");
    return id;
}

// The PS2Recomp runtime reads cdrom0: files from a host directory and raw
// LBN reads from a 2048-byte-sector image. The directory ends up holding exactly the disc's files; one whose
// bytes it holds already is not written again, so a repeated preparation leaves the time stamps of the boot
// executable and modules alone and the build does not configure again for them.
void extract(DiscImage& disc, const std::string& directory, const fs::path& target) {
    if (fs::exists(target) && !fs::is_directory(target)) fs::remove(target);
    ps2native::create_directories(target);
    std::array<std::uint8_t, 2048> sector{}, held{};
    std::set<std::string> names;
    const auto lower = [](std::string text) {
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return std::tolower(c); });
        return text;
    };
    for (const auto& entry : disc.list(directory)) {
        const auto name = entry.name.substr(0, entry.name.find(';'));
        const auto inner = directory.empty() ? name : directory + "/" + name;
        names.insert(lower(name));
        const auto path = target / from_utf8(name);
        if (entry.directory) {
            extract(disc, inner, path);
            continue;
        }
        if (fs::is_directory(path)) remove_directory_tree(path);
        std::error_code error;
        if (fs::is_regular_file(path, error) && fs::file_size(path, error) == entry.size && !error) {
            std::ifstream in(path, std::ios::binary);
            bool same = static_cast<bool>(in);
            for (std::uint64_t at = 0; same && at < entry.size; at += 2048u) {
                const auto count = static_cast<std::streamsize>(std::min<std::uint64_t>(2048u, entry.size - at));
                disc.read_sector(entry.lba + static_cast<std::uint32_t>(at / 2048u), sector);
                same = in.read(reinterpret_cast<char*>(held.data()), count) &&
                       std::memcmp(held.data(), sector.data(), static_cast<size_t>(count)) == 0;
            }
            if (same) continue;
        }
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        for (std::uint64_t at = 0; at < entry.size; at += 2048u) {
            disc.read_sector(entry.lba + static_cast<std::uint32_t>(at / 2048u), sector);
            out.write(reinterpret_cast<const char*>(sector.data()),
                      static_cast<std::streamsize>(std::min<std::uint64_t>(2048u, entry.size - at)));
        }
        if (!out) throw std::runtime_error("cannot write " + path_utf8(path));
    }
    std::vector<fs::path> stale;
    for (const auto& existing : fs::directory_iterator(target))
        if (!names.contains(lower(path_utf8(existing.path().filename())))) stale.push_back(existing.path());
    for (const auto& path : stale) {
        if (fs::is_directory(path)) remove_directory_tree(path);
        else fs::remove(path);
    }
}

void write_user_image(DiscImage& disc, const fs::path& target) {
    std::ofstream out(target, std::ios::binary | std::ios::trunc);
    std::array<std::uint8_t, 2048> sector{};
    for (std::uint32_t lba = 0; lba < disc.user_sector_count(); ++lba) {
        disc.read_sector(lba, sector);
        out.write(reinterpret_cast<const char*>(sector.data()), sector.size());
    }
    if (!out) throw std::runtime_error("cannot write " + path_utf8(target));
}

struct Game {
    fs::path dir;
    std::string id, elf, cd_image;
    std::string native_output = "generated";
    std::string rom0, rom0_sha256, console_profile, nvm, nvm_sha256;
    bool browser() const { return cd_image.empty() && !rom0.empty(); }
};

void read_game_metadata(Game& game, const std::string& text) {
    std::istringstream lines(text);
    for (std::string line; std::getline(lines, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto equal = line.find('=');
        if (equal == line.npos) continue;
        const auto key = line.substr(0, equal), value = line.substr(equal + 1);
        if (key == "id") game.id = value;
        else if (key == "elf") game.elf = value;
        else if (key == "cd_image") game.cd_image = value;
        else if (key == "rom0") game.rom0 = value;
        else if (key == "rom0_sha256") game.rom0_sha256 = value;
        else if (key == "console_profile") game.console_profile = value;
        else if (key == "nvm") game.nvm = value;
        else if (key == "nvm_sha256") game.nvm_sha256 = value;
    }
}

Game load_game(const std::string& selector) {
    Game game;
    game.dir = fs::exists(from_utf8(selector)) ? from_utf8(selector) : games_root() / from_utf8(selector);
    read_game_metadata(game, read_text(game.dir / "game.txt"));
    if (game.id.empty() || game.elf.empty() || (!game.browser() && game.cd_image.empty()) ||
        (!game.rom0.empty() && (game.rom0_sha256.empty() || game.console_profile.empty() || game.nvm.empty() || game.nvm_sha256.empty())))
        throw std::runtime_error("incomplete game.txt in " + path_utf8(game.dir));
    return game;
}

fs::path console_firmware_path() {
    return console_state_root(package_root.empty() ? games_root().parent_path() / "console" : package_data / "console") / "firmware.txt";
}

std::string firmware_metadata(const Game& game) {
    return "rom0=" + game.rom0 + "\nrom0_sha256=" + game.rom0_sha256 +
        "\nconsole_profile=" + game.console_profile + "\nnvm=" + game.nvm +
        "\nnvm_sha256=" + game.nvm_sha256 + "\n";
}

// The IOP module at the start of `data`, as long as its own ELF tables say (the extent the IOP's loader reads).
std::span<const uint8_t> iop_module_at(std::span<const uint8_t> data) {
    const auto read = [&](uint64_t at, unsigned size) {
        uint32_t value = 0;
        for (unsigned i = 0; i < size; ++i) value |= uint32_t{data[at + i]} << (8u * i);
        return value;
    };
    constexpr uint8_t magic[] = {0x7F, 'E', 'L', 'F', 1, 1, 1};
    if (data.size() < 52 || !std::equal(std::begin(magic), std::end(magic), data.begin())) return {};
    const auto type = read(16, 2);
    if ((type != 1u && type != 0xFF80u && type != 0xFF81u) || read(18, 2) != 8u || read(20, 4) != 1u) return {};
    const uint64_t programs = read(28, 4), sections = read(32, 4);
    const uint32_t program_size = read(42, 2), program_count = read(44, 2);
    const uint32_t section_size = read(46, 2), section_count = read(48, 2);
    if ((program_count && program_size < 32u) || (section_count && section_size < 40u)) return {};
    uint64_t end = std::max({uint64_t{52}, programs + uint64_t{program_size} * program_count,
                             sections + uint64_t{section_size} * section_count});
    if (end > data.size()) return {};
    for (uint32_t i = 0; i < section_count; ++i) {
        const auto at = sections + uint64_t{section_size} * i;
        if (read(at + 4, 4) != 8u) end = std::max(end, uint64_t{read(at + 16, 4)} + read(at + 20, 4)); // not SHT_NOBITS
    }
    for (uint32_t i = 0; i < program_count; ++i) {
        const auto at = programs + uint64_t{program_size} * i;
        end = std::max(end, uint64_t{read(at + 4, 4)} + read(at + 16, 4));
    }
    return end <= data.size() ? data.first(static_cast<size_t>(end)) : std::span<const uint8_t>{};
}

void append_resident_iop_modules(std::string& metadata, const BiosImage& bios, const fs::path& cd) {
    // Direct game startup still depends on these original ROM services when its EE libraries bind them.
    for (const auto* name : {"FILEIO", "LOADFILE", "CDVDFSV", "SIFMAN", "SIFCMD"}) {
        const auto* module = bios.find(name);
        if (!module) continue;
        const auto image = std::span(bios.rom0).subspan(module->offset, module->size);
        const auto view = "iop_rom_module=" + std::to_string(module->offset) + ":" +
            std::to_string(module->size) + ":" + sha256_hex(image) + "\n";
        if (metadata.find(view) == std::string::npos) metadata += view;
    }
    // Preparation records candidates. Only the image requested at IOP reboot is mounted.
    for (const auto& file : fs::recursive_directory_iterator(cd)) {
        if (file.is_symlink() || !file.is_regular_file()) continue;
        auto extension = file.path().extension().wstring();
        std::transform(extension.begin(), extension.end(), extension.begin(), std::towupper);
        const bool image = extension == L".IMG";
        // A package of modules is small: the IOP has 2 MiB for all of them.
        if (extension == L".IRX" || file.file_size() > (image ? 64u : 4u) * 1024u * 1024u) continue;
        const auto data = read_text(file.path());
        const auto* begin = reinterpret_cast<const uint8_t*>(data.data());
        const auto record = [&](std::span<const uint8_t> module) {
            const auto view = "iop_disc_module=" + std::to_string(module.data() - begin) + ":" +
                std::to_string(module.size()) + ":" + sha256_hex(module) + ":" +
                path_utf8(file.path().lexically_relative(cd)) + "\n";
            if (metadata.find(view) == std::string::npos) metadata += view;
        };
        if (!image) {
            // Modules a game packs in a file of its own and loads from EE RAM. An executable's are found when it builds.
            if (data.starts_with("\177ELF")) continue;
            for (size_t at = 0; (at = data.find("\177ELF", at)) != data.npos;) {
                const auto module = iop_module_at({begin + at, data.size() - at});
                if (!module.empty()) record(module);
                at += std::max<size_t>(module.size(), 4);
            }
            continue;
        }
        const auto modules = ps2x::iop::sifReplacements({begin, data.size()});
        if (!modules) continue;
        for (const auto module : {modules->manager, modules->command})
            if (!module.empty()) record(module);
    }
}

void select_console_firmware(const fs::path& rom0, const std::string& profile, const fs::path& nvm) {
    const auto firmware = load_browser_firmware_files(rom0, profile, nvm);
    Game game;
    game.rom0 = path_utf8(fs::absolute(rom0)); game.rom0_sha256 = firmware.bios.sha256;
    game.console_profile = profile;
    game.nvm = path_utf8(nvm) == kVirtualNvmArgument ? std::string(kVirtualNvmArgument) : path_utf8(fs::absolute(nvm)); game.nvm_sha256 = firmware.nvm.sha256;
    const auto selected = console_firmware_path();
    ps2native::create_directories(selected.parent_path());
    write_text(selected, firmware_metadata(game));
}

// The disc's own fields of game.txt, then the console firmware fields an earlier preparation attached:
// attach_console_firmware recomputes those and rewrites the file only when they changed, so preparing the same
// disc again leaves game.txt, which the build reads at configure time, as it was.
std::string disc_metadata(const Game& game) {
    std::string text = "id=" + game.id + "\nelf=" + game.elf + "\ncd_image=" + game.cd_image + "\n";
    if (!fs::exists(game.dir / "game.txt")) return text;
    std::istringstream lines(read_text(game.dir / "game.txt"));
    for (std::string line; std::getline(lines, line);) {
        const auto key = line.substr(0, line.find('='));
        if (key == "rom0" || key == "rom0_sha256" || key == "console_profile" || key == "nvm" || key == "nvm_sha256" ||
            key.starts_with("secrman_") || key == "iop_rom_module" || key == "iop_disc_module")
            text += line + "\n";
    }
    return text;
}

bool attach_console_firmware(Game& game) {
    if (game.browser() || !fs::exists(console_firmware_path())) return false;
    Game selected;
    read_game_metadata(selected, read_text(console_firmware_path()));
    if (selected.rom0.empty() || selected.rom0_sha256.empty() || selected.console_profile.empty() ||
        selected.nvm.empty() || selected.nvm_sha256.empty())
        throw std::runtime_error("Incomplete selected console firmware; run ps2n use-bios");
    const auto firmware = load_browser_firmware_files(from_utf8(selected.rom0), selected.console_profile,
        from_utf8(selected.nvm), {selected.rom0_sha256}, {selected.nvm_sha256});
    const bool sameFirmware = game.rom0_sha256 == selected.rom0_sha256;
    game.rom0=selected.rom0; game.rom0_sha256=selected.rom0_sha256;
    game.console_profile=selected.console_profile; game.nvm=selected.nvm; game.nvm_sha256=selected.nvm_sha256;
    const auto module = firmware.bios.find("SECRMAN");
    if (!module) throw std::runtime_error("Selected ROM0 has no SECRMAN module");
    const auto image = std::span(firmware.bios.rom0).subspan(module->offset, module->size);
    // Keep unrelated preparation metadata and entry-point learning intact.
    const auto before = read_text(game.dir / "game.txt");
    std::istringstream lines(before); std::string after, romModules;
    for (std::string line; std::getline(lines,line);) {
        const auto key = line.substr(0,line.find('='));
        if (key == "rom0" || key == "rom0_sha256" || key == "console_profile" ||
            key == "nvm" || key == "nvm_sha256" || key.starts_with("secrman_")) continue;
        if (key == "iop_disc_module") continue;
        if (key == "iop_rom_module") {
            if (sameFirmware) romModules += line + "\n";
            continue;
        }
        after += line + "\n";
    }
    after += firmware_metadata(game) + "secrman_offset=" + std::to_string(module->offset) +
        "\nsecrman_size=" + std::to_string(module->size) + "\nsecrman_sha256=" + sha256_hex(image) + "\n";
    after += romModules;
    append_resident_iop_modules(after, firmware.bios, game.dir / "cd");
    if (before == after) return false;
    write_text(game.dir / "game.txt",after);
    return true;
}

void run_tool(const fs::path& exe, const std::vector<std::string>& args, const fs::path& cwd, const fs::path& log) {
    const auto code = run_process(exe, args, cwd, log);
    if (code != 0)
        throw std::runtime_error(path_utf8(exe.filename()) + " failed with exit code " + std::to_string(code) +
                                 "; see " + path_utf8(log));
}

// Generated headers sit beside the sources; the per-game CMake target adds
// that directory to its include path. PS2Recomp rewrites only changed files and
// removes stale ones, so the directory is kept for incremental rebuilds.
bool restore_heuristic_stores(const Game& game) {
    const auto path = game.dir / "config.toml";
    const auto original = read_text(path);
    std::istringstream lines(original);
    std::string config;
    int removed = 0;
    for (std::string line; std::getline(lines, line);) {
        if (line.find("# Potential self-modifying code") != line.npos &&
            line.find("value = \"0x0\"") != line.npos) {
            ++removed;
            continue;
        }
        config += line + "\n";
    }
    if (!removed) return false;
    write_text(path, config);
    std::cout << "Restored " << removed << " guest stores replaced by analyzer heuristics\n";
    return true;
}

std::string generation_inputs(const Game& game) {
    const auto selected = sha256_file(game.dir / "cd" / from_utf8(game.elf));
    const auto metadata = game.dir / "generation.inputs";
    std::string result = "ps2n-generation-v1\n" + sha256_file(recompiler()) + "\n" + selected +
        "\n" + sha256_file(game.dir / "config.toml") + "\n" + sha256_file(metadata) + "\n";
    std::istringstream description(read_text(metadata));
    std::string line;
    if (!std::getline(description, line) || line != "ps2x-inputs-v1")
        throw std::runtime_error("unsupported SDK input description");
    unsigned elf = 0, output = 0;
    while (std::getline(description, line)) {
        const auto space = line.find(' ');
        if (space == line.npos || (line.size() - space - 1) % 2)
            throw std::runtime_error("malformed SDK input description");
        const auto nibble = [](char c) -> unsigned {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            throw std::runtime_error("invalid SDK path encoding");
        };
        std::string decoded;
        for (auto at = space + 1; at < line.size(); at += 2)
            decoded += static_cast<char>((nibble(line[at]) << 4) | nibble(line[at + 1]));
        auto path = from_utf8(decoded);
        if (path.is_relative()) path = game.dir / path;
        const auto role = line.substr(0, space);
        if (role == "elf") {
            if (++elf != 1 || sha256_file(path) != selected)
                throw std::runtime_error("SDK input differs from the selected ELF");
        } else if (role == "output") {
            std::error_code error;
            if (++output != 1 || !fs::equivalent(path, game.dir / game.native_output, error) || error)
                throw std::runtime_error("SDK output differs from the native program directory");
        } else if (role == "extra") result += sha256_file(path) + "\n";
        else throw std::runtime_error("unsupported SDK input dependency role");
    }
    if (elf != 1 || output != 1) throw std::runtime_error("incomplete SDK input description");
    return result;
}

std::string generation_outputs(const Game& game) {
    std::vector<fs::path> sources;
    const auto generated = game.dir / game.native_output;
    if (!fs::exists(generated)) return "missing";
    for (const auto& file : fs::directory_iterator(generated))
        if (file.is_regular_file() && (file.path().extension() == ".cpp" || file.path().extension() == ".h"))
            sources.push_back(file.path());
    std::sort(sources.begin(), sources.end());
    if (std::none_of(sources.begin(), sources.end(), [](const auto& path) { return path.extension() == ".cpp"; }))
        return "missing";
    Sha256 digest;
    for (const auto& source : sources) {
        const auto name = path_utf8(source.filename());
        const auto entry = std::to_string(name.size()) + ":" + name + ":" + sha256_file(source) + "\n";
        digest.update(std::span(reinterpret_cast<const std::uint8_t*>(entry.data()), entry.size()));
    }
    return digest.hex_digest();
}

bool generation_current(const Game& game) {
    const auto receipt = game.dir / "generation.sha256";
    if (!fs::exists(receipt)) return false;
    const auto recorded = read_text(receipt), inputs = generation_inputs(game);
    return recorded.starts_with(inputs) && recorded == inputs + generation_outputs(game) + "\n";
}

void recompile(const Game& game) {
    restore_heuristic_stores(game);
    const auto generated = game.dir / game.native_output;
    ps2native::create_directories(generated);
    const auto before = generation_inputs(game);
    run_tool(recompiler(), {"config.toml"}, game.dir, game.dir / "recomp.log");
    const auto outputs = generation_outputs(game);
    if (generation_inputs(game) != before || outputs == "missing")
        throw std::runtime_error("preparation inputs changed or native output is missing; receipt not published");
    write_text(game.dir / "generation.sha256", before + outputs + "\n");
}

// The build tree was configured inside a compiler environment; rebuilds started
// from the launcher or a plain shell must see the same one.
struct SetupRequired : std::runtime_error { using std::runtime_error::runtime_error; };
void apply_build_environment() {
#ifdef _WIN32
    if (!package_root.empty()) {
        static bool initialized = false;
        if (initialized) return;
        ps2native::create_directories(build_root());
        const auto setup_log = build_root() / "setup-check.log";
        const auto* system = _wgetenv(L"SystemRoot");
        if (!system) throw std::runtime_error("SystemRoot is unavailable");
        const auto script = package_root / "sdk/scripts/setup-windows.ps1";
        const int setup = run_process(fs::path(system) / "System32" / "WindowsPowerShell" / "v1.0" / "powershell.exe",
            {"-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-File", path_utf8(script),
             "-SdkRoot", path_utf8(package_root / "sdk"), "-ToolchainRoot", path_utf8(toolchain_root()), "-Architecture",
             kHostArchitecture}, package_root / "sdk", setup_log);
        if (setup == 2) throw SetupRequired("Windows build components need setup. Use the launcher to configure them. " + read_text(setup_log));
        if (setup != 0) throw std::runtime_error("Windows setup check failed. See " + path_utf8(setup_log));
        const auto log = build_root() / "msvc-setup.log";
        const auto* windows = _wgetenv(L"SystemRoot");
        if (!windows) throw std::runtime_error("SystemRoot is unavailable");
        // Clang compiles against the MSVC STL, CRT and Windows SDK of Visual Studio Build Tools. The explicit .\ keeps
        // cmd finding the script when NoDefaultCurrentDirectoryInExePath is set.
        const int code = run_process(fs::path(windows) / "System32" / "cmd.exe", {"/d", "/u", "/c", ".\\msvc.cmd", kHostArchitecture},
                                     package_root / "sdk", log);
        if (code != 0)
            throw std::runtime_error("Install Visual Studio Build Tools: Desktop development with C++ (native MSVC and Windows SDK). See " + path_utf8(log));
        const auto bytes = read_text(log);
        if (bytes.size() % 2) throw std::runtime_error("Invalid MSVC environment encoding");
        std::wstring wide;
        for (size_t i = 0; i < bytes.size(); i += 2)
            wide += wchar_t(uint8_t(bytes[i]) | uint16_t(uint8_t(bytes[i + 1])) << 8);
        std::wistringstream lines(wide);
        bool have_include = false, have_lib = false, have_path = false;
        for (std::wstring line; std::getline(lines, line);) {
            if (!line.empty() && line.back() == L'\r') line.pop_back();
            const auto equal = line.find(L'=');
            if (equal == line.npos) continue;
            auto name = line.substr(0, equal);
            for (auto& c : name) c = std::towupper(c);
            if (name != L"INCLUDE" && name != L"LIB" && name != L"LIBPATH" && name != L"PATH") continue;
            if (_wputenv_s(name.c_str(), line.substr(equal + 1).c_str()) != 0)
                throw std::runtime_error("Cannot configure MSVC environment");
            have_include |= name == L"INCLUDE";
            have_lib |= name == L"LIB";
            have_path |= name == L"PATH";
        }
        if (!have_include || !have_lib || !have_path)
            throw std::runtime_error("Incomplete MSVC environment; check the Windows SDK installation");
        initialized = true;
        return;
    }
#else
    if (!package_root.empty()) {
        for (const auto* tool : {"ninja", "python3", "pkg-config"}) (void)host_tool(tool);
        if (!clang_sdk()) {
            (void)host_tool("c++");  // Xcode's Apple clang
            return;
        }
        // Linux: the SDK's pinned LLVM, installed once (downloaded from the official release and verified).
        static bool installed = false;
        if (installed) return;
        ps2native::create_directories(toolchain_root());
        run_tool(cmake_tool(), {"-DSDK_JSON=" + path_utf8(package_root / "sdk/ps2n-sdk.json"),
            "-DARCH=" + std::string(kHostArchitecture), "-DTOOLCHAIN_ROOT=" + path_utf8(toolchain_root()),
            "-P", path_utf8(package_root / "sdk/cmake/InstallLLVM.cmake")}, toolchain_root(), toolchain_root() / "llvm-setup.log");
        installed = true;
        return;
    }
#endif
    for (const auto& [name, value] : ps2n_build::kEnvironment) {
        if (value.empty()) continue;
#ifdef _WIN32
        _putenv_s(std::string(name).c_str(), std::string(value).c_str());
#else
        setenv(std::string(name).c_str(), std::string(value).c_str(), 1);
#endif
    }
}

bool configured_game(std::string_view cache, std::string_view id) {
    std::istringstream lines{std::string(cache)};
    const auto selected = "PS2N_BUILD_GAME:STRING=" + std::string(id);
    constexpr std::string_view retained = "PS2N_CONFIGURED_GAMES:INTERNAL=";
    for (std::string line; std::getline(lines, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line == selected) return true;
        if (line.starts_with(retained) &&
            (";" + line.substr(retained.size()) + ";").find(";" + std::string(id) + ";") != std::string::npos)
            return true;
    }
    return false;
}

// Configures only for a game the build does not hold yet or a moved package: CMake tracks what it reads at configure
// time (game.txt, the boot executable, the generated and module file lists) and configures again itself when any
// of it changes, once instead of a second time here.
void build(const Game& game, bool configure) {
    std::cout << "Building " << game.id << "...\n";
    apply_build_environment();
    // Add the selected game without dropping dependency records for previous targets.
    const auto cache = fs::path(build_root()) / "CMakeCache.txt";
    const auto sdk_path = (package_root / "sdk").generic_u8string();
    const auto sdk_source = "CMAKE_HOME_DIRECTORY:INTERNAL=" + std::string(sdk_path.begin(), sdk_path.end());
    const bool relocated = !package_root.empty() && fs::exists(cache) &&
        read_text(cache).find(sdk_source + "\n") == std::string::npos;
    if (configure || relocated || !fs::exists(cache) || !configured_game(read_text(cache), game.id) ||
        (!package_root.empty() && !fs::exists(build_root() / "build.ninja"))) {
        if (package_root.empty())
            run_tool(cmake_tool(), {"-DPS2N_BUILD_GAME=" + game.id, path_utf8(build_root())},
                     build_root(), game.dir / "configure.log");
        else {
            std::vector<std::string> args{"-S", path_utf8(package_root / "sdk"), "-B", path_utf8(build_root()),
                "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DPS2N_BUILD_GAME=" + game.id,
                "-DPS2N_GAMES_DIR:PATH=" + path_utf8(games_root()),
                "-DCMAKE_MAKE_PROGRAM=" + path_utf8(
#ifdef _WIN32
                    package_root / "tools/ninja.exe"
#else
                    host_tool("ninja")
#endif
                ), "-DPython3_EXECUTABLE=" + path_utf8(
#ifdef _WIN32
                    package_root / "tools/python/python.exe"
#else
                    host_tool("python3")
#endif
                )};
            if (clang_sdk()) {
                // The pinned LLVM compiles and links (lld); on Windows the environment above provides the MSVC STL,
                // CRT and Windows SDK.
                const auto bin = llvm_bin();
                for (const auto& [variable, tool] : {
#ifdef _WIN32
                         std::pair{"CMAKE_C_COMPILER", "clang.exe"}, {"CMAKE_CXX_COMPILER", "clang++.exe"},
                         {"CMAKE_AR", "llvm-ar.exe"}, {"CMAKE_RC_COMPILER", "llvm-rc.exe"}, {"CMAKE_MT", "llvm-mt.exe"}
#else
                         std::pair{"CMAKE_C_COMPILER", "clang"}, {"CMAKE_CXX_COMPILER", "clang++"},
                         {"CMAKE_AR", "llvm-ar"}, {"CMAKE_RANLIB", "llvm-ranlib"}
#endif
                     }) {
                    if (!fs::exists(bin / tool)) throw SetupRequired("The pinned LLVM compiler is not installed. Use the launcher to set it up.");
                    const auto generic = (bin / tool).generic_u8string();  // CMake parses backslashes as escapes
                    args.emplace_back(std::string("-D") + variable + ":FILEPATH=" + std::string(generic.begin(), generic.end()));
                }
                args.emplace_back("-DCMAKE_LINKER_TYPE=LLD");
            }
            if (fs::exists(cache)) {
                const auto utf8 = (package_root / "sdk").generic_u8string();
                const auto source = "CMAKE_HOME_DIRECTORY:INTERNAL=" + std::string(utf8.begin(), utf8.end());
                if (read_text(cache).find(source + "\n") == std::string::npos) args.emplace_back("--fresh");
            }
            run_tool(cmake_tool(), args, build_root(), game.dir / "configure.log");
        }
    }
    run_tool(cmake_tool(), {"--build", path_utf8(build_root()), "--target", "ps2n-game-" + game.id},
             build_root(), game.dir / "build.log");
}

struct ExecModule {
    Game game;
    std::string config;
    std::set<std::string> entries;  // captured function starts and code pointers, "0x..."
    std::vector<uint32_t> imports;  // functions of the game that a disc module calls
    uint32_t base = 0, size = 0;
};

// "magic\nkey=value..." receipts written by ps2n-game; exactly `keys`, each once.
std::map<std::string, std::string> read_receipt(const fs::path& path, std::string_view magic,
                                                std::initializer_list<std::string_view> keys) {
    std::istringstream input(read_text(path));
    std::string line;
    if (!std::getline(input, line) || line != magic)
        throw std::runtime_error("unsupported receipt: " + path_utf8(path));
    std::map<std::string, std::string> fields;
    while (std::getline(input, line)) {
        const auto equal = line.find('=');
        if (equal == line.npos || !fields.emplace(line.substr(0, equal), line.substr(equal + 1)).second)
            throw std::runtime_error("malformed receipt: " + path_utf8(path));
    }
    if (fields.size() != keys.size() ||
        !std::all_of(keys.begin(), keys.end(), [&](auto key) { return fields.contains(std::string(key)); }))
        throw std::runtime_error("incomplete receipt: " + path_utf8(path));
    return fields;
}

uint32_t receipt_number(const std::map<std::string, std::string>& fields, const char* name) {
    const auto& value = fields.at(name);
    size_t used = 0;
    const auto result = std::stoull(value, &used, 10);
    if (used != value.size() || result > UINT32_MAX || std::to_string(result) != value)
        throw std::runtime_error("invalid receipt number");
    return static_cast<uint32_t>(result);
}

std::string quoted_toml_path(const fs::path& path) {
    const auto generic = path.generic_u8string();
    std::string text;
    for (const char byte : std::string(generic.begin(), generic.end())) {
        if (byte == '"' || byte == '\\') text += '\\';
        if (static_cast<unsigned char>(byte) < 0x20) throw std::runtime_error("control character in native input path");
        text += byte;
    }
    return '"' + text + '"';
}

std::optional<ExecModule> exec_module(const Game& game, const BrowserFirmware& firmware) {
    const auto metadata = game.dir / "exec/current.txt";
    if (!fs::exists(metadata)) return std::nullopt;
    if (!firmware.unpacked) throw std::runtime_error("executable receipt has no matching firmware payload");
    const auto fields = read_receipt(metadata, "ps2n-exec-image-v1",
        {"sha256", "parent_sha256", "load_address", "size", "entry"});
    const auto& image = *firmware.unpacked;
    const auto identity = sha256_hex(image.bytes);
    if (fields.at("sha256") != identity || fields.at("parent_sha256") != firmware.bios.sha256 ||
        game.rom0_sha256 != firmware.bios.sha256)
        throw std::runtime_error("executable receipt belongs to different firmware content");
    const auto base = receipt_number(fields, "load_address"), size = receipt_number(fields, "size"),
        entry = receipt_number(fields, "entry");
    if (base != image.load_address || size != image.bytes.size() || size < 4 || (entry & 3u) ||
        entry < base || uint64_t(entry) + 4 > uint64_t(base) + size)
        throw std::runtime_error("executable receipt range differs from its firmware payload");
    const auto binary = fs::absolute(game.dir / "exec" / (identity + ".bin"));
    if (sha256_file(binary) != identity) throw std::runtime_error("prepared executable image changed");
    ExecModule module;
    module.game.id = identity;
    module.game.dir = fs::path(build_root()) / "ee-aot" / identity;
    module.game.elf = path_utf8(binary);
    module.game.native_output = "g";
    module.base = base; module.size = size;
    module.config = "[general]\ninput = " + quoted_toml_path(binary) + "\noutput = \"g\"\nmodule_id = \"" +
        identity + "\"\noutput_worker_threads = 8\n[raw_image]\nload_address = " + std::to_string(base) +
        "\nentry = " + std::to_string(entry) + "\n";
    return module;
}

// Code the game linked into RAM itself, captured by ps2n-game when control first reached it
// (ee-load/<sha256>.txt with the .bin image, .functions symbol starts and .live import sites).
std::vector<ExecModule> loaded_modules(const Game& game) {
    std::vector<ExecModule> modules;
    const auto directory = game.dir / "ee-load";
    if (!fs::exists(directory)) return modules;
    for (const auto& item : fs::directory_iterator(directory)) {
        if (item.path().extension() != ".txt") continue;
        const auto fields = read_receipt(item.path(), "ps2n-loaded-image-v1", {"sha256", "load_address", "size", "entry"});
        const auto& identity = fields.at("sha256");
        const auto base = receipt_number(fields, "load_address"), size = receipt_number(fields, "size"),
            entry = receipt_number(fields, "entry");
        const auto binary = fs::absolute(directory / (identity + ".bin"));
        if (path_utf8(item.path().stem()) != identity || sha256_file(binary) != identity || fs::file_size(binary) != size ||
            (entry & 3u) || entry < base || uint64_t(entry) + 4 > uint64_t(base) + size)
            throw std::runtime_error("loaded-image receipt differs from its image: " + path_utf8(item.path()));
        ExecModule module;
        module.game.id = identity;
        module.game.dir = fs::path(build_root()) / "ee-aot" / identity;
        module.game.elf = path_utf8(binary);
        module.game.native_output = "g";
        module.base = base; module.size = size;
        std::ostringstream entries;
        std::istringstream functions(read_text(directory / (identity + ".functions")));
        const char* separator = "";
        for (std::string line; std::getline(functions, line); separator = ", ") {
            std::ostringstream target;
            target << "0x" << std::hex << std::stoul(line);
            module.entries.insert(target.str());
            entries << separator << "\"entry@" << target.str() << '"';
        }
        module.config = "[general]\ninput = " + quoted_toml_path(binary) + "\noutput = \"g\"\nmodule_id = \"" +
            identity + "\"\noutput_worker_threads = 8\nlive_immediates = " +
            quoted_toml_path(fs::absolute(directory / (identity + ".live"))) + "\nentry_points = [" + entries.str() +
            "]\n[raw_image]\nload_address = " + std::to_string(base) + "\nentry = " + std::to_string(entry) + "\n";
        modules.push_back(std::move(module));
    }
    return modules;
}

// xff2 modules among the disc files (code a game links into RAM itself, as Shadow of the Colossus
// does): each is linked here at a fixed address and translated as a relocatable EE module, which the
// game binds wherever its loader places it. Found from the files alone, before any session runs.
// xff/<sha256>.txt names each for the game build.
std::vector<fs::path> xff_files(const fs::path& root) {
    std::vector<fs::path> files;
    if (!fs::exists(root)) return files;
    for (const auto& item : fs::recursive_directory_iterator(root)) {
        if (!item.is_regular_file() || item.file_size() < 0x70 || item.file_size() > 0x01000000u) continue;
        std::ifstream input(item.path(), std::ios::binary);
        char magic[4]{};
        if (input.read(magic, 4) && std::string_view(magic, 4) == "xff2") files.push_back(item.path());
    }
    std::sort(files.begin(), files.end());
    return files;
}

constexpr uint32_t kLinkHeader = 0x01000000u;

// A module linked at kLinkHeader, as the relocatable EE module the game build translates.
ExecModule relocatable_module(const Game& game, const ps2native::LinkedXffModule& linked, const std::string& source) {
    const auto& found = linked.module;
    const auto& code = found.code.front();
    const auto identity = sha256_hex(linked.text);
    ExecModule module;
    module.game.id = identity;
    module.game.dir = fs::path(build_root()) / "ee-aot" / identity;
    module.game.native_output = "g";
    module.base = code.address; module.size = code.size;
    ps2native::create_directories(module.game.dir);
    const auto image = fs::absolute(module.game.dir / "image.bin");
    module.game.elf = path_utf8(image);
    if (!fs::exists(image) || sha256_file(image) != identity) ps2native::write_file_atomically(image, linked.text);
    // Imports stay live (read from RAM); words relocated against the module's own sections hold
    // load-address dependent values: HI16/LO16 are read from RAM, calls keep their module-relative target.
    std::string live;
    for (const auto& site : found.live) live += std::to_string(site.address) + ' ' + std::to_string(site.type) + '\n';
    for (const auto& site : found.relocated)
        live += std::to_string(site.address) + ' ' + (site.type == 5 || site.type == 6 ? std::to_string(site.type) : "1") + '\n';
    const auto livePath = module.game.dir / "live.txt";
    if (!fs::exists(livePath) || read_text(livePath) != live) write_text(livePath, live);
    std::ostringstream entries;
    const char* separator = "";
    const auto add = [&](uint32_t address) {
        if (address - code.address >= code.size) return;
        std::ostringstream target;
        target << "0x" << std::hex << address;
        if (module.entries.insert(target.str()).second) {
            entries << separator << "\"entry@" << target.str() << '"';
            separator = ", ";
        }
    };
    module.imports = found.imports;
    for (const auto address : found.functions) add(address);
    for (const auto address : found.pointers) add(address);
    const uint32_t entry = found.functions.empty() ? code.address : found.functions.front();
    module.config = "[general]\ninput = " + quoted_toml_path(image) + "\noutput = \"g\"\nmodule_id = \"" +
        identity + "\"\noutput_worker_threads = 8\nlive_immediates = " + quoted_toml_path(fs::absolute(livePath)) +
        "\nentry_points = [" + entries.str() + "]\n[raw_image]\nload_address = " + std::to_string(code.address) +
        "\nentry = " + std::to_string(entry) + "\nrelocatable = true\n";
    const auto receipt = game.dir / "xff" / (identity + ".txt");
    const auto text = "ps2n-xff-module-v1\nsha256=" + identity + "\nsource=" + source + "\n";
    ps2native::create_directories(receipt.parent_path());
    if (!fs::exists(receipt) || read_text(receipt) != text) write_text(receipt, text);
    return module;
}

std::vector<ExecModule> xff_modules(const Game& game) {
    std::vector<ExecModule> modules;
    const auto root = game.dir / "cd";
    for (const auto& path : xff_files(root))
        modules.push_back(relocatable_module(game, ps2native::link_xff_file(read_file(path), kLinkHeader),
                                             path_utf8(fs::relative(path, root))));
    return modules;
}

// SNR2 modules, which games pack in their archives (God Hand has one per stage). Only a boot program that carries
// the tables of that loader has any, so no other disc is searched. Files start on a sector, inside an archive too.
struct SnrModules {
    std::vector<ps2native::LoadedXffModule::LiveSite> live;  // the boot program's own words the loader rewrites
    std::vector<ps2native::LinkedXffModule> linked;
    std::vector<std::string> sources;
    std::vector<std::vector<uint8_t>> files;
};
const SnrModules& snr_files(const Game& game) {
    static std::map<fs::path, SnrModules> discs;  // reading an archive takes seconds and preparation asks more than once
    const auto [entry, added] = discs.try_emplace(game.dir);
    auto& found = entry->second;
    const auto root = game.dir / "cd", boot = root / from_utf8(game.elf);
    if (!added || game.browser() || !fs::is_regular_file(boot)) return found;
    std::optional<ps2native::SnrProgram> program;
    try { program = ps2native::read_snr_program(parse_ee_elf(read_file(boot))); }
    catch (const std::exception&) { return found; }  // a boot program with its own layout; its preparation reports it
    if (!program) return found;
    found.live = program->live;
    std::vector<fs::path> files;
    for (const auto& item : fs::recursive_directory_iterator(root)) if (item.is_regular_file()) files.push_back(item.path());
    std::sort(files.begin(), files.end());
    std::set<std::vector<uint8_t>> known;
    for (const auto& path : files) {
        constexpr size_t sector = 2048, block = 4096 * sector;
        std::ifstream input(path, std::ios::binary);
        std::vector<uint64_t> starts;
        std::vector<char> data(block);
        for (uint64_t at = 0; input.read(data.data(), block) || input.gcount(); at += block)
            for (size_t i = 0; i + 4 <= size_t(input.gcount()); i += sector)
                if (std::string_view(&data[i], 4) == "SNR2") starts.push_back(at + i);
        const auto size = fs::file_size(path);
        for (const auto start : starts) {
            input.clear();
            input.seekg(static_cast<std::streamoff>(start));
            uint8_t head[0x30]{};  // the last word is the module's size
            input.read(reinterpret_cast<char*>(head), sizeof(head));
            const uint32_t length = head[0x2c] | head[0x2d] << 8 | head[0x2e] << 16 | uint32_t{head[0x2f]} << 24;
            if (!input || length < sizeof(head) || length > size - start) continue;
            std::vector<uint8_t> file(length);
            input.seekg(static_cast<std::streamoff>(start));
            input.read(reinterpret_cast<char*>(file.data()), static_cast<std::streamsize>(file.size()));
            file.resize(ps2native::snr_module_at(file).size());
            if (file.empty() || !known.insert(file).second) continue;
            const auto source = path_utf8(fs::relative(path, root)) + (start ? "@" + std::to_string(start) : "");
            try { found.linked.push_back(ps2native::link_snr_module(file, kLinkHeader, *program)); }
            catch (const std::exception& error) {
                std::cout << "Module " << source << " left out: " << error.what() << "\n";
                continue;
            }
            found.sources.push_back(source);
            found.files.push_back(std::move(file));
        }
    }
    return found;
}

std::vector<ExecModule> snr_modules(const Game& game) {
    std::vector<ExecModule> modules;
    const auto& found = snr_files(game);
    // Stages without code of their own share it but for their names, and the words the loader writes tell nothing apart.
    std::set<std::vector<uint8_t>> translated;
    for (size_t i = 0; i < found.linked.size(); ++i) {
        auto key = found.linked[i].text;
        const auto& module = found.linked[i].module;
        const auto rewritten = [&](const ps2native::LoadedXffModule::LiveSite& site, uint8_t type) {
            const auto at = site.address - module.code.front().address;
            key[at] = key[at + 1] = 0xff; key[at + 2] = 0xfe; key[at + 3] = type;
        };
        for (const auto& site : module.live) rewritten(site, site.type);
        for (const auto& site : module.relocated) if (site.type != 4) rewritten(site, uint8_t(site.type + 8));
        if (translated.insert(std::move(key)).second) modules.push_back(relocatable_module(game, found.linked[i], found.sources[i]));
    }
    return modules;
}

// Every module of the disc that its loader places in RAM.
std::vector<ExecModule> disc_modules(const Game& game) {
    auto modules = xff_modules(game);
    for (auto& module : snr_modules(game)) modules.push_back(std::move(module));
    return modules;
}

// The boot program's calls into modules are rewritten in RAM as they load: its translation reads them there.
void declare_live_words(const Game& game) {
    const auto& live = snr_files(game).live;
    if (live.empty()) return;
    std::string words;
    for (const auto& site : live) words += std::to_string(site.address) + ' ' + std::to_string(site.type) + '\n';
    const std::span bytes(reinterpret_cast<const uint8_t*>(words.data()), words.size());
    const auto path = fs::absolute(game.dir / ("live-" + sha256_hex(bytes).substr(0, 16) + ".txt"));
    if (!fs::exists(path) || read_text(path) != words) write_text(path, words);
    auto config = read_text(game.dir / "config.toml");
    const auto line = "live_immediates = " + quoted_toml_path(path);
    if (config.find(line) != config.npos) return;
    const auto general = config.find("[general]");
    if (general == config.npos) throw std::runtime_error("config.toml has no [general] table");
    if (const auto old = config.find("\nlive_immediates = "); old != config.npos)
        config.erase(old + 1, config.find('\n', old + 1) - old);
    config.insert(config.find('\n', general) + 1, line + "\n");
    write_text(game.dir / "config.toml", config);
}

// The disc's other EE executables, which its boot program may start with LoadExecPS2 (a movie player, a launcher).
std::vector<fs::path> disc_programs(const Game& game) {
    std::vector<fs::path> files;
    const auto root = game.dir / "cd";
    if (game.browser() || !fs::exists(root)) return files;
    for (const auto& item : fs::recursive_directory_iterator(root)) {
        if (!item.is_regular_file() || item.file_size() > 0x02000000u ||
            fs::equivalent(item.path(), root / from_utf8(game.elf))) continue;
        std::ifstream input(item.path(), std::ios::binary);
        char magic[4]{};
        if (!input.read(magic, 4) || std::string_view(magic, 4) != "\177ELF") continue;
        try { (void)parse_ee_elf(read_file(item.path())); }
        catch (const std::exception&) { continue; }  // an IOP module, or data no loader would accept
        files.push_back(item.path());
    }
    std::sort(files.begin(), files.end());
    return files;
}

// VU programs are compiled by the offline VU recompiler into vu/programs_<n>.cpp: the microcode found in the
// game executable and its xff2 modules (ps2n_vu_discover.h), so the first run already has it. Preparation reads
// only the original files; what a session ran without a translation (vu/programs.txt) is a diagnostic, never an
// input. A program matches by content at run time, so one that never runs only costs code size.
void generate_vu_programs(const Game& game, const std::vector<uint8_t>& unpacked) {
    const auto directory = game.dir / "vu";
    // The content's own executable; for the Browser also every disc prepared for its session, so a game started
    // from the Browser runs the same compiled programs as when launched directly.
    std::vector<fs::path> sources{game.dir / "cd" / from_utf8(game.elf)};
    for (auto& program : disc_programs(game)) sources.push_back(std::move(program));
    if (game.browser() && fs::exists(game.dir / "session"))
        for (const auto& disc : fs::directory_iterator(game.dir / "session")) {
            if (disc.path().extension() != ".txt") continue;
            const auto fields = read_receipt(disc.path(), "ps2n-console-disc-v1",
                {"id", "sha256", "elf_sha256", "game_directory", "elf", "cd_image", "guest", "disc_type", "image_size"});
            sources.push_back(from_utf8(fields.at("elf")));
            for (auto& program : disc_programs(load_game(fields.at("game_directory")))) sources.push_back(std::move(program));
        }
    std::vector<ps2n_vu::Program> programs;
    std::map<std::pair<uint32_t, std::vector<uint32_t>>, size_t> index;
    std::set<fs::path> scanned;
    for (const auto& elf_path : sources) {
        std::vector<uint8_t> elf;
        if (fs::is_regular_file(elf_path)) elf = read_file(elf_path);
        // Packed OSDSYS keeps VU uploads in the payload extracted from ROM0. Never mix it into a disc.
        if (elf_path == sources.front()) ps2n_vu::append_image(elf, unpacked);
        // Its modules belong to a boot program; another executable of the disc only brings its own microcode.
        if (scanned.insert(elf_path.parent_path()).second)
            for (const auto& module : xff_files(elf_path.parent_path()))
                ps2n_vu::append_image(elf, read_file(module));
        if (elf_path == sources.front())
            for (const auto& module : snr_files(game).files) ps2n_vu::append_image(elf, module);
        auto discovery = ps2n_vu::discover(elf);
        if (discovery.images)
            std::cout << "VU microcode in " << path_utf8(elf_path.filename()) << ": " << discovery.images << " images ("
                      << discovery.rawImages << " outside MPG uploads), " << discovery.bodies << " routine bodies, "
                      << discovery.entries << " entries\n";
        // The same program from two discs (a shared library) is compiled once, with every entry.
        for (auto& program : discovery.programs) {
            auto [it, added] = index.emplace(std::make_pair(program.unit, program.words), programs.size());
            if (added) {
                programs.push_back(std::move(program));
                continue;
            }
            auto& entries = programs[it->second].entries;
            for (const auto& entry : program.entries)
                if (std::find(entries.begin(), entries.end(), entry) == entries.end()) entries.push_back(entry);
        }
    }
    // About one megabyte of C++ per translation unit: the compiler's memory stays bounded.
    constexpr size_t file_bytes = 1024 * 1024;
    std::vector<std::string> files;
    std::string code, registration;
    size_t compiled = 0, failed = 0, nodes = 0;
    const auto flush = [&] {
        if (code.empty()) return;
        const auto name = "programs_" + std::to_string(files.size());
        files.push_back(ps2x::vu::translationUnitPrologue() + code + "void ps2n_vu_" + name + "()\n{\n" + registration +
                        "}\n");
        code.clear();
        registration.clear();
    };
    for (const auto& program : programs) {
        ps2x::vu::ProgramSource source;
        source.unit = program.unit ? ps2x::vu::Unit::VU1 : ps2x::vu::Unit::VU0;
        source.lo = program.lo;
        source.words = program.words;
        for (const auto& [offset, state] : program.entries) source.entries.push_back({program.lo + offset, state});
        const auto symbol = "vu_" + ps2x::vu::programId(source);
        const auto result = ps2x::vu::compileProgram(source, symbol);
        if (!result.ok) {
            ++failed;
            continue;
        }
        ++compiled;
        nodes += result.nodes;
        code += result.code;
        registration += "    VuAot::registerProgram(" + result.program + ");\n";
        if (code.size() >= file_bytes) flush();
    }
    flush();
    if (!programs.empty())
        std::cout << "VU programs: " << compiled << " compiled (" << nodes << " blocks), " << failed << " left to the core\n";
    if (!files.empty()) ps2native::create_directories(directory);
    for (size_t index = 0; index < files.size(); ++index) {
        const auto path = directory / ("programs_" + std::to_string(index) + ".cpp");
        if (!fs::exists(path) || read_text(path) != files[index]) write_text(path, files[index]);
    }
    if (!fs::exists(directory)) return;
    for (const auto& entry : fs::directory_iterator(directory)) {
        const auto file = path_utf8(entry.path().filename());
        // Sources of an earlier layout or of programs no longer recorded.
        const bool stale_program = file.rfind("programs_", 0) == 0 && entry.path().extension() == ".cpp" &&
            std::stoul(file.substr(9)) >= files.size();
        const bool old_block = file.rfind("blocks_", 0) == 0 && entry.path().extension() == ".cpp";
        if (stale_program || old_block) fs::remove(entry.path());
    }
}

bool add_entry_points(const Game& game, const std::set<std::string>& targets);

void prepare_disc_programs(const Game& game);

void prepare_module(const ExecModule& module) {
    ps2native::create_directories(module.game.dir / module.game.native_output);
    // A recapture can list more starts (code pointers); keep the entry points learned since.
    if (!fs::exists(module.game.dir / "config.toml")) write_text(module.game.dir / "config.toml", module.config);
    else (void)add_entry_points(module.game, module.entries);
    run_tool(recompiler(), {"config.toml", "--describe-inputs", "generation.inputs"},
        module.game.dir, module.game.dir / "recomp.log");
    if (generation_current(module.game)) return;
    try { recompile(module.game); }
    catch (...) {
        // CMake configures every module folder: one without sources would stop the build of the other games.
        const auto output = module.game.dir / module.game.native_output;
        if (!fs::exists(output / "register_functions.cpp")) fs::remove_all(output);
        throw;
    }
}

bool restore_runtime_stubs(const Game& game);

void ensure_prepared(Game& game, bool configure = false) {
    configure = attach_console_firmware(game) || configure;
    std::vector<uint8_t> unpacked;
    if (game.browser()) {
        auto firmware = load_browser_firmware_files(from_utf8(game.rom0), game.console_profile,
            from_utf8(game.nvm), {game.rom0_sha256}, {game.nvm_sha256});
        if (sha256_file(game.dir / "cd" / from_utf8(game.elf)) != sha256_hex(firmware.program.bytes))
            throw std::runtime_error("Prepared OSDSYS differs from the selected ROM0");
        if (firmware.unpacked) unpacked = std::move(firmware.unpacked->bytes);
    }
    const auto prepare_modules = [&] {
        if (game.browser()) {
            const auto firmware = load_browser_firmware_files(from_utf8(game.rom0), game.console_profile,
                from_utf8(game.nvm), {game.rom0_sha256}, {game.nvm_sha256});
            if (auto module = exec_module(game, firmware)) prepare_module(*module);
            const auto discs = game.dir / "session";
            if (fs::exists(discs)) for (const auto& disc : fs::directory_iterator(discs)) {
                if (disc.path().extension() != ".txt") continue;
                const auto fields = read_receipt(disc.path(), "ps2n-console-disc-v1",
                    {"id", "sha256", "elf_sha256", "game_directory", "elf", "cd_image", "guest", "disc_type", "image_size"});
                const auto content = load_game(fields.at("game_directory"));
                for (const auto& module : loaded_modules(content)) prepare_module(module);
                for (const auto& module : disc_modules(content)) prepare_module(module);
                prepare_disc_programs(content);
            }
        }
        for (const auto& module : loaded_modules(game)) prepare_module(module);
        for (const auto& module : disc_modules(game)) prepare_module(module);
        prepare_disc_programs(game);
    };
    apply_build_environment();
    // Configuring requires every captured module translated, and building the tools configures.
    if (fs::exists(fs::path(recompiler()))) prepare_modules();
    if (package_root.empty())
        run_tool(cmake_tool(), {"--build", path_utf8(build_root()), "--target", "ps2recomp_tools"},
                 build_root(), game.dir / "build.log");
    prepare_modules();  // a rebuilt recompiler regenerates; unchanged inputs are skipped
    // Functions of the game's own image that captured modules import: declared together instead of
    // one learning round (session, recompile, build) per first call.
    std::set<std::string> imports;
    const auto modules = loaded_modules(game);
    for (const auto& module : modules) {
        const auto list = game.dir / "ee-load" / (module.game.id + ".imports");
        if (!fs::exists(list)) continue;
        std::istringstream lines(read_text(list));
        for (std::string line; std::getline(lines, line);) {
            const auto address = std::stoull(line);
            if (std::none_of(modules.begin(), modules.end(), [&](const ExecModule& m) {
                    return address >= m.base && address < uint64_t(m.base) + m.size; })) {
                std::ostringstream target;
                target << "0x" << std::hex << address;
                imports.insert(target.str());
            }
        }
    }
    // The disc's modules name the functions of the game that they call: the files tell them all up front.
    for (const auto& module : disc_modules(game))
        for (const auto address : module.imports) {
            std::ostringstream target;
            target << "0x" << std::hex << address;
            imports.insert(target.str());
        }
    if (add_entry_points(game, imports)) std::cout << "Declared entry points the game's modules import\n";
    restore_heuristic_stores(game);
    restore_runtime_stubs(game);
    declare_live_words(game);
    ps2native::create_directories(game.dir / "generated");
    run_tool(recompiler(), {"config.toml", "--describe-inputs", "generation.inputs"},
             game.dir, game.dir / "recomp.log");
    if (!generation_current(game)) recompile(game);
    generate_vu_programs(game, unpacked);
    build(game, configure);
}

fs::path game_executable(const Game& game) {
    const auto name = from_utf8("ps2n-game-" + game.id + PS2N_EXE_SUFFIX);
    const auto current = fs::path(runtime_directory()) / name;
    // A game prepared before the package changed compiler keeps running its own executable until it is prepared again.
    if (!package_root.empty() && clang_sdk() && !fs::exists(current) && fs::exists(previous_build_root() / "bin" / name))
        return previous_build_root() / "bin" / name;
    return current;
}

// Library code runs as the game's own recompiled code, like reference ports;
// the runtime emulates the hardware and the kernel syscalls beneath it. Only
// clients of IOP services keep runtime handlers until the IOP side speaks the
// SIF RPC protocol (the analyzer's other HLE stubs diverged from the originals,
// e.g. libgraph placed Z over a display buffer).
bool runtime_owned_stub(const std::string& line) {
    static const std::array<std::string_view, 14> prefixes = {
        "sceSif", "_sceSif", "isceSif", "_sceRpc", "sceCd", "_sceCd", "sceMc", "mce",
        "scePad", "sceFs", "_sceFs", "sceDeci2", "sceTty", "sceIo"};
    // libkernel routines that patch or extend the kernel (kCopy/SetSyscall)
    // belong to the runtime, which is the kernel here.
    static const std::array<std::string_view, 21> names = {
        "sceOpen", "sceClose", "sceLseek", "sceRead", "sceWrite", "sceIoctl", "sceGetstat",
        "InitThread", "InitAlarm", "InitTLB", "InitTLBFunctions", "InitTLB32MB", "InitExecPS2", "InitOsd",
        "StartThread", "iWakeupThread", "iRotateThreadReadyQueue", "SetAlarm", "iSetAlarm", "ReleaseAlarm",
        "iReleaseAlarm"};
    const auto start = line.find('"');
    if (start == std::string::npos) return true;
    auto end = line.find_first_of("@\"", start + 1);
    if (end == std::string::npos) return true;
    const std::string_view name(line.data() + start + 1, end - start - 1);
    if (std::find(names.begin(), names.end(), name) != names.end()) return true;
    // libpad2 talks to the disc's own dbcman, which runs on the IOP; a runtime handler for part of it
    // (the analyzer names only some entries) leaves the rest speaking to a driver it never linked.
    if (name.starts_with("scePad2")) return false;
    return std::any_of(prefixes.begin(), prefixes.end(), [&](std::string_view p) { return name.starts_with(p); });
}

bool restore_runtime_stubs(const Game& game) {
    const auto path = game.dir / "config.toml";
    std::istringstream original(read_text(path));
    std::string config;
    bool in_stubs = false, declared = false, general = false;
    int removed = 0;
    for (std::string line; std::getline(original, line);) {
        const bool cr = line.ends_with('\r');
        if (cr) line.pop_back();
        const std::string end = cr ? "\r\n" : "\n";
        // An executable that kept its symbols follows the same list: a name alone replaces nothing.
        if (line == "symbol_stubs = false") { declared = true; continue; }
        if (line.starts_with("stubs = [")) in_stubs = line.find(']') == line.npos;
        else if (line.starts_with("]")) in_stubs = false;
        else if (in_stubs && !runtime_owned_stub(line)) { ++removed; continue; }
        config += line + end;
        if (line != "[general]") continue;
        general = true;
        config += "symbol_stubs = false" + end;
    }
    if (!removed && (declared || !general)) return false;
    write_text(path, config);
    if (removed) std::cout << "Restored " << removed << " guest library functions to the current preparation policy\n";
    return true;
}

void analyze(const Game& game, const fs::path& elf) {
    run_tool(analyzer(), {path_utf8(elf), "config.toml"}, game.dir, game.dir / "analyzer.log");
    std::istringstream original(read_text(game.dir / "config.toml"));
    std::string config;
    for (std::string line; std::getline(original, line);) {
        if (line.starts_with("input = ")) {
            const auto generic = fs::absolute(elf).generic_u8string();
            line = "input = \"" + std::string(generic.begin(), generic.end()) + "\"";
        }
        else if (line.starts_with("output = ")) line = "output = \"generated/\"";
        config += line + "\n";
    }
    write_text(game.dir / "config.toml", config);
    restore_runtime_stubs(game);
}

void analyze(const Game& game) { analyze(game, game.dir / "cd" / from_utf8(game.elf)); }

Game prepare_browser(const fs::path& rom0, const std::string& profile, const fs::path& nvm, bool build_content = true) {
    const auto firmware = load_browser_firmware_files(rom0, profile, nvm);
    Game game;
    game.id = "bios-" + firmware.bios.sha256;
    game.dir = games_root() / game.id;
    game.elf = "OSDSYS";
    game.rom0 = path_utf8(fs::absolute(rom0)); game.rom0_sha256 = firmware.bios.sha256;
    game.console_profile = profile;
    game.nvm = path_utf8(nvm) == kVirtualNvmArgument ? std::string(kVirtualNvmArgument) : path_utf8(fs::absolute(nvm)); game.nvm_sha256 = firmware.nvm.sha256;
    ps2native::create_directories(game.dir / "cd");
    const auto elf = game.dir / "cd" / game.elf;
    if (!fs::exists(elf) || sha256_file(elf) != sha256_hex(firmware.program.bytes))
        write_file_atomically(elf, firmware.program.bytes);
    // Keep learned entries and unchanged native objects for this exact ROM0.
    if (!fs::exists(game.dir / "config.toml")) analyze(game);
    std::string metadata = "id=" + game.id + "\nelf=" + game.elf + "\nrom0=" + game.rom0 +
        "\nrom0_sha256=" + game.rom0_sha256 + "\nconsole_profile=" + profile +
        "\nnvm=" + game.nvm + "\nnvm_sha256=" + game.nvm_sha256 + "\n";
    // Compile ROM IRX in place by identity; never copy original modules into the content tree.
    std::string romModules;
    for (const auto& module : firmware.bios.modules) {
        const auto image = std::span(firmware.bios.rom0).subspan(module.offset, module.size);
        if (image.size() < 52 || image[0] != 0x7f || image[1] != 'E' || image[2] != 'L' || image[3] != 'F' ||
            image[4] != 1 || image[5] != 1 || image[18] != 8 || image[19] != 0 ||
            image[17] != 0xff || (image[16] != 0x80 && image[16] != 0x81)) continue;
        romModules += "iop_rom_module=" + std::to_string(module.offset) + ":" + std::to_string(module.size) +
            ":" + sha256_hex(image) + "\n";
    }
    metadata += romModules;
    const auto metadataPath = game.dir / "game.txt";
    const auto previous = fs::exists(metadataPath) ? read_text(metadataPath) : std::string{};
    std::istringstream lines(previous);
    for (std::string line; std::getline(lines, line);) {
        const auto key = line.substr(0, line.find('='));
        if (key == "id" || key == "elf" || key == "rom0" || key == "rom0_sha256" ||
            key == "console_profile" || key == "nvm" || key == "nvm_sha256" || key == "iop_rom_module") continue;
        metadata += line + "\n";
    }
    // CMake watches this file: an unchanged Browser must reuse its prepared build.
    if (metadata != previous) write_text(metadataPath, metadata);
    // The verified ROM decompressor is already available offline: prepare its payload
    // before opening the console, instead of ending a session to discover it.
    if (firmware.unpacked) {
        const auto& image = *firmware.unpacked;
        const auto identity = sha256_hex(image.bytes);
        const auto directory = game.dir / "exec";
        ps2native::create_directories(directory);
        const auto binary = directory / (identity + ".bin");
        if (!fs::exists(binary) || sha256_file(binary) != identity)
            write_file_atomically(binary, image.bytes);
        const auto receipt = "ps2n-exec-image-v1\nsha256=" + identity +
            "\nparent_sha256=" + firmware.bios.sha256 + "\nload_address=" +
            std::to_string(image.load_address) + "\nsize=" + std::to_string(image.bytes.size()) +
            "\nentry=" + std::to_string(image.load_address) + "\n";
        const auto current = directory / "current.txt";
        if (!fs::exists(current) || read_text(current) != receipt) write_text(current, receipt);
    }
    if (build_content) ensure_prepared(game);
    return game;
}

// A standalone ELF (such as a ps2autotests program) is prepared like a disc whose only file is
// that ELF; its empty disc image makes any raw sector read fail visibly.
Game prepare_elf(const fs::path& input) {
    Game game;
    game.id = "elf-" + game_id(path_utf8(input.filename()));
    game.dir = games_root() / game.id;
    game.elf = path_utf8(input.filename());
    std::cout << "Preparing " << path_utf8(input) << " (" << game.id << ") in " << path_utf8(game.dir) << "\n";
    ps2native::create_directories(game.dir / "cd");
    fs::copy_file(input, game.dir / "cd" / input.filename(), fs::copy_options::overwrite_existing);
    std::ofstream(game.dir / "disc.iso", std::ios::binary | std::ios::trunc);
    game.cd_image = path_utf8(game.dir / "disc.iso");
    analyze(game);
    write_text(game.dir / "game.txt", disc_metadata(game));
    ensure_prepared(game);
    std::cout << "Prepared " << path_utf8(game_executable(game)) << "\n";
    return game;
}

Game prepare(const fs::path& input) {
    {
        auto extension = path_utf8(input.extension());
        std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return std::tolower(c); });
        if (extension == ".elf") return prepare_elf(input);
    }
    const auto image = disc_image(input);
    DiscImage disc(image);
    const auto boot = disc.boot_path();
    Game game;
    game.id = game_id(boot);
    game.dir = games_root() / game.id;
    game.elf = boot.substr(0, boot.find(';'));
    std::replace(game.elf.begin(), game.elf.end(), '\\', '/');
    if (!game.elf.empty() && game.elf.front() == '/') game.elf.erase(0, 1);
    std::cout << "Preparing " << disc.volume_id() << " (" << game.id << ") in " << path_utf8(game.dir) << "\n";
    ps2native::create_directories(game.dir);

    std::cout << "Extracting disc files...\n";
    extract(disc, {}, game.dir / "cd");
    if (!disc.raw_sectors()) {
        game.cd_image = path_utf8(fs::absolute(image));  // already user sectors: no copy
    } else {
        write_user_image(disc, game.dir / "disc.iso");
        game.cd_image = path_utf8(game.dir / "disc.iso");
    }

    std::cout << "Analyzing " << game.elf << "...\n";
    // Re-analysis rewrites config.toml from the original files alone: no entry point of an earlier preparation or
    // session carries over (the imports of modules prepared from the disc are declared again when they build).
    analyze(game);
    fs::remove_all(game.dir / "programs");  // generated; the disc's other executables are analyzed again too
    write_text(game.dir / "game.txt", disc_metadata(game));

    std::cout << "Recompiling with PS2Recomp...\n";
    ensure_prepared(game);
    std::cout << "Prepared " << path_utf8(game_executable(game)) << "\n";
    return game;
}

// `game.dir` holds the analysis of `executable`.
std::string prepare_console_elf(const Game& game, const fs::path& executable) {
    const auto elf = parse_ee_elf(read_file(executable));
    uint32_t base = 0x02000000u, end = 0;
    for (const auto& segment : elf.segments) {
        base = std::min(base, segment.vaddr);
        end = std::max(end, segment.vaddr + segment.memory_size);
    }
    std::vector<uint8_t> image((end - base + 3u) & ~3u, 0);
    for (const auto& segment : elf.segments)
        std::copy_n(elf.bytes.data() + segment.file_offset, segment.file_size, image.data() + segment.vaddr - base);
    const auto identity = sha256_hex(image);
    ExecModule module;
    module.game.id = identity;
    module.game.dir = fs::path(build_root()) / "ee-aot" / identity;
    module.game.elf = path_utf8(executable);
    module.game.native_output = "g";
    module.base = base; module.size = static_cast<uint32_t>(image.size());
    std::istringstream config_lines(read_text(game.dir / "config.toml"));
    for (std::string line; std::getline(config_lines, line);) {
        if (line.starts_with("input = ")) line = "input = " + quoted_toml_path(executable);
        else if (line.starts_with("output = ")) line = "output = \"g\"";
        module.config += line + "\n";
    }
    const auto general = module.config.find("[general]");
    if (general == module.config.npos) throw std::runtime_error("Disc preparation has no general table");
    module.config.insert(general + 9, "\nmodule_id = \"" + identity + "\"\n");
    ps2native::create_directories(module.game.dir);
    const auto config = module.game.dir / "config.toml";
    if (!fs::exists(config) || read_text(config) != module.config) write_text(config, module.config);
    prepare_module(module);
    return identity;
}

std::string prepare_console_elf(const Game& game) {
    return prepare_console_elf(game, fs::absolute(game.dir / "cd" / from_utf8(game.elf)));
}

// programs/<name>.txt names each for the build and the running game; programs/<name>/ holds its analysis.
void prepare_disc_programs(const Game& game) {
    const auto root = game.dir / "cd", receipts = game.dir / "programs";
    std::set<fs::path> current;
    for (const auto& file : disc_programs(game)) {
        const auto guest = path_utf8(fs::relative(file, root));
        const auto executable = fs::absolute(file);
        const auto hash = sha256_file(executable);
        Game program;
        program.id = hash.substr(0, 16);
        program.dir = receipts / program.id;
        const auto receipt = receipts / (program.id + ".txt");
        ps2native::create_directories(program.dir);
        if (!fs::exists(program.dir / "config.toml")) {
            std::cout << "Analyzing " << guest << "...\n";
            analyze(program, executable);
            restore_heuristic_stores(program);
        }
        restore_runtime_stubs(program);
        std::string identity;
        try { identity = prepare_console_elf(program, executable); }
        catch (const fs::filesystem_error&) { throw; }
        catch (const std::runtime_error& error) {
            // The game itself is complete. A switch to this program stops with a message, as for any unprepared one.
            std::cout << "Skipping " << guest << ", which cannot be translated: " << error.what() << "\n";
            continue;
        }
        const auto text = "ps2n-disc-program-v1\nsha256=" + identity + "\nelf_sha256=" + hash +
            "\nelf=" + path_utf8(executable) + "\nguest=" + guest + "\n";
        if (!fs::exists(receipt) || read_text(receipt) != text) write_text(receipt, text);
        current.insert(receipt.filename());
    }
    if (!fs::exists(receipts)) return;
    std::vector<fs::path> stale;
    for (const auto& item : fs::directory_iterator(receipts))
        if (item.path().extension() == ".txt" && !current.contains(item.path().filename())) stale.push_back(item.path());
    for (const auto& receipt : stale) fs::remove(receipt);
}

void prepare_console_disc(const Game& browser, const Game& game, uint8_t media_type) {
    restore_runtime_stubs(game);
    const auto identity = prepare_console_elf(game);
    const auto executable = fs::absolute(game.dir / "cd" / from_utf8(game.elf));
    const auto directory = browser.dir / "session";
    ps2native::create_directories(directory);
    const auto receipt = "ps2n-console-disc-v1\nid=" + game.id + "\nsha256=" + identity +
        "\nelf_sha256=" + sha256_file(executable) + "\ngame_directory=" + path_utf8(fs::absolute(game.dir)) +
        "\nelf=" + path_utf8(executable) + "\ncd_image=" + game.cd_image + "\nguest=" + game.elf +
        "\ndisc_type=" + std::to_string(media_type) + "\nimage_size=" + std::to_string(fs::file_size(from_utf8(game.cd_image))) + "\n";
    const auto target = directory / (game.id + ".txt");
    if (!fs::exists(target) || read_text(target) != receipt) write_text(target, receipt);
}

void prepare_console_firmware(const Game& browser) {
    const auto firmware = load_browser_firmware_files(from_utf8(browser.rom0), browser.console_profile,
        from_utf8(browser.nvm), {browser.rom0_sha256}, {browser.nvm_sha256});
    // The original disc-launch program is part of the selected ROM, never a host logo.
    const auto* logo = firmware.bios.find("PS2LOGO");
    if (!logo) return;
    const auto bytes = std::span(firmware.bios.rom0).subspan(logo->offset, logo->size);
    Game program;
    program.id = "rom-PS2LOGO";
    program.dir = browser.dir / "romexec" / "PS2LOGO";
    program.elf = "PS2LOGO";
    ps2native::create_directories(program.dir / "cd");
    const auto executable = program.dir / "cd" / program.elf;
    if (!fs::exists(executable) || sha256_file(executable) != sha256_hex(bytes)) write_file_atomically(executable, bytes);
    if (!fs::exists(program.dir / "config.toml")) analyze(program);
    restore_runtime_stubs(program);
    const auto identity = prepare_console_elf(program);
    const auto receipt = "ps2n-console-rom-v1\nname=PS2LOGO\nsha256=" + identity +
        "\nelf_sha256=" + sha256_hex(bytes) + "\nelf=" + path_utf8(fs::absolute(executable)) + "\n";
    const auto target = browser.dir / "romexec" / "PS2LOGO.txt";
    if (!fs::exists(target) || read_text(target) != receipt) write_text(target, receipt);
    if (const auto unpacked = unpack_ee_payload(parse_ee_elf(bytes))) {
        const auto payloadIdentity = sha256_hex(unpacked->bytes);
        const auto binary = program.dir / (payloadIdentity + ".bin");
        if (!fs::exists(binary) || sha256_file(binary) != payloadIdentity) write_file_atomically(binary, unpacked->bytes);
        ExecModule payload;
        payload.game.id = payloadIdentity;
        payload.game.dir = fs::path(build_root()) / "ee-aot" / payloadIdentity;
        payload.game.elf = path_utf8(fs::absolute(binary)); payload.game.native_output = "g";
        payload.config = "[general]\ninput=" + quoted_toml_path(fs::absolute(binary)) +
            "\noutput=\"g\"\nmodule_id=\"" + payloadIdentity + "\"\n[raw_image]\nload_address=" +
            std::to_string(unpacked->load_address) + "\nentry=" + std::to_string(unpacked->load_address) + "\n";
        prepare_module(payload);
        const auto payloadReceipt = browser.dir / "romexec" / "PS2LOGO-payload.txt";
        const auto payloadMetadata = "sha256=" + payloadIdentity + "\n";
        if (!fs::exists(payloadReceipt) || read_text(payloadReceipt) != payloadMetadata)
            write_text(payloadReceipt, payloadMetadata);
    }
}

int run_console(Game game, const fs::path& control, const std::string& initial) {
    prepare_console_firmware(game);
    ensure_prepared(game);
    const auto firmware = load_browser_firmware_files(from_utf8(game.rom0), game.console_profile,
        from_utf8(game.nvm), {game.rom0_sha256}, {game.nvm_sha256});
    if (firmware.unpacked && !exec_module(game, firmware))
        throw std::runtime_error("Console firmware payload was not prepared before execution");
    std::vector<std::string> arguments{game.elf, "--bios", game.rom0, game.rom0_sha256,
        game.console_profile, game.nvm, game.nvm_sha256, "--console", path_utf8(fs::absolute(control)), initial,
        "--state-root", path_utf8(console_state_root(package_root.empty() ? games_root().parent_path() / "console" : package_data / "console"))};
    // Console sessions never restart for missing code: report the preparation gap intact.
    bool missing = false;
    std::string tail;
    const auto code = run_process(game_executable(game), arguments, game.dir / "cd", game.dir / "console.log",
        [&](std::string_view output) {
            tail.append(output);
            missing = missing || tail.find("[guest-branch:missing-target]") != tail.npos;
            if (tail.size() > 4096) tail.erase(0, tail.size() - 4096);
            return true;
        });
    return missing ? 1 : code;
}

// PS2Recomp reports a guest branch to code it did not emit as an entry.
std::set<std::string> missing_targets(std::string_view log) {
    constexpr std::string_view marker = "[guest-branch:missing-target]", key = " target=0x";
    std::set<std::string> found;
    for (auto at = log.find(marker); at != log.npos; at = log.find(marker, at + 1)) {
        const auto line_end = log.find('\n', at);
        const auto report = log.substr(at, line_end == log.npos ? log.npos : line_end - at);
        if (report.find(" codeRegion=no") != report.npos)
            throw std::runtime_error("guest jumped outside registered code; refusing to recompile data as an entry point");
        const auto target = log.find(key, at);
        if (target == log.npos) break;
        auto end = target + key.size();
        while (end < log.size() && std::isxdigit(static_cast<unsigned char>(log[end]))) ++end;
        if (end > target + key.size()) found.insert(std::string(log.substr(target + 8, end - target - 8)));
    }
    return found;
}

bool add_entry_points(const Game& game, const std::set<std::string>& targets) {
    auto config = read_text(game.dir / "config.toml");
    std::string added;
    for (const auto& target : targets) {
        const auto item = "\"entry@" + target + "\"";
        if (config.find(item) != config.npos) continue;
        added += item + ", ";
    }
    if (added.empty()) return false;
    if (const auto existing = config.find("\nentry_points = ["); existing != config.npos) config.insert(existing + 17, added);
    else {
        added.resize(added.size() - 2);
        auto general = config.find("[general]\n");
        std::string newline = "\n";
        if (general == config.npos) {
            general = config.find("[general]\r\n");
            newline = "\r\n";
        }
        if (general == config.npos) throw std::runtime_error("config.toml has no [general] table");
        config.insert(general + 9 + newline.size(), "entry_points = [" + added + "]" + newline);
    }
    write_text(game.dir / "config.toml", config);
    return true;
}

int run(Game game) {
    ensure_prepared(game);
    std::optional<ExecModule> module;
    std::optional<BrowserFirmware> firmware;
    if (game.browser()) {
        firmware = load_browser_firmware_files(from_utf8(game.rom0), game.console_profile,
            from_utf8(game.nvm), {game.rom0_sha256}, {game.nvm_sha256});
        module = exec_module(game, *firmware);
    }
    for (int round = 0; round < kMaxPreparationRounds; ++round) {
        const auto log = game.dir / "run.log";
        std::string tail;
        auto arguments = game.browser() ? std::vector<std::string>{game.elf, "--bios", game.rom0,
            game.rom0_sha256, game.console_profile, game.nvm, game.nvm_sha256} :
            std::vector<std::string>{game.elf, game.cd_image};
        if (game.browser() && !module) arguments.emplace_back("--prepare-exec");
        if (!game.browser() && !game.rom0.empty()) {
            arguments.insert(arguments.end(), {"--firmware",game.rom0,game.rom0_sha256,
                game.console_profile,game.nvm,game.nvm_sha256});
        }
        arguments.emplace_back("--state-root");
        arguments.emplace_back(path_utf8(console_state_root(package_root.empty() ? games_root().parent_path() / "console" : package_data / "console")));
        const auto code = run_process(game_executable(game), arguments, game.dir / "cd", log,
            [&](std::string_view output) {
                // Keep a short overlap so a report split across reads is still seen.
                tail.append(output);
                const auto report = tail.find("[guest-branch:missing-target]");
                const bool keep_running = report == tail.npos || tail.find('\n', report) == tail.npos;
                if (tail.size() > 4096) tail.erase(0, tail.size() - 4096);
                return keep_running;  // stop the game when an entry is missing
            });
        if (firmware && !module && code == 0 && fs::exists(game.dir / "exec/current.txt")) {
            module = exec_module(game, *firmware);
            std::cout << "Original EE payload verified; preparing its native module" << std::endl;
            ensure_prepared(game);
            continue;
        }
        const auto output = read_text(log);
        if (output.find("[guest-load:captured]") != output.npos) {
            std::cout << "Captured code the game loaded itself; preparing its native module" << std::endl;
            ensure_prepared(game);
            continue;
        }
        // Entry points come from analysis during preparation; a session never adds them. A missing one is a
        // preparation gap to fix in the analysis, reported with its addresses.
        const auto targets = missing_targets(output);
        if (targets.empty()) return code;
        std::string list;
        for (const auto& target : targets) list += (list.empty() ? "" : " ") + target;
        throw std::runtime_error("the game reached code preparation did not find (" + list + "); see " + path_utf8(log));
    }
    throw std::runtime_error("the game kept loading code to prepare; stopped after " +
        std::to_string(kMaxPreparationRounds) + " rounds");
}

int usage() {
    std::cerr << "Usage: ps2n prepare <disc.bin|.cue|.iso|program.elf>\n"
                 "       ps2n use-bios <ROM0> <console-profile> <NVM|--virtual-nvm>\n"
                 "       ps2n prepare-bios <ROM0> <console-profile> <NVM|--virtual-nvm>\n"
                 "       ps2n bios <ROM0> <console-profile> <NVM|--virtual-nvm>\n"
                 "       ps2n console <ROM0> <console-profile> <NVM|--virtual-nvm> --control <file>\n"
                 "           [--disc <image>] [--available-disc <image>]...\n"
                 "       ps2n build <game-id|game-dir>    reuse content; update native artifacts\n"
                 "       ps2n run <game-id|game-dir>\n"
                 "       ps2n play <disc.bin|.cue|.iso>\n"
                 "prepare/build/run/play also accept --bios <ROM0> <console-profile> <NVM|--virtual-nvm>\n"
                 "Games are kept in " << path_utf8(games_root()) << "\n";
    return 2;
}

template <class C> int main_impl(int argc, C** argv) {
    try {
        initialize_package();
        if (argc == 2 && path_utf8(fs::path(argv[1])) == "--version") {
            std::cout << "ps2-native " << PS2N_VERSION << '\n';
            return 0;
        }
        if (argc == 2 && path_utf8(fs::path(argv[1])) == "--check-setup") {
            apply_build_environment();
            std::cout << "Preparation setup ready" << (package_root.empty() ? " (developer build)" : " (packaged native SDK)") << "\n";
            return 0;
        }
        if (argc >= 7 && path_utf8(fs::path(argv[1])) == "console") {
            auto browser = prepare_browser(fs::path(argv[2]), path_utf8(fs::path(argv[3])), fs::path(argv[4]), false);
            fs::path control;
            std::string initial;
            for (int i = 5; i < argc; i += 2) {
                if (i + 1 == argc) return usage();
                const auto option = path_utf8(fs::path(argv[i]));
                const fs::path value(argv[i + 1]);
                if (option == "--control") { control = value; continue; }
                if (option != "--disc" && option != "--available-disc") return usage();
                DiscImage disc(disc_image(value));
                // A 2048-byte image below CD capacity does not establish the physical media type.
                if (!disc.raw_sectors() && disc.image_size() <= 1024ull * 1024u * 1024u)
                    throw std::runtime_error("Ambiguous CD/DVD media type: use the original raw CD image/CUE");
                const auto id = game_id(disc.boot_path());
                const auto directory = games_root() / id;
                const auto game = fs::exists(directory / "game.txt") ? load_game(path_utf8(directory)) : prepare(value);
                if (sha256_hex(disc.boot_elf().bytes) != sha256_file(game.dir / "cd" / from_utf8(game.elf)))
                    throw std::runtime_error("Prepared executable belongs to another disc revision; prepare this original first");
                prepare_console_disc(browser, game, disc.raw_sectors() ? 0x12 : 0x14);
                if (option == "--disc") {
                    if (!initial.empty()) throw std::runtime_error("Only one disc can be inserted");
                    initial = id;
                }
            }
            if (control.empty()) throw std::runtime_error("console requires --control <session command file>");
            return run_console(browser, control, initial);
        }
        if (argc == 7 && path_utf8(fs::path(argv[3])) == "--bios") {
            select_console_firmware(fs::path(argv[4]),path_utf8(fs::path(argv[5])),fs::path(argv[6]));
            argc = 3;
        }
        if (argc != 3 && argc != 5) return usage();
        const auto command = path_utf8(fs::path(argv[1]));
        const fs::path argument(argv[2]);
        if (argc == 5) {
            if (command == "use-bios") {
                select_console_firmware(argument,path_utf8(fs::path(argv[3])),fs::path(argv[4]));
                return 0;
            }
            if (command != "bios" && command != "prepare-bios") return usage();
            const auto game = prepare_browser(argument, path_utf8(fs::path(argv[3])), fs::path(argv[4]));
            return command == "bios" ? run(game) : 0;
        }
        if (command == "prepare") return (void)prepare(argument), 0;
        if (command == "build") { auto game = load_game(path_utf8(argument)); ensure_prepared(game); return 0; }
        if (command == "run") return run(load_game(path_utf8(argument)));
        if (command == "play") {
            const auto image = disc_image(argument);
            DiscImage disc(image);
            const auto id = game_id(disc.boot_path());
            const auto existing = games_root() / id;
            const bool ready = fs::exists(existing / "game.txt") && fs::exists(game_executable(load_game(path_utf8(existing))));
            const auto game = ready ? load_game(path_utf8(existing)) : prepare(argument);
            // The boot file name alone does not tell revisions apart: run only what was prepared from this disc.
            if (sha256_hex(disc.boot_elf().bytes) != sha256_file(game.dir / "cd" / from_utf8(game.elf)))
                throw std::runtime_error("Prepared executable belongs to another disc revision; prepare this original first");
            return run(game);
        }
        return usage();
    } catch (const SetupRequired& error) {
        std::cerr << "ps2n: " << error.what() << "\n";
        return 2;
    } catch (const std::exception& error) {
        std::cerr << "ps2n: " << error.what() << "\n";
        return 1;
    }
}
} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) { return main_impl(argc, argv); }
#else
int main(int argc, char** argv) { return main_impl(argc, argv); }
#endif
