"""ACNH's UI classes, from main itself: python modkit/tools/harvest_classes.py <exefs/main> <NookKit clone> > classes.tsv

A class with sead's type info has a vtable that starts with checkDerivedRuntimeTypeInfo and getRuntimeTypeInfo.
checkDerived compares with the type info of the class and of its bases in order, inlined, and goes on to the next
base's: the class's line of ancestors. Pages and controls have getClassInfo in the fifth slot, which returns the class's
name. Every page of NookKit's data/pages-3.0.3.tsv has to come out with its name and vtable.

Actors and what they are made of have them after two that return the class's name and size.

Columns: name, the nearest base with a name, vtable, getRuntimeTypeInfo (offsets in main)."""
import os
import sys

import capstone

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, ROOT)
from recomp import nso  # noqa: E402

R_RELATIVE = 1027
CS = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
CS.detail = True


def main():
    m = nso.load(sys.argv[1], "main")
    slots = {r.offset: r.addend for r in m.relocs if r.type == R_RELATIVE}
    image = bytes(m.image)
    A = capstone.arm64

    def walk(start, limit):
        """(what the registers hold as an address, instruction) over the straight code from start."""
        regs = {}
        for i in CS.disasm(image[start:start + limit * 4], start):
            op = i.operands
            yield regs, i
            if i.mnemonic == "adrp":
                regs[op[0].reg] = op[1].imm
            elif i.mnemonic == "add" and len(op) == 3 and op[2].type == A.ARM64_OP_IMM and op[1].reg in regs:
                regs[op[0].reg] = regs[op[1].reg] + op[2].imm
            elif i.mnemonic == "ldr" and op[1].type == A.ARM64_OP_MEM and op[1].mem.base in regs and not op[1].mem.index:
                regs[op[0].reg] = slots.get(regs[op[1].mem.base] + op[1].mem.disp, 0)
            elif op and op[0].type == A.ARM64_OP_REG:
                regs.pop(op[0].reg, None)

    def returned(start):
        """The address a function returns, when it only returns one (made the first time)."""
        for regs, i in walk(start, 16):
            if i.mnemonic == "ret":
                return regs.get(A.ARM64_REG_X0)
            if i.mnemonic in ("bl", "b", "blr", "br"):
                return None

    def ancestors(start, arg):
        """The type infos a checkDerivedRuntimeTypeInfo compares its argument with, and the static one it goes on to."""
        out, frameless = [], False
        for regs, i in walk(start, 120):
            op = i.operands
            if i.mnemonic == "cmp" and op[1].type == A.ARM64_OP_REG and arg in (op[0].reg, op[1].reg):
                out.append(regs.get(op[1].reg if op[0].reg == arg else op[0].reg))
            elif i.mnemonic == "b" and (frameless or not start <= op[0].imm < start + 480):
                return out, op[0].imm
            elif i.mnemonic == "ret":
                break
            frameless = i.mnemonic == "add" and op[0].reg == A.ARM64_REG_SP
        return out, None

    def class_name(start):
        """The text of the SafeString a getClassInfo returns: what its first run stores there."""
        string = returned(start)
        for regs, i in walk(start, 48) if string else ():
            if i.mnemonic == "stp" and regs.get(i.operands[2].mem.base) == string:
                a = regs.get(i.operands[1].reg, 0)
                text = image[a:image.find(bytes(1), a)] if a else b""
                return text.decode() if text.isascii() and text.decode().isidentifier() else None
        return None

    def constant(start):
        """The number a function returns."""
        value = 0
        for i in CS.disasm(image[start:start + 12], start):
            if i.mnemonic in ("mov", "movk") and i.operands[0].reg == A.ARM64_REG_W0 and i.operands[1].type == A.ARM64_OP_IMM:
                value |= i.operands[1].imm << i.operands[1].shift.value
            else:
                return value if i.mnemonic == "ret" else None
        return None

    def actor(check):
        """(name, size) of a class that has them, before what is at `check`."""
        functions = slots.get(check - 0x10), slots.get(check - 8)
        if all(f and m.in_text(f) for f in functions):
            text, size = returned(functions[0]), constant(functions[1])
            name = image[text:image.find(bytes(1), text)] if text and size else b""
            if name.isascii() and name.decode().isidentifier():
                return name.decode(), size
        return None, None

    infos = {}  # type info -> (vtable, getRuntimeTypeInfo, name, ancestors, the size of an actor)
    memo = {}
    for vt in sorted(slots):
        check, get = slots[vt], slots.get(vt + 8)
        if get is None or not m.in_text(check) or not m.in_text(get):
            continue
        if get not in memo:
            memo[get] = returned(get)
        info = memo[get]
        if info is None or info in infos:
            continue
        chain, more = ancestors(check, A.ARM64_REG_X1)
        if not chain and more:  # it is the static one that compares
            chain, more = ancestors(more, A.ARM64_REG_X0)
        if not chain or chain[0] != info:
            continue
        while more:
            base, more = ancestors(more, A.ARM64_REG_X0)
            chain += base
        get_class_info = slots.get(vt + 0x20)
        name, size = class_name(get_class_info) if get_class_info and m.in_text(get_class_info) else None, None
        if not name:
            name, size = actor(vt)
        start = vt
        while size and slots.get(start - 8) and m.in_text(slots[start - 8]):
            start -= 8
        infos[info] = (start, get, name, chain, size)
    return infos, returned, m


if __name__ == "__main__":
    infos, _, _ = main()
    pages = [l.split() for l in open(sys.argv[2] + "/data/pages-3.0.3.tsv") if l[0] != "#"]
    got = {(v[2], v[0]) for v in infos.values()}
    missing = [p[0] for p in pages if (p[0], int(p[2], 16) - 0x7100000000) not in got]
    if missing:
        raise SystemExit(f"pages not found: {missing}")
    for vt, get, name, chain, _ in sorted((v for v in infos.values() if v[2] and not v[4]), key=lambda v: (v[2], v[0])):
        base = next((infos[a][2] for a in chain[1:] if a in infos and infos[a][2]), "")
        print(f"{name}	{base}	{vt:#x}	{get:#x}")
