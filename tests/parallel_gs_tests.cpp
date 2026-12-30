#include "ps2_transfer_state.h"
#include "gs_interface.hpp"
#include "gs_dump_parser.hpp"
#include "context.hpp"
#include "thread_id.hpp"
#include "memory_allocator.hpp"
#include "runtime/gs/ps2_gs_memory.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/gs/gs_cpu_backend.h"
#include "gs_command_backend.h"
#include "parallel_gs.h"
#include "gs_enhanced.h"
#include "pcsx2_gs_dump.h"
#include "runtime/ps2_memory.h"
#include "ps2x/iop/state_io.h"
#include <algorithm>
#include <array>
#include <cfenv>
#if defined(_M_X64) || defined(__SSE__)
#include <xmmintrin.h>
#endif
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <vector>
#include <filesystem>
#include <fstream>
#include <thread>
#include <chrono>
#include <cstdlib>
#ifdef _WIN32
#include <windows.h>
#endif

static void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

static PFN_vkGetPhysicalDeviceMemoryProperties2 originalBudgetQuery;
static unsigned budgetQueries;
static bool pressureOnFirstQuery;
static VKAPI_ATTR void VKAPI_CALL probeBudget(VkPhysicalDevice gpu, VkPhysicalDeviceMemoryProperties2* properties) {
    originalBudgetQuery(gpu, properties);
    ++budgetQueries;
    if (pressureOnFirstQuery && budgetQueries == 1) {
        for (auto* next = static_cast<VkBaseOutStructure*>(properties->pNext); next; next = next->pNext)
            if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT) {
                auto* budget = reinterpret_cast<VkPhysicalDeviceMemoryBudgetPropertiesEXT*>(next);
                std::fill(std::begin(budget->heapBudget), std::end(budget->heapBudget), 0);
            }
    }
}

static void memoryBudgetQueries(Vulkan::Device& device) {
    if (!device.get_device_features().supports_memory_budget) return;
    const auto& properties = device.get_memory_properties();
    unsigned type = 0;
    while (type < properties.memoryTypeCount &&
           !(properties.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) ++type;
    require(type < properties.memoryTypeCount, "host-visible test memory type unavailable");
    for (bool pressure : {false, true}) {
        Vulkan::DeviceAllocator allocator;
        allocator.init(&device);
        struct Probe {
            Probe() { originalBudgetQuery = vkGetPhysicalDeviceMemoryProperties2; vkGetPhysicalDeviceMemoryProperties2 = probeBudget; }
            ~Probe() { vkGetPhysicalDeviceMemoryProperties2 = originalBudgetQuery; }
        } probe;
        budgetQueries = 0;
        pressureOnFirstQuery = pressure;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        const bool allocated = allocator.internal_allocate(4096, type, Vulkan::AllocationMode::LinearDevice,
            &memory, nullptr, VK_OBJECT_TYPE_DEVICE, 0, nullptr);
        const auto queries = budgetQueries;
        if (allocated) allocator.internal_free_no_recycle(4096, type, memory);
        require(allocated, "budget regression allocation failed");
        require(queries == (pressure ? 2u : 1u),
                "budget must be queried once, then refreshed only after garbage collection");
    }
    std::cout << "PASS memory budget: one query normally, refresh after collection" << std::endl;
}

static void captureEnvironment(const std::filesystem::path& path) {
#ifdef _WIN32
    _wputenv_s(L"PS2N_GS_CAPTURE", path.c_str());
#else
    if (path.empty()) unsetenv("PS2N_GS_CAPTURE");
    else setenv("PS2N_GS_CAPTURE", path.c_str(), 1);
#endif
}

// The CPU device is a test oracle: the production GPU path must not raster twice.
class ComparedDevice final : public GSRasterBackend, public GSCommandBackend {
public:
    explicit ComparedDevice(ParallelGS::GSInterface& device, bool raster = true) : gpu(device), rasterNotifications(raster) {}
    bool needsRasterNotifications() const override { return rasterNotifications; }
    const bool rasterNotifications;
    ParallelGS::GSInterface& gpu;
    GSCpuBackend cpu;
    unsigned packets = 0, registers = 0, draws = 0;
    bool failPacket = false;
    int packetRounding = FE_TONEAREST;
#if defined(_M_X64) || defined(__SSE__)
    unsigned packetFpcr = 0;
#endif
    void submitGsPacket(const uint8_t* data, uint32_t size) override {
        Util::register_thread_index(0);
        if (failPacket) throw std::runtime_error("injected packet failure");
        packetRounding = std::fegetround();
#if defined(_M_X64) || defined(__SSE__)
        packetFpcr = _mm_getcsr();
#endif
        ++packets;
        gpu.gif_transfer(0, data, size);
    }
    void writeGsRegister(uint8_t address, uint64_t value) override {
        Util::register_thread_index(0);
        ++registers;
        gpu.write_register(static_cast<ParallelGS::RegisterAddr>(address), value);
    }
    void Initialize(uint8_t* vram, uint32_t size) override { cpu.Initialize(vram, size); }
    void Reset() override { cpu.Reset(); }
    void Submit(const GSPrimitiveBatch& batch) override { ++draws; cpu.Submit(batch); }
    void LoadClut(const GSTex0Reg& tex0, const GSTexClutReg& clut) override { cpu.LoadClut(tex0, clut); }
    void BeginTransfer(const GSTransferCommand& command) override { cpu.BeginTransfer(command); }
    void UploadImage(const uint8_t* data, uint32_t size) override { cpu.UploadImage(data, size); }
    void Flush() override { cpu.Flush(); gpu.flush(); }
    void TextureFlush() override { cpu.TextureFlush(); }
    void Sync(GSSyncReason reason) override { cpu.Sync(reason); gpu.flush(); }
    PresentationFrame Present(const GSPresentationRequest& request) override { return cpu.Present(request); }
    bool ClearFramebuffer(const GSContext& context, uint32_t rgba) override { return cpu.ClearFramebuffer(context, rgba); }
    uint32_t ConsumeLocalToHostBytes(uint8_t* dst, uint32_t size) override { return cpu.ConsumeLocalToHostBytes(dst, size); }
    uint32_t ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const override {
        return cpu.ReadVram(psm, base, bw, x, y);
    }
    void WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value) override {
        cpu.WriteVram(psm, base, bw, x, y, value);
    }
    void SnapshotVram(std::vector<uint8_t>& out) const override { cpu.SnapshotVram(out); }
    GSTransferSnapshot GetTransferSnapshot() const override { return cpu.GetTransferSnapshot(); }
};

static void gsOption(const char* key, const char* value) {
#ifdef _WIN32
    _putenv_s(key, value ? value : "");
#else
    if (value) setenv(key, value, 1);
    else unsetenv(key);
#endif
}

static void enhancedSettings() {
    for (const auto* key : {"PS2N_GS_SHARPEN", "PS2N_GS_AO", "PS2N_GS_SMAA", "PS2N_GS_TEXTURES"})
        gsOption(key, nullptr);
    for (const auto* key : {"PS2N_GS_SHARPEN", "PS2N_GS_AO"}) {
        gsOption(key, "-0");
        require(!GsEnhanced{}.active(), "Zero GS effect enabled");
        for (const auto* valid : {".5", "1.", "5e-1", "1E+0"}) {
            gsOption(key, valid);
            require(GsEnhanced{}.active(), "Incorrect GS effect strength");
        }
        for (const auto* invalid : {" 1", "1 ", "+1", "0,5", "0x1p-1", "1e", "nan", "inf",
                                    "1e999", "1e-999", "-0.1", "1.01", "0.5x"}) {
            gsOption(key, invalid);
            try {
                GsEnhanced effect;
            } catch (const std::runtime_error& e) {
                if (e.what() == std::string("Invalid ") + key) continue;
                throw;
            }
            throw std::runtime_error(std::string("Accepted invalid GS strength ") + invalid);
        }
        gsOption(key, nullptr);
    }
}

