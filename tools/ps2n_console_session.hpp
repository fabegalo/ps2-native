#pragma once
#include "ps2native/io.hpp"
#include "ps2native/sha256.hpp"
#include "runtime/ee_scheduler.h"
#include "runtime/guest_executable_request.h"
#include "runtime/host_devices.h"
#include "ps2x/iop/ps2_path.h"
#include <fstream>
#include <sstream>
#include <mutex>
#include <deque>
#include <map>
#include <cctype>
#include <algorithm>
#include <optional>
#include <cstring>
#include <iostream>

namespace ps2native::host {
struct ConsoleResetRequest final : std::runtime_error {
    ConsoleResetRequest() : std::runtime_error("[console] RESET requested") {}
};

// Owns transitions, not another console: all execution and devices remain in PS2Runtime.
class ConsoleSession {
    struct Disc {
        std::string id, identity, elfHash, guest;
        std::filesystem::path directory, elf, image;
        uint8_t type{};
    };
    struct Command { uint64_t sequence{}; std::string operation, disc; };
    std::vector<Disc> discs_;
    std::map<std::string, Disc> programs_;
    std::filesystem::path control_;
    std::mutex mutex_;
    std::deque<Command> commands_;
    uint64_t lastSequence_{};
    const Disc* inserted_{};
    std::filesystem::path activeContent_;
    ps2x::iop::IopDiscMedia media_;

