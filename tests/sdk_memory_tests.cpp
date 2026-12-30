#include "runtime/ps2_memory.h"
#include "runtime/ee_scheduler.h"
#include "runtime/ee_wait_loops.h"
#include "emulator/core/iop_memory.h"
#include "emulator/core/iop_cpu.h"
#include "emulator/imports/iop_usbd.h"
#include "Kernel/Syscalls/Dispatcher.h"
#include "Kernel/Syscalls/Common.h"
#include "Kernel/Syscalls/RPC.h"
#include "runtime/guest_executable_request.h"
#include "runtime/gs/ps2_gif_arbiter.h"
#include "Kernel/Stubs/SIF.h"
#include "ps2_iop_transport.h"
#include "ps2_iop_host.h"
#include "ps2_transfer_state.h"
#include "Kernel/Stubs/Pad.h"
#include "Kernel/Stubs/CD.h"
#include "../src/host/pad_test_input.h"

#include <iostream>
#include <array>
#include <cstring>
#include <stdexcept>
#include <vector>
#include <atomic>
#include <chrono>
#include <thread>
#include <new>
#include <memory>
#include <span>
#include <sstream>
#include <cfenv>
#define PS2N_VU0_AOT_TRANSLATION
#ifdef _WIN32
extern "C" __declspec(dllimport) unsigned __stdcall timeBeginPeriod(unsigned);
extern "C" __declspec(dllimport) unsigned __stdcall timeEndPeriod(unsigned);
#endif
#include "vu/ps2_vu1_upper.cpp"
#include "vu/ps2_vu1_lower.cpp"
#undef PS2N_VU0_AOT_TRANSLATION

int device_boundary_test() {
    struct Spu final : ps2x::iop::IopSpu2Backend {
        uint16_t regs[1024]{};
        uint32_t reads = 0, writes = 0, address = 0, count = 0, events = 0;
        uint16_t* source = nullptr;
        void reset(uint8_t*, uint32_t, uint64_t) override {}
        uint16_t read16(uint32_t a, uint64_t) override { ++reads; return regs[(a & 0x7ffu) / 2u]; }
        void write16(uint32_t a, uint16_t v, uint64_t) override { ++writes; regs[(a & 0x7ffu) / 2u] = v; }
        void dma(int core, uint16_t* p, uint32_t n, uint32_t a, bool write, uint64_t) override {
            if (core != 0 || !write) throw std::runtime_error("Wrong DMA routing");
            source = p; count = n; address = a;
        }
        uint32_t madr(int) override { return address; }
        void advance(uint64_t c) override { if (c >= 100 && source) { address += count * 2; source = nullptr; events = 2; } }
        uint64_t nextEvent() override { return source ? 100 : UINT64_MAX; }
        uint32_t takeEvents() override { auto result = events; events = 0; return result; }
    } spu;
    ps2x::iop::detail::IopMemory memory;
    uint64_t clock = 0;
    memory.attachSpu2(&spu, &clock);
    memory.write16(0xbf900180u, 0x1234);
    if (spu.writes != 1 || memory.read16(0x1f900180u) != 0x1234 || spu.reads != 1) return 1;
    memory.write32(0x1f900184u, 0x11223344);
    if (spu.writes != 3 || memory.read32(0x1f900184u) != 0x11223344) return 1;
    memory.write32(0x1f8010c0u, 0x10000);
    memory.write32(0x1f8010c4u, 0x00020004);
    memory.write32(0x1f8010c8u, 0x01000201);
    if (spu.count != 16 || !spu.source || !(memory.read32(0x1f8010c8u) & 0x1000000u)) return 1;
    clock = 99;
    if (memory.advanceSpu2() || !(memory.read32(0x1f8010c8u) & 0x1000000u)) return 1;
    clock = 100;
    if (memory.advanceSpu2() != 2 || (memory.read32(0x1f8010c8u) & 0x1000000u) ||
        memory.read32(0x1f8010c0u) != 0x10020u) return 1;
    return 0;
}

int csr_test() {
    PS2Memory memory;
    if (!memory.initialize()) return 1;
    constexpr uint32_t csr = 0x12001000u;
    const auto empty = [&] {
        return (memory.read64(csr) & 0xC000u) == 0x4000u &&
               (memory.read32(csr) & 0xC000u) == 0x4000u &&
               (memory.readIORegister(csr) & 0xC000u) == 0x4000u;
    };
    if (!empty()) { std::cerr << "Idle GS FIFO must report empty\n"; return 1; }
    for (const auto value : {0u, 0xC000u, 0x200u}) {
        memory.write32(csr, value);
        if (!empty()) { std::cerr << "32-bit CSR write changed read-only FIFO status\n"; return 1; }
        memory.write64(csr, value);
        if (!empty()) { std::cerr << "64-bit CSR write changed read-only FIFO status\n"; return 1; }
        memory.writeIORegister(csr, value);
        if (!empty()) { std::cerr << "IO CSR write changed read-only FIFO status\n"; return 1; }
    }
    memory.gs().csr.fetch_or(3u);
    memory.write32(csr, 1u);
    if ((memory.read64(csr) & 3u) != 2u || !empty()) return 1;
    memory.write64(csr, 2u);
    if ((memory.read64(csr) & 3u) != 0u || !empty()) return 1;
    memory.write32(csr + 4u, 0x12345678u);
    if (memory.read32(csr + 4u) != 0x12345678u || !empty()) return 1;
    return 0;
}

void require(bool ok, const char *message) {
    if (!ok) throw std::runtime_error(message);
}

void io_register_table_test() {
    Ps2IoRegisters registers;
    require(registers.count(0x1000E000u) == 0 && registers.find(0x1000E000u) == registers.end(),
            "Unwritten I/O register is visible");
    require(registers[0x1000E000u] == 0u && registers.count(0x1000E000u) == 1, "operator[] did not create the register");
    registers[0x1000E000u] = 5u;
    registers.find(0x1000E000u)->second |= 2u;
    require(registers.at(0x1000E000u) == 7u, "I/O register value lost");
    registers[0x11000010u] = 9u; // outside the I/O window
    registers[0x1000E002u] = 3u; // unaligned key stays distinct
    require(registers.at(0x11000010u) == 9u && registers.at(0x1000E002u) == 3u && registers.at(0x1000E000u) == 7u,
            "Out-of-window or unaligned register aliases another");
    bool threw = false;
    try { registers.at(0x1000E010u); } catch (const std::out_of_range &) { threw = true; }
    require(threw, "at() of an unwritten register did not throw");
    registers.clear();
    require(!registers.count(0x1000E000u) && !registers.count(0x11000010u) && registers[0x1000E000u] == 0u,
            "clear() kept I/O registers");
}

void vif_worker_policy_test(bool expectedWorker) {
    const uint64_t packet[]{0x1000000000008001ull, 0xE, 0, GS_REG_FINISH};
    bool submitted = false, onWorker = false, eeCompleted = false;
    GifArbiter arbiter([&](const uint8_t* data, uint32_t bytes) {
        require(bytes == sizeof packet && !std::memcmp(data, packet, bytes),
                "VIF worker policy changed the GIF packet");
        submitted = true;
        onWorker = ps2vif1worker::onWorkerThread();
        ps2vif1worker::runOnEe([&] { eeCompleted = true; });
    });
    PS2Memory memory;
    require(memory.initialize(), "VIF worker policy memory initialization");
    memory.setGifArbiter(&arbiter);
    std::memcpy(memory.getRDRAM() + 0x4000, packet, sizeof packet);
    memory.writeIORegister(0x1000A010, 0x4000);
    memory.writeIORegister(0x1000A020, 2);
    memory.writeIORegister(0x1000A000, 0x101);
    memory.processPendingTransfers();
    ps2vif1worker::sync(memory);
    require(submitted && onWorker == expectedWorker, "VIF worker policy selected the wrong execution thread");
    require(!(memory.readIORegister(0x1000A000) & 0x100u) &&
            (memory.readIORegister(0x1000E010) & 4u), "VIF worker policy lost DMA completion");
    submitted = eeCompleted = false;
    memory.writeIORegister(0x1000A010, 0x4000);
    memory.writeIORegister(0x1000A020, 2);
    memory.writeIORegister(0x1000A000, 0x101);
    memory.processPendingTransfers();
    ps2vif1worker::shutdown(memory);
    require(submitted && eeCompleted && onWorker == expectedWorker &&
            !(memory.readIORegister(0x1000A000) & 0x100u),
            "VIF shutdown lost queued GPU work, EE callbacks or DMA completion");
    ps2vif1worker::shutdown(memory);
}

void vif_stream_test() {
    PS2Memory whole, split;
    require(whole.initialize() && split.initialize(), "VIF memory initialization");
    std::vector<uint32_t> words{0x01000402u, 0x30000000u, 11u, 22u, 33u, 44u,
                                0x6C060000u}; // fill cycle: four source vectors, six writes
    for (uint32_t i = 0; i < 16u; ++i) words.push_back(100u + i);
    words.insert(words.end(), {0x4A020008u, 0x12345678u, 0x9ABCDEF0u, 0x11223344u, 0x55667788u,
                               0x20000000u, 0x76543210u, 0x31000000u, 1u, 2u, 3u, 4u});
    const auto *bytes = reinterpret_cast<const uint8_t *>(words.data());
    const uint32_t size = static_cast<uint32_t>(words.size() * 4u);
    whole.processVIF1Data(bytes, size);
    uint32_t first = 0;
    std::memcpy(&first, whole.getVU1Data(), 4u);
    require(first == 100u, "VIF1 UNPACK did not write its payload");
    std::memcpy(&first, whole.getVU1Code() + 64u, 4u);
    require(first == 0x12345678u, "VIF1 MPG did not upload its instructions");
    for (uint32_t i = 0; i < size; ++i) split.processVIF1Data(bytes + i, 1u);
    {
        // The same microcode sent again keeps the generation, so programs found in it stay valid; other code moves it.
        PS2Memory memory;
        require(memory.initialize(), "Initialize failed");
        uint32_t mpg[] = {0x4A020010u, 1u, 2u, 3u, 4u};
        const auto send = [&] {
            memory.processVIF1Data(reinterpret_cast<const uint8_t *>(mpg), sizeof mpg);
            require(std::memcmp(memory.getVU1Code() + 0x80u, mpg + 1, 16u) == 0, "MPG did not write its code");
            return memory.getVU1CodeGeneration();
        };
        const auto generation = send();
        require(send() == generation, "MPG with the same code changed the generation");
        mpg[4] = 5u;
        require(send() != generation, "MPG with new code kept the generation");
    }
    require(std::memcmp(whole.getVU1Data(), split.getVU1Data(), PS2_VU1_DATA_SIZE) == 0, "Fragmented VIF1 UNPACK differs");
    require(std::memcmp(whole.getVU1Code(), split.getVU1Code(), PS2_VU1_CODE_SIZE) == 0, "Fragmented VIF1 MPG differs");
    whole.processVIF0Data(bytes, size);
    for (uint32_t i = 0; i < size; ++i) split.processVIF0Data(bytes + i, 1u);
    require(std::memcmp(whole.getVU0Data(), split.getVU0Data(), PS2_VU0_DATA_SIZE) == 0, "Fragmented VIF0 UNPACK differs");
    require(std::memcmp(whole.getVU0Code(), split.getVU0Code(), PS2_VU0_CODE_SIZE) == 0, "Fragmented VIF0 MPG differs");
    require(split.initialize(), "Reset fragmented VIF session");
    split.processVIF1Data(bytes, 2u);
    split.writeIORegister(0x10003C10u, 1u);
    const uint32_t mark = 0x07001234u;
    split.processVIF1Data(reinterpret_cast<const uint8_t *>(&mark), 4u);
    require(split.readIORegister(0x10003C30u) == 0x1234u, "VIF reset retained a partial command");
    require(split.readIORegister(0x10003C60u) == 0u, "Completed VIF command retained NUM");
}

void vif_interrupt_test() {
    PS2Memory memory;
    require(memory.initialize(), "VIF interrupt RAM initialization");
    const uint32_t commands[] = {0x07001111u, 0x80000000u, 0x07002222u};
    memory.processVIF1Data(reinterpret_cast<const uint8_t*>(commands), sizeof commands);
    require(memory.readIORegister(0x10003C30u) == 0x1111u &&
            (memory.readIORegister(0x10003C00u) & 0xA00u) == 0xA00u &&
            (memory.readIORegister(0x1000F000u) & (1u << 5)),
            "VIF1 I-bit did not interrupt and stop before the next command");
    memory.writeIORegister(0x10003C10u, 8u);
    require(memory.readIORegister(0x10003C30u) == 0x2222u &&
            !(memory.readIORegister(0x10003C00u) & 0xA00u),
            "VIF1 STC did not resume the interrupted stream");
    memory.writeIORegister(0x1000F000u, 1u << 5);
    memory.writeIORegister(0x10003C20u, 1u); // ERR.MII masks command interrupts.
    memory.processVIF1Data(reinterpret_cast<const uint8_t*>(commands), sizeof commands);
    require(memory.readIORegister(0x10003C30u) == 0x2222u &&
            !(memory.readIORegister(0x10003C00u) & 0xA00u) &&
            !(memory.readIORegister(0x1000F000u) & (1u << 5)),
            "VIF1 ignored the I-bit interrupt mask");
    memory.writeIORegister(0x10003820u, 0u);
    const uint32_t mark[] = {0x87003333u, 0x07004444u};
    memory.processVIF0Data(reinterpret_cast<const uint8_t*>(mark), sizeof mark);
    require(memory.readIORegister(0x10003830u) == 0x4444u &&
            (memory.readIORegister(0x10003800u) & 0xA00u) == 0x800u &&
            (memory.readIORegister(0x1000F000u) & (1u << 4)),
            "VIF0 MARK interrupt incorrectly stalled or used the VIF1 cause");
    for (uint32_t channel = 0; channel < 2; ++channel) {
        require(memory.initialize(), "VIF DMA interrupt reset");
        const uint32_t base = channel ? 0x10009000u : 0x10008000u;
        const uint32_t vif = channel ? 0x10003C00u : 0x10003800u;
        const uint32_t packet[] = {0x70000001u, 0, 0, 0, 0x07001111u, 0x80000000u, 0x07002222u, 0};
        std::memcpy(memory.getRDRAM() + 0x4000, packet, sizeof packet);
        memory.writeIORegister(base + 0x30, 0x4000);
        memory.writeIORegister(base, 0x105);
        memory.processPendingTransfers();
        require(memory.readIORegister(vif + 0x30) == 0x1111u, "VIF DMA did not reach its interrupt boundary");
        require((memory.readIORegister(base) & 0x100u) &&
                !(memory.readIORegister(0x1000E010u) & (1u << channel)),
                channel ? "VIF1 DMA completed while its command interrupt was stalled" :
                          "VIF0 DMA completed while its command interrupt was stalled");
        memory.pollDmaRegisters();
        require(memory.readIORegister(vif + 0x30) == 0x1111u, "VIF poll replayed a stalled DMA");
        memory.writeIORegister(vif + 0x10, 8u);
        ps2vif1worker::sync(memory); // VIF1 continues on its thread
        require(!(memory.readIORegister(base) & 0x100u) &&
                (memory.readIORegister(0x1000E010u) & (1u << channel)) &&
                memory.readIORegister(vif + 0x30) == 0x2222u,
                "Resumed VIF DMA lost completion or buffered commands");
    }
}

void vif_reverse_dma_test() {
    auto runtime = std::make_unique<PS2Runtime>();
    auto& memory = runtime->memory();
    require(memory.initialize() && runtime->syncCoreSubsystems(), "VIF readback fixture initialization");
    auto& gs = runtime->gs();
    const uint32_t pixels[]{0xffffffffu, 0x80000000u, 0x07001234u, 0xaabbccddu,
                            0x12345678u, 0x87654321u, 0x99aabbccu, 0x11223344u};
    for (uint32_t x = 0; x < 8; ++x) gs.WriteVram(0, 0, 1, x, 0, pixels[x]);
    const auto download = [&](uint32_t x, uint32_t width) {
        gs.writeRegister(GS_REG_BITBLTBUF, 1ull << 16);
        gs.writeRegister(GS_REG_TRXPOS, x);
        gs.writeRegister(GS_REG_TRXREG, uint64_t(width) | (1ull << 32));
        gs.writeRegister(GS_REG_TRXDIR, 1);
    };
    download(0, 8);
    std::memset(memory.getRDRAM() + 0x4000, 0xff, 64);
    memory.writeIORegister(0x10003c00u, 1u << 23); // FDR: GS to EE.
    memory.writeIORegister(0x10009010u, 0x4000);
    memory.writeIORegister(0x10009020u, 1);
    memory.writeIORegister(0x10009000u, 0x100);
    require(std::memcmp(memory.getRDRAM() + 0x4000, pixels, 16) == 0 &&
            !(memory.vif1_regs.stat & 0xa00u), "Reverse VIF DMA decoded destination RAM as commands");
    require((memory.readIORegister(0x10003c00u) & (1u << 23)) &&
            !(memory.readIORegister(0x10009000u) & 0x100u) &&
            memory.readIORegister(0x10009010u) == 0x4010u &&
            memory.readIORegister(0x10009020u) == 0 &&
            memory.consumeCompletedDmacCauses() == std::vector<uint32_t>{1u},
            "Reverse VIF DMA lost direction, progress or its completion interrupt");
    memory.writeIORegister(0x10009010u, 0x4010);
    memory.writeIORegister(0x10009020u, 2);
    memory.writeIORegister(0x10009000u, 0x100);
    require(std::memcmp(memory.getRDRAM() + 0x4000, pixels, sizeof pixels) == 0 &&
            memory.read32(0x4020) == 0xffffffffu &&
            (memory.readIORegister(0x10009000u) & 0x100u) &&
            memory.readIORegister(0x10009020u) == 1 && memory.consumeCompletedDmacCauses().empty(),
            "Reverse VIF DMA completed or overwrote RAM beyond available GS data");
    download(0, 4);
    memory.pollDmaRegisters();
    require(memory.readIORegister(0x10009020u) == 0 &&
            !(memory.readIORegister(0x10009000u) & 0x100u) &&
            std::memcmp(memory.getRDRAM() + 0x4020, pixels, 16) == 0 &&
            memory.consumeCompletedDmacCauses() == std::vector<uint32_t>{1u},
            "Reverse VIF DMA did not resume when more GS data became available");
}

