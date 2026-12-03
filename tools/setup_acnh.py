#!/usr/bin/env python3
"""From your game folder to a native build, every stage in order (README, "Installation"), on Linux, macOS and Windows.
Each stage is skipped when its output is already there, so it can be run again after a failure or an update of the
repository. Lines starting with "== " name the stage that begins: the launcher (launcher/pipeline.cpp) follows them.

usage: python3 tools/setup_acnh.py --game <game folder> [--mod <name>=<zip>]... [--out <folder>]
       python3 tools/setup_acnh.py [--out <folder>]          (later runs: the game folder is linked, the rest is checked)
  The game folder holds the game's executables and files as your own console dump gives them: exefs/ (main, sdk,
  subsdk0, main.npdm) and romfs/ (the update applied; extract/romfs/ is accepted too), and aoc/<index>/ for add-on
  content. It is linked into the data folder, not copied: keep it where it is. Any version of the game builds
  (games/acnh/versions.txt, docs/VERSIONS.md); one version per --out folder.
  env: JOBS=<compile jobs> (default: free RAM / 700 MB, at most the core count)   FORCE=<stage> to redo one stage
       (game, recomp, shaders, harness, glyphs)

Stages: tools -> game -> version -> recompile -> shaders -> fonts -> build. Everything it writes stays in private/
(gitignored) and the --out folder. On Windows the tools stage also fetches LLVM (clang-cl, lld) and SDL3 into
private/third_party and uses the Visual Studio C++ build tools found by vswhere (the Windows SDK and C runtime).
"""
import argparse
import hashlib
import os
import platform
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.request
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
P = os.path.join(ROOT, "private")
T = os.path.join(P, "third_party")
# libvpx, libvorbis (vcpkg), release only: the game links no debug libraries. A setup from before keeps its own.
MOVIE_TRIPLET = "x64-windows-static-md-release"
MOVIE_LIBS = os.path.join(T, "vcpkg", "installed", MOVIE_TRIPLET)
if not os.path.exists(os.path.join(MOVIE_LIBS, "lib", "vpx.lib")) and \
        os.path.exists(os.path.join(T, "vcpkg", "installed", "x64-windows-static-md", "lib", "vpx.lib")):
    MOVIE_LIBS = os.path.join(T, "vcpkg", "installed", "x64-windows-static-md")
WIN = os.name == "nt"
MAC = sys.platform == "darwin"

VK_HEADERS = "1.4.357"
LLVM = "23.1.3"  # Windows only: clang-cl and lld-link (Linux and macOS use the system's clang)
SDL3 = "3.4.16"  # Windows only: SDL's VC development package (Linux and macOS: the system's SDL3)
IMGUI = "1.91.9"
RYUBING = "a82350bb77"
DOTNET = "10.0.401"
FFX = "v2.4.0"  # Windows only: AMD FidelityFX SDK (MIT): the API headers and its signed Vulkan DLLs (temporal AA)
DLSS = "v310.9.16"  # Windows only: NVIDIA DLSS SDK: NGX headers, its static library and nvngx_dlss.dll (DLAA)


def say(stage):
    print(f"\n== {stage}", flush=True)


def fail(msg):
    print(msg, flush=True)
    sys.exit(1)


def force(stage):
    return os.environ.get("FORCE") == stage


def run(cmd, log=None, env=None, cwd=ROOT, check=True):
    """Runs cmd (a list); output to the log file when given (its last lines are shown on failure)."""
    exe = shutil.which(cmd[0], path=(env or os.environ).get("PATH")) or cmd[0]
    if log:
        with open(log, "w", encoding="utf-8", errors="replace") as f:
            rc = subprocess.call([exe] + cmd[1:], stdout=f, stderr=subprocess.STDOUT, env=env, cwd=cwd)
        if rc and check:
            with open(log, encoding="utf-8", errors="replace") as f:
                print("".join(f.readlines()[-20:]))
            fail(f"failed: {' '.join(cmd[:3])} ... (log: {log})")
        return rc
    rc = subprocess.call([exe] + cmd[1:], env=env, cwd=cwd)
    if rc and check:
        fail(f"failed: {' '.join(cmd[:3])} ...")
    return rc


