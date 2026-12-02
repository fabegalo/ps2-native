#include "Kernel/Stubs/CD.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>

static void require(bool value, const char *message) { if (!value) throw std::runtime_error(message); }

// Guest libcdvd linked into game code reads by LSN through the IOP, so sceCdSearchFile must report
// the image's own LSN for files on the CD image, even when an extracted host copy exists.
int main(int, char **argv) {
    constexpr uint32_t kSector = 2048u;
    const auto scratch = std::filesystem::temp_directory_path() / "ps2n-sdk-cd-search";
    std::filesystem::remove_all(scratch);
    std::filesystem::create_directories(scratch / "cd");
    std::vector<uint8_t> image(20u * kSector, 0u);
    auto record = [&](size_t at, uint32_t lsn, uint32_t size, uint8_t flags, const std::string &name) {
        image[at] = static_cast<uint8_t>(33u + name.size() + ((name.size() & 1u) ? 0u : 1u));
        std::memcpy(&image[at + 2u], &lsn, 4u);
        std::memcpy(&image[at + 10u], &size, 4u);
        image[at + 25u] = flags;
        image[at + 32u] = static_cast<uint8_t>(name.size());
        std::memcpy(&image[at + 33u], name.data(), name.size());
    };
    image[16u * kSector] = 1u;
    std::memcpy(&image[16u * kSector + 1u], "CD001", 5u);
    record(16u * kSector + 156u, 18u, kSector, 2u, std::string(1, '\0'));
    record(18u * kSector, 19u, 5u, 0u, "DATA.BIN;1");
    std::memcpy(&image[19u * kSector], "iso!!", 5u);
    std::ofstream(scratch / "disc.iso", std::ios::binary).write(reinterpret_cast<const char *>(image.data()), image.size());
    std::ofstream(scratch / "cd" / "data.bin", std::ios::binary).write("host-copy", 9);
    std::ofstream(scratch / "cd" / "loose.bin", std::ios::binary).write("loose", 5);

    const auto original = PS2Runtime::getIoPaths();
    int failed = 0;
    try {
        auto paths = original;
        paths.elfDirectory = paths.hostRoot = paths.cdRoot = scratch / "cd";
        paths.cdImage = scratch / "disc.iso";
        PS2Runtime::setIoPaths(paths);
        std::vector<uint8_t> ram(PS2_RAM_SIZE, 0u);
        R5900Context ctx{};
        auto search = [&](const char *path) {
            std::strcpy(reinterpret_cast<char *>(ram.data() + 0x2000), path);
            SET_GPR_U32(&ctx, 4, 0x1000u);
            SET_GPR_U32(&ctx, 5, 0x2000u);
            ps2_stubs::sceCdSearchFile(ram.data(), &ctx, nullptr);
            uint32_t lsn = 0u, size = 0u;
            std::memcpy(&lsn, ram.data() + 0x1000, 4u);
            std::memcpy(&size, ram.data() + 0x1004, 4u);
            return std::make_tuple(static_cast<int32_t>(GPR_U32((&ctx), 2)), lsn, size);
        };
        const auto [found, lsn, size] = search("\DATA.BIN;1");
        require(found == 1 && lsn == 19u && size == 5u, "a file on the image must report the image's LSN and size");
        SET_GPR_U32(&ctx, 4, lsn);
        SET_GPR_U32(&ctx, 5, 1u);
        SET_GPR_U32(&ctx, 6, 0x4000u);
        ps2_stubs::sceCdRead(ram.data(), &ctx, nullptr);
        require(std::memcmp(ram.data() + 0x4000, "iso!!", 5) == 0, "sceCdRead of that LSN must read the image");
        const auto [looseFound, looseLsn, looseSize] = search("\LOOSE.BIN;1");
        require(looseFound == 1 && looseSize == 5u && looseLsn >= 20u, "a host-only file must get an LSN past the image");
    } catch (const std::exception &error) {
        std::cerr << argv[0] << ": " << error.what() << '\n';
        failed = 1;
    }
    PS2Runtime::setIoPaths(original);
    std::filesystem::remove_all(scratch);
    return failed;
}
