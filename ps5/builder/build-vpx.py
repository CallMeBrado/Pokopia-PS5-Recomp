"""Builds libvpx (the open-source VP9 decoder, BSD-3-Clause) for the PS5 on Windows.

    python build-vpx.py --src <libvpx-1.17.0> --sdk <toolchain/sdk> --zig <zig.exe> --nasm <nasm.exe>
                        --bash <Git's bash.exe> --out <folder>

This made third_party/libvpx (<out>/libvpx.a, include/, LICENSE, PATENTS). Decoder only: no encoder, no VP8, no
high bit depth.
"""
import argparse
import concurrent.futures
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

CONFIGURE = ["--target=x86_64-linux-gcc", "--as=nasm", "--disable-vp8", "--disable-vp9-encoder", "--enable-vp9-decoder",
             "--disable-examples", "--disable-tools", "--disable-docs", "--disable-unit-tests", "--disable-webm-io",
             "--disable-libyuv", "--disable-avx512", "--disable-vp9-highbitdepth", "--disable-postproc",
             "--disable-vp9-postproc", "--enable-pic", "--enable-multithread", "--enable-runtime-cpu-detect"]

READELF = r'''import struct, sys
d = open(sys.argv[-1], "rb").read()
off, = struct.unpack_from("<Q", d, 40)
n, names = struct.unpack_from("<HH", d, 60)
s = [struct.unpack_from("<IIQQQQIIQQ", d, off + 64 * i) for i in range(n)]
for x in s:
    at = s[names][4] + x[0]
    print(d[at:d.index(b"\0", at)].decode(), "x", x[8])
'''


def cflags(zig, sdk):
    """The port's own compiler set-up (ps5/build/winbuild.py)."""
    return ["-resource-dir", (Path(zig).parent / "lib").as_posix(), "-target", "x86_64-sie-ps5",
            "-fvisibility-nodllstorageclass=default", "-isysroot", Path(sdk).as_posix(),
            "-isystem", (Path(sdk) / "target/include").as_posix(), "-fno-stack-protector", "-fno-plt", "-femulated-tls"]


# The PS5's default thread stack is not ours to count on: libvpx's threads get one of a known size.
THREADS = """#include <pthread.h>
static inline int vpx_port_thread_create(pthread_t *thread, const pthread_attr_t *unused, void *(*run)(void *), void *arg)
{
    pthread_attr_t attr;
    (void)unused;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 1u << 20);
    const int result = pthread_create(thread, &attr, run, arg);
    pthread_attr_destroy(&attr);
    return result;
}
#define pthread_create vpx_port_thread_create
"""


def configure(a, cfg, tools):
    tools.mkdir(parents=True, exist_ok=True)
    (tools / "readelf.py").write_text(READELF)
    quoted = " ".join(f'"{f}"' for f in cflags(a.zig, a.sdk))
    # configure's link test is answered with yes: PS5 programs link through the port's own recipe
    scripts = {"ps5cc": 'x=(); c=; for i in "$@"; do [ "$i" = -m64 ] || x+=("$i"); [ "$i" = -c ] && c=1; done\n'
                        '[ -n "$c" ] || case " $* " in *" -E "*) ;; *) exit 0;; esac\n'
                        f'exec "{Path(a.zig).as_posix()}" clang {quoted} "${{x[@]}}"\n',
               "readelf": f'exec "{Path(sys.executable).as_posix()}" -I "{(tools / "readelf.py").as_posix()}" '
                          '"$(cygpath -m "${@: -1}")"\n',
               "make": 'echo "GNU Make 4.3"\n'}
    for name, body in scripts.items():
        (tools / name).write_text("#!/bin/bash\n" + body, newline="\n")
    env = dict(os.environ, CC="ps5cc", CXX="ps5cc", LD="ps5cc", AR="true", NM="true", STRIP="true")
    env["PATH"] = os.pathsep.join([str(tools), str(Path(a.nasm).parent), env["PATH"]])
    run = subprocess.run([a.bash, "-c", '"$0" "$@"', (a.src / "configure").as_posix()] + CONFIGURE, cwd=cfg, env=env,
                         capture_output=True, text=True, errors="replace")
    if run.returncode or not (cfg / "vpx_config.h").is_file():
        sys.exit("configure failed:\n" + (run.stdout + run.stderr)[-3000:])
    header = (cfg / "vpx_config.h").read_text()
    (cfg / "vpx_config.asm").write_text(
        "".join(f"%define {k} {v}\n" for k, v in re.findall(r"^#define ([A-Z0-9_]+) ([01])$", header, re.M)))
    major, minor, patch = re.search(r"(\d+)\.(\d+)\.(\d+)", a.src.name).groups()
    (cfg / "vpx_version.h").write_text(
        f"#define VERSION_MAJOR {major}\n#define VERSION_MINOR {minor}\n#define VERSION_PATCH {patch}\n"
        "#define VERSION_EXTRA \"\"\n"
        "#define VERSION_PACKED ((VERSION_MAJOR << 16) | (VERSION_MINOR << 8) | (VERSION_PATCH))\n"
        f"#define VERSION_STRING_NOSP \"v{major}.{minor}.{patch}\"\n"
        f"#define VERSION_STRING \" v{major}.{minor}.{patch}\"\n")