static void enhancedScene(const std::filesystem::path& cache) {
    using namespace ParallelGS;
    const auto pack = cache.parent_path() /
        ("ps2n-tex-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    require(std::filesystem::create_directory(pack), "Cannot create HD fixture directory");
    const auto png = pack / "502dd70c79954762-00000cc0.png";
    struct Cleanup {
        std::filesystem::path file;
        ~Cleanup() {
            std::error_code ec;
            std::filesystem::remove(file, ec);
            std::filesystem::remove(file.parent_path(), ec);
        }
    } cleanup{png};
    // 16x16 opaque RGB (255,153,51) for the 8x8 0x80aabbcc PSMCT32 texture.
    static constexpr unsigned char image[] = {
        0x89,0x50,0x4e,0x47,0x0d,0x0a,0x1a,0x0a,0x00,0x00,0x00,0x0d,0x49,
        0x48,0x44,0x52,0x00,0x00,0x00,0x10,0x00,0x00,0x00,0x10,0x08,0x02,
        0x00,0x00,0x00,0x90,0x91,0x68,0x36,0x00,0x00,0x00,0x16,0x49,0x44,
        0x41,0x54,0x78,0x9c,0x63,0xf8,0x3f,0xd3,0x98,0x24,0xc4,0x30,0xaa,
        0x61,0x54,0xc3,0xf0,0xd5,0x00,0x00,0xd0,0x41,0xcb,0x10,0x2a,0x9a,
        0x91,0xf5,0x00,0x00,0x00,0x00,0x49,0x45,0x4e,0x44,0xae,0x42,0x60,
        0x82
    };
    std::ofstream(png, std::ios::binary).write(reinterpret_cast<const char*>(image), sizeof image);
    std::vector<uint8_t> reference;
    auto render = [&](const char* option) {
        GSRegisters regs{};
        Reg64<SMODE1Bits> smode{};
        smode.desc.CMOD = SMODE1Bits::CMOD_NTSC;
        smode.desc.LC = SMODE1Bits::LC_ANALOG;
        regs.smode1 = smode.bits;
        gsOption("PS2N_GS_SSAA", "1");
        const bool hd = option && !std::strcmp(option, "PS2N_GS_TEXTURES");
        if (option) gsOption(option, hd ? pack.string().c_str() : "1");
        auto backend = ps2n_parallel_gs(regs, true, cache);
        gsOption("PS2N_GS_SSAA", nullptr);
        if (option) gsOption(option, nullptr);
        std::vector<uint8_t> vram(4194304);
        for (unsigned x=0; x<8; ++x) for (unsigned y=0; y<8; ++y)
            GSMem::WriteCT32(vram.data(), 256, 1, x, y, 0x80aabbcc);
        backend->Initialize(vram.data(), static_cast<uint32_t>(vram.size()));
        auto& commands = dynamic_cast<GSCommandBackend&>(*backend);
        auto write = [&](RegisterAddr address, auto bits) {
            commands.writeGsRegister(static_cast<uint8_t>(address), Reg64<decltype(bits)>(bits).bits);
        };
        FRAMEBits frame{};
        frame.FBW = 1;
        write(RegisterAddr::FRAME_1, frame);
        ZBUFBits depth{};
        depth.ZBP = 4;
        write(RegisterAddr::ZBUF_1, depth);
        SCISSORBits scissor{};
        scissor.SCAX1 = scissor.SCAY1 = 63;
        write(RegisterAddr::SCISSOR_1, scissor);
        PRMODECONTBits control{};
        control.AC = 1;
        write(RegisterAddr::PRMODECONT, control);
        TESTBits test{};
        test.ZTE = 1;
        test.ZTST = 2;
        write(RegisterAddr::TEST_1, test);
        PRIMBits prim{};
        prim.PRIM = uint32_t(PRIMType::TriangleList);
        write(RegisterAddr::PRIM, prim);
        auto color = [&](unsigned value) {
            RGBAQBits rgba{};
            rgba.R = rgba.G = rgba.B = value;
            rgba.A = 128;
            rgba.Q = 1;
            write(RegisterAddr::RGBAQ, rgba);
        };
        auto vertex = [&](unsigned x, unsigned y, unsigned z) {
            XYZBits p{};
            p.X = x*16; p.Y = y*16; p.Z = z;
            write(RegisterAddr::XYZ2, p);
        };
        color(64);
        vertex(0,0,100000); vertex(128,0,100000); vertex(0,128,100000);
        color(192);
        vertex(4,4,103000); vertex(60,4,103000); vertex(4,39,103000);
        // Untextured HUD sprite without a Z test. Effects must leave it alone.
        test.ZTST = 1;
        write(RegisterAddr::TEST_1, test);
        depth.ZMSK = 1;
        write(RegisterAddr::ZBUF_1, depth);
        prim.PRIM = uint32_t(PRIMType::Sprite);
        write(RegisterAddr::PRIM, prim);
        color(125);
        vertex(16,8,0); vertex(32,24,0);
        TEX0Bits tex{};
        tex.TBP0 = 256; tex.TBW = 1; tex.TW = tex.TH = 3;
        tex.TCC = 1; tex.TFX = 1;
        write(RegisterAddr::TEX0_1, tex);
        prim.TME = prim.FST = 1;
        write(RegisterAddr::PRIM, prim);
        UVBits uv{};
        write(RegisterAddr::UV, uv);
        vertex(40,40,0);
        uv.U = uv.V = 8*16;
        write(RegisterAddr::UV, uv);
        vertex(48,48,0);
        GSPresentationRequest request{};
        request.pmode = 1 | (1ull << 5) | (255ull << 8);
        request.dispfb1 = 1ull << 9;
        request.display1 = 636ull | (25ull << 12) | (3ull << 23) | (255ull << 32) | (63ull << 44);
        backend->Flush();
        auto result = backend->Present(request);
        require(!result.pixels.empty(), "Enhanced scene was not scanned out");
        std::vector<uint8_t> snapshot;
        backend->SnapshotVram(snapshot);
        if (!option) reference = snapshot;
        require(snapshot.size() == 4194304 && snapshot == reference, "Enhanced effect wrote back to GS memory");
        return result.pixels;
    };
    auto original = render(nullptr);
    for (auto option : {"PS2N_GS_SHARPEN", "PS2N_GS_SMAA", "PS2N_GS_AO", "PS2N_GS_TEXTURES"}) {
        auto output = render(option);
        require(output.size() == original.size(), "Enhanced effect resized scanout");
        unsigned changed = 0, hud = 0;
        for (size_t i=0; i<output.size(); i+=4) {
            if (original[i] == 125) {
                require(!std::memcmp(&output[i], &original[i], 4), "Enhanced effect contaminated HUD");
                ++hud;
            }
            changed += original[i] != output[i];
            if (!std::strcmp(option, "PS2N_GS_TEXTURES") && original[i] != output[i])
                require(original[i] == 0xcc && output[i] == 255 && output[i+1] == 153 && output[i+2] == 51,
                        "HD texture changed unrelated pixels");
        }
        std::cout << option << " changed=" << changed << " HUD=" << hud << std::endl;
        require(hud == 256 && changed > 0, "Missing scene effect or HUD fixture");
        if (!std::strcmp(option, "PS2N_GS_TEXTURES")) require(changed == 64, "HD sprite coverage mismatch");
    }
}

// The registered GSHW savestate component restores VRAM, registers, the CLUT, a half-read FIFO and an unfinished
// image upload over a reset device that has drawn, uploaded and loaded another palette since.
static void savestateRoundTrip(const std::filesystem::path& cache) {
    using namespace ParallelGS;
    constexpr uint32_t vramSize = 4 * 1024 * 1024, palette = 0x100, otherPalette = 0x120, texture = 0x140,
        uploadBlock = 0x180, paletteColor = 0x80224466u, otherColor = 0x80ffffffu;
    GSRegisters registers{};
    auto backend = ps2n_parallel_gs(registers, false, cache);
    std::vector<uint8_t> vram(vramSize);
    GSMem::WriteCT32(vram.data(), palette, 1, 1, 0, paletteColor);
    GSMem::WriteCT32(vram.data(), otherPalette, 1, 1, 0, otherColor);
    for (unsigned y = 0; y < 8; ++y)
        for (unsigned x = 0; x < 8; ++x) GSMem::WriteP8(vram.data(), texture, 2, x, y, 1);
    backend->Initialize(vram.data(), vramSize);
    auto& commands = dynamic_cast<GSCommandBackend&>(*backend);
    auto write = [&](RegisterAddr address, auto bits) {
        commands.writeGsRegister(static_cast<uint8_t>(address), Reg64<decltype(bits)>(bits).bits);
    };
    auto setup = [&](uint32_t cbp) {
        FRAMEBits frame{};
        frame.FBW = 1;
        frame.PSM = PSMCT32;
        write(RegisterAddr::FRAME_1, frame);
        ZBUFBits depth{};
        depth.ZMSK = 1;
        write(RegisterAddr::ZBUF_1, depth);
        SCISSORBits scissor{};
        scissor.SCAX1 = scissor.SCAY1 = 63;
        write(RegisterAddr::SCISSOR_1, scissor);
        write(RegisterAddr::XYOFFSET_1, XYOFFSETBits{});
        TESTBits test{};
        test.ZTE = 1;
        test.ZTST = 1;
        write(RegisterAddr::TEST_1, test);
        PRMODECONTBits control{};
        control.AC = 1;
        write(RegisterAddr::PRMODECONT, control);
        TEX0Bits tex{};
        tex.TBP0 = texture;
        tex.TBW = 2;
        tex.PSM = PSMT8;
        tex.TW = tex.TH = 3;
        tex.TCC = 1;
        tex.TFX = 1; // DECAL
        tex.CBP = cbp;
        tex.CPSM = PSMCT32;
        tex.CLD = TEX0Bits::CLD_LOAD;
        write(RegisterAddr::TEX0_1, tex);
        write(RegisterAddr::TEX1_1, TEX1Bits{});
        PRIMBits prim{};
        prim.PRIM = static_cast<uint32_t>(PRIMType::Sprite);
        prim.TME = prim.FST = 1;
        write(RegisterAddr::PRIM, prim);
        RGBAQBits color{};
        color.Q = 1.0f;
        write(RegisterAddr::RGBAQ, color);
    };
    auto sprite = [&](unsigned x, unsigned y) {
        UVBits uv{};
        write(RegisterAddr::UV, uv);
        XYZBits position{};
        position.X = x * 16; position.Y = y * 16;
        write(RegisterAddr::XYZ2, position);
        uv.U = uv.V = 8 * 16;
        write(RegisterAddr::UV, uv);
        position.X = (x + 8) * 16; position.Y = (y + 8) * 16;
        write(RegisterAddr::XYZ2, position);
    };
    // The frontend's order: registers reach the device, then TRXDIR starts the decoded transfer.
    auto transfer = [&](uint32_t dbp, uint32_t width, uint32_t height, uint32_t direction) {
        commands.writeGsRegister(GS_REG_BITBLTBUF, (1ull << 16) | (uint64_t(dbp) << 32) | (1ull << 48));
        commands.writeGsRegister(GS_REG_TRXPOS, 0);
        commands.writeGsRegister(GS_REG_TRXREG, width | (uint64_t(height) << 32));
        commands.writeGsRegister(GS_REG_TRXDIR, direction);
        GSTransferCommand command{};
        command.bitbltbuf.sbw = command.bitbltbuf.dbw = 1;
        command.bitbltbuf.dbp = dbp;
        command.trxreg.rrw = static_cast<uint16_t>(width);
        command.trxreg.rrh = static_cast<uint16_t>(height);
        command.direction = direction;
        backend->BeginTransfer(command);
    };
    auto hwreg = [&](uint64_t word) {
        commands.writeGsRegister(GS_REG_HWREG, word);
        backend->UploadImage(reinterpret_cast<const uint8_t*>(&word), sizeof word);
    };
    const auto& components = ps2x::state::hostComponents();
    const auto component = std::find_if(components.begin(), components.end(),
        [](const auto& c) { return c.tag == ps2x::state::tag("GSHW"); });
    require(component != components.end(), "paraLLEl-GS did not register its savestate component");
    auto save = [&] { ps2x::state::Writer out; component->save(out); return out.data(); };
    auto load = [&](const std::vector<uint8_t>& state) {
        ps2x::state::Reader in(state.data(), state.size());
        component->load(in);
        require(in.atEnd(), "paraLLEl-GS savestate was not read completely");
    };

    setup(palette);
    sprite(0, 0);
    transfer(0, 4, 1, 1); // FIFO readback of four drawn pixels, half consumed
    uint32_t fifo[4]{};
    require(backend->ConsumeLocalToHostBytes(reinterpret_cast<uint8_t*>(fifo), 8) == 8 &&
            fifo[0] == paletteColor && fifo[1] == paletteColor, "CLUT sprite readback failed");
    std::vector<uint8_t> readbackVram;
    backend->SnapshotVram(readbackVram);
    const auto readbackState = save();
    const uint32_t upload[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    transfer(uploadBlock, 4, 2, 0); // 32 bytes, three of four words sent
    for (unsigned word = 0; word < 3; ++word) hwreg(upload[2 * word] | (uint64_t(upload[2 * word + 1]) << 32));
    const auto uploadState = save();

    backend->Reset();
    setup(otherPalette);
    sprite(16, 0);
    require(backend->ReadVram(0, 0, 1, 16, 0) == otherColor, "replacement session did not reload its CLUT");
    transfer(uploadBlock, 4, 2, 0);
    for (unsigned word = 0; word < 4; ++word) hwreg(~0ull);
    transfer(0, 8, 8, 1);

    load(readbackState);
    std::vector<uint8_t> restored;
    backend->SnapshotVram(restored);
    require(restored == readbackVram, "savestate did not restore the 4 MiB VRAM");
    require(backend->GetTransferSnapshot().localToHostPendingBytes == 8 &&
            backend->ConsumeLocalToHostBytes(reinterpret_cast<uint8_t*>(fifo + 2), 16) == 8 &&
            fifo[2] == paletteColor && fifo[3] == paletteColor, "savestate lost the pending FIFO readback");
    load(uploadState);
    require(save() == uploadState, "savestate changed on an immediate save after load");
    hwreg(upload[6] | (uint64_t(upload[7]) << 32));
    for (unsigned i = 0; i < 8; ++i)
        require(backend->ReadVram(0, uploadBlock, 1, i % 4, i / 4) == upload[i], "savestate lost the unfinished upload");
    sprite(0, 8); // restored PRIM/TEX0/frame state and CLUT, no register writes besides UV/XYZ
    for (unsigned y = 8; y < 16; ++y)
        for (unsigned x = 0; x < 8; ++x)
            require(backend->ReadVram(0, 0, 1, x, y) == paletteColor, "savestate lost registers or the CLUT");
    // A readback across two pages, just drawn and not submitted yet, agrees with the whole VRAM.
    setup(palette);
    sprite(0, 28);
    commands.writeGsRegister(GS_REG_BITBLTBUF, 1ull << 16);
    commands.writeGsRegister(GS_REG_TRXPOS, 26ull << 16);
    commands.writeGsRegister(GS_REG_TRXREG, 16 | (12ull << 32));
    commands.writeGsRegister(GS_REG_TRXDIR, 1);
    GSTransferCommand crossing{};
    crossing.bitbltbuf.sbw = 1;
    crossing.trxpos.ssay = 26;
    crossing.trxreg.rrw = 16;
    crossing.trxreg.rrh = 12;
    crossing.direction = 1;
    backend->BeginTransfer(crossing);
    std::vector<uint32_t> across(16 * 12);
    require(backend->ConsumeLocalToHostBytes(reinterpret_cast<uint8_t*>(across.data()), 16 * 12 * 4) == 16 * 12 * 4,
            "readback across pages is short");
    for (unsigned y = 0; y < 12; ++y)
        for (unsigned x = 0; x < 16; ++x)
            require(across[y * 16 + x] == backend->ReadVram(0, 0, 1, x, 26 + y), "readback across pages is stale");
    require(across[2 * 16] == paletteColor && across[9 * 16 + 7] == paletteColor, "readback missed the unsubmitted draw");
    std::cout << "PASS paraLLEl-GS savestate: VRAM, registers, CLUT, FIFO and unfinished upload" << std::endl;
}

static void frontendCommands(Vulkan::Device& device) {
    ParallelGS::GSInterface gpu;
    require(gpu.init(&device, {}), "command boundary GPU initialization failed");
    constexpr unsigned vramSize = 4 * 1024 * 1024;
    std::memset(gpu.map_vram_write(0, vramSize), 0, vramSize);
    gpu.end_vram_write(0, vramSize);
    std::vector<uint8_t> reference(vramSize);
    {
        // Pull the diagnostic archive member too: it embeds the same SDK CPU backend.
        GSRegisters registers{};
        auto recorder = ps2n_pcsx2_gs_dump(registers, "unused.gs", ~uint64_t(0), 1);
        recorder->Initialize(reference.data(), vramSize);
        recorder->Reset();
    }
    GS frontend;
    frontend.init(reference.data(), vramSize);
    auto owned = std::make_unique<ComparedDevice>(gpu);
    auto& backend = *owned;
    frontend.setRasterBackend(std::move(owned));
    // One PACKED A+D tag, including original Q and both vertex kicks.
    const uint64_t commands[][2] = {
        {uint64_t(1) << 16, GS_REG_FRAME_1},
        {uint64_t(1) << 32, GS_REG_ZBUF_1},
        {(uint64_t(63) << 16) | (uint64_t(63) << 48), GS_REG_SCISSOR_1},
        {0, GS_REG_XYOFFSET_1},
        {(1u << 16) | (1u << 17), GS_REG_TEST_1},
        {1, GS_REG_PRMODECONT},
        {GS_PRIM_SPRITE, GS_REG_PRIM},
        {0x3f80000080563412ull, GS_REG_RGBAQ},
        {uint64_t(4 * 16) | (uint64_t(6 * 16) << 16), GS_REG_XYZ2},
        {uint64_t(20 * 16) | (uint64_t(18 * 16) << 16), GS_REG_XYZ2},
    };
    std::vector<uint64_t> packet = {10ull | (1ull << 15) | (1ull << 60), 0xe};
    for (const auto& command : commands) packet.insert(packet.end(), command, command + 2);
    const auto* bytes = reinterpret_cast<const uint8_t*>(packet.data());
    const auto size = static_cast<uint32_t>(packet.size() * sizeof(uint64_t));
    for (bool packed : {false, true}) {
        const auto before = backend.packets;
        const int rounding = std::fegetround();
#if defined(_M_X64) || defined(__SSE__)
        const unsigned fpcr = _mm_getcsr();
#endif
        std::fesetround(FE_TOWARDZERO); // XGKICK originates inside the VU floating-point environment.
#if defined(_M_X64) || defined(__SSE__)
        _mm_setcsr(_mm_getcsr() | 0x8040u); // FTZ/DAZ as used by microVU
        const unsigned expectedFpcr = _mm_getcsr() & 0xffc0u;
#endif
        if (packed) require(frontend.processNativePackedGIFPacket(bytes, size), "valid packed packet rejected");
        else frontend.processGIFPacket(bytes, size);
        std::fesetround(rounding);
#if defined(_M_X64) || defined(__SSE__)
        _mm_setcsr(fpcr);
#endif
        const auto originalPacket = packet;
        std::fill(packet.begin(), packet.end(), 0); // queued packets must own their bytes
        frontend.refreshDisplaySnapshot();
        require(backend.packetRounding == FE_TOWARDZERO, "GS queue lost caller rounding mode");
#if defined(_M_X64) || defined(__SSE__)
        require((backend.packetFpcr & 0xffc0u) == expectedFpcr, "GS queue lost caller SIMD FP control");
#endif
        std::copy(originalPacket.begin(), originalPacket.end(), packet.begin());
        require(backend.packets == before + 1 && backend.registers == 0,
                "raw packet was lost or decoded register commands were duplicated");
        backend.cpu.Sync(GSSyncReason::DebugReadback);
        gpu.flush();
        require(std::memcmp(gpu.map_vram_read(0, vramSize), reference.data(), vramSize) == 0,
                "original GIF GPU rendering differs from SDK CPU VRAM");
    }
    require(backend.draws == 2, "CPU mirror lost vertex kicks");
    require(!frontend.processNativePackedGIFPacket(bytes, size - 16), "truncated packet accepted");
    require(backend.packets == 2, "rejected packed packet reached GPU");
    {
        std::vector<uint8_t> failedVram(vramSize);
        GS failed;
        failed.init(failedVram.data(), vramSize);
        auto device = std::make_unique<ComparedDevice>(gpu);
        auto* failing = device.get();
        failing->failPacket = true;
        failed.setRasterBackend(std::move(device));
        bool caught = false;
        try { failed.processGIFPacket(bytes, size); failed.refreshDisplaySnapshot(); }
        catch (const std::runtime_error&) { caught = true; }
        require(caught && !failing->mirroringGsPacket(), "queued packet failure lost its error or mirror cleanup");
    }
    // Direct HLE register writes must still reach the device after both paths.
    frontend.writeRegister(GS_REG_RGBAQ, 0x3f800000ff112233ull);
    frontend.refreshDisplaySnapshot();
    require(backend.registers == 1, "direct register command was suppressed");
    // A native device consumes every original packet without a decoded raster batch.
    auto nativeDevice = std::make_unique<ComparedDevice>(gpu, false);
    auto& native = *nativeDevice;
    frontend.setRasterBackend(std::move(nativeDevice));
    frontend.clearDebugHistory();
    frontend.setDebugHistoryPaused(false);
    for (bool packed : {false, true}) {
        if (packed) require(frontend.processNativePackedGIFPacket(bytes, size), "native packet rejected");
        else frontend.processGIFPacket(bytes, size);
    }
    frontend.refreshDisplaySnapshot();
    gpu.flush();
    require(native.packets == 2 && native.draws == 0, "native device received a redundant raster batch or lost packets");
    require(std::memcmp(gpu.map_vram_read(0, vramSize), reference.data(), vramSize) == 0,
            "native-only packets changed rendered VRAM");
    unsigned drawEvents = 0;
    for (const auto& event : frontend.getDebugHistory())
        if (event.kind == GSDebugEventKind::Draw) {
            ++drawEvents;
            require(event.vertexCount == 2 && event.xMin == 4 && event.xMax == 20,
                    "native-only frontend lost vertex history");
        }
    require(drawEvents == 2, "native-only frontend lost draw events");
    frontend.writeRegister(GS_REG_FRAME_2, 0x20ull | (10ull << 16));
    frontend.writeRegister(GS_REG_TEX0_2, 0x100ull | (10ull << 14) | (10ull << 26) | (9ull << 30));
    frontend.writeRegister(GS_REG_ALPHA_2, 0x64ull | (0x60ull << 32));
    frontend.writeRegister(GS_REG_PRIM, GS_PRIM_SPRITE | (1u << 4) | (1u << 6) | (1u << 8) | (1u << 9));
    frontend.writeRegister(GS_REG_XYZ2, 0);
    frontend.writeRegister(GS_REG_XYZ2, (640ull << 4) | (448ull << 20));
    auto source = frontend.getDebugSnapshot();
    require(source.hasPreferredDisplaySource && source.preferredDisplayDestFbp == 0x20 &&
            source.preferredDisplaySourceFrame.fbp == 0x100, "native-only draw lost preferred display source");
    frontend.writeRegister(GS_REG_PRIM, GS_PRIM_POINT | (1u << 9));
    frontend.writeRegister(GS_REG_XYZ2, 0);
    require(!frontend.getDebugSnapshot().hasPreferredDisplaySource, "native-only draw retained invalid display source");
    auto mirrorDevice = std::make_unique<ComparedDevice>(gpu);
    auto& mirror = *mirrorDevice;
    frontend.setRasterBackend(std::move(mirrorDevice));
    frontend.processGIFPacket(bytes, size);
    frontend.refreshDisplaySnapshot();
    require(mirror.draws == 1, "backend replacement did not restore raster notifications");
    unsigned fidelityWidth = 0, fidelityHeight = 0;
    // A corrupt cache must be replaced, not trusted; each backend saves its pipelines on shutdown.
    const auto pipelineCache = std::filesystem::temp_directory_path() / "ps2n-parallel-gs-test-pipelines.bin";
    std::ofstream(pipelineCache, std::ios::binary) << "not a pipeline cache, long enough to pass the size check";
    const auto corruptSize = std::filesystem::file_size(pipelineCache);
    for (bool enhanced : {false, true}) {
#ifdef _WIN32
        struct HiddenParent {
            HWND hwnd = nullptr;
            ~HiddenParent() { if (hwnd) DestroyWindow(hwnd); }
        } window;
        if (const auto* direct = std::getenv("PS2N_GS_DIRECT"); direct && !std::strcmp(direct, "1")) {
            window.hwnd = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 640, 480, nullptr,
                                          nullptr, GetModuleHandleW(nullptr), nullptr);
            require(window.hwnd != nullptr, "Hidden test window unavailable");
        }
#endif
        const auto capture = std::filesystem::temp_directory_path() /
            (std::filesystem::path(u8"ps2n-\u6355\u83b7-\u00e1-").native() +
             std::filesystem::path(std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".gs").native());
        auto trigger = capture; trigger += ".trigger";
        auto partial = capture; partial += ".partial";
        struct CaptureCleanup {
            std::filesystem::path output, trigger, partial;
            ~CaptureCleanup() {
                std::error_code error;
                for (const auto& p : {output, trigger, partial}) std::filesystem::remove(p, error);
            }
        } cleanup{capture, trigger, partial};
        std::ofstream(trigger) << "capture";
        PS2Memory memory;
        require(memory.initialize(), "production DMA RAM initialization");
        auto& registers = memory.gs();
        ParallelGS::Reg64<ParallelGS::SMODE1Bits> smode{};
        smode.desc.CMOD = ParallelGS::SMODE1Bits::CMOD_NTSC;
        smode.desc.LC = ParallelGS::SMODE1Bits::LC_ANALOG;
        registers.smode1 = smode.bits;
        registers.pmode = 1 | (1ull << 5) | (255ull << 8);
        registers.dispfb1 = 1ull << 9; // CT32, FBW=1.
        registers.display1 = 636ull | (25ull << 12) | (3ull << 23) | (255ull << 32) | (63ull << 44);
        GS host;
        host.init(memory.getGSVRAM(), vramSize, &registers);
        memory.transferState()->gs = &host;
        captureEnvironment(capture);
        auto production = ps2n_parallel_gs(registers, enhanced, pipelineCache);
        captureEnvironment("");
        auto* scanoutBackend = production.get();
        host.setRasterBackend(std::move(production));
        host.processGIFPacket(bytes, size);
        host.refreshDisplaySnapshot();
        uint32_t mappedSize = 0;
        const auto* mapped = host.lockDisplaySnapshot(mappedSize);
        const bool equal = mappedSize == vramSize && !std::memcmp(mapped, reference.data(), vramSize);
        host.unlockDisplaySnapshot();
        require(equal, "production adapter lost or duplicated original rendering");
        uint32_t width = 0, height = 0;
        std::vector<uint8_t> pixels;
        for (unsigned frame = 0; frame < 6; ++frame) {
            if (frame == 1 && enhanced) scanoutBackend->WriteVram(0, 0, 1, 63, 63, 0);
            if (frame > 0 && frame < 3) host.processGIFPacket(bytes, size);
            registers.vsyncTick = frame;
            GSPresentationRequest request{};
            request.pmode = registers.pmode;
            request.dispfb1 = registers.dispfb1;
            request.display1 = registers.display1;
            request.vsyncTick = frame;
            host.latchHostPresentationFrame();
            const auto expected = scanoutBackend->Present(request);
            require(host.copyLatchedHostPresentationFrame(pixels, width, height), "production scanout missing");
            require(pixels.size() == size_t(width) * height * 4, "scanout byte count mismatch");
            require(width == expected.width && height == expected.height && pixels == expected.pixels,
                    "window upload changed GPU scanout rows");
#ifdef _WIN32
            if (window.hwnd) {
                const unsigned w = frame < 3 ? 640 : 512;
                require(host.latchHostPresentationFrame(window.hwnd, w, 480), "GS window missed direct scanout");
                std::vector<uint8_t> readback;
                uint32_t rw = 0, rh = 0;
                require(!host.copyLatchedHostPresentationFrame(readback, rw, rh),
                        "Direct scanout leaked stale host pixels");
                _putenv_s("PS2N_GS_COMPARE", "1");
                const bool direct = host.latchHostPresentationFrame(window.hwnd, w, 480);
                _putenv_s("PS2N_GS_COMPARE", "");
                require(direct && host.copyLatchedHostPresentationFrame(readback, rw, rh) &&
                        rw == width && rh == height && readback == pixels,
                        "Direct scanout changed capture pixels");
            }
#endif
            size_t lit = 0;
            for (size_t i = 0; i < pixels.size(); i += 4) {
                require(pixels[i + 3] == 255, "GS framebuffer alpha leaked into window transparency");
                lit += pixels[i] == 0x12 && pixels[i + 1] == 0x34 && pixels[i + 2] == 0x56;
            }
            require(lit > 0, "real scanout lost the sprite");
            if (frame == 5) {
                // The old latch becomes writable only after publishing its replacement. Exercise
                // both the async wrapper and the synchronous path, including stale trailing pixels.
                host.latchHostPresentationFrame();
                auto& commands = dynamic_cast<GSCommandBackend&>(*scanoutBackend);
                std::vector<uint8_t> spare(pixels.size() + 64, 0xa5);
                const auto* allocation = spare.data();
                commands.recycleHostPixels(spare);
                require(spare == pixels, "previous scanout was not returned after publication");
                std::fill(spare.begin(), spare.end(), 0);
                const auto reused = scanoutBackend->Present(request);
                require(reused.pixels.data() == allocation && reused.pixels == pixels,
                        "readback failed to reuse, resize or overwrite retired pixels");
                std::vector<uint8_t> current;
                require(host.copyLatchedHostPresentationFrame(current, width, height) && current == pixels,
                        "recycling modified the current scanout");
            }
        }
        if (enhanced) {
            require(!std::filesystem::exists(capture) && std::filesystem::exists(partial),
                    "incomplete direct-memory capture was published as a replay");
        } else {
            require(std::filesystem::exists(capture) && !std::filesystem::exists(partial),
                    "bounded GPU command capture was not published");
            ParallelGS::GSInterface replay;
            require(replay.init(&device, {}), "replay GPU initialization failed");
            ParallelGS::GSDumpParser parser;
#ifdef _WIN32
            auto* input = _wfopen(capture.c_str(), L"rb");
#else
            auto* input = std::fopen(capture.c_str(), "rb");
#endif
            require(parser.open_file(input, vramSize, &replay), "captured GPU state was rejected");
            for (unsigned pass = 0; pass < 2; ++pass) {
                unsigned frames = 0;
                while (parser.iterate_until_vsync()) {
                    require(bool(parser.consume_vsync_result().image), "captured scanout was missing");
                    ++frames;
                }
                require(frames == 2, "capture did not contain exactly two replayable frames");
                require(!std::memcmp(replay.map_vram_read(0, vramSize), reference.data(), vramSize),
                        "replayed GPU commands changed the complete 4 MiB VRAM");
                require(parser.restart(), "capture could not restore its initial state");
            }
        }
        if (!enhanced) { fidelityWidth = width; fidelityHeight = height; }
        else require(width == 2 * fidelityWidth && height == 2 * fidelityHeight,
                     "Enhanced did not use high resolution scanout");
        // FIFO reads pack actual GPU VRAM with the existing SDK helper.
        host.writeRegister(GS_REG_BITBLTBUF, 1ull << 16);
        host.writeRegister(GS_REG_TRXPOS, 4ull | (6ull << 16));
        host.writeRegister(GS_REG_TRXREG, 4ull | (1ull << 32));
        host.writeRegister(GS_REG_TRXDIR, 1);
        uint32_t fifo[4]{};
        require(host.consumeLocalToHostBytes(reinterpret_cast<uint8_t*>(fifo), sizeof fifo) == sizeof fifo,
                "GPU FIFO byte count mismatch");
        for (auto pixel : fifo) require(pixel == 0x80563412, "GPU FIFO lost VRAM coherence");
        host.writeRegister(GS_REG_TRXDIR, 1);
        std::memset(memory.getRDRAM() + 0x4000, 0xff, sizeof fifo);
        memory.writeIORegister(0x10003c00u, 1u << 23);
        memory.writeIORegister(0x10009010u, 0x4000);
        memory.writeIORegister(0x10009020u, 1);
        memory.writeIORegister(0x10009000u, 0x100);
        require(std::memcmp(memory.getRDRAM() + 0x4000, fifo, sizeof fifo) == 0 &&
                !(memory.readIORegister(0x10009000u) & 0x100u),
                "VIF1 DMA did not receive actual GPU pixels");
        memory.writeIORegister(0x10003c00u, 0);
        const uint32_t upload[4] = {0x12345678, 0x87654321, 0xaabbccdd, 0x11223344};
        host.uploadImageNative((0x100ull << 32) | (1ull << 48), 0,
                              4ull | (1ull << 32), 0,
                              reinterpret_cast<const uint8_t*>(upload), sizeof upload);
        for (unsigned x = 0; x < 4; ++x)
            require(host.ReadVram(0, 0x100, 1, x, 0) == upload[x], "native upload differs from GPU VRAM");
        host.writeRegister(GS_REG_BITBLTBUF, (0x200ull << 32) | (1ull << 48));
        host.writeRegister(GS_REG_TRXPOS, 0);
        host.writeRegister(GS_REG_TRXREG, 4ull | (1ull << 32));
        host.writeRegister(GS_REG_TRXDIR, 0);
        host.writeRegister(GS_REG_HWREG, 0x8765432112345678ull);
        host.writeRegister(GS_REG_HWREG, 0x11223344aabbccddull);
        for (unsigned x = 0; x < 4; ++x)
            require(host.ReadVram(0, 0x200, 1, x, 0) == upload[x], "direct HWREG duplicated its image data");
        host.writeRegister(GS_REG_BITBLTBUF, 0x100ull | (1ull << 16) | (0x300ull << 32) | (1ull << 48));
        host.writeRegister(GS_REG_TRXDIR, 2);
        for (unsigned x = 0; x < 4; ++x)
            require(host.ReadVram(0, 0x300, 1, x, 0) == upload[x], "local transfer lost coherence");
        host.writeRegister(GS_REG_SIGNAL, 0xffffffff12345678ull);
        host.writeRegister(GS_REG_FINISH, 0);
        require((registers.csr.load() & 3) == 3 && uint32_t(registers.siglblid) == 0x12345678,
                "frontend CSR/SIGNAL/FINISH ownership changed");
        host.reset();
        require(host.ReadVram(0, 0x300, 1, 3, 0) == upload[3], "GS reset lost local memory");
        uint32_t threadedPixel = 0;
        std::thread reader([&] { threadedPixel = host.ReadVram(0, 0x300, 1, 3, 0); });
        reader.join();
        require(threadedPixel == upload[3], "serialized Vulkan access from another host thread failed");
        if (!enhanced) {
            std::vector<uint32_t> fields(64 * 32);
            for (unsigned y = 0; y < 32; ++y)
                std::fill_n(fields.data() + y * 64, 64, y & 1 ? 0xffc0b0a0u : 0xff102030u);
            host.uploadImageNative(1ull << 48, 0, 64ull | (32ull << 32), 0,
                reinterpret_cast<const uint8_t*>(fields.data()), static_cast<uint32_t>(fields.size() * 4));
            host.refreshDisplaySnapshot();
            GSPresentationRequest latched{};
            latched.pmode = registers.pmode;
            latched.dispfb1 = registers.dispfb1;
            latched.display1 = registers.display1;
            latched.smode2 = 1;
            latched.vsyncTick = 6;
            registers.csr.fetch_and(~0x2000ull);
            const auto field = scanoutBackend->Present(latched);
            registers.csr.fetch_or(0x2000ull); // guest advanced after this presentation request
            const auto later = scanoutBackend->Present(latched);
            require(field && later && field.pixels == later.pixels,
                    "latched scanout used a later CSR field instead of its vblank");
            // Half-height fields of one static image, including dropped host presentations.
            for (unsigned phase = 0; phase < 2; ++phase) {
                for (unsigned y = 0; y < 32; ++y) {
                    const unsigned c = (2 * y + phase) * 3;
                    std::fill_n(fields.data() + y * 64, 64, 0xff000000u | c * 0x010101u);
                }
                host.uploadImageNative(uint64_t(phase * 32) << 32 | (1ull << 48), 0,
                    64ull | (32ull << 32), 0, reinterpret_cast<const uint8_t*>(fields.data()),
                    static_cast<uint32_t>(fields.size() * 4));
            }
            host.refreshDisplaySnapshot();
            latched.smode2 = 3;
            std::array<std::vector<uint8_t>, 2> referenceFields;
            for (unsigned i = 0; i < 8; ++i) {
                latched.vsyncTick = i;
                latched.dispfb1 = (1ull << 9) | (i & 1);
                const auto frame = scanoutBackend->Present(latched);
                require(bool(frame), "interlaced field scanout missing");
                if (i >= 6) referenceFields[i & 1] = frame.pixels;
            }
            for (uint64_t tick : {9ull, 11ull, 12ull, 14ull, 15ull, 16ull}) {
                latched.vsyncTick = tick;
                latched.dispfb1 = (1ull << 9) | (tick & 1);
                require(scanoutBackend->Present(latched).pixels == referenceFields[tick & 1],
                        "Dropped interlaced presentations shifted a static image");
            }
            const auto ntsc = scanoutBackend->Present(latched);
            smode.desc.CMOD = ParallelGS::SMODE1Bits::CMOD_PAL;
            registers.smode1 = smode.bits;
            const auto pal = scanoutBackend->Present(latched);
            require(pal && pal.height != ntsc.height, "Interlaced mode-change control did not resize");
            smode.desc.CMOD = ParallelGS::SMODE1Bits::CMOD_NTSC;
            registers.smode1 = smode.bits;
            for (uint64_t tick = 17; tick < 21; ++tick) {
                latched.vsyncTick = tick;
                latched.dispfb1 = (1ull << 9) | (tick & 1);
                const auto restored = scanoutBackend->Present(latched);
                if (tick == 20)
                    require(restored.pixels == referenceFields[0], "Video mode change retained incompatible field history");
            }
        }
        std::cout << "PASS production host scanout " << width << 'x' << height
                  << ", VRAM, FIFO, recycled contexts, enhanced=" << enhanced << std::endl;
    }
    require(std::filesystem::file_size(pipelineCache) > corruptSize, "paraLLEl-GS pipeline cache was not saved");
    enhancedScene(pipelineCache);
    savestateRoundTrip(pipelineCache);
    std::filesystem::remove(pipelineCache);
    device.wait_idle();
    std::cout << "PASS original GIF/packed command boundary, full CPU/GPU VRAM, rejection and queued errors" << std::endl;
}

static void drawAndRead(Vulkan::Device& device, ParallelGS::SuperSampling sampling) {
    using namespace ParallelGS;
    GSInterface gs;
    GSOptions options{};
    options.super_sampling = sampling;
    require(gs.init(&device, options), "paraLLEl-GS requirements or initialization failed");
    auto* initial = gs.map_vram_write(0, options.vram_size);
    require(initial != nullptr, "VRAM write mapping failed");
    std::memset(initial, 0, options.vram_size);
    gs.end_vram_write(0, options.vram_size);

    FRAMEBits frame{};
    frame.FBW = 1;
    frame.PSM = PSMCT32;
    gs.write_register(RegisterAddr::FRAME_1, frame);
    ZBUFBits depth{};
    depth.ZMSK = 1;
    gs.write_register(RegisterAddr::ZBUF_1, depth);
    SCISSORBits scissor{};
    scissor.SCAX1 = scissor.SCAY1 = 63;
    gs.write_register(RegisterAddr::SCISSOR_1, scissor);
    gs.write_register(RegisterAddr::XYOFFSET_1, XYOFFSETBits{});
    TESTBits test{};
    test.ZTE = 1;
    test.ZTST = 1;
    gs.write_register(RegisterAddr::TEST_1, test);
    PRMODECONTBits control{};
    control.AC = 1;
    gs.write_register(RegisterAddr::PRMODECONT, control);
    PRIMBits prim{};
    prim.PRIM = static_cast<uint32_t>(PRIMType::Sprite);
    gs.write_register(RegisterAddr::PRIM, prim);
    RGBAQBits color{};
    color.R = 0x12; color.G = 0x34; color.B = 0x56; color.A = 0x80; color.Q = 1.0f;
    gs.write_register(RegisterAddr::RGBAQ, color);
    XYZBits position{};
    position.X = 4 * 16; position.Y = 6 * 16;
    gs.write_register(RegisterAddr::XYZ2, position);
    position.X = 20 * 16; position.Y = 18 * 16;
    gs.write_register(RegisterAddr::XYZ2, position);
    gs.flush();

    std::vector<uint8_t> expected(options.vram_size);
    for (unsigned y = 6; y < 18; ++y)
        for (unsigned x = 4; x < 20; ++x)
            GSMem::WriteCT32(expected.data(), 0, 1, x, y, 0x80563412u);
    const void* actual = gs.map_vram_read(0, options.vram_size);
    require(actual && std::memcmp(actual, expected.data(), expected.size()) == 0,
            "GPU sprite/readback differs from the full CPU VRAM reference");
    std::cout << "PASS Vulkan GS sprite + 4 MiB coherent readback, samples=" << static_cast<unsigned>(sampling) << std::endl;
    device.wait_idle();
}

// A GS dump restores the register file without XYOFFSET writes; the restored offset must still apply.
static void restoredOffset(Vulkan::Device& device) {
    using namespace ParallelGS;
    GSInterface gs;
    GSOptions options{};
    require(gs.init(&device, options), "restored offset GPU initialization failed");
    std::memset(gs.map_vram_write(0, options.vram_size), 0, options.vram_size);
    gs.end_vram_write(0, options.vram_size);
    auto& restored = gs.get_register_state().ctx[0].xyoffset.desc;
    restored.OFX = restored.OFY = 1024 * 16;
    gs.clobber_register_state();

    FRAMEBits frame{};
    frame.FBW = 1;
    frame.PSM = PSMCT32;
    gs.write_register(RegisterAddr::FRAME_1, frame);
    ZBUFBits depth{};
    depth.ZMSK = 1;
    gs.write_register(RegisterAddr::ZBUF_1, depth);
    SCISSORBits scissor{};
    scissor.SCAX1 = scissor.SCAY1 = 63;
    gs.write_register(RegisterAddr::SCISSOR_1, scissor);
    TESTBits test{};
    test.ZTE = 1;
    test.ZTST = 1;
    gs.write_register(RegisterAddr::TEST_1, test);
    PRMODECONTBits control{};
    control.AC = 1;
    gs.write_register(RegisterAddr::PRMODECONT, control);
    PRIMBits prim{};
    prim.PRIM = static_cast<uint32_t>(PRIMType::Sprite);
    gs.write_register(RegisterAddr::PRIM, prim);
    RGBAQBits color{};
    color.R = 0x12; color.G = 0x34; color.B = 0x56; color.A = 0x80; color.Q = 1.0f;
    gs.write_register(RegisterAddr::RGBAQ, color);
    XYZBits position{};
    position.X = (1024 + 4) * 16; position.Y = (1024 + 6) * 16;
    gs.write_register(RegisterAddr::XYZ2, position);
    position.X = (1024 + 20) * 16; position.Y = (1024 + 18) * 16;
    gs.write_register(RegisterAddr::XYZ2, position);
    gs.flush();

    std::vector<uint8_t> expected(options.vram_size);
    for (unsigned y = 6; y < 18; ++y)
        for (unsigned x = 4; x < 20; ++x)
            GSMem::WriteCT32(expected.data(), 0, 1, x, y, 0x80563412u);
    const void* actual = gs.map_vram_read(0, options.vram_size);
    require(actual && std::memcmp(actual, expected.data(), expected.size()) == 0,
            "restored XYOFFSET was ignored until the next XYOFFSET write");
    std::cout << "PASS restored XYOFFSET after register state clobber" << std::endl;
    device.wait_idle();
}

// S/Q and T/Q come from the signed interpolants even when Q changes sign between vertices (Killzone's fog
// layers): with T = Q at every vertex, v = 1.0 everywhere and a clamped lookup must return the last row.
static void signedQTexture(Vulkan::Device& device) {
    using namespace ParallelGS;
    GSInterface gs;
    GSOptions options{};
    require(gs.init(&device, options), "signed Q GPU initialization failed");
    constexpr uint32_t textureBlock = 0x100, edge = 0x80112233u, interior = 0x80aabbccu;
    auto* initial = static_cast<uint8_t*>(gs.map_vram_write(0, options.vram_size));
    require(initial != nullptr, "signed Q VRAM write mapping failed");
    std::memset(initial, 0, options.vram_size);
    for (unsigned y = 0; y < 16; ++y)
        for (unsigned x = 0; x < 16; ++x)
            GSMem::WriteCT32(initial, textureBlock, 1, x, y, y == 15 ? edge : interior);
    std::vector<uint8_t> expected(initial, initial + options.vram_size);
    gs.end_vram_write(0, options.vram_size);

    FRAMEBits frame{};
    frame.FBW = 1;
    frame.PSM = PSMCT32;
    gs.write_register(RegisterAddr::FRAME_1, frame);
    ZBUFBits depth{};
    depth.ZMSK = 1;
    gs.write_register(RegisterAddr::ZBUF_1, depth);
    SCISSORBits scissor{};
    scissor.SCAX1 = scissor.SCAY1 = 63;
    gs.write_register(RegisterAddr::SCISSOR_1, scissor);
    gs.write_register(RegisterAddr::XYOFFSET_1, XYOFFSETBits{});
    TESTBits test{};
    test.ZTE = 1;
    test.ZTST = 1;
    gs.write_register(RegisterAddr::TEST_1, test);
    TEX0Bits texture{};
    texture.TBP0 = textureBlock;
    texture.TBW = 1;
    texture.PSM = PSMCT32;
    texture.TW = texture.TH = 4;
    texture.TCC = 1;
    texture.TFX = 1; // DECAL
    gs.write_register(RegisterAddr::TEX0_1, texture);
    gs.write_register(RegisterAddr::TEX1_1, TEX1Bits{});
    CLAMPBits clamp{};
    clamp.WMS = clamp.WMT = CLAMPBits::CLAMP;
    gs.write_register(RegisterAddr::CLAMP_1, clamp);
    PRMODECONTBits control{};
    control.AC = 1;
    gs.write_register(RegisterAddr::PRMODECONT, control);
    PRIMBits prim{};
    prim.PRIM = static_cast<uint32_t>(PRIMType::TriangleList);
    prim.TME = 1;
    gs.write_register(RegisterAddr::PRIM, prim);
    // Q is -1 along the top edge and +1 at y = 128, so it stays negative (and nonzero) inside the scissor.
    const struct { uint32_t x, y; float q; } vertices[] = {{0, 0, -1.0f}, {256, 0, -1.0f}, {0, 128, 1.0f}};
    for (const auto& vertex : vertices) {
        STBits st{};
        st.T = vertex.q;
        gs.write_register(RegisterAddr::ST, st);
        RGBAQBits color{};
        color.A = 0x80;
        color.Q = vertex.q;
        gs.write_register(RegisterAddr::RGBAQ, color);
        XYZBits position{};
        position.X = vertex.x * 16;
        position.Y = vertex.y * 16;
        gs.write_register(RegisterAddr::XYZ2, position);
    }
    gs.flush();

    for (unsigned y = 0; y < 64; ++y)
        for (unsigned x = 0; x < 64; ++x)
            GSMem::WriteCT32(expected.data(), 0, 1, x, y, edge);
    const void* actual = gs.map_vram_read(0, options.vram_size);
    require(actual && std::memcmp(actual, expected.data(), expected.size()) == 0,
            "mixed-sign Q primitive sampled away from v = T/Q = 1.0");
    std::cout << "PASS signed STQ interpolation across a Q sign change" << std::endl;
    device.wait_idle();
}

// A readback fetches only the pages of its rectangle: with every other page overwritten it must read the same.
static void readbackPages() {
    constexpr uint32_t vramSize = 4 * 1024 * 1024;
    uint32_t seed = 0x2468ace1;
    auto random = [&](uint32_t limit) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % limit; };
    std::vector<uint8_t> vram(vramSize), partial(vramSize);
    for (auto& byte : vram) byte = uint8_t(random(256));
    GSCpuBackend full, sampled;
    full.Initialize(vram.data(), vramSize);
    sampled.Initialize(partial.data(), vramSize);
    auto read = [](GSCpuBackend& backend, const GSTransferCommand& command) {
        backend.BeginTransfer(command);
        std::vector<uint8_t> out(backend.GetTransferSnapshot().localToHostPendingBytes);
        if (!out.empty()) backend.ConsumeLocalToHostBytes(out.data(), uint32_t(out.size()));
        return out;
    };
    for (const uint8_t psm : {0x00, 0x01, 0x02, 0x0a, 0x13, 0x14, 0x1b, 0x24, 0x2c, 0x30, 0x31, 0x32, 0x3a})
        for (int i = 0; i < 24; ++i) {
            GSTransferCommand command{};
            command.bitbltbuf.sbp = static_cast<uint16_t>(i % 2 ? random(0x4000) : random(512) * 32);
            command.bitbltbuf.sbw = static_cast<uint8_t>(random(12));
            command.bitbltbuf.spsm = psm;
            command.trxpos.ssax = static_cast<uint16_t>(random(700));
            command.trxpos.ssay = static_cast<uint16_t>(random(500));
            command.trxreg.rrw = static_cast<uint16_t>(8 + random(20) * 8);
            command.trxreg.rrh = static_cast<uint16_t>(1 + random(90));
            command.direction = 1;
            const auto pages = ps2n_gs_page_span(command.bitbltbuf.sbp, command.bitbltbuf.sbw, psm, command.trxpos.ssax,
                command.trxpos.ssay, command.trxreg.rrw, command.trxreg.rrh);
            for (size_t byte = 0; byte < vramSize; ++byte) partial[byte] = uint8_t(~vram[byte]);
            for (uint32_t n = 0; n < pages.count; ++n) {
                const size_t page = size_t((pages.first + n) % ps2n_gs_pages) * ps2n_gs_page_bytes;
                std::memcpy(partial.data() + page, vram.data() + page, ps2n_gs_page_bytes);
            }
            const auto expected = read(full, command);
            require(!expected.empty() && read(sampled, command) == expected, "readback needs pages outside its span");
        }
    const auto sample = ps2n_gs_page_span(0, 10, 0, 0, 0, 32, 32), whole = ps2n_gs_page_span(0, 10, 0, 2040, 0, 32, 32);
    require(sample.first == 0 && sample.count == 1 && whole.count == ps2n_gs_pages && !ps2n_gs_page_span(0, 1, 0, 0, 0, 0, 8).count,
            "readback page span is not tight, or misses a wrapped rectangle");
    std::cout << "PASS readback page spans in 13 formats" << std::endl;
}

