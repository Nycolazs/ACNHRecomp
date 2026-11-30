"""Jump tables by reaching definitions: which addresses the br of a compressed clang jump table can go to.

A br's switch (emit.py) compares the address the guest computed: a target too many is a label nothing uses, one too
few falls to nx::call, which is fatal in the middle of a function. So this looks for a set that holds every target.
analysis.py's search reads the code backwards in address order, and misses targets of tables clang makes:
  - the table's address is set before a loop, the function's epilogue (ldp x26, x25, [sp, #16]) lies between the two,
    and nothing bounds the index: the br was not resolved;
  - another constant put in the same register (mov w20, #384) lies between them: the entries read were not the table's;
  - more than four entries are the function's end (read_entries): the ones after them were not read.
Issue #107 (main+62140c, which goes to main+621410) may be the first one. It is a hypothesis: what was published of
its code fits, but not where the table's address is set nor whether the index is checked.

Every branch clang makes for such a table is
    adr  xA, anchor                the lowest of the targets
    ldrb wE, [xT, xI]              or ldrh wE, [xT, xI, lsl #1]
    add  xA, xA, xE, lsl #2
    br   xA
so the targets are anchor + 4 * entry, whatever xT is. The table's address (xT) is taken from the values that reach
the load over the function's branches: it is known only when every path, from the function's start and from every
other entry inside it, gives a constant (the same one, in clang's code). Calls change x0-x18 and x30 (AAPCS64), and
what outlined code changes when it is called (_outlined). The entries are then read up to the most the index can be on
every path (a range check, a byte load, a mask); when nothing bounds it (clang leaves the check out when the default
is unreachable), as far as they are targets in the function, as the table's own all are, and 256 at most. When the
address is not known, every address in the function that anchor + 4 * entry can give is a target (a window), if they
are few; else those of the tables some paths give, and the report says so.

The paths are those of the code that is emitted, with the targets found so far: analysis.py repeats this until it
finds no other, so each br's targets cover what its table gives on every path of them. A table that is not in the
read-only data or the code, or none of whose entries is a target, is not known. Assumed: functions keep to AAPCS64;
a function's bounds are right; and a target read past a table's end is no path when it falls between the instructions
above, between an adrp and its add (each is one instruction until clang writes it out), or between where the table's
address is made and the load, with no branch and nothing that branches there in between (a jump there would need the
same address).
"""
from .clobbers import KEPT_X, writes

GP = 0x7FFFFFFF  # x0-x30
CALL = 0x4007FFFF  # x0-x18, x30
M32, M64 = 0xFFFFFFFF, 0xFFFFFFFFFFFFFFFF
# A register's value: the constants it may be (None: too many), whether it can be nothing else, and the most its low
# half and all of it can be.
TOP = ((), False, M32, M64)
WORD = ((), False, M32, M32)
MAX_CONSTS = 4
FLAGS = 31  # in a state: (register, 64-bit, immediate) of the cmp the flags come from
MAX_WINDOW = 256  # the most targets a window may have: all a byte table can give
MAX_ENTRIES = 256  # how many entries are read when nothing says how many there are
MAX_PROVEN = 4096  # and at most, when what the index can be does


def _sx(v, bits):
    return v - (1 << bits) if v >> (bits - 1) & 1 else v


def read_entries(an, f, table, anchor, size, signed, shift, count=None, limit=MAX_ENTRIES):
    """(targets, misses) of the table at `table`. count: how many entries it has, when that is known.
    Otherwise every entry that lands on an instruction of this function, up to limit: a superset only adds labels,
    while a missing target would be a call into the middle of the function at run time. The table's own entries all
    land in the function, so reading ends after some that do not. An entry can also be the function's end: for the
    values that never come (an unreachable default) clang has an empty block there, which says nothing about where
    the table ends."""
    image = an.module.image
    out = []
    misses = 0
    for k in range(limit if count is None else count):
        p = table + k * size
        if p + size > len(image):
            break
        t = anchor + (int.from_bytes(image[p:p + size], "little", signed=signed) << shift)
        if t == f.end:
            continue
        if not (f.start <= t < f.end) or t not in an.insns:
            misses += 1
            if count is None and misses > 4:
                break
            continue
        out.append(t)
    return out, misses