// IOP command buffers stay out of the game heap: Black's own malloc starts where the runtime heap
// does, and SIF commands written there overwrote its main object's vtable.
void iop_host_buffer_test() {
    auto runtime = std::make_unique<PS2Runtime>();
    PS2IopHostAdapter host(*runtime);
    const uint32_t buffer = host.allocateGuest(128, 64);
    require(buffer >= 0x20000u && buffer + 128u <= 0x40000u && !(buffer & 63u),
            "IOP command buffer was placed in game RAM");
    host.freeGuest(buffer);
    require(host.allocateGuest(128, 64) == buffer, "IOP command buffer was not released");
}

void native_pad_override_test() {
    auto runtime = std::make_unique<PS2Runtime>();
    PS2IopHostAdapter host(*runtime);
    struct Restore { ~Restore() { ps2_stubs::clearPadOverrideState(); } } restore;
    std::istringstream input("bfff 11 22 33 44");
    ps2native::testing::applyPadInput(ps2native::testing::readPadInput(input));
    std::array<uint8_t, 36> packet;
    packet.fill(0xa5);
    require(host.readPadState(0, 0, packet.data(), packet.size()), "Native IOP pad override disconnected");
    require(packet[2] == 0xff && packet[3] == 0xbf && packet[4] == 0x33 && packet[5] == 0x44 &&
        packet[6] == 0x11 && packet[7] == 0x22 && packet[14] == 0xff && packet[15] == 0 &&
        packet[32] == 0xa5 && packet[35] == 0xa5, "Native IOP ignored pad override or changed its packet layout");
    require(host.readPadState(1, 0, packet.data(), packet.size()), "Shared pad override differs between ports");
    const auto before = packet;
    require(!host.readPadState(0, 0, packet.data(), 31) && !host.readPadState(-1, 0, packet.data(), 36) &&
        !host.readPadState(2, 0, packet.data(), 36) && !host.readPadState(0, 1, packet.data(), 36) &&
        packet == before, "Invalid native pad read changed output");
    ps2_stubs::clearPadOverrideState();
    auto& context = runtime->cpu();
    context.r[4] = context.r[5] = _mm_setzero_si128();
    ps2_stubs::scePadGetState(nullptr, &context, runtime.get());
    require(_mm_cvtsi128_si32(context.r[2]) == 0, "Unopened pad reported a connection");
}

void pad_test_input_test() {
    using ps2native::testing::PadInput;
    ps2native::testing::applyPadInput(PadInput{0xbfff});
    require(ps2_stubs::getPadDebugSnapshot().overrideEnabled, "Test button was not applied");
    ps2native::testing::applyPadInput(PadInput{0xffff});
    require(!ps2_stubs::getPadDebugSnapshot().overrideEnabled, "Neutral test input blocked the physical controller");
    ps2native::testing::applyPadInput(PadInput{0xffff}, true);
    const auto idle = ps2_stubs::getPadDebugSnapshot();
    require(idle.overrideEnabled && idle.overrideButtons == 0xffff, "Connected test pad did not retain released buttons");
    ps2native::testing::applyPadInput(std::nullopt, true);
    require(!ps2_stubs::getPadDebugSnapshot().overrideEnabled, "Invalid connected test input blocked the physical controller");
    ps2native::testing::applyPadInput(PadInput{0xbfff});
    ps2native::testing::applyPadInput(std::nullopt);
    require(!ps2_stubs::getPadDebugSnapshot().overrideEnabled, "Invalid test input blocked the physical controller");
    for (const auto& [text, expected] : std::array<std::pair<const char*, uint16_t>, 3>{{
            {"ffff", 0xffff}, {"bfff\n", 0xbfff}, {" 0x7fff ", 0x7fff}}}) {
        std::istringstream input(text);
        require(ps2native::testing::readPadInput(input) == PadInput{expected}, "Pad test buttons differ");
    }
    std::istringstream move("ffff 00 FF 0x80 7f\n");
    const auto axes = ps2native::testing::readPadInput(move);
    require(axes == PadInput{0xffff, 0, 255, 128, 127}, "Pad test axes differ");
    ps2native::testing::applyPadInput(axes);
    require(ps2_stubs::getPadDebugSnapshot().overrideEnabled, "Stick-only input released the test pad");
    ps2native::testing::applyPadInput(PadInput{});
    require(!ps2_stubs::getPadDebugSnapshot().overrideEnabled, "Neutral sticks kept the test pad active");
    for (const char* text : {"", "bad-input", "10000", "-1", "-ffffffff", "ffff trailing",
                             "ffff 00 80 00", "ffff 00 80 80 100", "ffff 80 -1 80 80",
                             "ffff 00 10 00 90 ff", "ffff 00 80 80 80x"}) {
        std::istringstream input(text);
        require(!ps2native::testing::readPadInput(input), "Invalid pad test input accepted");
    }
}

void pad_mode_negotiation_test() {
    auto runtime = std::make_unique<PS2Runtime>();
    require(runtime->memory().initialize(), "Pad mode memory initialization");
    auto& context = runtime->cpu();
    auto* ram = runtime->memory().getRDRAM();
    auto arg = [&](int reg, int value) { context.r[reg] = _mm_cvtsi32_si128(value); };
    ps2_stubs::scePadInit(ram, &context, runtime.get());
    arg(4, 0); arg(5, 0); arg(6, 0x1000);
    ps2_stubs::scePadPortOpen(ram, &context, runtime.get());
    require(getRegU32(&context, 2) == 1, "Pad port open failed");
    auto info = [&](int mode, int index) {
        arg(6, mode); arg(7, index);
        ps2_stubs::scePadInfoMode(ram, &context, runtime.get());
        return getRegU32(&context, 2);
    };
    require(info(4, -1) == 2 && info(4, 0) == 4 && info(4, 1) == 7,
            "DualShock mode enumeration hid the available analog mode");
    require(info(4, -2) == 0 && info(4, 2) == 0 && info(1, 0) == 4 && info(3, 0) == 0,
            "Digital mode identity or mode-table bounds changed");
    arg(6, 1); arg(7, 3);
    ps2_stubs::scePadSetMainMode(ram, &context, runtime.get());
    require(getRegU32(&context, 2) == 1 && info(1, 0) == 7 && info(2, 0) == 7 && info(3, 0) == 1,
            "Enumerated DualShock mode could not be selected");
    require(info(4, -1) == 2 && info(4, 0) == 4 && info(4, 1) == 7,
            "Selecting a mode changed the device capabilities");
    ps2_stubs::setPadOverrideState(0xF7FFu, 0x80, 0x80, 0x80, 0x80); // R1 only
    ps2_stubs::scePadEnterPressMode(ram, &context, runtime.get());
    arg(6, 0x2000);
    ps2_stubs::scePadRead(ram, &context, runtime.get());
    require(getRegU32(&context, 2) == 1 && ram[0x2001] == 0x79,
            "Pressure mode still reports the six-byte analog packet");
    require(ram[0x2010] == 0 && ram[0x2011] == 255 && ram[0x2012] == 0 && ram[0x2013] == 0,
            "DualShock shoulder pressure bytes use the wrong button order");
    ps2_stubs::scePadExitPressMode(ram, &context, runtime.get());
    ps2_stubs::scePadRead(ram, &context, runtime.get());
    require(ram[0x2001] == 0x73 && ram[0x2011] == 0, "Exiting pressure mode did not restore analog data");
    ps2_stubs::clearPadOverrideState();
    ps2_stubs::scePadPortClose(ram, &context, runtime.get());
    require(info(4, -1) == 0, "Closed pad exposed mode capabilities");
    ps2_stubs::scePadEnd(ram, &context, runtime.get());
}

void ee_timer_clock_test() {
    PS2Memory memory;
    require(memory.initialize(), "EE timer memory initialization");
    constexpr uint64_t eeHz = 294912000u;
    constexpr uint64_t frequencies[]{147456000u, 9216000u, 576000u, 15734u};
    constexpr uint64_t chunks[]{0, 1, 1, 1, 31, 32, 33, 511, 512, 513,
        eeHz - 1, eeHz, eeHz + 1, 0xffffffffffffffffull, 1, 0x8000000000000000ull, 1};
    // Exact accumulated clock ratios, computed with integers wider than the input cycle chunks.
    constexpr uint32_t expected[][17]{
        {0x1234, 0x1234, 0x1235, 0x1235, 0x1245, 0x1255, 0x1265, 0x1365, 0x1465, 0x1565, 0x1565, 0x1565, 0x1565, 0x1565, 0x1565, 0x1565, 0x1566},
        {0x1234, 0x1234, 0x1234, 0x1234, 0x1235, 0x1236, 0x1237, 0x1247, 0x1257, 0x1267, 0xb267, 0x5267, 0xf267, 0xf267, 0xf267, 0xf267, 0xf267},
        {0x1234, 0x1234, 0x1234, 0x1234, 0x1234, 0x1234, 0x1234, 0x1235, 0x1236, 0x1237, 0xdc37, 0xa637, 0x7037, 0x7037, 0x7037, 0x7037, 0x7037},
        {0x1234, 0x1234, 0x1234, 0x1234, 0x1234, 0x1234, 0x1234, 0x1234, 0x1234, 0x1234, 0x4faa, 0x8d20, 0xca96, 0xf60c, 0xf60c, 0x8bc7, 0x8bc7},
    };
    static_assert(std::size(expected[0]) == std::size(chunks));
    for (uint32_t timer = 0; timer < 4; ++timer)
        for (uint32_t clock = 0; clock < 4; ++clock) {
            const uint32_t base = 0x10000000u + timer * 0x800u;
            memory.resetEeTimers();
            memory.writeIORegister(base, 0x1234);
            memory.writeIORegister(base + 0x10, 0x80u | clock);
            for (size_t i = 0; i < std::size(chunks); ++i) {
                require(memory.advanceEeTimers(chunks[i]) == 0 && memory.readIORegister(base) == expected[clock][i],
                    "EE timer frequency, fractional carry or long cycle chunk differs");
            }
            for (bool zeroReturn : {false, true}) {
                memory.resetEeTimers();
                memory.writeIORegister(base + 0x20, 2);
                memory.writeIORegister(base + 0x10, 0x180u | clock | (zeroReturn ? 0x40u : 0u));
                const uint64_t untilCompare = (2 * eeHz + frequencies[clock] - 1) / frequencies[clock];
                require(memory.advanceEeTimers(untilCompare - 1) == 0 && memory.readIORegister(base) == 1,
                    "EE timer compare fired before its clock edge");
                require(memory.advanceEeTimers(1) == (1u << timer) &&
                    memory.readIORegister(base) == (zeroReturn ? 0u : 2u) &&
                    (memory.readIORegister(base + 0x10) & 0x400u), "EE timer compare edge or zero return differs");
                require(memory.advanceEeTimers(1) == 0, "EE timer repeated a latched compare interrupt");
            }
            memory.resetEeTimers();
            memory.writeIORegister(base, 0xffff);
            memory.writeIORegister(base + 0x10, 0x280u | clock);
            const uint64_t untilOverflow = (eeHz + frequencies[clock] - 1) / frequencies[clock];
            require(memory.advanceEeTimers(untilOverflow - 1) == 0 && memory.readIORegister(base) == 0xffff,
                "EE timer overflow fired before its clock edge");
            require(memory.advanceEeTimers(1) == (1u << timer) && memory.readIORegister(base) == 0 &&
                (memory.readIORegister(base + 0x10) & 0x800u), "EE timer overflow edge differs");
        }
}

void ipu_dma_progress_test() {
    PS2Memory memory;
    require(memory.initialize(), "IPU DMA memory initialization");
    constexpr uint32_t channel = 0x1000B000u, target = 0x4000u;
    memory.writeIORegister(channel + 0x20, 0);
    memory.writeIORegister(channel, 0x100);
    memory.advanceEeTimers(1);
    require((memory.m_ioRegisters.at(channel) & 0x100u) == 0 &&
            (memory.m_ioRegisters.at(0x1000E010u) & 8u), "Zero-QWC IPU DMA lost completion");
    memory.writeIORegister(channel + 0x10, target);
    memory.writeIORegister(channel + 0x20, 1);
    memory.writeIORegister(channel, 0x100);
    std::vector<uint8_t> input(384, 128);
    std::fill_n(input.data(), 256, 16); // one black Y/Cb/Cr macroblock
    memory.ipu().feedDmaInput(input.data(), input.size());
    memory.ipu().writeRegister(Ps2Ipu::kRegCmd, 0x70000001u); // CSC, one macroblock
    for (uint32_t i = 0; i < 1024; ++i) memory.m_ioRegisters[0x11000000u + i * 16] = i;
    memory.advanceEeTimers(Ps2Ipu::kEeCyclesPerMacroblock - 1);
    require((memory.m_ioRegisters.at(channel) & 0x100u) != 0 &&
            memory.m_ioRegisters.at(channel + 0x20) == 1, "IPU DMA drained before output latency");
    memory.advanceEeTimers(1);
    const uint32_t expected[4]{0x80000000u, 0x80000000u, 0x80000000u, 0x80000000u};
    require(!std::memcmp(memory.getRDRAM() + target, expected, sizeof expected), "IPU DMA output differs");
    require((memory.m_ioRegisters.at(channel) & 0x100u) == 0 &&
            memory.m_ioRegisters.at(channel + 0x10) == target + 16 &&
            memory.m_ioRegisters.at(channel + 0x20) == 0, "IPU DMA completion registers differ");
    memory.advanceEeTimers(1000);
    require(memory.m_ioRegisters.at(channel + 0x10) == target + 16, "Inactive IPU DMA transferred more data");

}

void ipu_suspended_input_test() {
    // A decoder can request its next word before the producer arms DMA under D_ENABLEW.
    PS2Memory memory;
    require(memory.initialize(), "IPU input DMA initialization");
    constexpr uint32_t toIpu = 0x1000b400, enable = 0x1000f590, target = 0x4000;
    const uint8_t sequence[] = {0, 0, 1, 0xb3};
    std::memcpy(memory.getRDRAM()+target, sequence, sizeof(sequence));
    memory.writeIORegister(Ps2Ipu::kRegCmd, 0x40000000); // FDEC
    memory.writeIORegister(enable, 0x10000);
    memory.writeIORegister(toIpu+0x10, target);
    memory.writeIORegister(toIpu+0x20, 1);
    memory.writeIORegister(toIpu, 0x101);
    require(memory.ipu().busy() && memory.readIORegister(toIpu+0x20)==1,
            "Suspended IPU DMA consumed input");
    memory.writeIORegister(enable, 0);
    memory.advanceEeTimers(1024);
    require(!memory.ipu().busy() && memory.readIORegister(Ps2Ipu::kRegCmd)==0x1b3 &&
            !memory.readIORegister(toIpu+0x20), "Resuming DMAC stranded a waiting IPU command");
}

void ipu_chain_resume_test() {
    constexpr uint32_t ch = 0x1000b400, enable = 0x1000f590, tags = 0x5000;
    for (const auto [control, stop] : {std::pair{0x105u, true}, {0x70000105u, true},
                                      {0x30000105u, false}, {0xb0000185u, true}, {0xb0000105u, false}}) {
        PS2Memory memory;
        require(memory.initialize(), "IPU resume initialization");
        const uint32_t next[] = {1, 0x6000, 0, 0};
        std::memcpy(memory.getRDRAM() + tags, next, sizeof(next));
        memory.writeIORegister(Ps2Ipu::kRegCmd, 0x40000000);
        memory.writeIORegister(enable, 0x10000);
        memory.writeIORegister(ch + 0x10, 0x4000);
        memory.writeIORegister(ch + 0x20, 1);
        memory.writeIORegister(ch + 0x30, tags);
        memory.writeIORegister(ch, control);
        memory.writeIORegister(enable, 0);
        memory.advanceEeTimers(1024);
        require(!(memory.readIORegister(ch) & 0x100) &&
                memory.readIORegister(ch + 0x10) == (stop ? 0x4010 : 0x6010) &&
                memory.readIORegister(ch + 0x30) == (stop ? tags : tags + 16),
                "IPU resumed chain ignored the saved tag");
    }
}

void gif_fifo_progress_test() {
    PS2Memory memory;
    require(memory.initialize(), "GIF FIFO register memory initialization");
    for (unsigned reset = 0; reset < 2; ++reset) {
        constexpr uint32_t status = 0x10003020u, occupancy = 0x1f000000u;
        for (uint32_t i = 0; i < 1024; ++i) memory.m_ioRegisters[0x11000000u + i * 16] = i;
        memory.m_ioRegisters[status] = 0xffffffffu;
        memory.advanceEeTimers(0);
        require(memory.m_ioRegisters.at(status) == 0xffffffffu, "GIF FIFO cleared without EE progress");
        memory.advanceEeTimers(1);
        require(memory.m_ioRegisters.at(status) == (0xffffffffu & ~occupancy),
            "EE progress lost GIF FIFO clearing or changed unrelated status bits");
        require(memory.initialize(), "GIF FIFO session reinitialization");
        require(memory.readIORegister(status) == 0, "GIF FIFO retained a previous session's state");
    }
}

void vif_cycle_address_test() {
    PS2Memory memory;
    require(memory.initialize(), "VIF cycle memory initialization");
    for (uint32_t cl : {1u, 2u, 3u, 4u, 255u})
        for (uint32_t wl : {1u, 2u, 3u, 4u, 255u})
            for (uint32_t count : {7u, 256u})
                for (uint32_t origin : {0u, 1022u}) {
                    memory.vif1_regs = {};
                    std::memset(memory.getVU1Data(), 0xA5, PS2_VU1_DATA_SIZE);
                    std::vector<uint32_t> expected(PS2_VU1_DATA_SIZE / 4, 0xA5A5A5A5u);
                    const uint32_t sources = cl >= wl ? count : count / wl * cl + std::min(count % wl, cl);
                    std::vector<uint32_t> stream{0x01000000u | (wl << 8) | cl,
                        0x6c000000u | ((count & 255u) << 16) | origin};
                    for (uint32_t i = 0; i < sources * 4; ++i) stream.push_back(0x1000u + i);
                    for (uint32_t i = 0; i < count; ++i) {
                        const uint32_t cycle = i % wl;
                        const uint32_t dest = (origin + (cl >= wl ? i / wl * cl + cycle : i)) & 1023u;
                        const uint32_t source = cl >= wl ? i : i / wl * cl + std::min(cycle, cl);
                        for (uint32_t lane = 0; lane < 4; ++lane)
                            expected[dest * 4 + lane] = source < sources ? 0x1000u + source * 4 + lane : 0u;
                    }
                    memory.processVIF1Data(reinterpret_cast<const uint8_t*>(stream.data()),
                        static_cast<uint32_t>(stream.size() * 4));
                    require(!std::memcmp(memory.getVU1Data(), expected.data(), PS2_VU1_DATA_SIZE),
                        "VIF cycle address, fill source or VU wrap differs");
                }
}

