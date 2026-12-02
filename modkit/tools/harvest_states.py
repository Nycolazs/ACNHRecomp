"""ACNH's state machines, from main itself: python modkit/tools/harvest_states.py <exefs/main>

A function makes a StateMachine: StateMachine::initialize(machine, count, ...), then for each state setName(machine, index,
name) and the member functions of its three delegates (enter(), update(), exit(next state)), written into machine->states.
Those functions are run here, with made-up memory, as far as they go.

machines(m): the function -> (the vtable it leaves in its object, [(machine's address, {index: (name, object,
[(pointer, adjustment) of each function])})]). An address in what the function gets is THIS or ARGUMENT + offset; pointers to members are Itanium's for AArch64: an odd
adjustment makes the pointer an offset in the vtable."""
import bisect
import collections
import os
import struct
import sys

import capstone

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, ROOT)
from recomp import ehframe, nso  # noqa: E402

INITIALIZE, SET_NAME = 0x3dbac90, 0x3dbaf40
STATE_SIZE = 0x40  # { delegate's vtable, object, then a member function each: enter, update, exit }
THIS, ARGUMENT, STACK, STATES, HEAP = 1 << 40, 2 << 40, 3 << 40, 4 << 40, 5 << 40
LIMIT = 20000
MASK = (1 << 64) - 1

CS = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
CS.detail = True
A = capstone.arm64


class Stop(Exception):
    pass


