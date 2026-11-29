// recomp/clobbers.py, ported: which callee-saved registers each function may leave changed.
#include "clobbers.h"

#include <algorithm>
#include <cstring>
#include <optional>
#include <set>
#include <unordered_set>
#include <vector>

namespace rc {

namespace {

constexpr uint64_t KEPT_X = 0x3FF80000, SP = 1ull << 31, FP = 1ull << 29, KEPT_V = 0xFFull << 40;

int64_t sx(uint32_t v, int bits) { return v >> (bits - 1) & 1 ? int64_t(v) - (int64_t(1) << bits) : int64_t(v); }

// The bit of a load's target register, 0 when it is none of KEPT (31 is XZR).
uint64_t reg(uint32_t n, bool v) { return v ? 1ull << (32 + n) & KEPT_V : 1ull << n & KEPT_X; }

// The registers of KEPT the instruction may write, base register updates included.
uint64_t writes(uint32_t w) {
    uint32_t op = w >> 25 & 0xF, rd = w & 31, rn = w >> 5 & 31;
    if ((op & 0b1110) == 0b1000) {  // data processing, immediate
        if (rd != 31) return 1ull << rd & KEPT_X;
        uint32_t k = w >> 23 & 7;  // add/sub and logical write SP, except their flag-setting forms
        if (k == 2 || k == 3) return w >> 29 & 1 ? 0 : SP;
        return k == 4 && (w >> 29 & 3) != 3 ? SP : 0;
    }
    if ((op & 0b1110) == 0b1010)  // branches, exceptions, system: only MRS and SYSL write a register
        return (w & 0xFFE00000) == 0xD5200000 ? 1ull << rd & KEPT_X : 0;
    if ((op & 0b0101) == 0b0100) {  // loads and stores
        uint32_t k = w >> 27 & 7, rt2 = w >> 10 & 31;
        bool v = w >> 26 & 1, load = w >> 22 & 1;
        uint64_t base = 1ull << rn & (KEPT_X | SP);
        if (k == 5)  // pairs
            return (load ? reg(rd, v) | reg(rt2, v) : 0) | (w >> 23 & 1 ? base : 0);
        if (k == 7) {  // single register
            uint64_t m = load || ((w >> 23 & 1) && !v) ? reg(rd, v) : 0;
            if (!(w >> 24 & 1)) {
                if (!(w >> 21 & 1)) return m | (w >> 10 & 1 ? base : 0);  // post- and pre-index
                if ((w >> 10 & 3) != 2) return reg(rd, v) | base;         // atomics, authenticated loads
            }
            return m;
        }
        if (k == 3) return reg(rd, v);  // literal
        if (v) {                        // structures: up to four registers
            uint64_t m = 0;
            for (uint32_t j = 0; j < (load ? 4u : 0u); j++) m |= reg((rd + j) % 32, true);
            return m | (w >> 23 & 1 ? base : 0);
        }
        // exclusive, ordered, compare and swap, tags: whatever their fields name
        return reg(rd, false) | reg(rt2, false) | reg(w >> 16 & 31, false) | (k == 1 ? 0 : base);
    }
    if ((op & 0b0111) == 0b0101) {  // data processing, register
        if (rd != 31) return 1ull << rd & KEPT_X;
        return (w & 0x3FE00000) == 0x0B200000 ? SP : 0;  // add/sub, extended register
    }
    if ((op & 0b0111) == 0b0111) {  // SIMD and floating point
        if ((w & 0x5F203C00) == 0x1E202000 || (w & 0x5F200C00) == 0x1E200400) return 0;  // fcmp, fccmp
        // conversions to and moves of a general register
        if ((w & 0x5F20FC00) == 0x1E200000 || (w & 0x5F200000) == 0x1E000000) {
            uint32_t o = w >> 16 & 7;
            return reg(rd, o == 2 || o == 3 || o == 7);
        }
        if ((w & 0xBFE08400) == 0x0E000400) {  // copies: smov and umov
            uint32_t o = w >> 11 & 15;
            return reg(rd, o != 5 && o != 7);
        }
        return reg(rd, true);
    }
    return KEPT;  // SVE and unallocated: nothing the Switch runs
}

struct Access {
    uint32_t regs[2];
    int count;
    int64_t size, offset;
    int mode;  // 1 post-, 2 no, 3 pre-index
};

// A plain load or store pair / single.
std::optional<Access> frame_access(uint32_t w) {
    bool v = w >> 26 & 1;
    if ((w >> 27 & 7) == 5) {
        uint32_t opc = w >> 30;
        if (opc == 3 || (opc == 1 && !v)) return std::nullopt;
        int64_t size = v ? 4 << opc : opc == 2 ? 8 : 4;
        int mode = int(w >> 23 & 3);
        return Access{{w & 31, w >> 10 & 31}, 2, size, sx(w >> 15 & 0x7F, 7) * size, mode ? mode : 2};
    }
    uint32_t opc = w >> 22 & 3;
    if (!v && opc > 1) return std::nullopt;
    int64_t size = int64_t(1) << (w >> 30 | (v ? opc >> 1 << 2 : 0));
    if (w >> 24 & 1) return Access{{w & 31, 0}, 1, size, int64_t(w >> 10 & 0xFFF) * size, 2};
    if (w >> 21 & 1) return std::nullopt;
    static constexpr int kMode[4] = {2, 1, 2, 3};
    return Access{{w & 31, 0}, 1, size, sx(w >> 12 & 0x1FF, 9), kMode[w >> 10 & 3]};
}

using Delta = std::optional<int64_t>;

// sp, fp: SP and x29 relative to the SP at the entry (none: unknown); ch: changed registers; saved: the frame slots
// (offset, size) that hold a register's value from the entry
struct State {
    Delta sp, fp;
    uint64_t ch = 0;
    struct Slot {
        int64_t offset, size;
        uint64_t bit;
        bool operator==(const Slot&) const = default;
    };
    std::vector<Slot> saved;  // sorted by (offset, size)
    bool operator==(const State&) const = default;