def fetch(url, dest_dir, strip=True, py=None):
    """Downloads a .tar.gz / .tar.xz / .tar.zst / .zip and extracts it into dest_dir (its single top folder removed if
    strip). A .tar.zst is decompressed by the zstandard of py (the tools stage's venv)."""
    os.makedirs(dest_dir, exist_ok=True)
    tmp = dest_dir + ".download"
    with urllib.request.urlopen(url) as r, open(tmp, "wb") as f:
        shutil.copyfileobj(r, f, 1 << 20)

    def stripped(m):
        parts = m.name.split("/", 1) if strip else [None, m.name]
        if len(parts) < 2 or not parts[1]:
            return None
        m.name = parts[1]
        if m.islnk() and strip:  # hard links name their target with the top folder too
            m.linkname = m.linkname.split("/", 1)[-1]
        return m

    if url.endswith(".tar.zst"):
        # LLVM's has a 1 GB window (its many copies of one executable then cost almost nothing), more than decoders
        # allow by default: Windows' tar.exe refuses it, and Python's tarfile reads no .zst before 3.14.
        with open(tmp, "rb") as f:
            dec = subprocess.Popen([py, "-c", "import sys, zstandard; zstandard.ZstdDecompressor(max_window_size=1 << 31)"
                                    ".copy_stream(sys.stdin.buffer, sys.stdout.buffer)"], stdin=f, stdout=subprocess.PIPE)
            with tarfile.open(fileobj=dec.stdout, mode="r|") as t:
                for m in t:
                    if stripped(m):
                        t.extract(m, dest_dir, filter="data")
            dec.stdout.read()  # the end of the archive, past its last member: the decoder finishes writing it
            if dec.wait():
                fail(f"failed: decompressing {url}")
    elif url.endswith(".zip"):
        with zipfile.ZipFile(tmp) as z:
            names = z.namelist()
            top = names[0].split("/")[0] + "/"
            for i in z.infolist():
                n = i.filename[len(top):] if strip and i.filename.startswith(top) else i.filename
                if not n or n.startswith("/") or ".." in n.split("/"):
                    continue
                out = os.path.join(dest_dir, n)
                if i.is_dir():
                    os.makedirs(out, exist_ok=True)
                    continue
                os.makedirs(os.path.dirname(out), exist_ok=True)
                with z.open(i) as a, open(out, "wb") as b:
                    shutil.copyfileobj(a, b)
    else:
        with tarfile.open(tmp) as t:
            members = [m for m in t.getmembers() if stripped(m)]
            t.extractall(dest_dir, members=members, filter="data")
    os.remove(tmp)


def recomp_hash():
    """sha256 over "name\0content\0" of recomp/*.py in name order, without CRs (a checkout may have CRLF): the
    recompiler's version, as ACNHRecomp-Importer records it next to the code it generated (its C++ port gives the same
    text for the same recompiler)."""
    h = hashlib.sha256()
    for f in sorted(os.listdir(os.path.join(ROOT, "recomp"))):
        if f.endswith(".py"):
            with open(os.path.join(ROOT, "recomp", f), "rb") as fh:
                h.update(f.encode() + b"\0" + fh.read().replace(b"\r", b"") + b"\0")
    return h.hexdigest()


def prepared_gen(G, mod, profile):
    """<game folder>/gen/<mod> when ACNHRecomp-Importer recompiled it with this recompiler and this hooks profile."""
    src_file = os.path.join(G, "game_source.txt")
    if not os.path.exists(src_file):
        return None
    pre = os.path.join(open(src_file, encoding="utf-8").read().strip(), "gen")
    try:
        same = open(os.path.join(pre, "recomp_source.txt")).read().strip() == recomp_hash()
        prof = open(os.path.join(pre, mod, "profile.txt")).read().strip()
    except OSError:
        return None
    ok = same and prof == profile and os.path.exists(os.path.join(pre, mod, "table.cpp"))
    return os.path.join(pre, mod) if ok else None


def link_or_copy(src, dst):
    try:
        os.link(src, dst)
    except OSError:
        shutil.copy2(src, dst)


def free_mb():
    if WIN:
        import ctypes

        class MS(ctypes.Structure):
            _fields_ = [("len", ctypes.c_ulong), ("load", ctypes.c_ulong), ("total", ctypes.c_ulonglong),
                        ("avail", ctypes.c_ulonglong), ("tpf", ctypes.c_ulonglong), ("apf", ctypes.c_ulonglong),
                        ("tv", ctypes.c_ulonglong), ("av", ctypes.c_ulonglong), ("aev", ctypes.c_ulonglong)]

        ms = MS()
        ms.len = ctypes.sizeof(MS)
        ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(ms))
        return ms.avail // (1 << 20)
    if MAC:
        return os.sysconf("SC_PAGE_SIZE") * os.sysconf("SC_PHYS_PAGES") // (1 << 21)
    with open("/proc/meminfo") as f:
        return next(int(l.split()[1]) for l in f if l.startswith("MemAvailable:")) // 1024


def x86_level(env):
    """The x86-64 level to build the game for: "v2" when this CPU is below x86-64-v3 (AVX2, FMA, BMI, ...), as
    runtime/src/x86_level.h finds it, built and run with the build's compiler: the player's own check. Anything else,
    that failing included, is "v3", the default: another level compiles everything again."""
    if MAC:
        return "v3"
    d = None
    try:
        d = tempfile.mkdtemp()
        src, exe = os.path.join(d, "level.cpp"), os.path.join(d, "level.exe")
        with open(src, "w") as f:
            f.write('#include "x86_level.h"\nint main() { return 40 + nx::x86::host(); }\n')
        inc = os.path.join(ROOT, "runtime", "src")
        if WIN:  # looked up in env's PATH, not this process's
            cmd = [shutil.which("clang-cl", path=env["PATH"]) or "clang-cl", "/nologo", "/EHsc", "/std:c++20", f"/I{inc}",
                   src, f"/Fo{os.path.join(d, 'level.obj')}", f"/Fe{exe}"]
        else:
            cmd = ["clang++", "-std=c++20", "-I" + inc, src, "-o", exe]
        subprocess.run(cmd, check=True, capture_output=True, env=env, timeout=120)
        rc = subprocess.run([exe], capture_output=True, timeout=60).returncode
        if not 40 <= rc <= 44:
            raise OSError(f"the check ended with code {rc}")
        return "v2" if rc in (41, 42) else "v3"
    except (OSError, subprocess.SubprocessError) as e:
        print(f"WARNING: this CPU's level could not be checked ({e}): the game is built for CPUs with AVX2. If this "
              "one has no AVX2, stop now: the game would not start on it", flush=True)
        return "v3"
    finally:
        if d:
            shutil.rmtree(d, ignore_errors=True)


