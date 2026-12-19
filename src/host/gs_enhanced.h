#pragma once
#include "gs_interface.hpp"
#include "shaders/swizzle_utils.h"
#include "gs_pack.h"
#include <array>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#ifdef __APPLE__
#include <cerrno>
#include <type_traits>
#include <xlocale.h>
#endif

// Presentation-only. No replacement image or post-process output can become a GS texture,
// framebuffer, local-to-host transfer or part of a saved state.
class GsEnhanced final : public ParallelGS::GSInterface::DrawObserver {
    struct Sprite {
        unsigned x, y, tbp, tbw, tw, th;
    };
    struct Target {
        std::array<uint32_t, 2048> tiles{};
        unsigned stride = 0, zbp = 0, zpsm = 0;
        bool hasDepth = false;
        std::vector<Sprite> sprites;
    };
    std::unordered_map<unsigned, Target> targets;
    std::filesystem::path pack;
    struct Parameters {
        int offset[2], extent[2], base[2], scale;
        unsigned stride, zbp, zpsm;
        float sharpen, ao;
        int radius, smaa, hasPack;
    } cfg{};
    template<class T> static T setting(const char* key, T fallback, T low, T high) {
        const auto* raw = std::getenv(key);
        if (!raw) return fallback;
        const auto end = raw + std::char_traits<char>::length(raw);
        T result{};
        bool valid;
#ifdef __APPLE__
        // Xcode 16 libc++ lacks floating-point from_chars. Keep its C-locale
        // decimal grammar, including signed exponents but no leading plus.
        if constexpr (std::is_floating_point_v<T>) {
            const std::string_view text(raw);
            if (text.empty() || text.front() == '+' ||
                text.find_first_not_of("0123456789.-+eE") != std::string_view::npos)
                throw std::runtime_error(std::string("Invalid ") + key);
            auto locale = newlocale(LC_NUMERIC_MASK, "C", nullptr);
            if (!locale) throw std::runtime_error("Cannot create GS numeric locale");
            char* tail = nullptr;
            errno = 0;
            result = strtof_l(raw, &tail, locale);
            // A representable subnormal may set ERANGE too.
            valid = tail == end && !(errno == ERANGE && result == 0);
            freelocale(locale);
        } else
#endif
        {
            const auto parsed = std::from_chars(raw, end, result);
            valid = parsed.ec == std::errc{} && parsed.ptr == end;
        }
        if (!valid || !std::isfinite(result) || result < low || result > high)
            throw std::runtime_error(std::string("Invalid ") + key);
        return result;
    }