    const Slot* slot(int64_t o, int64_t n) const {
        for (const Slot& q : saved)
            if (q.offset == o && q.size == n) return &q;
        return nullptr;
    }
    void drop(int64_t lo, int64_t hi) {
        std::erase_if(saved, [&](const Slot& q) { return q.offset < hi && lo < q.offset + q.size; });
    }
};

uint64_t get(const Clobbers& c, uint64_t a) {
    auto it = c.find(a);
    return it == c.end() ? 0 : it->second;
}

// The mask f may leave changed; refs: the functions it calls or branches to
uint64_t flow(const Analysis& an, const Function& f, const std::vector<uint32_t>& words, uint64_t t0, const Clobbers& clob,
              std::unordered_set<uint64_t>& refs) {
    uint64_t out = 0;
    std::unordered_map<uint64_t, State> seen;
    std::vector<std::pair<uint64_t, State>> work;
    work.push_back({f.start, State{0, std::nullopt, 0, {}}});
    auto leaves = [&](const State& s) { return s.ch | (s.sp != Delta(0) ? SP : 0); };
    while (!work.empty()) {
        auto [a, s] = std::move(work.back());
        work.pop_back();
        for (bool join = true;;) {
            if (!(f.start <= a && a < f.end)) {
                // Runs on into what follows. Past a call at the end of an FDE, that call does not return.
                uint32_t w = words[(a - 4 - t0) >> 2];
                if (!(f.fde && (w >> 26 == 0x25 || (w & 0xFFFFFC1F) == 0xD63F0000))) {
                    refs.insert(a);
                    out |= leaves(s) | get(clob, a);
                }
                break;
            }
            auto prev = seen.find(a);
            if (join) {  // a block's start: merge with what reached it before
                if (prev != seen.end()) {
                    const State& p = prev->second;
                    if (s.sp != p.sp) s.sp.reset();
                    if (s.fp != p.fp) s.fp.reset();
                    s.ch |= p.ch;
                    std::erase_if(s.saved, [&](const State::Slot& q) {
                        const State::Slot* o = p.slot(q.offset, q.size);
                        return !o || o->bit != q.bit;
                    });
                    if (s == p) break;
                }
                seen[a] = s;
                join = false;
            } else if (prev != seen.end()) {
                join = true;
                continue;
            }
            uint32_t w = words[(a - t0) >> 2];
            if ((w >> 26 & 7) == 5) {  // branches, exceptions, system
                std::vector<uint64_t> targets;
                bool falls = true;
                if (w >> 26 == 0x25) {  // bl
                    uint64_t t = a + uint64_t(sx(w & 0x3FFFFFF, 26) * 4);
                    refs.insert(t);
                    uint64_t c = get(clob, t);
                    s.ch |= c & ~SP;
                    if (c & SP) s.sp.reset();
                    if (c & FP) s.fp.reset();
                } else if (w >> 26 == 0x05) {  // b
                    targets = {a + uint64_t(sx(w & 0x3FFFFFF, 26) * 4)};
                    falls = false;
                } else if ((w & 0xFF000010) == 0x54000000 || (w >> 25 & 0x3F) == 0x1A) {  // b.cond, cbz, cbnz
                    targets = {a + uint64_t(sx(w >> 5 & 0x7FFFF, 19) * 4)};
                } else if ((w >> 25 & 0x3F) == 0x1B) {  // tbz, tbnz
                    targets = {a + uint64_t(sx(w >> 5 & 0x3FFF, 14) * 4)};
                } else if (w >> 25 == 0x6B) {
                    if ((w & 0xFFFFFC1F) != 0xD63F0000) {  // not blr: br, ret
                        falls = false;
                        if ((w & 0xFFFFFC1F) == 0xD61F0000) {
                            auto jt = an.jump_tables.find(a);
                            if (jt != an.jump_tables.end()) targets = jt->second;
                        }
                        if (targets.empty()) out |= leaves(s);
                    }
                } else if ((w & 0xFFE0001F) == 0xD4200000) {  // brk
                    falls = false;
                } else {
                    s.ch |= writes(w);
                }
                for (uint64_t t : targets) {
                    if (f.start <= t && t < f.end) {
                        work.push_back({t, s});
                    } else {
                        refs.insert(t);
                        out |= leaves(s) | get(clob, t);
                    }
                }
                if (!falls) break;
                a += 4;
                continue;
            }
            if (w >> 16 == 0) break;  // udf
            uint32_t k = w >> 27 & 7, rn = w >> 5 & 31;
            if ((w >> 25 & 0b0101) == 0b0100 && (k == 5 || k == 7) && (rn == 29 || rn == 31)) {
                auto acc = frame_access(w);
                if (!acc) {
                    uint64_t m = writes(w);
                    s.ch |= m & ~SP;
                    if (m & SP) s.sp.reset();
                    if (m & FP) s.fp.reset();
                    a += 4;
                    continue;
                }
                bool v = w >> 26 & 1;
                bool load = !v && k == 7 ? (w >> 22 & 3) != 0 : (w >> 22 & 1) != 0;
                Delta base = rn == 31 ? s.sp : s.fp, at;
                if (base) at = acc->mode == 1 ? *base : *base + acc->offset;
                for (int j = 0; j < acc->count; j++) {
                    uint64_t bit = reg(acc->regs[j], v);
                    if (load) {
                        const State::Slot* q = at ? s.slot(*at + j * acc->size, acc->size) : nullptr;
                        if (bit && acc->size >= 8 && q && q->bit == bit) s.ch &= ~bit;
                        else s.ch |= bit;
                        if (bit == FP) s.fp.reset();
                    } else if (at) {
                        int64_t lo = *at + j * acc->size, hi = lo + acc->size;
                        if (bit && acc->size >= 8 && !(s.ch & bit)) {
                            const State::Slot* q = s.slot(lo, acc->size);
                            if (!q || q->bit != bit) {
                                s.drop(lo, hi);
                                State::Slot n{lo, acc->size, bit};
                                auto pos = std::find_if(s.saved.begin(), s.saved.end(), [&](const State::Slot& o) {
                                    return std::pair(o.offset, o.size) > std::pair(n.offset, n.size);
                                });
                                s.saved.insert(pos, n);
                            }
                        } else {
                            s.drop(lo, hi);
                        }
                    }
                }
                if (acc->mode != 2) {
                    Delta n;
                    if (base) n = *base + acc->offset;
                    if (rn == 31) {
                        s.sp = n;
                    } else {
                        s.fp = n;
                        s.ch |= FP;
                    }
                }
                a += 4;
                continue;
            }
            if (uint64_t m = writes(w)) {
                int64_t imm = int64_t(w >> 10 & 0xFFF) << (w >> 22 & 1 ? 12 : 0);
                if (w >> 30 & 1) imm = -imm;
                // add / sub (immediate, 64-bit) from SP or x29
                Delta src;
                if ((w & 0xBF000000) == 0x91000000 && (rn == 29 || rn == 31)) src = rn == 31 ? s.sp : s.fp;
                if (src) src = *src + imm;
                if (m & SP) s.sp = src;
                if (m & FP) s.fp = src;
                s.ch |= m & ~SP;
            }
            a += 4;
        }
    }
    return out & KEPT;
}

}  // namespace

Clobbers analyze_clobbers(const Analysis& an, const Clobbers& extra) {
    uint64_t t0 = an.module->text[0];
    std::vector<uint32_t> words(an.module->text[1] / 4);
    std::memcpy(words.data(), an.module->image.data() + t0, words.size() * 4);
    Clobbers own, clob = extra;
    std::unordered_map<uint64_t, std::set<uint64_t>> callers;
    std::map<uint64_t, const Function*> by_start;
    for (const Function& f : an.functions)
        if (!an.plt.count(f.start)) by_start[f.start] = &f;
    std::set<uint64_t> todo;
    for (auto& [a, f] : by_start) todo.insert(a);
    while (!todo.empty()) {
        std::set<uint64_t> again;
        for (uint64_t s : todo) {
            std::unordered_set<uint64_t> refs;
            uint64_t m = flow(an, *by_start[s], words, t0, clob, refs);
            for (uint64_t t : refs) callers[t].insert(s);
            if (m & ~get(clob, s)) {
                clob[s] |= m;
                for (uint64_t c : callers[s]) again.insert(c);
            }
            if (m) own[s] |= m;
        }
        todo = std::move(again);
    }
    return own;
}

}  // namespace rc