def msvc_env():
    """The environment of a "x64 Native Tools" prompt (Visual Studio's vcvars64.bat), LLVM first on PATH."""
    vswhere = os.path.expandvars(r"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe")
    inst = ""
    if os.path.exists(vswhere):
        inst = subprocess.run([vswhere, "-latest", "-products", "*", "-requires",
                               "Microsoft.VisualStudio.Component.VC.Tools.x86.x64", "-property", "installationPath"],
                              capture_output=True, text=True).stdout.strip()
    bat = os.path.join(inst, r"VC\Auxiliary\Build\vcvars64.bat") if inst else ""
    if not bat or not os.path.exists(bat):
        fail("missing: the Visual Studio C++ build tools (the Windows SDK and C runtime clang-cl links against).\n"
             "Install them with:\n  winget install Microsoft.VisualStudio.2022.BuildTools --override "
             "\"--quiet --wait --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended\"")
    out = subprocess.run(f'cmd /s /c ""{bat}" >nul 2>&1 && set"', capture_output=True, text=True, errors="replace").stdout
    env = dict(l.split("=", 1) for l in out.splitlines() if "=" in l and not l.startswith("="))
    # vcvars sets Platform=x64, which MSBuild (dotnet build) takes as a property: the shader harness would land in
    # bin/x64/Release/ instead of bin/Release/.
    for k in [k for k in env if k.upper() == "PLATFORM"]:
        env.pop(k)
    # Windows spells it "Path" (from Explorer and the launcher), shells often "PATH": one key, whatever the case.
    paths = [env.pop(k) for k in [k for k in env if k.upper() == "PATH"]]
    path = paths[0] if paths else ""
    env["PATH"] = os.pathsep.join([os.path.join(T, f"llvm-{LLVM}", "bin"), os.path.join(P, "venv", "Scripts"), path])
    return env


DISCORD = "https://discord.gg/VJW9Dtdu7a"  # help


def from_importer(game):
    """Whether the folder was prepared (and that finished): its game.ini's first line names ACNHRecomp (the launcher's
    preparation, prepare/, or ACNHRecomp-Importer's) and .import/complete is there."""
    try:
        with open(os.path.join(game, "game.ini"), encoding="utf-8", errors="replace") as f:
            first = f.readline()
    except OSError:
        return False
    return "ACNHRecomp" in first and os.path.exists(os.path.join(game, ".import", "complete"))


def find_game(game):
    """The exefs, romfs and aoc folders of a game folder (an ExeFS + RomFS dump: names in either case; the RomFS may
    also be extract/romfs), checked: the three modules are NSOs and the RomFS is the game's."""
    def sub_dir(*names):
        for n in names:
            for e in (os.listdir(game) if os.path.isdir(game) else []):
                if e.lower() == n.lower() and os.path.isdir(os.path.join(game, e)):
                    return os.path.join(game, e)
        return ""
    if not os.path.isdir(game):
        fail(f"{game}: not a folder")
    exefs = sub_dir("exefs")
    romfs = sub_dir("romfs") or (os.path.join(game, "extract", "romfs") if os.path.isdir(os.path.join(game, "extract", "romfs")) else "")
    if not exefs or not romfs:
        fail(f"{game} must hold exefs/ and romfs/ (the game's executables and files from your own dump; a folder "
             f"prepared with its RomFS in romfs.pak is played by a release's player, not built here: prepare it in place "
             f"instead, acnh_prepare --in-place)")
    if not from_importer(game):
        fail(f"{game} is not prepared yet: prepare it first from the ExeFS and RomFS you extracted from your own copy "
             f"(the launcher's Prepare this folder, or acnh_prepare {game} --in-place), then pass it here. "
             f"Help: our Discord ({DISCORD}).")
    for m in ("main", "sdk", "subsdk0"):
        f = os.path.join(exefs, m)
        if not os.path.isfile(f):
            fail(f"{exefs} has no {m}")
        with open(f, "rb") as h:
            if h.read(4) != b"NSO0":
                fail(f"{f} is not an executable (NSO): the ExeFS of a dump holds them as they are")
    if not os.path.isdir(os.path.join(romfs, "Shader")):
        fail(f"{romfs} has no Shader/ folder: not Animal Crossing: New Horizons' RomFS")
    aoc = sub_dir("aoc")
    return exefs, romfs, aoc


def is_link(p):
    return os.path.islink(p) or (WIN and os.path.isdir(p) and hasattr(os.path, "isjunction") and os.path.isjunction(p))


def is_real_dir(p):
    return os.path.isdir(p) and not is_link(p)


def unlink(p):
    """Removes a link (a symbolic link, or a directory junction on Windows), never what it points to."""
    if os.path.islink(p):
        os.unlink(p)
    elif WIN and os.path.isdir(p):
        os.rmdir(p)  # a junction: rmdir removes the junction itself


