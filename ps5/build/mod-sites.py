#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Hook stops for Modtopia mods in game 3.0.0's (or 2.0.1's) main, for the lift.

Modtopia mods hook the game at points: a mapped function by name (mappings/3.0.0.toml: "Camera::Update"), maybe at an
offset into it, or module+offset with the instruction word expected there; each point is observe, take_over or replace.
Recompia's lifter compiles a stop before a point's instruction (a midhook, or an entryhook at a function entry) and the
runtime hands it to the mods (gfx-bridge/mods.c). A PS5 title cannot be recompiled for each player's mods, so the store's
game module carries stops ahead of time:

  - at the entry of every function the mappings name, so a mod that hooks mapped functions works without a rebuild;
  - at each point of the mods named on the command line (offsets into functions, raw addresses).

Points are checked against the game's code by Recompia's own plan code (nxrecomp/modplan.py); those the port's own sites
already serve need no stop of their own.

    python mod-sites.py --recomp <Recompia tools/build/recomp> --exefs <3.0.0 exefs> --base ps5/builder/main300.sites
        --mappings third_party/modtopia/mappings/3.0.0.toml --out ps5/builder/mods300.sites
        --inc gfx-bridge/mod_hooks300.inc [<mod.pkmod or mod.toml> ...]

2.0.1 the same, with --exefs <2.0.1 exefs>, --base <upstream games/pkp/main.sites + ps5/builder/main-port.sites, as
pipeline.py merges them> (named main201.sites), --mappings .../2.0.1.toml, --out ps5/builder/mods201.sites and
--inc gfx-bridge/mod_hooks201.inc. Recompia's plan code reads the NSO with lz4: run it with the lifter's own Python.

--inc lists every stop for the runtime: what it serves (hook_built_in) and whether it is the mods' alone (the runtime then
skips the port's own hook checks there).
"""
import argparse
import sys
import tomllib
import zipfile
from pathlib import Path

GAME = "3.0.0"  # set from the mappings (3.0.0 or 2.0.1)


def read_manifest(path):
    if path.suffix.lower() == ".pkmod":
        with zipfile.ZipFile(path) as z:
            return tomllib.loads(z.read("mod.toml").decode("utf-8"))
    return tomllib.loads(path.read_text(encoding="utf-8"))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--recomp", required=True, type=Path)
    ap.add_argument("--exefs", required=True, type=Path)
    ap.add_argument("--base", required=True, type=Path, help="the sites main is lifted with anyway")
    ap.add_argument("--mappings", required=True, type=Path, help="Modtopia's mappings for the game (3.0.0 or 2.0.1)")
    ap.add_argument("--out", required=True, type=Path)
    ap.add_argument("--inc", required=True, type=Path, help="the stops, for the runtime")
    ap.add_argument("mods", nargs="*", type=Path)
    global GAME
    a = ap.parse_args()
    sys.path.insert(0, str(a.recomp))
    from nxrecomp import modplan
    from nxrecomp.config import load_game

    mappings = tomllib.loads(a.mappings.read_text(encoding="utf-8"))
    GAME = mappings.get("game")
    if GAME not in ("3.0.0", "2.0.1"):
        sys.exit("%s: mappings for game %s, not 3.0.0 or 2.0.1" % (a.mappings, GAME))
    functions = mappings.get("functions", {})
    plan = modplan.Plan(game=GAME)
    seen = {}
    strength = {"observe": 1, "take_over": 2, "replace": 3}

    def add(module, offset, kind, word):
        # one stop serves every mod at an address (Modtopia makes them agree on the word): the strongest kind asked for
        point = seen.get((module, offset))
        if point:
            if strength[kind] > strength[point.kind]:
                point.kind = kind
            return
        point = modplan.Point(len(plan.points) + 1, module, offset, kind, word)
        seen[(module, offset)] = point
        plan.points.append(point)

    # every mapped function's entry: replace (the strongest kind; an entry stop serves take_over and observe too)
    for name, f in functions.items():
        module, _, offset = f["at"].partition("+")
        add(module, int(offset, 16), "replace", int(f["word"]))
    names = []
    for path in a.mods:
        manifest = read_manifest(path)
        names.append("%s %s" % (manifest.get("id", path.stem), manifest.get("version", "?")))
        for hook in manifest.get("hooks", {}).get(GAME, []):
            target, kind = hook["target"], hook.get("kind", "observe")
            kind = "take_over" if kind == "redirect" else kind
            if target in functions:
                module, _, offset = functions[target]["at"].partition("+")
                offset = int(offset, 16) + int(hook.get("offset", 0))
                if not hook.get("offset"):
                    continue  # the entry already has a stop
            else:
                module, _, offset = target.partition("+")
                offset = int(offset, 16) + int(hook.get("offset", 0))
            add(module, offset, kind, int(hook["word"]))

    cfg = load_game("pkp")
    new, built, refused = modplan.plan_sites(plan, cfg, str(a.exefs), {"main": [str(a.base)]})
    # an entry the lifter does not know as a function start cannot take replace: a take_over stop serves the rest
    retry = modplan.Plan(game=GAME, points=[p for line, text, why in refused if "replace needs a function entry" in why
                                            for p in plan.points if p.line == line])
    for p in retry.points:
        p.kind = "take_over"
    refused = [r for r in refused if "replace needs a function entry" not in r[2]]
    if retry.points:
        new2, built2, refused2 = modplan.plan_sites(retry, cfg, str(a.exefs),
                                                    {"main": [str(a.base)]})
        for module, lines in new2.items():
            new.setdefault(module, []).extend(lines)
        built += built2
        refused += refused2
    for line, text, why in refused:
        print("refused: %s (%s)" % (text, why), file=sys.stderr)
    mod_note = ("; and the points of: " + ", ".join(names)) if names else ""
    own = {line.split()[1] for line in new.get("main", [])}
    lines = ["# Modtopia hook stops for game %s's main (written by ps5/build/mod-sites.py; do not edit)." % GAME,
             "# The entry of every function in %s%s." % (a.mappings.name, mod_note),
             "# %d points: %d need a stop of their own, %d use one of %s's; %d refused." %
             (len(built), len(own), len(built) - len(own), a.base.name, len(refused))]
    lines += sorted(new.get("main", []), key=lambda l: int(l.split()[1], 16))
    a.out.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")
    # for the runtime: what each stop serves (Modtopia's kinds: observe 1 < take_over 2 < replace 3), and 1 when the
    # stop is the mods' alone (none of the port's own sites is there)
    serves = {"inline": 1, "midhook": 2, "entryhook": 3}
    bases = {m.name: m.base for m in cfg.modules}
    points = sorted({(bases[p.module] + p.offset, serves[kind], int(hex(bases[p.module] + p.offset) in own))
                     for p, kind in built})
    inc = ["/* Modtopia hook stops in game %s's main (ps5/build/mod-sites.py; do not edit): address, what it serves, "
           "1 when it is the mods' alone. %d stops. */" % (GAME, len(points))]
    inc += ["{UINT64_C(%#x), %d, %d}," % point for point in points]
    a.inc.write_text("\n".join(inc) + "\n", encoding="utf-8", newline="\n")
    print("%s: %d points built (%d new stops), %d refused" % (a.out, len(built), len(own), len(refused)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