def settings(cfg):
    """vpx_config.h's switches, and the same as the makefiles' yes/no."""
    header = (cfg / "vpx_config.h").read_text()
    values = dict(re.findall(r"^#define ([A-Z0-9_]+) ([01])$", header, re.M))
    return {k: "yes" if v == "1" else "" for k, v in values.items()}


def sources(src, mk, prefix, conf):
    """Files one of libvpx's .mk lists adds in this configuration (the makefile features those lists use)."""
    def expand(text):
        text = re.sub(r"\$\((\w+)\)", lambda m: conf.get(m[1], ""), text)
        return re.sub(r"\$\(filter yes,([^()]*)\)", lambda m: " ".join(w for w in m[1].split() if w == "yes"), text)

    found, active = [], [True]
    folder = (src / mk).parent
    for line in (src / mk).read_text().replace("\\\n", " ").splitlines():
        line = line.split("#")[0].strip()
        if m := re.match(r"(ifeq|ifneq)\s*\((.*),\s*(.*)\)$", line):
            if "$(" in expand(m[2]) + expand(m[3]):
                sys.exit(f"{mk}: condition not understood: {line}")
            same = expand(m[2]).strip() == expand(m[3]).strip()
            active.append(active[-1] and same == (m[1] == "ifeq"))
        elif line == "else":
            top = active.pop()
            active.append(active[-1] and not top)
        elif line.startswith("endif"):
            active.pop()
        elif active[-1] and (m := re.match(prefix + r"-(\S+?)\s*\+=\s*(.*)$", line)) and "$(" not in m[2]:
            key = m[1]
            if alt := re.match(r"\$\(or (.*)\)$", key):
                on = any(expand(x) == "yes" for x in alt[1].split(","))
            else:
                on = expand(key) == "yes"
            if on:
                found += [folder / name for name in m[2].split()]
    return [f for f in found if f.suffix in (".c", ".asm")]