void vif_unmasked_equivalence_test() {
    PS2Memory direct, masked;
    require(direct.initialize() && masked.initialize(), "VIF comparison memory initialization");
    // An all-zero STMASK selects the same source lanes as an unmasked UNPACK.
    // It exercises the general lane writer as an oracle for the vector store.
    // tail false: the UNPACK ends the buffer, so the last V3 vector has no next element for W.
    for (const bool tail : {true, false})
    for (uint32_t format : {0u, 1u, 2u, 4u, 5u, 6u, 8u, 9u, 10u, 12u, 13u, 14u, 15u})
        for (uint32_t mode = 0; mode < 4; ++mode)
            for (uint32_t cycle : {0x0101u, 0x0204u, 0x0402u})
                for (uint32_t address : {0u, 1022u})
                    for (uint32_t sign : {0u, 0x4000u}) {
                        direct.vif1_regs = masked.vif1_regs = {};
                        std::memset(direct.getVU1Data(), 0xA5, PS2_VU1_DATA_SIZE);
                        std::memset(masked.getVU1Data(), 0xA5, PS2_VU1_DATA_SIZE);
                        const uint32_t cl = cycle & 255, wl = cycle >> 8;
                        const uint32_t sources = cl >= wl ? 7u : (7u / wl) * cl + std::min(7u % wl, cl);
                        const uint32_t vectorBytes = format == 15 ? 2u : ((format >> 2) + 1) * (4u >> (format & 3));
                        std::vector<uint32_t> stream{0x01000000u | cycle, 0x05000000u | mode,
                            0x30000000u, 11u, 0xffffffffu, 31u, 0x80000000u, 0x20000000u, 0u,
                            ((0x60u | format) << 24) | (7u << 16) | sign | address};
                        for (uint32_t i = 0; i < (sources * vectorBytes + 3) / 4; ++i)
                            stream.push_back(0x80ff7100u + i * 0x01020304u);
                        if (tail)
                            stream.push_back(0); // leave CODE/NUM identical after both commands
                        direct.processVIF1Data(reinterpret_cast<const uint8_t*>(stream.data()),
                            static_cast<uint32_t>(stream.size() * 4));
                        stream[9] |= 0x10000000u; // enable the all-zero mask, preserving payload and STMOD
                        masked.processVIF1Data(reinterpret_cast<const uint8_t*>(stream.data()),
                            static_cast<uint32_t>(stream.size() * 4));
                        require(!std::memcmp(direct.getVU1Data(), masked.getVU1Data(), PS2_VU1_DATA_SIZE),
                            "Unmasked UNPACK differs from raw-lane mask selection");
                        require(tail ? !std::memcmp(&direct.vif1_regs, &masked.vif1_regs, sizeof(VIFRegisters))
                                     : !std::memcmp(direct.vif1_regs.row, masked.vif1_regs.row, sizeof(direct.vif1_regs.row)),
                            "Unmasked UNPACK changed ROW feedback or VIF registers");
                    }
}

void vif_mask_selection_test() {
    PS2Memory memory;
    require(memory.initialize(), "VIF mask comparison memory initialization");
    constexpr uint32_t initialRow[]{11u, 0xffffffffu, 31u, 0x80000000u};
    constexpr uint32_t col[]{101u, 202u, 303u, 404u};
    constexpr uint16_t packed[]{0x801fu, 0x03e0u, 0x7c00u, 0xffffu};
    constexpr uint32_t expanded[4][4]{{248, 0, 0, 128}, {0, 248, 0, 0},
                                      {0, 0, 248, 0}, {248, 248, 248, 128}};
    for (uint32_t format : {4u, 8u, 12u, 15u})
        for (uint32_t mode = 0; mode < 4; ++mode)
            for (uint32_t cycle : {0x0101u, 0x0204u, 0x0402u, 0x0603u})
                for (uint32_t pattern = 0; pattern < 256; ++pattern) {
                    const uint32_t cl = cycle & 255u, wl = cycle >> 8;
                    const uint32_t sources = cl >= wl ? 7u : 7u / wl * cl + std::min(7u % wl, cl);
                    uint32_t mask = 0;
                    for (unsigned c = 0; c < 4; ++c)
                        mask |= (((pattern << (c * 2)) | (pattern >> (8 - c * 2))) & 255u) << (c * 8);
                    memory.vif1_regs = {};
                    std::memset(memory.getVU1Data(), 0xa5, PS2_VU1_DATA_SIZE);
                    std::vector<uint32_t> expected(PS2_VU1_DATA_SIZE / 4, 0xa5a5a5a5u);
                    std::array<uint32_t, 4> row;
                    std::copy(std::begin(initialRow), std::end(initialRow), row.begin());
                    std::vector<uint32_t> stream{0x01000000u | cycle, 0x05000000u | mode,
                        0x30000000u, initialRow[0], initialRow[1], initialRow[2], initialRow[3],
                        0x31000000u, col[0], col[1], col[2], col[3], 0x20000000u, mask,
                        ((0x70u | format) << 24) | (7u << 16) | 1022u};
                    const auto source = [&](uint32_t index, uint32_t lane) -> uint32_t {
                        if (format == 15u) return expanded[index % 4][lane];
                        if (format == 4u) lane %= 2; // V2 writes XYXY.
                        if (format == 8u && lane == 3) { // V3 W is the next stream word, zero at this buffer's end.
                            if (index + 1 == sources) return 0;
                            ++index;
                            lane = 0;
                        }
                        return 0xfffffff0u + index * 0x1234u + lane * 0x02000011u;
                    };
                    if (format != 15u)
                        for (uint32_t i = 0; i < sources; ++i)
                            for (uint32_t lane = 0; lane < (format >> 2) + 1; ++lane) stream.push_back(source(i, lane));
                    else
                        for (uint32_t i = 0; i < sources; i += 2)
                            stream.push_back(packed[i % 4] | (i + 1 < sources ? uint32_t(packed[(i + 1) % 4]) << 16 : 0u));
                    stream.push_back(0); // completed stream, including a following NOP
                    for (uint32_t i = 0; i < 7; ++i) {
                        const uint32_t cyclePos = i % wl;
                        const uint32_t dest = (1022u + (cl >= wl ? i / wl * cl + cyclePos : i)) & 1023u;
                        const uint32_t src = cl >= wl ? i : i / wl * cl + std::min(cyclePos, cl);
                        for (uint32_t lane = 0; lane < 4; ++lane) {
                            const uint32_t select = (mask >> (std::min(cyclePos, 3u) * 8 + lane * 2)) & 3u;
                            if (select == 3) continue;
                            uint32_t value = select == 2 ? col[std::min(cyclePos, 3u)] : row[lane];
                            if (select == 0 && src < sources) {
                                value = source(src, lane);
                                if (format != 15u && (mode == 1 || mode == 2)) value += row[lane];
                                if (format != 15u && (mode == 2 || mode == 3)) row[lane] = value;
                            }
                            expected[dest * 4 + lane] = value;
                        }
                    }
                    memory.processVIF1Data(reinterpret_cast<const uint8_t*>(stream.data()), uint32_t(stream.size() * 4));
                    require(!std::memcmp(memory.getVU1Data(), expected.data(), PS2_VU1_DATA_SIZE) &&
                            !std::memcmp(memory.vif1_regs.row, row.data(), sizeof initialRow),
                            "VIF mask selection lost data/ROW/COL/protection or selective ROW feedback");
                }
}

void gif_fifo_write_test() {
    for (bool masked : {false, true}) {
        PS2Memory memory;
        require(memory.initialize(), "GIF FIFO memory initialization");
        GS gs;
        gs.init(memory.getGSVRAM(), PS2_GS_VRAM_SIZE, &memory.gs());
        gs.writeRegister(GS_REG_BITBLTBUF, 1ull << 48);
        gs.writeRegister(GS_REG_TRXPOS, 0);
        gs.writeRegister(GS_REG_TRXREG, (1ull << 32) | 4);
        gs.writeRegister(GS_REG_TRXDIR, 0);
        std::vector<uint8_t> received;
        GifArbiter arbiter([&](const uint8_t* data, uint32_t bytes) {
            received.insert(received.end(), data, data + bytes);
            gs.processGIFPacket(data, bytes);
        });
        memory.setGifArbiter(&arbiter);
        const uint32_t mask = 0x06008000;
        if (masked) memory.processVIF1Data(reinterpret_cast<const uint8_t*>(&mask), sizeof mask);
        const uint64_t tag[]{0x0800000000008001ull, 0};
        const uint32_t pixels[]{0x11223344, 0x55667788, 0x99AABBCC, 0xDDEEFF00};
        memory.write128(0x10006000, _mm_loadu_si128(reinterpret_cast<const __m128i*>(tag)));
        require(received.empty(), "GIF FIFO dispatched an unfinished image tag");
        memory.write128(0xB0006FF0, _mm_loadu_si128(reinterpret_cast<const __m128i*>(pixels)));
        if (masked) {
            require(received.empty(), "GIF FIFO bypassed the PATH3 mask");
            const uint32_t unmask = 0x06000000;
            memory.processVIF1Data(reinterpret_cast<const uint8_t*>(&unmask), sizeof unmask);
        }
        require(received.size() == 32, "GIF FIFO lost CPU-written image data or its mirrored address");
        for (uint32_t x = 0; x < 4; ++x)
            require(gs.ReadVram(0, 0, 1, x, 0) == pixels[x], "GIF FIFO image did not reach GS local memory");
        require((memory.readIORegister(0x1000E010) & 4) == 0, "PIO GIF writes fabricated a DMA completion");
    }
}

// The GIF masks PATH3 between packets: each MSKPATH3 1->0 lets one EOP packet through, and a VIF1
// transfer that ends unmasked lets the rest through. Black uploads one texture batch per unmask.
void path3_mask_packet_test() {
    PS2Memory memory;
    require(memory.initialize(), "PATH3 mask memory initialization");
    std::vector<uint64_t> received;
    GifArbiter arbiter([&](const uint8_t* data, uint32_t bytes) {
        for (uint32_t offset = 0; offset + 16 <= bytes; offset += 16) {
            uint64_t tag = 0;
            std::memcpy(&tag, data + offset, sizeof tag);
            received.push_back(tag);
        }
    });
    memory.setGifArbiter(&arbiter);
    auto vif = [&](std::initializer_list<uint32_t> commands) {
        const std::vector<uint32_t> words(commands);
        memory.processVIF1Data(reinterpret_cast<const uint8_t*>(words.data()), uint32_t(words.size() * 4));
    };
    auto send = [&](uint32_t packets) {
        std::vector<uint64_t> chain;
        for (uint32_t i = 0; i < packets; ++i) chain.insert(chain.end(), {0x0400000000008000ull | (i << 16), 0});
        memory.submitGifPacket(GifPathId::Path3, reinterpret_cast<const uint8_t*>(chain.data()), uint32_t(chain.size() * 8));
    };
    vif({0x06008000});
    send(3);
    require(received.empty(), "Masked PATH3 packets reached the GS");
    auto fqc = [&] { return (memory.readIORegister(0x10003020u) >> 24) & 0x1Fu; };
    memory.advanceEeTimers(1); // the checkpoint that drops the transient FQC of a kick
    require(fqc() == 3, "GIF_STAT FQC hid the PATH3 packets held by the mask");
    vif({0x06000000, 0x06008000});
    require(received.size() == 1 && received[0] == 0x0400000000008000ull,
            "An unmask released more or less than one PATH3 packet");
    vif({0x06000000, 0x06008000});
    require(received.size() == 2 && received[1] == 0x0400000000018000ull, "PATH3 packets left their order");
    vif({0x06000000});
    require(received.size() == 3, "A transfer left unmasked kept PATH3 packets waiting");
    require(fqc() == 0, "GIF_STAT FQC counted released PATH3 packets");
}

void gif_native_continuation_test() {
    for (bool imageChain : {false, true}) {
        const std::vector<uint64_t> payload = imageChain ? std::vector<uint64_t>{
            0x1000000000000004ull, 0xE,
            1ull << 48, GS_REG_BITBLTBUF, 0, GS_REG_TRXPOS,
            (1ull << 32) | 4, GS_REG_TRXREG, 0, GS_REG_TRXDIR,
            0x0800000000008001ull, 0, 0x1122334455667788ull, 0x99AABBCCDDEEFF00ull
        } : std::vector<uint64_t>{0x1000000000008001ull, 0xE, 0, GS_REG_FINISH};
        constexpr uint32_t address = 0x20000, channel = 0x1000A000;
        for (bool continuation : {false, true}) {
            PS2Memory memory;
            require(memory.initialize(), "Native GIF continuation memory initialization");
            GS gs;
            gs.init(memory.getGSVRAM(), PS2_GS_VRAM_SIZE, &memory.gs());
            GifArbiter arbiter([&](const uint8_t* data, uint32_t bytes) {
                gs.processGIFPacket(data, bytes);
            });
            memory.setGifArbiter(&arbiter);
            std::vector<uint64_t> chain;
            if (imageChain) {
                chain = {0x10000005, 0}; // CNT: transfer registers
                chain.insert(chain.end(), payload.begin(), payload.begin() + 10);
                chain.insert(chain.end(), {0x10000001, 0, payload[10], payload[11], 0x70000001, 0});
                chain.insert(chain.end(), payload.begin() + 12, payload.end());
            } else {
                chain = {0x70000002, 0}; // END: a complete PACKED packet
                chain.insert(chain.end(), payload.begin(), payload.end());
            }
            std::memcpy(memory.getRDRAM() + address, chain.data(), chain.size() * 8);
            memory.writeIORegister(0x1000E000, 1);
            if (continuation) {
                gs.writeRegister(GS_REG_BITBLTBUF, 1ull << 48);
                gs.writeRegister(GS_REG_TRXPOS, 0);
                gs.writeRegister(GS_REG_TRXREG, (1ull << 32) | (payload.size() * 2));
                gs.writeRegister(GS_REG_TRXDIR, 0);
                const uint64_t header[]{0x0800000000008000ull | (payload.size() / 2), 0};
                memory.processGIFPacket(reinterpret_cast<const uint8_t*>(header), sizeof header);
            }
            const bool accepted = imageChain ? memory.tryProcessNativeGifImageUploadChain(gs, address, 0x104) :
                memory.tryProcessNativeGifPackedChain(gs, address, 0x104);
            require(continuation ? !accepted : accepted, continuation ?
                "Native GIF fast path consumed an unfinished IMAGE packet as new tags" :
                "Native GIF positive control was not accepted");
            if (!continuation) continue;
            require((memory.readIORegister(0x1000E010) & 4) == 0, "Declined GIF fast path completed DMA");
            memory.writeIORegister(channel + 0x30, address);
            memory.writeIORegister(channel, 0x104);
            memory.processPendingTransfers();
            ps2vif1worker::sync(memory); // Wait for the VIF/GIF worker before reading GS local memory.
            const auto* pixels = reinterpret_cast<const uint32_t*>(payload.data());
            for (uint32_t i = 0; i < payload.size() * 2; ++i)
                require(gs.ReadVram(0, 0, 1, i, 0) == pixels[i], "GIF continuation did not preserve image bytes");
            require((memory.readIORegister(0x1000E010) & 4) != 0, "GIF continuation did not complete DMA");
        }
    }
}

void vif_image_continuation_test() {
    for (uint32_t fragment : {1u, 4u, 64u}) {
        PS2Memory memory;
        require(memory.initialize(), "VIF image memory initialization");
        GS gs;
        gs.init(memory.getGSVRAM(), PS2_GS_VRAM_SIZE, &memory.gs());
        gs.writeRegister(GS_REG_BITBLTBUF, 1ull << 48); // one 64-pixel row, PSMCT32
        gs.writeRegister(GS_REG_TRXPOS, 0);
        gs.writeRegister(GS_REG_TRXREG, (1ull << 32) | 4);
        gs.writeRegister(GS_REG_TRXDIR, 0);
        std::vector<uint8_t> received;
        memory.setGifPacketCallback([&](const uint8_t* data, uint32_t bytes) {
            received.insert(received.end(), data, data + bytes);
            gs.processGIFPacket(data, bytes);
        });
        const std::array<uint32_t, 12> stream{
            0x50000001u, 0x00008001u, 0x08000000u, 0u, 0u, // DIRECT: IMAGE tag without its data
            0x0700ABCDu, 0x50000001u, // MARK then the next DIRECT; neither is a pixel
            0x11223344u, 0x55667788u, 0x99AABBCCu, 0xDDEEFF00u,
            0x07001234u};
        const auto* bytes = reinterpret_cast<const uint8_t*>(stream.data());
        for (uint32_t offset = 0; offset < sizeof(stream); offset += fragment)
            memory.processVIF1Data(bytes + offset, std::min<uint32_t>(fragment, sizeof(stream) - offset));
        require(received.size() == 48u, "VIF image continuation lost its GIF payload");
        require(std::memcmp(received.data() + 32u, stream.data() + 7u, 16u) == 0,
                "VIFcodes were consumed as texture pixels");
        require(memory.readIORegister(0x10003C30u) == 0x1234u, "VIFcode after image continuation was lost");
        for (uint32_t pixel = 0; pixel < 4; ++pixel)
            require(gs.ReadVram(0, 0, 1, pixel, 0) == stream[7 + pixel],
                    "VIF image continuation reached the callback but not GS local memory");
    }
}

