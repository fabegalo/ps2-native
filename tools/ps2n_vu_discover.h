// VU microcode found in the game executable before it ever runs, so preparation compiles every program once.
// Microcode reaches micro memory through VIF MPG packets; the executable keeps them as DMA chains of MPG packets
// (one per 2 KiB) separated by short VIF codes. Each such run is rebuilt into a micro memory image; a packet over
// addresses the run already filled begins the next image, as uploads are often stored back to back. An image is
// taken as code when both instruction halves show the NOPs every VU program has; random data with an MPG-like
// word does not. Routines that other uploads call have no E bit and must show ten times the NOP density.
// Programs start where the executable calls them (VCALLMS immediates for VU0, MSCAL words), at the start of an
// uploaded segment, after the delay slot of an E bit, of an unconditional B or JR (code nothing falls into) and of
// BAL or JALR (where the callee returns, in any state), and where JR or JALR jumps through a VI just set from a
// constant. Programs of one image whose regions overlap become one
// program with several entries. Recorded programs (vu/programs.txt) stay the fallback for what this misses.
#pragma once

#include "ps2n_vu_programs.h"
#include "runtime/ps2_vu_isa.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace ps2n_vu {

struct Image {
    std::vector<uint8_t> code = std::vector<uint8_t>(0x4000, 0); // micro memory bytes
    std::vector<uint8_t> present = std::vector<uint8_t>(0x4000 / 8, 0); // per pair: uploaded by the run
    uint32_t lo = 0x4000, hi = 0;
};

struct Discovery {
    size_t images = 0, entries = 0, folded = 0;
    std::vector<Program> programs;
};

namespace detail {

inline uint32_t word_at(const std::vector<uint8_t>& bytes, size_t offset) {
    uint32_t word = 0;
    std::memcpy(&word, bytes.data() + offset, 4);
    return word;
}

inline bool mpg_at(const std::vector<uint8_t>& elf, size_t offset, uint32_t& addr, uint32_t& count) {
    const uint32_t code = word_at(elf, offset);
    if (((code >> 24) & 0x7Fu) != 0x4Au || (offset + 4) % 8) return false;
    count = (code >> 16) & 0xFFu;
    if (count == 0) count = 256;
    addr = (code & 0xFFFFu) * 8u;
    return addr + count * 8u <= 0x4000u && offset + 4 + count * 8u <= elf.size();
}

// VIF codes without data that sit between MPG packets of one upload: NOP, STCYCL, OFFSET, BASE, ITOP, STMOD,
// MSKPATH3, MARK, FLUSHE, FLUSH, FLUSHA, MSCAL, MSCALF, MSCNT.
inline bool short_vif(uint32_t code) {
    switch ((code >> 24) & 0x7Fu) {
    case 0x00: case 0x01: case 0x02: case 0x03: case 0x04: case 0x05: case 0x06: case 0x07:
    case 0x10: case 0x11: case 0x13: case 0x14: case 0x15: case 0x17: return true;
    default: return false;
    }
}

inline bool looks_like_code(const Image& image) {
    size_t pairs = 0, upperNop = 0, lowerNop = 0, ebits = 0;
    for (uint32_t pc = 0; pc < 0x4000; pc += 8) {
        if (!image.present[pc / 8]) continue;
        ++pairs;
        const uint32_t lower = word_at(image.code, pc), upper = word_at(image.code, pc + 4);
        upperNop += (upper & 0x7FFu) == 0x2FFu;
        lowerNop += lower == 0x8000033Cu;
        ebits += (upper >> 30) & 1u;
    }
    // Routines that other uploads call have no E bit of their own: without one, ten times the NOP density.
    if (pairs < 8) return false;
    if (ebits > 0) return upperNop * 50 >= pairs && lowerNop * 50 >= pairs;
    return upperNop * 5 >= pairs && lowerNop * 10 >= pairs;
}

}  // namespace detail

