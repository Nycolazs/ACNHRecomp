"""Whole functions through the Python recompiler: random C++ with switches in loops, compiled by clang for AArch64.

  - every jump table's targets are compared with those clang wrote (a missing one is fatal at run time)
  - with --run, the recompiled functions run on this PC and the AArch64 ones in Unicorn, and the result, the registers
    a call keeps and the memory are compared. Runs that Unicorn does not finish, or where a br goes to none of clang's
    targets (an unreachable default reached), are left out.
  - --windows: no table's address is taken as known, so that every br goes through a window (jumptables.py)

Usage: python -m tests.switch_fuzz <first seed> <last seed> <work dir> [--run] [--windows]
(Linux x86-64: clang, clang++ and ld.lld with the AArch64 target, capstone, unicorn for --run. No game files.)
"""
import argparse
import os
import random
import re
import struct
import subprocess

from recomp import analysis, clobbers, emit, jumptables, nso

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TARGET = ["-target", "aarch64-linux-gnu"]
BASE, BUF, STACK = 0x4000000000, 0x300000000, 0x310000000
IMAGE, MEM, STOP = 0x40000, 0x10000, 0x3F000  # sizes; what x30 holds, in the image
FUNCS, RUNS = 6, 4

PRELUDE = """
extern "C" { int ext0(void*, long); int ext1(int); bool nxt(void*); void sink(long, long, long, long); }
struct R { const unsigned char* p; unsigned type; unsigned char b; unsigned short h; long val; long a[64]; int* tab; float f; };
"""
CALLEES = """
extern "C" {
__attribute__((noinline)) int ext0(void* p, long v) { return ext1((int)v); }
__attribute__((noinline)) int ext1(int v) { asm volatile("" ::: "memory"); return v * 3; }
__attribute__((noinline)) bool nxt(void* p) {  // what follows the R: how many times to go on, a random state
    R* s = (R*)p; unsigned long* q = (unsigned long*)(s + 1); asm volatile("" ::: "memory");
    if (!q[0]) return false;
    q[0]--; q[1] = q[1] * 6364136223846793005ul + 1442695040888963407ul;
    s->type = (q[1] >> 40) % 24; s->b = (q[1] >> 45) % 70; s->h = (q[1] >> 50) % 9; s->val = (q[1] >> 35) % 12;
    return true; }
__attribute__((noinline)) void sink(long, long, long, long) { asm volatile("" ::: "memory"); }
}
"""


