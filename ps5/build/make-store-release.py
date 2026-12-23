#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Build the RecompStore release of the Pokopia PS5 runtime: PPSA94011.zip, with no game in it.

The store installs this zip; each player adds their own game package, made from their own dump
by the Pokopia PS5 Builder ("Game package for RecompStore"), which the runtime loads at boot
(ps5/game-api). This script needs no dump and runs on a clean checkout (GitHub Actions):

    python ps5/build/make-store-release.py --toolchain toolchain-2.zip --icon icon0.png --out dist
        [--cache cache] [--work work] [--jobs N]

Inputs, all public and pinned: the builder's toolchain pack (--toolchain, a folder or the ZIP), and
the Pokopia PC 0.1.1 and switch2-recomp 0.2.0 downloads (ps5/builder/pipeline.py DOWNLOADS, checked
by SHA-256), for Zig, the nxrecomp headers and the pinned NVN sources.

Outputs in --out: PPSA94011.zip (top folder PPSA94011/) and SHA256SUMS. Before zipping, a guard
fails the build if the title holds anything but the runtime's own files, if any game-derived
generated file is in the build tree, or if the linked runtime carries recompiled game code.
"""
import argparse
import hashlib
import json
import os
import re
import runpy
import shutil
import subprocess
import sys
import tarfile
import urllib.request
import zipfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
TITLE_ID = "PPSA94011"

# The only files a store release may contain (paths inside PPSA94011/).
ALLOWED = {"eboot.bin", "sce_sys/param.json", "sce_sys/icon0.png", "sce_sys/pic0.dds", "sce_sys/pic1.dds",
           "sce_module/libc.prx", "opus-license.txt", "libvpx-license.txt", "LICENSE.txt", "README.txt",
           "framegen/network.fgw", "framegen/LICENSE.md", "splash.qoi",  # MihawkGen frame generation (third_party/mihawkgen)
           "modtopia/3.0.0.toml", "modtopia/2.0.1.toml", "modtopia/LICENSE"}  # Modtopia's mappings for mods (third_party/modtopia)
# The launch backdrop the PS5 fades in while the title starts (ps5/title/store/make-backdrop.py), as pic0 and pic1.
BACKDROP = REPO / "ps5/title/store/pic0.dds"
ALLOWED_DIRS = {"game"}  # created empty: the store's folder setup fills it with the player's package
# Produced from a dump; must never be in the staged sources or the release.
GAME_DERIVED = ["cpu-probe/generated", "loader-probe/generated", "gfx-bridge/generated", "gfx-bridge/sdk-graphics.inc",
                "game-bringup/lift", "sdk-bringup/lift-graphics"]
# Names only recompiled game code defines (nxrecomp module descriptors, lifted functions).
GAME_SYMBOLS = [rb"nxmod_main", rb"nxmod_sdk\b", rb"nxmod_subsdk0", rb"\bf_71[0-9a-f]{8}\b", rb"\bf_75[0-9a-f]{8}\b",
                rb"\bf_77[0-9a-f]{8}\b"]  # (the runtime itself names pokopia_game_exports: it looks it up)


def log(*parts):
    print(*parts, flush=True)


def annotate(title, text):
    """On GitHub Actions, also report a failure as an error annotation (readable without signing in)."""
    if os.environ.get("GITHUB_ACTIONS"):
        body = text[-3500:].replace("%", "%25").replace("\r", "").replace("\n", "%0A")
        print(f"::error title={title}::{body}", flush=True)


def run_logged(cmd, env):
    """Run, echo the output, and on failure raise with its last lines (for the annotation)."""
    tail = []
    with subprocess.Popen(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                          encoding="utf-8", errors="replace") as p:
        for line in p.stdout:
            print(line, end="", flush=True)
            tail = (tail + [line.rstrip()])[-60:]
    if p.returncode:
        raise SystemExit(f"winbuild.py failed (exit {p.returncode}):\n" + "\n".join(tail))


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def fetch(cache, url, digest, name):
    cache.mkdir(parents=True, exist_ok=True)
    path = cache / name
    if path.is_file() and sha256(path) == digest:
        return path
    log(f"downloading {url}")
    tmp = path.with_suffix(path.suffix + ".part")
    with urllib.request.urlopen(url, timeout=120) as r, open(tmp, "wb") as f:
        shutil.copyfileobj(r, f, 1 << 20)
    if sha256(tmp) != digest:
        tmp.unlink()
        raise SystemExit(f"{name}: SHA-256 mismatch")
    os.replace(tmp, path)
    return path


def toolchain_dir(arg, work):
    path = Path(arg).resolve()
    if path.is_dir():
        return path
    dest = work / "toolchain"
    if not (dest / ".complete").exists():
        shutil.rmtree(dest, ignore_errors=True)
        with zipfile.ZipFile(path) as z:
            z.extractall(dest)
        (dest / ".complete").write_text("ok\n")
    # the pack may hold one top folder
    inner = [d for d in dest.iterdir() if d.is_dir()]
    return dest if (dest / "sdk").is_dir() or len(inner) != 1 else inner[0]


def stage_source(work, toolchain, upstream_tar):
    """The runtime's sources only: the builder's source-files.txt list (which already leaves out every
    dump-derived file), the store title metadata, and the pinned third-party trees."""
    src = work / "src"
    shutil.rmtree(src, ignore_errors=True)
    files = [l for l in (REPO / "ps5/builder/source-files.txt").read_text(encoding="utf-8").splitlines() if l]
    files += ["ps5/title/param-store.json", "ps5/game-api/game_loader.c"]
    for rel in files:
        dest = src / rel
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(REPO / rel, dest)
    with tarfile.open(upstream_tar) as t:
        t.extractall(src / "upstream", filter="data")
    opus = src / "upstream/opus-1.6.1"
    shutil.copytree(toolchain / "opus/include", opus / "include")
    shutil.copy2(toolchain / "opus/COPYING", opus / "COPYING")
    return src


def guard(src, build, title):
    problems = []
    for rel in GAME_DERIVED:
        if (src / rel).exists():
            problems.append(f"game-derived input in the build tree: {rel}")
    for path in title.rglob("*"):
        rel = path.relative_to(title).as_posix()
        if path.is_file() and rel not in ALLOWED:
            problems.append(f"file not allowed in the store release: {rel}")
        if path.is_dir() and rel not in ALLOWED_DIRS and not any(a.startswith(rel + "/") for a in ALLOWED):
            problems.append(f"folder not allowed in the store release: {rel}")
        if path.is_dir() and rel in ALLOWED_DIRS and any(path.iterdir()):
            problems.append(f"{rel}/ must be empty in the store release")
    elf = (build / "pokopia.elf").read_bytes()
    for pattern in GAME_SYMBOLS:
        m = re.search(pattern, elf)
        if m:
            problems.append(f"the linked runtime contains recompiled game code ({m.group().decode()})")
    size = (title / "eboot.bin").stat().st_size
    if size > 64 << 20:
        problems.append(f"eboot.bin is {size >> 20} MB; the runtime alone is about 25 MB")
    if problems:
        raise SystemExit("store release guard failed:\n  " + "\n  ".join(problems))
    log("guard: only runtime files, no game code or data")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--toolchain", required=True, help="the builder toolchain pack: a folder or toolchain-<n>.zip")
    ap.add_argument("--icon", required=True, help="sce_sys/icon0.png for the store title (512x512 PNG, our own art)")
    ap.add_argument("--out", required=True)
    ap.add_argument("--cache", default=None)
    ap.add_argument("--work", default=None)
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    a = ap.parse_args()
    out = Path(a.out).resolve()
    work = Path(a.work).resolve() if a.work else out / "work"
    cache = Path(a.cache).resolve() if a.cache else work / "cache"
    work.mkdir(parents=True, exist_ok=True)

    pinned = runpy.run_path(str(REPO / "ps5/builder/pipeline.py"))
    downloads, wanted = pinned["DOWNLOADS"], pinned["wanted_recomp_file"]
    toolchain = toolchain_dir(a.toolchain, work)
    recomp = cache / "PokopiaRecomp-0.1.1"
    if not (recomp / ".complete").exists():
        archive = fetch(cache, *downloads["recomp"])
        shutil.rmtree(recomp, ignore_errors=True)
        with zipfile.ZipFile(archive) as z:
            for member in z.infolist():
                if wanted(member.filename):
                    z.extract(member, cache)
        (recomp / ".complete").write_text("ok\n")
    upstream_tar = fetch(cache, *downloads["upstream"])

    src = stage_source(work, toolchain, upstream_tar)
    t = toolchain
    config = {
        "zig": str(recomp / "tools/build/zig/zig.exe"), "recomp_include": str(recomp / "tools/build/recomp/include"),
        "sdk": str(t / "sdk"), "radv_archive": str(t / "radv/libvulkan_radeon.ps5.a"),
        "radv_include": str(t / "radv/include"), "vk_native": str(t / "vk/native"),
        "vk_unwind_script": str(t / "vk/ps5-pie-unwind.ld"), "vk_libc_prx": str(t / "vk/libc.prx"),
        "vk_stubs": str(t / "vk/stubs"), "radv_local_map": str(t / "radv-platform-local.map"),
        "link_recipe": str(t / "link-recipe.json"), "builtins": str(t / "libclang_rt.builtins-x86_64.a"),
        "opus_lib": str(t / "opus/libopus.a"), "native_tool": str(t / "ps5-native-tool.exe"),
        "icon": str(Path(a.icon).resolve()), "work": str(work / "build"), "out": str(work / "out"),
    }
    cfg = work / "winbuild.json"
    cfg.write_text(json.dumps(config, indent=1), encoding="utf-8")
    env = dict(os.environ, ZIG_GLOBAL_CACHE_DIR=str(work / "zig-cache"), ZIG_LOCAL_CACHE_DIR=str(work / "zig-cache"))
    run_logged([sys.executable, str(src / "ps5/build/winbuild.py"), "--config", str(cfg), "--jobs", str(a.jobs),
                "--only", "store-runtime"], env)

    title = work / "out" / TITLE_ID
    if BACKDROP.is_file():
        for name in ("pic0.dds", "pic1.dds"):
            shutil.copyfile(BACKDROP, title / "sce_sys" / name)
    guard(src, work / "build", title)
    out.mkdir(parents=True, exist_ok=True)
    archive = out / f"{TITLE_ID}.zip"
    tmp = archive.with_suffix(".zip.part")
    with zipfile.ZipFile(tmp, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        z.write(title, TITLE_ID)
        for path in sorted(title.rglob("*")):
            z.write(path, f"{TITLE_ID}/{path.relative_to(title).as_posix()}")
    os.replace(tmp, archive)
    (out / "SHA256SUMS").write_text(f"{sha256(archive)}  {archive.name}\n", encoding="ascii")
    log(f"{archive} ({archive.stat().st_size >> 20} MB)")


if __name__ == "__main__":
    try:
        main()
    except SystemExit as e:
        if e.code not in (None, 0):
            annotate("store release", str(e.code))
        raise
    except Exception as e:
        import traceback
        annotate("store release", f"{type(e).__name__}: {e}\n{traceback.format_exc()}")
        raise
