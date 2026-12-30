#pragma once
#include <memory>
#include <cstdint>
#include <filesystem>
#include <vector>
class GSRasterBackend;
struct GSRegisters;
struct PresentationFrame;
struct GSPresentationRequest;

// Selection is host-only; unavailable devices fail explicitly.
bool ps2n_parallel_gs_available();
// pipelineCache: VkPipelineCache file, loaded before shader precompilation and saved on shutdown.
std::unique_ptr<GSRasterBackend> ps2n_parallel_gs(const GSRegisters& registers, bool enhanced,
                                                  const std::filesystem::path& pipelineCache);
void ps2n_trace_scanout(const PresentationFrame& frame, const GSPresentationRequest& request);
// GIF packet framing shared with the frontend's per-packet parser.
uint32_t ps2n_gif_payload_bytes(uint64_t tag);             // payload bytes a tag announces
uint32_t ps2n_gif_loops_in(uint64_t tag, uint32_t bytes);  // whole loops of that tag present in bytes
uint32_t ps2n_whole_gif_tags(const uint8_t* data, uint32_t size);  // leading bytes made of complete tags
inline constexpr uint32_t ps2n_gs_pages = 512, ps2n_gs_page_bytes = 8192;
struct GsPageSpan { uint32_t first = 0, count = 0; };
// Pages of VRAM (8 KiB, wrapping at 512) that hold a rectangle of a buffer; `base` counts 256-byte blocks.
GsPageSpan ps2n_gs_page_span(uint32_t base, uint32_t bufferWidth, uint32_t psm, uint32_t x, uint32_t y,
                             uint32_t width, uint32_t height);
void ps2n_trace_vram(const std::vector<uint8_t>& vram, uint64_t tick);
