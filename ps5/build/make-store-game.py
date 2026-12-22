#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Add the translated game code and the shaders the game uses to the RecompStore release, so players
need no PC builder: they add their own dump's exefs and romfs, and the runtime does the rest at boot.

Runs on a PC that has a built game package (the builder's PokopiaGamePackage/<id>/, or its work
folder), never on GitHub Actions: the game module is made from a dump.

    python ps5/build/make-store-game.py --runtime dist/PPSA94011.zip
        --package <PokopiaGamePackage>/<id> --list ps5/builder/shader_order.txt [--list more.txt]
        --version 1.2.0 --out dist

--runtime is make-store-release.py's runtime-only zip. The output, PPSA94011-<version>.zip, adds
PPSA94011/port/: pokopia-game.elf (the translated game code) and shaders/ (shaders.spvpack and
results.tsv with only the listed shaders, copied as they are from the package's full pack).

The guard refuses game assets: no romfs, no NSOs or module images, nothing in game/, and only the
listed port/ files. Upload the zip to the version's GitHub release by hand; RecompStore picks it up
by the catalog's "PPSA94011-*.zip" pattern.

--package-300 adds game 3.0.0: its module as port/pokopia-game-300.elf (the runtime picks the module
that matches the player's exefs) and the shaders only 3.0.0 has, appended to the same pack. Every
2.0.1 shader is in 3.0.0 unchanged, so one pack serves both. The shared ones come from the 3.0.0
package: its translator (Recompia's) is newer. The 2.0.1 one gives sin and cos the angle without the
2 pi and misreads LOP3's operands, which left the Pokedex's models too bright (issue #9).
"""
import argparse
import hashlib
import os
import re
import zipfile
from pathlib import Path

TITLE_ID = "PPSA94011"
PORT_FILES = {"port/pokopia-game.elf", "port/pokopia-game-300.elf", "port/shaders/shaders.spvpack",
              "port/shaders/results.tsv"}
KEY = re.compile(r"^[0-9a-f]{16}$")


def log(*parts):
    print(*parts, flush=True)


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def read_list(paths):
    keys = []
    seen = set()
    for path in paths:
        for word in Path(path).read_text(encoding="ascii").split():
            word = word.lower()
            if KEY.match(word) and word not in seen:
                seen.add(word)
                keys.append(word)
    return keys


def read_index(source):
    with open(source / "results.tsv", encoding="utf-8") as f:
        header = f.readline().rstrip("\n").split("\t")
        rows = {}
        for line in f:
            fields = line.rstrip("\n").split("\t")
            rows[fields[0]] = fields
    return header, rows


def subset_shaders(source, keys, dest, extra=None):
    """shaders.spvpack + results.tsv holding only `keys`, each entry's bytes copied unchanged.
    extra: another package's shaders folder, made by a newer translator: a key it has is taken from it,
    and its ok shaders that `source` lacks are appended."""
    dest.mkdir(parents=True, exist_ok=True)
    header, rows = read_index(source)
    col = {name: header.index(name) for name in ("hash", "status", "spv_offset", "spv_bytes")}
    zcol = header.index("spv_zbytes") if "spv_zbytes" in header else None
    missing = [k for k in keys if k not in rows or rows[k][col["status"]] != "ok"]
    jobs = [(source, key, rows[key]) for key in keys if key in rows and rows[key][col["status"]] == "ok"]
    if extra is not None:
        extra_header, extra_rows = read_index(extra)
        if extra_header != header:
            raise SystemExit("the 3.0.0 package's results.tsv has other columns")
        added = sorted(k for k, f in extra_rows.items() if k not in rows and f[col["status"]] == "ok")
        newer = {k for k, f in extra_rows.items() if f[col["status"]] == "ok"}
        jobs = [(extra, key, extra_rows[key]) if key in newer else job for job in jobs for key in (job[1],)]
        log(f"shaders taken from the 3.0.0 package: {sum(folder is extra for folder, _, _ in jobs)} of {len(jobs)}")
        jobs += [(extra, key, extra_rows[key]) for key in added]
        log(f"shaders only in the 3.0.0 package: {len(added)}")
    offset = 0
    kept = 0
    packs = {}
    with open(dest / "shaders.spvpack", "wb") as out, \
            open(dest / "results.tsv", "w", encoding="utf-8", newline="\n") as index:
        index.write("\t".join(header) + "\n")
        for folder, key, fields in jobs:
            pack = packs.get(folder) or packs.setdefault(folder, open(folder / "shaders.spvpack", "rb"))
            fields = list(fields)
            stored = int(fields[zcol]) if zcol is not None and fields[zcol] else int(fields[col["spv_bytes"]])
            stored += -stored % 4  # entries are padded to 4 bytes in the pack
            pack.seek(int(fields[col["spv_offset"]]))
            blob = pack.read(stored)
            if len(blob) != stored:
                raise SystemExit(f"shader {key}: the pack is shorter than its index says")
            out.write(blob)
            fields[col["spv_offset"]] = str(offset)
            offset += stored
            index.write("\t".join(fields) + "\n")
            kept += 1
    for pack in packs.values():
        pack.close()
    return kept, missing, offset


def check_module(path):
    data = path.read_bytes()
    problems = []
    if data[:4] != b"\x7fELF" or int.from_bytes(data[16:18], "little") != 3:
        problems.append("pokopia-game.elf is not an ELF shared object")
    if b"pokopia_game_exports" not in data:
        problems.append("pokopia-game.elf does not export pokopia_game_exports")
    return problems


def guard(z):
    problems = []
    for info in z.infolist():
        name = info.filename
        if not name.startswith(TITLE_ID + "/"):
            problems.append(f"outside {TITLE_ID}/: {name}")
            continue
        rel = name[len(TITLE_ID) + 1:].rstrip("/")
        low = rel.lower()
        if not rel or info.is_dir():
            if low.startswith(("game/", "port/romfs", "romfs")) and low != "game":
                problems.append(f"folder not allowed: {rel}")
            continue
        if low.startswith("port/") and rel not in PORT_FILES:
            problems.append(f"file not allowed in port/: {rel}")
        if low.startswith(("game/", "romfs/", "modules/")) or "/romfs/" in low or low.endswith((".nso", ".npdm")):
            problems.append(f"game asset in the release: {rel}")
        with z.open(info) as f:
            if f.read(4) == b"NSO0":
                problems.append(f"an NSO in the release: {rel}")
    if problems:
        raise SystemExit("store game guard failed:\n  " + "\n  ".join(problems))
    log("guard: runtime, translated game code and shaders only; no game assets")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--runtime", required=True, type=Path, help="make-store-release.py's PPSA94011.zip")
    ap.add_argument("--package", required=True, type=Path,
                    help="a built game package folder with pokopia-game.elf and shaders/ (the full pack)")
    ap.add_argument("--package-300", type=Path, help="a built game 3.0.0 package folder (adds 3.0.0 support)")
    ap.add_argument("--list", required=True, action="append", help="shader keys to ship (repeatable)")
    ap.add_argument("--version", required=True)
    ap.add_argument("--out", required=True, type=Path)
    a = ap.parse_args()

    module = a.package / "pokopia-game.elf"
    module_300 = a.package_300 / "pokopia-game.elf" if a.package_300 else None
    problems = check_module(module) + (check_module(module_300) if module_300 else [])
    if problems:
        raise SystemExit("\n".join(problems))
    work = a.out / "store-game-work"
    keys = read_list(a.list)
    kept, missing, pack_bytes = subset_shaders(a.package / "shaders", keys, work / "shaders",
                                               a.package_300 / "shaders" if a.package_300 else None)
    log(f"shaders: {kept} kept ({len(keys)} listed), {pack_bytes >> 20} MB")
    for key in missing[:20]:
        log(f"  not in the package's pack: {key}")

    a.out.mkdir(parents=True, exist_ok=True)
    archive = a.out / f"{TITLE_ID}-{a.version}.zip"
    tmp = archive.with_suffix(".zip.part")
    with zipfile.ZipFile(a.runtime) as runtime, zipfile.ZipFile(tmp, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for info in runtime.infolist():
            if info.filename.startswith(f"{TITLE_ID}/port"):
                continue
            z.writestr(info, runtime.read(info))
        z.write(module, f"{TITLE_ID}/port/pokopia-game.elf")
        if module_300:
            z.write(module_300, f"{TITLE_ID}/port/pokopia-game-300.elf")
        # Already compressed per shader: stored, so the runtime's offsets stay simple to check.
        z.write(work / "shaders/shaders.spvpack", f"{TITLE_ID}/port/shaders/shaders.spvpack",
                compress_type=zipfile.ZIP_STORED)
        z.write(work / "shaders/results.tsv", f"{TITLE_ID}/port/shaders/results.tsv")
    with zipfile.ZipFile(tmp) as z:
        guard(z)
    os.replace(tmp, archive)
    digest = sha256(archive)
    (a.out / f"{archive.name}.sha256").write_text(f"{digest}  {archive.name}\n", encoding="ascii")
    log(f"{archive} ({archive.stat().st_size >> 20} MB) sha256 {digest}")


if __name__ == "__main__":
    main()