def source(r):
    """Random C++ functions fn0, fn1, ..."""
    def expr():
        return r.choice(["s->val", "s->a[1]", "s->a[(unsigned)i & 63]", "x", "y", "z * 3", "(long)(x ^ y)",
                         "s->a[x & 63] * stride", "base[(unsigned)(i * stride)]", "ext1((int)x)", "(long)s->f"])

    def stmt(d):
        k = r.randrange(12)
        if k == 4 and d < 3:
            return f"if ({expr()} > {r.randrange(100)}) {{ {stmt(d + 1)} }}"
        if k == 8 and d < 2:
            return f"for (int q = 0; q < (int){expr()}; q++) {{ {stmt(d + 1)} }}"
        if k == 10 and d < 1 and r.random() < .5:
            return "return x + y;"
        return {0: f"ext0(s, {expr()});", 1: f"x += {expr()};", 2: f"y ^= {expr()};",
                3: f"s->a[{r.randrange(64)}] = {expr()};", 4: "z++;", 5: f"z = {expr()};",
                6: f"sink(x, y, z, {expr()});", 7: f"s->tab[{expr()} & 31] = (int)stride;", 8: "x++;",
                9: f"s->f *= (float){expr()};"}.get(k, f"x = y + {r.randrange(1000)};")

    def switch(d, cont):
        n, first = r.choice([4, 5, 6, 8, 10, 13, 17, 30, 60]), r.choice([0, 0, 0, 1, 3, 10])
        what = r.choice(["s->type", "s->b", "s->h", "(unsigned)s->val", "s->val", "(int)s->type - 3", "(s->type & 15)",
                         "(s->b >> 4)", "(int)x"])
        unreachable = r.random() < .25
        hole = r.choice([0, 0, .1, .4]) if unreachable else .1
        cases = []
        for k in range(first, first + n):
            if k == first or r.random() >= hole:
                end = r.choice(["break;", "break;", "break;", cont, ""])
                cases.append(f"case {k}: {' '.join(stmt(d + 1) for _ in range(r.choice([1, 1, 2, 3, 2])))} {end}")
        default = "default: __builtin_unreachable();" if unreachable else r.choice(
            ["", "default: return 1;", f"default: {stmt(d + 1)} break;"])
        return f"switch ({what}) {{ {' '.join(cases)} break; {default} }}"

    out = [PRELUDE]
    for fn in range(FUNCS):
        before = r.choice(["", "if (!s) return 0;", "if (n < 0) { ext1(n); return 2; }",
                           "if (!nxt(s)) { sink(1, 2, 3, 4); return x; }"])
        loop, cont = r.choice([("while (nxt(s)) { %s }", "continue;"), ("do { %s } while (nxt(s));", "continue;"),
                               ("for (int k = 0; k < n; k++) { i = k; %s }", "continue;"), ("%s", "break;")])
        body = [stmt(0) for _ in range(r.randrange(3))] + [switch(1, cont)]
        body += [switch(1, cont)] if r.random() < .3 else []
        code = loop % " ".join(body + [stmt(0) for _ in range(r.randrange(2))])
        if r.random() < .3:
            code = f"for (int m = 0; m < (int)s->h; m++) {{ y += m; {code} {switch(1, 'continue;') if r.random() < .5 else ''} }}"
        keep = r.choice([0, 0, 6, 12])  # values to keep in registers over the loop
        before += " ".join(f"long p{q} = s->a[{q}] * x;" for q in range(keep))
        code += " ".join(f"z ^= p{q};" for q in range(keep))
        out.append(f'extern "C" long fn{fn}(R* s, int n, unsigned stride, long* base, long x, long y) '
                   f"{{ long z = 0; int i = n; {before} {stmt(0)} {code} {stmt(0)} return x + z; }}")
    return "\n".join(out) + CALLEES


def build(seed, work):
    """(the module, its symbols, {table: its (size, target, anchor) entries} as clang wrote them)."""
    r = random.Random(seed)
    path = os.path.join(work, f"{seed}")
    with open(path + ".cpp", "w") as f:
        f.write(source(r))
    flags = [r.choice(["-O2", "-O2", "-O3", "-Os"]), "-mcpu=cortex-a57"]
    flags += r.choice([["-funwind-tables"], ["-fno-unwind-tables", "-fno-asynchronous-unwind-tables"]])
    flags += r.choice([[], [], ["-mllvm", "-enable-machine-outliner=always"]]) + r.choice([[], ["-fno-omit-frame-pointer"]])
    subprocess.run(["clang++", *TARGET, "-std=c++20", "-w", "-fno-exceptions", "-fPIC", "-fno-stack-protector", *flags, "-mllvm",
                    "-min-jump-table-entries=4", "-S", path + ".cpp", "-o", path + ".s"], check=True)
    with open(path + ".s") as f:  # its labels kept as symbols
        asm = re.sub(r"\.L(JTI\d+_\d+|BB\d+_\d+)", r"K\1", f.read())
    with open(path + ".s", "w") as f:
        f.write(asm)
    tables, table = {}, None
    for ln in asm.splitlines():
        if m := re.match(r"(KJTI\d+_\d+):", ln):
            table = tables.setdefault(m[1], [])
        elif table is not None and (m := re.match(r"\s+\.(byte|hword)\s+\(?(KBB\d+_\d+)-(KBB\d+_\d+)\)?>>2", ln)):
            table.append((m[1], m[2], m[3]))
        elif ln.strip():
            table = None
    subprocess.run(["clang", *TARGET, "-c", path + ".s", "-o", path + ".o"], check=True)
    subprocess.run(["ld.lld", "-shared", "-Bsymbolic", "--eh-frame-hdr", "-z", "separate-code", "--image-base=0",
                    "-o", path + ".so", path + ".o"], check=True)
    return (*load(path + ".so"), tables)


