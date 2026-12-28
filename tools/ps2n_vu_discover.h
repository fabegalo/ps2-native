// VU microcode found in the game executable before it ever runs, so preparation compiles every program once.
// Microcode reaches micro memory through VIF MPG packets; the executable keeps them as DMA chains of MPG packets
// (one per 2 KiB) separated by short VIF codes. Each such run is rebuilt into a micro memory image; a packet over
// addresses the run already filled begins the next image, as uploads are often stored back to back. An image is
// taken as code when both instruction halves show the NOPs every VU program has; random data with an MPG-like
// word does not. Routines that other uploads call have no E bit and must show ten times the NOP density.
// Programs start where the executable calls them (VCALLMS immediates for VU0, MSCAL words), at the start of an
// uploaded segment, after the delay slot of an E bit, of an unconditional B or JR (code nothing falls into) and of
// BAL or JALR (where the callee returns, in any state), after an XGKICK (where the core resumes compiled code after
// running it while PATH1 is busy), and where JR or JALR jumps through a VI just set from a
// constant, or loaded from a table the program stores such constants in. Programs of one image whose regions overlap become one program with several entries.
// Microcode also sits in the executable outside MPG packets: a routine library the game uploads or copies into the
// programs it assembles itself (stub calls to resident routines with routine bodies inlined between them), each
// routine aligned after zero pairs. It is
// found by the NOP words of both halves, which neither EE code nor its COP2 macros use, and compiled twice: each
// routine whole, and its body without the JR or E bit that ends it, which leaves for the core where the copy ends.
// Preparation reads only the original files: records of earlier sessions are diagnostics, never an input here.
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

// Align independent source images and separate their upload runs with a non-VIF word.
inline void append_image(std::vector<uint8_t>& input, const std::vector<uint8_t>& image) {
    if (image.empty()) return;
    if (!input.empty()) input.resize((input.size() + 4 + 15) / 16 * 16, 0xFF);
    input.insert(input.end(), image.begin(), image.end());
}

struct Image {
    std::vector<uint8_t> code = std::vector<uint8_t>(0x4000, 0); // micro memory bytes
    std::vector<uint8_t> present = std::vector<uint8_t>(0x4000 / 8, 0); // per pair: uploaded by the run
    uint32_t lo = 0x4000, hi = 0;
    bool raw = false; // a library outside MPG packets: laid out from address 0, VU1, positions not the game's
};

