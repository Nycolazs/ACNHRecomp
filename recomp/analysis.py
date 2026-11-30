"""Whole-module analysis: functions, PLT stubs, jump tables.

Works on capstone's lite disassembly (mnemonic + operand string), which is fast enough for the whole text.
"""
import bisect
import re
from array import array
from dataclasses import dataclass, field

import capstone

from . import ehframe, jumptables, nso

BRANCH_OUT = {"b", "bl", "cbz", "cbnz", "tbz", "tbnz"}
COND_B = re.compile(r"^b\.(\w+)$")
IMM = re.compile(r"#(-?0x[0-9a-f]+|-?\d+)")


def _imm(s):
    return int(s, 0)


def _regno(r):
    """x9 / w9 -> 9; sp/xzr etc -> name."""
    r = r.strip()
    if r in ("fp", "x29", "w29"):
        return 29
    if r in ("lr", "x30", "w30"):
        return 30
    m = re.fullmatch(r"[xw](\d+)", r)
    return int(m.group(1)) if m else r


def _ops(op_str):
    """Split an operand string on top-level commas (keeps [..] and {..} together)."""
    out, depth, cur = [], 0, ""
    for ch in op_str:
        if ch in "[{":
            depth += 1
        elif ch in "]}":
            depth -= 1
        if ch == "," and depth == 0:
            out.append(cur.strip())
            cur = ""
        else:
            cur += ch
    if cur.strip():
        out.append(cur.strip())
    return out


# Mnemonics whose first operand is not a destination register.
NO_DEST = {"str", "strb", "strh", "stur", "sturb", "sturh", "stp", "stlr", "stlrb", "stlrh", "st1", "st2", "st3", "st4",
           "cmp", "cmn", "tst", "fcmp", "fcmpe", "ccmp", "ccmn", "fccmp", "b", "bl", "br", "blr", "ret", "cbz", "cbnz",
           "tbz", "tbnz", "prfm", "nop", "udf", "brk", "svc", "msr", "dmb", "dsb", "isb", "clrex", "hint"}


class Insns:
    """addr -> (mnemonic, op_str) for the whole text, as a dict would hold it but in about a tenth of the memory:
    a mnemonic number and a shared operand string per instruction slot. ACNH's main has 16.5M instructions; as a
    dict of tuples they took 8 GB, more than the machines this targets have."""

    def __init__(self, t0, size):
        self.t0, self.n = t0, size // 4
        self.mn = array("H", bytes(2 * self.n))  # 0: no instruction (data, undecodable)
        self.op = [""] * self.n
        self.names = [""]
        self._ids = {}
        self._ops = {}

    def add(self, a, mn, op):
        k = self._ids.get(mn)
        if k is None:
            k = self._ids[mn] = len(self.names)
            self.names.append(mn)
        i = (a - self.t0) >> 2
        self.mn[i] = k
        self.op[i] = self._ops.setdefault(op, op)

    def done(self):
        self._ops = None  # the strings are shared by now; the lookup table is only for building

    def _index(self, a):
        i = (a - self.t0) >> 2
        return i if 0 <= i < self.n and not (a - self.t0) & 3 and self.mn[i] else -1

    def __contains__(self, a):
        return self._index(a) >= 0

    def get(self, a, default=None):
        i = self._index(a)
        return (self.names[self.mn[i]], self.op[i]) if i >= 0 else default

    def __getitem__(self, a):
        i = self._index(a)
        if i < 0:
            raise KeyError(a)
        return self.names[self.mn[i]], self.op[i]

    def __len__(self):
        return sum(1 for k in self.mn if k)

    def items(self):
        names, op, t0 = self.names, self.op, self.t0
        for i, k in enumerate(self.mn):
            if k:
                yield t0 + 4 * i, (names[k], op[i])


@dataclass
class Function:
    start: int
    end: int
    fde: bool = False
    name: str = ""