    // Retain a sprite only if its current opaque source still agrees with every displayed
    // pixel. Overlays, feedback, atlas subregions and indexed textures stay with the GS.
    void overlay(const Sprite& s, const uint32_t* memory, unsigned fbp, unsigned width,
                 unsigned height, std::vector<uint32_t>& data) {
        const unsigned w = 1u << s.tw, h = 1u << s.th;
        const int left = int(s.x) - cfg.base[0], top = int(s.y) - cfg.base[1];
        const int x0 = (left + cfg.offset[0])*cfg.scale, y0 = (top + cfg.offset[1])*cfg.scale;
        if (left < 0 || top < 0 || left+int(w) > cfg.extent[0] || top+int(h) > cfg.extent[1] ||
            x0 < 0 || y0 < 0 || x0+w*cfg.scale > width || y0+h*cfg.scale > height) return;
        auto address = [](unsigned x, unsigned y, unsigned bp, unsigned bw) {
            return ParallelGS::swizzle_PS2(x, y, bp, bw, ParallelGS::PSMCT32, 0x3fffff);
        };
        std::vector<uint32_t> blocks;
        blocks.reserve(w*h);
        for (unsigned y = 0; y < h; y += 8)
            for (unsigned x = 0; x < w; x += 8) {
                const auto* block = memory + address(x, y, s.tbp, s.tbw);
                blocks.insert(blocks.end(), block, block+64);
            }
        const auto replacement = ps2n_load_hd_texture(pack, s.tw, s.th, blocks);
        if (replacement.rgba.empty()) return;
        for (unsigned y = 0; y < h; ++y)
            for (unsigned x = 0; x < w; ++x) {
                const auto src = memory[address(x, y, s.tbp, s.tbw)];
                const auto dst = memory[address(s.x+x, s.y+y, fbp*32, cfg.stride)];
                if ((src >> 24) < 128 || ((src ^ dst) & 0xffffff)) return;
            }
        for (auto pixel : replacement.rgba) if ((pixel >> 24) != 255) return;
        data.resize(2048+size_t(width)*height);
        for (unsigned y = 0; y < h*cfg.scale; ++y)
            for (unsigned x = 0; x < w*cfg.scale; ++x) {
                const unsigned u = x*replacement.width/(w*cfg.scale);
                const unsigned v = y*replacement.height/(h*cfg.scale);
                data[2048+(y0+y)*width+x0+x] = replacement.rgba[v*replacement.width+u];
            }
        cfg.hasPack = 1;
    }

public:
    static ParallelGS::SuperSampling sampling() {
        unsigned count = setting("PS2N_GS_SSAA", 4u, 1u, 16u);
        if (count & (count-1)) throw std::runtime_error("PS2N_GS_SSAA must be 1, 2, 4, 8 or 16");
        return ParallelGS::SuperSampling(count);
    }
    GsEnhanced() {
        cfg.sharpen = setting("PS2N_GS_SHARPEN", 0.f, 0.f, 1.f);
        cfg.ao = setting("PS2N_GS_AO", 0.f, 0.f, 1.f);
        cfg.radius = setting("PS2N_GS_AO_RADIUS", 4, 1, 16);
        cfg.smaa = setting("PS2N_GS_SMAA", 0, 0, 1);
#ifdef _WIN32
        if (const auto* path = _wgetenv(L"PS2N_GS_TEXTURES")) pack = path;
#else
        if (const auto* path = std::getenv("PS2N_GS_TEXTURES")) pack = path;
#endif
        if (!pack.empty() && !std::filesystem::is_directory(pack))
            throw std::runtime_error("PS2N_GS_TEXTURES must point to a replacements directory");
    }
    bool active() const { return cfg.sharpen || cfg.ao || cfg.smaa || !pack.empty(); }
    void reset() { targets.clear(); }

    void observe(const ParallelGS::FRAMEBits& fb, const ParallelGS::ZBUFBits& z,
                 const ivec4& bb, bool depth, const ParallelGS::TEX0Bits* sprite) override {
        if (!fb.FBW || fb.PSM > 1 || bb.x < 0 || bb.y < 0 || bb.z >= 2048 || bb.w >= 2048) {
            targets.erase(unsigned(fb.FBP));
            return;
        }
        auto& target = targets[unsigned(fb.FBP)];
        if (target.stride != fb.FBW) {
            target = {};
            target.stride = fb.FBW;
        }
        if (depth && !z.ZMSK && z.PSM <= 1) {
            if (target.zbp != z.ZBP || target.zpsm != (48u | z.PSM)) target.tiles.fill(0);
            target.hasDepth = true;
            target.zbp = z.ZBP;
            target.zpsm = 48u | z.PSM;
        }
        if (sprite && !pack.empty() && !fb.PSM && sprite->TBW && sprite->TW >= 3 && sprite->TH >= 3 &&
            (1 << sprite->TW) == bb.z-bb.x+1 && (1 << sprite->TH) == bb.w-bb.y+1 &&
            target.sprites.size() < 64)
            target.sprites.push_back({unsigned(bb.x), unsigned(bb.y), unsigned(sprite->TBP0),
                                      unsigned(sprite->TBW), unsigned(sprite->TW), unsigned(sprite->TH)});
        if (!target.hasDepth) return;
        // Conservative 8x8 tile exclusion for HUD draws, even when only a corner is covered.
        for (int y = bb.y/8; y <= bb.w/8; ++y) {
            for (int x = bb.x/8; x <= bb.z/8; ++x) {
                auto& word = target.tiles[y*8+x/32];
                const auto bit = 1u << (x&31);
                if (depth && !z.ZMSK && z.PSM <= 1) word |= bit;
                else word &= ~bit;
            }
        }
    }

