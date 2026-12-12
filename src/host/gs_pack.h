#pragma once
#include <filesystem>
#include <cstdint>
#include <vector>

struct GsImagePatch {
    unsigned width, height;
    std::vector<uint32_t> rgba;
};

GsImagePatch ps2n_load_hd_texture(const std::filesystem::path& root, unsigned tw, unsigned th,
                                  const std::vector<uint32_t>& blocks);