struct Discovery {
    size_t images = 0, rawImages = 0, entries = 0, bodies = 0;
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

// The NOP of either half exactly: an upper NOP has no destination (a COP2 VNOP macro of EE code differs there).
inline bool nop_pair(uint32_t lower, uint32_t upper) {
    return (upper & 0x07FFFFFFu) == 0x2FFu || lower == 0x8000033Cu;
}

// Raw microcode: 8-byte aligned runs outside the MPG uploads where pairs with a NOP are never more than
// kRawGap pairs apart (kRawDenseGap where every pair between is a VU instruction, as in the tight loop of a routine),
// at least kRawMinPairs long, and a NOP in at least a quarter of the pairs.
constexpr size_t kRawGap = 16, kRawDenseGap = 128, kRawMinPairs = 8;

inline bool dense_code(const std::vector<uint8_t>& elf, size_t from, size_t to) {
    if ((to - from) / 8 > kRawDenseGap) return false;
    for (; from < to; from += 8) {
        const ps2x::vu::DecodedPair pair = ps2x::vu::decodePairAt(ps2x::vu::Unit::VU1, elf.data() + from, 0);
        if (pair.upperUsage.reserved || pair.lowerUsage.reserved) return false;
    }
    return true;
}

inline std::vector<std::pair<size_t, size_t>> raw_runs(const std::vector<uint8_t>& elf, const std::vector<uint8_t>& uploaded) {
    std::vector<std::pair<size_t, size_t>> runs; // byte offsets, end exclusive
    size_t start = 0, last = 0, nops = 0;
    bool open = false;
    const auto close = [&] {
        const size_t pairs = (last + 8 - start) / 8;
        if (open && pairs >= kRawMinPairs && nops * 4 >= pairs) runs.push_back({start, last + 8});
        open = false;
    };
    for (size_t at = 0; at + 8 <= elf.size(); at += 8) {
        if (uploaded[at / 4] || uploaded[at / 4 + 1]) {
            close();
            continue;
        }
        if (!nop_pair(word_at(elf, at), word_at(elf, at + 4))) continue;
        if (open && (at - last) / 8 > kRawGap && !dense_code(elf, last + 8, at)) close();
        if (!open) {
            open = true;
            start = at;
            nops = 0;
        }
        last = at;
        ++nops;
    }
    close();
    return runs;
}

// Past all-zero pairs from `pc`, or also past pairs of two NOPs: the padding that aligns the next routine (to 16
// bytes in libraries).
inline uint32_t past_padding(const Image& image, uint32_t pc, bool nops = false) {
    while (pc + 8 <= image.hi && image.present[pc / 8]) {
        const uint32_t lower = word_at(image.code, pc), upper = word_at(image.code, pc + 4);
        if (!(lower == 0 && upper == 0) && !(nops && lower == 0x8000033Cu && upper == 0x2FFu)) break;
        pc += 8;
    }
    return pc;
}

inline bool is_xgkick(uint32_t lower) {
    return ps2x::vu::lowerOpHi(lower) == 0x40u && ((lower >> 6) & 0x1Fu) == 0x1Bu && (lower & 0x3Fu) == 0x3Cu;
}

// A routine ends at a JR (not in an I-bit pair) or an E bit; its delay slot follows.
inline bool ends_routine(uint32_t lower, uint32_t upper) {
    return ((upper >> 30) & 1u) || (!((upper >> 31) & 1u) && ps2x::vu::lowerOpHi(lower) == 0x24u);
}

// Entry points a program stores in its own data and jumps to later (one per bone count in a skinning loop):
// constants set with IADDIU and stored with ISW a few pairs on, where some JR or JALR takes its VI from an ILW.
inline std::vector<uint32_t> stored_jump_targets(const Image& image) {
    constexpr uint32_t kWindow = 8 * 8; // bytes
    const auto lower_at = [&](uint32_t pc) { // zero for a pair that is absent or holds an immediate
        const bool code = pc + 8 <= image.hi && image.present[pc / 8] && !((word_at(image.code, pc + 4) >> 31) & 1u);
        return code ? word_at(image.code, pc) : 0u;
    };
    std::vector<uint32_t> targets;
    bool jumps = false;
    for (uint32_t pc = image.lo; pc + 8 <= image.hi; pc += 8) {
        const uint32_t lower = lower_at(pc), op = ps2x::vu::lowerOpHi(lower), reg = (lower >> 16) & 0x1Fu;
        const bool load = op == 0x04u, constant = op == 0x08u && !((lower >> 11) & 0x1Fu);
        if (!load && !constant) continue;
        for (uint32_t at = pc + 8; at <= pc + kWindow; at += 8) {
            const uint32_t next = lower_at(at), nextOp = ps2x::vu::lowerOpHi(next);
            if (load && ps2x::vu::isRegisterJump(next) && ((next >> 11) & 0x1Fu) == reg) jumps = true;
            if (constant && nextOp == 0x05u && ((next >> 16) & 0x1Fu) == reg) {
                targets.push_back(((((lower >> 21) & 0xFu) << 11) | (lower & 0x7FFu)) * 8u);
                break;
            }
            if ((nextOp == 0x04u || nextOp == 0x08u || nextOp == 0x09u) && ((next >> 16) & 0x1Fu) == reg) break;
        }
    }
    if (!jumps) targets.clear();
    return targets;
}

}  // namespace detail

