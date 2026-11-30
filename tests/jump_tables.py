"""The Python recompiler's jump tables on the modules of jump_tables.txt (recomp_test checks the C++ one's).

Usage: python -m tests.jump_tables
"""
import os
import sys

from recomp import analysis, clobbers, nso


def modules(path):
    mods = []
    for line in open(path):
        w = line.split()
        if not w or w[0] == "#":
            continue
        if w[0] == "module":
            m = nso.Module(w[1], bytearray(0x4000), (0x1000, 0), (0x2000, 0x2000), (0x4000, 0), (0x4000, 0))
            m.symbols = [nso.Symbol("", 0, 0, 0, 0, 0)]
            functions, changed, expect = [], {}, []
            mods.append((m, functions, changed, expect))
        elif w[0] == "symbol":
            m.symbols.append(nso.Symbol(w[1], int(w[2], 16), 0, 2, 1, 1))
        elif w[0] == "end":
            m.text = 0x1000, int(w[1], 16) - 0x1000
        elif w[0] in ("bytes", "half"):
            at, size = int(w[1], 16), 1 if w[0] == "bytes" else 2
            for k, v in enumerate(w[2:]):
                m.image[at + size * k:at + size * (k + 1)] = int(v, 16).to_bytes(size, "little")
        elif w[0] == "functions":
            functions += [int(a, 16) for a in w[1:]]
        elif w[0] == "clobbers":
            changed[int(w[1], 16)] = sum(1 << (31 if r == "sp" else int(r[1:])) for r in w[2:])
        elif w[0] == "expect":
            expect.append((int(w[1], 16), w[2], [int(a, 16) for a in w[3:]]))
        else:
            at, n = int(w[0].rstrip(":"), 16), int(w[2][1:]) if w[2][0] == "x" and w[2][1:].isdigit() else 1
            m.image[at:at + 4 * n] = int(w[1], 16).to_bytes(4, "little") * n
    return mods


def main():
    failures = 0
    for m, functions, changed, expect in modules(os.path.join(os.path.dirname(os.path.abspath(__file__)), "jump_tables.txt")):
        an = analysis.analyze(m, log=lambda *_: None)
        ok = [f.start for f in an.functions] == functions
        masks = clobbers.analyze(an)
        ok &= all(masks.get(f, 0) == mask for f, mask in changed.items())
        got = [f"functions {[hex(f.start) for f in an.functions]}", f"clobbers { {hex(f): hex(m) for f, m in masks.items()} }"]
        for br, kind, want in expect:
            table, window = an.jump_tables.get(br, []), an.jump_windows.get(br, [])
            note = an.jump_notes.get(br, "")
            got.append(f"{br:x}: table {[hex(t) for t in table]}, window of {len(window)}, '{note}'")
            if kind == "table":
                ok &= table == want and not window and not note
            elif kind == "window":
                ok &= window == list(range(want[0], sum(m.text), 4)) and set(want) <= set(table) | set(window) and "all" in note
            elif kind == "noted":
                ok &= table == want and not window and "missing" in note
            else:
                ok &= not table and br in an.unresolved_br and ("looks" in note) == (kind == "unresolved")
        print("ok  " if ok else "FAIL", m.name, "" if ok else "\n       ".join(["", *got]))
        failures += not ok
    sys.exit(f"{failures} failed" if failures else None)


if __name__ == "__main__":
    main()
