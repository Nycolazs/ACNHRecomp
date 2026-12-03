// Host test of the recompiler's analysis (recomp/analysis.cpp) on tiny hand-made modules (no game code): a function
// whose FDE covers a jump table, with a second entry in its middle, before the table's br; the jump tables of
// tests/jump_tables.txt (jumptables.cpp; tests/jump_tables.py checks the Python's); and which functions change
// callee-saved registers (clobbers.cpp), as the register cache uses it (regcache.cpp).
//   recomp_test <jump_tables.txt>
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "analysis.h"
#include "clobbers.h"
#include "emitter.h"
#include "regcache.h"

namespace {

int failures = 0;

void check(bool ok, const std::string& what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
    if (!ok) failures++;
}

void put32(std::vector<uint8_t>& b, size_t at, uint32_t v) {
    for (int i = 0; i < 4; i++) b[at + size_t(i)] = uint8_t(v >> (8 * i));
}
void put64(std::vector<uint8_t>& b, size_t at, uint64_t v) {
    for (int i = 0; i < 8; i++) b[at + size_t(i)] = uint8_t(v >> (8 * i));
}

std::string list(const std::vector<uint64_t>& v) {
    std::string s;
    for (uint64_t a : v) {
        char b[24];
        std::snprintf(b, sizeof b, "%s%#llx", s.empty() ? "" : " ", static_cast<unsigned long long>(a));
        s += b;
    }
    return "{" + s + "}";
}

// The function f (0x00-0x44, one FDE) and "mid", a symbol inside it (0x0c): the functions [0x00, 0x44) and
// [0x0c, 0x44) both hold the br at 0x28, whose table's case 0 (0x04) lies before mid. Cut to mid's bounds, that
// case is lost; ACNHRecomp issue #58: it fell to the switch's default, a call into the middle of f.
rc::Module overlapping_jump_table() {
    static const uint32_t code[] = {
        0x14000004,  // 0x00 f:      b    disp
        0x52800140,  // 0x04 case0:  mov  w0, #10
        0xd65f03c0,  // 0x08         ret
        0xd503201f,  // 0x0c mid:    nop
        0x7100081f,  // 0x10 disp:   cmp  w0, #2
        0x54000148,  // 0x14         b.hi dflt
        0x10000741,  // 0x18         adr  x1, 0x100 (the table)
        0x38604822,  // 0x1c         ldrb w2, [x1, w0, uxtw]
        0x10ffff23,  // 0x20         adr  x3, case0
        0x8b020863,  // 0x24         add  x3, x3, x2, lsl #2
        0xd61f0060,  // 0x28         br   x3
        0x52800160,  // 0x2c case1:  mov  w0, #11
        0xd65f03c0,  // 0x30         ret
        0x52800180,  // 0x34 case2:  mov  w0, #12
        0xd65f03c0,  // 0x38         ret
        0x52800000,  // 0x3c dflt:   mov  w0, #0
        0xd65f03c0,  // 0x40         ret
    };
    const uint64_t text_size = sizeof code;
    rc::Module m;
    m.name = "test";
    m.image.assign(0x400, 0);
    for (size_t i = 0; i < sizeof code / 4; i++) put32(m.image, 4 * i, code[i]);
    m.text[0] = 0, m.text[1] = text_size;
    m.ro[0] = 0x100, m.ro[1] = 0x300;
    // the table: (case - case0) / 4
    m.image[0x100] = 0, m.image[0x101] = (0x2c - 0x04) / 4, m.image[0x102] = (0x34 - 0x04) / 4;
    // .eh_frame: a CIE without augmentation (absolute pointers) and f's FDE
    put32(m.image, 0x200, 9);  // CIE: length, id 0, version 1, "", code align 4, data align -8, return register 30
    m.image[0x208] = 1, m.image[0x209] = 0, m.image[0x20a] = 4, m.image[0x20b] = 0x78, m.image[0x20c] = 30;
    put32(m.image, 0x220, 20);    // FDE: length, CIE pointer, start, size
    put32(m.image, 0x224, 0x24);  // 0x224 - 0x200
    put64(m.image, 0x228, 0);
    put64(m.image, 0x230, text_size);
    // .eh_frame_hdr: version 1, no eh_frame pointer, a udata4 count, udata4 (initial location, FDE) pairs
    m.image[0x300] = 1, m.image[0x301] = 0xff, m.image[0x302] = 0x03, m.image[0x303] = 0x03;
    put32(m.image, 0x304, 1);
    put32(m.image, 0x308, 0);
    put32(m.image, 0x30c, 0x220);
    m.eh_frame_hdr[0] = 0x300, m.eh_frame_hdr[1] = 0x10;
    m.symbols.resize(2);
    m.symbols[1].name = "mid", m.symbols[1].value = 0x0c, m.symbols[1].shndx = 1;
    return m;
}

// keeps: x19 saved and restored; breaks: x19 written; tails: branches to breaks; wraps: saves x19 around a call to it
void clobbers() {
    static const uint32_t code[] = {
        0xa9be7bfd,  // 0x00 keeps:  stp x29, x30, [sp, #-32]!
        0xf9000bf3,  // 0x04         str x19, [sp, #16]
        0xaa0003f3,  // 0x08         mov x19, x0
        0xf9400bf3,  // 0x0c         ldr x19, [sp, #16]
        0xa8c27bfd,  // 0x10         ldp x29, x30, [sp], #32
        0xd65f03c0,  // 0x14         ret
        0xaa0003f3,  // 0x18 breaks: mov x19, x0
        0xd65f03c0,  // 0x1c         ret
        0x17fffffe,  // 0x20 tails:  b   breaks
        0xa9be7bfd,  // 0x24 wraps:  stp x29, x30, [sp, #-32]!
        0xf9000bf3,  // 0x28         str x19, [sp, #16]
        0x97fffffb,  // 0x2c         bl  breaks
        0xf9400bf3,  // 0x30         ldr x19, [sp, #16]
        0xa8c27bfd,  // 0x34         ldp x29, x30, [sp], #32
        0xd65f03c0,  // 0x38         ret
        0xaa0003e8,  // 0x3c plain:  mov x8, x0
        0xd65f03c0,  // 0x40         ret
        0xd10043ff,  // 0x44 moves:  sub sp, sp, #16
        0xd65f03c0,  // 0x48         ret
    };
    rc::Module m;
    for (uint32_t w : code)
        for (int k = 0; k < 4; k++) m.image.push_back(uint8_t(w >> (8 * k)));
    m.text[1] = sizeof code;
    rc::Analysis an;
    an.module = &m;
    static const uint64_t bounds[] = {0x00, 0x18, 0x20, 0x24, 0x3c, 0x44, 0x4c};
    for (int k = 0; k < 6; k++) an.functions.push_back({bounds[k], bounds[k + 1], true, ""});
    const rc::Clobbers want = {{0x18, 1ull << 19}, {0x20, 1ull << 19}, {0x44, 1ull << 31}}, got = rc::analyze_clobbers(an);
    check(got == want, "the functions that change x19 or SP, and only those");

    // a call to breaks reloads x19, one to keeps does not; both reload x0 and the flags,
    // which an outlined callee may have set (cmp; ret) for its caller's branch, and write them before the call
    auto after = [&](const char* callee) {
        auto r = rc::regcache_apply({"void t(nx::CPU& c) {", "    nx::subs64(c, c.x[19], c.x[0]);", "    " + std::string(callee) + "(c);", "    return;", "}"}, 0, &got);
        const std::string& ln = r[r.size() - 3];
        return ln.substr(ln.find("(c);"));
    };
    const std::string fl = " fl_ = {c.nf, c.zf, c.cf, c.vf, uint8_t(c.nf != c.vf)}; }";
    check(after("t_00000018") == "(c); x0 = c.x[0]; x19 = c.x[19];" + fl, "x19 is reloaded after " + after("t_00000018"));
    check(after("t_00000000") == "(c); x0 = c.x[0];" + fl, "x19 is kept after " + after("t_00000000"));
    const std::string spill = "c.nf = fl_.nf; c.zf = fl_.zf; c.cf = fl_.cf; c.vf = fl_.vf; ";
    for (const char* callee : {"t_00000000", "nx::call"}) {
        auto r = rc::regcache_apply({"void t(nx::CPU& c) {", "    nx::subs64(c, c.x[19], c.x[0]);", "    " + std::string(callee) + "(c);", "    return;", "}"}, 0, &got);
        check(r[r.size() - 3].find(spill + callee) != std::string::npos, std::string("flags before the call: ") + callee);
    }
    auto r = rc::regcache_apply({"void t(nx::CPU& c) {", "    nx::subs64(c, c.x[19], c.x[0]);", "    return;", "}"}, 0, &got);
    check(r[r.size() - 2].find(spill + "return;") != std::string::npos, "flags before a return");
}

// The start of every function asks for a mod's hook, by its place in the module's table (runtime/src/detours.cpp;
// tests/detours_test.cpp runs such functions)
void mod_hooks() {
    static const uint32_t code[] = {
        0x91000400,  // 0x00 f: add x0, x0, #1
        0xd65f03c0,  // 0x04    ret
        0x94000000,  // 0x08 g: bl  g
        0xd65f03c0,  // 0x0c    ret
    };
    rc::Module m;
    m.image.resize(sizeof code);
    for (size_t k = 0; k < sizeof code / 4; k++) put32(m.image, 4 * k, code[k]);
    m.text[1] = sizeof code;
    rc::Analysis an;
    an.module = &m;
    an.functions = {{0x00, 0x08, true, ""}, {0x08, 0x10, true, ""}};
    rc::Emitter e(an, "t");
    e.index = {{0x00, 0}, {0x08, 1}};
    for (const rc::Function& f : an.functions) {
        const std::string text = e.function(f);
        const std::string want = "    if (t_hooked[" + std::to_string(e.index.at(f.start)) + "] && nx_detour(c, ";
        const size_t at = text.find(want), line = text.find('\n', text.find('{')) + 1;
        check(at == line, "a mod's hook before all else: " + text.substr(line, text.find('\n', line) - line));
        if (at != line) continue;
        check(text.substr(line, text.find('\n', line) - line).find("ull)) [[unlikely]] return;") != std::string::npos,
              "nothing more when the hook ran");
        check(text.find("_hooked[", at + want.size()) == std::string::npos, "asked once");
    }
}

// A module of jump_tables.txt, and what must be found in it
struct Case {
    rc::Module m;
    std::vector<uint64_t> functions;
    rc::Clobbers clobbers;  // what they may change (0: nothing)
    struct Expect {
        uint64_t br;
        std::string kind;
        std::vector<uint64_t> targets;
    };
    std::vector<Expect> expect;
};

std::vector<Case> read_cases(const char* path) {
    std::vector<Case> out;
    std::ifstream in(path);
    for (std::string line; std::getline(in, line);) {
        std::istringstream ls(line);
        std::vector<std::string> w;
        for (std::string s; ls >> s;) w.push_back(s);
        if (w.empty() || w[0] == "#") continue;
        auto hex = [&](size_t k) { return std::stoull(w.at(k), nullptr, 16); };
        auto rest = [&](size_t k) {
            std::vector<uint64_t> v;
            for (; k < w.size(); k++) v.push_back(hex(k));
            return v;
        };
        if (w[0] == "module") {
            rc::Module& m = out.emplace_back().m;
            m.name = w.at(1);
            m.image.assign(0x4000, 0);
            m.text[0] = 0x1000, m.ro[0] = 0x2000, m.ro[1] = 0x2000;
            m.symbols.resize(1);
            continue;
        }
        Case& c = out.at(out.size() - 1);
        if (w[0] == "symbol") {
            rc::Symbol s;
            s.name = w.at(1), s.value = hex(2), s.shndx = 1;
            c.m.symbols.push_back(s);
        } else if (w[0] == "end") {
            c.m.text[1] = hex(1) - 0x1000;
        } else if (w[0] == "bytes" || w[0] == "half") {
            size_t at = hex(1);
            for (uint64_t v : rest(2)) {
                c.m.image.at(at++) = uint8_t(v);
                if (w[0] == "half") c.m.image.at(at++) = uint8_t(v >> 8);
            }
        } else if (w[0] == "functions") {
            c.functions = rest(1);
        } else if (w[0] == "clobbers") {
            uint64_t& mask = c.clobbers[hex(1)];
            for (size_t k = 2; k < w.size(); k++) mask |= 1ull << (w[k] == "sp" ? 31 : std::stoi(w[k].substr(1)));
        } else if (w[0] == "expect") {
            c.expect.push_back({hex(1), w.at(2), rest(3)});
        } else {
            const std::string& x = w.at(2);
            const bool many = x[0] == 'x' && x.size() > 1 &&
                              std::all_of(x.begin() + 1, x.end(), [](unsigned char ch) { return std::isdigit(ch); });
            const int n = many ? std::stoi(x.substr(1)) : 1;
            for (int k = 0; k < n; k++) put32(c.m.image, hex(0) + 4 * size_t(k), uint32_t(hex(1)));
        }
    }
    return out;
}

void jump_tables(const char* path) {
    const std::vector<Case> cases = read_cases(path);
    check(!cases.empty(), std::string("modules in ") + path);
    for (const Case& c : cases) {
        rc::Analysis an;
        rc::analyze(c.m, an, [](const std::string&) {});
        std::vector<uint64_t> starts;
        for (const rc::Function& f : an.functions) starts.push_back(f.start);
        check(starts == c.functions, c.m.name + ": functions " + list(starts));
        const rc::Clobbers changed = rc::analyze_clobbers(an);
        for (auto& [f, mask] : c.clobbers) {
            const uint64_t got = changed.count(f) ? changed.at(f) : 0;
            check(got == mask, c.m.name + ": what " + list({f}) + " may change, as a mask " + list({got}));
        }
        for (const Case::Expect& e : c.expect) {
            const std::vector<uint64_t> table = an.jump_tables[e.br], window = an.jump_windows[e.br];
            const std::string note = an.jump_notes[e.br];
            bool ok;
            if (e.kind == "table") {
                ok = table == e.targets && window.empty() && note.empty();
            } else if (e.kind == "window") {
                ok = note.find("all") != std::string::npos && window.size() == (0x1000 + c.m.text[1] - e.targets.at(0)) / 4 &&
                     window.front() == e.targets[0] && window.back() == 0x1000 + c.m.text[1] - 4;
            } else if (e.kind == "noted") {
                ok = table == e.targets && window.empty() && note.find("missing") != std::string::npos;
            } else {
                ok = table.empty() && std::count(an.unresolved_br.begin(), an.unresolved_br.end(), e.br) == 1 &&
                     (note.find("looks") != std::string::npos) == (e.kind == "unresolved");
            }
            check(ok, c.m.name + ": " + e.kind + ", table " + list(table) + ", window of " + std::to_string(window.size()) +
                          (note.empty() ? "" : ", " + note));
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: recomp_test <jump_tables.txt>\n");
        return 2;
    }
    jump_tables(argv[1]);
    clobbers();
    mod_hooks();
    rc::Module m = overlapping_jump_table();
    rc::Analysis an;
    rc::analyze(m, an, [](const std::string&) {});
    auto jt = an.jump_tables.find(0x28);
    check(jt != an.jump_tables.end(), "the br's jump table is found");
    if (jt != an.jump_tables.end())
        check(jt->second == std::vector<uint64_t>{0x04, 0x2c, 0x34},
              "a function overlapping the br keeps every target: " + list(jt->second));
    bool case0_entry = false;
    for (const rc::Function& f : an.functions) case0_entry |= f.start == 0x04;
    check(case0_entry, "the target before mid is an entry (tail-called from mid's copy of the switch)");
    check(an.unresolved_br.empty(), "no unresolved br");
    if (failures) {
        std::printf("%d failed\n", failures);
        return 1;
    }
    std::printf("all passed\n");
    return 0;
}
