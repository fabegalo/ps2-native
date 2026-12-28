#include "ps2n_console_session.hpp"
#include "ps2_runtime_macros.h"
#include "ps2_stubs.h"
#include <chrono>
#include <memory>

namespace fs = std::filesystem;
using namespace ps2native;
static void require(bool value, const char* reason) { if (!value) throw std::runtime_error(reason); }
static void write(const fs::path& file, std::string_view text) {
    write_file_atomically(file, {reinterpret_cast<const uint8_t*>(text.data()), text.size()});
}
template<class F> static void rejects(F action) {
    try { action(); } catch (const std::runtime_error&) { return; }
    throw std::runtime_error("Unsupported console request was accepted");
}
static void target(uint8_t*, R5900Context*, PS2Runtime*) {}

int main() {
    const auto directory = fs::temp_directory_path() /
        ("ps2n-console-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    bool owned = false;
    struct Cleanup { fs::path path; bool& owned; ~Cleanup() { if (owned) { std::error_code ec; fs::remove_all(path, ec); } } } cleanup{directory, owned};
    try {
        require(fs::create_directory(directory), "Console fixture directory already exists");
        owned = true;
        ps2native::create_directories(directory / "cd");
        ps2native::create_directories(directory / "session");
        std::vector<uint8_t> elf(0x108, 0);
        const auto word = [&](size_t at, uint32_t value, unsigned size = 4) {
            for (unsigned i = 0; i < size; ++i) elf.at(at + i) = static_cast<uint8_t>(value >> (8 * i));
        };
        std::memcpy(elf.data(), "\177ELF\1\1\1", 7);
        word(16, 2, 2); word(18, 8, 2); word(20, 1); word(24, 0x100000);
        word(28, 52); word(40, 52, 2); word(42, 32, 2); word(44, 1, 2);
        word(52, 1); word(56, 0x100); word(60, 0x100000); word(64, 0x100000);
        word(68, 8); word(72, 16); word(76, 5); word(80, 4);
        word(0x100, 0x03e00008);
        const auto executable = directory / "cd" / "FAKE.ELF";
        write_file_atomically(executable, elf);
        write(directory / "cd" / "OSDSYS", "original program fixture");
        write(directory / "disc.iso", "read-only image fixture");
        std::vector<uint8_t> image(16, 0);
        std::copy_n(elf.data() + 0x100, 8, image.data());
        const auto identity = sha256_hex(image);
        const EeAotBinding binding{0, 1, target};
        const EeAotModule module{identity.c_str(), 0x100000, 0, image.data(), image.size(), &binding, 1};
        const auto receipt = "ps2n-console-disc-v1\nid=fixture\nsha256=" + identity +
            "\nelf_sha256=" + sha256_hex(elf) + "\ngame_directory=" + path_utf8(directory) +
            "\nelf=" + path_utf8(executable) + "\ncd_image=" + path_utf8(directory / "disc.iso") +
            "\nguest=FAKE.ELF\ndisc_type=18\nimage_size=23\n";
        require(fs::file_size(directory / "disc.iso") == 23, "Fixture size changed");
        write(directory / "session" / "fixture.txt", receipt);
        auto runtime = std::make_unique<PS2Runtime>();
        require(runtime->memory().initialize() && runtime->syncCoreSubsystems(), "Runtime fixture failed");
        auto paths = PS2Runtime::getIoPaths();
        paths.elfDirectory = directory / "cd";
        paths.mcRoot = directory / "card";
        PS2Runtime::setIoPaths(paths);
        runtime->eeScheduler().registerAotModule(module);
        PS2HostDevices devices;
        host::ConsoleSession session(directory, directory / "control");
        session.attach(*runtime, devices, "fixture");
        ps2SetHostDevices(runtime.get(), &devices);
        struct Detach { const void* owner; ~Detach() { ps2SetHostDevices(owner, nullptr); } } detach{runtime.get()};
        require(devices.disc && devices.disc->type == 0x12 && !devices.disc->trayOpen, "Initial disc state mismatch");
        auto* ram = runtime->memory().getRDRAM();
        runtime->cpu().pc = 0x2000;
        runtime->eeScheduler().reset(ram, runtime->cpu());
        runtime->eeScheduler().accountCycles(12345);
        const auto cycle = runtime->eeScheduler().readCop0Count();
        const auto iop = runtime->allocateIopMemory(4);
        const uint32_t sentinel = 0x12345678;
        require(iop && runtime->writeIopMemory(iop, &sentinel, 4), "IOP fixture allocation failed");
        require(runtime->memory().read8(0x1f40200f) == 0x12 &&
            runtime->memory().read8(0xbf40200f) == 0x12 &&
            runtime->memory().read16(0x1f40200e) == 0x1200 &&
            runtime->memory().read32(0x1f40200c) == 0x12000000,
            "EE CDVD bus did not read the same inserted medium as the IOP");
        require(Ps2GuestRead8(ram, &runtime->cpu(), runtime.get(), 0x1f40200f) == 0x12 &&
            Ps2GuestRead8(ram, &runtime->cpu(), runtime.get(), 0xbf40200f) == 0x12,
            "Generated EE access bypassed the CDVD bus");
        // Generated code reaches RAM and its uncached mirrors inline and every other address out of line;
        // each route must land where the runtime's own classification sends it.
        auto* cpu = &runtime->cpu();
        Ps2GuestWrite32(ram, cpu, runtime.get(), 0x21f00000u, 0x11223344u);
        require(Ps2GuestRead32(ram, cpu, runtime.get(), 0x01f00000u) == 0x11223344u &&
            Ps2GuestRead32(ram, cpu, runtime.get(), 0x31f00000u) == 0x11223344u &&
            Ps2GuestRead32(ram, cpu, runtime.get(), 0xa1f00000u) == 0x11223344u, "RAM mirrors reached different memory");
        uint32_t below;
        std::memcpy(&below, ram + 0x10, 4);
        Ps2GuestWrite32(ram, cpu, runtime.get(), 0x70000010u, ~below);
        require(Ps2GuestRead32(ram, cpu, runtime.get(), 0x70000010u) == ~below && std::memcmp(ram + 0x10, &below, 4) == 0,
            "Scratchpad access reached RAM");
        uint8_t edge[8];
        std::memcpy(edge, ram + 0x1fffffc, 4); std::memcpy(edge + 4, ram, 4);
        Ps2GuestWrite64(ram, cpu, runtime.get(), 0x21fffffcu, 0x0807060504030201ull);
        require(ram[0x1ffffff] == 0x04 && ram[0] == 0x05 &&
            Ps2GuestRead64(ram, cpu, runtime.get(), 0x01fffffcu) == 0x0807060504030201ull, "RAM-end access did not wrap");
        std::memcpy(ram + 0x1fffffc, edge, 4); std::memcpy(ram, edge + 4, 4);
        std::memcpy(ram + 0x1e0000, "cdrom0:\\FAKE.ELF;1", 19);
        std::memcpy(ram + 0x1e0100, "argument", 9);
        const uint32_t pointer = 0x1e0100;
        std::memcpy(ram + 0x1e0200, &pointer, 4);
        const GuestExecutableRequest request(6, 0x2000, {0x1e0000, 1, 0x1e0200, 0}, "fixture");
        R5900Context sif;
        for (uint32_t reg : {0x80000000u, 0x80000001u, 0x80000002u}) {
            SET_GPR_U32(&sif, 4, reg); SET_GPR_U32(&sif, 5, 0x123400);
            ps2_stubs::sceSifSetReg(ram, &sif, runtime.get());
        }
        SET_GPR_U32(&sif, 4, 8u); SET_GPR_U32(&sif, 5, 0x123400u);
        ps2_stubs::sceSifSetSreg(ram, &sif, runtime.get());
        session.loadExecutable(*runtime, request);
        SET_GPR_U32(&sif, 4, 8u); ps2_stubs::sceSifGetSreg(ram, &sif, runtime.get());
        require(getRegU32(&sif, 2) == 0u, "LoadExec retained the previous EE library's SIF sregs");
        for (uint32_t reg : {0x80000000u, 0x80000001u, 0x80000002u}) {
            SET_GPR_U32(&sif, 4, reg); ps2_stubs::sceSifGetReg(ram, &sif, runtime.get());
            require(getRegU32(&sif, 2) == 0, "LoadExec retained stale EE SIF registration");
        }
        uint32_t retained = 0;
        require(runtime->readIopMemory(iop, &retained, 4) && retained == sentinel, "LoadExec reset IOP state");
        require(runtime->cpu().pc == 0x100000 && runtime->lookupFunction(0x100000) == target,
            "LoadExec did not bind the prepared image");
        require(runtime->eeScheduler().readCop0Count() == cycle, "LoadExec changed the console clock");
        require(runtime->cpu().vu0_q == 1.0f &&
            _mm_extract_epi32(_mm_castps_si128(runtime->cpu().vu0_vf[0]), 3) == 0x3f800000,
            "LoadExec lost VU0 architectural constants");
        runtime->eeScheduler().writeExecutableArguments(ram, 0x1000, "unused");
        uint32_t count = 0, first = 0, second = 0;
        std::memcpy(&count, ram + 0x1000, 4);
        std::memcpy(&first, ram + 0x1004, 4); std::memcpy(&second, ram + 0x1008, 4);
        require(count == 2 && std::string(reinterpret_cast<char*>(ram + first)) == "cdrom0:\\FAKE.ELF;1" &&
            std::string(reinterpret_cast<char*>(ram + second)) == "argument", "LoadExec lost or reordered argv");
        require(!ram[0x1e0100], "Old user memory survived LoadExec");
        const auto generation = devices.disc->generation;
        write(directory / "control", "1 eject\n"); session.poll(); session.poll(); session.service(*runtime);
        require(read_file(directory / "control.ack") == std::vector<uint8_t>{'1', '\n'},
            "Launcher cannot safely replace a command without its receipt");
        require(devices.disc->trayOpen && !devices.disc->type && devices.disc->generation == generation + 1,
            "Eject was lost or applied twice");
        require(runtime->memory().read8(0x1f40200f) == 0 && runtime->memory().read8(0x1f40200a) == 1,
            "EE CDVD bus retained ejected media");
        session.service(*runtime);
        require(devices.disc->generation == generation + 1, "Duplicate command survived the queue");
        write(directory / "control", "2 insert unknown\n"); session.poll(); session.service(*runtime);
        require(!devices.disc->type, "Unprepared media was fabricated");
        write(directory / "control", "3 insert fixture\n"); session.poll(); session.service(*runtime);
        require(devices.disc->type == 0x12 && !devices.disc->trayOpen, "Reinsertion failed");
        write(directory / "control", "-1 reset\n"); session.poll(); session.service(*runtime);
        write(directory / "control", "4 reset\n"); session.poll();
        bool reset = false;
        try { session.service(*runtime); } catch (const host::ConsoleResetRequest&) { reset = true; }
        require(reset && devices.disc->type == 0x12, "RESET changed the inserted medium");
        std::memcpy(ram + 0x1e0000, "host:unprepared", 16);
        rejects([&] { session.loadExecutable(*runtime, request); });
        // A game started directly: the other executables of its disc, and back to its own.
        const auto programReceipt = "ps2n-disc-program-v1\nsha256=" + identity + "\nelf_sha256=" + sha256_hex(elf) +
            "\nelf=" + path_utf8(executable) + "\nguest=FAKE.ELF\n";
        ps2native::create_directories(directory / "programs");
        write(directory / "programs" / "fake.txt", programReceipt);
        auto boot = elf;
        boot[0x104] = 0x21;  // another image: only the build's own table can run it
        write_file_atomically(directory / "cd" / "BOOT.ELF", boot);
        const host::DiscPrograms programs(directory, directory / "cd" / "BOOT.ELF");
        const auto start = [&](const char* name) {
            std::memcpy(ram + 0x1e0000, name, std::strlen(name) + 1);
            std::memcpy(ram + 0x1e0100, "argument", 9);
            std::memcpy(ram + 0x1e0200, &pointer, 4);
            programs.loadExecutable(*runtime, request);
        };
        start("cdrom0:\\FAKE.ELF;1");
        require(runtime->cpu().pc == 0x100000 && runtime->lookupFunction(0x100000) == target && ram[0x100004] == 0,
            "A disc program did not run its prepared module");
        start("cdrom0:\\boot.elf;1");
        require(runtime->cpu().pc == 0x100000 && !runtime->eeScheduler().executableModule(0x100000, ram) &&
            ram[0x100004] == 0x21, "The boot executable was not loaded again");
        require(!runtime->hasFunction(0x100000) || runtime->lookupFunction(0x100000) != target,
            "The boot executable kept the disc program's functions");
        require(runtime->memory().isCodeAddress(0x100000) && !runtime->memory().isCodeAddress(0x10000c),
            "Code areas of the replaced executable outlived it");
        rejects([&] { start("cdrom0:\\OTHER.ELF;1"); });
        std::cout << "PASS console media, request bounds, argv, prepared handoff and retained IOP/time\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n'; return 1;
    }
}