@dataclass
class Analysis:
    module: nso.Module
    insns: Insns  # addr -> (mnemonic, op_str)
    functions: list = field(default_factory=list)  # sorted by start
    plt: dict = field(default_factory=dict)  # stub addr -> import name
    got_imports: dict = field(default_factory=dict)  # got slot -> import name
    jump_tables: dict = field(default_factory=dict)  # br addr -> sorted target list
    # br addr -> sorted targets it may have besides: every one its instructions can compute, for a table whose address
    # is not known (jumptables.py). Only those in the function being emitted count; none becomes an entry.
    jump_windows: dict = field(default_factory=dict)
    names: dict = field(default_factory=dict)  # addr -> symbol name
    unresolved_br: list = field(default_factory=list)
    # br addr -> what is not known of its jump table, for the report; it may go elsewhere than its targets
    jump_notes: dict = field(default_factory=dict)

    def br_targets(self, f, a):
        """The addresses f's br at a is known to go to, sorted: its table's, and its window's that f holds."""
        window = self.jump_windows.get(a)
        if not window:
            return self.jump_tables.get(a, ())
        return sorted({*self.jump_tables.get(a, ()), *(t for t in window if f.start <= t < f.end)})

    def function_at(self, addr):
        i = bisect.bisect_right(self.functions, addr, key=lambda f: f.start) - 1
        return self.functions[i] if i >= 0 and addr < self.functions[i].end else None


def analyze(m, log=print, patched=()):
    """patched: text offsets a --variant patch wrote; a function whose patched code runs on past the end its FDE gives
    (a routine grown into the padding after it) keeps those words instead of falling into a function that isn't."""
    cs = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
    cs.skipdata = True
    t0, tn = m.text
    insns = Insns(t0, tn)
    # In slices: capstone decodes a whole buffer into one C array first (~250 bytes per instruction, 4 GB for main).
    step = 1 << 16
    for s in range(t0, t0 + tn, step):
        for a, _, mn, op in cs.disasm_lite(bytes(m.image[s:min(s + step, t0 + tn)]), s):
            if mn != ".byte":
                insns.add(a, mn, op)
    insns.done()
    an = Analysis(m, insns)
    text_end = t0 + tn

    an.got_imports = nso.plt_imports(m)
    # GOT slots of the module's own exports (a PLT call to a function it defines itself, as the SDK calls its setjmp):
    # named for the emitter's special cases, not treated as imports.
    an.got_local = {}
    for r in m.relocs:
        if r.type in (nso.R_AARCH64_JUMP_SLOT, nso.R_AARCH64_GLOB_DAT) and r.sym and not m.symbols[r.sym].imported:
            an.got_local[r.offset] = m.symbols[r.sym].name
    an.plt_local = {}
    for s in m.symbols:
        if s.name and not s.imported and m.in_text(s.value):
            an.names[s.value] = s.name

    # PLT stubs: adrp x16, page / ldr x17, [x16, #off] / add x16, x16, #off / br x17
    for a, (mn, op) in insns.items():
        if mn == "adrp" and op.startswith("x16,"):
            nxt = [insns.get(a + 4 * k, ("", "")) for k in (1, 2, 3)]
            if nxt[0][0] == "ldr" and nxt[0][1].startswith("x17, [x16") and nxt[2] == ("br", "x17"):
                page = _imm(IMM.search(op).group(1))
                off = IMM.search(nxt[0][1])
                got = page + (_imm(off.group(1)) if off else 0)
                an.plt[a] = an.got_imports.get(got, f"got_{got:x}")
                if got in an.got_local:
                    an.plt_local[a] = an.got_local[got]

    # Seeds.
    fdes = [f for f in ehframe.parse(m) if t0 <= f.start < text_end]
    entries = {f.start for f in fdes} | set(an.plt) | set(an.names)
    entries |= {a for a in m.init_array + m.fini_array if t0 <= a < text_end}
    for r in m.relocs:
        if r.type == nso.R_AARCH64_RELATIVE and t0 <= r.addend < text_end and r.addend in insns:
            entries.add(r.addend)
    for a, (mn, op) in insns.items():
        if mn == "bl":
            entries.add(_imm(IMM.search(op).group(1)))
        elif mn == "adr":
            t = _imm(IMM.search(op).group(1))
            if t0 <= t < text_end and t in insns:
                entries.add(t) if _looks_like_code_pointer(an, a, t) else None
    entries.add(t0) if t0 in insns else None
    fde_bounds = {f.start: f.start + f.size for f in fdes}
    grown = set(patched)
    if grown:
        for start, end in list(fde_bounds.items()):
            while end in grown and end not in entries:
                end += 4
            fde_bounds[start] = end
    log(f"  seeds: {len(fdes)} FDE, {len(an.plt)} PLT stubs, {len(entries)} entries")

    # The targets jumptables.py finds that this search does not, with the paths they open, until there is no other.
    extra = {}
    words = array("I", bytes(m.image[t0:t0 + (tn & ~3)]))
    while True:
        _fixpoint(an, entries, fdes, fde_bounds, extra, log)
        while more := _more_targets(an, extra, words):
            log(f"  jump tables: +{more} targets, {len(an.jump_notes)} with an unknown address")
        if not _outside(an, entries):
            break

    an.unresolved_br = [a for a, (mn, _) in insns.items()
                        if mn == "br" and a not in an.jump_tables and a not in an.jump_windows and not _in_plt(an, a)]
    for a in an.unresolved_br:
        f = an.function_at(a)
        if f and jumptables.looks_like_one(a, f.start, words, t0):
            an.jump_notes[a] = "looks like a jump table, but is not resolved"
    return an