inline Discovery discover(const std::vector<uint8_t>& elf, const std::vector<Record>& recorded) {
    using namespace ps2x::vu;
    Discovery result;
    // Addresses the executable starts programs at.
    std::set<uint32_t> vcallms, mscal;
    for (size_t offset = 0; offset + 4 <= elf.size(); offset += 4) {
        const uint32_t word = detail::word_at(elf, offset);
        if ((word >> 26) == 0x12u && ((word >> 25) & 1u) && (word & 0x3Fu) == 0x38u)
            vcallms.insert(((word >> 6) & 0x7FFFu) * 8u);
        const uint32_t cmd = (word >> 24) & 0x7Fu;
        if ((cmd == 0x14u || cmd == 0x15u) && ((word >> 16) & 0xFFu) == 0) mscal.insert((word & 0xFFFFu) * 8u);
    }
    // Images: runs of MPG packets; identical images once.
    std::vector<Image> images;
    std::set<std::string> seen;
    std::vector<uint8_t> used(elf.size() / 4 + 1, 0);
    for (size_t start = 0; start + 4 <= elf.size(); start += 4) {
        uint32_t addr = 0, count = 0;
        if (used[start / 4] || !detail::mpg_at(elf, start, addr, count)) continue;
        Image image;
        for (size_t at = start; at + 4 <= elf.size();) {
            if (detail::mpg_at(elf, at, addr, count)) {
                // A packet over micro memory this run already filled starts the next upload (games keep several
                // back to back): it becomes an image of its own instead of overwriting this one.
                if (std::any_of(image.present.begin() + addr / 8, image.present.begin() + addr / 8 + count,
                                [](uint8_t present) { return present != 0; }))
                    break;
                used[at / 4] = 1;
                std::memcpy(image.code.data() + addr, elf.data() + at + 4, count * 8u);
                std::fill_n(image.present.begin() + addr / 8, count, uint8_t{1});
                image.lo = std::min(image.lo, addr);
                image.hi = std::max(image.hi, addr + count * 8u);
                at += 4 + count * 8u;
            } else if (detail::short_vif(detail::word_at(elf, at))) {
                at += 4;
            } else {
                break;
            }
        }
        if (!detail::looks_like_code(image)) continue;
        std::string key(reinterpret_cast<const char*>(image.present.data()), image.present.size());
        key.append(reinterpret_cast<const char*>(image.code.data()), image.code.size());
        if (seen.insert(std::move(key)).second) images.push_back(std::move(image));
    }
    result.images = images.size();

    // Targets register jumps take from a constant: IADDIU vi, vi0, imm and, within the next four pairs, with no
    // branch or other write of that VI between, a JR or JALR through it. Code of one upload jumps into another's
    // this way (back into its caller's loop); the target is a start wherever an image has it.
    std::set<uint32_t> constantTargets;
    for (const Image& image : images)
        for (uint32_t pc = image.lo; pc + 8 <= image.hi; pc += 8) {
            const uint32_t lower = detail::word_at(image.code, pc), upper = detail::word_at(image.code, pc + 4);
            if (!image.present[pc / 8] || ((upper >> 31) & 1u) || lowerOpHi(lower) != 0x08u || ((lower >> 11) & 0x1Fu))
                continue;
            const uint32_t reg = (lower >> 16) & 0x1Fu;
            const uint32_t target = ((((lower >> 21) & 0xFu) << 11) | (lower & 0x7FFu)) * 8u;
            for (uint32_t at = pc + 8; at < pc + 40 && at + 8 <= image.hi && image.present[at / 8]; at += 8) {
                const uint32_t next = detail::word_at(image.code, at), nextUpper = detail::word_at(image.code, at + 4);
                if ((nextUpper >> 31) & 1u) continue;
                if (isRegisterJump(next) && ((next >> 11) & 0x1Fu) == reg) {
                    constantTargets.insert(target);
                    break;
                }
                const uint32_t op = lowerOpHi(next);
                const bool writes = (op == 0x04u || op == 0x08u || op == 0x09u) && ((next >> 16) & 0x1Fu) == reg;
                if (writes || isStaticBranch(next) || isRegisterJump(next) || ((nextUpper >> 30) & 1u)) break;
            }
        }

    struct Cluster {
        uint32_t unit, lo, hi;
        const Image* image;
        std::vector<std::pair<uint32_t, std::string>> entries; // pc, state
    };
    std::vector<Cluster> clusters;
    for (const Image& image : images) {
        // VU0 code is called by VCALLMS and fits its 4 KiB; everything else is VU1's.
        bool vu0 = image.hi <= 0x1000u;
        if (vu0) {
            vu0 = false;
            for (const uint32_t pc : vcallms) vu0 = vu0 || (pc < 0x1000u && image.present[pc / 8]);
        }
        const Unit unit = vu0 ? Unit::VU0 : Unit::VU1;
        const uint32_t size = codeSizeOf(unit);
        std::set<uint32_t> starts;
        for (uint32_t pc = image.lo; pc < image.hi && pc < size; pc += 8) {
            if (!image.present[pc / 8]) continue;
            if (pc == 0 || !image.present[pc / 8 - 1]) starts.insert(pc);
            const uint32_t lower = detail::word_at(image.code, pc), upper = detail::word_at(image.code, pc + 4);
            const bool iBit = (upper >> 31) & 1u;
            // After the delay slot of an E bit, of B or JR (code nothing falls into), and of BAL or JALR: the return
            // point, which the callee's JR reaches in whatever state it leaves in. A settled entry there also serves
            // the states whose writes land before the code reads them.
            const uint32_t op = iBit ? 0u : lowerOpHi(lower);
            if (((upper >> 30) & 1u) || op == 0x20u || op == 0x24u || op == 0x21u || op == 0x25u)
                starts.insert(pc + 16);
        }
        for (const uint32_t pc : vu0 ? vcallms : mscal) starts.insert(pc);
        for (const uint32_t pc : constantTargets) starts.insert(pc);
        // Each start's region, where every pair of it was uploaded by this image and none is reserved.
        std::vector<std::pair<Region, uint32_t>> regions;
        for (const uint32_t pc : starts) {
            if (pc + 8 > size || !image.present[pc / 8]) continue;
            Region region;
            bool usable = true;
            const bool walked = walkRegion(unit, image.code.data(), size, pc, size / 8u, region,
                [&](uint32_t at, const DecodedPair& decoded) {
                    usable = usable && image.present[at / 8] && !decoded.upperUsage.reserved && !decoded.lowerUsage.reserved;
                });
            // Compiled code covers the whole region: all of it must come from this image.
            for (uint32_t at = region.lo; usable && at < region.hi; at += 8) usable = image.present[at / 8] != 0;
            if (walked && usable) regions.push_back({region, pc});
        }
        std::sort(regions.begin(), regions.end(), [](const auto& a, const auto& b) { return a.first.lo < b.first.lo; });
        for (const auto& [region, pc] : regions) {
            const bool join = !clusters.empty() && clusters.back().image == &image && region.lo < clusters.back().hi;
            if (!join) clusters.push_back({static_cast<uint32_t>(unit), region.lo, region.hi, &image, {}});
            Cluster& cluster = clusters.back();
            cluster.hi = std::max(cluster.hi, region.hi);
            cluster.entries.push_back({pc, std::string()});
            ++result.entries;
        }
    }
    // A recorded entry whose region lies in a cluster with the same bytes joins it.
    std::vector<Record> rest;
    for (const Record& record : recorded) {
        const uint32_t hi = record.lo + static_cast<uint32_t>(record.words.size()) * 4u;
        bool folded = false;
        for (Cluster& cluster : clusters) {
            if (cluster.unit != record.unit || record.lo < cluster.lo || hi > cluster.hi ||
                std::memcmp(cluster.image->code.data() + record.lo, record.words.data(), hi - record.lo) != 0)
                continue;
            if (std::find(cluster.entries.begin(), cluster.entries.end(), std::make_pair(record.pc, record.state)) ==
                cluster.entries.end())
                cluster.entries.push_back({record.pc, record.state});
            folded = true;
            break;
        }
        if (folded) ++result.folded;
        else rest.push_back(record);
    }
    // Programs match by unit and words wherever they sit, so equal ones from different images are one program.
    std::map<std::pair<uint32_t, std::vector<uint32_t>>, size_t> index;
    const auto add = [&](Program program) {
        auto [it, added] = index.emplace(std::make_pair(program.unit, program.words), result.programs.size());
        if (added) {
            result.programs.push_back(std::move(program));
            return;
        }
        auto& entries = result.programs[it->second].entries;
        for (const auto& entry : program.entries)
            if (std::find(entries.begin(), entries.end(), entry) == entries.end()) entries.push_back(entry);
    };
    for (const Cluster& cluster : clusters) {
        Program program{cluster.unit, cluster.lo, std::vector<uint32_t>((cluster.hi - cluster.lo) / 4), {}};
        std::memcpy(program.words.data(), cluster.image->code.data() + cluster.lo, cluster.hi - cluster.lo);
        for (const auto& [pc, state] : cluster.entries) program.entries.push_back({pc - cluster.lo, state});
        add(std::move(program));
    }
    for (Program& program : group(rest)) add(std::move(program));
    return result;
}

}  // namespace ps2n_vu