    void process(Vulkan::Device& device, ParallelGS::GSInterface& gpu, ParallelGS::ScanoutResult& out) {
        if (!out.image || !out.source_circuit) return;
        const auto& priv = gpu.get_priv_register_state();
        const auto& fb = out.source_circuit == 1 ? priv.dispfb1 : priv.dispfb2;
        auto it = targets.find(unsigned(fb.FBP));
        if (it == targets.end() || it->second.stride != fb.FBW || fb.PSM > 1) return;
        auto& target = it->second;
        cfg.offset[0] = out.source_rect.offset.x;
        cfg.offset[1] = out.source_rect.offset.y;
        cfg.extent[0] = int(out.source_rect.extent.width);
        cfg.extent[1] = int(out.source_rect.extent.height);
        cfg.base[0] = fb.DBX;
        cfg.base[1] = fb.DBY;
        cfg.scale = out.high_resolution_scanout ? 2 : 1;
        cfg.stride = fb.FBW;
        cfg.zbp = target.zbp;
        cfg.zpsm = target.zpsm;
        cfg.hasPack = 0;
        const auto width = out.image->get_width(), height = out.image->get_height();
        std::vector<uint32_t> data(target.tiles.begin(), target.tiles.end());
        if (!target.sprites.empty() && uint64_t(width)*height <= 4096u*4096u) {
            auto* memory = static_cast<const uint32_t*>(gpu.map_vram_read(0, 4194304));
            if (!memory) throw std::runtime_error("Cannot read GS texture blocks");
            for (const auto& s : target.sprites) overlay(s, memory, fb.FBP, width, height, data);
        }
        if (!cfg.hasPack && (!target.hasDepth || !(cfg.sharpen || cfg.smaa || cfg.ao))) return;
        static constexpr uint32_t shader[] =
#include "gs_enhance.inc"
        ;
        // The pinned Granite build omits runtime SPIRV-Cross reflection.
        Vulkan::ResourceLayout layout{};
        layout.push_constant_size = sizeof cfg;
        auto& bindings = layout.sets[0];
        bindings.sampled_image_mask = 1;
        bindings.storage_image_mask = 2;
        bindings.storage_buffer_mask = 12;
        bindings.fp_mask = 3;
        for (unsigned i = 0; i < 4; ++i) bindings.meta[i].array_size = 1;
        auto* program = device.request_program(shader, sizeof shader, &layout);
        auto info = Vulkan::ImageCreateInfo::render_target(width, height, VK_FORMAT_R8G8B8A8_UNORM);
        info.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        info.initial_layout = VK_IMAGE_LAYOUT_UNDEFINED;
        auto result = device.create_image(info);
        Vulkan::BufferCreateInfo upload{};
        upload.domain = Vulkan::BufferDomain::Host;
        upload.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        upload.size = data.size()*4;
        auto mask = device.create_buffer(upload, data.data());
        if (!program || !result || !mask) throw std::runtime_error("Cannot prepare Enhanced GS scanout");
        auto cmd = device.request_command_buffer();
        constexpr auto compute = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        constexpr auto transfer = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
        cmd->barrier(VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT,
                     compute, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
        cmd->image_barrier(*out.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL,
                           VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT,
                           compute, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        cmd->image_barrier(*result, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                           VK_PIPELINE_STAGE_2_NONE, 0, compute, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
        cmd->set_program(program);
        cmd->set_texture(0, 0, out.image->get_view(), Vulkan::StockSampler::NearestClamp);
        cmd->set_storage_texture(0, 1, result->get_view());
        cmd->set_storage_buffer(0, 2, gpu.get_vram_buffer(), 0, 4194304);
        cmd->set_storage_buffer(0, 3, *mask);
        cmd->push_constants(&cfg, 0, sizeof cfg);
        cmd->dispatch((width+7)/8, (height+7)/8, 1);
        cmd->image_barrier(*result, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           compute, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, transfer, VK_ACCESS_2_TRANSFER_READ_BIT);
        cmd->barrier(compute, VK_ACCESS_2_SHADER_STORAGE_READ_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                     VK_ACCESS_2_MEMORY_WRITE_BIT);
        device.submit(cmd);
        out.image = std::move(result);
    }
};
