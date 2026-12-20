// Static VU microcode discovery (tools/ps2n_vu_discover.h): uploads stored back to back over the same micro memory
// become separate images, routines without an E bit are code only with dense NOPs, and a word no VIF code uses
// ends an upload run (generate_vu_programs puts one between the files it scans together). Return points of
// BAL/JALR and constant register-jump targets are entries. A routine library outside MPG packets is found by its
// NOP words and gives each routine whole and its body without the JR that ends it; EE COP2 macros are not code.
#include "ps2n_vu_discover.h"

#include <cstdio>
#include <cstdlib>

namespace {
constexpr uint32_t kLowerNop = 0x8000033Cu, kUpperNop = 0x000002FFu, kEBit = 0x40000000u;
constexpr uint32_t kJrVi15 = 0x48007800u, kJalrVi15Vi14 = 0x4A0F7000u;

void put(std::vector<uint8_t>& bytes, uint32_t word) {
    for (int i = 0; i < 4; ++i) bytes.push_back(static_cast<uint8_t>(word >> (8 * i)));
}

// VIF NOP, then MPG of `pairs` to micro memory `addr`: the packet data lands 8-byte aligned.
void upload(std::vector<uint8_t>& bytes, uint32_t addr, const std::vector<std::pair<uint32_t, uint32_t>>& pairs) {
    put(bytes, 0);
    put(bytes, 0x4A000000u | (static_cast<uint32_t>(pairs.size() & 0xFFu) << 16) | (addr / 8u));
    for (const auto& [lower, upper] : pairs) {
        put(bytes, lower);
        put(bytes, upper);
    }
}

// A program of `pairs` pairs ending with an E bit and its delay slot; `tag` makes its bytes differ.
std::vector<std::pair<uint32_t, uint32_t>> program(size_t pairs, uint32_t tag) {
    std::vector<std::pair<uint32_t, uint32_t>> code(pairs, {kLowerNop, kUpperNop});
    code[0] = {0x3F800000u + tag, kUpperNop | 0x80000000u}; // I bit: the lower word is an immediate
    code[pairs - 2].second |= kEBit;
    return code;
}

int failures = 0;
void expect(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}
} // namespace