def link(target, p):
    """p made a link to the folder target: a symbolic link, or on Windows a directory junction (no rights needed)."""
    if is_link(p):
        if os.path.realpath(p) == os.path.realpath(target):
            return
        unlink(p)
    elif os.path.isdir(p):
        shutil.rmtree(p)  # an imported copy, replaced with FORCE=game (checked by the caller)
    os.makedirs(os.path.dirname(p), exist_ok=True)
    if WIN:
        import _winapi
        _winapi.CreateJunction(target, p)
    else:
        os.symlink(target, p, target_is_directory=True)


def fix_archives(romfs):
    """A mod's .sarc.zs archives as the game reads them (tools/sarc_endian.py): a zstd frame without its decompressed
    size, or little-endian headers, crashed the game at boot (a translation tool's output)."""
    if not shutil.which("zstd"):
        print("zstd not found: the mod's archives are not checked")
        return
    sys.path.insert(0, os.path.join(ROOT, "tools"))
    import sarc_endian
    fixed = 0
    for base, _, files in os.walk(romfs):
        for f in files:
            if not f.endswith(".sarc.zs"):
                continue
            path = os.path.join(base, f)
            info = subprocess.run(["zstd", "-lv", path], capture_output=True, text=True).stdout
            data = sarc_endian.read(path)
            if "Decompressed Size" in info and "XXH64" not in info and data[6:8] == b"\xfe\xff":
                continue
            subprocess.run([sys.executable, "-I", os.path.join(ROOT, "tools", "sarc_endian.py"), path, path + ".tmp.zs"],
                           check=True)
            os.replace(path + ".tmp.zs", path)
            fixed += 1
    if fixed:
        print(f"{fixed} archives rewritten as the game reads them (size in the zstd frame, big-endian)")


def rewrap_messages(game_romfs, romfs):
    """A translation's dialogue lines wider than the text boxes, re-flowed (tools/msg_rewrap.py), so the game does not
    break them by itself and leave a word alone on its line. Needs Pillow (to measure with the game's font)."""
    if not os.path.isdir(os.path.join(romfs, "Message")) or not shutil.which("zstd"):
        return
    if subprocess.run([sys.executable, "-c", "import PIL"], capture_output=True).returncode:
        print("Pillow not found (python3 -m pip install pillow): the translation's long lines are left as they are")
        return
    subprocess.run([sys.executable, os.path.join(ROOT, "tools", "msg_rewrap.py"), game_romfs, romfs], check=True)