void mfifo_test(uint32_t mode, uint32_t disabled) {
    PS2Memory memory;
    require(memory.initialize(), "MFIFO memory initialization");
    constexpr uint32_t base = 0x20000u, spr = 0x1000D000u;
    const uint32_t drain = mode == 2u ? 0x10009000u : 0x1000A000u;
    std::vector<uint8_t> received;
    memory.setGifPacketCallback([&](const uint8_t *data, uint32_t size) {
        received.insert(received.end(), data, data + size);
    });
    const std::array<uint32_t, 12> stream{
        0x70000002u, 0u, 0u, 0x50000002u, // END with two payload qwords; TTE supplies DIRECT
        0x00008001u, 0x10000000u, 0xEu, 0u, // GIF PACKED, A+D, one loop
        0u, 0u, 0x61u, 0u}; // actual FINISH register packet, not a fabricated completion
    std::memcpy(memory.getScratchpad(), stream.data(), sizeof(stream));
    memory.writeIORegister(0x1000E040u, 0x30u); // 64-byte ring
    memory.writeIORegister(0x1000E050u, base);
    memory.writeIORegister(spr + 0x10u, base + 48u);
    memory.writeIORegister(spr + 0x80u, 0u);
    memory.writeIORegister(drain + 0x30u, base + 48u);
    memory.writeIORegister(0x1000E010u, (1u << 30u) | (1u << 17u) | (1u << 24u));
    memory.writeIORegister(0x1000E000u, (mode << 2u) | (disabled == 1u ? 0u : 1u));
    if (disabled == 2u) memory.writeIORegister(0x1000F590u, 0x10000u);
    memory.writeIORegister(drain, mode == 2u ? 0x145u : 0x105u);
    require((memory.readIORegister(drain) & 0x100u) != 0u, "Empty MFIFO lost its armed consumer");
    memory.writeIORegister(spr + 0x20u, disabled ? 3u : 1u);
    memory.writeIORegister(spr, 0x100u);
    ps2vif1worker::sync(memory);
    if (disabled) {
        require(received.empty(), "Disabled DMAC transferred data");
        if (disabled == 1u) memory.writeIORegister(0x1000E000u, (mode << 2u) | 1u);
        else {
            require(memory.readIORegister(0x1000F520u) & 0x10000u, "D_ENABLER does not reflect pause");
            memory.writeIORegister(0x1000F590u, 0u);
        }
    } else {
        require(received.empty(), "Incomplete MFIFO packet was emitted");
        require(memory.readIORegister(drain + 0x20u) == 2u, "MFIFO did not preserve pending QWC");
        memory.writeIORegister(spr + 0x20u, 2u);
        memory.writeIORegister(spr, 0x100u);
    }
    ps2vif1worker::sync(memory); // the drained bytes and the END run on the VIF1/VU1 thread when it is on
    require(received.size() == 32u && std::memcmp(received.data(), stream.data() + 4u, 32u) == 0,
            "MFIFO wrap/TTE changed the GIF packet");
    require((memory.readIORegister(drain) & 0x100u) == 0u, "END did not complete the consumer");
    require(memory.readIORegister(spr + 0x10u) == base + 32u, "MFIFO producer did not wrap");
    const uint32_t status = memory.readIORegister(0x1000E010u);
    require((status & ((1u << 14u) | (1u << 8u) | (1u << (mode == 2u ? 1u : 2u)))) ==
            ((1u << 14u) | (1u << 8u) | (1u << (mode == 2u ? 1u : 2u))), "MFIFO completion/empty status missing");
    memory.writeIORegister(0x1000E010u, 1u << 14u);
    require(!(memory.readIORegister(0x1000E010u) & (1u << 14u)), "MFIFO empty status is not W1C");
}

// With the VIF1/VU1 thread busy, an MFIFO kick queues behind it instead of waiting. The drain END
// completes after the queued bytes ran, and a DMAC poll meanwhile does not restart the drain.
void mfifo_worker_test() {
    constexpr uint32_t base = 0x20000u, spr = 0x1000D000u, vif = 0x10009000u;
    const uint64_t packet[]{0x1000000000008001ull, 0xE, 0, GS_REG_FINISH};
    std::atomic<bool> entered{false}, release{false};
    GifArbiter arbiter([&](const uint8_t *, uint32_t) {
        entered = true;
        while (!release) std::this_thread::yield();
    });
    PS2Memory memory;
    require(memory.initialize(), "MFIFO worker memory initialization");
    if (!ps2vif1worker::takesMfifo(memory)) return; // inline policy: mfifo_test covers it
    memory.setGifArbiter(&arbiter);
    std::memcpy(memory.getRDRAM() + 0x4000, packet, sizeof packet);
    memory.writeIORegister(0x1000A010, 0x4000);
    memory.writeIORegister(0x1000A020, 2);
    memory.writeIORegister(0x1000A000, 0x101);
    memory.processPendingTransfers();
    std::thread releaser([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        release = true;
    });
    while (!entered) std::this_thread::yield();
    std::array<uint32_t, 12> ring{(1u << 28u) | 1u, 0u, 0u, 0u, 0x0700ABCDu, 0u, 0u, 0u, 0x70000000u, 0u, 0u, 0u};
    std::memcpy(memory.getRDRAM() + base, ring.data(), sizeof(ring));
    memory.writeIORegister(0x1000E040u, 0xF0u);
    memory.writeIORegister(0x1000E050u, base);
    memory.writeIORegister(spr + 0x10u, base + 96u);
    memory.writeIORegister(vif + 0x30u, base);
    memory.writeIORegister(0x1000E000u, 9u);
    memory.writeIORegister(vif, 0x105u);
    const bool queued = !release;
    const bool running = (memory.readIORegister(vif) & 0x100u) && !(memory.readIORegister(0x1000E010u) & 2u) &&
                         memory.vif1_regs.mark != 0xABCDu;
    memory.pollDmaRegisters();
    const bool polledWhileBusy = !release;
    releaser.join();
    ps2vif1worker::sync(memory);
    require(queued && polledWhileBusy, "MFIFO kick or DMAC poll waited for the VIF1/VU1 thread");
    require(running, "MFIFO END completed before its queued bytes ran");
    require(memory.vif1_regs.mark == 0xABCDu && !(memory.readIORegister(vif) & 0x100u) &&
                (memory.readIORegister(0x1000E010u) & 2u) && !(memory.readIORegister(0x1000A000u) & 0x100u),
            "MFIFO drain data, END or the earlier GIF DMA did not complete");
    require(memory.readIORegister(vif + 0x30u) == base + 32u, "MFIFO drain did not stop at its END tag");
    // An END behind a VIF1 interrupt completes the drain only after STC lets the last commands run.
    memory.writeIORegister(0x1000E010u, 2u);
    memory.consumeCompletedDmacCauses();
    ring[4] = 0x80000000u;
    ring[5] = 0x07001234u;
    std::memcpy(memory.getRDRAM() + base, ring.data(), sizeof(ring));
    memory.writeIORegister(vif + 0x30u, base);
    memory.writeIORegister(vif, 0x105u);
    ps2vif1worker::sync(memory);
    const bool held = (memory.readIORegister(0x10003C00u) & 0x200u) && (memory.readIORegister(vif) & 0x100u) &&
                      !(memory.readIORegister(0x1000E010u) & 2u) && memory.vif1_regs.mark == 0xABCDu;
    memory.writeIORegister(0x10003C10u, 8u);
    ps2vif1worker::sync(memory);
    require(held, "MFIFO END completed behind a VIF1 interrupt");
    require(memory.vif1_regs.mark == 0x1234u && !(memory.readIORegister(vif) & 0x100u) &&
                memory.consumeCompletedDmacCauses() == std::vector<uint32_t>{1u},
            "MFIFO END was lost after the VIF1 interrupt");
    ps2vif1worker::shutdown(memory);
}

// Games ask at a vertical blank whether drawing ended and move on if not. While the VIF1/VU1 thread runs the
// transfer the answer must be "no", and asking must not wait for it: that would stop the guest's clock.
void busy_channel_test() {
    for (const bool gif : {false, true}) {
        std::atomic<bool> entered{false}, release{false};
        GifArbiter arbiter([&](const uint8_t *, uint32_t) {
            entered = true;
            while (!release) std::this_thread::yield();
        });
        PS2Memory memory;
        require(memory.initialize(), "Busy channel memory initialization");
        if (!ps2vif1worker::takesMfifo(memory)) return; // transfers run inline: nothing is ever busy
        memory.setGifArbiter(&arbiter);
        const uint32_t channel = gif ? 0x1000A000u : 0x10009000u, cause = gif ? 2u : 1u;
        const uint64_t packet[]{0x1000000000008001ull, 0xE, 0, GS_REG_FINISH};
        const uint32_t direct[]{0u, 0u, 0u, 0x50000002u};
        std::memcpy(memory.getRDRAM() + 0x4000, direct, sizeof direct);
        std::memcpy(memory.getRDRAM() + 0x4010, packet, sizeof packet);
        memory.writeIORegister(channel + 0x10u, gif ? 0x4010u : 0x4000u);
        memory.writeIORegister(channel + 0x20u, gif ? 2u : 3u);
        memory.writeIORegister(channel, 0x101u);
        memory.processPendingTransfers();
        std::thread releaser([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            release = true;
        });
        while (!entered && !release) std::this_thread::yield();
        const bool busy = (memory.readIORegister(channel) & 0x100u) && (memory.readIORegister(channel) & 0x100u);
        const bool vifBusy = (memory.readIORegister(0x10003C00u) & 0x1F000003u) != 0u;
        const bool pendingCause = !(memory.readIORegister(0x1000E010u) & (1u << cause)) &&
                                  memory.consumeCompletedDmacCauses().empty();
        const bool asked = !release;
        releaser.join();
        while (memory.readIORegister(channel) & 0x100u) std::this_thread::yield();
        const bool completed = (memory.readIORegister(0x1000E010u) & (1u << cause)) &&
                               memory.consumeCompletedDmacCauses() == std::vector<uint32_t>{cause};
        const uint32_t vifStat = memory.readIORegister(0x10003C00u);
        ps2vif1worker::shutdown(memory);
        require(busy && pendingCause, "DMA channel looked finished while its transfer was running");
        require(vifBusy != gif, "VIF1_STAT did not follow the VIF1 transfer");
        require(asked, "Reading VIF1 status waited for the VIF1/VU1 thread");
        require(completed, "DMA channel did not complete exactly once after its transfer ran");
        require(!(vifStat & 0x1F000003u), "VIF1_STAT stayed busy after the transfer");
    }
}

// A display list with an interrupt per batch: each STC hands the rest back to the VIF1/VU1 thread and returns.
void interrupted_list_test() {
    std::atomic<bool> entered{false}, release{false}, onEe{false};
    const auto ee = std::this_thread::get_id();
    GifArbiter arbiter([&](const uint8_t *, uint32_t) {
        onEe = std::this_thread::get_id() == ee;
        entered = true;
        while (!release) std::this_thread::yield();
    });
    PS2Memory memory;
    require(memory.initialize(), "Interrupted list memory initialization");
    if (!ps2vif1worker::takesMfifo(memory)) return; // transfers run inline
    memory.setGifArbiter(&arbiter);
    const uint32_t list[]{0x07001111u, 0x80000000u, 0x07002222u, 0x50000002u,
                          0x00008001u, 0x10000000u, 0xEu, 0u, 0u, 0u, GS_REG_FINISH, 0u,
                          0x80000000u, 0x07003333u, 0u, 0u};
    std::memcpy(memory.getRDRAM() + 0x4000, list, sizeof list);
    constexpr uint32_t channel = 0x10009000u, stat = 0x10003C00u, mark = 0x10003C30u, fbrst = 0x10003C10u;
    memory.writeIORegister(channel + 0x10u, 0x4000u);
    memory.writeIORegister(channel + 0x20u, 4u);
    memory.writeIORegister(channel, 0x101u);
    memory.processPendingTransfers();
    const auto stalled = [&] { while (!(memory.readIORegister(stat) & 0x200u)) std::this_thread::yield(); };
    stalled();
    const bool first = memory.readIORegister(mark) == 0x1111u && (memory.readIORegister(channel) & 0x100u) &&
                       (memory.readIORegister(0x1000F000u) & (1u << 5));
    memory.writeIORegister(0x1000F000u, 1u << 5);
    std::thread releaser([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        release = true;
    });
    memory.writeIORegister(mark, 0xFFFFu);
    memory.writeIORegister(fbrst, 8u);
    while (!entered && !release) std::this_thread::yield();
    const bool running = (memory.readIORegister(channel) & 0x100u) && !(memory.readIORegister(stat) & 0xF00u) &&
                         memory.consumeCompletedDmacCauses().empty();
    const bool asked = !release;
    releaser.join();
    stalled();
    const bool second = memory.readIORegister(mark) == 0x2222u && (memory.readIORegister(channel) & 0x100u) &&
                        (memory.readIORegister(0x1000F000u) & (1u << 5)) && memory.consumeCompletedDmacCauses().empty();
    memory.writeIORegister(fbrst, 8u);
    while (memory.readIORegister(channel) & 0x100u) std::this_thread::yield();
    const bool last = memory.readIORegister(mark) == 0x3333u &&
                      memory.consumeCompletedDmacCauses() == std::vector<uint32_t>{1u};
    ps2vif1worker::shutdown(memory);
    require(first && second, "VIF1 list did not stop at each interrupt with its DMA active");
    require(running && asked && !onEe, "STC ran the interrupted VIF1 list on the EE thread");
    require(last, "Interrupted VIF1 list did not finish its DMA exactly once");
}

void dma_chain_test() {
    constexpr uint32_t base = 0x20000u, spr = 0x1000D000u, vif = 0x10009000u;
    for (uint32_t id : {0u, 3u, 4u, 5u, 1u, 2u}) {
        PS2Memory memory;
        require(memory.initialize(), "DMA chain initialization");
        const bool ref = id == 0u || id == 3u || id == 4u;
        const bool scratch = id == 0u;
        const uint32_t mark = 0x0700ABCDu;
        std::array<uint32_t, 24> ring{};
        ring[0] = (id << 28u) | (id == 2u ? 0u : 1u);
        ring[1] = ref ? (scratch ? 0x80000040u : 0x50000u) : base + 64u;
        ring[4] = ref ? 0x70000000u : mark;
        ring[8] = 0x70000000u;
        ring[16] = id == 5u ? 0x60000000u : 0x70000000u;
        std::memcpy(memory.getRDRAM() + base, ring.data(), sizeof(ring));
        if (ref) {
            auto *destination = scratch ? memory.getScratchpad() + 64u : memory.getRDRAM() + 0x50000u;
            std::memset(destination, 0, 16u);
            std::memcpy(destination + 12u, &mark, 4u);
        }
        memory.writeIORegister(0x1000E040u, 0xF0u);
        memory.writeIORegister(0x1000E050u, base);
        memory.writeIORegister(spr + 0x10u, base + (ref ? (id == 0u ? 16u : 32u) : 96u));
        memory.writeIORegister(vif + 0x30u, base);
        memory.writeIORegister(0x1000E000u, 9u);
        memory.writeIORegister(vif, 0x105u);
        ps2vif1worker::sync(memory);
        require(!(memory.readIORegister(vif) & 0x100u), "MFIFO chain did not complete");
        require(((memory.readIORegister(vif) >> 4u) & 3u) == 0u, "CALL/RET left its address stack active");
        if (id != 2u) require(memory.readIORegister(0x10003C30u) == 0xABCDu, "MFIFO reference/inline data missing");
        if (scratch) require(memory.readIORegister(vif + 0x10u) == 0x80000050u, "Scratchpad MADR lost its hardware selector");
        if (id == 5u) require(memory.readIORegister(vif + 0x40u) == base + 32u, "MFIFO CALL return address");
    }
    PS2Memory normal;
    require(normal.initialize(), "Normal DMA initialization");
    normal.readIORegister(spr); // Must not create a disabled D_CTRL while reading status.
    require(normal.readIORegister(0x1000E000u) == 1u, "Guest sees a disabled DMAC at ELF entry");
    normal.writeIORegister(0x1000E000u, 0x101u);
    require(normal.readIORegister(0x1000E000u) == 0x101u, "D_CTRL RELE was cleared as a channel STR");
    const uint32_t value = 0x12345678u;
    std::memcpy(normal.getScratchpad(), &value, 4u);
    normal.writeIORegister(spr + 0x10u, 0x50000u);
    normal.writeIORegister(spr + 0x20u, 1u);
    normal.writeIORegister(spr, 0x100u);
    require(normal.read32(0x50000u) == value, "Normal scratchpad DMA regressed");
}

void dma_resume_test() {
    PS2Memory memory;
    require(memory.initialize(), "Resume memory initialization");
    constexpr uint32_t base = 0x20000u, spr = 0x1000D000u, vif = 0x10009000u;
    memory.writeIORegister(0x1000E040u, 0xF0u);
    memory.writeIORegister(0x1000E050u, base);
    memory.writeIORegister(spr + 0x10u, base);
    memory.writeIORegister(0x1000E000u, 9u);
    memory.write32(0x50000u, 0x0700ABCDu);
    memory.writeIORegister(vif + 0x10u, 0x50000u);
    memory.writeIORegister(vif + 0x20u, 0xFFFF0001u);
    memory.writeIORegister(vif + 0x30u, base);
    memory.writeIORegister(vif, 0x105u); // resumed REFE, no new tag to fetch
    ps2vif1worker::sync(memory);
    require(!(memory.readIORegister(vif) & 0x100u) && memory.readIORegister(vif + 0x20u) == 0u,
            "Resumed REFE did not complete");
    require(memory.readIORegister(0x10003C30u) == 0xABCDu, "Resumed REFE payload missing");

    const std::array<uint32_t, 16> ring{
        0x90000001u, 0u, 0u, 0u, 0x0700ABCDu, 0u, 0u, 0u,
        0x70000001u, 0u, 0u, 0u, 0x07001234u, 0u, 0u, 0u};
    std::memcpy(memory.getRDRAM() + base, ring.data(), sizeof(ring));
    memory.writeIORegister(spr + 0x10u, base + 64u);
    memory.writeIORegister(vif + 0x30u, base);
    memory.writeIORegister(vif, 0x185u); // TIE stops after the first tag's payload
    ps2vif1worker::sync(memory);
    require(!(memory.readIORegister(vif) & 0x100u) && memory.readIORegister(0x10003C30u) == 0xABCDu,
            "Tag IRQ/TIE did not stop at its payload boundary");
    require(memory.readIORegister(vif + 0x30u) == base + 32u, "CNT did not advance TADR with its payload");
}