def _writes(w):
    """The general registers (bit n: xn) the instruction may write."""
    if w & 0xFFFFF01F == 0xD503201F:  # hints: pointer authentication changes x17 or x30
        return 1 << 16 | 1 << 17 | 1 << 30
    if w & 0x1FE00000 == 0x1A400000:  # ccmp, ccmn
        return 0
    m = writes(w, GP) & GP
    if w & 0x3F000000 == 0x08000000:  # exclusive, compare and swap: register pairs too
        m |= (1 << (w & 31) | 1 << (w >> 16 & 31)) * 3 & GP
    if w & 0x3B000000 == 0x19000000:  # tags, unscaled ordered: base updates too
        m |= 1 << (w >> 5 & 31) & GP
    return m


def _consts(vs):
    return tuple(vs), True, max(v & M32 for v in vs), max(vs)


def _at_most(v):
    return (), False, min(v, M32), v


def _result(a, w, st):
    """The value the instruction at a gives its destination register (rd)."""
    op, rn, rm = w >> 25 & 0xF, w >> 5 & 31, w >> 16 & 31
    sf = w >> 31
    other = TOP if sf else WORD
    if op & 0b1110 == 0b1000:  # data processing, immediate
        k = w >> 23 & 7
        immr, imms = w >> 16 & 63, w >> 10 & 63
        if k < 2:  # adr, adrp
            imm = _sx((w >> 5 & 0x7FFFF) << 2 | w >> 29 & 3, 21)
            v = (a & ~0xFFF) + (imm << 12) if sf else a + imm
            return _consts([v]) if v >= 0 else TOP
        cs, only, lo, hi = TOP if rn == 31 else st.get(rn, TOP)
        if k == 2 and w >> 29 == 0b100 and cs != ():  # add (64-bit)
            imm = (w >> 10 & 0xFFF) << (12 if w >> 22 & 1 else 0)
            if cs is None or cs[-1] > M64 - imm:
                return None, False, M32, M64
            cs = tuple(v + imm for v in cs)
            return _consts(cs) if only else (cs, False, M32, M64)
        if k == 4 and w >> 29 & 3 in (0, 3) and immr == 0 and w >> 22 & 1 == sf and (sf or imms < 32):  # and, low bits
            return _at_most(min((1 << (imms + 1)) - 1, hi if imms >= 32 else lo))
        if k == 6 and w >> 29 & 3 == 2 and imms >= immr:  # ubfm: lsr, ubfx, uxtb, uxth
            most = (1 << (imms - immr + 1)) - 1
            return _at_most(min(most, lo) if immr == 0 and imms < 32 else most)
        if w & 0xFFFFFC00 == 0x93407C00 and lo < 1 << 31:  # sxtw
            return _at_most(lo)
        return other
    if op & 0b0111 == 0b0101:  # data processing, register
        if w & 0x7FE0FFE0 == 0x2A0003E0:  # mov
            v = _consts([0]) if rm == 31 else st.get(rm, TOP)
            return v if sf else _at_most(v[2])
        return other
    if w & 0x3F000000 == 0x39000000 or w & 0x3F200000 == 0x38000000 or w & 0x3F200C00 == 0x38200800:
        if w & 0xC00000 == 0x400000:  # ldrb, ldrh, ldr w, ldr x
            return (_at_most(0xFF), _at_most(0xFFFF), WORD, TOP)[w >> 30]
        if w & 0xC00000 == 0xC00000:  # ldrsb, ldrsh into a w
            return WORD
    return TOP


def _sets_flags(w):
    op = w >> 25 & 0xF
    if op & 0b1110 == 0b1000:
        k = w >> 23 & 7
        return k in (2, 3) and w >> 29 & 1 or k == 4 and w >> 29 & 3 == 3
    if op & 0b0111 == 0b0101:
        return w >> 29 & 3 == 3 if w & 0x1F000000 == 0x0A000000 else w >> 29 & 1
    if op & 0b0111 == 0b0111:
        return w & 0x5F203C00 == 0x1E202000 or w & 0x5F200C00 == 0x1E200400
    if op & 0b1110 == 0b1010:  # bl, blr, svc, msr
        return (w >> 26 == 0x25 or w & 0xFFFFFC1F == 0xD63F0000 or
                w >> 25 == 0b1101010 and w & 0xFFFFF01F != 0xD503201F)
    return op & 0b0101 != 0b0100


