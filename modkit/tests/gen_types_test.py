#!/usr/bin/env python3
"""What keeps tools/gen_types.py from changing the types mods use: gen_types_test.py"""
import os
import sys

TOOLS = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "tools")
sys.path.insert(0, TOOLS)
sys.argv = ["gen_types.py", "", "", ""]
import gen_types  # noqa: E402

g = gen_types.Generator.__new__(gen_types.Generator)
g.structs = {name: gen_types.Struct(name, []) for name in ("Base", "Derived", "Bare", "Other")}
g.structs["Derived"].base = g.structs["Bare"].base = "Base"
for name in ("Base", "Derived", "Other"):
    g.structs[name].virtuals["value"] = "0x8 u32()"
g.set_virtual(g.structs["Base"], "value", "0x48 f32()")
assert {name: s.virtuals.get("value") for name, s in g.structs.items()} == {
    "Base": "0x48 f32()", "Derived": "0x48 f32()", "Bare": None, "Other": "0x8 u32()"}

OLD = '["A"]={size=0x30,virtuals={value="0xf0 s32*()"},fields={["end"]="0x0 u32"}},\n["Kind"]={enum="s32",values={["none"]=0,["some"]=1}},\n'
assert gen_types.changes(OLD, OLD + '["B"]={fields={x="0x0 u8"}},\n') == []  # more is fine
assert gen_types.changes(OLD, OLD.replace("fields={", 'fields={y="0x4 u8",')) == []
assert gen_types.changes(OLD, OLD.replace("0xf0 s32*()", "0x48 f32()")) == ['A.value: "0xf0 s32*()" -> "0x48 f32()"']
assert gen_types.changes(OLD, OLD.replace("0x30", "0x38")) == ["A.size: 0x30 -> 0x38"]
assert gen_types.changes(OLD, OLD.replace('["end"]="0x0 u32"', "")) == ['A.end: "0x0 u32" -> gone']
assert gen_types.changes(OLD, OLD.replace('"some"]=1', '"some"]=2')) == ["Kind.some: 1 -> 2"]
# Named by their offsets: may be renamed or change once known
NAMED = '["P"]={fields={ptr10="0x10 void*",unkA08="0xa08 s32",value10="0x14 u32"},virtuals={vf260Retnull="0x260 void*()"}},\n'
assert gen_types.changes(NAMED, '["P"]={fields={owner="0x10 Heap*"}},\n') == ['P.value10: "0x14 u32" -> gone']
assert gen_types.changes(OLD, "") == ["A: a class -> gone", 'A.size: 0x30 -> gone', 'A.value: "0xf0 s32*()" -> gone',
                                      'A.end: "0x0 u32" -> gone', "Kind: a class -> gone", 'Kind.enum: "s32" -> gone',
                                      "Kind.none: 0 -> gone", "Kind.some: 1 -> gone"]

types = open(os.path.join(os.path.dirname(TOOLS), f"games/acnh/types-{gen_types.VERSION}.luau"), encoding="utf-8").read()
assert len(gen_types.members(types)) > 5000  # it reads the real one
editor = open(os.path.join(os.path.dirname(TOOLS), "types/acnh/types.luau"), encoding="utf-8").read()
names = [line.split()[2] for line in editor.splitlines() if line.startswith("export type ")]
assert sorted(names) == sorted(set(names)), {n for n in names if names.count(n) > 1}  # a class named as what the editor has of another
print("ok")