// A finished VIF0, VIF1 or GIF transfer leaves MADR just past the last data moved. A completion handler can take the
// list that ended from it, as the display list ring of SWAT: Global Strike Team does.
void finished_transfer_madr_test() {
    constexpr uint32_t base = 0x40000u, data = 0x50000u;
    for (const uint32_t channel : {0x10008000u, 0x10009000u, 0x1000A000u}) {
        const auto run = [&](std::array<uint32_t, 8> list, uint32_t chcr, uint32_t madr, uint32_t qwc) {
            PS2Memory memory;
            require(memory.initialize(), "Finished DMA initialization");
            memory.setGifPacketCallback([](const uint8_t *, uint32_t) {});
            std::memcpy(memory.getRDRAM() + base, list.data(), sizeof(list));
            memory.writeIORegister(channel + 0x10u, madr);
            memory.writeIORegister(channel + 0x20u, qwc);
            memory.writeIORegister(channel + 0x30u, base);
            memory.writeIORegister(channel, chcr);
            ps2vif1worker::sync(memory);
            memory.processPendingTransfers();
            require(!(memory.readIORegister(channel) & 0x100u), "Finished DMA left STR set");
            return memory.readIORegister(channel + 0x10u);
        };
        require(run({0x10000000u, 0u, 0u, 0u, 0x70000000u, 0u, 0u, 0u}, 0x105u, 0u, 0u) == base + 32u,
                "END without data did not leave MADR after its tag");
        require(run({0x70000001u, 0u, 0u, 0u, 0u, 0u, 0u, 0u}, 0x105u, 0u, 0u) == base + 32u,
                "END did not leave MADR after its data");
        require(run({0x00000002u, data, 0u, 0u, 0u, 0u, 0u, 0u}, 0x105u, 0u, 0u) == data + 32u,
                "REFE did not leave MADR after the data it refers to");
        require(run({0x00000001u, 0x80003FF0u, 0u, 0u, 0u, 0u, 0u, 0u}, 0x105u, 0u, 0u) == 0x80000000u,
                "MADR did not wrap inside the scratchpad");
        require(run({}, 0x101u, data, 3u) == data + 48u, "Normal DMA did not advance MADR");
    }
}

void spr_destination_chain_test() {
    constexpr uint32_t spr = 0x1000D000u;
    for (const bool tie : {false, true}) {
        PS2Memory memory;
        require(memory.initialize(), "fromSPR chain initialization");
        uint8_t *scratch = memory.getScratchpad();
        const auto put = [&](uint32_t offset, uint32_t lo, uint32_t hi) {
            const uint32_t words[4]{lo, hi, 0u, 0u};
            std::memcpy(scratch + offset, words, sizeof(words));
        };
        put(0x3FF0u, 0x10000001u, 0x50000u); // CNT at the SPR end: payload wraps to SADR 0
        put(0x0000u, 0xA1u, 0u);
        put(0x0010u, 0x80000001u, 0x60000u); // CNTS with IRQ
        put(0x0020u, 0xB2u, 0u);
        put(0x0030u, 0x70000001u, 0x70000u); // END
        put(0x0040u, 0xC3u, 0u);
        memory.writeIORegister(0x1000E000u, 0x21u); // DMAE, STS (bits 4-5) = fromSPR
        memory.writeIORegister(spr + 0x80u, 0x3FF0u);
        memory.writeIORegister(spr + 0x20u, 0u);
        memory.writeIORegister(spr, tie ? 0x184u : 0x104u);
        require(!(memory.readIORegister(spr) & 0x100u), "fromSPR destination chain left STR set");
        require(memory.readIORegister(0x1000E010u) & (1u << 8u), "fromSPR destination chain raised no D_STAT");
        require(memory.read32(0x50000u) == 0xA1u && memory.read32(0x60000u) == 0xB2u, "fromSPR chain payload missing");
        require(memory.readIORegister(0x1000E020u) == 0x60010u, "CNTS did not update D_STADR");
        require(memory.read32(0x70000u) == (tie ? 0u : 0xC3u), "TIE+IRQ did not stop the fromSPR chain");
        require(memory.readIORegister(spr + 0x80u) == (tie ? 0x30u : 0x50u), "fromSPR chain SADR");
        require((memory.readIORegister(spr) >> 28u) == (tie ? 8u : 7u), "fromSPR chain CHCR tag");
    }
}

void spr_interleave_test() {
    // DMAC MOD=2 moves D_SQWC.TQWC quadwords, then skips D_SQWC.SQWC in main memory; Killzone de-interleaves
    // its ADPCM stream channels with toSPR this way before the SPU2 upload.
    PS2Memory memory;
    require(memory.initialize(), "SPR interleave initialization");
    uint8_t *ram = memory.getRDRAM(), *scratch = memory.getScratchpad();
    for (uint32_t i = 0; i < 0x200u; ++i) ram[0x30000u + i] = static_cast<uint8_t>(i / 16u);
    memory.writeIORegister(0x1000E030u, (2u << 16u) | 3u);
    memory.writeIORegister(0x1000D410u, 0x30000u);
    memory.writeIORegister(0x1000D480u, 0x100u);
    memory.writeIORegister(0x1000D420u, 6u);
    memory.writeIORegister(0x1000D400u, 0x108u);
    const uint8_t gathered[6]{0u, 1u, 5u, 6u, 10u, 11u};
    for (uint32_t q = 0; q < 6u; ++q)
        require(scratch[0x100u + q * 16u] == gathered[q] && scratch[0x10Fu + q * 16u] == gathered[q],
                "toSPR interleave gathered the wrong quadwords");
    require(memory.readIORegister(0x1000D410u) == 0x300F0u && memory.readIORegister(0x1000D480u) == 0x160u,
            "toSPR interleave left the wrong MADR/SADR");
    require(!(memory.readIORegister(0x1000D400u) & 0x100u) && (memory.readIORegister(0x1000E010u) & (1u << 9u)),
            "toSPR interleave did not complete");

    memory.writeIORegister(0x1000E000u, 0x21u); // DMAE, STS = fromSPR
    memory.writeIORegister(0x1000E030u, (1u << 16u) | 2u);
    std::memset(ram + 0x40000u, 0xEE, 0xC0u);
    memory.writeIORegister(0x1000D010u, 0x40000u);
    memory.writeIORegister(0x1000D080u, 0x100u);
    memory.writeIORegister(0x1000D020u, 4u);
    memory.writeIORegister(0x1000D000u, 0x108u);
    for (uint32_t q = 0; q < 12u; ++q)
        require(ram[0x40000u + q * 16u] == (q % 3u ? 0xEEu : gathered[q / 3u]), "fromSPR interleave scattered the wrong quadwords");
    require(memory.readIORegister(0x1000D010u) == 0x400C0u && memory.readIORegister(0x1000E020u) == 0x400C0u,
            "fromSPR interleave left the wrong MADR/D_STADR");
}

void transfer_lifetime_test() {
    alignas(PS2Memory) std::array<unsigned char, sizeof(PS2Memory)> storage{};
    auto *memory = new (storage.data()) PS2Memory;
    require(memory->initialize(), "First transfer lifetime initialization");
    const uint32_t row = 0x30000000u;
    memory->processVIF1Data(reinterpret_cast<const uint8_t *>(&row), 4u);
    memory->~PS2Memory();
    memory = new (storage.data()) PS2Memory;
    require(memory->initialize(), "Reused transfer lifetime initialization");
    const uint32_t mark = 0x07004321u;
    memory->processVIF1Data(reinterpret_cast<const uint8_t *>(&mark), 4u);
    require(memory->readIORegister(0x10003C30u) == 0x4321u,
            "Reused memory address retained previous transfer state");
    memory->~PS2Memory();
}

void cop0_count_test() {
    auto owner = std::make_unique<PS2Runtime>();
    auto &runtime = *owner;
    require(runtime.memory().initialize(), "Count memory initialization");
    R5900Context context;
    context.cop0_count = 7u;
    auto &scheduler = runtime.eeScheduler();
    scheduler.reset(runtime.memory().getRDRAM(), context);
    require(runtime.readCop0Count() == 7u, "Count lost its initial value");
    scheduler.accountCycles(18810u);
    require(runtime.readCop0Count() == 18817u, "Count did not advance with EE cycles");
    runtime.writeCop0Count(0xFFFFFFF0u);
    scheduler.accountCycles(32u);
    require(runtime.readCop0Count() == 16u, "Count write/rollover differs");
    auto other = std::make_unique<PS2Runtime>();
    other->writeCop0Count(123u);
    require(other->readCop0Count() == 123u && runtime.readCop0Count() == 16u,
            "Independent consoles share Count state");
    scheduler.reset(runtime.memory().getRDRAM(), context);
    require(runtime.readCop0Count() == 7u, "Scheduler reset retained Count offset");
}

// A microprogram runs until its E bit, however long it takes.
void long_microprogram_test() {
    auto runtime = std::make_unique<PS2Runtime>();
    auto& memory = runtime->memory();
    require(memory.initialize() && runtime->syncCoreSubsystems(), "Long microprogram fixture initialization");
    constexpr uint32_t nop = 0x8000033c;
    const uint32_t program[]{
        0x11e107ff, // IADDIU vi1, vi0, 0x7fff
        0x12010801, // ISUBIU vi1, vi1, 1
        nop,
        0x520107fd, // IBNE vi1, vi0, back to the ISUBIU: 131,068 cycles in all
        nop,
        0x10020055, // IADDIU vi2, vi0, 0x55
        0x0b020000, // ISW.x vi2, 0(vi0)
        nop,        // E bit
        nop};
    for (const uint32_t base : {uint32_t(PS2_VU0_CODE_BASE), uint32_t(PS2_VU1_CODE_BASE)})
        for (uint32_t index = 0; index < std::size(program); ++index)
            memory.write64(base + index * 8u, (uint64_t(index == 7u ? 0x400002ffu : 0x000002ffu) << 32) | program[index]);
    R5900Context context{};
    runtime->vu0StartMicroProgram(memory.getRDRAM(), &context, 0u);
    memory.startVu1(0u);
    ps2vif1worker::sync(memory);
    uint32_t vu0 = 0, vu1 = 0;
    std::memcpy(&vu0, memory.getVU0Data(), 4u);
    std::memcpy(&vu1, memory.getVU1Data(), 4u);
    require(vu0 == 0x55u, "A long VU0 microprogram was cut before its end");
    require(vu1 == 0x55u, "A long VU1 microprogram was cut before its end");
}

void vu0_call_state_test() {
    auto runtime = std::make_unique<PS2Runtime>();
    auto& memory = runtime->memory();
    require(memory.initialize() && runtime->syncCoreSubsystems(), "VU0 call fixture initialization");
    const std::vector<uint8_t> vu1(PS2_VU1_DATA_SIZE, 0xa5);
    std::memcpy(memory.getVU1Data(), vu1.data(), vu1.size());
    constexpr uint32_t lowerNop = 0x8000033c, upperNop = 0x000002ff;
    const auto pair = [&](uint32_t pc, uint32_t lower, uint32_t upper = 0x000002ffu) {
        memory.write64(PS2_VU0_CODE_BASE + pc, (uint64_t(upper) << 32) | lower);
    };
    const float input[]{1.0f, -2.0f, 0.5f, 4.0f};
    const float doubled[]{2.0f, -4.0f, 1.0f, 8.0f};
    R5900Context seed{};
    seed.vi[0] = 0x7fff; // Architectural VI0 must still read as zero.
    seed.vi[1] = 0x1234;
    seed.vu0_q = 2.25f;
    seed.vu0_p = 1.25f;
    seed.vu0_i = 3.5f;
    seed.vu0_acc = _mm_set_ps(4.0f, 3.0f, 2.0f, 1.0f);
    seed.vu0_vf[3] = _mm_set_ps(-4.0f, 0.75f, -2.5f, 6.0f);
    seed.vu0_status = 0xb80;
    seed.vu0_clip_flags = 0x123456;
    seed.vu0_r = _mm_castsi128_ps(_mm_set1_epi32(0x3fc00000));
    R5900Context first{};
    uint64_t firstCycles = 0;
    auto oracle = std::make_unique<VU1Interpreter>(VU1Interpreter::Unit::VU0);
    const int rounding = std::fegetround();
    for (unsigned repeat = 0; repeat < 8; ++repeat) {
        pair(0, 0x01e10004); // LQ.xyzw vf1, 4(vi0).
        pair(8, lowerNop, 0x01e108a8); // ADD.xyzw vf2, vf1, vf1.
        pair(16, 0x03e01005); // SQ.xyzw vf2, 5(vi0).
        pair(24, lowerNop, upperNop | 0x40000000);
        pair(32, lowerNop);
        std::memcpy(memory.getVU0Data() + 64, input, sizeof input);
        std::memset(memory.getVU0Data() + 80, 0xa5, sizeof doubled);
        auto context = seed;
        oracle->reset();
        auto& expected = oracle->state();
        expected.vi[1] = seed.vi[1];
        expected.q = seed.vu0_q;
        expected.p = seed.vu0_p;
        expected.i = seed.vu0_i;
        _mm_storeu_ps(expected.acc, seed.vu0_acc);
        _mm_storeu_ps(expected.vf[3], seed.vu0_vf[3]);
        expected.status = seed.vu0_status;
        expected.r = 0x3fc00000;
        expected.clip = seed.vu0_clip_flags;
        oracle->execute(memory.getVU0Code(), PS2_VU0_CODE_SIZE, memory.getVU0Data(), PS2_VU0_DATA_SIZE,
                        runtime->gs(), &memory, 0, 0, 0, 4096);
        std::memset(memory.getVU0Data() + 80, 0xa5, sizeof doubled);
        runtime->executeVU0Microprogram(memory.getRDRAM(), &context, 0);
        if (std::memcmp(memory.getVU0Data() + 80, doubled, sizeof doubled) || context.vi[0] != 0 ||
            context.vu0_q != seed.vu0_q || context.vu0_i != seed.vu0_i || context.vu0_clip_flags != seed.vu0_clip_flags)
            std::cerr << "VU0 import/output memory=" << !std::memcmp(memory.getVU0Data() + 80, doubled, sizeof doubled)
                      << " vi0=" << context.vi[0] << " q=" << context.vu0_q << " i=" << context.vu0_i
                      << " clip=" << context.vu0_clip_flags << " expected=" << seed.vu0_clip_flags << '\n';
        require(!std::memcmp(memory.getVU0Data() + 80, doubled, sizeof doubled) && context.vi[0] == 0 &&
                context.vu0_q == seed.vu0_q && context.vu0_p == seed.vu0_p && context.vu0_i == seed.vu0_i &&
                context.vu0_clip_flags == seed.vu0_clip_flags, "VU0 call lost memory or imported registers");
        const auto& actual = runtime->vu0().state();
        if (actual.pc != expected.pc || actual.mac != expected.mac || actual.status != expected.status ||
            actual.cycles != expected.cycles)
            std::cerr << "VU0 actual/expected pc=" << actual.pc << '/' << expected.pc << " mac=" << actual.mac << '/'
                      << expected.mac << " status=" << actual.status << '/' << expected.status << " cycles="
                      << actual.cycles << '/' << expected.cycles << '\n';
        require(actual.pc == expected.pc && actual.mac == expected.mac && actual.status == expected.status &&
                actual.cycles == expected.cycles && actual.q == expected.q && actual.p == expected.p &&
                actual.i == expected.i && actual.r == expected.r && actual.clip == expected.clip &&
                !std::memcmp(actual.vf, expected.vf, sizeof actual.vf) &&
                !std::memcmp(actual.vi, expected.vi, sizeof actual.vi) &&
                !std::memcmp(actual.acc, expected.acc, sizeof actual.acc),
                "VU0 call differs from the interpreter's registers, flags or cycles");
        if (repeat == 0) { first = context; firstCycles = runtime->vu0().state().cycles; }
        else require(!std::memcmp(&context, &first, sizeof context) && runtime->vu0().state().cycles == firstCycles,
                     "VU0 call retained another microprogram's state or changed cycle timing");
        for (uint32_t value : {0x55u, 0x66u}) {
            pair(0, 0x10010000u | value, upperNop | 0x40000000); // IADDIU vi1, vi0, value; E.
            pair(8, lowerNop);
            context = seed;
            runtime->executeVU0Microprogram(memory.getRDRAM(), &context, 0);
            require(context.vi[1] == value, "VU0 reused stale microcode after invalidation");
        }
        for (const bool debug : {false, true}) {
            const uint32_t flag = debug ? 0x10000000u : 0x08000000u;
            pair(0, 0x10010007, upperNop | flag);
            pair(8, 0x10020009, upperNop | 0x40000000);
            pair(16, lowerNop);
            context = seed;
            runtime->executeVU0Microprogram(memory.getRDRAM(), &context, 0);
            require(context.vi[1] == 7 && context.vi[2] == 9,
                    "VU0 stopped on a disabled D/T bit");
            context = seed;
            context.vu0_fbrst = debug ? 4u : 8u;
            runtime->executeVU0Microprogram(memory.getRDRAM(), &context, 0);
            require(context.vi[1] == 7 && context.vi[2] == 0 && context.vu0_tpc == 8 &&
                    (context.vu0_vpu_stat & (debug ? 2u : 4u)),
                    "VU0 D/T-bit stop crossed its architectural boundary");
            runtime->executeVU0Microprogram(memory.getRDRAM(), &context, context.vu0_tpc);
            require(context.vi[2] == 9, "VU0 did not resume after a D/T-bit stop");
        }
    }
    {
        auto runExtreme = [&](uint32_t upper, uint32_t expected) {
            pair(0, lowerNop, upper);
            pair(8, lowerNop);
            auto context = seed;
            context.vu0_vf[1] = _mm_castsi128_ps(_mm_set1_epi32(0x7fc00001));
            context.vu0_vf[2] = _mm_set1_ps(1.f);
            runtime->executeVU0Microprogram(memory.getRDRAM(), &context, 0);
            require(uint32_t(_mm_cvtsi128_si32(_mm_castps_si128(context.vu0_vf[3]))) == expected,
                    "VU0 extreme lost raw bits or ran stale microcode");
        };
        runExtreme(0x41e208eb, 0x7fc00001);
        runExtreme(0x41e208ef, 0x3f800000);
    }
    require(std::fegetround() == rounding && !std::memcmp(memory.getVU1Data(), vu1.data(), vu1.size()),
            "VU0 execution changed host rounding or VU1 memory");
}