def _outlined(t, words, t0):
    """What the code at t changes of x19-x29 without saving it, if it has no branch: what the compiler outlined is
    such code, and does not keep to AAPCS64."""
    m = saved = 0
    for w in words[(t - t0) >> 2:((t - t0) >> 2) + 64] if t >= t0 else ():
        if w & 0xFE4003E0 == 0xA80003E0:  # stp to the stack
            saved |= 1 << (w & 31) | 1 << (w >> 10 & 31)
        elif w & 0xFEC003E0 == 0xF80003E0:  # str
            saved |= 1 << (w & 31)
        m |= _writes(w) & KEPT_X & ~saved
        if w >> 26 & 7 == 5 and (after := _succ(t, w, {}, {})) is not None:
            return m if len(after) < 2 else 0  # b, br, ret; a conditional one
    return 0


def _step(a, w, st, words, t0, need):
    """The state after the instruction w at a, branches' targets aside. need: the registers that matter."""
    m = _writes(w)
    if w >> 26 == 0x25:  # bl
        m = CALL | (_outlined(a + _sx(w & 0x3FFFFFF, 26) * 4, words, t0) if need & KEPT_X else 0)
    elif w & 0xFFFFFC1F == 0xD63F0000 or w & 0xFF000000 == 0xD4000000:  # blr, svc
        m = CALL
    m &= need
    sets_flags = _sets_flags(w)
    if not m and not sets_flags:
        return st
    rd = w & 31
    v = _result(a, w, st) if m >> rd & 1 else TOP
    flags = st.get(FLAGS)
    if sets_flags:
        # cmp (subs) with an immediate
        flags = ((w >> 5 & 31, w >> 31, (w >> 10 & 0xFFF) << (12 if w >> 22 & 1 else 0))
                 if w & 0x7F800000 == 0x71000000 and need >> (w >> 5 & 31) & 1 else None)
    if flags and m >> flags[0] & 1:
        flags = None
    out = {r: x for r, x in st.items() if not m >> r & 1 and r != FLAGS}
    if v != TOP:
        out[rd] = v
    if flags:
        out[FLAGS] = flags
    return out


def _needed(f, words, t0, need):
    """The registers (a mask) whose values those of need come from."""
    copies = []  # (destination, source) of the instructions _result() follows
    for a in range(f.start, f.end, 4):
        w = words[(a - t0) >> 2]
        if w & 0x1C000000 == 0x10000000 and w >> 23 & 7 > 1:
            copies.append((w & 31, w >> 5 & 31))
        elif w & 0x7FE0FFE0 == 0x2A0003E0:
            copies.append((w & 31, w >> 16 & 31))
    while True:
        more = need
        for rd, src in copies:
            if more >> rd & 1:
                more |= 1 << src & GP
        if more == need:
            return need
        need = more


def _refine(st, most):
    """st where the register the flags compare is at most `most`."""
    n, sf, _ = st[FLAGS]
    cs, only, lo, hi = st.get(n, TOP)
    if sf or hi <= M32:
        hi = min(hi, most)
    return {**st, n: (cs, only, min(lo, most), hi)}


def _succ(a, w, st, jumps):
    """[(address, state)] after the branch w at a (st: after it), None when it is none that ends a block."""
    if w >> 26 == 0x05:  # b
        return [(a + _sx(w & 0x3FFFFFF, 26) * 4, st)]
    if w & 0xFF000010 == 0x54000000:
        taken, falls, cond = st, st, w & 15
        if FLAGS in st:
            imm = st[FLAGS][2]
            if cond == 8:  # hi
                falls = _refine(st, imm)
            elif cond == 9:  # ls
                taken = _refine(st, imm)
            elif cond == 2 and imm:  # hs
                falls = _refine(st, imm - 1)
            elif cond == 3 and imm:  # lo
                taken = _refine(st, imm - 1)
        return [(a + _sx(w >> 5 & 0x7FFFF, 19) * 4, taken), (a + 4, falls)]
    if w >> 25 & 0x3F == 0x1A:  # cbz, cbnz
        return [(a + _sx(w >> 5 & 0x7FFFF, 19) * 4, st), (a + 4, st)]
    if w >> 25 & 0x3F == 0x1B:  # tbz, tbnz
        return [(a + _sx(w >> 5 & 0x3FFF, 14) * 4, st), (a + 4, st)]
    if w >> 25 == 0x6B and w & 0xFFFFFC1F != 0xD63F0000:  # br, ret
        return [(t, st) for t in jumps.get(a, ())]
    return None


