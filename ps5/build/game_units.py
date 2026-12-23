# SPDX-License-Identifier: GPL-3.0-or-later
"""Prepares the units of recompiled game code for the compiler: each gets a small file that includes game_unit.h and the
unit itself. Checks what game_unit.h relies on and finds the memory fences that x86 needs an instruction for.

Two recompilers wrote the units. Pokopia Recomp's (game 2.0.1, and sdk and subsdk0 of both versions) keeps every register
and the flags in the Ctx and begins each function with "c->fn = <its address>;". Recompia's (game 3.0.0's main) keeps the
registers in local variables and the flags in a local "NxF F", and copies both to and from the Ctx around calls."""
import bisect
import concurrent.futures
import json
from pathlib import Path
import re
import struct
import sys

DMB_LOAD, DMB_STORE = 0xD50339BF, 0xD5033ABF
FUNCTION = re.compile(r"^(?:__attribute__\(\(noinline\)\) )?void ([fu])_([0-9a-f]+)\(Ctx \*__restrict c.*\{$", re.M)

# Recompia: the flags going to the Ctx and coming back. Nothing reads them there, and game_unit.h drops the copies.
HANDED_OVER = re.compile(r"(?:c->([NZCV]) = F\.\1|F\.([NZCV]) = c->\2);")
FLAGS_USED = re.compile(r"\bcond\(c\b|get_nzcv\(c\b|c->[NZCV]\b|\bfx_(?:cond|get_nzcv|cc_\w+)\(F\b|\bF\.[NZCV]\b")
EVENT = re.compile(r"\b(?:(?:(?:adds32|adds64|logic32|logic64|set_nzcv|fcmp)\(c|fx_(?:adds32|adds64|subs32|subs64|logic32|logic64|set_nzcv|fcmp)\(F)(,)"
                   r"|((?:cond|get_nzcv)\(c|fx_(?:cond|get_nzcv|cc_\w+)\(F)\b|goto (L_[0-9a-f]+)|(return)\b"
                   r"|([fu]_[0-9a-f]+|call_indirect|host_import|nx_catch_call)\()|c->([NZCV])\b|\bF\.([NZCV])\b")

# A mod's hook in the middle of a function is handed the flags and may set them (game_unit.h), so it needs none of its own.
MOD_SITE = re.compile(r"if \(nx_site_midhook\(c, \w+\)\) return;|if \(\(\{ [^{}]*nx_site_midhook\(c, \w+\);[^{}]*\}\)\) \{[^{}]*return; \}")
# x86's locked instructions are full fences themselves. A fence with nothing but registers between it and one is not needed.
LOCKED = re.compile(r"\b__atomic_(?:compare_exchange_n|fetch_\w+|exchange_n)\(")
REGISTERS = re.compile(r"(?:u?int(?:8|16|32|64)_t|\b(?:fx_)?(?:adds32|adds64|logic32|logic64|set_nzcv|cond)|\bfx_cc_\w+|\bror(?:32|64))\(|[( ]\(")
LOCAL_FLAGS = "NxF F = {c->N, c->Z, c->C, c->V, 0, 0};"

class Unsupported(Exception):
    pass


def foreign_flags(body):
    """Does a path from the function's start ("start") or from a call ("call") reach a use of the flags without setting them?
    None if not. Jumps of a switch do not count: its cases list every address the table could reach, most of them in the
    middle of something else."""
    if "NxF" in body:
        body = HANDED_OVER.sub("", body.replace(LOCAL_FLAGS, ""))
    if "nx_site_midhook" in body:
        body = MOD_SITE.sub("", body)
    if not FLAGS_USED.search(body):
        return None
    events, labels = [], {}
    rows = body.split("\n") + [""]
    for number, line in enumerate(rows):
        label = re.match(r"(L_[0-9a-f]+):", line)
        if label:
            labels[label[1]] = len(events)
            events.append(("label", None))
        if " switch (" in line or line.startswith("  switch ("):
            events.append(("end", None))
            continue
        conditional = re.search(r"\bif \(", line)        # also behind a register's reload or in the braces of a mod's hook
        paired = " else " in line
        for m in EVENT.finditer(line):
            if m[1]:
                if not conditional or paired:
                    events.append(("set", None))
            elif m[2] or m[6] or m[7]:
                events.append(("use", None))
            elif m[3]:
                events.append(("jump", m[3]))
                if not conditional:
                    events.append(("end", None))
            elif m[4]:
                if not conditional:
                    events.append(("end", None))
            elif m[5]:
                # The block behind a call that does not return (abort, a throw) begins with a label.
                events.append(("call" if not re.match(r"L_[0-9a-f]+:", rows[number + 1]) else "end", None))
    # Positions reached with flags that are not the function's own: from behind every call, then from its start.
    for origin, work in ("call", [i + 1 for i, (kind, _) in enumerate(events) if kind == "call"]), ("start", [0]):
        seen = set()
        while work:
            at = work.pop()
            while at < len(events) and at not in seen:
                seen.add(at)
                kind, target = events[at]
                if kind == "use":
                    return origin
                if kind in ("set", "end"):
                    break
                if kind == "jump" and target in labels:
                    work.append(labels[target])
                at += 1
    return None


