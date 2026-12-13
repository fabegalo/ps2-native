#include "runtime/ps2_ipu.h"
#include <chrono>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <vector>

static void check(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}
static std::vector<uint8_t> input(unsigned blocks) {
    std::vector<uint8_t> data(blocks * 384u, 128);
    for (unsigned b = 0; b < blocks; ++b)
        std::fill_n(data.data() + b * 384u, 256, uint8_t(16u + b * 7u));
    return data;
}
static std::vector<uint8_t> drain(Ps2Ipu& ipu, size_t chunk) {
    std::vector<uint8_t> data(ipu.outputBytes());
    size_t at = 0;
    while (at < data.size()) {
        const auto n = ipu.takeOutput(data.data() + at, std::min(chunk, data.size() - at));
        check(n != 0, "IPU output stopped draining");
        at += n;
        check(ipu.outputBytes() == data.size() - at, "IPU released-byte count changed");
        check(ipu.busy() == (data.size() - at > Ps2Ipu::kOutputFifoBytes), "IPU BUSY boundary changed");
    }
    return data;
}
static void command(Ps2Ipu& ipu, const std::vector<uint8_t>& data, unsigned blocks) {
    ipu.feedDmaInput(data.data(), data.size());
    ipu.writeRegister(Ps2Ipu::kRegCmd, 0x70000000u | blocks);
    check(ipu.outputBytes() == 0, "IPU released fresh output early");
    ipu.advance(Ps2Ipu::kEeCyclesPerMacroblock - 1);
    check(ipu.outputBytes() == 0, "IPU latency shortened");
    ipu.advance(1);
}
// VDEC stays BUSY until TOP can show the 32 bits after the decoded symbol.
static void vdecWaitsForTop() {
    Ps2Ipu ipu;
    const std::vector<uint8_t> ones(16, 0xff);
    ipu.writeRegister(Ps2Ipu::kRegCtrl, 1u << 24u);
    ipu.feedDmaInput(ones.data(), ones.size());
    ipu.writeRegister(Ps2Ipu::kRegCmd, 0x3400003fu);
    ipu.advance(Ps2Ipu::kEeCyclesPerMacroblock);
    check(!(ipu.readRegister(Ps2Ipu::kRegCtrl) & 0x80000000u), "VDEC with TOP data stayed busy");
    ipu.writeRegister(Ps2Ipu::kRegCmd, 0x34000028u);
    ipu.advance(Ps2Ipu::kEeCyclesPerMacroblock);
    check(ipu.readRegister(Ps2Ipu::kRegCtrl) & 0x80000000u, "VDEC finished before TOP had 32 bits");
    ipu.feedDmaInput(ones.data(), ones.size());
    ipu.advance(Ps2Ipu::kEeCyclesPerMacroblock);
    check(!(ipu.readRegister(Ps2Ipu::kRegCtrl) & 0x80000000u), "VDEC did not resume with TOP data");
    check(ipu.readRegister(Ps2Ipu::kRegCmd) == 0x10001u, "VDEC macroblock_type changed");
    check(ipu.readRegister(Ps2Ipu::kRegTop) == 0xffffffffu, "TOP after VDEC changed");
}
int main() try {
    vdecWaitsForTop();
    const auto data = input(16);
    Ps2Ipu reference;
    command(reference, data, 16);
    const auto expected = drain(reference, 16384);
    check(expected.size() == 16384, "CSC output size changed");
    uint64_t hash = 14695981039346656037ull;
    for (auto byte : expected) { hash ^= byte; hash *= 1099511628211ull; }
    check(hash == 0xc2158d695467bb25ull, "CSC pixels differ from the control");
    std::cout << "fifo_hash=" << std::hex << hash << std::dec << '\n';
    for (size_t chunk : {1u, 7u, 16u, 31u, 130u}) {
        Ps2Ipu ipu;
        command(ipu, data, 16);
        check(drain(ipu, chunk) == expected, "Fragmented IPU FIFO changed pixels or order");
        check(ipu.takeOutput(nullptr, 0) == 0, "Empty IPU drain changed");
    }
    Ps2Ipu ipu;
    const auto one = input(1), two = input(2);
    command(ipu, one, 1);
    std::vector<uint8_t> prefix(897);
    check(ipu.takeOutput(prefix.data(), prefix.size()) == prefix.size(), "Partial output drain changed");
    check(!ipu.busy() && ipu.outputBytes() == 127, "Old FIFO tail lost");
    ipu.feedDmaInput(two.data(), 384);
    ipu.writeRegister(Ps2Ipu::kRegCmd, 0x70000002u);
    check(ipu.outputBytes() == 127, "Starved command leaked partial output");
    ipu.feedDmaInput(two.data() + 384, 384);
    check(ipu.outputBytes() == 127, "New output bypassed release latency");
    ipu.advance(Ps2Ipu::kEeCyclesPerMacroblock);
    std::vector<uint8_t> appended(expected.begin() + 897, expected.begin() + 1024);
    appended.insert(appended.end(), expected.begin(), expected.begin() + 2048);
    check(drain(ipu, 17) == appended, "Append/rollback after partial drain changed output");
    command(ipu, data, 16);
    ipu.takeOutput(prefix.data(), 3);
    ipu.reset();
    check(!ipu.busy() && ipu.outputBytes() == 0, "IPU reset retained output");
    command(ipu, one, 1);
    check(drain(ipu, 16) == std::vector<uint8_t>(expected.begin(), expected.begin() + 1024), "Reset/reuse changed output");
    const auto begin = std::chrono::steady_clock::now();
    uint8_t quadword[16];
    for (unsigned iteration = 0; iteration < 2000; ++iteration) {
        command(ipu, one, 1);
        while (ipu.outputBytes()) check(ipu.takeOutput(quadword, 16) == 16, "Quadword drain failed");
    }
    std::cout << "csc_2000_us=" << std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - begin).count() << '\n';
} catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
