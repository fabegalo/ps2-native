#include "ps2native/nvm.hpp"

#include "ps2native/sha256.hpp"
#include "ps2native/io.hpp"

#include <algorithm>
#include <cctype>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <cerrno>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace ps2native {
namespace {
// MECHACON v5+ EEPROM (byte offsets). Configuration areas, model name, i.LINK
// ID and console ID offsets and the block counts per area are PCSX2's layout
// for "eeproms from bios v1.70 and up"; the model name at 0x1B0 is also what
// psdevwiki lists for Dragon MECHACONs. Behavioural reference only: no code
// is taken from either.
constexpr NvmLayoutInfo kDragon{
    "Dragon (MECHACON v5+)",
    {NvmArea{0x270u, 4u}, NvmArea{0x2B0u, 2u}, NvmArea{0x200u, 7u}},
    0x1B0u,
    0x1E0u,
    0x1F0u,
    0x180u,
    "PCSX2 NVM layout for BIOS v1.70+ and psdevwiki's Dragon model name offset",
};

std::string hex_bytes(std::span<const std::uint8_t> bytes) {
    std::ostringstream stream;
    for (const auto byte : bytes)
        stream << std::uppercase << std::hex << std::setw(2) << std::setfill('0') << static_cast<unsigned>(byte);
    return stream.str();
}

[[noreturn]] void refuse(const std::string& reason) { throw std::runtime_error("NVM image refused: " + reason); }
} // namespace

const NvmLayoutInfo& nvm_layout_info(NvmLayout layout) noexcept {
    switch (layout) {
        case NvmLayout::Dragon: return kDragon;
    }
    return kDragon;
}

std::uint16_t NvmImage::word(std::uint32_t address) const {
    if (address >= kNvmWords) throw std::out_of_range("NVM word address out of range");
    return static_cast<std::uint16_t>(bytes[2u * address] | (bytes[2u * address + 1u] << 8));
}

std::span<const std::uint8_t, kNvmConfigBlockBytes> NvmImage::config_block(unsigned area, unsigned index) const {
    const auto& info = nvm_layout_info(layout).config.at(area);
    if (index >= info.blocks) throw std::out_of_range("NVM configuration block out of range");
    return std::span<const std::uint8_t, kNvmConfigBlockBytes>(bytes.data() + info.offset + index * kNvmConfigBlockBytes,
                                                              kNvmConfigBlockBytes);
}