def registers_only(row, branch):
    """Does a line touch nothing but registers (and, with branch, perhaps leave for another place)?"""
    if row.startswith("L_") or "__" in row or "rd" in row or "wr" in row:
        return False
    if branch:
        row = re.sub(r"^  if (\(.*\)) goto L_[0-9a-f]+;$", r"  \1;", row)
    return not re.search(r"\w\(|\b(?:goto|return|if|switch)\b", REGISTERS.sub(" ", row))


def beside_locked(rows, k):
    """Is a locked instruction next to the fence in rows[k]?"""
    back = k - 1
    while back >= 0 and rows[k].startswith("  ") and registers_only(rows[back], True):
        back -= 1
    ahead = k + 1
    while ahead < len(rows) and registers_only(rows[ahead], False):
        ahead += 1
    return bool(rows[k].startswith("  ") and back >= 0 and LOCKED.search(rows[back])
                or ahead < len(rows) and rows[ahead].startswith("  ") and LOCKED.search(rows[ahead]))


def scan(path):
    """({function that uses foreign flags: where they come from}, [(address, [(line, follows a store-exclusive loop, beside a
    locked instruction)])] of those with fences, addresses, are the registers local variables? None: no telling)"""
    text = path.read_text(encoding="utf-8")
    flags, fences, starts = {}, [], []
    heads = list(FUNCTION.finditer(text))
    local = "c->fn = " not in text if heads else None
    line, at = 1, 0
    for i, head in enumerate(heads):
        end = heads[i + 1].start() if i + 1 < len(heads) else len(text)
        body = text[head.end() + 1:end]
        if local and "F." in body and body.count(LOCAL_FLAGS) != 1:
            raise Unsupported(f"{path.name}: {head[1]}_{head[2]} declares its flags in another way")
        if not local and not body.startswith("  c->fn = "):
            raise Unsupported(f"{path.name}: {head[1]}_{head[2]} does not begin with c->fn")
        if head[1] == "f":
            starts.append(int(head[2], 16))
        origin = foreign_flags(body[:body.rfind("\n}")])
        if origin:
            flags[head[2]] = origin
        if "__atomic_thread_fence" in body:
            line += text.count("\n", at, head.end() + 1)
            at = head.end() + 1
            rows, found = body.split("\n"), []
            for k, row in enumerate(rows):
                if "__atomic_thread_fence" in row:
                    retry = re.fullmatch(r"  if \(\(uint32_t\)c->x\[(\d+)\] != 0\) goto L_[0-9a-f]+;", rows[k - 1])
                    locked = bool(retry and re.match(r"(L_[0-9a-f]+:)?\s*c->x\[" + retry[1] + r"\] = \(uint32_t\)\(stx\d+\(", rows[k - 2])
                                  and row.startswith("  "))
                    found.append((line + k, locked, beside_locked(rows, k)))
            fences.append((int(head[2], 16), found))
    return flags, fences, starts, local


def calls_any(path, functions):
    """Does a unit call one of these functions by name?"""
    text = path.read_text(encoding="utf-8")
    return any(f"f_{f}(c)" in text for f in functions)


