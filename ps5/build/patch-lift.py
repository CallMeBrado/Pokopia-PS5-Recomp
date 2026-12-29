"""Build-time patches to the locally generated lift (never committed).

The game's frame limiter (main module, function at 0x710089df20) computes its
target rate as 60.0f divided by a helper that returns 1.0. The port's frame cap
replaces that 60.0f constant (0x42700000, loaded into x8 right after the call
that returns to 0x710089e1d0) with pokopia_frame_limit_bits(), so the game's own
limiter, and the real-time delta it derives, runs at 30, 60 or uncapped.

The native zlib adapter is enabled only for the verified generated main unit.
The optional object path lets incremental builds invalidate that unit when the
adapter or the generated input changes.

The search for an object the player has placed (0x710024a1c0) walks a list of 768
places and asks each "in use?" before it compares the ID: a virtual call a place,
over 200,000 a frame in a world with many objects, on the one thread that the whole
frame waits for. Both kinds of place answer with "my ID is not 0" and nothing else,
so one line in front of the question passes over the places with another ID.

Game 3.0.0 (--game 300): main is lifted by Recompia's lifter, so the same
patches find their places by the 3.0.0 addresses (limiter 0x7100958880, return
0x7100958b30; inflater 0x71014ab600; search 0x71002671e0) in whichever unit holds them.
"""
import hashlib
import os
import pathlib
import re
import sys
import tempfile

GAMES = {
    # frame unit (None: search), return address, inflate unit, inflate fingerprint, line the hook goes after
    "201": dict(unit="c_050.cpp", ret="0x710089e1d0ULL", inflate_unit="c_112.cpp",
                inflate_sha="660af526696eca43061231acb11d7de6542ca3a447f5da7eb641ac1e316f9f7b",
                hook_after=b"  c->fn = 0x7101365360ULL;", define=b""),
    "300": dict(unit=None, ret="0x7100958b30ULL", inflate_unit=None,
                inflate_sha="46c49b1a81e91ad0cdcf0b7f61d172359a22e8ff569feff2abf865e2c0146079",
                hook_after=b"void f_71014ab600(Ctx *__restrict c) {", define=b"#define POKOPIA_GAME_300 1"),
}
# The search: its fingerprint, the loop's start, where it ends without a hit, and what holds the place, the wanted ID and
# the number of places left.
SEARCHES = {
    "201": dict(function="f_710024a1c0", sha="22a90d77093b8411ae0f3eda66556ee1923c1fd22ff74d49ab9e202f369c0a8b",
                loop="L_710024a1f4", missing="L_710024a228", place="c->x[19]", wanted="c->x[20]", left="c->x[21]"),
    "300": dict(function="f_71002671e0", sha="e70555fc5a3c7cbb4d6b2ac37854f2ed530f23bce20e4afe3d87ea62707f636d",
                loop="L_7100267214", missing="L_7100267248", place="x19", wanted="x20", left="x21"),
}
UNIT = "c_050.cpp"
RETURN_ADDRESS = "0x710089e1d0ULL"
CONSTANT = "0x42700000ULL"
MARKER = "/* R96: port frame cap */"
DECLARATION = 'extern "C" uint32_t pokopia_frame_limit_bits(void); /* R96 */\n'


def find_unit(lift, needle):
    for path in sorted(lift.glob("c_*.cpp")):
        if needle in path.read_bytes():
            return path
    sys.exit(f"patch-lift: no unit holds {needle.decode()}")


def patch_frame(path):
    data = path.read_bytes()
    newline = b"\r\n" if b"\r\n" in data else b"\n"
    lines = data.replace(b"\r\n", b"\n").decode("utf-8").split("\n")
    if any(MARKER in line for line in lines):
        print(f"patch-lift: {UNIT} already patched")
        return
    sites = [i for i, line in enumerate(lines[:-1])
             if RETURN_ADDRESS in line and CONSTANT in lines[i + 1]
             and ("c->x[8] =" in lines[i + 1] or lines[i + 1].lstrip().startswith("x8 ="))]
    if len(sites) != 1:
        sys.exit(f"patch-lift: {UNIT}: expected one frame-limiter site, found {len(sites)}")
    i = sites[0] + 1
    lines[i] = re.sub(r"\(\s*" + re.escape(CONSTANT) + r"\s*\)", "(pokopia_frame_limit_bits())", lines[i]) + " " + MARKER
    includes = [j for j, line in enumerate(lines) if line.startswith("#include")]
    if not includes:
        sys.exit(f"patch-lift: {UNIT}: no include to declare after")
    lines.insert(includes[-1] + 1, DECLARATION.rstrip("\n"))
    path.write_bytes(newline.join(line.encode("utf-8") for line in lines))
    print(f"patch-lift: {UNIT} frame limiter now uses pokopia_frame_limit_bits()")


