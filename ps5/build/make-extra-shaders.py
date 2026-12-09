#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Make extra-shaders-<n>.zip: the translated shaders the game builds while it runs, which the builder's
dump scan cannot find (the console dumped them as missing; they have group "." in the pack's index).
The builder downloads it (pipeline.py DOWNLOADS["extra_shaders"]) and appends the ones its own pack
lacks; without them a full title draws the world white with black objects (GitHub issue #6).

    python ps5/build/make-extra-shaders.py --package <folder with shaders/ (the full pack)> --out extra-shaders-1.zip

The zip is byte-for-byte reproducible (fixed timestamps), so its SHA-256 can be pinned. Upload it to the
GitHub pre-release named like the file (extra-shaders-1) and pin the printed SHA-256 in pipeline.py.
"""
import argparse
import hashlib
import importlib.util
import tempfile
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--package", required=True, type=Path, help="a game package folder holding shaders/ (full pack)")
    ap.add_argument("--out", required=True, type=Path)
    a = ap.parse_args()

    spec = importlib.util.spec_from_file_location("make_store_game", HERE / "make-store-game.py")
    store = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(store)

    full = a.package / "shaders"
    with open(full / "results.tsv", encoding="utf-8") as f:
        header = f.readline().rstrip("\n").split("\t")
        group = header.index("group")
        keys = sorted(fields[0] for fields in (line.rstrip("\n").split("\t") for line in f) if fields[group] == ".")
    with tempfile.TemporaryDirectory() as tmp:
        kept, missing, size = store.subset_shaders(full, keys, Path(tmp) / "shaders")
        if missing:
            raise SystemExit(f"{len(missing)} shaders are not ok in the pack: {missing[:5]}")
        with zipfile.ZipFile(a.out, "w") as z:
            for name, method in (("results.tsv", zipfile.ZIP_DEFLATED), ("shaders.spvpack", zipfile.ZIP_STORED)):
                info = zipfile.ZipInfo("shaders/" + name, (2026, 12, 8, 0, 0, 0))
                info.compress_type = method
                z.writestr(info, (Path(tmp) / "shaders" / name).read_bytes())
    print(f"{a.out}: {kept} shaders, {size >> 20} MB packed")
    print("sha256", hashlib.sha256(a.out.read_bytes()).hexdigest())


if __name__ == "__main__":
    main()