def _fixpoint(an, entries, fdes, fde_bounds, extra, log):
    """The functions and their jump tables (an.functions, an.jump_tables), from and into entries.
    extra: br addr -> targets its table has too."""
    insns = an.insns
    # Fixpoint: build ranges, resolve jump tables, promote out-of-range branch targets to entries.
    # The passes add the targets of the functions found in the one before: chains of out-of-line routines (a patch's
    # routines in unused space, branching on to the next and back into a function) take one pass per link.
    for it in range(400):
        an.functions = _ranges(an, sorted(entries), fdes, fde_bounds)
        an.jump_tables = dict(extra)
        new = set()
        for f in an.functions:
            if f.start in an.plt:
                continue
            for a in range(f.start, f.end, 4):
                ins = insns.get(a)
                if not ins:
                    continue
                mn, op = ins
                if mn in BRANCH_OUT or COND_B.match(mn):
                    if mn == "bl":
                        continue
                    t = _imm(IMM.findall(op)[-1])
                    if not (f.start <= t < f.end) and t in insns and t not in entries:
                        new.add(t)
                elif mn == "br":
                    tg = _jump_table(an, f, a)
                    if tg is not None:
                        # Keep every function's view: the table is cut to each function's bounds, and a function
                        # that overlaps this br must not lose the targets another one saw (issue #58, the SpeedFix's
                        # entry 0x10cac40 in the middle of a table: a lost case became a call into a function's middle).
                        an.jump_tables[a] = sorted(set(an.jump_tables.get(a, ())) | set(tg))
        # Functions that share a tail share its jump tables (keyed by the br), and a table can reach back before
        # a later entry (ACNH main: the entry 0x3aeaf14 runs into br 0x3aeb000, whose case 0 is 0x3aeaf0c).
        # Such targets become entries, so the emitter can tail-call them.
        new |= _outside(an, entries)
        log(f"  pass {it}: {len(an.functions)} functions, {len(an.jump_tables)} jump tables, +{len(new)} entries")
        if not new:
            break
        entries |= new
    else:
        raise SystemExit("analysis: branch targets still growing after 400 passes")


def _outside(an, entries):
    """The jump table targets outside a function that holds their br, which are no entries yet."""
    brs = sorted(an.jump_tables)
    return {t for f in an.functions for a in brs[bisect.bisect_left(brs, f.start):bisect.bisect_left(brs, f.end)]
            for t in an.jump_tables[a] if not (f.start <= t < f.end) and t in an.insns and t not in entries}


def _more_targets(an, extra, words):
    """What jumptables.py finds for the functions as they are, into an.jump_tables (and extra, for the next
    _fixpoint) and an.jump_windows: how many targets are new."""
    t0 = an.module.text[0]
    starts = [f.start for f in an.functions]
    brs = [t0 + 4 * k for k, w in enumerate(words) if w & 0xFFFFFC1F == 0xD61F0000]
    new = 0
    for k, f in enumerate(an.functions):
        own = brs[bisect.bisect_left(brs, f.start):bisect.bisect_left(brs, f.end)]
        if not own or f.start in an.plt or f.end > t0 + 4 * len(words):
            continue
        roots = set(starts[k + 1:bisect.bisect_left(starts, f.end)])
        found, windows, wide = jumptables.resolve(an, f, own, roots, words, t0)
        for a, n in wide.items():
            an.jump_notes[a] = f"its jump table's address is not known ({n} targets possible): some may be missing"
        for a, ts in windows.items():
            an.jump_notes[a] = f"its jump table's address is not known: all {len(ts)} targets possible are taken"
        for into, got in ((an.jump_tables, found), (an.jump_windows, windows)):
            for a, ts in got.items():
                if fresh := ts - set(into.get(a, ())):
                    new += len(fresh)
                    into[a] = sorted(fresh.union(into.get(a, ())))
                    if into is an.jump_tables:
                        extra[a] = into[a]
    return new