INFLATE_UNIT = "c_112.cpp"
INFLATE_SHA256 = "660af526696eca43061231acb11d7de6542ca3a447f5da7eb641ac1e316f9f7b"
DEFINE = b""
HEADER = "native-inflate.h"
INCLUDE = b'#include "native-inflate.h"'
HOOK = b"  if (run_native_inflate(c)) return;"
INCLUDE_AFTER = b'#include "funcs.h"'
HOOK_AFTER = b"  c->fn = 0x7101365360ULL;"


def replace_if_changed(path, data):
    if path.is_file() and path.read_bytes() == data:
        return
    fd, temporary_name = tempfile.mkstemp(dir=path.parent)
    staged = pathlib.Path(temporary_name)
    try:
        with os.fdopen(fd, "wb") as temp:
            temp.write(data)
        if path.exists():
            staged.chmod(path.stat().st_mode & 0o777)
        os.replace(staged, path)
    finally:
        staged.unlink(missing_ok=True)


def patch_inflate(lift, obj):
    path = lift / INFLATE_UNIT
    if not path.is_file():
        return
    data = path.read_bytes()
    include = (DEFINE + b"\n" if DEFINE else b"") + INCLUDE
    # Undo our two generated lines before checking the original fingerprint.
    # This also removes the adapter if a previously patched input is changed.
    insertions = [(INCLUDE_AFTER, include), (HOOK_AFTER, HOOK)]
    pairs = [re.escape(after) + rb"(\r?\n)" + re.escape(line) + rb"\r?\n" for after, line in insertions]
    if all(re.search(pair, data) for pair in pairs):
        for (after, _), pair in zip(insertions, pairs):
            data = re.sub(pair, lambda m: after + m[1], data, count=1)
    header = b""
    if hashlib.sha256(data.replace(b"\r\n", b"\n")).hexdigest() == INFLATE_SHA256:
        header = pathlib.Path(__file__).with_name(HEADER).read_bytes()
        replace_if_changed(lift / HEADER, header)
        for after, line in insertions:
            data = re.sub(re.escape(after) + rb"(\r?\n)", lambda m: m[0] + line + m[1], data, count=1)
    else:
        print(f"patch-lift: {INFLATE_UNIT} uses its generated inflater")
    replace_if_changed(path, data)
    if obj is not None:
        # A cached object can be newer than files extracted from a ZIP or rsynced.
        # Keep the exact source/header identity beside the compiled object.
        stamp = obj.with_suffix(".inflate-sha256")
        digest = hashlib.sha256(data + b"\0" + header).hexdigest().encode("ascii")
        if not stamp.is_file() or stamp.read_bytes() != digest:
            obj.unlink(missing_ok=True)
            stamp.parent.mkdir(parents=True, exist_ok=True)
            replace_if_changed(stamp, digest)


def patch_search(lift, search):
    head = f"void {search['function']}(Ctx *__restrict c) {{".encode()
    loop = search["loop"].encode() + b":"
    line = ("%(loop)s: while (rd64(%(place)s + 192ULL) != %(wanted)s) { %(place)s += 208ULL; "
            "if (--%(left)s == 0) goto %(missing)s; } /* the port: other IDs, without asking */" % search).encode()
    for path in sorted(lift.glob("c_*.cpp")):
        data = path.read_bytes()
        start = data.find(head)
        if start >= 0:
            break
    else:
        print("patch-lift: no unit holds the search for placed objects")
        return
    newline = b"\r\n" if b"\r\n" in data else b"\n"
    end = data.index(newline + b"}" + newline, start) + len(newline) * 2 + 1
    # Without our line, before checking the original fingerprint.
    text = data[start:end].replace(b"\r\n", b"\n").replace(line + b"\n ", loop)
    if hashlib.sha256(text).hexdigest() != search["sha"] or text.count(loop) != 1:
        print(f"patch-lift: {path.name} keeps its own search for placed objects")
        return
    text = text.replace(loop, line + b"\n ")
    replace_if_changed(path, data[:start] + text.replace(b"\n", newline) + data[end:])


def main():
    global UNIT, RETURN_ADDRESS, INFLATE_UNIT, INFLATE_SHA256, HOOK_AFTER, DEFINE
    args = sys.argv[1:]
    game = "201"
    if args[:1] == ["--game"]:
        game, args = args[1], args[2:]
    g = GAMES[game]
    lift = pathlib.Path(args[0])
    RETURN_ADDRESS, INFLATE_SHA256, HOOK_AFTER, DEFINE = g["ret"], g["inflate_sha"], g["hook_after"], g["define"]
    UNIT = g["unit"] or find_unit(lift, RETURN_ADDRESS.encode()).name
    INFLATE_UNIT = g["inflate_unit"] or find_unit(lift, HOOK_AFTER).name
    patch_frame(lift / UNIT)
    patch_search(lift, SEARCHES[game])
    obj = pathlib.Path(args[1]) if len(args) > 1 else None
    if obj is not None and obj.name == "{inflate}.o":
        obj = obj.with_name(pathlib.Path(INFLATE_UNIT).stem + ".o")
    patch_inflate(lift, obj)


if __name__ == "__main__":
    main()
