// recomp/analysis.py: whole-module analysis on Capstone's lite disassembly (mnemonic + operand string): functions
// (FDE bounds, entries from symbols, calls, PLT stubs, pointers), PLT stubs, jump tables. The operand strings are
// read the way the Python's regular expressions read them, so the results are the same.
#include <algorithm>
#include <cctype>
#include <cstring>
#include <exception>
#include <optional>
#include <stdexcept>
#include <thread>

#include "analysis.h"
#include "insn.h"
#include "jumptables.h"
#include "pyfmt.h"

namespace rc {

void Insns::init(uint64_t start, uint64_t size) {
    t0 = start, n = size / 4;
    mn_.assign(n, 0);
    op_.assign(n, 0);
}

void Insns::add(uint64_t a, const char* mn, const char* op) {
    auto it = mn_ids_.find(mn);
    uint16_t k;
    if (it == mn_ids_.end()) {
        k = uint16_t(names_.size());
        names_.emplace_back(mn);
        mn_ids_.emplace(mn, k);
    } else {
        k = it->second;
    }
    auto jt = op_ids_.find(op);
    uint32_t o;
    if (jt == op_ids_.end()) {
        o = uint32_t(ops_.size());
        ops_.emplace_back(op);
        op_ids_.emplace(op, o);
    } else {
        o = jt->second;
    }
    size_t i = size_t((a - t0) >> 2);
    mn_[i] = k;
    op_[i] = o;
}

void Insns::merge(const Insns& part) {
    std::vector<uint16_t> mn(part.names_.size());
    std::vector<uint32_t> op(part.ops_.size());
    for (size_t k = 1; k < mn.size(); k++) {  // 0: no instruction
        auto [it, fresh] = mn_ids_.emplace(part.names_[k], uint16_t(names_.size()));
        if (fresh) names_.push_back(part.names_[k]);
        mn[k] = it->second;
    }
    for (size_t k = 0; k < op.size(); k++) {
        auto [it, fresh] = op_ids_.emplace(part.ops_[k], uint32_t(ops_.size()));
        if (fresh) ops_.push_back(part.ops_[k]);
        op[k] = it->second;
    }
    size_t at = size_t((part.t0 - t0) >> 2);
    for (size_t i = 0; i < part.n; i++)
        if (part.mn_[i]) mn_[at + i] = mn[part.mn_[i]], op_[at + i] = op[part.op_[i]];
}

std::vector<uint64_t> Analysis::br_targets(const Function& f, uint64_t a) const {
    std::vector<uint64_t> out;
    if (auto jt = jump_tables.find(a); jt != jump_tables.end()) out = jt->second;
    if (auto jw = jump_windows.find(a); jw != jump_windows.end()) {
        for (uint64_t t : jw->second)
            if (f.start <= t && t < f.end) out.push_back(t);
        std::sort(out.begin(), out.end());
        out.erase(std::unique(out.begin(), out.end()), out.end());
    }
    return out;
}

const Function* Analysis::function_at(uint64_t a) const {
    auto it = std::upper_bound(functions.begin(), functions.end(), a, [](uint64_t x, const Function& f) { return x < f.start; });
    return it != functions.begin() && a < std::prev(it)->end ? &*std::prev(it) : nullptr;
}

namespace {

using Fdes = std::vector<Fde>;

// _imm: int(s, 0) of Capstone's immediates ("0x1f", "-0x10", "12", "-3")
int64_t imm_of(std::string_view s) {
    bool neg = !s.empty() && s[0] == '-';
    if (neg) s.remove_prefix(1);
    uint64_t v = 0;
    if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        for (char ch : s.substr(2)) v = v * 16 + uint64_t(std::isdigit(uint8_t(ch)) ? ch - '0' : std::tolower(ch) - 'a' + 10);
    } else {
        for (char ch : s) v = v * 10 + uint64_t(ch - '0');
    }
    return neg ? -int64_t(v) : int64_t(v);
}

// IMM = r"#(-?0x[0-9a-f]+|-?\d+)": every match's group, in order (findall); search = the first
std::vector<std::string_view> imms(std::string_view op) {
    std::vector<std::string_view> out;
    size_t i = 0;
    while ((i = op.find('#', i)) != std::string_view::npos) {
        size_t j = i + 1, k = j;
        if (k < op.size() && op[k] == '-') k++;
        bool hex = k + 1 < op.size() && op[k] == '0' && op[k + 1] == 'x' && k + 2 < op.size() &&
                   std::isxdigit(uint8_t(op[k + 2])) && !std::isupper(uint8_t(op[k + 2]));
        if (hex) {
            size_t e = k + 2;
            while (e < op.size() && (std::isdigit(uint8_t(op[e])) || (op[e] >= 'a' && op[e] <= 'f'))) e++;
            out.push_back(op.substr(j, e - j));
            i = e;
            continue;
        }
        size_t e = k;
        while (e < op.size() && std::isdigit(uint8_t(op[e]))) e++;
        if (e > k) {
            out.push_back(op.substr(j, e - j));
            i = e;
            continue;
        }
        i = j;
    }
    return out;
}

std::optional<int64_t> first_imm(std::string_view op) {
    auto v = imms(op);
    if (v.empty()) return std::nullopt;
    return imm_of(v[0]);
}

// _regno: x9 / w9 -> "9"; fp/x29 -> "29", lr/x30 -> "30"; anything else -> its name (an int never equals a name)
std::string regno(std::string_view r) {
    r = strip(r);
    if (r == "fp" || r == "x29" || r == "w29") return "29";
    if (r == "lr" || r == "x30" || r == "w30") return "30";
    if (r.size() >= 2 && (r[0] == 'x' || r[0] == 'w')) {
        bool digits = true;
        for (char ch : r.substr(1)) digits &= std::isdigit(uint8_t(ch)) != 0;
        if (digits) return std::to_string(std::stoll(std::string(r.substr(1))));
    }
    return "~" + std::string(r);  // a name, never equal to a number
}

// _ops: split on top-level commas, each part stripped, empty last part dropped
std::vector<std::string> split_ops(std::string_view op) {
    std::vector<std::string> out;
    int depth = 0;
    std::string cur;
    for (char ch : op) {
        if (ch == '[' || ch == '{') depth++;
        else if (ch == ']' || ch == '}') depth--;
        if (ch == ',' && depth == 0) {
            out.emplace_back(strip(cur));
            cur.clear();
        } else {
            cur += ch;
        }
    }
    if (!strip(cur).empty()) out.emplace_back(strip(cur));
    return out;
}

const std::set<std::string> BRANCH_OUT = {"b", "bl", "cbz", "cbnz", "tbz", "tbnz"};
const std::set<std::string> NO_DEST = {
    "str", "strb", "strh", "stur", "sturb", "sturh", "stp", "stlr", "stlrb", "stlrh", "st1", "st2", "st3", "st4",
    "cmp", "cmn", "tst", "fcmp", "fcmpe", "ccmp", "ccmn", "fccmp", "b", "bl", "br", "blr", "ret", "cbz", "cbnz",
    "tbz", "tbnz", "prfm", "nop", "udf", "brk", "svc", "msr", "dmb", "dsb", "isb", "clrex", "hint"};

// COND_B = r"^b\.(\w+)$"
bool cond_b(const std::string& mn) {
    if (mn.size() < 3 || mn[0] != 'b' || mn[1] != '.') return false;
    for (size_t k = 2; k < mn.size(); k++)
        if (!is_word(mn[k])) return false;
    return true;
}

struct Def {
    uint64_t a;
    std::string mn;
    std::vector<std::string> ops;
};

// _find_def: the last instruction in f before `before` (linear, backwards) that writes register `reg`
std::optional<Def> find_def(const Analysis& an, const Function& f, uint64_t before, const std::string& reg) {
    int64_t a = int64_t(before) - 4;
    while (a >= int64_t(f.start)) {
        auto [mn, op] = an.insns.get(uint64_t(a));
        if (!mn.empty() && !NO_DEST.count(mn)) {
            auto ops = split_ops(op);
            if (!ops.empty() && regno(ops[0]) == reg) return Def{uint64_t(a), mn, ops};
            if ((mn == "ldp" || mn == "ldpsw") && ops.size() > 1 && regno(ops[1]) == reg) return Def{uint64_t(a), mn, ops};
        }
        a -= 4;
    }
    return std::nullopt;
}

// _const: the constant value of reg at `before`, from adrp[+add] / adr / mov
std::optional<int64_t> const_of(const Analysis& an, const Function& f, uint64_t before, const std::string& reg, int depth = 0) {
    auto d = find_def(an, f, before, reg);
    if (!d || depth > 4) return std::nullopt;
    const auto& ops = d->ops;
    if (d->mn == "adr" || d->mn == "adrp") {
        auto v = ops.size() > 1 ? first_imm(ops[1]) : std::nullopt;
        if (!v) throw std::runtime_error("analysis: adr without an immediate");
        return v;
    }
    if (d->mn == "add" && ops.size() == 3 && starts_with(ops[2], "#") && regno(ops[1]) != "~sp") {
        auto base = const_of(an, f, d->a, regno(ops[1]), depth + 1);
        if (!base) return std::nullopt;
        return *base + imm_of(std::string_view(ops[2]).substr(1));
    }
    if (d->mn == "mov" && ops.size() > 1 && starts_with(ops[1], "#")) return imm_of(std::string_view(ops[1]).substr(1));
    if (d->mn == "mov" && ops.size() > 1) return const_of(an, f, d->a, regno(ops[1]), depth + 1);
    return std::nullopt;
}

// _bound: entries from `cmp idx, #N` + b.hi / b.hs before the load
std::optional<int64_t> bound(const Analysis& an, const Function& f, uint64_t before, const std::string& idx) {
    std::set<std::string> regs = {idx};
    int64_t a = int64_t(before) - 4;
    int64_t lo = std::max<int64_t>(int64_t(f.start), int64_t(before) - 4 * 40);
    while (a >= lo) {
        auto [mn, op] = an.insns.get(uint64_t(a));
        auto ops = split_ops(op);
        bool copy = ops.size() >= 2 && !ops[1].empty() && (ops[1][0] == 'x' || ops[1][0] == 'w') &&
                    (mn == "mov" || mn == "uxtw" || mn == "sxtw" ||
                     (mn == "and" && ops.size() == 3 && (ops[2] == "#0xffffffff" || ops[2] == "#4294967295")));
        if (copy && regs.count(regno(ops[0]))) {
            regs.erase(regno(ops[0]));
            regs.insert(regno(ops[1]));
            a -= 4;
            continue;
        }
        if (mn == "cmp" && ops.size() == 2 && regs.count(regno(ops[0])) && starts_with(ops[1], "#")) {
            int64_t n = imm_of(std::string_view(ops[1]).substr(1));
            for (int k = 1; k < 6; k++) {
                const std::string& bm = an.insns.get(uint64_t(a) + 4 * uint64_t(k)).first;
                if (bm == "b.hi") return n + 1;
                if (bm == "b.hs") return n;
            }
            return std::nullopt;
        }
        if (!mn.empty() && !NO_DEST.count(mn) && !ops.empty() && regs.count(regno(ops[0]))) return std::nullopt;
        a -= 4;
    }
    return std::nullopt;
}

// re.search(r"(lsl|sxtw|uxtw) #(\d+)", s): the shift amount
std::optional<int> shift_amount(const std::string& s) {
    for (size_t i = 0; i < s.size(); i++) {
        for (const char* w : {"lsl", "sxtw", "uxtw"}) {
            size_t n = std::strlen(w);
            if (s.compare(i, n, w) == 0 && i + n + 1 < s.size() && s[i + n] == ' ' && s[i + n + 1] == '#') {
                size_t k = i + n + 2, e = k;
                while (e < s.size() && std::isdigit(uint8_t(s[e]))) e++;
                if (e > k) return std::stoi(s.substr(k, e - k));
            }
        }
    }
    return std::nullopt;
}

// _jump_table: the targets of a compressed clang jump table ending at br, or nothing
std::optional<std::vector<uint64_t>> jump_table(const Analysis& an, const Function& f, uint64_t br) {
    const Module& m = *an.module;
    std::string reg = regno(an.insns.op_str(br));
    auto d = find_def(an, f, br, reg);
    if (!d || d->mn != "add" || d->ops.size() < 3) return std::nullopt;
    uint64_t a_add = d->a;
    const auto& ops = d->ops;
    int shift = 0;
    {
        std::vector<std::string> rest(ops.begin() + 2, ops.end());
        if (auto sh = shift_amount(join(rest, ","))) shift = *sh;
    }
    std::optional<Def> ld;
    std::optional<int64_t> anchor;
    for (int pass = 0; pass < 2; pass++) {
        const std::string& ent_op = pass == 0 ? ops[2] : ops[1];
        const std::string& anc_op = pass == 0 ? ops[1] : ops[2];
        auto cand = find_def(an, f, a_add, regno(ent_op));
        if (cand && starts_with(cand->mn, "ldr") && contains(join(cand->ops, ","), "[")) {
            ld = cand;
            anchor = const_of(an, f, a_add, regno(anc_op));
            if (pass == 1 && shift) return std::nullopt;  // shifted anchor (anc_op is ops[2])
            break;
        }
    }
    if (!ld || !anchor) return std::nullopt;
    const std::string& ld_mn = ld->mn;
    int size = ld_mn == "ldrb" ? 1 : ld_mn == "ldrh" ? 2 : ld_mn == "ldrsb" ? 1 : ld_mn == "ldrsh" ? 2
             : ld_mn == "ldrsw" ? 4 : ld_mn == "ldr" ? 4 : 0;
    bool signed_ = ld_mn == "ldrsb" || ld_mn == "ldrsh" || ld_mn == "ldrsw";
    // re.match(r"\[(\w+)(?:, (\w+))?", ld_ops[1])
    if (!size || ld->ops.size() < 2) return std::nullopt;
    const std::string& mem = ld->ops[1];
    if (mem.empty() || mem[0] != '[') return std::nullopt;
    size_t k = 1;
    while (k < mem.size() && is_word(mem[k])) k++;
    if (k == 1) return std::nullopt;
    std::string g1 = mem.substr(1, k - 1), g2;
    if (mem.compare(k, 2, ", ") == 0) {
        size_t e = k + 2;
        while (e < mem.size() && is_word(mem[e])) e++;
        if (e > k + 2) g2 = mem.substr(k + 2, e - k - 2);
    }
    if (g2.empty()) return std::nullopt;
    std::string base_reg = regno(g1), idx = regno(g2);
    auto count = bound(an, f, ld->a, idx);

    auto entries = [&](int64_t table, int& misses) {
        auto [out, missed] = read_entries(an, f, table, *anchor, size, signed_, shift, count ? *count : -1);
        misses = missed;
        return out;
    };
    auto sorted_set = [](std::vector<uint64_t> v) {
        std::sort(v.begin(), v.end());
        v.erase(std::unique(v.begin(), v.end()), v.end());
        return v;
    };
    auto table = const_of(an, f, ld->a, base_reg);
    if (table && m.in_image(*table)) {
        int misses;
        auto out = entries(*table, misses);
        if (out.empty()) return std::nullopt;
        return sorted_set(out);
    }
    if (!count) return std::nullopt;
    std::vector<int64_t> candidates;
    for (uint64_t a = f.start; a < f.end; a += 4) {
        auto [mn, op] = an.insns.get(a);
        auto o = split_ops(op);
        if ((mn == "adrp" || mn == "adr" || mn == "add") && !o.empty() && regno(o[0]) == base_reg) {
            auto c = const_of(an, f, a + 4, base_reg);
            if (c && m.in_image(*c) && std::find(candidates.begin(), candidates.end(), *c) == candidates.end())
                candidates.push_back(*c);
        }
    }
    std::vector<uint64_t> found;
    for (int64_t c : candidates) {
        int misses;
        auto out = entries(c, misses);
        if (!out.empty() && misses == 0) found.insert(found.end(), out.begin(), out.end());
    }
    if (found.empty()) return std::nullopt;
    return sorted_set(found);
}

bool looks_like_code_pointer(const Analysis& an, uint64_t a) {
    for (int k = 1; k < 4; k++) {
        auto [mn, op] = an.insns.get(a + 4 * uint64_t(k));
        if (mn == "add" && contains(op, "lsl #2")) return false;
    }
    return true;
}

bool in_plt(const Analysis& an, uint64_t a) {
    for (int64_t d : {12, 8, 4, 0}) {
        int64_t s = int64_t(a) - d;
        if (s >= 0 && an.plt.count(uint64_t(s)) && s <= int64_t(a) && int64_t(a) < s + 16) return true;
    }
    return false;
}

std::vector<Function> ranges(const Analysis& an, const std::vector<uint64_t>& entries, const Fdes& fdes,
                             const std::map<uint64_t, uint64_t>& fde_bounds) {
    uint64_t t0 = an.module->text[0], text_end = t0 + an.module->text[1];
    std::vector<uint64_t> fde_starts;
    for (auto& f : fdes) fde_starts.push_back(f.start);
    std::vector<Function> funcs;
    funcs.reserve(entries.size());
    for (size_t i = 0; i < entries.size(); i++) {
        uint64_t e = entries[i];
        if (an.plt.count(e)) {
            funcs.push_back({e, e + 16, false, ""});
            continue;
        }
        auto fb = fde_bounds.find(e);
        if (fb != fde_bounds.end()) {
            funcs.push_back({e, fb->second, true, ""});
            continue;
        }
        size_t j = size_t(std::upper_bound(fde_starts.begin(), fde_starts.end(), e) - fde_starts.begin());
        if (j > 0 && e < fdes[j - 1].start + fdes[j - 1].size) {
            funcs.push_back({e, fdes[j - 1].start + fdes[j - 1].size, false, ""});
            continue;
        }
        uint64_t nxt = i + 1 < entries.size() ? entries[i + 1] : text_end;
        size_t k = j;  // bisect_right(fde_starts, e)
        if (k < fde_starts.size()) nxt = std::min(nxt, fde_starts[k]);
        funcs.push_back({e, nxt, false, ""});
    }
    for (auto& f : funcs) {
        auto it = an.names.find(f.start);
        f.name = it != an.names.end() ? it->second : "";
    }
    return funcs;
}

using Targets = std::map<uint64_t, std::vector<uint64_t>>;

// _outside: the jump table targets outside a function that holds their br, which are no entries yet
std::set<uint64_t> outside(const Analysis& an, const std::set<uint64_t>& entries) {
    std::set<uint64_t> out;
    for (const Function& f : an.functions)
        for (auto jt = an.jump_tables.lower_bound(f.start); jt != an.jump_tables.end() && jt->first < f.end; ++jt)
            for (uint64_t t : jt->second)
                if (!(f.start <= t && t < f.end) && an.insns.contains(t) && !entries.count(t)) out.insert(t);
    return out;
}

// _fixpoint: the functions and their jump tables (an.functions, an.jump_tables), from and into entries
// extra: br -> targets its table has too
void fixpoint(Analysis& an, std::set<uint64_t>& entries, const Fdes& fdes, const std::map<uint64_t, uint64_t>& fde_bounds,
              const Targets& extra, const std::function<void(const std::string&)>& log) {
    const Insns& insns = an.insns;
    // fixpoint: ranges, jump tables, out-of-range branch targets promoted to entries
    for (int it = 0;; it++) {
        if (it == 400) throw std::runtime_error("analysis: branch targets still growing after 400 passes");
        an.functions = ranges(an, std::vector<uint64_t>(entries.begin(), entries.end()), fdes, fde_bounds);
        an.jump_tables = extra;
        std::set<uint64_t> fresh;
        for (const Function& f : an.functions) {
            if (an.plt.count(f.start)) continue;
            for (uint64_t a = f.start; a < f.end; a += 4) {
                const std::string* mnp = insns.mnemonic(a);
                if (!mnp) continue;
                const std::string& mn = *mnp;
                if (mn[0] != 'b' && mn[0] != 'c' && mn[0] != 't') continue;  // no branch
                if (BRANCH_OUT.count(mn) || cond_b(mn)) {
                    if (mn == "bl") continue;
                    auto all = imms(insns.op_str(a));
                    uint64_t t = uint64_t(imm_of(all.back()));
                    if (!(f.start <= t && t < f.end) && insns.contains(t) && !entries.count(t)) fresh.insert(t);
                } else if (mn == "br") {
                    auto tg = jump_table(an, f, a);
                    if (tg) {
                        // Keep every function's view: the table is cut to each function's bounds, and a function
                        // that overlaps this br must not lose the targets another one saw (ACNHRecomp 8d0f374, issue
                        // #58: the SpeedFix's entry 0x10cac40 in the middle of a table; a lost case became a call
                        // into a function's middle). sorted(set(old) | set(new)), as analysis.py does.
                        std::vector<uint64_t>& seen = an.jump_tables[a];
                        seen.insert(seen.end(), tg->begin(), tg->end());
                        std::sort(seen.begin(), seen.end());
                        seen.erase(std::unique(seen.begin(), seen.end()), seen.end());
                    }
                }
            }
        }
        fresh.merge(outside(an, entries));
        log("  pass " + std::to_string(it) + ": " + std::to_string(an.functions.size()) + " functions, " +
            std::to_string(an.jump_tables.size()) + " jump tables, +" + std::to_string(fresh.size()) + " entries");
        if (fresh.empty()) break;
        entries.insert(fresh.begin(), fresh.end());
    }
}

// _more_targets: what jumptables.cpp finds for the functions as they are, into an.jump_tables (and extra, for the next
// fixpoint) and an.jump_windows; how many targets are new
size_t more_targets(Analysis& an, Targets& extra, const std::vector<uint32_t>& words) {
    uint64_t t0 = an.module->text[0];
    size_t fresh = 0;
    auto add = [&](Targets& into, const std::map<uint64_t, std::set<uint64_t>>& got) {
        for (auto& [a, ts] : got) {
            if (ts.empty()) continue;
            std::vector<uint64_t>& v = into[a];
            std::set<uint64_t> all(v.begin(), v.end());
            all.insert(ts.begin(), ts.end());
            if (all.size() == v.size()) continue;
            fresh += all.size() - v.size();
            v.assign(all.begin(), all.end());
            if (&into == &an.jump_tables) extra[a] = v;
        }
    };
    std::vector<uint64_t> brs;
    for (size_t k = 0; k < words.size(); k++)
        if ((words[k] & 0xFFFFFC1F) == 0xD61F0000) brs.push_back(t0 + 4 * k);
    for (size_t k = 0; k < an.functions.size(); k++) {
        const Function& f = an.functions[k];
        auto lo = std::lower_bound(brs.begin(), brs.end(), f.start), hi = std::lower_bound(lo, brs.end(), f.end);
        if (lo == hi || an.plt.count(f.start) || f.end > t0 + 4 * words.size()) continue;
        std::set<uint64_t> roots;
        for (size_t j = k + 1; j < an.functions.size() && an.functions[j].start < f.end; j++) roots.insert(an.functions[j].start);
        TableTargets r = resolve_tables(an, f, {lo, hi}, std::move(roots), words, t0);
        for (auto& [a, n] : r.wide)
            an.jump_notes[a] = "its jump table's address is not known (" + std::to_string(n) + " targets possible): some may be missing";
        for (auto& [a, ts] : r.windows)
            an.jump_notes[a] = "its jump table's address is not known: all " + std::to_string(ts.size()) + " targets possible are taken";
        add(an.jump_tables, r.found);
        add(an.jump_windows, r.windows);
    }
    return fresh;
}

}  // namespace

