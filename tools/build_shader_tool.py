#!/usr/bin/env python3
"""Builds the shader tool the game folder's preparation runs (prepare/prepare.cpp, the Shaders stage): this
repository's tools/maxwell/spirv_harness (Ryujinx's shader translator, MIT, with ACNHRecomp's patches, and the
extraction of the game's shaders), compiled ahead of time into one native executable (.NET NativeAOT, so no .NET is
needed where it runs). It is run as
    spirv_harness --prepare <romfs> <analysis/main.bin> --out <work> --spirv <game folder>/spirv --jobs N --no-val

Taken from ACNHRecomp-Importer v1.0.7 (tools/build_shader_tool.py, MIT, same author), building this checkout's
harness instead of a separate one.

usage: build_shader_tool.py <rid> <dest folder> [ACNHRecomp checkout (default: this one)]
  rid: linux-x64, win-x64, osx-arm64, linux-bionic-arm64 (Android: the NDK's clang on PATH, ANDROID_NDK_ROOT set)
Needs the .NET 10 SDK. The translator's sources (Ryubing, at the commit tools/setup_acnh.py pins) are downloaded into
the checkout's private/third_party/ryubing when missing, checked against their SHA-256 (RYUBING_SHA256).
"""
import hashlib
import http.client
import time
import io
import os
import re
import shutil
import subprocess
import sys
import tarfile
import urllib.request

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# The SHA-256 of Codeberg's archive (.tar.gz) of each Ryubing commit tools/setup_acnh.py may pin (RYUBING): what is
# compiled into the shader tool every package carries is exactly that. A new commit there needs its hash here.
RYUBING_SHA256 = {
    "a82350bb77": "aba9789bdcf3fda9e90f965636e9e85e9dcc299333fbf5451bcf22ecfd608506",
}


def fetch_ryubing(repo):
    dest = os.path.join(repo, "private", "third_party", "ryubing")
    if os.path.exists(os.path.join(dest, "Ryujinx.sln")):
        return
    with open(os.path.join(repo, "tools", "setup_acnh.py"), encoding="utf-8") as f:
        commit = re.search(r'^RYUBING = "([0-9a-f]+)"', f.read(), re.M).group(1)
    want = RYUBING_SHA256.get(commit)
    if not want:
        sys.exit(f"Ryubing {commit} (tools/setup_acnh.py) has no SHA-256 in RYUBING_SHA256 (tools/build_shader_tool.py)")
    url = f"https://codeberg.org/Software_arch/Ryubing/archive/{commit}.tar.gz"
    print("downloading", url, flush=True)
    for attempt in range(3):  # Codeberg times out now and then (a release job failed on it once)
        try:
            data = urllib.request.urlopen(url, timeout=120).read()
            break
        except (OSError, http.client.HTTPException) as e:  # a timeout, an HTTP error, a download cut short
            if attempt == 2:
                raise
            print(f"{url}: {e}, trying again", flush=True)
            time.sleep(10 * (attempt + 1))
    got = hashlib.sha256(data).hexdigest()
    if got != want:
        sys.exit(f"{url}: SHA-256 {got}, not the expected {want}: not extracted")
    os.makedirs(dest, exist_ok=True)
    with tarfile.open(fileobj=io.BytesIO(data), mode="r:gz") as t:
        members = []
        for m in t.getmembers():
            parts = m.name.split("/", 1)
            if len(parts) < 2 or not parts[1]:
                continue
            m.name = parts[1]
            members.append(m)
        t.extractall(dest, members=members, filter="tar")


def copy_dotnet_notices(repo, rid, dest):
    """The licence and third-party notices of .NET's NativeAOT runtime, compiled into the tool: from the NuGet package
    ILC's response file says it was taken from (microsoft.netcore.app.runtime.nativeaot.<rid>/<version>)."""
    rsp = os.path.join(repo, "private", "build", "spirv_harness", "obj", "SpirvHarness", "Release", "net10.0", rid,
                       "native", "spirv_harness.ilc.rsp")
    packs = set()
    if os.path.exists(rsp):
        with open(rsp, encoding="utf-8-sig") as f:
            packs = set(re.findall(r'^(?:-r|--reference)[: ]"?(.+?[\\/]microsoft\.netcore\.app\.runtime\.nativeaot\.'
                                   r'[^\\/]+[\\/][^\\/]+)[\\/]', f.read(), re.M | re.I))
    missing = [] if len(packs) == 1 else [f"one runtime package in {rsp} ({len(packs)} found)"]
    for pack in packs if not missing else ():
        for name, to in (("LICENSE.TXT", "LICENSE-dotnet.txt"),
                         ("THIRD-PARTY-NOTICES.TXT", "THIRD-PARTY-NOTICES-dotnet.txt")):
            src = os.path.join(pack, name)
            if os.path.isfile(src):
                shutil.copyfile(src, os.path.join(dest, to))
                print("licence of .NET:", src)
            else:
                missing.append(src)
    if not missing:
        return
    if rid.startswith("linux"):  # the layout is known there (bionic too)
        sys.exit("ERROR: .NET's licence texts were not found: " + ", ".join(missing))
    if os.environ.get("GITHUB_ACTIONS"):
        print("::warning::the shader tool is packaged without .NET's licence texts")
    print("WARNING: .NET's licence texts were not found, add them before a release:", ", ".join(missing), flush=True)


def main():
    if len(sys.argv) not in (3, 4):
        sys.exit(__doc__)
    rid, dest = sys.argv[1:3]
    repo = os.path.abspath(sys.argv[3] if len(sys.argv) == 4 else HERE)
    fetch_ryubing(repo)
    out = os.path.join(repo, "private", "build", f"shader-tool-{rid}")
    cmd = ["dotnet", "publish", os.path.join(repo, "tools", "maxwell", "spirv_harness", "SpirvHarness.csproj"),
           "-c", "Release", "-r", rid, "-p:PublishAot=true", "-p:InvariantGlobalization=true",
           "-p:DebugType=none", "-p:StripSymbols=true", "-o", out]
    if "bionic" in rid:
        cmd += ["-p:DisableUnsupportedError=true", "-p:PublishAotUsingRuntimePack=true"]
    print(" ".join(cmd), flush=True)
    # MSBuild takes environment variables as properties, names in any case: the release workflow's VERSION (v0.11.0)
    # became the packages' Version, which NuGet's restore refused ("not a valid version string")
    env = {k: v for k, v in os.environ.items() if k.upper() not in ("VERSION", "VERSIONPREFIX", "VERSIONSUFFIX",
                                                                      "PACKAGEVERSION", "CONFIGURATION", "PLATFORM")}
    env["DOTNET_CLI_TELEMETRY_OPTOUT"] = "1"
    subprocess.check_call(cmd, env=env)
    exe = "spirv_harness.exe" if rid.startswith("win") else "spirv_harness"
    os.makedirs(dest, exist_ok=True)
    shutil.copy2(os.path.join(out, exe), os.path.join(dest, exe))
    copy_dotnet_notices(repo, rid, dest)
    print("shader tool:", os.path.join(dest, exe), os.path.getsize(os.path.join(dest, exe)), "bytes")


if __name__ == "__main__":
    main()
