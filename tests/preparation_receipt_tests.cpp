#include <filesystem>
static std::filesystem::path testCompiler;
// ps2n.cpp reads the compiler path as UTF-8 text, like the configured string it normally receives.
#define PS2N_RECOMP_EXE [] { const auto text = testCompiler.u8string(); return std::string(text.begin(), text.end()); }()
#define PS2N_VERSION "test"
#define PS2N_ANALYZER_EXE "unused-analyzer"
#define PS2N_CMAKE_COMMAND "unused-cmake"
#define PS2N_BINARY_DIR "."
#define PS2N_RUNTIME_DIR "."
#define PS2N_GAMES_DIR "."
#define PS2N_EXE_SUFFIX ""
#define main unused_ps2n_main
#define wmain unused_ps2n_wmain
#include "../tools/ps2n.cpp"
#undef main
#undef wmain

int main(int argc, char** argv) {
    fs::path owned;
    try {
        if (argc != 2) throw std::runtime_error("owned scratch directory required");
        const auto scratch = fs::absolute(argv[1]);
        ps2native::create_directories(scratch);
        owned = scratch / ("receipt-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        if (!fs::create_directory(owned)) throw std::runtime_error("fixture already exists");
        Game game;
        game.dir = owned; game.elf = "content.elf";
        ps2native::create_directories(owned / "cd");
        ps2native::create_directories(owned / "generated");
        testCompiler = owned / "compiler.bin";
        write_text(testCompiler, "compiler-v1");
        write_text(owned / "cd/content.elf", "guest-v1");
        write_text(owned / "config.toml", "config-v1");
        write_text(owned / "generated/module.cpp", "native-v1");
        write_text(owned / "generated/module.h", "declarations-v1");
        auto field = [](const std::string& role, const std::string& path) {
            static constexpr char digits[] = "0123456789abcdef";
            auto value = role + " ";
            for (const unsigned char byte : path) {
                value += digits[byte >> 4]; value += digits[byte & 15];
            }
            return value + "\n";
        };
        const auto metadata = std::string("ps2x-inputs-v1\n") +
            field("elf", "cd/content.elf") + field("output", "generated");
        write_text(owned / "generation.inputs", metadata);
        auto require = [](bool value, const char* message) { if (!value) throw std::runtime_error(message); };
        BiosImage residentRom;
        residentRom.rom0 = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
        residentRom.modules = {{"FILEIO", 0, 4}, {"LOADFILE", 4, 4}, {"CDVDFSV", 8, 4}};
        std::string residentMetadata = "id=fixture\n";
        append_resident_iop_modules(residentMetadata, residentRom, owned / "cd");
        for (const auto& module : residentRom.modules) {
            const auto expected = "iop_rom_module=" + std::to_string(module.offset) + ":4:" +
                sha256_hex(std::span(residentRom.rom0).subspan(module.offset, 4)) + "\n";
            require(residentMetadata.find(expected) != std::string::npos,
                    "Resident IOP dependency does not identify the selected ROM bytes");
        }
        const auto residentBefore = residentMetadata;
        append_resident_iop_modules(residentMetadata, residentRom, owned / "cd");
        require(residentMetadata == residentBefore, "Resident IOP dependencies were duplicated");
        residentRom.modules.clear();
        residentMetadata = "id=fixture\n";
        append_resident_iop_modules(residentMetadata, residentRom, owned / "cd");
        require(residentMetadata == "id=fixture\n", "Missing ROM modules were invented");
        // Two IOP modules in a file of the game's own, with other data around them.
        std::string packed(52 + 40 + 9, '\0');
        const auto put = [&](size_t at, uint32_t value, unsigned size) {
            for (unsigned i = 0; i < size; ++i) packed[at + i] = static_cast<char>(value >> (8 * i));
        };
        packed.replace(0, 7, std::string("\177ELF\1\1\1", 7));
        put(16, 0xFF80u, 2); put(18, 8, 2); put(20, 1, 4); put(32, 52, 4); put(46, 40, 2); put(48, 1, 2);
        put(52 + 4, 1, 4); put(52 + 16, 92, 4); put(52 + 20, 9, 4); // one section, nine bytes at the end
        auto second = packed; second.back() = 'x';
        write_text(owned / "cd/MODULES.PAK", "PAK header\177ELF?" + packed + "between" + second + "after");
        append_resident_iop_modules(residentMetadata, residentRom, owned / "cd");
        const auto packedView = [&](size_t at, const std::string& module) {
            return "iop_disc_module=" + std::to_string(at) + ":101:" + sha256_hex(std::span(
                reinterpret_cast<const uint8_t*>(module.data()), module.size())) + ":MODULES.PAK\n";
        };
        require(residentMetadata == "id=fixture\n" + packedView(15, packed) + packedView(15 + 101 + 7, second),
                "Modules packed in a disc file were not found");
        fs::remove(owned / "cd/MODULES.PAK");
        const std::string currentConfig = "[general]\r\nstubs = [\r\n"
            "  # Keep runtime services\r\n  \"sceSifCallRpc@0x1000\",\r\n"
            "  \"InitThread@0x2000\",\r\n]\r\n"
            "entry_points = [\"entry@0x3000\"]\r\n[mmio]\r\n\"0x4000\" = \"reg\"\r\n";
        auto legacyConfig = currentConfig;
        // A config of before the option also gains it: a symbol's name alone replaces no routine.
        auto restoredConfig = currentConfig;
        restoredConfig.insert(restoredConfig.find("stubs = ["), "symbol_stubs = false\r\n");
        legacyConfig.insert(legacyConfig.find("\r\n]\r\n") + 2,
            "  \"sceSdRemoteInit@0x5000\",\r\n  \"sceSdRemote@0x6000\",\r\n"
            "  \"memcpy@0x7000\",\r\n  \"scePad2Init@0x8000\",\r\n");
        write_text(owned / "config.toml", legacyConfig);
        require(restore_runtime_stubs(game), "Legacy library stubs were not restored");
        require(read_text(owned / "config.toml") == restoredConfig,
                "Stub migration changed runtime services, learned entries or settings");
        const auto configTime = fs::last_write_time(owned / "config.toml");
        require(!restore_runtime_stubs(game), "Current stub policy was not idempotent");
        require(fs::last_write_time(owned / "config.toml") == configTime, "Unchanged config was rewritten");
        write_text(owned / "config.toml", "stubs = []\nentry_points = [\"memcpy@0x3000\"]\n");
        require(!restore_runtime_stubs(game), "Empty stub list consumed unrelated settings");
        write_text(owned / "config.toml", "config-v1");
        require(configured_game("PS2N_BUILD_GAME:STRING=game\r\n", "game"), "CRLF cache forced reconfiguration");
        require(configured_game("PS2N_BUILD_GAME:STRING=game\n", "game"), "LF cache forced reconfiguration");
        require(configured_game("PS2N_CONFIGURED_GAMES:INTERNAL=other;game;last\r\n", "game"), "Retained game forced reconfiguration");
        require(!configured_game("PS2N_CONFIGURED_GAMES:INTERNAL=game-extra;other\r\n", "game"), "Game prefix was mistaken for the requested target");
        auto record = [&] { write_text(owned / "generation.sha256", generation_inputs(game) + generation_outputs(game) + "\n"); };
        require(!generation_current(game), "Unverified generation was reused");
        record();
        require(generation_current(game), "Unchanged generation was invalidated");
        auto change = [&](const fs::path& file, const std::string& replacement) {
            const auto before = read_text(file);
            const auto time = fs::last_write_time(file);
            write_text(file, replacement);
            fs::last_write_time(file, time);
            require(!generation_current(game), "Changed content with preserved mtime was reused");
            write_text(file, before);
            fs::last_write_time(file, time);
            require(generation_current(game), "Restored generation did not match its receipt");
        };
        change(testCompiler, "compiler-v2");
        change(owned / "cd/content.elf", "guest-v2");
        change(owned / "config.toml", "config-v2");
        change(owned / "generated/module.cpp", "native-v2");
        change(owned / "generated/module.h", "declarations-v2");
        write_text(owned / "generated/report.txt", "not a compilation input");
        require(generation_current(game), "A diagnostic report invalidated native objects");
        write_text(owned / "generation.inputs", metadata + field("extra", "generated/report.txt"));
        require(!generation_current(game), "Changed SDK dependency list was reused");
        record();
        change(owned / "generated/report.txt", "changed compilation dependency");
        ps2native::remove_file(owned / "generated/module.h");
        require(!generation_current(game), "Missing generated header was ignored");
        BrowserFirmware firmware;
        firmware.bios.sha256 = std::string(64, 'a');
        firmware.unpacked = UnpackedEeImage{0x200000, {8, 0, 0xe0, 3, 0, 0, 0, 0}};
        Game browser = game;
        browser.rom0_sha256 = firmware.bios.sha256;
        browser.rom0 = "fixture";
        // A VIF NOP, then MPG of 16 NOP pairs, with E on the penultimate pair.
        std::vector<uint8_t> payload;
        auto word = [&](uint32_t bits) {
            for (int i = 0; i < 4; ++i) payload.push_back(static_cast<uint8_t>(bits >> (8 * i)));
        };
        word(0); word(0x4A100000u);
        for (int i = 0; i < 16; ++i) {
            word(0x8000033Cu);
            word(i == 14 ? 0x400002FFu : 0x000002FFu);
        }
        const auto vu = owned / "vu/programs_0.cpp";
        generate_vu_programs(browser, payload);
        require(fs::exists(vu), "Packed loader hid VU uploads from its expanded payload");
        generate_vu_programs(browser, {});
        require(!fs::exists(vu), "Previous payload left stale VU programs");

        require(!exec_module(browser, firmware), "Missing executable receipt invented a module");
        ps2native::create_directories(owned / "exec");
        const auto identity = sha256_hex(firmware.unpacked->bytes);
        const auto binary = owned / "exec" / (identity + ".bin");
        write_file_atomically(binary, firmware.unpacked->bytes);
        const auto receipt = "ps2n-exec-image-v1\nsha256=" + identity + "\nparent_sha256=" + firmware.bios.sha256 +
            "\nload_address=2097152\nsize=8\nentry=2097152\n";
        write_text(owned / "exec/current.txt", receipt);
        const auto prepared = exec_module(browser, firmware);
        require(prepared && prepared->game.native_output == "g" &&
                from_utf8(prepared->game.elf) == fs::absolute(binary), "EE module copied or changed its source view");
        auto reject_receipt = [&](std::string text) {
            write_text(owned / "exec/current.txt", text);
            bool rejected = false;
            try { (void)exec_module(browser, firmware); } catch (const std::exception&) { rejected = true; }
            require(rejected, "Invalid executable receipt was accepted");
        };
        reject_receipt(receipt + "entry=2097152\n");
        reject_receipt(receipt + "unknown=value\n");
        auto edited = receipt;
        edited.replace(edited.find("size=8"), 6, "size=7"); reject_receipt(edited);
        edited = receipt;
        edited.replace(edited.find("entry=2097152"), 13, "entry=2097154"); reject_receipt(edited);
        edited = receipt;
        edited.replace(edited.find("parent_sha256=") + 14, 1, "b"); reject_receipt(edited);
        write_text(owned / "exec/current.txt", receipt);
        write_text(binary, "changed!");
        bool rejected = false;
        try { (void)exec_module(browser, firmware); } catch (const std::exception&) { rejected = true; }
        require(rejected, "Changed EE image was reused");
        write_file_atomically(binary, firmware.unpacked->bytes);
        auto module = prepared->game;
        module.dir = owned;
        ps2native::create_directories(owned / "g");
        write_text(owned / "g/module.cpp", "native-module-v1");
        write_text(owned / "generation.inputs", "ps2x-inputs-v1\n" +
            field("elf", module.elf) + field("output", "g"));
        require(!generation_inputs(module).empty() && generation_outputs(module) != "missing",
                "EE module did not reuse the verified preparation receipt path");
        for (const std::string newline : {"\n", "\r\n"}) {
            const auto config = "[general]" + newline + "input = \"image.bin\"" + newline +
                "[raw_image]" + newline + "load_address = 2097152" + newline;
            write_text(owned / "config.toml", config);
            require(add_entry_points(module, {"0x270958"}), "EE module learning rejected a valid table newline");
            auto changed = read_text(owned / "config.toml");
            require(changed.find("entry_points = [\"entry@0x270958\"]" + newline) < changed.find("[raw_image]"),
                    "Entry was added to the raw image table instead of general");
            require(add_entry_points(module, {"0x270970"}), "Existing EE entry list could not grow");
            const auto timestamp = fs::last_write_time(owned / "config.toml");
            changed = read_text(owned / "config.toml");
            require(!add_entry_points(module, {"0x270970"}) && read_text(owned / "config.toml") == changed &&
                    fs::last_write_time(owned / "config.toml") == timestamp, "Unchanged entry learning invalidated preparation");
        }
        require(fs::canonical(owned).parent_path() == fs::canonical(scratch), "Fixture escaped scratch");
        ps2native::remove_directory_tree(owned);
        std::cout << "PASS preparation identity, SDK/config/content changes, output tampering and cache reuse\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