    static std::filesystem::path path(const std::string& value) {
        return std::filesystem::path(std::u8string(value.begin(), value.end()));
    }
    static std::string guestString(const uint8_t* ram, uint32_t address) {
        const uint32_t at = address & 0x1fffffffu;
        if (!address || at >= PS2_RAM_SIZE) throw std::runtime_error("LoadExecPS2 string is outside EE RAM");
        std::string result;
        for (uint32_t i = 0; i < 1024 && i < PS2_RAM_SIZE - at; ++i) {
            if (!ram[at + i]) return result;
            result += static_cast<char>(ram[at + i]);
        }
        throw std::runtime_error("LoadExecPS2 string exceeds its bounds");
    }
    static std::string normalize(std::string text) {
        for (auto& c : text) { if (c == '\\') c = '/'; c = static_cast<char>(std::toupper(static_cast<unsigned char>(c))); }
        if (const auto version = text.find(';'); version != text.npos) text.resize(version);
        while (!text.empty() && text.front() == '/') text.erase(0, 1);
        return text;
    }
    void mount(PS2Runtime& runtime, const Disc* disc, bool open) {
        auto paths = PS2Runtime::getIoPaths();
        paths.cdImage = disc ? disc->image : std::filesystem::path{};
        paths.cdRoot = disc ? disc->directory / "cd" : std::filesystem::path{};
        PS2Runtime::setIoPaths(paths);
        inserted_ = disc;
        media_.type = disc ? disc->type : 0;
        media_.trayOpen = open;
        ++media_.generation;
        std::cerr << "[console:media] generation=" << media_.generation << " disc="
                  << (disc ? disc->id : "none") << " tray=" << (open ? "open" : "closed") << '\n';
    }
public:
    const std::filesystem::path& activeContent() const { return activeContent_; }
    ConsoleSession(const std::filesystem::path& directory, std::filesystem::path control)
        : control_(std::move(control)) {
        const auto receipts = directory / "session";
        if (std::filesystem::exists(receipts)) for (const auto& item : std::filesystem::directory_iterator(receipts)) {
            if (item.path().extension() != ".txt") continue;
            std::ifstream input(item.path());
            std::string line;
            if (!std::getline(input, line) || line != "ps2n-console-disc-v1")
                throw std::runtime_error("Invalid console disc receipt");
            std::map<std::string, std::string> fields;
            while (std::getline(input, line)) {
                const auto eq = line.find('=');
                if (eq == line.npos || !fields.emplace(line.substr(0, eq), line.substr(eq + 1)).second)
                    throw std::runtime_error("Duplicate or malformed console disc field");
            }
            Disc disc;
            disc.id = fields.at("id"); disc.identity = fields.at("sha256"); disc.elfHash = fields.at("elf_sha256");
            disc.directory = path(fields.at("game_directory")); disc.elf = path(fields.at("elf"));
            disc.image = path(fields.at("cd_image")); disc.guest = fields.at("guest");
            const auto type = fields.at("disc_type");
            if (type != "18" && type != "20") throw std::runtime_error("Unidentified PS2 optical media type");
            disc.type = type == "18" ? 0x12 : 0x14;
            if (disc.id != path_utf8(item.path().stem()) || fields.size() != 9 ||
                sha256_file(disc.elf) != disc.elfHash || !std::filesystem::is_regular_file(disc.image) ||
                fields.at("image_size") != std::to_string(std::filesystem::file_size(disc.image)))
                throw std::runtime_error("Prepared console disc changed");
            if (std::any_of(discs_.begin(), discs_.end(), [&](const Disc& d) { return d.id == disc.id; }))
                throw std::runtime_error("Duplicate console disc identity");
            discs_.push_back(std::move(disc));
        }
        Disc osdsys;
        osdsys.id = "OSDSYS";
        osdsys.elf = directory / "cd" / "OSDSYS";
        osdsys.elfHash = sha256_file(osdsys.elf);
        programs_.emplace(osdsys.id, std::move(osdsys));
        const auto romexec = directory / "romexec";
        if (std::filesystem::exists(romexec)) for (const auto& item : std::filesystem::directory_iterator(romexec)) {
            if (item.path().extension() != ".txt") continue;
            std::ifstream input(item.path()); std::string line;
            if (!std::getline(input, line) || line != "ps2n-console-rom-v1") continue;
            std::map<std::string, std::string> fields;
            while (std::getline(input, line)) {
                const auto eq = line.find('=');
                if (eq == line.npos || !fields.emplace(line.substr(0, eq), line.substr(eq + 1)).second)
                    throw std::runtime_error("Invalid prepared ROM executable field");
            }
            Disc program;
            program.id = fields.at("name"); program.identity = fields.at("sha256");
            program.elfHash = fields.at("elf_sha256"); program.elf = path(fields.at("elf"));
            if (fields.size() != 4 || sha256_file(program.elf) != program.elfHash ||
                !programs_.emplace(program.id, std::move(program)).second)
                throw std::runtime_error("Prepared ROM executable changed or duplicated");
        }
    }
    void attach(PS2Runtime& runtime, PS2HostDevices& devices, std::string_view initial) {
        devices.disc = &media_;
        devices.sessionOwner = this;
        devices.pollSession = [](void* self) { static_cast<ConsoleSession*>(self)->poll(); };
        devices.serviceSession = [](void* self, PS2Runtime& runtime) { static_cast<ConsoleSession*>(self)->service(runtime); };
        if (initial.empty()) mount(runtime, nullptr, false);
        else {
            const auto it = std::find_if(discs_.begin(), discs_.end(), [&](const Disc& d) { return d.id == initial; });
            if (it == discs_.end()) throw std::runtime_error("Initial disc has no prepared AOT module");
            mount(runtime, &*it, false);
        }
    }
    void poll() {
        if (control_.empty()) return;
        std::ifstream input(control_);
        std::string text(1025, '\0'); input.read(text.data(), text.size());
        if (!input.gcount() || input.gcount() > 1024) return;
        text.resize(static_cast<size_t>(input.gcount()));
        input.close(); // permit atomic replacement before publishing the acknowledgement
        if (!std::isdigit(static_cast<unsigned char>(text.front()))) return;
        std::istringstream in(text);
        Command command; std::string extra;
        if (!(in >> command.sequence >> command.operation) || command.sequence <= lastSequence_) return;
        if (command.operation == "insert" && !(in >> command.disc)) return;
        if ((in >> extra) || (command.operation != "insert" && command.operation != "eject" &&
            command.operation != "reset" && command.operation != "stop")) return;
        std::lock_guard lock(mutex_);
        if (commands_.size() >= 16) return;
        // Acknowledge the queued command before the launcher may replace the file.
        const auto acknowledgement = std::to_string(command.sequence) + "\n";
        auto receipt = control_; receipt += ".ack";
        try {
            write_file_atomically(receipt, {reinterpret_cast<const uint8_t*>(acknowledgement.data()), acknowledgement.size()});
        } catch (const std::exception& error) {
            std::cerr << "[console:control] " << error.what() << '\n';
            return;
        }
        commands_.push_back(command); lastSequence_ = command.sequence;
    }
    void service(PS2Runtime& runtime) {
        std::optional<Command> command;
        { std::lock_guard lock(mutex_); if (!commands_.empty()) { command = commands_.front(); commands_.pop_front(); } }
        if (!command) return;
        if (command->operation == "stop") { runtime.requestStop(); return; }
        if (command->operation == "reset") throw ConsoleResetRequest{};
        if (command->operation == "eject") return mount(runtime, nullptr, true);
        const auto it = std::find_if(discs_.begin(), discs_.end(), [&](const Disc& d) { return d.id == command->disc; });
        if (it == discs_.end()) {
            std::cerr << "[console:rejected] disc has no verified AOT preparation: " << command->disc << '\n'; return;
        }
        mount(runtime, &*it, false);
    }
    void loadExecutable(PS2Runtime& runtime, const GuestExecutableRequest& request) {
        const auto* ram = runtime.memory().getRDRAM();
        const auto filename = guestString(ram, request.arguments[0]);
        const auto parsed = ps2x::iop::parsePs2Path(filename);
        const Disc* program = nullptr;
        if (inserted_ && parsed.device == ps2x::iop::Ps2PathDevice::Cdrom &&
            normalize(parsed.path) == normalize(inserted_->guest)) program = inserted_;
        else if (parsed.device == ps2x::iop::Ps2PathDevice::Rom0) {
            const auto found = programs_.find(normalize(parsed.path));
            if (found != programs_.end()) program = &found->second;
        }
        if (!program)
            throw std::runtime_error("[console:unsupported] unprepared LoadExecPS2 path: " + filename);
        const auto argc = request.arguments[1], argv = request.arguments[2] & 0x1fffffffu;
        if (argc >= 16 || (argc && (!request.arguments[2] || argv > PS2_RAM_SIZE - argc * 4u)))
            throw std::runtime_error("Invalid LoadExecPS2 argument table");
        std::vector<std::string> arguments{filename};
        for (uint32_t i = 0; i < argc; ++i) {
            uint32_t pointer; std::memcpy(&pointer, ram + argv + i * 4u, 4);
            arguments.push_back(guestString(ram, pointer));
        }
        size_t argumentBytes = 0;
        for (const auto& argument : arguments) argumentBytes += argument.size() + 1;
        if (argumentBytes > 256) throw std::runtime_error("LoadExecPS2 arguments exceed the CRT payload");
        check_memory_card_root_transition(program->elf.parent_path() / "mc0", PS2Runtime::getIoPaths().mcRoot);
        if (sha256_file(program->elf) != program->elfHash)
            throw std::runtime_error("Executable changed since preparation");
        const auto mediaPaths = PS2Runtime::getIoPaths();
        runtime.prepareExecutableTransfer();
        runtime.eeScheduler().clearExecutableBindings();
        const auto count = runtime.eeScheduler().readCop0Count();
        // Preserve the resident kernel area; LoadExec replaces the user executable.
        std::memset(runtime.memory().getRDRAM() + 0x100000u, 0, PS2_RAM_SIZE - 0x100000u);
        runtime.cpu().cop0_count = count;
        if (!runtime.loadELF(path_utf8(program->elf), false)) throw std::runtime_error("LoadExecPS2 ELF loading failed");
        auto nextPaths = PS2Runtime::getIoPaths();
        nextPaths.cdRoot = mediaPaths.cdRoot; nextPaths.cdImage = mediaPaths.cdImage;
        PS2Runtime::setIoPaths(nextPaths);
        if (!program->identity.empty()) {
            const auto* module = runtime.eeScheduler().executableModule(runtime.cpu().pc, runtime.memory().getRDRAM());
            if (!module || module->identity != program->identity)
                throw std::runtime_error("Executable has no matching verified AOT module");
            runtime.eeScheduler().bindAotModule(*module, module->linkedBase, runtime.memory().getRDRAM());
            runtime.eeScheduler().useOnlyAotModules(true);
            runtime.configureGuestHeap(module->linkedBase + static_cast<uint32_t>(module->imageSize));
        }
        runtime.eeScheduler().setExecutableArguments(std::move(arguments));
        activeContent_ = parsed.device == ps2x::iop::Ps2PathDevice::Cdrom ? program->directory : std::filesystem::path{};
        std::cerr << "[console:exec] path=" << filename << " prepared=" << program->identity << '\n';
    }
};
}
