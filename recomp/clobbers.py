"""Which callee-saved registers each function may leave changed for the code after a call to it.

AAPCS64 has a function keep x19-x29, SP and the low halves of v8-v15. Most do; outlined code (shared prologues and
epilogues), context switches and the pieces a function is cut into by shared tails do not. regcache reloads a kept
register after a call only when the callee may have changed it, so this decides it per function, on the code itself:
a register is kept on a path when it is not written there, or when its value from the entry was stored in the frame
and the last thing written to it is a load of that same slot. Anything not understood counts as a change.
Indirect calls are taken to follow the ABI, and so is a frame's memory (nobody else writes the saved slots).

A set is a mask: bit n for xn (31: SP), bit 32 + n for vn.
"""
from array import array

KEPT_X = 0x3FF80000  # x19-x29
SP = 1 << 31
FP = 1 << 29
KEPT_V = 0xFF << 40  # v8-v15
KEPT = KEPT_X | SP | KEPT_V


def _sx(v, bits):
    return v - (1 << bits) if v >> (bits - 1) & 1 else v


def _reg(n, v, gp=KEPT_X):
    """The bit of a load's target register, 0 when it is none of KEPT (31 is XZR)."""
    return 1 << (32 + n) & KEPT_V if v else 1 << n & gp


def writes(w, gp=KEPT_X):
    """The registers of KEPT the instruction may write, base register updates included. gp: the general registers
    meant instead of x19-x29 (jumptables.py: all)."""
    op = w >> 25 & 0xF
    rd, rn = w & 31, w >> 5 & 31
    if op & 0b1110 == 0b1000:  # data processing, immediate
        if rd != 31:
            return 1 << rd & gp
        k = w >> 23 & 7  # add/sub and logical write SP, except their flag-setting forms
        if k in (2, 3):
            return 0 if w >> 29 & 1 else SP
        return SP if k == 4 and w >> 29 & 3 != 3 else 0
    if op & 0b1110 == 0b1010:  # branches, exceptions, system: only MRS and SYSL write a register
        return 1 << rd & gp if w & 0xFFE00000 == 0xD5200000 else 0
    if op & 0b0101 == 0b0100:  # loads and stores
        k, v, load = w >> 27 & 7, w >> 26 & 1, w >> 22 & 1
        rt2 = w >> 10 & 31
        base = 1 << rn & (gp | SP)
        if k == 5:  # pairs
            return (_reg(rd, v, gp) | _reg(rt2, v, gp) if load else 0) | (base if w >> 23 & 1 else 0)
        if k == 7:  # single register
            m = _reg(rd, v, gp) if load or (w >> 23 & 1 and not v) else 0
            if not w >> 24 & 1:
                if not w >> 21 & 1:
                    return m | (base if w >> 10 & 1 else 0)  # post- and pre-index
                if w >> 10 & 3 != 2:  # atomics, authenticated loads
                    return _reg(rd, v, gp) | base
            return m
        if k == 3:  # literal
            return _reg(rd, v, gp)
        if v:  # structures: up to four registers
            m = 0
            for j in range(4 if load else 0):
                m |= _reg((rd + j) % 32, 1, gp)
            return m | (base if w >> 23 & 1 else 0)
        # exclusive, ordered, compare and swap, tags: whatever their fields name
        return _reg(rd, 0, gp) | _reg(rt2, 0, gp) | _reg(w >> 16 & 31, 0, gp) | (0 if k == 1 else base)
    if op & 0b0111 == 0b0101:  # data processing, register
        if rd != 31:
            return 1 << rd & gp
        return SP if w & 0x3FE00000 == 0x0B200000 else 0  # add/sub, extended register
    if op & 0b0111 == 0b0111:  # SIMD and floating point
        if w & 0x5F203C00 == 0x1E202000 or w & 0x5F200C00 == 0x1E200400:
            return 0  # fcmp, fccmp
        # conversions to and moves of a general register
        if w & 0x5F20FC00 == 0x1E200000 or w & 0x5F200000 == 0x1E000000:
            return _reg(rd, w >> 16 & 7 in (2, 3, 7), gp)
        if w & 0xBFE08400 == 0x0E000400:  # copies: smov and umov
            return _reg(rd, w >> 11 & 15 not in (5, 7), gp)
        return _reg(rd, 1, gp)
    return KEPT | gp  # SVE and unallocated: nothing the Switch runs