int main() {
    {
        // The packed loader has no uploads. Its expanded EE payload supplies the VU program.
        std::vector<uint8_t> loader(13, 0xFF), payload;
        ps2n_vu::append_image(loader, {});
        expect(loader.size() == 13 && ps2n_vu::discover(loader).images == 0, "no payload, no program");
        upload(payload, 0, program(16, 1));
        ps2n_vu::append_image(loader, payload);
        const auto found = ps2n_vu::discover(loader);
        expect(found.images == 1 && found.programs.size() == 1, "aligned payload supplies one program");
    }
    {
        // Two programs uploaded to address 0, one after the other in the file: two images, not one overwritten.
        std::vector<uint8_t> bytes;
        upload(bytes, 0, program(16, 1));
        upload(bytes, 0, program(12, 2));
        const auto found = ps2n_vu::discover(bytes);
        expect(found.images == 2, "back-to-back uploads over the same micro memory are two images");
        expect(found.programs.size() == 2, "each image gives its program");
    }
    {
        // A routine other uploads call: no E bit, returns through JR, dense NOPs.
        std::vector<std::pair<uint32_t, uint32_t>> routine(16, {kLowerNop, kUpperNop});
        routine[14].first = kJrVi15;
        std::vector<uint8_t> bytes;
        upload(bytes, 0x800, routine);
        expect(ps2n_vu::discover(bytes).images == 1, "an E-bit-free routine with dense NOPs is code");

        // The same shape with few NOPs is data, as an MPG-like word before arbitrary words is.
        for (size_t i = 0; i < routine.size(); ++i)
            if (i % 8) routine[i] = {0x12345678u + static_cast<uint32_t>(i), 0x0BADC0DEu};
        std::vector<uint8_t> data;
        upload(data, 0x800, routine);
        expect(ps2n_vu::discover(data).images == 0, "an E-bit-free run with sparse NOPs is data");
    }
    {
        // Without a separator, an upload to another address continues the image; a word no VIF code uses ends it.
        std::vector<uint8_t> joined, separated;
        upload(joined, 0, program(16, 3));
        upload(joined, 0x400, program(16, 4));
        upload(separated, 0, program(16, 3));
        std::vector<uint8_t> next;
        upload(next, 0x400, program(16, 4));
        ps2n_vu::append_image(separated, next);
        expect(ps2n_vu::discover(joined).images == 1, "uploads to distinct addresses in one run form one image");
        expect(ps2n_vu::discover(separated).images == 2, "a non-VIF word ends the upload run");
    }
    {
        // A call through JALR: where the callee returns is an entry of its own, settled.
        auto code = program(16, 5);
        code[4].first = kJalrVi15Vi14;
        std::vector<uint8_t> bytes;
        upload(bytes, 0, code);
        const auto found = ps2n_vu::discover(bytes);
        bool returnEntry = false;
        for (const auto& found_program : found.programs)
            for (const auto& [offset, state] : found_program.entries)
                returnEntry = returnEntry || (found_program.lo + offset == 6 * 8 && state.empty());
        expect(returnEntry, "the return point of a JALR is a settled entry");
    }
    {
        // A routine of another upload jumps through a VI set from a constant: the target is an entry of the image
        // that holds it.
        std::vector<std::pair<uint32_t, uint32_t>> routine(16, {kLowerNop, kUpperNop});
        routine[2].first = 0x100E0004u; // IADDIU vi14, vi0, 4: 0x20
        routine[4].first = kJalrVi15Vi14;
        std::vector<uint8_t> bytes;
        upload(bytes, 0, program(16, 6));
        for (int i = 0; i < 4; ++i) put(bytes, 0xFFFFFFFFu);
        upload(bytes, 0x800, routine);
        const auto found = ps2n_vu::discover(bytes);
        bool target = false;
        for (const auto& found_program : found.programs)
            for (const auto& [offset, state] : found_program.entries)
                target = target || (found_program.lo + offset == 0x20 && state.empty());
        expect(target, "a constant register-jump target is an entry");
    }
    {
        // A library of two routines between EE words, no MPG packet: each routine whole, and its body alone.
        std::vector<uint8_t> bytes;
        for (int i = 0; i < 64; ++i) put(bytes, 0x27BDFFF0u + static_cast<uint32_t>(i)); // EE code
        std::vector<std::pair<uint32_t, uint32_t>> library;
        const auto routine = [&](size_t pairs, uint32_t tag) {
            for (size_t i = 0; i < pairs; ++i)
                library.push_back(i % 2 ? std::make_pair(kLowerNop, 0x01E0295Eu + tag + static_cast<uint32_t>(i))
                                        : std::make_pair(0x81E81B3Cu, kUpperNop));
            library.push_back({kJrVi15, kUpperNop});
            library.push_back({kLowerNop, kUpperNop});
            library.push_back({0u, 0u}); // alignment padding before the next routine
        };
        routine(6, 0x100);
        routine(9, 0x200);
        for (const auto& [lower, upper] : library) {
            put(bytes, lower);
            put(bytes, upper);
        }
        for (int i = 0; i < 64; ++i) put(bytes, 0x27BDFFF0u + static_cast<uint32_t>(i));
        const auto found = ps2n_vu::discover(bytes);
        expect(found.rawImages == 1, "a routine library outside MPG packets is one raw image");
        expect(found.bodies == 2, "each routine of the library gives its body");
        const auto has = [&](size_t from, size_t pairs) {
            std::vector<uint32_t> words;
            for (size_t i = from; i < from + pairs; ++i) {
                words.push_back(library[i].first);
                words.push_back(library[i].second);
            }
            for (const auto& program : found.programs)
                if (program.words == words && program.unit == 1 && !program.entries.empty()) return true;
            return false;
        };
        expect(has(0, 8) && has(9, 11), "each routine is compiled whole, with its JR and delay slot, after padding");
        expect(has(0, 6), "the first routine's body is compiled without its JR");
        expect(has(9, 9), "the second routine's body, after the padding, is compiled without its JR");

        // EE code full of COP2 macros (VNOP is 0x4A0002FF) is not microcode.
        std::vector<uint8_t> macros;
        for (int i = 0; i < 64; ++i) put(macros, i % 3 ? 0x4A0002FFu : 0x4BC0109Cu);
        expect(ps2n_vu::discover(macros).rawImages == 0, "EE COP2 macros are not raw microcode");
    }
    if (failures) return EXIT_FAILURE;
    std::printf("VU discovery splits uploads, finds raw routine libraries and their bodies, stops at non-VIF words\n");
    return EXIT_SUCCESS;
}