void analyze(const Module& m, Analysis& an, const std::function<void(const std::string&)>& log,
             const std::vector<uint64_t>& patched, unsigned jobs) {
    uint64_t t0 = m.text[0], tn = m.text[1];
    an.module = &m;
    an.insns.init(t0, tn);
    {
        const uint64_t step = 1 << 16;
        if (!jobs) jobs = std::max(1u, std::thread::hardware_concurrency());
        const uint64_t per = (tn / step / jobs + 1) * step;  // whole steps, so the pieces are the same with any jobs
        std::vector<Insns> parts(size_t((tn + per - 1) / per));
        std::vector<std::exception_ptr> errors(parts.size());
        std::vector<std::thread> pool;
        for (size_t k = 0; k < parts.size(); k++)
            pool.emplace_back([&, k] {
                try {
                    uint64_t lo = t0 + k * per, hi = std::min(lo + per, t0 + tn);
                    parts[k].init(lo, hi - lo);
                    Disasm cs(false, true);
                    for (uint64_t s = lo; s < hi; s += step)
                        cs.lite(m.image.data() + s, std::min(step, hi - s), s, [&](uint64_t a, const char* mn, const char* op) {
                            if (std::strcmp(mn, ".byte") != 0) parts[k].add(a, mn, op);
                        });
                } catch (...) {
                    errors[k] = std::current_exception();
                }
            });
        for (auto& t : pool) t.join();
        for (auto& e : errors)
            if (e) std::rethrow_exception(e);
        for (Insns& p : parts) {
            an.insns.merge(p);
            p = Insns();
        }
    }
    an.insns.done();
    const Insns& insns = an.insns;
    uint64_t text_end = t0 + tn;

    // nso.plt_imports: GOT slot -> imported symbol name (JUMP_SLOT, GLOB_DAT, ABS64); the last relocation wins
    for (const Reloc& r : m.relocs)
        if ((r.type == R_AARCH64_JUMP_SLOT || r.type == R_AARCH64_GLOB_DAT || r.type == R_AARCH64_ABS64) && r.sym) {
            const Symbol& s = m.symbols.at(r.sym);
            if (s.imported()) an.got_imports[r.offset] = s.name;
        }
    for (const Reloc& r : m.relocs)
        if ((r.type == R_AARCH64_JUMP_SLOT || r.type == R_AARCH64_GLOB_DAT) && r.sym && !m.symbols.at(r.sym).imported())
            an.got_local[r.offset] = m.symbols[r.sym].name;
    for (const Symbol& s : m.symbols)
        if (!s.name.empty() && !s.imported() && m.in_text(s.value)) an.names[s.value] = s.name;

    // PLT stubs: adrp x16, page / ldr x17, [x16, #off] / add x16, x16, #off / br x17
    insns.each([&](uint64_t a, const std::string& mn, const std::string& op) {
        if (mn == "adrp" && starts_with(op, "x16,")) {
            auto n1 = insns.get(a + 4), n3 = insns.get(a + 12);
            if (n1.first == "ldr" && starts_with(n1.second, "x17, [x16") && n3.first == "br" && n3.second == "x17") {
                int64_t page = *first_imm(op);
                auto off = first_imm(n1.second);
                uint64_t got = uint64_t(page + (off ? *off : 0));
                auto gi = an.got_imports.find(got);
                an.plt[a] = gi != an.got_imports.end() ? gi->second : "got_" + hxu(got).substr(2);
                auto gl = an.got_local.find(got);
                if (gl != an.got_local.end()) an.plt_local[a] = gl->second;
            }
        }
    });

    // seeds
    Fdes fdes;
    for (const Fde& f : parse_ehframe(m))
        if (t0 <= f.start && f.start < text_end) fdes.push_back(f);
    std::set<uint64_t> entries;
    for (auto& f : fdes) entries.insert(f.start);
    for (auto& [a, _] : an.plt) entries.insert(a);
    for (auto& [a, _] : an.names) entries.insert(a);
    for (uint64_t a : m.init_array)
        if (t0 <= a && a < text_end) entries.insert(a);
    for (uint64_t a : m.fini_array)
        if (t0 <= a && a < text_end) entries.insert(a);
    for (const Reloc& r : m.relocs)
        if (r.type == R_AARCH64_RELATIVE && int64_t(t0) <= r.addend && r.addend < int64_t(text_end) &&
            insns.contains(uint64_t(r.addend)))
            entries.insert(uint64_t(r.addend));
    insns.each([&](uint64_t a, const std::string& mn, const std::string& op) {
        if (mn == "bl") {
            entries.insert(uint64_t(*first_imm(op)));
        } else if (mn == "adr") {
            uint64_t t = uint64_t(*first_imm(op));
            if (t0 <= t && t < text_end && insns.contains(t) && looks_like_code_pointer(an, a)) entries.insert(t);
        }
    });
    if (insns.contains(t0)) entries.insert(t0);
    std::map<uint64_t, uint64_t> fde_bounds;
    for (auto& f : fdes) fde_bounds[f.start] = f.start + f.size;  // a later FDE of the same start wins, as a dict does
    std::set<uint64_t> grown(patched.begin(), patched.end());
    if (!grown.empty()) {
        for (auto& [start, end] : fde_bounds)
            while (grown.count(end) && !entries.count(end)) end += 4;
    }
    log("  seeds: " + std::to_string(fdes.size()) + " FDE, " + std::to_string(an.plt.size()) + " PLT stubs, " +
        std::to_string(entries.size()) + " entries");

    // the targets jumptables.cpp finds that this search does not, with the paths they open, until there is no other
    Targets extra;
    std::vector<uint32_t> words(size_t(tn / 4));
    std::memcpy(words.data(), m.image.data() + t0, words.size() * 4);
    for (;;) {
        fixpoint(an, entries, fdes, fde_bounds, extra, log);
        while (const size_t more = more_targets(an, extra, words))
            log("  jump tables: +" + std::to_string(more) + " targets, " + std::to_string(an.jump_notes.size()) +
                " with an unknown address");
        if (outside(an, entries).empty()) break;
    }

    insns.each([&](uint64_t a, const std::string& mn, const std::string&) {
        if (mn == "br" && !an.jump_tables.count(a) && !an.jump_windows.count(a) && !in_plt(an, a)) an.unresolved_br.push_back(a);
    });
    for (uint64_t a : an.unresolved_br) {
        const Function* f = an.function_at(a);
        if (f && looks_like_table(a, f->start, words, t0)) an.jump_notes[a] = "looks like a jump table, but is not resolved";
    }
}

}  // namespace rc