void disconnected_usb_test() {
    using namespace ps2x::iop::detail;
    IopMemory memory;
    IopUsbd usb(memory);
    IopCpuState cpu;
    cpu.gpr[28] = 0x76543210u;
    require(!usb.dispatchImport(4u, cpu), "Unloaded USB service accepted an import");
    usb.setActive(true);
    const auto call = [&](uint16_t ordinal, uint32_t argument) {
        cpu.gpr[4] = argument;
        require(usb.dispatchImport(ordinal, cpu), "USB contract import missing");
        return cpu.gpr[2];
    };
    constexpr uint32_t first = 0x1000u, second = 0x1040u;
    memory.write32(first + 8u, 0x400u);
    memory.write32(second + 8u, 0x400u);
    require(call(4u, 0u) == 0x104u && call(4u, IopMemory::RamSize - 4u) == 0x104u,
            "Invalid USB driver was accepted");
    require(call(4u, first) == 0u && memory.read32(first + 44u) == cpu.gpr[28], "USB driver GP lost");
    require(call(4u, first) == 0x121u, "Duplicate USB driver was accepted");
    require(call(4u, second) == 0u, "Second USB driver registration failed");
    require(memory.read32(first) == second && memory.read32(second + 4u) == first,
            "USB driver list differs");
    require(call(5u, first) == 0u && memory.read32(second + 4u) == 0u, "USB driver unlink failed");
    require(call(5u, first) == 0x104u, "Absent USB driver unregister succeeded");
    for (uint16_t ordinal : {6u, 8u}) require(call(ordinal, 1u) == 0u, "USB reported an attached device");
    for (uint16_t ordinal : {7u, 13u, 17u}) require(call(ordinal, 1u) == 0x101u, "USB accepted absent device");
    for (uint16_t ordinal : {9u, 12u}) require(call(ordinal, 1u) == 0xFFFFFFFFu, "USB opened an absent endpoint");
    memory.write32(0x800u, 0x12345678u);
    cpu.gpr[5] = 0x800u;
    for (uint16_t ordinal : {10u, 11u, 18u}) require(call(ordinal, 1u) == 0x102u, "USB accepted absent pipe");
    require(memory.read32(0x800u) == 0x12345678u, "Rejected USB transfer changed its payload");
    require(call(14u, first) == 0x131u, "Unsupported USB operation reported success");
    require(!usb.dispatchImport(99u, cpu), "Unknown USB import was hidden");
    usb.setActive(false);
    require(!usb.dispatchImport(4u, cpu), "Stopped USB service accepted an import");
    usb.setActive(true);
    require(call(4u, second) == 0u, "USB reload retained driver registry");
}

void yield_at_entry(uint8_t *, R5900Context *context, PS2Runtime *runtime) {
    runtime->postEeEvent(EeEvent{EeEventType::ExternalWake, 0u, 0u});
    require(runtime->eeCheckpointDue(), "Synthetic entry loop did not yield");
    context->pc = 0x1000u;
}

void jump_to_entry(uint8_t *ram, R5900Context *context, PS2Runtime *runtime) {
    (void)runtime->dispatchGuestBranch(ram, context, 0x1000u, 0x1004u, 0u,
                                     PS2Runtime::GuestBranchKind::DirectJump, "Synthetic tail jump");
}

void legacy_entry(uint8_t *, R5900Context *, PS2Runtime *) {}

// A chain of functions that each end in a jump to the next; the last one returns to $ra.
uint32_t tail_chain_calls = 0u;
uintptr_t tail_chain_low = 0u, tail_chain_high = 0u;
void tail_chain(uint8_t *ram, R5900Context *context, PS2Runtime *runtime) {
    const uintptr_t frame = reinterpret_cast<uintptr_t>(&ram);
    tail_chain_low = tail_chain_calls ? std::min(tail_chain_low, frame) : frame;
    tail_chain_high = tail_chain_calls ? std::max(tail_chain_high, frame) : frame;
    if (++tail_chain_calls == 1000u) {
        context->pc = 0x2008u;
        return;
    }
    const uint32_t target = context->pc == 0x1000u ? 0x1010u : 0x1000u;
    require(!runtime->dispatchGuestBranch(ram, context, target, 0x1008u, 0u,
                                          PS2Runtime::GuestBranchKind::DirectJump, "Synthetic tail chain"),
            "A jump out of a function ran on inside it");
}

void tail_chain_yield(uint8_t *ram, R5900Context *context, PS2Runtime *runtime) {
    runtime->postEeEvent(EeEvent{EeEventType::ExternalWake, 0u, 0u});
    (void)runtime->dispatchGuestBranch(ram, context, 0x1010u, 0x1008u, 0u,
                                     PS2Runtime::GuestBranchKind::DirectJump, "Synthetic interrupted jump");
}

void yield_at_recursive_return(uint8_t *, R5900Context *context, PS2Runtime *runtime) {
    runtime->postEeEvent(EeEvent{EeEventType::ExternalWake, 0u, 0u});
    require(runtime->eeCheckpointDue(), "Synthetic recursive frame did not yield");
    // A deeper recursive frame can pause at the same numeric PC as its caller's return site.
    context->pc = 0x2008u;
}

void dispatcher_resume_test() {
    auto runtime = std::make_unique<PS2Runtime>();
    require(runtime->memory().initialize(), "Dispatcher memory initialization");
    R5900Context context;
    const auto invoke = [&](PS2Runtime::RecompiledFunction function) {
        runtime->eeScheduler().reset(runtime->memory().getRDRAM(), context);
        g_ps2RecompiledFunctionTable[0x1000u >> 2u] = function;
        return runtime->dispatchGuestBranch(runtime->memory().getRDRAM(), &context, 0x1000u, 0x2000u, 0x2008u,
                                             PS2Runtime::GuestBranchKind::DirectCall, "Synthetic entry call");
    };
    require(!invoke(yield_at_entry) && context.pc == 0x1000u,
            "Yield at callee entry was mistaken for a completed call");
    require(!invoke(jump_to_entry) && context.pc == 0x1000u,
            "Tail jump at callee entry was mistaken for a completed call");
    require(!invoke(yield_at_recursive_return) && context.pc == 0x2008u,
            "Yield in a deeper frame was mistaken for its caller's return");
    require(invoke(legacy_entry) && context.pc == 0x2008u,
            "Legacy handler without a transfer lost its return convention");

    // The caller's native frame survives its callee's tail jumps, on a stack that does not grow with them.
    g_ps2RecompiledFunctionTable[0x1010u >> 2u] = tail_chain;
    tail_chain_calls = 0u;
    require(invoke(tail_chain) && context.pc == 0x2008u && tail_chain_calls == 1000u,
            "A callee that ended in a tail jump did not return to its caller");
    require(tail_chain_low == tail_chain_high, "Tail jumps grew the native stack");
    tail_chain_calls = 0u;
    require(!invoke(tail_chain_yield) && context.pc == 0x1010u && tail_chain_calls == 0u,
            "A due event did not stop at a tail jump");
    // The generated code's call form.
    runtime->eeScheduler().reset(runtime->memory().getRDRAM(), context);
    g_ps2RecompiledFunctionTable[0x1000u >> 2u] = tail_chain;
    require(runtime->dispatchGuestBranch(runtime->memory().getRDRAM(), &context, 0x1000u, 0x2008u) &&
            context.pc == 0x2008u && tail_chain_calls == 1000u, "The short call form lost its callee's return");
    g_ps2RecompiledFunctionTable[0x1000u >> 2u] = g_ps2RecompiledFunctionTable[0x1010u >> 2u] = nullptr;
}

// Generated code reaches RAM inline and everything else out of line; both must see the same bytes.
void guest_access_test() {
    auto console = std::make_unique<PS2Runtime>();
    PS2Runtime *runtime = console.get();
    require(runtime->memory().initialize(), "Guest access memory initialization");
    uint8_t *rdram = runtime->memory().getRDRAM();
    R5900Context context;
    R5900Context *ctx = &context;
    const auto word = [&](uint32_t address) {
        uint32_t value = 0u;
        std::memcpy(&value, rdram + address, sizeof(value));
        return value;
    };
    // Cached, uncached, and uncached accelerated addresses name the same RAM.
    for (const uint32_t mirror : {0x00000000u, 0x20000000u, 0x30000000u}) {
        const uint32_t at = 0x4000u | mirror;
        WRITE32(at, 0x11223344u + mirror);
        WRITE64(at + 8u, 0x0102030405060708ull + mirror);
        WRITE128(at + 16u, _mm_set_epi32(4, 3, 2, static_cast<int>(mirror)));
        WRITE16(at + 4u, 0xBEEFu);
        WRITE8(at + 7u, 0x5Au);
        require(word(0x4000u) == 0x11223344u + mirror && READ32(at) == word(0x4000u) && READ32(0x4000u) == word(0x4000u) &&
                READ64(at + 8u) == 0x0102030405060708ull + mirror && READ16(at + 4u) == 0xBEEFu && READ8(at + 7u) == 0x5Au &&
                word(0x4010u) == mirror && word(0x401Cu) == 4u &&
                static_cast<uint32_t>(_mm_extract_epi32(READ128(at + 16u), 2)) == 3u, "A RAM mirror lost a guest access");
    }
    // LQ and SQ ignore the low address bits.
    WRITE128(0x402Bu, _mm_set1_epi32(77));
    require(word(0x4020u) == 77u && word(0x402Cu) == 77u && word(0x4030u) == 0u &&
            _mm_cvtsi128_si32(READ128(0x4027u)) == 77, "A quadword access kept its low address bits");
    // Scratchpad is another memory at every size.
    WRITE32(0x70000010u, 0xCAFEF00Du);
    WRITE128(0x70000020u, _mm_set1_epi32(9));
    require(READ32(0x70000010u) == 0xCAFEF00Du && READ8(0x70000013u) == 0xCAu &&
            _mm_cvtsi128_si32(READ128(0x70000020u)) == 9 && word(0x10u) != 0xCAFEF00Du, "Scratchpad access reached RAM");
    // Constants the loader rewrites are read from the code in RAM.
    const uint32_t instruction = 0x3C04A5B6u;
    std::memcpy(rdram + 0x5000u, &instruction, sizeof(instruction));
    require(static_cast<uint16_t>(PS2_CODE_FIELD(0x5000u)) == 0xA5B6u, "A relocated constant was not read from RAM");
}

// A thread entry the recompiler missed is reported for learning, not silently refused.
void missing_thread_entry_test() {
    auto runtime = std::make_unique<PS2Runtime>();
    require(runtime->memory().initialize(), "Thread entry fixture RAM initialization");
    uint8_t* ram = runtime->memory().getRDRAM();
    auto& context = runtime->cpu();
    runtime->eeScheduler().reset(ram, context);
    constexpr uint32_t param = 0x8000, entry = 0x123450;
    const uint32_t words[9] = {0, entry, 0x9000, 0x1000, 0, 3, 3, 0, 0};
    std::memcpy(ram + param, words, sizeof(words));
    const auto call = [&](uint32_t syscall, uint32_t a0, uint32_t a1) {
        context.pc = 0x100100;
        context.r[4] = _mm_set_epi32(0, 0, 0, static_cast<int>(a0));
        context.r[5] = _mm_set_epi32(0, 0, 0, static_cast<int>(a1));
        ps2_syscalls::dispatchNumericSyscall(syscall, ram, &context, runtime.get());
        return static_cast<int32_t>(_mm_extract_epi32(context.r[2], 0));
    };
    const int id = call(0x20, param, 0);
    require(id > 0 && !runtime->hasFunction(entry), "Thread fixture was not created without a native entry");
    std::ostringstream report;
    auto* const previous = std::cerr.rdbuf(report.rdbuf());
    const int started = call(0x22, static_cast<uint32_t>(id), 0x77);
    std::cerr.rdbuf(previous);
    require(started < 0 && context.pc == 0x100100, "Missing thread entry changed the caller or started");
    require(report.str().find("[guest-branch:missing-target]") != std::string::npos &&
            report.str().find("target=0x123450") != std::string::npos,
            "StartThread did not report the missing entry for learning");
}

void unsupported_exec_test() {
    auto runtime = std::make_unique<PS2Runtime>();
    auto& context = runtime->cpu();
    context.pc = 0x100100;
    const std::array<uint32_t, 4> arguments{0x200000, 0x3456, 3, 0x1000};
    for (unsigned i = 0; i < arguments.size(); ++i) context.r[4 + i] = _mm_set_epi32(0, 0, 0, arguments[i]);
    const auto original = context;
    for (const auto syscall : {6u, 7u}) {
        bool stopped = false;
        try {
            ps2_syscalls::dispatchNumericSyscall(syscall, runtime->memory().getRDRAM(), &context, runtime.get());
        } catch (const GuestExecutableRequest& error) {
            require(error.syscall == syscall && error.sourcePc == original.pc,
                    "Executable request lost its operation or source PC");
            require(error.arguments == arguments, "Executable request lost its arguments");
            stopped = std::string_view(error.what()).find("[guest-exec:unsupported]") != std::string_view::npos;
        }
        require(stopped, "Unimplemented executable handoff returned success");
        require(std::memcmp(&context, &original, sizeof(context)) == 0, "Rejected handoff changed CPU state");
    }
}

void console_function_overrides_test() {
    constexpr uint32_t address = 0x4000;
    const auto original = g_ps2RecompiledFunctionTable[address / 4];
    g_ps2RecompiledFunctionTable[address / 4] = legacy_entry;
    {
        auto first = std::make_unique<PS2Runtime>();
        auto second = std::make_unique<PS2Runtime>();
        require(first->memory().initialize(), "Override fixture RAM initialization");
        require(first->replaceFunction(address, jump_to_entry), "Console override registration failed");
        require(first->lookupFunction(address) == jump_to_entry, "Console lost its native override");
        first->eeScheduler().setFunctionOverride(address, legacy_entry);
        require(first->lookupFunction(address)==legacy_entry,"Direct binding mutation retained cached function");
        first->eeScheduler().setFunctionOverride(address, jump_to_entry);
        require(first->lookupFunction(address)==jump_to_entry,"Restored binding retained cached function");
        require(second->lookupFunction(address) == legacy_entry &&
                g_ps2RecompiledFunctionTable[address / 4] == legacy_entry, "Native override leaked into another console");
        first->eeScheduler().reset(first->memory().getRDRAM(), first->cpu());
        require(first->lookupFunction(address) == jump_to_entry, "Kernel reset discarded native bindings");
        require(first->replaceFunction(address, nullptr) && !first->hasFunction(address), "Null override did not disable this console's binding");
        require(second->hasFunction(address) && second->lookupFunction(address) == legacy_entry,
                "Disabled function leaked into another console");
        first->eeScheduler().clearExecutableBindings();
        require(first->lookupFunction(address) == legacy_entry, "Executable clear retained a cached native binding");
    }
    auto fresh = std::make_unique<PS2Runtime>();
    require(fresh->lookupFunction(address) == legacy_entry, "Destroyed console retained its function overrides");
    g_ps2RecompiledFunctionTable[address / 4] = original;
}

static void console_reset_test() {
    auto runtime = std::make_unique<PS2Runtime>();
    require(runtime->memory().initialize() && runtime->syncCoreSubsystems(), "Console reset fixture initialization");
    auto& memory = runtime->memory();
    auto* ram = memory.getRDRAM();
    auto* vram = memory.getGSVRAM();
    auto* vu0 = memory.getVU0Code();
    auto* vu1 = memory.getVU1Data();
    ram[0x120000] = vram[17] = vu0[0] = vu1[0] = 0x7e;
    runtime->cpu().pc = 0x120000;
    memory.gs().dispfb1 = 0x123456;
    runtime->resetConsole();
    require(memory.getRDRAM() == ram && memory.getGSVRAM() == vram &&
        memory.getVU0Code() == vu0 && memory.getVU1Data() == vu1, "RESET replaced device backing storage");
    require(!ram[0x120000] && !vram[17] && !vu0[0] && !vu1[0], "RESET retained volatile device memory");
    require(runtime->cpu().pc == R5900Context{}.pc && memory.gs().dispfb1 != 0x123456,
        "RESET retained CPU or GS state");
    require(runtime->cpu().vu0_q == 1.0f &&
        _mm_extract_epi32(_mm_castps_si128(runtime->cpu().vu0_vf[0]), 3) == 0x3f800000,
        "RESET lost the VU0 architectural constants");
}

static unsigned sifIrqCalls = 0;
static constexpr uint32_t sifCommandData = 0x5000, sifReceive = 0x6000, sifSreg = 0x7000;

static void sif_pause(uint8_t*, R5900Context* context, PS2Runtime* runtime) {
    context->pc = 0;
    runtime->requestStop();
}

// A game thread that polls a VIF1 list for its end. The poll is far cheaper for the host than the guest time it is
// charged, so without pacing the guest clock reached the next vblank first and slept there: the game saw a list that
// takes a fraction of a field only at the end of it.
static struct {
    bool started = false;
    uint32_t count = 0u, turns = 0u, turnCycles = 5000u, cycles = 0u;
    double guestMs = -1.0;
} listPoll;
static void poll_vif1_list(uint8_t* ram, R5900Context* context, PS2Runtime* runtime) {
    auto& scheduler = runtime->eeScheduler();
    if (!listPoll.started) {
        if (scheduler.currentVSyncTick() < 3u) {
            (void)runtime->eeCheckpointDue(100000u);
            return;
        }
        listPoll.started = true;
        listPoll.count = scheduler.readCop0Count();
        runtime->Store32(ram, context, 0x10009010u, 0x4000u); // MADR
        runtime->Store32(ram, context, 0x10009020u, 5u);      // QWC
        runtime->Store32(ram, context, 0x10009000u, 0x101u);  // from memory, normal mode, start
    }
    while ((runtime->Load32(ram, context, 0x10009000u) & 0x100u) != 0u) {
        ++listPoll.turns;
        if (runtime->eeCheckpointDue(listPoll.turnCycles)) return;
    }
    listPoll.cycles = scheduler.readCop0Count() - listPoll.count;
    listPoll.guestMs = listPoll.cycles * 1000.0 / EeScheduler::kEeClockHz;
    sif_pause(ram, context, runtime);
}