def _in_plt(an, a):
    return any(s <= a < s + 16 for s in (a - 12, a - 8, a - 4, a) if s in an.plt)


def _looks_like_code_pointer(an, a, t):
    # adr used for jump-table anchors is followed by an add ..., lsl #2 into a br; those are not functions.
    for k in range(1, 4):
        mn, op = an.insns.get(a + 4 * k, ("", ""))
        if mn == "add" and "lsl #2" in op:
            return False
    return True


def _ranges(an, entries, fdes, fde_bounds):
    """Function ranges: FDE bounds when known, otherwise up to the next entry. Entries inside an FDE function
    become separate functions that run to that FDE's end (shared tails)."""
    t0, tn = an.module.text
    text_end = t0 + tn
    fde_starts = [f.start for f in fdes]
    funcs = []
    for i, e in enumerate(entries):
        if e in an.plt:
            funcs.append(Function(e, e + 16))
            continue
        if e in fde_bounds:
            funcs.append(Function(e, fde_bounds[e], fde=True))
            continue
        # Inside an FDE function?
        j = bisect.bisect_right(fde_starts, e) - 1
        if j >= 0 and e < fdes[j].start + fdes[j].size:
            funcs.append(Function(e, fdes[j].start + fdes[j].size))
            continue
        nxt = entries[i + 1] if i + 1 < len(entries) else text_end
        k = bisect.bisect_right(fde_starts, e)
        if k < len(fde_starts):
            nxt = min(nxt, fde_starts[k])
        funcs.append(Function(e, nxt))
    for f in funcs:
        f.name = an.names.get(f.start, "")
    return funcs


def _find_def(an, f, before, reg):
    """Last instruction in f before `before` (linear, backwards) that writes register number `reg`."""
    a = before - 4
    while a >= f.start:
        mn, op = an.insns.get(a, ("", ""))
        if mn and mn not in NO_DEST:
            ops = _ops(op)
            if ops and _regno(ops[0]) == reg:
                return a, mn, ops
            # ldp writes two registers.
            if mn in ("ldp", "ldpsw") and len(ops) > 1 and _regno(ops[1]) == reg:
                return a, mn, ops
        a -= 4
    return None


def _const(an, f, before, reg, depth=0):
    """Constant value of `reg` at `before` if it comes from adrp[+add] / adr / mov."""
    d = _find_def(an, f, before, reg)
    if not d or depth > 4:
        return None
    a, mn, ops = d
    if mn in ("adr", "adrp"):
        return _imm(IMM.search(ops[1]).group(1))
    if mn == "add" and len(ops) == 3 and ops[2].startswith("#") and _regno(ops[1]) != "sp":
        base = _const(an, f, a, _regno(ops[1]), depth + 1)
        return None if base is None else base + _imm(ops[2][1:])
    if mn == "mov" and ops[1].startswith("#"):
        return _imm(ops[1][1:])
    if mn == "mov":
        return _const(an, f, a, _regno(ops[1]), depth + 1)
    return None