NvmImage load_nvm_image(std::span<const std::uint8_t> bytes, const ConsoleHardware& hardware,
                        const NvmLoadOptions& options) {
    const auto console = std::string(hardware.model) + ":" + std::string(hardware.mainboard);
    if (bytes.size() != kNvmBytes)
        refuse(std::to_string(bytes.size()) + " bytes; a MECHACON NVM dump holds 1024 (512 words read with "
               "sceCdReadNVM, as PS2Ident writes it)");
    NvmImage image;
    image.bytes.assign(bytes.begin(), bytes.end());
    image.sha256 = sha256_hex(bytes);
    if (options.expected_sha256) {
        auto expected = *options.expected_sha256;
        std::transform(expected.begin(), expected.end(), expected.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (expected != image.sha256) refuse("SHA-256 " + image.sha256 + " does not match the expected " + expected);
    }
    if (!hardware.mechacon)
        refuse("console " + console + " has no MECHACON data in its profile, so its NVM layout is unknown");
    const auto& mechacon = *hardware.mechacon;
    image.layout = mechacon.layout;
    const auto& layout = nvm_layout_info(image.layout);

    // Model name: printable ASCII up to the first NUL, within 16 bytes.
    const auto name = bytes.subspan(layout.model_name, 16u);
    const auto end = std::find(name.begin(), name.end(), std::uint8_t{0});
    if (end == name.end() || end == name.begin() ||
        !std::all_of(name.begin(), end, [](std::uint8_t c) { return c >= 0x20u && c < 0x7Fu; }))
        refuse("no NUL-terminated model name at NVM offset 0x1B0 (bytes " + hex_bytes(name) + "); not a " +
               std::string(layout.name) + " NVM, or not initialised");
    image.model_name.assign(name.begin(), end);
    if (image.model_name != hardware.model)
        refuse("the NVM belongs to a " + image.model_name + ", not to the selected " + console +
               "; NVM images are never shared between models");
    const auto model_id = bytes.subspan(layout.ilink_id + 1u, 3u);
    if (!std::equal(model_id.begin(), model_id.end(), mechacon.model_id.begin()))
        refuse("model ID " + hex_bytes(model_id) + " (i.LINK ID bytes 1-3) differs from " +
               hex_bytes(mechacon.model_id) + ", the PS2Ident database value for " + console);
    const auto con_model_id = bytes.subspan(layout.console_id, 2u);
    if (!std::equal(con_model_id.begin(), con_model_id.end(), mechacon.con_model_id.begin()))
        refuse("console model ID " + hex_bytes(con_model_id) + " (console ID bytes 0-1) differs from " +
               hex_bytes(mechacon.con_model_id) + ", the PS2Ident database value for " + console);

    for (unsigned area = 0; area < kNvmConfigAreas; ++area)
        for (unsigned index = 0; index < layout.config[area].blocks; ++index) {
            const auto block = image.config_block(area, index);
            std::uint8_t sum = 0;
            for (std::size_t i = 0; i + 1u < block.size(); ++i) sum = static_cast<std::uint8_t>(sum + block[i]);
            image.config_checksum_ok[area].push_back(sum == block.back());
        }
    return image;
}
NvmImage create_virtual_nvm(const ConsoleHardware& hardware) {
    if (!hardware.mechacon || hardware.romver.size() != 14 || hardware.mechacon->layout != NvmLayout::Dragon)
        throw std::runtime_error("Virtual NVM needs a verified console profile and EEPROM layout");
    // Regional EEPROM records and language bytes: pinned PCSX2 CDVD_internal.h.
    std::string_view region;
    switch (hardware.romver[4]) {
        case 'J': region = "JJjpnJJ"; break;
        case 'A': region = "AAengAU"; break;
        case 'E': region = "EEengEE"; break;
        case 'H': region = "HHengJA"; break;
        case 'C': region = "CCschJC"; break;
        default: throw std::runtime_error("Virtual NVM regional defaults are not verified for this profile");
    }
    const auto& layout = nvm_layout_info(hardware.mechacon->layout);
    std::vector<std::uint8_t> bytes(kNvmBytes);
    if (hardware.model.size() >= 16) throw std::runtime_error("Virtual NVM model name exceeds its field");
    std::copy(hardware.model.begin(), hardware.model.end(), bytes.begin() + layout.model_name);
    std::copy(hardware.mechacon->model_id.begin(), hardware.mechacon->model_id.end(), bytes.begin() + layout.ilink_id + 1);
    std::copy(hardware.mechacon->con_model_id.begin(), hardware.mechacon->con_model_id.end(), bytes.begin() + layout.console_id);
    if (hardware.romver.substr(0, 4) >= "0200")
        std::copy(region.begin(), region.end(), bytes.begin() + layout.region_parameters);
    const auto config = layout.config[1].offset + 16;
    const bool japanese = hardware.romver[4] == 'J', chinese = hardware.romver[4] == 'C';
    bytes[config] = japanese ? 0x20 : 0x30;
    bytes[config + 1] = japanese ? 0x20 : chinese ? 0x2b : 0x21;
    bytes[config + 5] = 0x70;
    bytes[config + 15] = japanese ? 0x30 : chinese ? 0x4b : 0x41;
    auto image = load_nvm_image(bytes, hardware);
    image.virtualized = true;
    return image;
}

struct PersistentNvm::Lease {
#ifdef _WIN32
    HANDLE handle = INVALID_HANDLE_VALUE;
    explicit Lease(const std::filesystem::path& path) {
        handle = CreateFileW(native_io_path(path).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                             OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE)
            throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "Console NVM is already in use or inaccessible");
    }
    ~Lease() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
#else
    int handle = -1;
    explicit Lease(const std::filesystem::path& path) {
        handle = ::open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
        if (handle < 0) throw std::system_error(errno, std::generic_category(), "Cannot open console NVM lease");
        if (flock(handle, LOCK_EX | LOCK_NB) != 0) {
            const int error = errno;
            ::close(handle); handle = -1;
            throw std::system_error(error, std::generic_category(), "Console NVM is already in use or inaccessible");
        }
    }
    ~Lease() { if (handle >= 0) ::close(handle); }
#endif
};

PersistentNvm::PersistentNvm(const std::filesystem::path& root, std::string_view rom,
                           const ConsoleHardware& hardware, const NvmImage& seed,
                           std::span<const std::uint8_t> identity) {
    if (rom.size() != 64 || !std::all_of(rom.begin(), rom.end(), [](unsigned char c) { return std::isxdigit(c); }))
        throw std::runtime_error("Persistent NVM needs a ROM0 SHA-256 identity");
    (void)load_nvm_image(seed.bytes, hardware, {seed.sha256});
    const std::string key = "ps2n-nvm-v1\n" + std::string(rom) + "\n" + std::string(hardware.model) + ":" +
        std::string(hardware.mainboard) + "\n" + (seed.virtualized ? "virtual-v1" : seed.sha256);
    const auto digest = sha256_hex({reinterpret_cast<const std::uint8_t*>(key.data()), key.size()});
    path_ = root / "nvm" / (digest + ".nvm");
    ps2native::create_directories(path_.parent_path());
    auto lock = path_; lock += ".lock";
    lease_ = std::make_unique<Lease>(lock);
    const bool existing = file_exists(path_);
    bytes_ = existing ? read_file(path_) : seed.bytes;
    if (!existing && seed.virtualized) {
        if (identity.size() != 10) throw std::runtime_error("A new virtual console requires ten host identity bytes");
        const auto& layout = nvm_layout_info(hardware.mechacon->layout);
        std::copy_n(identity.begin(), 4, bytes_.begin() + layout.ilink_id + 4);
        std::copy_n(identity.begin() + 4, 6, bytes_.begin() + layout.console_id + 2);
    }
    (void)load_nvm_image(bytes_, hardware);
    if (!existing) write_file_atomically(path_, bytes_);
}

PersistentNvm::~PersistentNvm() = default;

bool PersistentNvm::write(std::size_t offset, std::span<const std::uint8_t> data) {
    if (offset > bytes_.size() || data.size() > bytes_.size() - offset) return false;
    auto candidate = bytes_;
    std::copy(data.begin(), data.end(), candidate.begin() + offset);
    write_file_atomically(path_, candidate);
    // The device borrows this allocation; preserve its address after every write.
    std::copy(candidate.begin(), candidate.end(), bytes_.begin());
    return true;
}
} // namespace ps2native