int main() try {
    enhancedSettings();
    Util::register_thread_index(0);
    GSMem::InitLookupTables();
    {
        // PATH2 header: A+D x4, then an IMAGE tag whose 4 qwords come in the next packet.
        uint64_t packet[12] = {4ull | (1ull << 60), 0xE};
        packet[10] = 4ull | (2ull << 58);
        const auto* bytes = reinterpret_cast<const uint8_t*>(packet);
        require(ps2n_whole_gif_tags(bytes, 96) == 80 && ps2n_whole_gif_tags(bytes, 80) == 80 &&
                ps2n_gif_loops_in(packet[10], 0) == 0 && ps2n_gif_loops_in(packet[10], 32) == 2 &&
                ps2n_gif_payload_bytes(3ull | (1ull << 58) | (3ull << 60)) == 80,
                "GIF packet framing differs from the frontend parser");
    }
    readbackPages();
    require(Vulkan::Context::init_loader(nullptr), "Vulkan loader unavailable");
    Vulkan::Context context;
    context.set_num_thread_indices(1);
    require(context.init_instance_and_device(nullptr, 0, nullptr, 0,
        Vulkan::CONTEXT_CREATION_ENABLE_PUSH_DESCRIPTOR_BIT |
        Vulkan::CONTEXT_CREATION_ENABLE_DESCRIPTOR_HEAP_BIT |
        Vulkan::CONTEXT_CREATION_ENABLE_DESCRIPTOR_BUFFER_BIT), "Vulkan device initialization failed");
    Vulkan::Device device;
    device.set_context(context);
    device.init_frame_contexts(2);
    memoryBudgetQueries(device); // The loader probe runs before renderer threads start.
    std::cout << "GPU=" << device.get_gpu_properties().deviceName << std::endl;
    drawAndRead(device, ParallelGS::SuperSampling::X1);
    drawAndRead(device, ParallelGS::SuperSampling::X2);
    restoredOffset(device);
    signedQTexture(device);
    frontendCommands(device);
} catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
