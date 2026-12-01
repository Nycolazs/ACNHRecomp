#!/usr/bin/env python3
"""recomplauncher.json against the code it names: what RecompLauncher runs, writes, and copies (also to its cloud).

usage: recomplauncher_test.py <repository>"""
import json
import os
import re
import sys

ROOT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
failed = 0


def check(ok, what):
    global failed
    if not ok:
        failed += 1
        print("FAIL", what)


def text(path):
    with open(os.path.join(ROOT, path), encoding="utf-8") as f:
        return f.read()


m = json.loads(text("recomplauncher.json"))
check(m["format"] == 1 and "game" not in m, "format 1, the copy in inputs")

# The player's own extracted files only: folders, and no keys, packages or files fetched.
for i in m["inputs"]:
    check([f["type"] for f in i["formats"]] == ["folder"], f"input {i['id']}: a folder")
    check("shared" not in i and i.get("role") in ("game", "dlc"), f"input {i['id']}: no keys")
builds = dict((v, b) for b, v in re.findall(r'\{"([0-9A-F]{32})", "([0-9.]+)"\}', text("launcher/files.cpp")))
check(m["inputs"][0]["check"]["nup_build_id"] == builds["3.0.3"], "the copy's build id is 3.0.3's")

# RecompLauncher copies what is in "saves" and "config", to the player's account too: the saves and the player's
# identity, never the folder that holds the Nextendo account's tokens and keys. Their order stays the same from one
# release to the next (its copies are restored by position): only add at the end.
saves = ["{data}/game/user/" + s for s in ("device_save", "device_save.size", "profiles", "save")]
saves.append("{data}/game/users.txt")
# players 2 to 8 (users.cpp user_create, user_save_dir): one folder each, and "*" names files only there
users = text("runtime/src/users.cpp")
first = re.search(r"kFirstLo = 0x([0-9A-F]+)ull, kFirstHi = 0x([0-9A-F]+)ull", users)
count = int(re.search(r"kMaxUsers = (\d+)", text("runtime/src/users.h")).group(1))
check('"save_" + hex_uid(lo, hi)' in users and '"%016llx%016llx"' in users and int(first.group(1), 16) == 1, "players")
saves += [f"{{data}}/game/user/save_{int(first.group(2), 16):016x}{k:016x}" for k in range(2, count + 1)]
check(m["saves"] == saves, "saves")
secret = text("runtime/src/nextendo.cpp") + users
check('"/nextendo_account.json"' in secret and '"users.txt"' in secret, "where the account and the players are kept")
check([c["file"] for c in m["config"]] == [[{"path": "{data}/game/config.ini"}]], "config: config.ini alone")
check(not any(m.get(k) for k in ("actions", "mods", "looks")), "nothing that clears or replaces files")

# The programs, in every package, with the file beside them; the arguments the programs take.
packages = {p: text(f"tools/package_release_{p}.sh") for p in ("linux", "win", "mac")}
for name, sh in packages.items():
    check('cp recomplauncher.json "$R/recomplauncher.json"' in sh, f"package {name}: recomplauncher.json")
for part, program in (("start", "acnh"), ("prepare", "acnh_prepare")):
    check(m[part]["program"] == [program + ".exe", program, "ACNHRecomp.app/Contents/MacOS/" + program], part)
    check(f'"$R/{program}.exe"' in packages["win"] and f'"$R/{program}"' in packages["linux"], f"{part}: packaged")
    check(f'"$M/{program}"' in packages["mac"], f"{part}: in the app")
# The folder as NX_DATA_ROOT, which the player reads on every system (Windows' takes no argument).
check(m["start"] == {"program": m["start"]["program"],
                     "env": {"NX_DATA_ROOT": "{data}/game", "NX_LOG": "{data}/game/nx_play.log"}}, "start: the folder")
for system in ("linux", "mac", "win"):
    check('getenv("NX_DATA_ROOT")' in text(f"runtime/src/platform_{system}.cpp"), f"{system} reads NX_DATA_ROOT")
check(m["prepare"]["args"] == ["{input:game}", "--dlc={input:dlc}", "--out", "{data}/game", "--progress"], "prepare")
check(m["prepare"]["keeps_copy"] and m["folders"]["game"] == [{"path": "{data}/game"}], "prepared again from itself")
check(m["prepare"]["done"] == ["{data}/game/game.ini", "{data}/game/.import/complete"], "prepare: done")
cli = text("prepare/prepare_cli.cpp")
for arg in ('"--out"', '"--dlc="', '"--progress"'):
    check(arg in cli, f"acnh_prepare takes {arg}")

# Each setting's key and values are the game's own.
ui = text("runtime/src/ui/settings.cpp")
config = text("runtime/src/config.cpp")
platform = text("runtime/src/platform.h")
desktop = re.findall(r'kDefaultResolution = "(\w+)"', platform)[-1]
own = {"video.resolution": desktop, "video.fullscreen": "0", "video.show_fps": "0",
       "video.vsync": "1" if 'toggle("video.vsync", true' in ui else "0"}
check('config_get("video.fullscreen", "0")' in ui and "bool val = false;" in config, "the game's own defaults")
for s in m["settings"]:
    keys = {k for c in s["choices"] for k in c["set"]}
    check(len(keys) == 1, f"setting {s['id']}: one key")
    key = keys.pop()
    dotted = key.replace("/", ".")
    values = [c["set"][key] for c in s["choices"]]
    # RecompLauncher shows the first choice when a setting says no default
    shown = s.get("defaults", {key: values[0]}).get(key)
    plain = re.search(rf'combo\("{re.escape(dotted)}", "([^"]*)"', ui)
    expected = own.get(dotted, plain.group(1) if plain else None)
    check(shown == expected and shown in values, f"setting {s['id']}: shows {shown}, the game's default is {expected}")
    if f'toggle("{dotted}"' in ui:
        check(sorted(values) == ["0", "1"], f"setting {s['id']}: on or off")
        continue
    if dotted == "video.fullscreen":
        check(sorted(values) == ["0", "1"] and f'"{dotted}"' in text("runtime/src/config.cpp"), "fullscreen")
        continue
    at = ui.find(f'combo("{dotted}"')
    check(at >= 0, f"setting {s['id']}: {dotted} is a setting")
    near = ui[max(0, at - 1500):at + 700]
    for v in values:
        check(f'"{v}"' in near, f"setting {s['id']}: {dotted} takes {v}")

print("recomplauncher.json:", "failed" if failed else "ok")
sys.exit(1 if failed else 0)