def main():
    ap = argparse.ArgumentParser()
    for name in ("src", "sdk", "zig", "nasm", "bash", "out"):
        ap.add_argument("--" + name, required=True, type=lambda p: Path(p).resolve())
    ap.add_argument("--jobs", type=int, default=12)
    a = ap.parse_args()
    cfg, obj = a.out / "cfg", a.out / "obj"
    cfg.mkdir(parents=True, exist_ok=True)
    if not (cfg / "vpx_version.h").is_file():
        configure(a, cfg, a.out / "tools")
    conf = settings(cfg)
    flags_on = [f"--{k[5:].lower()}" for k, v in conf.items() if k.startswith("HAVE_") and not v]
    (cfg / "rtcd.mk").write_text("".join(f"{k}={v or 'no'}\n" for k, v in conf.items()), newline="\n")  # for perl
    for name, defs in (("vp9_rtcd", "vp9/common/vp9_rtcd_defs.pl"), ("vpx_dsp_rtcd", "vpx_dsp/vpx_dsp_rtcd_defs.pl"),
                       ("vpx_scale_rtcd", "vpx_scale/vpx_scale_rtcd.pl")):
        run = subprocess.run([a.bash, "-c", 'perl "$0" "$@"', (a.src / "build/make/rtcd.pl").as_posix(), "--arch=x86_64",
                              "--sym=" + name, "--config=" + (cfg / "rtcd.mk").as_posix(),
                              *["--disable-" + f[2:] for f in flags_on], (a.src / defs).as_posix()],
                             capture_output=True, text=True, cwd=a.src)
        if run.returncode or "RTCD_EXTERN" not in run.stdout:
            sys.exit(f"rtcd {name} failed:\n{run.stderr}")
        (cfg / (name + ".h")).write_text(run.stdout)
    files = [cfg / "vpx_config.c"]
    for mk, prefix in (("vp9/vp9_common.mk", "VP9_COMMON_SRCS"), ("vp9/vp9dx.mk", "VP9_DX_SRCS"),
                       ("vpx/vpx_codec.mk", "API_SRCS"), ("vpx_dsp/vpx_dsp.mk", "DSP_SRCS"),
                       ("vpx_mem/vpx_mem.mk", "MEM_SRCS"), ("vpx_ports/vpx_ports.mk", "PORTS_SRCS"),
                       ("vpx_scale/vpx_scale.mk", "SCALE_SRCS"), ("vpx_util/vpx_util.mk", "UTIL_SRCS")):
        files += sources(a.src, mk, prefix, conf)
    files = [f for f in dict.fromkeys(files) if f.name not in ("x86_abi_support.asm", "x86inc.asm")]
    obj.mkdir(exist_ok=True)
    (cfg / "port_threads.h").write_text(THREADS, newline="\n")

    def one(f):
        out = obj / (re.sub(r"[/\\]", "_", os.path.relpath(f, a.src if a.src in f.parents else cfg)) + ".o")
        if f.suffix == ".asm":
            args = [str(a.nasm), "-f", "elf64", "-DPIC", f"-I{cfg.as_posix()}/", f"-I{a.src.as_posix()}/",
                    "-o", str(out), str(f)]
        else:
            isa = next((flag for tail, flag in (("_sse2", "-msse2"), ("_ssse3", "-mssse3"), ("_sse4", "-msse4.1"),
                                                ("_avx2", "-mavx2"), ("_avx", "-mavx")) if tail in f.stem), None)
            args = [str(a.zig), "clang", *cflags(a.zig, a.sdk), "-march=znver2", "-O3", "-DNDEBUG", "-fPIC", "-std=gnu11",
                    "-ffunction-sections", "-fdata-sections", *([isa] if isa else []), "-w",
                    *(["-include", str(cfg / "port_threads.h")] if f.name == "vpx_thread.c" else []),
                    "-I", str(cfg), "-I", str(a.src), "-c", str(f), "-o", str(out)]
        run = subprocess.run(args, capture_output=True, text=True, errors="replace")
        return out, f, (run.stdout + run.stderr) if run.returncode else None

    with concurrent.futures.ThreadPoolExecutor(a.jobs) as pool:
        results = list(pool.map(one, files))
    bad = [(f, e) for _, f, e in results if e]
    if bad:
        sys.exit(f"{len(bad)} of {len(files)} files failed; first {bad[0][0]}:\n{bad[0][1][-3000:]}")
    lib = a.out / "libvpx.a"
    lib.unlink(missing_ok=True)
    rsp = a.out / "objects.rsp"
    rsp.write_text("\n".join(f'"{o.as_posix()}"' for o, _, _ in results))
    subprocess.run([str(a.zig), "ar", "rcs", str(lib), "@" + str(rsp)], check=True)
    include = a.out / "include/vpx"
    include.mkdir(parents=True, exist_ok=True)
    for h in ("vp8.h", "vp8dx.h", "vpx_codec.h", "vpx_decoder.h", "vpx_frame_buffer.h", "vpx_image.h", "vpx_integer.h"):
        shutil.copy2(a.src / "vpx" / h, include / h)
    for t in ("LICENSE", "PATENTS"):
        shutil.copy2(a.src / t, a.out / t)
    print(f"{lib}: {len(files)} files, {lib.stat().st_size} bytes")


if __name__ == "__main__":
    main()