def _join(x, y):
    out = {}
    if FLAGS in x and x[FLAGS] == y.get(FLAGS):
        out[FLAGS] = x[FLAGS]
    for r in (x.keys() | y.keys()) - {FLAGS}:
        v, o = x.get(r, TOP), y.get(r, TOP)
        cs = None if v[0] is None or o[0] is None else tuple(sorted({*v[0], *o[0]}))
        if cs and len(cs) > MAX_CONSTS:
            cs = None
        v = (cs, v[1] and o[1] and cs is not None, max(v[2], o[2]), max(v[3], o[3]))
        if v != TOP:
            out[r] = v
    return out


class Table:
    """A compressed jump table's br: where the run of its instructions starts, where its entry is loaded, and how."""

    def __init__(self, start, load, anchor, w):
        self.start, self.load, self.anchor = start, load, anchor
        self.size = 1 if w >> 30 == 0 else 2
        self.base, self.index, self.ext = w >> 5 & 31, w >> 16 & 31, w >> 13 & 7

    def window(self, an, f):
        """Every target the table can have in f: what its entries can give."""
        end = min(f.end, self.anchor + 4 * 256 ** self.size)
        return [t for t in range(max(self.anchor, f.start), end, 4) if t in an.insns]


def _table(br, f, words, t0, joins):
    """The Table of the br, None when it is not one: the instructions that make it, with nothing in between that
    branches or is branched to (joins)."""
    def before(a, reg):
        for p in range(a - 4, max(a - 128, f.start) - 4, -4):
            if p + 4 in joins:
                return None
            w = words[(p - t0) >> 2]
            if _writes(w) >> reg & 1:
                return p
            if w >> 26 & 7 == 5:
                return None
        return None

    add = before(br, words[(br - t0) >> 2] >> 5 & 31)
    if add is None:
        return None
    w = words[(add - t0) >> 2]
    if w & 0xFFE0FC00 != 0x8B000800:  # add x, x, x, lsl #2
        return None
    adr, load = before(add, w >> 5 & 31), before(add, w >> 16 & 31)
    if adr is None or load is None:
        return None
    w, ld = words[(adr - t0) >> 2], words[(load - t0) >> 2]
    # adr; ldrb or ldrh with a (scaled) register offset, and not from SP
    if w & 0x9F000000 != 0x10000000 or ld & 0x3E0 == 0x3E0 or (
            ld & 0xFFE00C00 != 0x38600800 and ld & 0xFFE01C00 != 0x78601800):
        return None
    start = min(adr, load)
    made = before(load, ld >> 5 & 31)  # the table's address, when it is made in the same run
    if made is not None and words[(made - t0) >> 2] & 0xFFC00000 == 0x91000000:  # an adrp's add
        made = before(made, words[(made - t0) >> 2] >> 5 & 31)
    if made is not None and words[(made - t0) >> 2] & 0x1F000000 == 0x10000000:  # adr, adrp
        start = min(start, made)
    return Table(start, load, adr + _sx((w >> 5 & 0x7FFFF) << 2 | w >> 29 & 3, 21), ld)