class Run:
    def __init__(self, main, start):
        self.main, self.start, self.end = main, start, start + 0x20000
        self.regs = collections.defaultdict(int)
        self.regs[0], self.regs[1], self.regs[31] = THIS, ARGUMENT, STACK + 0x100000
        self.memory = {}
        self.flags = (0, 0, 64)
        self.machines = {}  # states' address -> [machine, count, {index: name}]
        self.heap = HEAP
        self.constructors, self.factories = {}, {}  # an object's address -> the first function that got it, what returned it

    def reg(self, r):
        name = CS.reg_name(r)
        return None if name in ("xzr", "wzr") else 31 if name in ("sp", "wsp") else {"fp": 29, "lr": 30}.get(name) or int(name[1:])

    def get(self, op):
        if op.type == A.ARM64_OP_IMM:
            value = op.imm & MASK
        else:
            name = CS.reg_name(op.reg)
            if name[0] not in "xwfls":
                return 0
            index = self.reg(op.reg)
            value = 0 if index is None else self.regs[index] & MASK
            if name[0] == "w":
                value &= 0xffffffff
        shift = op.shift.value
        if op.shift.type == A.ARM64_SFT_LSL:
            value = value << shift & MASK
        elif op.shift.type in (A.ARM64_SFT_LSR, A.ARM64_SFT_ASR):
            value >>= shift
        if op.ext in (A.ARM64_EXT_SXTW,) and value >> 31 & 1:
            value |= ~0xffffffff & MASK
        return value

    def set(self, op, value):
        index = self.reg(op.reg) if CS.reg_name(op.reg)[0] in "xwfls" else None
        if index is not None:
            self.regs[index] = value & (0xffffffff if CS.reg_name(op.reg)[0] == "w" else MASK)

    def load(self, at, size):
        if at < 1 << 40 and at not in self.memory:
            if at in self.main.slots:
                return self.main.slots[at]
            return int.from_bytes(self.main.image[at:at + size], "little")
        return sum(self.memory.get(at + i, 0) << 8 * i for i in range(size))

    def store(self, at, value, size):
        for i in range(size):
            self.memory[at + i] = value >> 8 * i & 0xff

    def address(self, op, after):
        mem = op.mem
        base = self.reg(mem.base)
        at = self.regs[base] + mem.disp
        if mem.index:
            index = self.regs[self.reg(mem.index)]
            at += (index & 0xffffffff if op.ext == A.ARM64_EXT_UXTW else index) << op.shift.value
        return at & MASK, base

    def condition(self, cc):
        a, b, bits = self.flags
        half = 1 << bits - 1
        sa, sb = a - (a >> bits - 1 << bits), b - (b >> bits - 1 << bits)
        return {A.ARM64_CC_EQ: a == b, A.ARM64_CC_NE: a != b, A.ARM64_CC_HS: a >= b, A.ARM64_CC_LO: a < b, A.ARM64_CC_HI: a > b,
                A.ARM64_CC_LS: a <= b, A.ARM64_CC_GE: sa >= sb, A.ARM64_CC_LT: sa < sb, A.ARM64_CC_GT: sa > sb,
                A.ARM64_CC_LE: sa <= sb, A.ARM64_CC_MI: (a - b) & half != 0, A.ARM64_CC_PL: (a - b) & half == 0}.get(cc, False)

    def call(self, target):
        machine = self.regs[0]
        if target in (INITIALIZE, SET_NAME):
            states = self.load(machine + 0x30, 8)
            if target == INITIALIZE or states not in self.machines:  # else it was initialized elsewhere
                states = STATES + len(self.machines) * 0x100000
                count = self.regs[1] & 0xffffffff if target == INITIALIZE else None
                self.machines[states] = (machine, count, {})
                self.store(machine + 0x28, count or 0xffff, 4)
                self.store(machine + 0x30, states, 8)
            if target == SET_NAME:
                text = self.load(self.regs[2] + 8, 8)
                end = self.main.image.find(bytes(1), text)
                self.machines[states][2][self.regs[1] & 0xffffffff] = self.main.image[text:end].decode("ascii", "replace")
            return
        if target in self.main.makers and machine == THIS:  # a base's states come first
            outer = self.start, self.end
            self.start, self.end = target, target + 0x20000
            self.execute()
            self.start, self.end = outer
            return
        if machine >= HEAP:
            self.constructors.setdefault(machine, target)
        for r in range(1, 18):  # what a call leaves
            self.regs[r] = 0
        self.heap += 0x10000
        self.regs[0] = self.heap
        self.factories[self.heap] = target

    def step(self, i):
        """The next instruction's address."""
        op, name, size = i.operands, i.mnemonic, 4
        following = i.address + 4
        if name in ("adrp", "adr"):
            self.set(op[0], op[1].imm)
        elif name in ("mov", "movz", "orr") and len(op) == 2:
            self.set(op[0], self.get(op[1]))
        elif name == "movk":
            shift = op[1].shift.value
            self.set(op[0], self.get(op[0]) & ~(0xffff << shift) | op[1].imm << shift)
        elif name == "movn":
            self.set(op[0], ~self.get(op[1]))
        elif name in ("add", "sub", "orr", "and", "eor", "lsl", "mul") and len(op) == 3 and op[0].type == A.ARM64_OP_REG:
            a, b = self.get(op[1]), self.get(op[2])
            self.set(op[0], a + b if name == "add" else a - b if name == "sub" else a | b if name == "orr" else a & b if name == "and"
                     else a ^ b if name == "eor" else a * b if name == "mul" else a << b)
        elif name in ("cmp", "subs", "adds", "ands", "tst"):
            wide = 32 if CS.reg_name(op[0].reg)[0] == "w" else 64
            a, b = (self.get(op[-2]), self.get(op[-1]))
            if name in ("ands", "tst"):
                a, b = a & b, 0
            elif name == "adds":
                b = -b & MASK
            self.flags = (a & (1 << wide) - 1, b & (1 << wide) - 1, wide)
            if name in ("subs", "adds"):
                self.set(op[0], a - b)
        elif name in ("cset", "csetm"):
            self.set(op[0], int(self.condition(i.cc)) * (MASK if name == "csetm" else 1))
        elif name in ("csel", "csinc"):
            yes = self.condition(i.cc)
            self.set(op[0], self.get(op[1]) if yes else self.get(op[2]) + (name == "csinc"))
        elif name == "cinc":
            self.set(op[0], self.get(op[1]) + self.condition(i.cc))
        elif name in ("ldr", "ldur", "ldrb", "ldrh", "ldrsw", "ldp", "ldpsw", "ldarb", "ldar", "ldurb") or name in (
                "str", "stur", "strb", "strh", "stp", "sturb", "stlr"):
            mem = next(o for o in op if o.type == A.ARM64_OP_MEM)
            regs = [o for o in op[:op.index(mem)] if o.type == A.ARM64_OP_REG]
            after = op[-1].imm if op[-1].type == A.ARM64_OP_IMM else 0
            at, base = self.address(mem, after)
            for k, r in enumerate(regs):  # a vector is only ever zeros here
                first = CS.reg_name(r.reg)[0]
                size = 1 if name.endswith("b") else 2 if name.endswith("h") else 4 if name.endswith("sw") else {
                    "x": 8, "w": 4, "q": 16, "d": 8, "s": 4, "f": 8, "l": 8}.get(first, 8)
                if first in "wx" and name[:2] == "st" or CS.reg_name(r.reg) in ("fp", "lr", "xzr", "wzr") and name[:2] == "st":
                    self.store(at + k * size, self.get(r), size)
                elif name[:2] == "st":
                    self.store(at + k * size, 0, size)
                else:
                    self.set(r, self.load(at + k * size, size))
            if i.writeback:
                self.regs[base] = at + after if after else at
        elif name == "bl":
            self.call(op[0].imm)
        elif name == "blr":
            self.call(0)
        elif name == "b" and i.cc in (A.ARM64_CC_INVALID, A.ARM64_CC_AL):
            if not self.start <= op[0].imm < self.end:
                self.call(op[0].imm)
                raise Stop
            return op[0].imm
        elif name.startswith("b."):
            return op[0].imm if self.condition(i.cc) else following
        elif name in ("cbz", "cbnz"):
            return op[1].imm if (self.get(op[0]) == 0) == (name == "cbz") else following
        elif name in ("tbz", "tbnz"):
            bit = self.get(op[0]) >> op[1].imm & 1
            return op[2].imm if (bit == 0) == (name == "tbz") else following
        elif name in ("ret", "br", "brk", "udf"):
            raise Stop
        elif op and op[0].type == A.ARM64_OP_REG:
            self.set(op[0], 0)
        return following

    def vtable(self, at, depth=3):
        """Of what it made there."""
        found = self.load(at, 8)
        for target, own in (self.constructors.get(at), True), (self.factories.get(at), False):
            if not found and target and target not in (INITIALIZE, SET_NAME) and depth:
                made = Run(self.main, target)
                made.run()
                returned = THIS if own else made.regs[0]
                found = made.vtable(returned, depth - 1) if returned >= HEAP or own else 0
        return found

    def fields(self):
        """offset -> vtable, of the objects it made and stored in its own."""
        out = {}
        for at in sorted(self.memory):
            if THIS <= at < ARGUMENT and at % 8 == 0 and self.load(at, 8) >= HEAP:
                out[at - THIS] = self.vtable(self.load(at, 8))
        return out

    def execute(self):
        at = self.start
        try:
            for _ in range(LIMIT):
                i = self.main.decode(at)
                if not i:
                    break
                at = self.step(i)
        except Stop:
            pass

    def run(self):
        """[(machine, rows)], as machines()."""
        self.execute()
        out = []
        for states, (machine, count, names) in self.machines.items():
            rows = {}
            for k in sorted(names):
                at = states + k * STATE_SIZE
                functions = [(self.load(at + o, 8), self.load(at + o + 8, 8)) for o in (0x10, 0x20, 0x30)]
                rows[k] = (names[k], self.load(at + 8, 8), functions)
            out.append((machine, rows))
        return out