def _frame_access(w):
    """(registers, size, offset, mode) of a plain load or store pair / single; mode 1 post-, 2 no, 3 pre-index."""
    v = w >> 26 & 1
    if w >> 27 & 7 == 5:
        opc = w >> 30
        if opc == 3 or (opc == 1 and not v):
            return None
        size = 4 << opc if v else 8 if opc == 2 else 4
        return (w & 31, w >> 10 & 31), size, _sx(w >> 15 & 0x7F, 7) * size, (w >> 23 & 3) or 2
    opc = w >> 22 & 3
    if not v and opc > 1:
        return None
    size = 1 << (w >> 30 | (opc >> 1 << 2 if v else 0))
    if w >> 24 & 1:
        return (w & 31,), size, (w >> 10 & 0xFFF) * size, 2
    if w >> 21 & 1:
        return None
    return (w & 31,), size, _sx(w >> 12 & 0x1FF, 9), (2, 1, 2, 3)[w >> 10 & 3]


def _flow(an, f, words, t0, clob):
    """(mask f may leave changed, the functions it calls or branches to)."""
    start, end = f.start, f.end
    out, refs, seen = 0, set(), {}
    # sp, fp: SP and x29 relative to the SP at the entry (None: unknown); ch: changed registers; saved: the frame
    # slots (offset, size) that hold a register's value from the entry
    work = [(start, 0, None, 0, {})]
    while work:
        a, sp, fp, ch, saved = work.pop()
        join = True
        while True:
            if not start <= a < end:
                # Runs on into what follows. Past a call at the end of an FDE, that call does not return.
                w = words[(a - 4 - t0) >> 2]
                if not (f.fde and (w >> 26 == 0x25 or w & 0xFFFFFC1F == 0xD63F0000)):
                    refs.add(a)
                    out |= ch | clob.get(a, 0) | (SP if sp != 0 else 0)
                break
            if join:  # a block's start: merge with what reached it before
                prev = seen.get(a)
                if prev is not None:
                    psp, pfp, pch, psaved = prev
                    sp = sp if sp == psp else None
                    fp = fp if fp == pfp else None
                    ch |= pch
                    saved = {q: r for q, r in saved.items() if psaved.get(q) == r}
                    if (sp, fp, ch, saved) == prev:
                        break
                seen[a] = (sp, fp, ch, saved)
                join = False
            elif a in seen:
                join = True
                continue
            w = words[(a - t0) >> 2]
            if w >> 26 & 7 == 5:  # branches, exceptions, system
                targets, falls = (), True
                if w >> 26 == 0x25:  # bl
                    t = a + _sx(w & 0x3FFFFFF, 26) * 4
                    refs.add(t)
                    c = clob.get(t, 0)
                    ch |= c & ~SP
                    sp = None if c & SP else sp
                    fp = None if c & FP else fp
                elif w >> 26 == 0x05:  # b
                    targets, falls = (a + _sx(w & 0x3FFFFFF, 26) * 4,), False
                elif w & 0xFF000010 == 0x54000000 or w >> 25 & 0x3F == 0x1A:  # b.cond, cbz, cbnz
                    targets = (a + _sx(w >> 5 & 0x7FFFF, 19) * 4,)
                elif w >> 25 & 0x3F == 0x1B:  # tbz, tbnz
                    targets = (a + _sx(w >> 5 & 0x3FFF, 14) * 4,)
                elif w >> 25 == 0x6B:
                    if w & 0xFFFFFC1F != 0xD63F0000:  # not blr: br, ret
                        falls = False
                        targets = an.br_targets(f, a) if w & 0xFFFFFC1F == 0xD61F0000 else ()
                        if not targets or a in an.jump_notes:  # it may leave f
                            out |= ch | (SP if sp != 0 else 0)
                elif w & 0xFFE0001F == 0xD4200000:  # brk
                    falls = False
                else:
                    ch |= writes(w)
                for t in targets:
                    if start <= t < end:
                        work.append((t, sp, fp, ch, saved))
                    else:
                        refs.add(t)
                        out |= ch | clob.get(t, 0) | (SP if sp != 0 else 0)
                if not falls:
                    break
                a += 4
                # a conditional branch ends the block; what follows is only a join if something else reaches it
                continue
            if w >> 16 == 0:  # udf
                break
            k, rn = w >> 27 & 7, w >> 5 & 31
            if w >> 25 & 0b0101 == 0b0100 and k in (5, 7) and rn in (29, 31):
                acc = _frame_access(w)
                m = writes(w)
                if acc is None:
                    ch |= m & ~SP
                    sp = None if m & SP else sp
                    fp = None if m & FP else fp
                    a += 4
                    continue
                regs, size, imm, mode = acc
                v, load = w >> 26 & 1, w >> 22 & 1
                if not v and k == 7:
                    load = w >> 22 & 3
                base = sp if rn == 31 else fp
                at = None if base is None else base if mode == 1 else base + imm
                for j, r in enumerate(regs):
                    bit = _reg(r, v)
                    if load:
                        if bit and size >= 8 and at is not None and saved.get((at + j * size, size)) == bit:
                            ch &= ~bit
                        else:
                            ch |= bit
                        if bit == FP:
                            fp = None
                    elif at is not None:
                        lo, hi = at + j * size, at + (j + 1) * size
                        if bit and size >= 8 and not ch & bit:
                            if saved.get((lo, size)) != bit:
                                saved = {q: s for q, s in saved.items() if q[0] >= hi or lo >= q[0] + q[1]}
                                saved[(lo, size)] = bit
                        elif any(q[0] < hi and lo < q[0] + q[1] for q in saved):
                            saved = {q: s for q, s in saved.items() if q[0] >= hi or lo >= q[0] + q[1]}
                if mode != 2:
                    new = None if base is None else base + imm
                    if rn == 31:
                        sp = new
                    else:
                        fp = new
                        ch |= FP
                a += 4
                continue
            m = writes(w)
            if m:
                imm = (w >> 10 & 0xFFF) << (12 if w >> 22 & 1 else 0)
                imm = -imm if w >> 30 & 1 else imm
                # add / sub (immediate, 64-bit) from SP or x29
                src = (sp if rn == 31 else fp) if w & 0xBF000000 == 0x91000000 and rn in (29, 31) else None
                if m & SP:
                    sp = None if src is None else src + imm
                if m & FP:
                    fp = None if src is None else src + imm
                ch |= m & ~SP
            a += 4
    return out & KEPT, refs


def analyze(an, extra=None):
    """{function start: mask} of the functions that may leave a kept register changed (the others are not in it).
    extra: masks to add to the calls' (the other body of a --variant function)."""
    t0, tn = an.module.text
    words = array("I", bytes(an.module.image[t0:t0 + (tn & ~3)]))
    own, clob, callers = {}, dict(extra or {}), {}
    by_start = {f.start: f for f in an.functions if f.start not in an.plt}
    todo = sorted(by_start)
    while todo:
        again = set()
        for s in todo:
            m, refs = _flow(an, by_start[s], words, t0, clob)
            for t in refs:
                callers.setdefault(t, set()).add(s)
            if m & ~clob.get(s, 0):
                clob[s] = clob.get(s, 0) | m
                again |= callers.get(s, set())
            if m:
                own[s] = own.get(s, 0) | m
        todo = sorted(t for t in again if t in by_start)  # they were visited before this result was known
    return own