def main():
    ap = argparse.ArgumentParser(add_help=True)
    ap.add_argument("--game", default="", help="the game folder: exefs/ and romfs/ (and aoc/) of your own dump")
    ap.add_argument("--mod", action="append", default=[])
    ap.add_argument("--out", default="")
    ap.add_argument("--no-build", action="store_true",
                    help="stop before compiling the desktop game (for tools/android_install.sh: Android compiles its own)")
    a = ap.parse_args()
    G = os.path.abspath(a.out) if a.out else os.path.join(P, "acnh")
    os.makedirs(os.path.join(G, "logs"), exist_ok=True)
    os.makedirs(T, exist_ok=True)
    logs = os.path.join(G, "logs")

    cores = os.cpu_count() or 1
    jobs = int(os.environ.get("JOBS") or max(1, min(cores, (free_mb() - 1000) // 700)))

    # ---- tools --------------------------------------------------------------------------------------------------
    say("tools")
    py = os.path.join(P, "venv", "Scripts" if WIN else "bin", "python.exe" if WIN else "python")
    if not os.path.exists(py):
        run([sys.executable, "-m", "venv", os.path.join(P, "venv")])
    # capstone 5.0.7 exactly: the version prepare/recomp/ (the C++ port, third_party/capstone) gives the same code with
    # (5.0.9's __version__ says 5.0.7 too: the package's own metadata is checked)
    if subprocess.call([py, "-c", "import capstone, lz4, zstandard, fontTools, cmake, ninja, importlib.metadata as m; "
                        "assert m.version('capstone') == '5.0.7'"], stderr=subprocess.DEVNULL):
        run([py, "-m", "pip", "install", "-q", "capstone==5.0.7", "lz4", "zstandard", "fonttools", "cmake", "ninja",
             "unicorn"])
    bindir = os.path.dirname(py)
    cmake = os.path.join(bindir, "cmake.exe" if WIN else "cmake")
    ninja = os.path.join(bindir, "ninja.exe" if WIN else "ninja")
    vkh = os.path.join(T, f"Vulkan-Headers-{VK_HEADERS}")
    if not os.path.isdir(vkh):
        fetch(f"https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/v{VK_HEADERS}.tar.gz", vkh)
    if not os.path.exists(os.path.join(T, "imgui", "imgui.cpp")):  # the settings screen (Dear ImGui, MIT)
        fetch(f"https://github.com/ocornut/imgui/archive/refs/tags/v{IMGUI}.tar.gz", os.path.join(T, "imgui"))
    if not os.path.exists(os.path.join(T, "ryubing", "Ryujinx.sln")):
        fetch(f"https://codeberg.org/Software_arch/Ryubing/archive/{RYUBING}.tar.gz", os.path.join(T, "ryubing"))
    if WIN:
        # Temporal AA (runtime/src/nvn/nvn_temporal.cpp): FSR 3.1 / 4 through AMD's loader, and DLAA through NVIDIA's
        # DLSS SDK (nvn_temporal_dlss.cpp); their DLLs are copied beside the exe.
        base = f"https://raw.githubusercontent.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/{FFX}/Kits/FidelityFX"
        nv = f"https://raw.githubusercontent.com/NVIDIA/DLSS/{DLSS}"
        # FFX's headers in the SDK's own layout (they include ../../api/include/...).
        files = [("ffx", h, f"{base}/{h}") for h in ("api/include/ffx_api.h", "api/include/ffx_api_types.h",
                                                     "api/include/vk/ffx_api_vk.h", "upscalers/include/ffx_upscale.h",
                                                     "framegeneration/include/ffx_framegeneration.h",
                                                     "framegeneration/include/ffx_framegeneration_api_types.h",
                                                     "framegeneration/include/vk/ffx_api_framegeneration_vk.h")]
        files += [("ffx", "LICENSE.md", f"{base}/docs/license.md")]
        files += [("ffx", f"bin/{d}", f"{base}/signedbin/{d}") for d in (
            "amd_fidelityfx_loader_vk.dll", "amd_fidelityfx_upscaler_vk.dll", "amd_fidelityfx_framegeneration_vk.dll")]
        files += [("dlss", f"include/{h}", f"{nv}/include/{h}") for h in (
            "nvsdk_ngx.h", "nvsdk_ngx_defs.h", "nvsdk_ngx_defs_vk.h", "nvsdk_ngx_helpers.h", "nvsdk_ngx_helpers_vk.h",
            "nvsdk_ngx_params.h", "nvsdk_ngx_vk.h")]
        files += [("dlss", "LICENSE.txt", f"{nv}/LICENSE.txt"),
                  ("dlss", "lib/nvsdk_ngx_d.lib", f"{nv}/lib/Windows_x86_64/x64/nvsdk_ngx_d.lib"),
                  ("dlss", "bin/nvngx_dlss.dll", f"{nv}/lib/Windows_x86_64/rel/nvngx_dlss.dll")]
        for top, rel, url in files:
            out = os.path.join(T, top, *rel.split("/"))
            if not os.path.exists(out):
                os.makedirs(os.path.dirname(out), exist_ok=True)
                with urllib.request.urlopen(url) as r, open(out + ".download", "wb") as f:
                    shutil.copyfileobj(r, f, 1 << 20)
                os.replace(out + ".download", out)
        llvm = os.path.join(T, f"llvm-{LLVM}")
        if not os.path.exists(os.path.join(llvm, "bin", "clang-cl.exe")):
            print(f"downloading LLVM {LLVM} (about 265 MB)", flush=True)
            fetch(f"https://github.com/llvm/llvm-project/releases/download/llvmorg-{LLVM}/"
                  f"clang+llvm-{LLVM}-x86_64-pc-windows-msvc.tar.zst", llvm, py=py)
        sdl = os.path.join(T, f"SDL3-{SDL3}")
        if not os.path.isdir(os.path.join(sdl, "cmake")):
            fetch(f"https://github.com/libsdl-org/SDL/releases/download/release-{SDL3}/SDL3-devel-{SDL3}-VC.zip", sdl)
        env = msvc_env()
        cc = ["-DCMAKE_C_COMPILER=clang-cl", "-DCMAKE_CXX_COMPILER=clang-cl"]
        # libvpx and libvorbis decode the game's movies (runtime/src/hle_movie.cpp; the flight to the island is a VP9
        # movie): static libraries built by vcpkg the first time, a few minutes. Without git the movies are black.
        # zlib compresses the F12 screenshots (runtime/src/nvn/nvn_screenshot.cpp; stored, ~22 MB, without it).
        vcpkg = os.path.join(T, "vcpkg")
        if not os.path.exists(os.path.join(MOVIE_LIBS, "lib", "vpx.lib")) or \
                not os.path.exists(os.path.join(MOVIE_LIBS, "lib", "zs.lib")):
            if not os.path.exists(os.path.join(vcpkg, "vcpkg.exe")) and shutil.which("git"):
                if not os.path.isdir(vcpkg):
                    run(["git", "clone", "-q", "--depth", "1", "https://github.com/microsoft/vcpkg.git", vcpkg])
                run([os.path.join(vcpkg, "bootstrap-vcpkg.bat"), "-disableMetrics"], log=os.path.join(logs, "vcpkg.log"))
            if os.path.exists(os.path.join(vcpkg, "vcpkg.exe")):
                print("building libvpx, libvorbis and zlib (the game's movies, screenshots; a few minutes, once)", flush=True)
                run([os.path.join(vcpkg, "vcpkg.exe"), "install", f"libvpx:{MOVIE_TRIPLET}",
                     f"libvorbis:{MOVIE_TRIPLET}", f"zlib:{MOVIE_TRIPLET}", "--disable-metrics"], log=os.path.join(logs, "vcpkg.log"),
                    env=env, cwd=vcpkg)
            else:
                print("git not found: no libvpx, the game's movies will be black", flush=True)
    else:
        for tool in ("clang", "clang++", "curl"):
            if not shutil.which(tool):
                fail(f"missing: {tool} (see README, Requirements)")
        env = dict(os.environ)
        cc = []
        os.environ["CC"], os.environ["CXX"] = "clang", "clang++"
        env["CC"], env["CXX"] = "clang", "clang++"
    # .NET 10 for the shader translator: the system's when it has SDK 10, else a private copy.
    dotnet = shutil.which("dotnet")
    has10 = dotnet and any(l.startswith("10.") for l in subprocess.run([dotnet, "--list-sdks"], capture_output=True,
                                                                        text=True).stdout.splitlines())
    if not has10:
        dn = os.path.join(T, "dotnet")
        dotnet = os.path.join(dn, "dotnet.exe" if WIN else "dotnet")
        if not os.path.exists(dotnet):
            rid = {("Windows", "AMD64"): "win-x64", ("Linux", "x86_64"): "linux-x64", ("Linux", "aarch64"): "linux-arm64",
                   ("Darwin", "arm64"): "osx-arm64", ("Darwin", "x86_64"): "osx-x64"}[(platform.system(), platform.machine())]
            ext = "zip" if WIN else "tar.gz"
            fetch(f"https://builds.dotnet.microsoft.com/dotnet/Sdk/{DOTNET}/dotnet-sdk-{DOTNET}-{rid}.{ext}", dn, strip=False)
        env["DOTNET_ROOT"] = dn
        env["PATH"] = dn + os.pathsep + env["PATH"]
    env["DOTNET_CLI_TELEMETRY_OPTOUT"] = "1"
    harness = os.path.join(P, "build", "spirv_harness", "bin", "Release", "net10.0", "spirv_harness.dll")
    hlog = os.path.join(logs, "harness.log")

    def ensure_harness(rebuild):
        """The shader translator's spirv_harness.dll: built when missing (or rebuild); when the normal build leaves it
        elsewhere or not at all (reported on some Windows computers), built again into a folder of its own (-o)."""
        nonlocal harness
        if os.path.exists(harness) and not rebuild:
            return
        proj = "tools/maxwell/spirv_harness/SpirvHarness.csproj"
        run([dotnet, "build", proj, "-c", "Release", "-m:4"], log=hlog, env=env)
        if os.path.exists(harness):
            return
        alt = os.path.join(P, "build", "spirv_harness", "out")
        print(f"spirv_harness.dll is not where the build said it would be: building it again into {alt}")
        run([dotnet, "build", proj, "-c", "Release", "-m:1", "-o", alt], log=hlog, env=env)
        if os.path.exists(os.path.join(alt, "spirv_harness.dll")):
            harness = os.path.join(alt, "spirv_harness.dll")
            return
        with open(hlog, encoding="utf-8", errors="replace") as f:
            print("".join(f.readlines()[-25:]))
        fail(f"the shader translator was built but spirv_harness.dll is missing (log: {hlog}). An antivirus may have "
             f"removed it: restore that file in it and choose Try again.")

    ensure_harness(force("harness"))

    # ---- game -------------------------------------------------------------------------------------------------
    say("game (the game folder: ExeFS + RomFS, add-on content)")
    exefs, romfs, aoc = os.path.join(G, "exefs"), os.path.join(G, "extract", "romfs"), os.path.join(G, "aoc")
    src_file = os.path.join(G, "game_source.txt")
    if a.game:
        game = os.path.abspath(a.game)
        g_exefs, g_romfs, g_aoc = find_game(game)
        old = open(src_file, encoding="utf-8").read().strip() if os.path.exists(src_file) else ""
        if old and old != game or (not old and is_real_dir(exefs)):
            # Another game folder (or a copy imported before the game folder existed): another dump, maybe another
            # version. What was made from it goes; the files themselves are never deleted, only links to them.
            if is_real_dir(exefs) and not force("game"):
                fail(f"{G} holds a game imported into it: give the game folder its own --out folder, or run again with "
                     "FORCE=game to use the game folder in its place (the imported copy is then deleted)")
            for d in ("analysis", "gen", "spirv", "shaders_extracted"):
                shutil.rmtree(os.path.join(G, d), ignore_errors=True)
            for f in ("version.ini", "speedfix_main.pchtxt"):
                if os.path.exists(os.path.join(G, f)):
                    os.remove(os.path.join(G, f))
        link(g_exefs, exefs)
        link(g_romfs, romfs)
        if g_aoc:
            link(g_aoc, aoc)
        elif is_link(aoc):
            unlink(aoc)
        with open(src_file, "w", encoding="utf-8") as f:
            f.write(game + "\n")
    for m in ("main", "sdk", "subsdk0"):
        if not os.path.isfile(os.path.join(exefs, m)):
            fail(f"no game in {G}: pass --game <your game folder> (exefs/ and romfs/ of your own dump)")
    if not os.path.isdir(os.path.join(romfs, "Shader")):
        fail(f"{romfs} has no Shader/ folder: not Animal Crossing: New Horizons' RomFS (pass --game again)")
    # The modules as loaded (text, ro and data at their offsets), which the shader extraction reads: from the NSOs.
    os.makedirs(os.path.join(G, "analysis"), exist_ok=True)
    for m in ("main", "sdk", "subsdk0"):
        nso, out = os.path.join(exefs, m), os.path.join(G, "analysis", m + ".bin")
        if not os.path.exists(out) or os.path.getmtime(nso) > os.path.getmtime(out) or force("game"):
            run([py, "-I", "tools/nso2bin.py", nso, out], log=os.path.join(logs, f"nso2bin_{m}.log"))
    print(f"main.bin {os.path.getsize(os.path.join(G, 'analysis', 'main.bin'))} bytes")
    if os.path.isdir(aoc):
        print(f"add-on content: {sum(1 for e in os.scandir(aoc) if e.is_dir() and e.name.isdigit())}")

    # ---- mods: a zip with romfs/ at its root (or one folder holding it), extracted to <folder>/mods/<name>/ ---------
    # Without --mod, a pt-BR translation package found in the game folder or in private/translations/ (the player's own
    # copy: never in this repository) is installed as "ptbr" when it is newer than the one installed.
    if not a.mod:
        found = []
        game_src = open(src_file, encoding="utf-8").read().strip() if os.path.exists(src_file) else ""
        for d in (game_src, os.path.join(ROOT, "private", "translations")):
            if d and os.path.isdir(d):
                found += [os.path.join(d, f) for f in os.listdir(d) if f.lower().endswith(".zip") and "ptbr" in f.lower()]
        if found:
            newest = max(found, key=os.path.getmtime)
            have = os.path.join(G, "mods", "ptbr", "romfs")
            if not os.path.isdir(have) or os.path.getmtime(newest) > os.path.getmtime(have):
                a.mod.append("ptbr=" + newest)
    for m in a.mod:
        name, _, zpath = m.partition("=")
        if not name or not os.path.isfile(zpath):
            fail("--mod wants <name>=<zip>")
        say(f"mod {name} ({zpath})")
        dst = os.path.join(G, "mods", name)
        with zipfile.ZipFile(zpath) as z:
            names = [i.filename for i in z.infolist()]
            if any(n.startswith("/") or ".." in n.split("/") for n in names):
                fail("unsafe path in the zip")
            prefix = ""
            if not any(n.startswith("romfs/") for n in names):  # one wrapping folder
                tops = {n.split("/")[0] for n in names if "/romfs/" in n}
                if len(tops) != 1:
                    fail("no romfs/ folder in the zip")
                prefix = tops.pop() + "/"
            shutil.rmtree(dst, ignore_errors=True)
            for i in z.infolist():
                if i.is_dir() or not i.filename.startswith(prefix + "romfs/"):
                    continue
                out = os.path.join(dst, i.filename[len(prefix):])
                os.makedirs(os.path.dirname(out), exist_ok=True)
                with z.open(i) as s, open(out, "wb") as d:
                    shutil.copyfileobj(s, d)
        fix_archives(os.path.join(dst, "romfs"))
        rewrap_messages(romfs, os.path.join(dst, "romfs"))

    # ---- version ------------------------------------------------------------------------------------------------
    say("version")
    # Main's build id picks the profile (games/acnh/versions.txt): the hooks file of a known build, none for the others.
    run([py, "-I", "tools/acnh_version.py", G])
    get = lambda k: subprocess.run([py, "-I", "tools/acnh_version.py", G, "--get", k], capture_output=True,
                                   text=True, cwd=ROOT).stdout.strip()
    hooks, version = get("hooks"), get("version")

    # ---- recompile ----------------------------------------------------------------------------------------------
    say("recompile (main, sdk, subsdk0)")
    # Any change to the recompiler (emit.py, emit_ext.py, ...) makes the generated code stale.
    recomp_mtime = max(os.path.getmtime(os.path.join(ROOT, "recomp", f))
                       for f in os.listdir(os.path.join(ROOT, "recomp")) if f.endswith(".py"))
    for mod, base in (("sdk", "0x4010000000"), ("subsdk0", "0x4018000000"), ("main", "0x4000000000")):
        h = []
        if mod == "main" and hooks != "-":
            h = ["--hooks", hooks]  # instructions that call the runtime first, at the addresses of this build only
        pch = os.path.join(G, "speedfix_main.pchtxt")
        if mod == "main" and version in ("3.0.2", "3.0.3") and os.path.exists(pch):
            h += ["--variant", pch]  # the native 60 FPS variant (tools/setup_60fps.sh; tmouh's patch has both builds)
        profile = " ".join(h) or "none"
        gen = os.path.join(G, "gen", mod)
        table, prof_file = os.path.join(gen, "table.cpp"), os.path.join(gen, "profile.txt")
        if os.path.exists(table) and not os.path.exists(prof_file):  # recompiled before profiles existed: 3.0.2 as is
            open(prof_file, "w").write(profile + "\n")
        stale = (not os.path.exists(table) or force("recomp")
                 or recomp_mtime > os.path.getmtime(table)
                 or open(prof_file).read().strip() != profile
                 or (hooks != "-" and mod == "main" and os.path.getmtime(os.path.join(ROOT, hooks)) > os.path.getmtime(table)))
        log = os.path.join(logs, f"recomp_{mod}.log")
        pre = prepared_gen(G, mod, profile) if stale else None
        if pre:
            # Recompiled by ACNHRecomp-Importer with this same recompiler: linked (copied across drives), not redone.
            shutil.rmtree(gen, ignore_errors=True)
            shutil.copytree(pre, gen, copy_function=link_or_copy)
            os.utime(table)
            open(prof_file, "w").write(profile + "\n")
            print(f"{mod}: the game folder's recompiled code (ACNHRecomp-Importer)")
        elif stale:
            run([py, "-m", "recomp", os.path.join(G, "exefs", mod), gen, "--name", mod, "--base", base,
                 "--jobs", str(min(jobs, cores))] + h, log=log)
            open(prof_file, "w").write(profile + "\n")
        if not pre:
            print(open(log, encoding="utf-8", errors="replace").read().strip().splitlines()[-1] if os.path.exists(log) else "")

    # ---- shaders ------------------------------------------------------------------------------------------------
    say("shaders (Maxwell -> SPIR-V)")
    summary = os.path.join(G, "spirv", "summary.txt")
    if not os.path.exists(summary) or force("shaders"):
        run([py, "tools/extract_shaders.py", G, "--jobs", str(cores)])
        val = ["--spirv-val", shutil.which("spirv-val")] if shutil.which("spirv-val") else ["--no-val"]
        ensure_harness(False)  # still there (it was, at the tools stage)
        run([dotnet, harness, "--batch", os.path.join(G, "shaders_extracted"), "--out", os.path.join(G, "spirv"),
             "--jobs", str(cores)] + val, log=os.path.join(logs, "spirv.log"), env=env)
    first = open(summary, encoding="utf-8", errors="replace").readline().strip()
    print(first)
    if first.startswith("blocks 0 "):  # nothing was extracted: the game would draw nothing
        os.remove(summary)  # the next run tries again
        fail("no shader was extracted (see the FAIL lines above and the logs in "
             f"{os.path.join(G, 'shaders_extracted')}): the build would draw nothing")

    # ---- fonts --------------------------------------------------------------------------------------------------
    say("fonts (button icons)")
    fonts = os.path.join(G, "fonts")
    os.makedirs(fonts, exist_ok=True)
    # Stand-in for the Switch's button-icon font (type 5), drawn over a host font. The other shared fonts fall back
    # to host fonts (runtime/src/hle_pl.cpp); ACNH ships its own fonts in its RomFS for almost all text.
    if not os.path.exists(os.path.join(fonts, "shared_5.ttf")):
        for f in (r"C:\Windows\Fonts\arial.ttf", "/System/Library/Fonts/Supplemental/Arial Unicode.ttf",
                  "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf",
                  "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf"):
            if os.path.exists(f):
                run([py, "tools/fonts/make_button_font.py", "--base", f, "--out", os.path.join(fonts, "shared_5.ttf")],
                    log=os.path.join(logs, "button_font.log"))
                break
    # ACNH draws its button prompts with its own ParkExt font (Font/ScalableFont.sarc.zs): a copy per controller
    # style and face-button layout, chosen at boot by controls.glyphs (runtime/src/glyphs.cpp). About 13 MB each.
    if not os.path.exists(os.path.join(fonts, "glyphs_xbox", "console", "romfs", "Font", "ScalableFont.sarc.zs")) or force("glyphs"):
        run([py, "tools/make_button_glyphs.py", "--romfs", os.path.join(G, "extract", "romfs"), "--out", fonts],
            log=os.path.join(logs, "glyphs.log"))

    # ---- build --------------------------------------------------------------------------------------------------
    if a.no_build:
        say(f"done: the game is ready for tools/android_install.sh (the desktop build was skipped: --no-build)")
        return
    say(f"build (-j{jobs}; the first build compiles ~5 CPU-hours of code, about {300 // jobs + 10} minutes here)")
    extra = [f"-DNX_GEN_DIR={os.path.join(G, 'gen')}", f"-DNX_X86_LEVEL={x86_level(env)}"]
    if WIN:
        extra.append(f"-DCMAKE_PREFIX_PATH={os.path.join(T, f'SDL3-{SDL3}')};{MOVIE_LIBS}")
    elif MAC:
        # Started from the Finder (the launcher), PATH has no Homebrew: its usual places.
        brew_exe = shutil.which("brew") or next((b for b in ("/opt/homebrew/bin/brew", "/usr/local/bin/brew")
                                                 if os.path.exists(b)), None)
        brew = (subprocess.run([brew_exe, "--prefix"], capture_output=True, text=True).stdout.strip() if brew_exe
                else "") or "/opt/homebrew"
        extra.append(f"-DCMAKE_PREFIX_PATH={brew}")
    build = os.path.join(G, "build")
    # A build configured from another copy of the repository (an earlier release package with the same --out): its
    # cache names that copy's sources and compiler, which CMake refuses. Configured again from this one.
    cache = os.path.join(build, "CMakeCache.txt")
    if os.path.exists(cache):
        with open(cache, encoding="utf-8", errors="replace") as f:
            home = next((l.split("=", 1)[1].strip() for l in f if l.startswith("CMAKE_HOME_DIRECTORY:")), None)
        if home and os.path.normcase(os.path.normpath(home)) != os.path.normcase(os.path.normpath(ROOT)):
            print(f"the build was configured from {home}: configured again from {ROOT}", flush=True)
            os.remove(cache)
            shutil.rmtree(os.path.join(build, "CMakeFiles"), ignore_errors=True)
    run([cmake, "-S", ".", "-B", build, "-G", "Ninja", f"-DCMAKE_MAKE_PROGRAM={ninja}", "-DNX_GAME=acnh",
         "-DCMAKE_BUILD_TYPE=Release", f"-DNX_VULKAN_INCLUDE={os.path.join(vkh, 'include')}"] + cc + extra,
        log=os.path.join(logs, "cmake.log"), env=env)
    run([ninja, "-C", build, f"-j{jobs}", "acnh"], env=env)
    exe = os.path.join(build, "acnh.exe" if WIN else "acnh")
    say(f"done: {exe}   (NX_DATA_ROOT={G})")


if __name__ == "__main__":
    main()