class Main:
    def __init__(self, module):
        self.image, self.code = bytes(module.image), {}
        self.slots = {r.offset: r.addend for r in module.relocs if r.type == 1027}
        self.starts = sorted(f.start for f in ehframe.parse(module))
        targets = {t // 4 for t in (INITIALIZE, SET_NAME)}
        words = memoryview(self.image)[:module.ro[0] // 4 * 4].cast("I")
        # bl
        calls = [k * 4 for k, word in enumerate(words) if word >> 26 == 0x25
                 and k + (word & 0x3ffffff) - (word >> 25 & 1) * 0x4000000 in targets]
        self.makers = {self.starts[bisect.bisect_right(self.starts, call) - 1] for call in calls}

    def decode(self, at):
        if at not in self.code:
            self.code[at] = next(CS.disasm(self.image[at:at + 4], at), None)
        return self.code[at]


def machines(main):
    out = {}
    for start in sorted(main.makers):
        run = Run(main, start)
        made = run.run()
        out[start] = (run.load(THIS, 8), made)
    return out


def pages(main, create):
    """offset -> vtable: the pages a sequence's create function makes and keeps."""
    run = Run(main, create)
    run.run()
    return run.fields()


if __name__ == "__main__":
    module = nso.load(sys.argv[1], "main")
    for start, (_, made) in machines(Main(module)).items():
        for machine, rows in made:
            print(f"{start:x}", f"{machine:x}", " ".join(
                f"{k}:{name}:{obj:x}:{','.join(f'{p:x}+{a:x}' for p, a in functions)}"
                for k, (name, obj, functions) in rows.items()), sep="\t")