def load(path):
    """An AArch64 ELF as a module, and all its symbols: name -> (address, size, type)."""
    with open(path, "rb") as f:
        raw = f.read()
    shoff = struct.unpack_from("<Q", raw, 0x28)[0]
    n, names = struct.unpack_from("<HH", raw, 0x3C)
    secs = [struct.unpack_from("<IIQQQQIIQQ", raw, shoff + 64 * k) for k in range(n)]  # name, type, flags, addr, ...

    def text(s, at):
        return raw[s[4] + at:raw.index(b"\0", s[4] + at)].decode()
    image = bytearray(max(s[3] + s[5] for s in secs if s[2] & 2))
    for s in secs:
        if s[2] & 2 and s[1] != 8:
            image[s[3]:s[3] + s[5]] = raw[s[4]:s[4] + s[5]]
    by = {text(secs[names], s[0]): s for s in secs}
    code, sy = by[".text"], by[".symtab"]
    m = nso.Module("t", image, (code[3], code[5]), (0, code[3]), (len(image), 0), (len(image), 0))
    if hdr := by.get(".eh_frame_hdr"):
        m.eh_frame_hdr = hdr[3], hdr[5]
    m.symbols = [nso.Symbol("", 0, 0, 0, 0, 0)]
    symbols = {}
    for k in range(sy[5] // 24):
        name, info, _, _, value, size = struct.unpack_from("<IBBHQQ", raw, sy[4] + 24 * k)
        name = text(secs[sy[6]], name)
        symbols[name] = value, size, info & 15
        if info & 15 == 2 and m.in_text(value):
            m.symbols.append(nso.Symbol(name, value, size, 2, 1, 1))
    return m, symbols


def clang_targets(m, symbols, tables):
    """br -> the targets clang gave its table, without its function's end (an unreachable default's empty block)."""
    by_anchor = {}
    for entries in filter(None, tables.values()):
        by_anchor.setdefault(symbols[entries[0][2]][0], []).append({symbols[t][0] for _, t, _ in entries})
    ends = {v + size for v, size, kind in symbols.values() if kind == 2}
    out = {}
    for br in range(m.text[0], sum(m.text), 4):
        w = m.u32(br)
        if w & 0xFFFFFC1F != 0xD61F0000:
            continue
        for a in range(br - 4, br - 48, -4):
            x = m.u32(a)
            if x & 0x9F00001F == 0x10000000 | w >> 5 & 31:
                imm = (x >> 5 & 0x7FFFF) << 2 | x >> 29 & 3
                found = by_anchor.get(a + imm - ((imm >> 20) << 21), [])
                if len(found) == 1:  # two tables of the same anchor are not told apart
                    out[br] = found[0] - ends
                break
    return out


HEAD = r"""
#include <nx/cpu.h>
#include <sys/mman.h>
#include <unistd.h>
#include <csetjmp>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#define NXB 0x4000000000ull
struct Entry { uint64_t a; nx::Fn f; };
extern const Entry entries[];
namespace nx {
static void stop(const char* what, uint64_t a) { std::printf("%s %llx\n", what, (unsigned long long)(a - NXB)); std::fflush(stdout); _exit(3); }
void call(CPU& c, uint64_t t) {
    for (const Entry* e = entries; e->f; e++) if (NXB + e->a == t) return e->f(c);
    stop("call into the middle of a function", t);
}
[[noreturn]] void unimpl(CPU&, uint64_t pc, const char*) { stop("unimplemented", pc); __builtin_unreachable(); }
void svc(CPU&, uint32_t, uint64_t) {}
uint64_t mrs(CPU&, uint32_t) { return 0; }
void msr(CPU&, uint32_t, uint64_t) {}
}
// A mod's hook on every function, which only calls it (runtime/src/detours.cpp)
bool nx_detour(nx::CPU& c, uint64_t pc) {
    static uint64_t past = 0;
    if (past == pc) { past = 0; return false; }
    past = pc;
    nx::call(c, pc);
    return true;
}
static void map(uint64_t a, size_t n) { if (mmap((void*)a, n, 3, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0) == MAP_FAILED) _exit(9); }
int main(int, char** v) {
    map(NXB, IMAGE); map(BUF, 0x100000); map(STACK, 0x100000);
    FILE* f = std::fopen(v[1], "rb"); std::fread((void*)NXB, 1, IMAGE, f); std::fclose(f);
    nx::CPU c{}; uint64_t start;
    f = std::fopen(v[2], "rb"); std::fread(&start, 8, 1, f); std::fread(c.x, 8, 32, f); std::fread((void*)BUF, 1, MEM, f); std::fclose(f);
    alarm(10);
    nx::call(c, start);
    f = std::fopen(v[3], "wb"); std::fwrite(c.x, 8, 32, f); std::fwrite((void*)BUF, 1, MEM, f); std::fclose(f);
}
"""


def run(seed, work, m, symbols, an, targets, totals):
    import unicorn as uc
    from unicorn import arm64_const as U
    e = emit.Emitter(an, prefix="t")
    e.clobbers = clobbers.analyze(an)
    e.index = {x.start: k for k, x in enumerate(an.functions)}
    path = os.path.join(work, f"{seed}")
    with open(path + ".run.cpp", "w") as f:
        f.write(f"#define IMAGE {IMAGE}\n#define MEM {MEM}\n#define BUF {BUF}ull\n#define STACK {STACK}ull\n" + HEAD)
        hooked = ", ".join(["1"] * len(an.functions)) if seed % 2 else "0"
        f.write(f"uint8_t t_hooked[{len(an.functions)}] = {{{hooked}}};\n")
        f.write("\n\n".join(e.function(x) for x in an.functions) + "\nconst Entry entries[] = {")
        f.write(", ".join(f"{{{x.start:#x}, t_{x.start:08X}}}" for x in an.functions) + ", {0, nullptr}};\n")
    subprocess.run(["clang++", "-std=c++20", "-O1", "-march=x86-64-v3", f"-I{ROOT}/runtime/include", "-w",
                    path + ".run.cpp", "-o", path + ".run"], check=True)
    image = bytes(m.image).ljust(IMAGE, b"\0")
    with open(path + ".image", "wb") as f:
        f.write(image)
    regs = [U.UC_ARM64_REG_X0 + k for k in range(29)] + [U.UC_ARM64_REG_X29, U.UC_ARM64_REG_X30, U.UC_ARM64_REG_SP]
    r = random.Random(seed)
    for fn in range(FUNCS * RUNS):
        start = symbols[f"fn{fn % FUNCS}"][0]
        mem = bytearray(MEM)  # the R and what nxt() reads after it, tab at 0x2000, base at 0x4000
        struct.pack_into("<QIBxHq", mem, 0, 0, r.randrange(24), r.randrange(70), r.randrange(1, 5), r.randrange(12))
        struct.pack_into("<64q", mem, 0x18, *(r.randrange(50) for _ in range(64)))
        struct.pack_into("<Qf4xQQ", mem, 0x218, BUF + 0x2000, 1.5, r.randrange(1, 30), r.getrandbits(60))
        struct.pack_into("<4096q", mem, 0x4000, *(k % 37 for k in range(4096)))
        x = [0xAB00 + k for k in range(32)]
        x[:6] = BUF, r.randrange(1, 12), r.randrange(1, 4), BUF + 0x4000, r.randrange(40), r.randrange(40)
        x[30], x[31] = BASE + STOP, STACK + 0x80000
        emu = uc.Uc(uc.UC_ARCH_ARM64, uc.UC_MODE_ARM)
        for at, size in ((BASE, IMAGE), (BUF, 0x100000), (STACK, 0x100000)):
            emu.mem_map(at, size)
        emu.mem_write(BASE, image)
        emu.mem_write(BUF, bytes(mem))
        for reg, v in zip(regs, x):
            emu.reg_write(reg, v)
        undefined = []

        def at_br(emu, a, size, data):
            a -= BASE
            if emu.reg_read(regs[m.u32(a) >> 5 & 31]) - BASE not in targets.get(a, ()):
                undefined.append(a)
        for br in targets:
            emu.hook_add(uc.UC_HOOK_CODE, at_br, begin=BASE + br, end=BASE + br)
        try:
            emu.emu_start(BASE + start, BASE + STOP, count=300000)
        except uc.UcError:
            undefined.append(0)
        if undefined or emu.reg_read(U.UC_ARM64_REG_PC) != BASE + STOP:
            totals["left out"] += 1
            continue
        want, want_mem = [emu.reg_read(k) for k in regs], bytearray(emu.mem_read(BUF, MEM))
        with open(path + ".in", "wb") as f:
            f.write(struct.pack("<33Q", BASE + start, *x) + mem)
        p = subprocess.run([path + ".run", path + ".image", path + ".in", path + ".out"], capture_output=True, text=True)
        if p.returncode:
            totals["stopped"] += 1
            print(f"seed {seed} fn{fn % FUNCS}: {p.stdout.strip() or f'exit code {p.returncode}'}")
            continue
        with open(path + ".out", "rb") as f:
            got, got_mem = struct.unpack("<32Q", f.read(256)), bytearray(f.read())
        for b in want_mem, got_mem:  # a NaN's sign is not the same on x86
            if struct.unpack_from("<I", b, 0x220)[0] & 0x7FFFFFFF > 0x7F800000:
                b[0x220:0x224] = bytes(4)
        bad = [f"x{k}" for k in [0, *range(19, 30), 31] if got[k] != want[k]] + (["memory"] if got_mem != want_mem else [])
        totals["different" if bad else "same"] += 1
        if bad:
            print(f"seed {seed} fn{fn % FUNCS}: {', '.join(bad)} differ")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("first", type=int)
    ap.add_argument("last", type=int)
    ap.add_argument("work")
    ap.add_argument("--run", action="store_true")
    ap.add_argument("--windows", action="store_true")
    args = ap.parse_args()
    os.makedirs(args.work, exist_ok=True)
    if args.windows:
        real, jumptables.MAX_WINDOW = jumptables._result, 1 << 30
        analysis._jump_table = lambda *_: None
        jumptables._result = lambda *a: (None, False, *v[2:]) if (v := real(*a))[0] else v
    totals = {"tables": 0, "incomplete": 0, "address not known": 0, "targets more than clang's": 0}
    if args.run:
        totals.update({"same": 0, "different": 0, "stopped": 0, "left out": 0})
    for seed in range(args.first, args.last + 1):
        m, symbols, tables = build(seed, args.work)
        an = analysis.analyze(m, log=lambda *_: None)
        targets = clang_targets(m, symbols, tables)
        totals["address not known"] += len(an.jump_notes)
        for br, want in targets.items():
            got = {*an.jump_tables.get(br, ()), *an.jump_windows.get(br, ())}
            totals["tables"] += 1
            totals["targets more than clang's"] += len(got - want)
            if want - got:
                totals["incomplete"] += 1
                print(f"seed {seed}: br {br:x} misses {[hex(t) for t in sorted(want - got)]}")
        if args.run:
            run(seed, args.work, m, symbols, an, targets, totals)
    print(", ".join(f"{k}: {v}" for k, v in totals.items()))


if __name__ == "__main__":
    main()
