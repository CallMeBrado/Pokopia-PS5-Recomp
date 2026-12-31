#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Build the Pokopia PS5 title natively on Windows (no WSL).

Mirrors compile-runtime.sh, compile-game.sh and link-title.sh with Zig's
bundled clang and lld (`zig clang -target x86_64-sie-ps5`, `zig ld.lld`) and a
Windows build of PS5_Vulkan's ps5-native-tool. The game-derived inputs (the
lifted modules, rtld, the module images and the shader cache) come from the
user's own dump; nothing of the game is part of this script.

    python winbuild.py --config winbuild.json [--jobs N] [--only runtime|game|link] [--split]

--split builds the RecompStore layout instead of one title: a runtime-only title
(ps5/title/param-store.json, no game code or data) and a game package
(out/PokopiaGamePackage: pokopia-game.json plus a <package-id>/ folder with
pokopia-game.elf, modules/ and shaders/) that the runtime loads at boot
(ps5/game-api). Without --split the output is the usual single title.

The config names the toolchain and input folders (see DEFAULT_CONFIG).
"""
import argparse
import datetime
import hashlib
import concurrent.futures
import json
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]

DEFAULT_CONFIG = {
    "zig": "zig.exe",                      # Zig 0.17 (clang 22, lld 22)
    "recomp_include": "recomp/include",    # Pokopia Recomp's nxrecomp headers
    "sdk": "sdk",                          # PS5 payload SDK: target/ and ldscripts/
    "radv_archive": "radv/libvulkan_radeon.ps5.a",
    "radv_include": "radv/include",
    "vk_native": "vk/native",              # PS5_Vulkan tooling/native (app_crt, maps, ldscripts)
    "vk_unwind_script": "vk/ps5-pie-unwind.ld",
    "vk_libc_prx": "vk/libc.prx",
    "vk_stubs": "vk/stubs",                # agc_canary_link_stub.c, agc_driver_canary_link_stub.c
    "radv_local_map": "radv-platform-local.map",
    "link_recipe": "link-recipe.json",     # radv_link_recipe's flags (tools/radv-link.sh)
    "builtins": "libclang_rt.builtins-x86_64.a",
    "opus_lib": "libopus.a",
    "native_tool": "ps5-native-tool.exe",
    "lift": {"main": "lift/main", "sdk": "lift/sdk", "subsdk0": "lift/subsdk0"},
    "rtld_dir": "generated/rtld",          # rtld_7700000000.c, lift-7700000000/funcs.h, ...
    "modules_dir": "generated/modules",    # main.bin sdk.bin subsdk0.bin rtld.bin
    "shader_cache": "shaders",             # shaders.spvpack + results.tsv
    "icon": "",                            # sce_sys/icon0.png (512x512 PNG); default assets/icon0.png
    "work": "work",
    "out": "out",
}

GAME_MODULES = {"main": "7100000000", "sdk": "7500000000", "subsdk0": "7600000000"}   # the addresses they were lifted at


class Fail(Exception):
    pass


def link_or_copy(source, dest):
    """A hard link when source and dest share an NTFS volume (the shader pack is GBs), else a copy."""
    try:
        os.link(source, dest)
    except OSError:
        shutil.copy2(source, dest)


def log(*parts):
    print(time.strftime("%H:%M:%S"), *parts, flush=True)


def depfile_inputs(depfile):
    """Paths in a clang depfile (make syntax: 'obj: a b \\\n c', spaces escaped as '\\ ')."""
    text = depfile.read_text(encoding="utf-8", errors="replace").replace("\\\r\n", " ").replace("\\\n", " ")
    text = text.split(":", 1)[1] if text.startswith("obj:") else text
    paths, current, i = [], [], 0
    while i < len(text):
        c = text[i]
        if c == "\\" and i + 1 < len(text) and text[i + 1] == " ":
            current.append(" ")
            i += 2
            continue
        if c.isspace():
            if current:
                paths.append("".join(current))
                current = []
        else:
            current.append(c)
        i += 1
    if current:
        paths.append("".join(current))
    return paths


def up_to_date(source, obj):
    """The object exists and is newer than its source and, when a depfile exists, every input it lists."""
    if not obj.exists():
        return False
    built = obj.stat().st_mtime
    if source.stat().st_mtime > built:
        return False
    depfile = obj.with_suffix(".d")
    if not depfile.exists():
        return True   # built before depfiles existed: source mtime only, as before
    for path in depfile_inputs(depfile):
        try:
            if os.stat(path).st_mtime > built:
                return False
        except OSError:
            return False  # an input moved or vanished: rebuild
    return True


class Build:
    def __init__(self, config_path, jobs, split=False):
        self.split = split
        base = Path(config_path).resolve().parent
        raw = dict(DEFAULT_CONFIG)
        raw.update(json.loads(Path(config_path).read_text(encoding="utf-8")))
        self.cfg = {}
        for key, value in raw.items():
            if key in ("game_version", "lift_patches"):   # plain values, not paths
                self.cfg[key] = value
            elif value == "":
                self.cfg[key] = None
            elif isinstance(value, dict):
                self.cfg[key] = {k: (base / v).resolve() for k, v in value.items()}
            else:
                self.cfg[key] = (base / value).resolve()
        self.jobs = jobs
        self.work = self.cfg["work"]
        self.work.mkdir(parents=True, exist_ok=True)
        self.zig = str(self.cfg["zig"])
        sdk = self.cfg["sdk"]
        # tooling/prospero-clang18
        # Zig keeps clang's own headers (intrinsics, stddef...) in lib/include.
        self.clang = [self.zig, "clang", "-resource-dir", str(Path(self.zig).parent / "lib"),
                      "-target", "x86_64-sie-ps5", "-fvisibility-nodllstorageclass=default",
                      "-isysroot", str(sdk), "-isystem", str(sdk / "target/include/c++/v1"),
                      "-isystem", str(sdk / "target/include"), "-fno-stack-protector", "-fno-plt",
                      "-femulated-tls", "-fdenormal-fp-math=ieee"]

    # --- helpers -----------------------------------------------------------------
    def run(self, args, what, attempts=1):
        for attempt in range(1, attempts + 1):
            result = subprocess.run(args, capture_output=True, text=True, errors="replace")
            if not result.returncode:
                return result
            code = result.returncode & 0xFFFFFFFF
            output = (result.stdout + result.stderr)[-4000:]
            if attempt < attempts:
                log(f"{what} failed (exit {code:#x}), trying again ({attempt} of {attempts})")
        raise Fail(f"{what} failed (exit {code:#x}):\n{output}")

    def compile_all(self, units, label):
        """units: list of (source, object, flags). Skips objects newer than their source."""
        todo = [u for u in units if not up_to_date(u[0], u[1])]
        log(f"{label}: {len(units)} units, {len(todo)} to compile, {self.jobs} jobs")
        failed = []

        def one(unit):
            source, obj, flags = unit
            obj.parent.mkdir(parents=True, exist_ok=True)
            tmp = obj.with_suffix(".o.tmp")
            # -MMD: the .d file lists every header the unit includes, so a header change
            # (e.g. ps5/game-api/pokopia_game_api.h) recompiles its users next time.
            result = subprocess.run(self.clang + flags + ["-MMD", "-MF", str(obj.with_suffix(".d")),
                                                          "-MT", "obj", "-c", str(source), "-o", str(tmp)],
                                    capture_output=True, text=True, errors="replace")
            if result.returncode:
                return source, (result.stdout + result.stderr)[-3000:]
            os.replace(tmp, obj)
            return source, None

        done = 0
        with concurrent.futures.ThreadPoolExecutor(self.jobs) as pool:
            for source, error in pool.map(one, todo):
                done += 1
                if error:
                    failed.append((source, error))
                if done % 20 == 0 or done == len(todo):
                    log(f"{label}: {done}/{len(todo)}")
        if failed:
            source, error = failed[0]
            raise Fail(f"{label}: {len(failed)} units failed; first {source}:\n{error}")

    def archive(self, objects, path):
        tmp = path.with_suffix(".a.tmp")
        if tmp.exists():
            tmp.unlink()
        rsp = path.with_suffix(".rsp")
        rsp.write_text("\n".join(f'"{o.as_posix()}"' for o in objects), encoding="utf-8")
        self.run([self.zig, "ar", "rcs", str(tmp), f"@{rsp}"], f"archive {path.name}")
        os.replace(tmp, path)

    # --- runtime -----------------------------------------------------------------
    def runtime_sources(self):
        text = (REPO / "ps5/build/compile-runtime.sh").read_text(encoding="utf-8")
        def array(name):
            body = re.search(name + r"=\(\s*(.*?)\n\)", text, re.S).group(1)
            items = []
            for token in re.findall(r'"[^"]*"|\S+', body):
                token = token.strip('"').replace("$PINNED", str(REPO / "upstream/switch2-recomp-0.2.0"))
                items.append(Path(token) if os.path.isabs(token) else REPO / token)
            return items
        return array("c_sources"), array("cpp_sources")

    def ps5_flags(self):
        c = self.cfg
        arch = ["-march=znver2", "-O2", "-fPIC", "-funwind-tables", "-ffunction-sections", "-fdata-sections"]
        defs = ["-D__ORBIS__", "-D__PROSPERO__", "-D_BSD_SOURCE=1", "-D_XOPEN_SOURCE=700", "-DPOKOPIA_GUEST_PROBE",
                "-DPOKOPIA_LOADER_PROBE", "-DPOKOPIA_BOOT_PROBE", "-DPOKOPIA_BOOT_GAME", "-DPOKOPIA_GFX",
                "-DPOKOPIA_AUDIO_OUT", "-DPOKOPIA_HWOPUS", "-DPOKOPIA_GAME_BOOT=65",
                "-DPOKOPIA_VK_MEMORY_TRACE"]
        if self.split:
            defs.append("-DPOKOPIA_GAME_MODULE")
        # The port version in the anonymous reports (gfx-bridge/telemetry.c).
        version_file = REPO / "ps5/builder/VERSION"
        if version_file.is_file():
            defs.append('-DPOKOPIA_PORT_VERSION="%s"' % version_file.read_text(encoding="ascii").strip())
        incs = ["-I", str(REPO / "ps5/compat/include"), "-I", str(c["recomp_include"]), "-I", str(REPO / "loader-probe"),
                "-I", str(REPO / "horizon"), "-I", str(REPO / "boot"), "-I", str(REPO / "upstream/opus-1.6.1/include"),
                "-I", str(REPO / "third_party/libvpx/include"), "-I", str(REPO / "third_party/pokopia-coop"), "-I", str(REPO / "third_party/modtopia/sdk/include"),
                "-isystem", str(c["radv_include"])]
        return arch, defs, incs

    def build_runtime(self):
        c_sources, cpp_sources = self.runtime_sources()
        if self.split:
            c_sources.append(REPO / "ps5/game-api/game_loader.c")
        arch, defs, incs = self.ps5_flags()
        pinned = REPO / "upstream/switch2-recomp-0.2.0"
        cpp_incs = ["-I", str(REPO / "gfx-bridge/nvn-layout-include"), "-I", str(REPO / "third_party/mihawkgen/include"), "-I", str(pinned / "runtime/include"),
                    "-I", str(pinned / "runtime/src/gfx/nvn"), "-I", str(pinned / "runtime/src/gfx/nvn/third_party"),
                    "-I", str(pinned / "tools/tiling/include")]
        obj = self.runtime_obj()
        units = [(s, obj / (s.stem + ".o"), ["-std=gnu11"] + arch + defs + incs + ["-I", str(REPO / "ps5/compat/vkloader")])
                 for s in c_sources]
        # 1.5.0: Windows mods (gfx-bridge/mod_pe.c) call and are called the Microsoft way (ms_abi), which the PS5
        # target does not offer: that file is compiled for plain FreeBSD x86-64 (the same System V ELF objects)
        units = [(s, o, f + (["-target", "x86_64-pc-freebsd12", "-D__PROSPERO__=1"] if s.name == "mod_pe.c" else []))
                 for s, o, f in units]
        units += [(s, obj / (s.stem + ".o"), ["-std=c++20", "-fno-exceptions", "-fno-rtti"] + arch + defs + incs + cpp_incs)
                  for s in cpp_sources]
        self.compile_all(units, "runtime")
        native = self.cfg["vk_native"]
        app = [(native / "app_crt.cpp", self.work / "obj/app_crt.o"),
               (native / "app_cpp_runtime.cpp", self.work / "obj/app_cpp_runtime.o")]
        self.compile_all([(s, o, ["-std=c++20", "-O2", "-fno-exceptions", "-fno-rtti", "-ffunction-sections",
                                   "-fdata-sections"]) for s, o in app], "app runtime")
        stubs = self.work / "stubs"
        stubs.mkdir(parents=True, exist_ok=True)
        for name, source in (("libSceAgc", "agc_canary_link_stub.c"), ("libSceAgcDriver", "agc_driver_canary_link_stub.c")):
            o = self.work / f"obj/{name}_stub.o"
            self.compile_all([(self.cfg["vk_stubs"] / source, o, ["-std=c11", "-O2", "-fPIC"])], name)
            self.run([self.zig, "ld.lld", "-m", "elf_x86_64", "--shared", "-soname", f"{name}.prx",
                      "-o", str(stubs / f"{name}.so"), str(o)], f"{name} stub")
        # 1.3.6: the Media Gallery export (horizon/ngc.c), not among the SDK's stub libraries
        o = self.work / "obj/libSceContentExport_stub.o"
        self.compile_all([(REPO / "ps5/compat/content_export_stub.c", o, ["-std=c11", "-O2", "-fPIC"])],
                         "libSceContentExport")
        self.run([self.zig, "ld.lld", "-m", "elf_x86_64", "--shared", "-soname", "libSceContentExport.prx",
                  "-o", str(stubs / "libSceContentExport.so"), str(o)], "libSceContentExport stub")

    def runtime_obj(self):
        """Split runtimes compile with POKOPIA_GAME_MODULE, so they keep their own objects."""
        return self.work / ("obj/runtime-split" if self.split else "obj/runtime")

    # --- game modules ------------------------------------------------------------
    def build_game(self):
        # 128-bit vectors: the game has no wider ones, and 256-bit code costs a vzeroupper before every call. Capture tracking:
        # the compiler gives up on a pointer with over 100 uses, and the Ctx has more in many of the game's functions.
        flags = ["-std=c++20", "-march=znver2", "-mcx16", "-O2", "-fPIC", "-fno-exceptions", "-fno-rtti",
                 "-ffp-contract=off", "-ffunction-sections", "-fdata-sections", "-mprefer-vector-width=128",
                 "-mllvm", "-capture-tracking-max-uses-to-explore=1000000", "-Wno-ignored-attributes"]
        prepared = {}

        def headers(include):
            """The prepared copy of a recompiler's headers (packed vector helpers and more). The copy's folder name hashes its
            contents and the flags, so a change rebuilds everything into a new object folder."""
            if include not in prepared:
                result = self.run([sys.executable, "-B", str(HERE / "prepare-packed-floats.py"), str(include / "nxrecomp"),
                                   str(self.work / "packed-float32")] + flags, "recomp headers")
                prepared[include] = Path(result.stdout.strip().splitlines()[-1])
            return prepared[include]

        for name, lift in self.cfg["lift"].items():
            if not lift.is_dir():
                raise Fail(f"missing lifted module {name}: {lift}")
            # Game 3.0.0's main (Recompia's lifter): its own recomp headers, and none of the 2.0.1 lift patches.
            v3_main = name == "main" and "main_include" in self.cfg
            packed = headers(self.cfg["main_include"] if v3_main else self.cfg["recomp_include"])
            obj = packed / f"obj-{name}"
            if name == "main" and self.cfg.get("lift_patches", True):
                self.run([sys.executable, str(HERE / "patch-lift.py"), str(lift), str(obj / "c_112.o")], "patch-lift")
            elif v3_main:   # the frame cap and native inflate, at their 3.0.0 places
                self.run([sys.executable, str(HERE / "patch-lift.py"), "--game", "300", str(lift),
                          str(obj / "{inflate}.o")], "patch-lift")
            sources = sorted(lift.glob("c_*.cpp"))
            units = []
            for source in sorted(lift.glob("*.cpp")):
                if source in sources:   # the small file that is compiled in place of the unit
                    source = packed / f"units-{name}" / source.name
                units.append((source, obj / (source.stem + ".o"), ["-I", str(packed / "include")] + flags))
            self.wrap_units(name, sources, packed / f"units-{name}")
            self.compile_all(units, f"game {name}")
            self.archive([u[1] for u in units], self.work / f"libpokopia-{name}-ps5.a")
        self.build_glue()

    def wrap_units(self, name, sources, folder):
        """The small files that are compiled in place of the game's units, see game_units.py."""
        result = subprocess.run([sys.executable, "-B", "-X", "utf8", str(HERE / "game_units.py"), name,
                                 str(self.cfg["modules_dir"] / f"{name}.bin"), GAME_MODULES[name], str(folder)],
                                input="\n".join(map(str, sources)), capture_output=True, encoding="utf-8", errors="replace")
        if result.returncode:
            raise Fail(f"preparing the units of {name}: {(result.stdout + result.stderr)[-2000:]}")
        for line in result.stdout.splitlines():
            log(line)

    def version_define(self):
        """The game version the module reports (game_exports.cpp POKOPIA_GAME_VERSION)."""
        return '-DPOKOPIA_GAME_VERSION="%s"' % self.cfg.get("game_version", "2.0.1 (655360)")

    def build_glue(self):
        """compile-game.sh's glue: the game side of ps5/game-api and the recompiled rtld."""
        arch, defs, incs = self.ps5_flags()
        obj = self.work / "obj/game-glue"
        units = [(REPO / "ps5/game-api/game_exports.cpp", obj / "game_exports.o",
                  ["-std=c++20", "-fno-exceptions", "-fno-rtti", self.version_define()] + arch
                  + ["-I", str(self.cfg["recomp_include"])]),
                 (REPO / "cpu-probe/generated/rtld_7700000000.c", obj / "rtld_7700000000.o",
                  ["-std=gnu11"] + arch + defs + incs)]
        self.compile_all(units, "game glue")
        self.archive([u[1] for u in units], self.work / "libpokopia-glue-ps5.a")

    # --- link and title ------------------------------------------------------------
    def link(self):
        c = self.cfg
        recipe = json.loads(c["link_recipe"].read_text(encoding="utf-8"))
        sdk = c["sdk"]
        def remap(arg):
            arg = arg.replace(recipe["sdk"], str(sdk).replace("\\", "/"))
            arg = arg.replace(recipe["archive"], str(c["radv_archive"]).replace("\\", "/"))
            arg = re.sub(r"/[^ ]*/build/radv-platform-local\.map", str(c["radv_local_map"]).replace("\\", "/"), arg)
            arg = re.sub(r"/[^ ]*/libclang_rt\.builtins-x86_64\.a", str(c["builtins"]).replace("\\", "/"), arg)
            arg = arg.replace(recipe["vk"] + "/tooling/psbc/ps5-pie-unwind.ld", str(c["vk_unwind_script"]).replace("\\", "/"))
            arg = arg.replace(recipe["vk"] + "/tooling/native", str(c["vk_native"]).replace("\\", "/"))
            return arg
        script = [remap(a) for a in recipe["script"]]
        inputs = [remap(a) for a in recipe["inputs"]]
        flags = [remap(a) for a in recipe["flags"]]
        stub_sos = sorted((sdk / "target/lib").glob("*.so"))
        # rtld_7700000000.o moved to the game glue; a copy left by an older build must not link twice.
        objs = sorted(o for o in self.runtime_obj().glob("*.o") if o.stem != "rtld_7700000000")
        game_libs = [] if self.split else [self.work / f"libpokopia-{n}-ps5.a" for n in ("glue", "sdk", "main", "subsdk0")]
        args = (["-m", "elf_x86_64", "-pie", "--eh-frame-hdr", "-z", "max-page-size=0x4000", "-mllvm", "-emulated-tls"]
                + script + ["--eh-frame-hdr"] + flags
                + ["--version-script", str(c["vk_native"] / "app-symbols.map"), "--exclude-libs=ALL", "-e", "_start",
                   "-o", str(self.work / "pokopia.elf")]
                # 1.5.1: the data folder can be the title's own (gfx-bridge/data_root.c); as in link-title.sh
                + [f"--wrap={f}" for f in ("fopen open mkdir rename remove unlink rmdir stat chmod truncate realpath"
                      # the C heap's memory reserve (gfx-bridge/orbis_memory.c)
                      " ps5p_heap_map").split()] + [
                   str(self.work / "obj/app_crt.o"), str(self.work / "obj/app_cpp_runtime.o")]
                + [str(o) for o in objs]
                + [str(self.work / "stubs/libSceAgc.so"), str(self.work / "stubs/libSceAgcDriver.so"),
                   str(self.work / "stubs/libSceContentExport.so"), "--start-group"]
                + [str(l) for l in game_libs] + [str(c["opus_lib"]), str(REPO / "third_party/libvpx/libvpx.ps5.a"), "--end-group"]
                + inputs + ["--as-needed"] + [str(s) for s in stub_sos] + ["--hash-style=gnu"])
        rsp = self.work / "link.rsp"
        rsp.write_text("\n".join('"' + a.replace("\\", "/") + '"' for a in args), encoding="utf-8")
        log("linking")
        self.run([self.zig, "ld.lld", f"@{rsp}"], "link")
        tool = str(c["native_tool"])
        self.run([tool, "link", "--in", str(self.work / "pokopia.elf"), "--out", str(self.work / "eboot.elf"),
                  "--stub-dir", str(sdk / "target/lib"), "--stub", str(self.work / "stubs/libSceAgc.so"),
                  "--stub", str(self.work / "stubs/libSceAgcDriver.so"),
                  "--stub", str(self.work / "stubs/libSceContentExport.so"), "--module-sdk", "0x02000009",
                  "--companion-sdk", "0x08050001", "--file-name", "eboot.elf"], "module conversion")

    def title(self):
        c = self.cfg
        param = json.loads((REPO / "ps5/title/param.json").read_text(encoding="utf-8"))
        out = c["out"] / param["titleId"]
        if out.exists():
            shutil.rmtree(out)
        for sub in ("sce_sys", "sce_module", "modules", "shaders"):
            (out / sub).mkdir(parents=True)
        self.run([str(c["native_tool"]), "self", "--sign", "--in", str(self.work / "eboot.elf"),
                  "--out", str(out / "eboot.bin"), "--magic", "0x1D3D154F"], "signing")
        shutil.copy2(REPO / "ps5/title/param.json", out / "sce_sys/param.json")
        shutil.copy2(c["icon"] or REPO / "assets/icon0.png", out / "sce_sys/icon0.png")
        shutil.copy2(c["vk_libc_prx"], out / "sce_module/libc.prx")
        for module in ("main", "sdk", "subsdk0", "rtld"):
            shutil.copy2(c["modules_dir"] / f"{module}.bin", out / "modules" / f"{module}.bin")
        for name in ("shaders.spvpack", "results.tsv"):
            link_or_copy(c["shader_cache"] / name, out / "shaders" / name)
        shutil.copy2(REPO / "upstream/opus-1.6.1/COPYING", out / "opus-license.txt")
        shutil.copy2(REPO / "third_party/libvpx/LICENSE", out / "libvpx-license.txt")
        self.run([str(c["native_tool"]), "self", "--inspect", "--file", str(out / "eboot.bin")], "inspect")
        log(f"title: {out}")
        return out

    # --- RecompStore layout (--split) ----------------------------------------------
    def title_runtime(self):
        """The runtime-only title: what the store installs. Nothing from the dump."""
        c = self.cfg
        param_path = REPO / "ps5/title/param-store.json"
        param = json.loads(param_path.read_text(encoding="utf-8"))
        out = c["out"] / param["titleId"]
        if out.exists():
            shutil.rmtree(out)
        for sub in ("sce_sys", "sce_module", "game"):
            (out / sub).mkdir(parents=True)
        self.run([str(c["native_tool"]), "self", "--sign", "--in", str(self.work / "eboot.elf"),
                  "--out", str(out / "eboot.bin"), "--magic", "0x1D3D154F"], "signing")
        shutil.copy2(param_path, out / "sce_sys/param.json")
        if c["icon"]:
            shutil.copy2(c["icon"], out / "sce_sys/icon0.png")
        shutil.copy2(c["vk_libc_prx"], out / "sce_module/libc.prx")
        shutil.copy2(REPO / "upstream/opus-1.6.1/COPYING", out / "opus-license.txt")
        shutil.copy2(REPO / "third_party/libvpx/LICENSE", out / "libvpx-license.txt")
        # 1.3.3: MihawkGen's trained weights for frame generation (live_present.c reads /app0/framegen/network.fgw)
        (out / "framegen").mkdir()
        shutil.copy2(REPO / "third_party/mihawkgen/models/network.fgw", out / "framegen/network.fgw")
        shutil.copy2(REPO / "third_party/mihawkgen/LICENSE.md", out / "framegen/LICENSE.md")
        # 1.5.0: Modtopia's names for game 3.0.0's and 2.0.1's functions (gfx-bridge/mods.c: /app0/modtopia/<game>.toml)
        (out / "modtopia").mkdir()
        shutil.copy2(REPO / "third_party/modtopia/mappings/3.0.0.toml", out / "modtopia/3.0.0.toml")
        shutil.copy2(REPO / "third_party/modtopia/mappings/2.0.1.toml", out / "modtopia/2.0.1.toml")
        shutil.copy2(REPO / "third_party/modtopia/LICENSE", out / "modtopia/LICENSE")
        # 1.3.4: the 4K launch splash (gfx-bridge/splash.c reads /app0/splash.qoi first)
        shutil.copy2(REPO / "ps5/title/splash/splash.qoi", out / "splash.qoi")
        self.run([str(c["native_tool"]), "self", "--inspect", "--file", str(out / "eboot.bin")], "inspect")
        log(f"runtime title: {out}")
        return out

    def game_package(self):
        """The game package: the recompiled game as a loadable module, plus the dump-derived
        assets. Private to the player; the store copies it into the title's game/ folder."""
        c = self.cfg
        arch, defs, incs = self.ps5_flags()
        obj = self.work / "obj/game-module"
        units = [(REPO / "ps5/game-api/game_exports.cpp", obj / "game_exports.o",
                  ["-std=c++20", "-fno-exceptions", "-fno-rtti", "-DPOKOPIA_GAME_MODULE", self.version_define()] + arch
                  + ["-I", str(c["recomp_include"])]),
                 (REPO / "cpu-probe/generated/rtld_7700000000.c", obj / "rtld_7700000000.o",
                  ["-std=gnu11"] + arch + defs + incs)]
        self.compile_all(units, "game module glue")
        exports_map = obj / "exports.map"
        exports_map.write_text("{ global: pokopia_game_exports; local: *; };\n", encoding="utf-8")
        elf = self.work / "pokopia-game.elf"
        game_libs = [self.work / f"libpokopia-{n}-ps5.a" for n in ("sdk", "main", "subsdk0")]
        # Each segment gets its own page protection in game_loader.c, hence
        # separate-loadable-segments; only pokopia_game_exports is exported.
        args = (["-m", "elf_x86_64", "-shared", "-Bsymbolic", "--hash-style=both", "-z", "max-page-size=0x4000",
                 "-z", "separate-loadable-segments", "-z", "now", "-z", "noexecstack", "--gc-sections",
                 "--version-script", str(exports_map), "-u", "pokopia_game_exports", "-o", str(elf)]
                + [str(u[1]) for u in units] + ["--start-group"] + [str(l) for l in game_libs] + ["--end-group"])
        rsp = self.work / "game-module.rsp"
        rsp.write_text("\n".join('"' + a.replace("\\", "/") + '"' for a in args), encoding="utf-8")
        log("linking game module")
        self.run([self.zig, "ld.lld", f"@{rsp}"], "game module link")
        digest = hashlib.sha256(elf.read_bytes()).hexdigest()
        built = datetime.datetime.now()
        package_id = built.strftime("%Y%m%d-%H%M%S-") + digest[:8]
        root = c["out"] / "PokopiaGamePackage"
        if root.exists():
            shutil.rmtree(root)
        folder = root / package_id
        (folder / "modules").mkdir(parents=True)
        (folder / "shaders").mkdir()
        shutil.copy2(elf, folder / "pokopia-game.elf")
        for module in ("main", "sdk", "subsdk0", "rtld"):
            shutil.copy2(c["modules_dir"] / f"{module}.bin", folder / "modules" / f"{module}.bin")
        for name in ("shaders.spvpack", "results.tsv"):
            link_or_copy(c["shader_cache"] / name, folder / "shaders" / name)
        api = re.search(r"#define POKOPIA_GAME_API_VERSION (\d+)u",
                        (REPO / "ps5/game-api/pokopia_game_api.h").read_text(encoding="utf-8")).group(1)
        marker = {"format": 1, "api": int(api), "package": package_id, "game_version": self.cfg.get("game_version", "2.0.1 (655360)"),
                  "built": built.isoformat(timespec="seconds"), "module_sha256": digest}
        # The store's folder setup looks for this file at the top of the folder the player picks.
        (root / "pokopia-game.json").write_text(json.dumps(marker, indent=1) + "\n", encoding="utf-8")
        (folder / "package.json").write_text(json.dumps(marker, indent=1) + "\n", encoding="utf-8")
        log(f"game package: {folder} ({elf.stat().st_size >> 20} MB module)")
        return folder


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--config", required=True)
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    ap.add_argument("--only", choices=("runtime", "game", "link", "package", "store-runtime"),
                    help="package: only the game archives and the RecompStore game package; "
                         "store-runtime: only the runtime-only RecompStore title (needs no dump)")
    ap.add_argument("--split", action="store_true", help="runtime-only title + game package (RecompStore)")
    a = ap.parse_args()
    b = Build(a.config, a.jobs, a.split or a.only == "store-runtime")
    try:
        if a.only == "store-runtime":
            b.build_runtime()
            b.link()
            b.title_runtime()
            return 0
        if a.only == "package":
            b.build_game()
            b.game_package()
            return 0
        if a.only in (None, "runtime"):
            b.build_runtime()
        if a.only in (None, "game"):
            b.build_game()
        if a.only in (None, "link"):
            b.link()
            if a.split:
                b.title_runtime()
                b.game_package()
            else:
                b.title()
    except Fail as e:
        print("ERROR:", e, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