def _flow(f, roots, words, t0, jumps, joins, loads, need):
    """{load: the state that reaches it}, over the paths from roots. joins: where blocks start."""
    joins = joins.union(roots, *jumps.values())
    seen = {r: {} for r in roots}
    out = {}
    work = set(roots)
    while work:
        a = min(work)
        work.remove(a)
        st = seen[a]
        while f.start <= a < f.end:
            w = words[(a - t0) >> 2]
            if w >> 16 == 0 or w & 0xFFE0001F == 0xD4200000:  # udf, brk
                break
            if a in loads:
                out[a] = st
            st = _step(a, w, st, words, t0, need)
            after = _succ(a, w, st, jumps)
            if after is None:
                a += 4
                if a not in joins:
                    continue
                after = [(a, st)]
            for t, s in after:
                if f.start <= t < f.end:
                    old = seen.get(t)
                    new = s if old is None else _join(old, s)
                    if new != old:
                        seen[t] = new
                        work.add(t)
            break
    return out


def _constant(an, a):
    """Whether what is at a cannot change: in the read-only data or the code."""
    return any(start <= a < start + size for start, size in (an.module.ro, an.module.text))


def looks_like_one(br, start, words, t0):
    """Whether the code before the br (of the function from start) adds its address up from a register and something
    loaded with a register offset, as jump tables do."""
    reg, add = words[(br - t0) >> 2] >> 5 & 31, False
    for a in range(br - 4, max(br - 64, start) - 4, -4):
        w = words[(a - t0) >> 2]
        if w >> 26 & 7 == 5:
            return False
        if add:
            if w & 0x3F200C00 == 0x38200800 and w & 0xC00000 and w >> 30 < 3:
                return True
        elif _writes(w) >> reg & 1:
            if w & 0xFFC00000 != 0x8B000000:  # add (64-bit, two registers)
                return False
            add = True
    return False


def resolve(an, f, brs, roots, words, t0):
    """What the tables of f's brs can give, with the targets found so far (an.jump_tables, an.jump_windows) and the
    other entries in f (roots): ({br: targets}, {br: window}, {br: how many targets it can have} of the tables whose
    address is not known and that can have too many for a window)."""
    found, windows, wide = {}, {}, {}
    roots = roots | {f.start}
    branches = {a for a in range(f.start, f.end, 4) if words[(a - t0) >> 2] >> 26 & 7 == 5}
    joins = roots.union(*({s[0][0]} for a in branches if (s := _succ(a, words[(a - t0) >> 2], {}, {}))))
    tables = {br: t for br in brs if (t := _table(br, f, words, t0, joins))}
    if not tables:
        return found, windows, wide
    inside = {a for a in range(f.start + 4, f.end, 4)  # an adrp's add
              if (w := words[(a - t0) >> 2]) & 0xFFC00000 == 0x91000000 and w & 31 == w >> 5 & 31 and
              words[(a - 4 - t0) >> 2] & 0x9F00001F == 0x90000000 | w & 31}
    for br, t in tables.items():
        inside.update(range(t.start + 4, br + 4, 4))
    inside -= joins
    joins |= {a + 4 for a in branches}
    jumps = {br: {t for t in an.br_targets(f, br) if t not in inside} for br in brs}
    loads = {t.load for t in tables.values()}
    need = _needed(f, words, t0, sum({1 << r for t in tables.values() for r in (t.base, t.index)}) & GP)
    while True:
        states = _flow(f, roots, words, t0, jumps, joins, loads, need)
        grown = False
        for br, t in tables.items():
            st = states.get(t.load)
            if st is None:  # nothing gets here
                continue
            bases, only = st.get(t.base, TOP)[:2]
            lo, hi = (0, 0) if t.index == 31 else st.get(t.index, TOP)[2:]
            most = {2: lo, 3: hi, 6: lo if lo < 1 << 31 else M64, 7: hi}.get(t.ext, M64)  # uxtw, lsl, sxtw, sxtx
            limit = most + 1 if most < MAX_PROVEN else MAX_ENTRIES
            got = set()
            for base in bases or ():
                read = read_entries(an, f, base, t.anchor, t.size, False, 2, limit=limit)[0] if _constant(an, base) else ()
                only = only and len(read) > 0
                got.update(read)
            if got:
                found.setdefault(br, set()).update(got)
            if not only:
                window = t.window(an, f)
                if len(window) > MAX_WINDOW:
                    wide[br] = len(window)
                else:
                    windows[br] = set(window)
                    got.update(window)
            if not got - inside <= jumps[br]:
                jumps[br] |= got - inside
                grown = True
        if not grown:
            return found, windows, wide