inline Discovery discover(const std::vector<uint8_t>& elf) {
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
    std::vector<uint8_t> used(elf.size() / 4 + 2, 0), uploaded(elf.size() / 4 + 2, 0);
    for (size_t start = 0; start + 4 <= elf.size(); start += 4) {
        uint32_t addr = 0, count = 0;
        if (used[start / 4] || !detail::mpg_at(elf, start, addr, count)) continue;
        Image image;
        size_t end = start;
        for (size_t at = start; at + 4 <= elf.size(); end = at) {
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
        std::fill(uploaded.begin() + start / 4, uploaded.begin() + end / 4, uint8_t{1});
        std::string key(reinterpret_cast<const char*>(image.present.data()), image.present.size());
        key.append(reinterpret_cast<const char*>(image.code.data()), image.code.size());
        if (seen.insert(std::move(key)).second) images.push_back(std::move(image));
    }
    // Raw microcode, each run from address 0 in pieces of at most micro memory, cut after a routine's delay slot.
    for (const auto& [runStart, runEnd] : detail::raw_runs(elf, uploaded)) {
        for (size_t from = runStart; from < runEnd;) {
            size_t to = std::min(runEnd, from + 0x4000);
            if (to < runEnd)
                for (size_t at = to - 16; at > from; at -= 8)
                    if (detail::ends_routine(detail::word_at(elf, at), detail::word_at(elf, at + 4))) {
                        to = at + 16;
                        break;
                    }
            Image image;
            image.raw = true;
            std::memcpy(image.code.data(), elf.data() + from, to - from);
            std::fill_n(image.present.begin(), (to - from) / 8, uint8_t{1});
            image.lo = 0;
            image.hi = static_cast<uint32_t>(to - from);
            std::string key(reinterpret_cast<const char*>(image.present.data()), image.present.size());
            key.append(reinterpret_cast<const char*>(image.code.data()), image.code.size());
            if (seen.insert(std::move(key)).second) {
                images.push_back(std::move(image));
                ++result.rawImages;
            }
            from = to;
        }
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
        // VU0 code is called by VCALLMS and fits its 4 KiB; everything else is VU1's, raw libraries included.
        bool vu0 = !image.raw && image.hi <= 0x1000u;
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
            // Nothing falls past an E bit, B or JR: what starts there is the next routine, after its alignment.
            if (((upper >> 30) & 1u) || op == 0x20u || op == 0x24u) {
                starts.insert(detail::past_padding(image, pc + 16));
                starts.insert(detail::past_padding(image, pc + 16, true));
            } else if (op == 0x21u || op == 0x25u)
                starts.insert(pc + 16);
            // An XGKICK while the last PATH1 transfer is busy leaves that pair to the core, which resumes compiled
            // code at the next one.
            if (!iBit && detail::is_xgkick(lower)) starts.insert(pc + 8);
        }
        // Addresses mean nothing in a raw library: it lies from 0 here, wherever the game puts its routines.
        if (!image.raw) {
            for (const uint32_t pc : vu0 ? vcallms : mscal) starts.insert(pc);
            for (const uint32_t pc : constantTargets) starts.insert(pc);
            for (const uint32_t pc : detail::stored_jump_targets(image)) starts.insert(pc);
        }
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
    // Routine bodies of raw libraries: from the start after the previous routine's delay slot up to the JR or E bit
    // ending it, without them, and where a branch goes past that one, also up to the one none does. A copy inlined
    // into a program the game assembles matches this, and compiled code leaves where the body ends, for the core to
    // run what the game put after it. Entries: the body start, the targets of its branches (loops the core may reach
    // by a taken branch), and where the core goes on after a call, the end of a path or an XGKICK, as above.
    const auto add_body = [&](const Image& image, uint32_t start, uint32_t end) {
        if (end <= start) return;
        Program body{static_cast<uint32_t>(Unit::VU1), start, std::vector<uint32_t>((end - start) / 4), {}};
        std::memcpy(body.words.data(), image.code.data() + start, end - start);
        const auto enter = [&](uint32_t target) {
            if (target < start || target >= end) return;
            std::pair<uint32_t, std::string> entry(target - start, std::string());
            if (std::find(body.entries.begin(), body.entries.end(), entry) == body.entries.end())
                body.entries.push_back(std::move(entry));
        };
        enter(start);
        for (uint32_t at = start; at < end; at += 8) {
            const DecodedPair decoded = decodePairAt(Unit::VU1, image.code.data(), at);
            if (decoded.upperUsage.reserved || decoded.lowerUsage.reserved) return;
            const uint32_t lower = decoded.iBit ? 0u : decoded.lower, op = lowerOpHi(lower);
            if (isStaticBranch(lower)) enter(branchTargetOf(at, lower, 0x4000u));
            if (op == 0x20u || op == 0x24u || decoded.eBit) {
                enter(detail::past_padding(image, at + 16));
                enter(detail::past_padding(image, at + 16, true));
            } else if (op == 0x21u || op == 0x25u) {
                enter(at + 16);
            }
            if (detail::is_xgkick(lower)) enter(at + 8);
        }
        result.entries += body.entries.size();
        ++result.bodies;
        add(std::move(body));
    };
    for (const Image& image : images) {
        if (!image.raw) continue;
        uint32_t start = 0, whole = 0, reach = 0;
        for (uint32_t pc = 0; pc + 8 <= image.hi; pc += 8) {
            const uint32_t upper = detail::word_at(image.code, pc + 4);
            const uint32_t lower = (upper >> 31) & 1u ? 0u : detail::word_at(image.code, pc);
            if (isStaticBranch(lower) && lowerOpHi(lower) != 0x21u) {
                const uint32_t target = branchTargetOf(pc, lower, 0x4000u);
                if (target < image.hi) reach = std::max(reach, target);
            }
            if (!detail::ends_routine(lower, upper)) continue;
            add_body(image, start, pc);
            const bool last = reach <= pc + 8;
            if (last && whole != start) add_body(image, whole, pc);
            start = detail::past_padding(image, pc + 16);
            if (last) whole = start;
        }
    }
    return result;
}

}  // namespace ps2n_vu