static double vif1_list_guest_ms(uint32_t turnCycles = 5000u) {
    auto runtime = std::make_unique<PS2Runtime>();
    require(runtime->memory().initialize() && runtime->syncCoreSubsystems(), "VIF list pacing RAM initialization");
    auto* ram = runtime->memory().getRDRAM();
    auto& context = runtime->cpu();
    auto& scheduler = runtime->eeScheduler();
    // One microprogram that counts down from 8191, run once.
    constexpr uint32_t nop = 0x8000033Cu, upper = 0x2FFu;
    const uint32_t list[] = {
        0u, 0x4A070000u,             // MPG of seven instructions
        0x106107FFu, upper,          // IADDIU VI01, VI00, 0x1FFF
        0x12010801u, upper,          // ISUBIU VI01, VI01, 1
        nop, upper,
        0x52000FFDu, upper,          // IBNE VI01, VI00, -3
        nop, upper,
        nop, upper | 0x40000000u,    // E bit
        nop, upper,
        0x14000000u, 0u, 0u, 0u,     // MSCAL 0
    };
    static_assert(sizeof list % 16u == 0u);
    std::memcpy(ram + 0x4000u, list, sizeof list);
    context.pc = 0x2000;
    scheduler.reset(ram, context);
    scheduler.setFunctionOverride(0x2000, poll_vif1_list);
    listPoll = {};
    listPoll.turnCycles = turnCycles;
    scheduler.run();
    require(listPoll.guestMs >= 0.0, "The VIF1 list never ended");
    return listPoll.guestMs;
}

static void vif1_list_pacing_test() {
#ifdef _WIN32
    timeBeginPeriod(1); // as the game window does: field waits otherwise end up to 15 ms late
#endif
    // The list takes the host about 1 ms, and without pacing no attempt sees it before the end of the field. A loaded
    // host delays some attempts that long: one that it does not is enough.
    double seen = 100.0;
    for (int attempt = 0; attempt < 60 && seen > 14.0; ++attempt) seen = std::min(seen, vif1_list_guest_ms());
#ifdef _WIN32
    timeEndPeriod(1);
#endif
    if (seen > 14.0) std::cerr << "list seen after " << seen << " guest ms\n";
    require(seen <= 14.0, "The guest clock ran to the end of the field during a short VIF1 transfer");
    // A loop that only reads the register is charged its turns: the longer ones a wait for a guest event gets
    // (register_poll_test) would spend the field on the host's work.
    constexpr uint32_t shortTurn = 32u;
    (void)vif1_list_guest_ms(shortTurn);
    const uint64_t charged = uint64_t{listPoll.turns} * shortTurn;
    if (listPoll.cycles > charged + 20000u) std::cerr << listPoll.cycles << " cycles for " << listPoll.turns << " turns\n";
    const char* thread = std::getenv("PS2N_VU1_THREAD"); // without it the list ends as it starts, with no turn to count
    const bool ownThread = !thread || *thread != '0';
    require((listPoll.turns > 100u || !ownThread) && listPoll.cycles <= charged + 20000u,
            "Polling a VIF1 transfer was charged more guest time than its turns");
}

// The GS takes a while to finish what is queued before a screen readback. The console's clock runs meanwhile: with the
// guest's standing still, every game that reads its own image back each frame ran slower than real time.
static struct {
    int waitMs = 0;
    uint64_t tick = 0u, fields = 0u;
    uint32_t count = 0u;
    double guestMs = -1.0;
} readback;
struct SlowReadGs final : GSRasterBackend {
    void Initialize(uint8_t*, uint32_t) override {}
    void Reset() override {}
    void Submit(const GSPrimitiveBatch&) override {}
    void LoadClut(const GSTex0Reg&, const GSTexClutReg&) override {}
    void BeginTransfer(const GSTransferCommand&) override {}
    void UploadImage(const uint8_t*, uint32_t) override {}
    void Flush() override {}
    void TextureFlush() override {}
    void Sync(GSSyncReason) override {}
    PresentationFrame Present(const GSPresentationRequest&) override { return {}; }
    bool ClearFramebuffer(const GSContext&, uint32_t) override { return true; }
    uint32_t ConsumeLocalToHostBytes(uint8_t* destination, uint32_t bytes) override {
        std::this_thread::sleep_for(std::chrono::milliseconds(readback.waitMs));
        std::memset(destination, 0x5a, bytes);
        return bytes;
    }
    uint32_t ReadVram(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) const override { return 0u; }
    void WriteVram(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override {}
    void SnapshotVram(std::vector<uint8_t>&) const override {}
    GSTransferSnapshot GetTransferSnapshot() const override { return {}; }
};
static void read_screen_back(uint8_t* ram, R5900Context* context, PS2Runtime* runtime) {
    auto& scheduler = runtime->eeScheduler();
    if (!readback.tick) {
        if (scheduler.currentVSyncTick() < 3u) {
            (void)runtime->eeCheckpointDue(100000u);
            return;
        }
        readback.tick = scheduler.currentVSyncTick();
        readback.count = scheduler.readCop0Count();
        std::array<uint8_t, 64> pixels{};
        require(ps2ReadGsFifo(runtime->memory(), runtime->gs(), pixels.data(), 64u) == 64u && pixels[63] == 0x5a,
                "Screen readback bytes");
        g_lazyEeTimers.dmacCompleted = true; // as the end of the reverse DMA does
        (void)runtime->eeCheckpointDue(1000u);
        return;
    }
    if (g_lazyEeTimers.gsReadWait.count() != 0) {
        (void)runtime->eeCheckpointDue(8u);
        return;
    }
    readback.guestMs = (scheduler.readCop0Count() - readback.count) * 1000.0 / EeScheduler::kEeClockHz;
    readback.fields = scheduler.currentVSyncTick() - readback.tick;
    sif_pause(ram, context, runtime);
}
static void screen_readback_clock_test(int waitMs) {
    auto runtime = std::make_unique<PS2Runtime>();
    require(runtime->memory().initialize() && runtime->syncCoreSubsystems(), "Screen readback RAM initialization");
    runtime->gs().setRasterBackend(std::make_unique<SlowReadGs>());
    auto& context = runtime->cpu();
    auto& scheduler = runtime->eeScheduler();
    context.pc = 0x2000;
    scheduler.reset(runtime->memory().getRDRAM(), context);
    scheduler.setFunctionOverride(0x2000, read_screen_back);
    readback = {};
    readback.waitMs = waitMs;
    scheduler.run();
    if (readback.guestMs < waitMs - 2.0)
        std::cerr << "a readback of " << waitMs << " ms took " << readback.guestMs << " guest ms\n";
    require(readback.guestMs >= waitMs - 2.0, "The guest clock stood still during a screen readback");
    const double fields = readback.guestMs / 16.683;
    require(readback.fields >= uint64_t(fields) && readback.fields <= uint64_t(fields) + 1u,
            "A screen readback skipped a field");
}

// A loop that waits for a register to change, as compiled code runs it. Its turns stand for less guest time than they
// cost the host, so they grow; the vblank must still come at its own cycle.
static struct { uint64_t turns = 0u; uint32_t count = 0u; double guestMs = 0.0; } registerPoll;
static void poll_register(uint8_t* ram, R5900Context* context, PS2Runtime* runtime) {
    auto& scheduler = runtime->eeScheduler();
    const uint64_t tick = scheduler.currentVSyncTick();
    if (tick == 2u && !registerPoll.count) registerPoll.count = scheduler.readCop0Count();
    if (tick == 6u) {
        registerPoll.guestMs = (scheduler.readCop0Count() - registerPoll.count) * 1000.0 / EeScheduler::kEeClockHz;
        sif_pause(ram, context, runtime);
        return;
    }
    do {
        (void)runtime->Load32(ram, context, 0x1000F010u); // INTC_MASK
        registerPoll.turns += tick >= 2u;
        runtime->eeCycles += 6u; // as the compiled turn does
    } while (!runtime->eeCheckpointDue());
}
static void register_poll_test() {
    auto runtime = std::make_unique<PS2Runtime>();
    require(runtime->memory().initialize() && runtime->syncCoreSubsystems(), "Register poll RAM initialization");
    auto& context = runtime->cpu();
    context.pc = 0x2000;
    runtime->eeScheduler().reset(runtime->memory().getRDRAM(), context);
    runtime->eeScheduler().setFunctionOverride(0x2000, poll_register);
    registerPoll = {};
    runtime->eeScheduler().run();
    if (registerPoll.turns >= 100000u) std::cerr << registerPoll.turns << " turns in four fields\n";
    require(registerPoll.turns < 100000u, "A register poll spends the field in host time");
    require(registerPoll.guestMs > 66.0 && registerPoll.guestMs < 67.5, "A register poll moved the vblank");
}

// The same for the loops the recompiler marks: turns that only wait grow, and those that do something never do.
static struct { bool works = false; uint64_t turns = 0u; uint32_t count = 0u; double guestMs = 0.0; } waitLoop;
static void run_wait_loop(uint8_t* ram, R5900Context* context, PS2Runtime* runtime) {
    auto& scheduler = runtime->eeScheduler();
    const uint64_t tick = scheduler.currentVSyncTick();
    if (tick == 2u && !waitLoop.count) waitLoop.count = scheduler.readCop0Count();
    if (tick == 6u) {
        waitLoop.guestMs = (scheduler.readCop0Count() - waitLoop.count) * 1000.0 / EeScheduler::kEeClockHz;
        sif_pause(ram, context, runtime);
        return;
    }
    do {
        if (waitLoop.works) ps2NoteEeWork(runtime);
        waitLoop.turns += tick >= 2u;
        runtime->eeCycles += 6u;
    } while (!ps2EeWaitTurnDue(runtime, 0x2000u));
}
static void wait_loop_test(bool works) {
    auto runtime = std::make_unique<PS2Runtime>();
    require(runtime->memory().initialize() && runtime->syncCoreSubsystems(), "Wait loop RAM initialization");
    auto& context = runtime->cpu();
    context.pc = 0x2000;
    runtime->eeScheduler().reset(runtime->memory().getRDRAM(), context);
    runtime->eeScheduler().setFunctionOverride(0x2000, run_wait_loop);
    waitLoop = {};
    waitLoop.works = works;
    runtime->eeScheduler().run();
    if ((waitLoop.turns < 100000u) == works) std::cerr << waitLoop.turns << " turns in four fields\n";
    if (works) require(waitLoop.turns > 500000u, "Turns that do something were charged as waiting");
    else require(waitLoop.turns < 100000u, "A wait loop spends the field in host time");
    require(waitLoop.guestMs > 66.0 && waitLoop.guestMs < 67.5, "A wait loop moved the vblank");
}

// A game that lost host time sleeps from one timer interrupt (or alarm) to the next. Those waits belong to guest time that
// is already past, so they must not take host time again, and the timer must still fire at its own cycle.
static struct { bool alarm = false; int semaphore = 0; unsigned waits = 0u; uint32_t count = 0u; double hostMs = 0.0, guestMs = 0.0;
                std::chrono::steady_clock::time_point start; } lateWait;
static void late_wait_wake(uint8_t* ram, R5900Context* context, PS2Runtime* runtime) {
    if (!lateWait.alarm) runtime->Store32(ram, context, 0x10000010u, 0x5C2u); // acknowledge the compare interrupt
    runtime->eeScheduler().signalSemaphore(lateWait.semaphore, true);
    context->pc = 0;
}
static void late_wait_thread(uint8_t* ram, R5900Context* context, PS2Runtime* runtime) {
    auto& scheduler = runtime->eeScheduler();
    if (!lateWait.waits) {
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        lateWait.semaphore = scheduler.createSemaphore(0, 100, 0u, 0u);
        lateWait.count = scheduler.readCop0Count();
        lateWait.start = std::chrono::steady_clock::now();
        if (!lateWait.alarm) { // bus clock / 256, count to 1152 (2 ms), restart, interrupt
            runtime->Store32(ram, context, 0x10000020u, 1152u);
            runtime->Store32(ram, context, 0x10000000u, 0u);
            runtime->Store32(ram, context, 0x10000010u, 0x1C2u);
        }
    }
    if (lateWait.waits++ == 12u) {
        lateWait.hostMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - lateWait.start).count();
        lateWait.guestMs = (scheduler.readCop0Count() - lateWait.count) * 1000.0 / EeScheduler::kEeClockHz;
        return sif_pause(ram, context, runtime);
    }
    if (lateWait.alarm) require(scheduler.setAlarm(31, 0x3000, 0, 0, 0) > 0, "Cannot set the late alarm");
    scheduler.waitSemaphore(lateWait.semaphore);
}
static void late_wait_test(bool alarm) {
    auto runtime = std::make_unique<PS2Runtime>();
    require(runtime->memory().initialize() && runtime->syncCoreSubsystems(), "Late wait RAM initialization");
    auto& context = runtime->cpu();
    auto& scheduler = runtime->eeScheduler();
    context.pc = 0x2000;
    scheduler.reset(runtime->memory().getRDRAM(), context);
    scheduler.setFunctionOverride(0x2000, late_wait_thread);
    scheduler.setFunctionOverride(0x3000, late_wait_wake);
    lateWait = {};
    lateWait.alarm = alarm;
    if (!alarm) require(scheduler.addIrqHandler(false, 9, 0x3000, false, 0, 0, 0) > 0 &&
                        scheduler.setIrqCauseEnabled(false, 9, true) >= 0, "Cannot register the timer interrupt");
    scheduler.run();
    std::cerr << (alarm ? "alarm" : "timer") << " waits after a late start: host " << lateWait.hostMs << " ms, guest "
              << lateWait.guestMs << " ms\n";
    require(lateWait.hostMs < 12.0, "A late game cannot make up time while it waits for a timer");
    require(lateWait.guestMs > 23.0 && lateWait.guestMs < 26.0, "A late timer interrupt left its cycle");
}

static unsigned vifIrqCalls = 0;
static void vif_command_irq(uint8_t* ram, R5900Context* context, PS2Runtime* runtime) {
    require(getRegU32(context, 4) == 5 && vifIrqCalls < 2, "Wrong or repeated VIF interrupt callback");
    require(runtime->memory().readIORegister(0x10003C30u) == (++vifIrqCalls == 1 ? 0x1111u : 0x2222u),
            "VIF callback did not observe its command boundary");
    runtime->Store32(ram, context, 0x10003C10u, 8u);
    context->pc = 0;
}

// The second interrupt comes from the VIF1/VU1 thread: keep the game thread running until it is served.
static void vif_wait_irqs(uint8_t* ram, R5900Context* context, PS2Runtime* runtime) {
    static const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    if (vifIrqCalls < 2 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::yield();
        context->pc = 0x2000;
        return;
    }
    sif_pause(ram, context, runtime);
}

static void vif_scheduler_interrupt_test() {
    auto runtime = std::make_unique<PS2Runtime>();
    require(runtime->memory().initialize() && runtime->syncCoreSubsystems(), "VIF scheduler RAM initialization");
    auto* ram = runtime->memory().getRDRAM();
    auto& context = runtime->cpu();
    auto& scheduler = runtime->eeScheduler();
    context.pc = 0x2000;
    scheduler.reset(ram, context);
    scheduler.setFunctionOverride(0x2000, vif_wait_irqs);
    scheduler.setFunctionOverride(0x3000, vif_command_irq);
    require(scheduler.addIrqHandler(false, 5, 0x3000, false, 0, 0, 0) > 0 &&
            scheduler.setIrqCauseEnabled(false, 5, true) >= 0, "Cannot register VIF interrupt fixture");
    vifIrqCalls = 0;
    const uint32_t commands[] = {0x07001111u, 0x80000000u, 0x07002222u, 0x80000000u, 0x07003333u};
    runtime->memory().processVIF1Data(reinterpret_cast<const uint8_t*>(commands), sizeof commands);
    runtime->drainCompletedDmacHandlers(ram);
    scheduler.run();
    require(vifIrqCalls == 2 && runtime->memory().readIORegister(0x10003C30u) == 0x3333u,
            "VIF interrupt did not reach the scheduler or resume the next callback");
}

static void sif_command_irq(uint8_t* ram, R5900Context* context, PS2Runtime* runtime) {
    require(getRegU32(context, 4) == 5, "SIF command arrived on the outgoing DMA channel");
    uint32_t packet[6]{};
    std::memcpy(packet, ram + sifReceive, sizeof(packet));
    require(packet[0] == 24 && packet[2] == 0x80000001 && packet[4] == 0 && packet[5] == 1,
            "IOP RPC initialization did not deliver a SET_SREG response");
    std::memcpy(ram + sifSreg, &packet[5], 4);
    std::memset(ram + sifReceive, 0, 4);
    ++sifIrqCalls;
    ps2_stubs::sceSifSetDChain(ram, context, runtime);
    runtime->eeScheduler().accountCycles(32);
    context->pc = 0;
    if (sifIrqCalls == 2) runtime->requestStop();
}

