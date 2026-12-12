#include "gs_pack.h"
#include <raylib.h>
#include <fstream>
#include <cstdio>
#include <stdexcept>
#define XXH_INLINE_ALL
#include <xxhash.h>

// PCSX2 full PSMCT32 base level. The hash input is a row-major sequence of swizzled 8x8 blocks.
// Keep PNG decoding out of the window system translation unit (raylib and Win32 share names).
GsImagePatch ps2n_load_hd_texture(const std::filesystem::path& root, unsigned tw, unsigned th,
                                  const std::vector<uint32_t>& blocks) {
    char name[64];
    std::snprintf(name, sizeof name, "%llx-%08x.png",
                  static_cast<unsigned long long>(XXH3_64bits(blocks.data(), blocks.size()*4)),
                  (tw << 6) | (th << 10));
    std::ifstream input(root / name, std::ios::binary | std::ios::ate);
    if (!input) return {};
    const auto length = input.tellg();
    if (length < 33 || length > 32*1024*1024)
        throw std::runtime_error("Invalid HD texture size");
    std::vector<unsigned char> bytes(static_cast<size_t>(length));
    if (!input.seekg(0).read(reinterpret_cast<char*>(bytes.data()), bytes.size()))
        throw std::runtime_error("Short HD texture read");
    auto be = [&](unsigned p) {
        return uint32_t(bytes[p]) << 24 | uint32_t(bytes[p+1]) << 16 |
               uint32_t(bytes[p+2]) << 8 | bytes[p+3];
    };
    const auto w = be(16), h = be(20);
    if (be(0) != 0x89504e47 || be(4) != 0x0d0a1a0a || be(8) != 13 || be(12) != 0x49484452 ||
        w > 4096 || h > 4096 || !w || !h || (w << th) != (h << tw))
        throw std::runtime_error("Expected a proportional HD PNG up to 4096x4096");
    Image image = LoadImageFromMemory(".png", bytes.data(), static_cast<int>(bytes.size()));
    struct Release { Image& image; ~Release() { if (image.data) UnloadImage(image); } } cleanup{image};
    if (!image.data || unsigned(image.width) != w || unsigned(image.height) != h)
        throw std::runtime_error("Cannot decode HD texture");
    ImageFormat(&image, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8);
    if (!image.data || image.format != PIXELFORMAT_UNCOMPRESSED_R8G8B8A8)
        throw std::runtime_error("Cannot convert HD texture");
    const auto* pixels = static_cast<const uint32_t*>(image.data);
    return {w, h, {pixels, pixels + w*h}};
}
