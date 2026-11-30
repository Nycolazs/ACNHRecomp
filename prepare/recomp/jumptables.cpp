// recomp/jumptables.py, ported: jump tables by reaching definitions. See there for what it looks for and why.
#include "jumptables.h"

#include <algorithm>
#include <array>
#include <optional>

#include "clobbers.h"

namespace rc {

namespace {

constexpr uint64_t GP = 0x7FFFFFFF, CALL = 0x4007FFFF, KEPT_X = 0x3FF80000;  // x0-x30; x0-x18, x30; x19-x29
constexpr uint64_t M32 = 0xFFFFFFFF, M64 = ~0ull;
constexpr size_t MAX_CONSTS = 4, MAX_WINDOW = 256;
constexpr uint64_t MAX_PROVEN = 4096;  // the most entries read when what the index can be says how many there are

int64_t sx(uint32_t v, int bits) { return v >> (bits - 1) & 1 ? int64_t(v) - (int64_t(1) << bits) : int64_t(v); }

uint64_t low_bits(uint32_t n) { return n > 63 ? M64 : (uint64_t(1) << n) - 1; }

// A register's value: the constants it may be (many: too many), whether it can be nothing else, and the most its low
// half and all of it can be. The default is TOP.
struct Value {
    std::array<uint64_t, MAX_CONSTS> consts{};  // the first n, sorted; the others are 0
    uint32_t n = 0;
    bool many = false, only = false;
    uint64_t lo = M32, hi = M64;
    bool operator==(const Value&) const = default;

    // nothing else than the constants
    Value exactly() const {
        Value v = *this;
        v.only = true;
        v.lo = v.hi = 0;
        for (uint32_t k = 0; k < n; k++) v.lo = std::max(v.lo, consts[k] & M32), v.hi = std::max(v.hi, consts[k]);
        return v;
    }
    // the constants, or anything else
    Value hint() const {
        Value v = *this;
        v.only = false;
        v.lo = M32, v.hi = M64;
        return v;
    }
};

Value constant(uint64_t c) {
    Value v;
    v.consts[0] = c, v.n = 1;
    return v.exactly();
}

Value at_most(uint64_t most) {
    Value v;
    v.lo = std::min(most, M32), v.hi = most;
    return v;
}

// The cmp the flags come from
struct Flags {
    uint32_t reg = 0;
    bool sf = false;
    uint64_t imm = 0;
    bool operator==(const Flags&) const = default;
};

struct State {
    std::map<uint32_t, Value> regs;  // those that are not TOP
    std::optional<Flags> flags;
    bool operator==(const State&) const = default;

