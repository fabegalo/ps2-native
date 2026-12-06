#include "ps2native/bios.hpp"
#include "ps2native/sha256.hpp"
#include "ps2native/io.hpp"
#include "ps2native/frontend/content.hpp"
#include <algorithm>
#include <iostream>
#include <stdexcept>

namespace {
void require(bool value, const char* reason) { if (!value) throw std::runtime_error(reason); }
void word(std::vector<std::uint8_t>& data, std::size_t at, std::uint32_t value, unsigned size = 4) {
    for (unsigned i = 0; i < size; ++i) data.at(at + i) = static_cast<std::uint8_t>(value >> (i * 8));
}
template<class F> void refused(F call) {
    try { call(); } catch (const std::runtime_error&) { return; }
    throw std::runtime_error("Invalid firmware association was accepted");
}
}

int main(int argc, char** argv) {
    try {
        const auto* hardware = ps2native::find_console_hardware("SCPH-70004:GH-032-11");
        require(hardware && hardware->mechacon, "Fixture profile disappeared");
        std::vector<std::uint8_t> rom(4u * 1024u * 1024u), nvm(ps2native::kNvmBytes);
        const auto& layout = ps2native::nvm_layout_info(hardware->mechacon->layout);
        std::copy(hardware->model.begin(), hardware->model.end(), nvm.begin() + layout.model_name);
        std::copy(hardware->mechacon->model_id.begin(), hardware->mechacon->model_id.end(), nvm.begin() + layout.ilink_id + 1);
        std::copy(hardware->mechacon->con_model_id.begin(), hardware->mechacon->con_model_id.end(), nvm.begin() + layout.console_id);
        const auto entry = [&](unsigned index, const char* name, std::uint32_t size) {
            const auto at = 16u + index * 16u;
            std::copy_n(name, std::char_traits<char>::length(name), rom.begin() + at);
            word(rom, at + 12, size);
        };
        entry(0, "RESET", 16); entry(1, "ROMDIR", 96); entry(2, "EXTINFO", 0);
        entry(3, "ROMVER", 14); entry(4, "OSDSYS", 136);
        const std::string version(hardware->romver);
        std::copy(version.begin(), version.end(), rom.begin() + 112);
        const std::size_t elf = 128;
        const std::uint8_t ident[]{0x7f, 'E', 'L', 'F', 1, 1, 1};
        std::copy(std::begin(ident), std::end(ident), rom.begin() + elf);
        word(rom, elf + 16, 2, 2); word(rom, elf + 18, 8, 2); word(rom, elf + 20, 1);
        word(rom, elf + 24, 0x100000); word(rom, elf + 28, 52);
        word(rom, elf + 40, 52, 2); word(rom, elf + 42, 32, 2); word(rom, elf + 44, 1, 2);
        word(rom, elf + 52, 1); word(rom, elf + 56, 128); word(rom, elf + 60, 0x100000);
        word(rom, elf + 68, 8); word(rom, elf + 72, 16); word(rom, elf + 76, 5); word(rom, elf + 80, 16);
        word(rom, elf + 128, 0x03e00008);
        const auto firmware = ps2native::load_browser_firmware(rom, "SCPH-70004:GH-032-11", nvm);
        require(firmware.program.entry == 0x100000 && firmware.program.bytes.size() == 136,
                "Original OSDSYS bytes or entry changed");
        require(std::equal(firmware.program.bytes.begin(), firmware.program.bytes.end(), rom.begin() + elf),
                "Firmware preparation changed guest instructions");
        require(firmware.nvm.bytes == nvm && firmware.bios.rom0 == rom, "Original state changed");
        refused([&] { (void)ps2native::load_browser_firmware(rom, "SCPH-77008", nvm); });
        refused([&] { (void)ps2native::load_browser_firmware(rom, "unknown", nvm); });
        refused([&] { (void)ps2native::load_browser_firmware(rom, "SCPH-70004:GH-032-11", nvm,
            {std::string(64, '0')}); });
        refused([&] { (void)ps2native::load_browser_firmware(rom, "SCPH-70004:GH-032-11", nvm, {},
            {std::string(64, '0')}); });
        nvm[layout.model_name] ^= 1;
        refused([&] { (void)ps2native::load_browser_firmware(rom, "SCPH-70004:GH-032-11", nvm); });
        nvm[layout.model_name] ^= 1;
        rom[elf] = 0;
        refused([&] { (void)ps2native::load_browser_firmware(rom, "SCPH-70004:GH-032-11", nvm); });
        rom[elf] = 0x7f;
        for (const auto& profile : ps2native::known_console_hardware()) {
            const auto seed = ps2native::create_virtual_nvm(profile);
            require(seed.virtualized && seed.bytes.size() == ps2native::kNvmBytes && seed.model_name == profile.model,
                    "Virtual EEPROM does not match the selected hardware");
            require(seed.bytes[ps2native::nvm_layout_info(seed.layout).region_parameters] ==
                    (profile.romver.substr(0,4) >= "0200" ? profile.romver[4] : 0),
                    "Virtual EEPROM uses another region's defaults");
        }
        auto unsupported = *hardware;
        unsupported.mechacon.reset();
        refused([&] { (void)ps2native::create_virtual_nvm(unsupported); });
        unsupported = *hardware;
        unsupported.romver = "0200XC20040614";
        refused([&] { (void)ps2native::create_virtual_nvm(unsupported); });
        if (argc == 2) {
            const auto scratch = std::filesystem::absolute(argv[1]);
            require(std::filesystem::create_directory(scratch), "NVM fixture directory already exists");
            try {
                const auto root = scratch / std::filesystem::path(u8"configuração-日本");
                const auto seed = ps2native::create_virtual_nvm(*hardware);
                ps2native::write_file_atomically(root / "ROM0.bin", rom);
                const auto fromVirtual = ps2native::load_browser_firmware_files(root / "ROM0.bin",
                    "SCPH-70004:GH-032-11", "--virtual-nvm");
                require(fromVirtual.nvm.virtualized && fromVirtual.nvm.bytes == seed.bytes,
                        "Explicit virtual NVM mode loaded another source");
                refused([&] { (void)ps2native::load_browser_firmware_files(root / "ROM0.bin",
                    "unknown", "--virtual-nvm"); });
                refused([&] { (void)ps2native::load_browser_firmware_files(root / "ROM0.bin",
                    "SCPH-70004:GH-032-11", "--virtual-nvm", {}, {std::string(64,'0')}); });
                refused([&] { (void)ps2native::load_browser_firmware_files(root / "ROM0.bin",
                    "SCPH-70004:GH-032-11", root / "missing.nvm"); });
                ps2native::write_file_atomically(root / "original.nvm", nvm);
                const auto probed = ps2native::frontend::probe_nvm(root / "original.nvm", "SCPH-70004:GH-032-11");
                require(probed.status == ps2native::frontend::ProbeStatus::Valid &&
                        probed.info.at("model_name") == hardware->model &&
                        probed.info.at("sha256") == ps2native::sha256_hex(nvm),
                        "Launcher failed to validate a matching NVM dump");
                require(ps2native::frontend::probe_nvm(root / "original.nvm", "SCPH-90000:GH-070").status ==
                        ps2native::frontend::ProbeStatus::Invalid,
                        "Launcher accepted another console's NVM");
                const auto fromDump = ps2native::load_browser_firmware_files(root / "ROM0.bin",
                    "SCPH-70004:GH-032-11", root / "original.nvm");
                require(!fromDump.nvm.virtualized && fromDump.nvm.bytes == nvm,
                        "Original dump mode was replaced by a virtual EEPROM");
                const std::array<uint8_t,10> identity{1,2,3,4,5,6,7,8,9,10};
                const std::string romIdentity(64, '3');
                std::filesystem::path saved;
                std::vector<uint8_t> expected;
                {
                    ps2native::PersistentNvm state(root, romIdentity, *hardware, seed, identity);
                    saved = state.path();
                    refused([&] { ps2native::PersistentNvm duplicate(root, romIdentity, *hardware, seed, identity); });
                    const auto* address = state.bytes().data();
                    const std::array<uint8_t,3> change{0x12,0x34,0x56};
                    require(state.write(0x2b0, change) && state.bytes()[0x2b1] == 0x34 && state.bytes().data() == address,
                            "NVM write lost bytes or invalidated the device view");
                    expected.assign(state.bytes().begin(), state.bytes().end());
                    require(!state.write(1023, change) && std::equal(expected.begin(),expected.end(),state.bytes().begin()),
                            "Out-of-bounds NVM write modified the EEPROM");
                    auto blocked = saved; blocked += ".tmp";
                    require(std::filesystem::create_directory(blocked), "Cannot create NVM failure control");
                    refused([&] { (void)state.write(0x2b0, std::array<uint8_t,1>{0xee}); });
                    require(std::equal(expected.begin(),expected.end(),state.bytes().begin()) &&
                            ps2native::read_file(saved) == expected, "Failed NVM commit changed live or persisted state");
                    std::filesystem::remove(blocked);
                }
                {
                    ps2native::PersistentNvm reopened(root, romIdentity, *hardware, seed);
                    require(std::equal(expected.begin(),expected.end(),reopened.bytes().begin()), "NVM restart lost settings or identity");
                    ps2native::PersistentNvm anotherRom(root, std::string(64,'4'), *hardware, seed, identity);
                    require(anotherRom.path() != saved && anotherRom.bytes()[0x2b0] == seed.bytes[0x2b0],
                            "Two ROM identities shared EEPROM state");
                    auto imported = seed; imported.virtualized = false;
                    ps2native::PersistentNvm original(root, romIdentity, *hardware, imported);
                    require(original.path() != saved && original.bytes()[0x2b0] == imported.bytes[0x2b0],
                            "Imported and virtual EEPROM sources were conflated");
                }
                require(seed.bytes[0x2b0] == 0, "Persistent writes modified the source image");
                ps2native::write_file_atomically(saved, std::span(expected).first(1023));
                refused([&] { ps2native::PersistentNvm corrupt(root, romIdentity, *hardware, seed); });
                require(ps2native::regular_file_size(saved) == 1023, "Corrupt EEPROM state was silently replaced");
            } catch (...) { ps2native::remove_directory_tree(scratch); throw; }
            ps2native::remove_directory_tree(scratch);
        }
        std::cout << "PASS original OSDSYS, ROM/profile/NVM association and mismatched inputs\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
