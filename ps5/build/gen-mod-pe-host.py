#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Write gfx-bridge/mod_pe_host.inc: the Modtopia host table as a Windows mod (mod.dll, Microsoft x64 calling
convention) calls it, from the SDK's modtopia.h.

Each MtHost function gets an ms_abi function that calls the real one. A function pointer a
mod hands over (a hook, an event handler, a network or question answer, a settings callback, a deferred call) is
wrapped: the host gets a System V trampoline and a small record of the mod's function and user pointer, and the
trampoline calls the mod's function the Microsoft way. provide/find exchange other mods' tables, whose functions are of
the other calling convention: refused for Windows mods.

    python gen-mod-pe-host.py third_party/modtopia/sdk/include/modtopia/modtopia.h gfx-bridge/mod_pe_host.inc
"""
import re
import sys
from pathlib import Path

# the callback types a mod passes, with the trampoline that calls one (gfx-bridge/mod_pe.c)
WRAPPED = {"MtHookFn": "pe_hook_tramp", "MtEventFn": "pe_event_tramp", "MtNetFn": "pe_net_tramp",
           "MtAnswerFn": "pe_answer_tramp", "MtConfigFn": "pe_config_tramp",
           "void (*fn)(MtMod *mod, void *user)": "pe_defer_tramp"}
REFUSED = {"provide", "find"}


def split_params(text):
    out, depth, cur = [], 0, ""
    for ch in text:
        if ch == "," and depth == 0:
            out.append(cur.strip())
            cur = ""
            continue
        depth += ch == "("
        depth -= ch == ")"
        cur += ch
    if cur.strip():
        out.append(cur.strip())
    return out


def main():
    header, out = Path(sys.argv[1]), Path(sys.argv[2])
    text = header.read_text(encoding="utf-8")
    body = text[text.index("struct MtHost {"):]
    body = body[:body.index("\n};")]
    body = re.sub(r"/\*.*?\*/", "", body, flags=re.S)
    fields = re.findall(r"^\s*([A-Za-z_][\w \*]*?)\s*\(\*\s*(\w+)\)\((.*?)\);", body, flags=re.M | re.S)
    lines = ["/* The Modtopia host table for Windows mods (ms_abi), written by ps5/build/gen-mod-pe-host.py from",
             " * third_party/modtopia/sdk/include/modtopia/modtopia.h: do not edit. %d functions. */" % len(fields), ""]
    assigns = []
    for ret, name, params in fields:
        ret = " ".join(ret.split())
        params = " ".join(params.split())
        plist = [] if params in ("", "void") else split_params(params)
        decl, call = [], []
        for i, p in enumerate(plist):
            if p == "void (*fn)(MtMod *mod, void *user)":
                decl.append("void *fn")
                call.append("(void (*)(MtMod *, void *))pe_defer_tramp")
                continue
            m = re.match(r"(.*?)(\w+)$", p)
            ptype, pname = m.group(1).strip(), m.group(2)
            decl.append("%s %s" % (ptype, pname))
            if ptype in WRAPPED:
                call.append("%s" % WRAPPED[ptype])
            else:
                call.append(pname)
        # the mod's user pointer becomes a record of (its function, its user pointer)
        wrap = next((p for p in plist if p.split()[0] in WRAPPED or p.startswith("void (*fn)")), None)
        if wrap:
            fn_name = "fn" if wrap.startswith("void (*fn)") else re.match(r".*?(\w+)$", wrap).group(1)
            call = [("pe_wrap(%s, user)" % fn_name) if c == "user" else c for c in call]
        args = ", ".join(decl) if decl else "void"
        lines.append("static PE_MS %s pe_%s(%s)" % (ret, name, args))
        lines.append("{")
        if name in REFUSED:
            lines += ["    (void)%s;" % p.split()[-1].lstrip("*") for p in decl]
            lines.append("    return %s;" % ("NULL" if "*" in ret else "MT_ERR_STATE"))
        else:
            expr = "pe_host->%s(%s)" % (name, ", ".join(call))
            if wrap:
                lines.append("    if (!%s)" % ("fn" if wrap.startswith("void (*fn)") else re.match(r".*?(\w+)$", wrap).group(1)))
                lines.append("        return pe_host->%s(%s);" % (name, ", ".join(
                    ("NULL" if c.startswith("pe_") and c.endswith("tramp") or c.startswith("(void (*)") else
                     "user" if c.startswith("pe_wrap(") else c) for c in call)))
            lines.append("    %s%s;" % ("" if ret == "void" else "return ", expr))
        lines.append("}")
        lines.append("")
        assigns.append("    *(void **)&t->%s = (void *)pe_%s; /* its type is the System V one */" % (name, name))
    lines.append("static void pe_fill_host(MtHost *t)")
    lines.append("{")
    lines += assigns
    lines.append("}")
    out.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")
    print("%s: %d functions" % (out, len(fields)))


if __name__ == "__main__":
    main()