    Value get(uint32_t r) const {
        auto it = regs.find(r);
        return it == regs.end() ? Value() : it->second;
    }
};

// The general registers (bit n: xn) the instruction may write.
uint64_t gp_writes(uint32_t w) {
    if ((w & 0xFFFFF01F) == 0xD503201F)  // hints: pointer authentication changes x17 or x30
        return 1ull << 16 | 1ull << 17 | 1ull << 30;
    if ((w & 0x1FE00000) == 0x1A400000) return 0;  // ccmp, ccmn
    uint64_t m = writes(w, GP) & GP;
    if ((w & 0x3F000000) == 0x08000000)  // exclusive, compare and swap: register pairs too
        m |= (1ull << (w & 31) | 1ull << (w >> 16 & 31)) * 3 & GP;
    if ((w & 0x3B000000) == 0x19000000)  // tags, unscaled ordered: base updates too
        m |= 1ull << (w >> 5 & 31) & GP;
    return m;
}

// The value the instruction at a gives its destination register (rd)
Value result(uint64_t a, uint32_t w, const State& st) {
    uint32_t op = w >> 25 & 0xF, rn = w >> 5 & 31, rm = w >> 16 & 31;
    bool sf = w >> 31;
    Value other;
    if (!sf) other.hi = M32;
    if ((op & 0b1110) == 0b1000) {  // data processing, immediate
        uint32_t k = w >> 23 & 7, immr = w >> 16 & 63, imms = w >> 10 & 63;
        if (k < 2) {  // adr, adrp
            int64_t imm = sx((w >> 5 & 0x7FFFF) << 2 | (w >> 29 & 3), 21);
            int64_t v = sf ? int64_t(a & ~0xFFFull) + imm * 4096 : int64_t(a) + imm;
            return v >= 0 ? constant(uint64_t(v)) : Value();
        }
        Value x = rn == 31 ? Value() : st.get(rn);
        if (k == 2 && w >> 29 == 0b100 && (x.many || x.n)) {  // add (64-bit)
            uint64_t imm = uint64_t(w >> 10 & 0xFFF) << (w >> 22 & 1 ? 12 : 0);
            if (x.many || x.consts[x.n - 1] > M64 - imm) {
                Value v;
                v.many = true;
                return v;
            }
            for (uint32_t j = 0; j < x.n; j++) x.consts[j] += imm;
            return x.only ? x.exactly() : x.hint();
        }
        if (k == 4 && ((w >> 29 & 3) == 0 || (w >> 29 & 3) == 3) && immr == 0 && bool(w >> 22 & 1) == sf && (sf || imms < 32))
            return at_most(std::min(low_bits(imms + 1), imms >= 32 ? x.hi : x.lo));  // and, low bits
        if (k == 6 && (w >> 29 & 3) == 2 && imms >= immr) {  // ubfm: lsr, ubfx, uxtb, uxth
            uint64_t most = low_bits(imms - immr + 1);
            return at_most(immr == 0 && imms < 32 ? std::min(most, x.lo) : most);
        }
        if ((w & 0xFFFFFC00) == 0x93407C00 && x.lo < 1ull << 31) return at_most(x.lo);  // sxtw
        return other;
    }
    if ((op & 0b0111) == 0b0101) {  // data processing, register
        if ((w & 0x7FE0FFE0) == 0x2A0003E0) {  // mov
            Value v = rm == 31 ? constant(0) : st.get(rm);
            return sf ? v : at_most(v.lo);
        }
        return other;
    }
    if ((w & 0x3F000000) == 0x39000000 || (w & 0x3F200000) == 0x38000000 || (w & 0x3F200C00) == 0x38200800) {
        uint32_t size = w >> 30;
        if ((w & 0xC00000) == 0x400000)  // ldrb, ldrh, ldr w, ldr x
            return size == 3 ? Value() : at_most(size == 0 ? 0xFF : size == 1 ? 0xFFFF : M32);
        if ((w & 0xC00000) == 0xC00000) return at_most(M32);  // ldrsb, ldrsh into a w
    }
    return Value();
}

bool sets_flags(uint32_t w) {
    uint32_t op = w >> 25 & 0xF;
    if ((op & 0b1110) == 0b1000) {
        uint32_t k = w >> 23 & 7;
        return ((k == 2 || k == 3) && (w >> 29 & 1)) || (k == 4 && (w >> 29 & 3) == 3);
    }
    if ((op & 0b0111) == 0b0101) return (w & 0x1F000000) == 0x0A000000 ? (w >> 29 & 3) == 3 : (w >> 29 & 1) != 0;
    if ((op & 0b0111) == 0b0111) return (w & 0x5F203C00) == 0x1E202000 || (w & 0x5F200C00) == 0x1E200400;
    if ((op & 0b1110) == 0b1010)  // bl, blr, svc, msr
        return w >> 26 == 0x25 || (w & 0xFFFFFC1F) == 0xD63F0000 || (w >> 25 == 0b1101010 && (w & 0xFFFFF01F) != 0xD503201F);
    return (op & 0b0101) != 0b0100;
}

// What the code at t changes of x19-x29 without saving it, if it has no branch: what the compiler outlined is such
// code, and does not keep to AAPCS64
uint64_t outlined(uint64_t t, const std::vector<uint32_t>& words, uint64_t t0) {
    uint64_t m = 0, saved = 0;
    if (t < t0) return 0;
    for (uint64_t k = (t - t0) >> 2, end = std::min<uint64_t>(k + 64, words.size()); k < end; k++) {
        uint32_t w = words[size_t(k)];
        if ((w & 0xFE4003E0) == 0xA80003E0) saved |= 1ull << (w & 31) | 1ull << (w >> 10 & 31);  // stp to the stack
        else if ((w & 0xFEC003E0) == 0xF80003E0) saved |= 1ull << (w & 31);                      // str
        m |= gp_writes(w) & KEPT_X & ~saved;
        if (w >> 26 == 0x05 || (w >> 25 == 0x6B && (w & 0xFFFFFC1F) != 0xD63F0000)) return m;  // b, br, ret
        if ((w & 0xFF000010) == 0x54000000 || (w >> 25 & 0x3F) == 0x1A || (w >> 25 & 0x3F) == 0x1B) return 0;  // conditional
    }
    return 0;
}

// The state after the instruction w at a, branches' targets aside; need: the registers that matter
void step(uint64_t a, uint32_t w, State& st, const std::vector<uint32_t>& words, uint64_t t0, uint64_t need) {
    uint64_t m = gp_writes(w);
    if (w >> 26 == 0x25) {  // bl
        m = CALL | (need & KEPT_X ? outlined(a + uint64_t(sx(w & 0x3FFFFFF, 26) * 4), words, t0) : 0);
    } else if ((w & 0xFFFFFC1F) == 0xD63F0000 || (w & 0xFF000000) == 0xD4000000) {  // blr, svc
        m = CALL;
    }
    m &= need;
    const bool flags = sets_flags(w);
    if (!m && !flags) return;
    uint32_t rd = w & 31;
    Value v = m >> rd & 1 ? result(a, w, st) : Value();
    if (flags) {
        st.flags.reset();
        if ((w & 0x7F800000) == 0x71000000 && (need >> (w >> 5 & 31) & 1))  // cmp (subs) with an immediate
            st.flags = Flags{w >> 5 & 31, w >> 31 != 0, uint64_t(w >> 10 & 0xFFF) << (w >> 22 & 1 ? 12 : 0)};
    }
    if (st.flags && (m >> st.flags->reg & 1)) st.flags.reset();
    std::erase_if(st.regs, [&](const auto& r) { return m >> r.first & 1; });
    if (v != Value()) st.regs[rd] = v;
}

// The registers (a mask) whose values those of need come from
uint64_t needed(const Function& f, const std::vector<uint32_t>& words, uint64_t t0, uint64_t need) {
    std::vector<std::pair<uint32_t, uint32_t>> copies;  // (destination, source) of the instructions result() follows
    for (uint64_t a = f.start; a < f.end; a += 4) {
        uint32_t w = words[size_t((a - t0) >> 2)];
        if ((w & 0x1C000000) == 0x10000000 && (w >> 23 & 7) > 1) copies.push_back({w & 31, w >> 5 & 31});
        else if ((w & 0x7FE0FFE0) == 0x2A0003E0) copies.push_back({w & 31, w >> 16 & 31});
    }
    for (;;) {
        uint64_t more = need;
        for (auto [rd, src] : copies)
            if (more >> rd & 1) more |= 1ull << src & GP;
        if (more == need) return need;
        need = more;
    }
}

// st where the register the flags compare is at most `most`
State refine(State st, uint64_t most) {
    Value v = st.get(st.flags->reg);
    if (st.flags->sf || v.hi <= M32) v.hi = std::min(v.hi, most);
    v.lo = std::min(v.lo, most);
    st.regs[st.flags->reg] = std::move(v);
    return st;
}

using Jumps = std::map<uint64_t, std::set<uint64_t>>;

// (address, state) after the branch w at a (st: after it), nothing when it is none that ends a block
std::optional<std::vector<std::pair<uint64_t, State>>> succ(uint64_t a, uint32_t w, const State& st, const Jumps& jumps) {
    std::vector<std::pair<uint64_t, State>> out;
    auto to = [&](int64_t words) { return a + uint64_t(words * 4); };
    if (w >> 26 == 0x05) {  // b
        out.push_back({to(sx(w & 0x3FFFFFF, 26)), st});
    } else if ((w & 0xFF000010) == 0x54000000) {
        State taken = st, falls = st;
        uint32_t cond = w & 15;
        if (st.flags) {
            uint64_t imm = st.flags->imm;
            if (cond == 8) falls = refine(st, imm);                // hi
            else if (cond == 9) taken = refine(st, imm);           // ls
            else if (cond == 2 && imm) falls = refine(st, imm - 1);  // hs
            else if (cond == 3 && imm) taken = refine(st, imm - 1);  // lo
        }
        out.push_back({to(sx(w >> 5 & 0x7FFFF, 19)), std::move(taken)});
        out.push_back({a + 4, std::move(falls)});
    } else if ((w >> 25 & 0x3F) == 0x1A) {  // cbz, cbnz
        out = {{to(sx(w >> 5 & 0x7FFFF, 19)), st}, {a + 4, st}};
    } else if ((w >> 25 & 0x3F) == 0x1B) {  // tbz, tbnz
        out = {{to(sx(w >> 5 & 0x3FFF, 14)), st}, {a + 4, st}};
    } else if (w >> 25 == 0x6B && (w & 0xFFFFFC1F) != 0xD63F0000) {  // br, ret
        if (auto j = jumps.find(a); j != jumps.end())
            for (uint64_t t : j->second) out.push_back({t, st});
    } else {
        return std::nullopt;
    }
    return out;
}

State join(const State& x, const State& y) {
    State out;
    if (x.flags == y.flags) out.flags = x.flags;
    std::set<uint32_t> regs;
    for (auto& [r, _] : x.regs) regs.insert(r);
    for (auto& [r, _] : y.regs) regs.insert(r);
    for (uint32_t r : regs) {
        Value v = x.get(r), o = y.get(r);
        std::array<uint64_t, 2 * MAX_CONSTS> all;
        auto end = std::set_union(v.consts.begin(), v.consts.begin() + v.n, o.consts.begin(), o.consts.begin() + o.n, all.begin());
        v.many = v.many || o.many || size_t(end - all.begin()) > MAX_CONSTS;
        v.consts = {};
        v.n = v.many ? 0 : uint32_t(end - all.begin());
        std::copy_n(all.begin(), v.n, v.consts.begin());
        v.only = v.only && o.only && !v.many;
        v.lo = std::max(v.lo, o.lo), v.hi = std::max(v.hi, o.hi);
        if (v != Value()) out.regs[r] = std::move(v);
    }
    return out;
}

// A compressed jump table's br: where the run of its instructions starts, where its entry is loaded, and how
struct Table {
    uint64_t start, load;
    int64_t anchor;
    int size;
    uint32_t base, index, ext;