def _jump_table(an, f, br):
    """Targets of a compressed clang jump table ending at `br`, or None."""
    m = an.module
    reg = _regno(an.insns[br][1])
    d = _find_def(an, f, br, reg)
    if not d or d[1] != "add" or len(d[2]) < 3:
        return None
    a_add, _, ops = d
    shift = 0
    mshift = re.search(r"(lsl|sxtw|uxtw) #(\d+)", ",".join(ops[2:]))
    if mshift:
        shift = int(mshift.group(2))
    # Either operand can be the loaded entry; the other one is the anchor (anchor + entry << shift).
    ld = anchor = None
    for ent_op, anc_op in ((ops[2], ops[1]), (ops[1], ops[2])):
        cand = _find_def(an, f, a_add, _regno(ent_op))
        if cand and cand[1].startswith("ldr") and "[" in ",".join(cand[2]):
            ld = cand
            anchor = _const(an, f, a_add, _regno(anc_op))
            if anc_op is ops[2] and shift:
                return None  # shifted anchor: not a jump table shape we know
            break
    if ld is None or anchor is None:
        return None
    a_ld, ld_mn, ld_ops = ld
    size = {"ldrb": 1, "ldrh": 2, "ldrsb": 1, "ldrsh": 2, "ldrsw": 4, "ldr": 4}.get(ld_mn)
    signed = ld_mn in ("ldrsb", "ldrsh", "ldrsw")
    mem = re.match(r"\[(\w+)(?:, (\w+))?", ld_ops[1])
    if not size or not mem or not mem.group(2):
        return None
    base_reg = _regno(mem.group(1))
    idx = _regno(mem.group(2))
    count = _bound(an, f, a_ld, idx)

    def entries(table):
        return jumptables.read_entries(an, f, table, anchor, size, signed, shift, count)

    table = _const(an, f, a_ld, base_reg)
    if table is not None and m.in_image(table):
        out, _ = entries(table)
        return sorted(set(out)) if out else None
    # The base register's last definition in address order is not a constant (control flow reaches the load from
    # another path: Wonder's main+28b3bc takes x24 from an adrp/add 0x5000 bytes earlier, the linear search found an
    # unrelated movk). With a known bound, try every constant the function puts in that register and keep one whose
    # entries all land on instructions of this function.
    if count is None:
        return None
    candidates = []
    a = f.start
    while a < f.end:
        mn, op = an.insns.get(a, ("", ""))
        ops = _ops(op)
        if mn in ("adrp", "adr", "add") and ops and _regno(ops[0]) == base_reg:
            c = _const(an, f, a + 4, base_reg)
            if c is not None and m.in_image(c) and c not in candidates:
                candidates.append(c)
        a += 4
    # Several constants can pass that test (main+28b3bc: an add x24, x23, #0x90 as well as the real adrp/add), and
    # extra labels are harmless (a case only fires on its exact target), so the union of all of them is taken.
    found = set()
    for c in candidates:
        out, misses = entries(c)
        if out and misses == 0:
            found.update(out)
    return sorted(found) if found else None


def _bound(an, f, before, idx):
    """Number of table entries from `cmp idx, #N` + b.hi/b.hs before the load. The index may be a zero/sign
    extended copy of the compared register (and x8, x22, #0xffffffff / mov / uxtw / sxtw)."""
    regs = {idx}
    a = before - 4
    while a >= max(f.start, before - 4 * 40):
        mn, op = an.insns.get(a, ("", ""))
        ops = _ops(op)
        copy = (len(ops) >= 2 and ops[1][0] in "xw" and
                (mn in ("mov", "uxtw", "sxtw") or
                 (mn == "and" and len(ops) == 3 and ops[2] in ("#0xffffffff", "#4294967295"))))
        if copy and _regno(ops[0]) in regs:
            # Before this point the index lives in the source register.
            regs.discard(_regno(ops[0]))
            regs.add(_regno(ops[1]))
            a -= 4
            continue
        if mn == "cmp" and len(ops) == 2 and _regno(ops[0]) in regs and ops[1].startswith("#"):
            n = _imm(ops[1][1:])
            # Find the branch that uses these flags; a cmp guarding anything else (b.ne, ...) is no bound.
            for k in range(1, 6):
                bm = an.insns.get(a + 4 * k, ("", ""))[0]
                if bm == "b.hi":
                    return n + 1
                if bm == "b.hs":
                    return n
            return None
        if mn and mn not in NO_DEST and ops and _regno(ops[0]) in regs:
            # The index was produced here (e.g. ldrb w8, [x27, #3]) with no bounds check after it: an older cmp of
            # the same register guards another value. Wonder's main+22e5f8 lost a case to exactly that (the cmp
            # w8, #2 of a previous branch capped the table at 3 entries).
            return None
        a -= 4
    return None