static unsigned apiRpcCallbacks = 0;
static int apiRpcWakeSemaphore = 0;
static uint32_t apiRpcCompletionToken = 46;
static void api_rpc_callback(uint8_t*, R5900Context* context, PS2Runtime* runtime) {
    require(getRegU32(context,4)==0x4242 && getRegU32(context,28)==0x1234 && getRegU32(context,29)!=0,
            "Pending IOP RPC callback lost its argument, GP or stack");
    ++apiRpcCallbacks;
    if (apiRpcWakeSemaphore) require(runtime->eeScheduler().signalSemaphore(apiRpcWakeSemaphore,true)>=0,"RPC callback wake failed");
    context->pc=0;
}
static void api_rpc_main(uint8_t*, R5900Context* context, PS2Runtime* runtime) {
    require(getRegU32(context,28)==0x7777, "IOP RPC callback changed the EE caller GP");
    runtime->requestStop(); context->pc=0;
}
static void api_rpc_wait_main(uint8_t*, R5900Context* context, PS2Runtime* runtime) {
    context->pc=0x2004; runtime->eeScheduler().waitSemaphore(apiRpcWakeSemaphore);
}
static void api_rpc_resumed_main(uint8_t*, R5900Context* context, PS2Runtime* runtime) {
    require(runtime->memory().transferState()->pendingApiRpc.empty(),
            "RPC resumed awakened caller before completing callback");
    api_rpc_main(nullptr,context,runtime);
}
static void api_rpc_complete_worker(uint8_t* ram, R5900Context* context, PS2Runtime* runtime) {
    const uint32_t packet[16]={64,0,0x80000008,0,apiRpcCompletionToken,0,0,0x6800,0x8000000a};
    require(ps2_syscalls::completeIopApiRpc(ram,runtime,packet,sizeof packet),"Worker RPC completion failed");
    context->pc=0x4004;
}
static void api_rpc_worker_exit(uint8_t*,R5900Context* context,PS2Runtime*) { context->pc=0; }
static void api_cd_sync_main(uint8_t* ram,R5900Context* context,PS2Runtime* runtime) {
    context->pc=0x2004; SET_GPR_U32(context,4,0);
    ps2_stubs::sceCdSync(ram,context,runtime);
}
static void api_cd_sync_resumed(uint8_t* ram,R5900Context* context,PS2Runtime* runtime) {
    require(static_cast<int32_t>(getRegU32(context,2))==0,"Blocking sceCdSync did not return completed");
    api_rpc_resumed_main(ram,context,runtime);
}
static void api_cd_sync_cancel(uint8_t*,R5900Context* context,PS2Runtime* runtime) {
    ps2_syscalls::cancelIopApiRpc(runtime); context->pc=0;
}
static void api_cd_sync_cancelled(uint8_t*,R5900Context* context,PS2Runtime* runtime) {
    require(static_cast<int32_t>(getRegU32(context,2))==KE_WAIT_DELETE && runtime->memory().transferState()->pendingApiRpc.empty(),
            "IOP cancellation left CdSync blocked or reported successful data delivery");
    runtime->requestStop(); context->pc=0;
}
static void pending_iop_rpc_completion_test() {
    auto runtime=std::make_unique<PS2Runtime>();
    require(runtime->memory().initialize(), "Pending RPC RAM initialization");
    auto* ram=runtime->memory().getRDRAM(); auto& context=runtime->cpu();
    auto& scheduler=runtime->eeScheduler();
    constexpr uint32_t client=0x6800;
    const auto prepare=[&](uint64_t token) {
        context={}; context.pc=0x2000; SET_GPR_U32(&context,28,0x7777);
        scheduler.reset(ram,context);
        scheduler.setFunctionOverride(0x2000,api_rpc_main);
        scheduler.setFunctionOverride(0x3000,api_rpc_callback);
        PS2Memory::TransferState::PendingApiRpc call{};
        call.token=token; call.sid=0x80000595; call.gp=0x1234; call.endFunction=0x3000; call.endParameter=0x4242;
        runtime->memory().transferState()->pendingApiRpc[client]=call;
        std::lock_guard lock(g_rpc_mutex); g_rpc_clients[client].busy=true;
    };
    const auto busy=[&] { std::lock_guard lock(g_rpc_mutex); return g_rpc_clients.at(client).busy; };
    const auto complete=[&](uint64_t token) {
        const uint32_t packet[16]={64,0,0x80000008,0,uint32_t(token),0,uint32_t(token>>32),client,0x8000000a};
        return ps2_syscalls::completeIopApiRpc(ram,runtime.get(),packet,sizeof packet);
    };
    apiRpcCallbacks=0; prepare(42);
    SET_GPR_U32(&context,4,1);
    ps2_stubs::sceCdSync(ram,&context,runtime.get());
    require(getRegU32(&context,2)==1,"sceCdSync reported completion before the pending disc read finished");
    ps2_stubs::sceCdSyncS(ram,&context,runtime.get());
    require(getRegU32(&context,2)==0,"SCMD synchronization waited for an unrelated NCMD");
    runtime->memory().transferState()->pendingApiRpc.at(client).sid=0x80001300;
    ps2_stubs::sceCdSync(ram,&context,runtime.get());
    require(getRegU32(&context,2)==0,"Disc synchronization waited for pad RPC");
    runtime->memory().transferState()->pendingApiRpc.at(client).sid=0x80000595;
    require(complete(42) && complete(42) && apiRpcCallbacks==0 && busy(),
            "RPC completion ran its callback early or cleared busy before it returned");
    scheduler.run();
    require(apiRpcCallbacks==1 && !busy() && runtime->memory().transferState()->pendingApiRpc.empty(),
            "Pending RPC did not complete exactly once");
    prepare(43); require(complete(43), "Cannot queue reset control callback");
    PS2IopTransport::reset(runtime.get()); scheduler.run();
    require(apiRpcCallbacks==1 && !busy(), "IOP reset executed an already queued stale callback");
    prepare(44); require(complete(43) && busy(), "Stale token completed a reused client");
    require(complete(44), "Current token was rejected"); scheduler.run();
    require(apiRpcCallbacks==2 && !busy(), "Reused client did not complete its current call");
    prepare(45); runtime->memory().transferState()->pendingApiRpc.at(client).endFunction=0;
    require(complete(45) && !busy(), "RPC without callback did not finish");
    scheduler.run(); require(apiRpcCallbacks==2, "RPC without callback invoked one");
    prepare(46);
    apiRpcWakeSemaphore=scheduler.createSemaphore(0,1,0,0);
    require(apiRpcWakeSemaphore>0,"RPC wake semaphore creation failed");
    scheduler.setFunctionOverride(0x2000,api_rpc_wait_main);
    scheduler.setFunctionOverride(0x2004,api_rpc_resumed_main);
    scheduler.setFunctionOverride(0x4000,api_rpc_complete_worker);
    scheduler.setFunctionOverride(0x4004,api_rpc_worker_exit);
    EeThreadCreateParams worker{}; worker.entry=0x4000; worker.stack=0x90000;
    worker.stackSize=0x1000; worker.priority=64; worker.gp=0x7777;
    {
        // The console's kernel takes any priority from 0 to 127; God Hand's sound library starts its threads at 0.
        EeThreadCreateParams highest=worker; highest.priority=0;
        const int id=scheduler.createThread(highest);
        int previous=-1; uint32_t stack=0;
        require(id>0 && scheduler.changePriority(id,5,false,previous)==0 && previous==0 &&
                scheduler.changePriority(id,0,false,previous)==0 && previous==5,"Thread priority zero was refused");
        require(scheduler.changePriority(id,128,false,previous)<0,"Thread priority 128 was accepted");
        require(scheduler.deleteThread(id,stack)==0,"Thread at priority zero could not be deleted");
    }
    const int thread=scheduler.createThread(worker);
    require(thread>0 && scheduler.startThread(thread,0,context,false)==0,"RPC worker creation failed");
    scheduler.run();
    require(apiRpcCallbacks==3 && !busy(),"RPC wake completion failed");
    apiRpcWakeSemaphore=0;
    prepare(47); apiRpcCompletionToken=47;
    scheduler.setFunctionOverride(0x2000,api_cd_sync_main);
    scheduler.setFunctionOverride(0x2004,api_cd_sync_resumed);
    scheduler.setFunctionOverride(0x4000,api_rpc_complete_worker);
    scheduler.setFunctionOverride(0x4004,api_rpc_worker_exit);
    const int syncWorker=scheduler.createThread(worker);
    require(syncWorker>0 && scheduler.startThread(syncWorker,0,context,false)==0,"CdSync worker creation failed");
    scheduler.run();
    require(apiRpcCallbacks==4 && !busy(),"CdSync resumed before the RPC callback completed");
    prepare(48);
    scheduler.setFunctionOverride(0x2000,api_cd_sync_main);
    scheduler.setFunctionOverride(0x2004,api_cd_sync_cancelled);
    scheduler.setFunctionOverride(0x4000,api_cd_sync_cancel);
    const int cancelWorker=scheduler.createThread(worker);
    require(cancelWorker>0 && scheduler.startThread(cancelWorker,0,context,false)==0,"CdSync cancellation worker creation failed");
    scheduler.run();
    require(apiRpcCallbacks==4 && !busy(),"IOP cancellation executed an aborted disc callback");
    apiRpcCompletionToken=46;
    { std::lock_guard lock(g_rpc_mutex); g_rpc_clients.erase(client); }
}

static void native_sif_command_test() {
    auto runtime = std::make_unique<PS2Runtime>();
    auto other = std::make_unique<PS2Runtime>();
    bool rejected = false;
    try { ps2_stubs::sceSifSetDChain(nullptr,&runtime->cpu(),runtime.get()); }
    catch(const std::runtime_error&) { rejected = true; }
    require(rejected && PS2IopTransport::readSifRegister(runtime.get(),3)==0,
            "EE transport advertised initialization without valid RAM");
    require(runtime->memory().initialize() && other->memory().initialize(), "SIF fixture RAM initialization");
    auto* ram = runtime->memory().getRDRAM();
    auto& context = runtime->cpu();
    auto& scheduler = runtime->eeScheduler();
    scheduler.reset(ram, context);
    const auto call = [&](auto function, uint32_t a0, uint32_t a1 = 0) {
        context.r[4] = _mm_set_epi32(0, 0, 0, a0);
        context.r[5] = _mm_set_epi32(0, 0, 0, a1);
        function(ram, &context, runtime.get());
        return getRegU32(&context, 2);
    };
    require(runtime->memory().read32(0x1000f230)==call(ps2_stubs::sceSifGetReg,4) &&
            !(runtime->memory().read32(0x1000f230)&0x40000),"SIF MMIO fabricated a separate BOOTEND");
    runtime->memory().write32(0x1000f220,0x20000);
    require(PS2IopTransport::readSifRegister(runtime.get(),3)==0x20000 &&
            runtime->memory().read32(0x1000f220)==0x20000 && other->memory().read32(0x1000f220)==0,
            "SIF MMIO and IOP flags are not shared or leaked across consoles");
    runtime->memory().write32(0x1000f230,0x20000);
    require(call(ps2_stubs::sceSifGetReg,4)==0,"EE MMIO clear did not reach the IOP SIF register");
    PS2IopTransport::reset(runtime.get());
    require(runtime->memory().read32(0x1000f220)==0,"IOP session reset retained stale SIF MMIO flags");
    require((call(ps2_stubs::sceSifGetReg, 4) & 0x20000) != 0, "IOP SIF command service did not initialize");
    const auto mailbox = call(ps2_stubs::sceSifGetReg, 2);
    require(mailbox && runtime->isIopMemoryRange(mailbox, 128), "Ready SIF endpoint has no physical IOP buffer");
    require(call(ps2_stubs::sceSifGetReg, 2) == mailbox, "Repeated SIF query allocated a second endpoint");
    const auto target = runtime->allocateIopMemory(16);
    require(target != 0, "SIF payload allocation");
    const uint32_t command[] = {0,0,0,0x55,0x44332211};
    std::memcpy(ram + 0x8100,command,sizeof(command));
    SET_GPR_U32(&context,6,sizeof(command));
    SET_GPR_U32(&context,7,0x8110);
    SET_GPR_U32(&context,8,target);
    SET_GPR_U32(&context,9,4);
    require(call(ps2_syscalls::sceSifSendCmd,3,0x8100) != 0, "SIF command DMA failed");
    std::array<uint32_t,5> delivered{};
    uint32_t payload = 0;
    require(runtime->readIopMemory(mailbox,delivered.data(),sizeof(delivered)) &&
            delivered == std::array<uint32_t,5>{0x414,target,3,0x55,0x44332211} &&
            runtime->readIopMemory(target,&payload,4) && payload == command[4],
            "SIF command or EE register arguments lost in transit");
    SET_GPR_U32(&context,6,113);
    require(call(ps2_stubs::sceSifSendCmd,4,0x8100) == 0, "Oversized SIF command reported success");
    SET_GPR_U32(&context,6,sizeof(command));
    SET_GPR_U32(&context,8,0x1fffff);
    require(call(ps2_syscalls::sceSifSendCmd,4,0x8100) == 0, "Invalid SIF payload reported success");
    require(runtime->freeIopMemory(target), "SIF payload release");
    call(ps2_stubs::sceSifSetReg, 0x80000001, sifCommandData);
    require(call(ps2_stubs::sceSifGetReg, 0x80000001) == sifCommandData, "SIF register lost its console value");
    require(PS2IopTransport::readSifRegister(other.get(), 0x80000001) == 0, "SIF register leaked across consoles");
    const uint32_t commandData[] = {sifReceive, 0, mailbox, 0, 0, 0, 0, sifSreg};
    std::memcpy(ram + sifCommandData, commandData, sizeof(commandData));
    std::memset(ram + mailbox, 0xa5, 128);
    scheduler.setFunctionOverride(0x3000, sif_command_irq);
    scheduler.setFunctionOverride(0x2000, sif_pause);
    const auto arm = [&] {
        context.pc = 0x2000;
        scheduler.reset(ram, context);
        const auto handler = scheduler.addIrqHandler(true, 5, 0x3000, false, 0, 0, 0);
        require(handler > 0 && scheduler.setIrqCauseEnabled(true, 5, true) >= 0, "Cannot register SIF0 interrupt fixture");
        call(ps2_stubs::sceSifSetDChain, 0);
        require((runtime->memory().read32(0x1000f220)&0x10000) &&
                (runtime->memory().readIORegister(0x1000c000)&0x100),
                "EE SIFINIT was not backed by the armed receive DMA");
        require((runtime->memory().readIORegister(0x1000c000) & 0x100) != 0,
                "SIF0 status read completed an unreceived DMA");
    };
    arm();
    const auto send = [&](std::span<const uint32_t> packet, uint32_t destination) {
        std::memcpy(ram + 0x9000, packet.data(), packet.size_bytes());
        const uint32_t dma[] = {0x9000, destination, static_cast<uint32_t>(packet.size_bytes()), 0x44};
        std::memcpy(ram + 0xa000, dma, sizeof(dma));
        require(call(ps2_stubs::sceSifSetDma, 0xa000, 1) != 0, "SIF packet DMA failed");
    };
    // Two transfers in a row: the second waits for the first, and each ends after its time on the bus.
    const auto block = runtime->allocateIopMemory(4096);
    const uint32_t blocks[] = {0x9000, block, 4096, 0};
    std::memcpy(ram + 0xa000, blocks, sizeof blocks);
    scheduler.accountCycles(4096); // the commands sent above leave the bus
    const auto first = call(ps2_stubs::sceSifSetDma, 0xa000, 1), second = call(ps2_stubs::sceSifSetDma, 0xa000, 1);
    const auto status = [&](uint32_t id) { return static_cast<int32_t>(call(ps2_stubs::sceSifDmaStat, id)); };
    require(status(first) == 0 && status(second) > 0, "A SIF transfer was over as it started");
    scheduler.accountCycles(4096 * 2);
    require(status(first) < 0 && status(second) == 0, "A queued SIF transfer did not start after the one before it");
    scheduler.accountCycles(4096 * 2);
    require(status(second) < 0, "A SIF transfer never ended");
    const uint32_t init[] = {20, 0, 0x80000002, 0, sifReceive};
    send(init, mailbox);
    scheduler.run();
    require(sifIrqCalls == 0, "Outgoing SIF DMA raised a SIF0 interrupt");
    arm();
    const uint32_t rpcInit[] = {16, 0, 0x80000002, 1};
    const auto unrelated = runtime->allocateIopMemory(128);
    send(rpcInit, unrelated);
    const uint32_t malformed[] = {15, 0, 0x80000002, 1};
    send(malformed, mailbox);
    scheduler.run();
    require(sifIrqCalls == 0, "Malformed/non-command SIF DMA produced a reply");
    arm();
    send(rpcInit, mailbox);
    send(rpcInit, mailbox); // The second response must wait for the first receive chain.
    uint32_t flag = 0;
    std::memcpy(&flag, ram + sifSreg, 4);
    require(flag == 0 && sifIrqCalls == 0, "HLE changed the native SREG before the original handler ran");
    for (unsigned i = 0; i < 128; ++i) require(ram[mailbox + i] == 0xa5, "SIF aliased IOP RAM onto the EE");
    uint32_t actual[4]{};
    require(runtime->readIopMemory(mailbox, actual, sizeof(actual)) &&
            std::memcmp(actual, rpcInit, sizeof(actual)) == 0, "SIF reply overwrote the incoming IOP packet");
    sifIrqCalls = 0;
    scheduler.run();
    std::memcpy(&flag, ram + sifSreg, 4);
    if (sifIrqCalls != 2 || flag != 1)
        std::cerr << "SIF callbacks=" << sifIrqCalls << " flag=" << flag << " RX size="
                  << runtime->memory().read32(sifReceive) << " CHCR="
                  << runtime->memory().readIORegister(0x1000c000) << '\n';
    require(sifIrqCalls == 2 && flag == 1, "Native command handler lost a queued handshake response");
    PS2IopTransport::reset(runtime.get());
    require(call(ps2_stubs::sceSifGetReg, 0x80000001) == 0, "IOP reset retained another session's SIF registers");
    require(!(runtime->memory().read32(0x1000f220) & 0x10000), "Session reset retained EE transport readiness");
    call(ps2_stubs::sceSifSetDChain, 0);
    require((runtime->memory().read32(0x1000f220) & 0x10000) &&
            !(runtime->memory().read32(0x1000f230) & 0x40000),
            "New session did not reinitialize EE SIF or fabricated BOOTEND");
}

int main(int argc, char** argv) {
    try {
        if (argc > 2) {
            require(!std::strcmp(argv[2], "--expect-worker") || !std::strcmp(argv[2], "--expect-inline"),
                    "Invalid VIF worker policy expectation");
            vif_worker_policy_test(!std::strcmp(argv[2], "--expect-worker"));
        }
        io_register_table_test();
        missing_thread_entry_test();
        guest_access_test();
        require(device_boundary_test() == 0, "SPU2 DMA/register boundary regression");
        require(csr_test() == 0, "CSR regression");
        vif_stream_test();
        vif_interrupt_test();
        vif_reverse_dma_test();
        vif_scheduler_interrupt_test();
        vif1_list_pacing_test();
        screen_readback_clock_test(8);
        screen_readback_clock_test(80); // longer than the backlog a late vblank may leave
        register_poll_test();
        wait_loop_test(false);
        wait_loop_test(true);
        late_wait_test(false);
        late_wait_test(true);
        pad_test_input_test();
        iop_host_buffer_test();
        native_pad_override_test();
        pad_mode_negotiation_test();
        ee_timer_clock_test();
        ipu_dma_progress_test();
        ipu_suspended_input_test();
        ipu_chain_resume_test();
        gif_fifo_progress_test();
        vif_cycle_address_test();
        vif_unmasked_equivalence_test();
        vif_mask_selection_test();
        gif_fifo_write_test();
        path3_mask_packet_test();
        gif_native_continuation_test();
        vif_image_continuation_test();
        mfifo_test(2u, false);
        mfifo_test(3u, false);
        mfifo_test(2u, true);
        mfifo_test(2u, 2u);
        mfifo_worker_test();
        busy_channel_test();
        interrupted_list_test();
        dma_chain_test();
        dma_resume_test();
        finished_transfer_madr_test();
        spr_destination_chain_test();
        spr_interleave_test();
        transfer_lifetime_test();
        cop0_count_test();
        long_microprogram_test();
        vu0_call_state_test();
        disconnected_usb_test();
        dispatcher_resume_test();
        unsupported_exec_test();
        console_function_overrides_test();
        console_reset_test();
        pending_iop_rpc_completion_test();
        native_sif_command_test();
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