    // Every target the table can have in f: what its entries can give
    std::set<uint64_t> window(const Analysis& an, const Function& f) const {
        std::set<uint64_t> out;
        int64_t end = std::min(int64_t(f.end), anchor + 4 * (size == 1 ? 256 : 65536));
        for (int64_t t = std::max(anchor, int64_t(f.start)); t < end; t += 4)
            if (an.insns.contains(uint64_t(t))) out.insert(uint64_t(t));
        return out;
    }
};

// The Table of the br, nothing when it is not one: the instructions that make it, with nothing in between that
// branches or is branched to (joins)
std::optional<Table> table_of(uint64_t br, const Function& f, const std::vector<uint32_t>& words, uint64_t t0,
                              const std::set<uint64_t>& joins) {
    auto word = [&](uint64_t a) { return words[size_t((a - t0) >> 2)]; };
    auto before = [&](uint64_t a, uint32_t reg) -> std::optional<uint64_t> {
        for (int64_t p = int64_t(a) - 4; p >= std::max(int64_t(a) - 128, int64_t(f.start)); p -= 4) {
            if (joins.count(uint64_t(p) + 4)) return std::nullopt;
            uint32_t w = word(uint64_t(p));
            if (gp_writes(w) >> reg & 1) return uint64_t(p);
            if ((w >> 26 & 7) == 5) return std::nullopt;
        }
        return std::nullopt;
    };
    auto add = before(br, word(br) >> 5 & 31);
    if (!add) return std::nullopt;
    uint32_t w = word(*add);
    if ((w & 0xFFE0FC00) != 0x8B000800) return std::nullopt;  // add x, x, x, lsl #2
    auto adr = before(*add, w >> 5 & 31), load = before(*add, w >> 16 & 31);
    if (!adr || !load) return std::nullopt;
    w = word(*adr);
    uint32_t ld = word(*load);
    // adr; ldrb or ldrh with a (scaled) register offset, and not from SP
    if ((w & 0x9F000000) != 0x10000000 || (ld & 0x3E0) == 0x3E0 ||
        ((ld & 0xFFE00C00) != 0x38600800 && (ld & 0xFFE01C00) != 0x78601800))
        return std::nullopt;
    uint64_t start = std::min(*adr, *load);
    auto made = before(*load, ld >> 5 & 31);  // the table's address, when it is made in the same run
    if (made && (word(*made) & 0xFFC00000) == 0x91000000) made = before(*made, word(*made) >> 5 & 31);  // an adrp's add
    if (made && (word(*made) & 0x1F000000) == 0x10000000) start = std::min(start, *made);               // adr, adrp
    return Table{start, *load, int64_t(*adr) + sx((w >> 5 & 0x7FFFF) << 2 | (w >> 29 & 3), 21),
                 ld >> 30 == 0 ? 1 : 2, ld >> 5 & 31, ld >> 16 & 31, ld >> 13 & 7};
}

// Whether what is at a cannot change: in the read-only data or the code
bool is_constant(const Analysis& an, uint64_t a) {
    const Module& m = *an.module;
    return (a >= m.ro[0] && a - m.ro[0] < m.ro[1]) || m.in_text(a);
}

// load -> the state that reaches it, over the paths from roots; joins: where blocks start
std::map<uint64_t, State> flow(const Function& f, const std::set<uint64_t>& roots, const std::vector<uint32_t>& words,
                               uint64_t t0, const Jumps& jumps, std::set<uint64_t> joins,
                               const std::set<uint64_t>& loads, uint64_t need) {
    for (auto& [br, ts] : jumps) joins.insert(ts.begin(), ts.end());
    std::map<uint64_t, State> seen, out;
    for (uint64_t r : roots) seen[r] = State();
    std::set<uint64_t> work = roots;
    while (!work.empty()) {
        uint64_t a = *work.begin();
        work.erase(work.begin());
        State st = seen[a];
        while (f.start <= a && a < f.end) {
            uint32_t w = words[size_t((a - t0) >> 2)];
            if (w >> 16 == 0 || (w & 0xFFE0001F) == 0xD4200000) break;  // udf, brk
            if (loads.count(a)) out[a] = st;
            step(a, w, st, words, t0, need);
            auto after = succ(a, w, st, jumps);
            if (!after) {
                a += 4;
                if (!joins.count(a)) continue;
                after = {{a, std::move(st)}};
            }
            for (auto& [t, s] : *after) {
                if (!(f.start <= t && t < f.end)) continue;
                auto old = seen.find(t);
                if (old == seen.end()) {
                    seen[t] = std::move(s);
                    work.insert(t);
                } else if (State now = join(old->second, s); now != old->second) {
                    old->second = std::move(now);
                    work.insert(t);
                }
            }
            break;
        }
    }
    return out;
}

}  // namespace

std::pair<std::vector<uint64_t>, int> read_entries(const Analysis& an, const Function& f, int64_t table, int64_t anchor, int size,
                                                   bool is_signed, int shift, int64_t count, int64_t limit) {
    const std::vector<uint8_t>& image = an.module->image;
    std::vector<uint64_t> out;
    int misses = 0;
    const bool open = count < 0;
    for (int64_t k = 0; k < (open ? limit : count); k++) {
        int64_t p = table + k * size;
        if (p > int64_t(image.size()) - size) break;
        uint64_t raw = 0;
        for (int b = 0; b < size; b++) raw |= uint64_t(image[size_t(p + b)]) << (8 * b);
        int64_t v = is_signed ? (size == 1 ? int8_t(raw) : size == 2 ? int16_t(raw) : int32_t(raw)) : int64_t(raw);
        int64_t t = anchor + (v << shift);  // Python: arbitrary precision; these stay far inside 64 bits
        if (t == int64_t(f.end)) continue;
        if (!(int64_t(f.start) <= t && t < int64_t(f.end)) || !an.insns.contains(uint64_t(t))) {
            misses++;
            if (open && misses > 4) break;
            continue;
        }
        out.push_back(uint64_t(t));
    }
    return {out, misses};
}

bool looks_like_table(uint64_t br, uint64_t start, const std::vector<uint32_t>& words, uint64_t t0) {
    uint32_t reg = words[size_t((br - t0) >> 2)] >> 5 & 31;
    bool add = false;
    for (int64_t a = int64_t(br) - 4; a >= std::max(int64_t(br) - 64, int64_t(start)); a -= 4) {
        uint32_t w = words[size_t((uint64_t(a) - t0) >> 2)];
        if ((w >> 26 & 7) == 5) return false;
        if (add) {
            if ((w & 0x3F200C00) == 0x38200800 && (w & 0xC00000) && w >> 30 < 3) return true;
        } else if (gp_writes(w) >> reg & 1) {
            if ((w & 0xFFC00000) != 0x8B000000) return false;  // add (64-bit, two registers)
            add = true;
        }
    }
    return false;
}

TableTargets resolve_tables(const Analysis& an, const Function& f, const std::vector<uint64_t>& brs, std::set<uint64_t> roots,
                            const std::vector<uint32_t>& words, uint64_t t0) {
    TableTargets out;
    auto word = [&](uint64_t a) { return words[size_t((a - t0) >> 2)]; };
    roots.insert(f.start);
    std::set<uint64_t> joins = roots, branches;
    for (uint64_t a = f.start; a < f.end; a += 4)
        if ((word(a) >> 26 & 7) == 5) {
            branches.insert(a);
            if (auto s = succ(a, word(a), {}, {}); s && !s->empty()) joins.insert(s->front().first);
        }
    std::map<uint64_t, Table> tables;
    for (uint64_t br : brs)
        if (auto t = table_of(br, f, words, t0, joins)) tables.emplace(br, *t);
    if (tables.empty()) return out;
    std::set<uint64_t> inside;
    for (uint64_t a = f.start + 4; a < f.end; a += 4) {  // an adrp's add
        uint32_t w = word(a);
        if ((w & 0xFFC00000) == 0x91000000 && (w & 31) == (w >> 5 & 31) && (word(a - 4) & 0x9F00001F) == (0x90000000 | (w & 31)))
            inside.insert(a);
    }
    for (auto& [br, t] : tables)
        for (uint64_t a = t.start + 4; a <= br; a += 4) inside.insert(a);
    for (uint64_t a : joins) inside.erase(a);
    for (uint64_t a : branches) joins.insert(a + 4);
    Jumps jumps;
    for (uint64_t br : brs) {
        std::set<uint64_t>& js = jumps[br];
        for (uint64_t t : an.br_targets(f, br))
            if (!inside.count(t)) js.insert(t);
    }
    std::set<uint64_t> loads;
    uint64_t need = 0;
    for (auto& [br, t] : tables) {
        loads.insert(t.load);
        need |= (1ull << t.base | 1ull << t.index) & GP;
    }
    need = needed(f, words, t0, need);
    for (bool grown = true; grown;) {
        grown = false;
        auto states = flow(f, roots, words, t0, jumps, joins, loads, need);
        for (auto& [br, t] : tables) {
            auto st = states.find(t.load);
            if (st == states.end()) continue;  // nothing gets here
            Value base = st->second.get(t.base), index = t.index == 31 ? constant(0) : st->second.get(t.index);
            uint64_t most = t.ext == 2 ? index.lo                                          // uxtw
                            : t.ext == 3 || t.ext == 7 ? index.hi                          // lsl, sxtx
                            : t.ext == 6 && index.lo < 1ull << 31 ? index.lo : M64;  // sxtw
            std::set<uint64_t> got;
            for (uint32_t k = 0; k < base.n; k++) {
                uint64_t b = base.consts[k];
                if (!is_constant(an, b)) {
                    base.only = false;
                    continue;
                }
                int64_t limit = most < MAX_PROVEN ? int64_t(most) + 1 : MAX_ENTRIES;
                auto r = read_entries(an, f, int64_t(b), t.anchor, t.size, false, 2, -1, limit).first;
                if (r.empty()) base.only = false;
                got.insert(r.begin(), r.end());
            }
            if (!got.empty()) out.found[br].insert(got.begin(), got.end());
            if (!base.only) {
                std::set<uint64_t> window = t.window(an, f);
                if (window.size() > MAX_WINDOW) {
                    out.wide[br] = window.size();
                } else {
                    got.insert(window.begin(), window.end());
                    out.windows[br] = std::move(window);
                }
            }
            std::set<uint64_t>& js = jumps[br];
            for (uint64_t g : got)
                if (!inside.count(g)) grown |= js.insert(g).second;
        }
    }
    return out;
}

}  // namespace rc