def needed_fences(units, image, base):
    """{unit: lines of the fences that need an instruction}, from the DMB instructions of the module's image. A function whose
    fences do not match its instructions one to one keeps them all."""
    words = struct.unpack(f"<{len(image) // 4}I", image[:len(image) // 4 * 4])
    dmb = [i for i, w in enumerate(words) if w & 0xFFFFF0FF == 0xD50330BF]
    starts = sorted(s for _, _, unit_starts, _ in units.values() for s in unit_starts)
    result = {}
    for name, (_, fences, _, _) in units.items():
        lines = result[name] = []
        for address, found in fences:
            following = bisect.bisect_right(starts, address)
            end = starts[following] if following < len(starts) else base + len(image)
            own = dmb[bisect.bisect_left(dmb, (address - base) // 4):bisect.bisect_left(dmb, (end - base) // 4)]
            # CBNZ (32 bits) before the fence: the retry of a store-exclusive
            fits = len(own) == len(found) and all(not locked or words[i - 1] >> 24 == 0x35 for i, (_, locked, _) in zip(own, found))
            for k, (line, locked, beside) in enumerate(found):
                if not beside and (not fits or not (locked or words[own[k]] in (DMB_LOAD, DMB_STORE))):
                    lines.append(line)
    return result


def wrap(name, sources, image, base, folder):
    """Writes the wrappers of a module's units. sources: {file stem: the unit to compile}."""
    folder.mkdir(parents=True, exist_ok=True)
    cache = folder / "scan.json"
    stamp = [3, len(image)] + [[str(p), p.stat().st_mtime_ns, p.stat().st_size] for p in sources.values()]
    saved = json.loads(cache.read_text()) if cache.is_file() else None
    if saved and saved[0] == stamp:
        full, local, shared = saved[1:]
    else:
        with concurrent.futures.ProcessPoolExecutor(12) as pool:
            units = dict(zip(sources, pool.map(scan, sources.values())))
            foreign = {f: origin for flags, _, _, _ in units.values() for f, origin in flags.items()}
            behind = [f for f, origin in foreign.items() if origin == "call"]
            if behind:
                raise Unsupported(f"{name}: flags come back from a call in {', '.join(behind[:8])}; game_unit.h cannot keep them local")
            # A function that begins with somebody else's flags takes them from the Ctx (game_unit.h). A mod's hook puts them
            # there, and so do the units that call such a function: they keep the flags in the Ctx throughout.
            shared = [s for s, calls in zip(sources, pool.map(calls_any, sources.values(), [list(foreign)] * len(sources))) if calls]
        styles = {unit_local for _, _, _, unit_local in units.values()} - {None}
        if len(styles) != 1:
            raise Unsupported(f"{name}: units of two recompilers")
        local = styles.pop()
        full = needed_fences(units, image, base)
        total = sum(len(found) for _, fences, _, _ in units.values() for _, found in fences)
        print(f"{name}: {total} fences, {sum(map(len, full.values()))} need an instruction; {len(foreign)} functions take flags "
              f"from the Ctx, {len(shared)} units keep them there", flush=True)
        cache.write_text(json.dumps([stamp, full, local, shared]))
    for stem, source in sources.items():
        text = (("#define NXU_LOCAL_REGISTERS\n" if local else "") + ("#define NXU_FLAGS_IN_CTX\n" if stem in shared else "") +
                '#include "nxrecomp/game_unit.h"\n'
                f"static constexpr int nxu_full_fences[] = {{{', '.join(map(str, full[stem] or [0]))}}};\n"
                # A call may use the Ctx it is given but keeps no pointer to it, so the caller's registers stay private to it.
                "#pragma clang attribute push(__attribute__((noescape)), apply_to = variable(is_parameter))\n"
                f'#include "{source.as_posix()}"\n'
                "#pragma clang attribute pop\n").encode()
        dest = folder / source.name
        if not dest.is_file() or dest.read_bytes() != text:
            dest.write_bytes(text)


if __name__ == "__main__":
    # <module> <its image> <its address, hexadecimal> <folder for the wrappers>; the units' paths on stdin, one per line
    module, image_path, address, target = sys.argv[1:]
    paths = [Path(row) for row in sys.stdin.read().splitlines() if row]
    try:
        wrap(module, {p.stem: p for p in paths}, Path(image_path).read_bytes(), int(address, 16), Path(target))
    except Unsupported as problem:
        sys.exit(str(problem))
