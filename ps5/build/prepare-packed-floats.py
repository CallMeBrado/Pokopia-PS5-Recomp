#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Prepare a private copy of the recompiler's headers for the PS5 game-module build: Pokopia Recomp's (game 2.0.1, sdk and
subsdk0) or Recompia's (game 3.0.0's main), which differ in ctx.h and in locals.h."""

import hashlib
from pathlib import Path
import re
import sys


# nxrecomp/ctx.h and cxx.h use relative includes, so their siblings are copied together. The recompiled game code is built
# against this copy; the runtime keeps the original headers.

# neon.h's helpers that neon_packed.h replaces. They stay as v_..._scalar: the reference, and the unusual cases.
REPLACED = [b"v_f3v", b"v_f3e", b"v_f1v", b"v_i3v", b"v_i1v", b"v_shift", b"v_shll", b"v_xtn", b"v_addv", b"v_bitsel", b"v_dup",
            b"v_ext", b"v_perm", b"v_tbl"]

# Whole 128-bit registers instead of halves or a memcpy: see load() in neon_packed.h.
CTX_EDITS = [
    (b"    double df[2];    double f64[2];\n} V128;",
     b"    double df[2];    double f64[2];\n"
     b"    V128 &operator=(const V128 &o) { *(__m128i *)this = *(const __m128i *)&o; return *this; }\n} V128;"),
    # The PS5 SDK's sys/cdefs.h defines __restrict as nothing in C++. The game's functions take `Ctx *__restrict c`; without it
    # every write to game memory may change any guest register, and the compiler reloads them all.
    (b"#include <math.h>\n", b"#include <math.h>\n#include <immintrin.h>\n#undef __restrict\n"),
    # The runtime's functions keep no pointer to the Ctx they are given (see game_units.py).
    (b"void call_indirect(Ctx *c, uint64_t addr);\n",
     b"#pragma clang attribute push(__attribute__((noescape)), apply_to = variable(is_parameter))\n"
     b"void call_indirect(Ctx *c, uint64_t addr);\n"),
    (b"void stx_diag(Ctx *c, uint64_t a, uint64_t expected, uint64_t seen, uint64_t v, int bits);\n",
     b"void stx_diag(Ctx *c, uint64_t a, uint64_t expected, uint64_t seen, uint64_t v, int bits);\n"
     b"#pragma clang attribute pop\n"),
    # c->C of an ADC, by way of game_unit.h
    (b"} Ctx;\n", b"    static uint64_t flag_value(bool flag) { return flag; }\n} Ctx;\n"),
    (b"static inline V128 rdv(uint64_t a, int n) { V128 v; v.d[0] = 0; v.d[1] = 0; memcpy(&v, (void *)(uintptr_t)a, (size_t)n); return v; }",
     b"static inline V128 rdv(uint64_t a, int n) {\n"
     b"    const void *p = (const void *)(uintptr_t)a; V128 v; __m128i x = _mm_setzero_si128();\n"
     b"    if (n == 16) x = _mm_loadu_si128((const __m128i *)p);\n"
     b"    else if (n == 8) x = _mm_loadl_epi64((const __m128i *)p);\n"
     b"    else if (n == 4) x = _mm_loadu_si32(p);\n"
     b"    else memcpy(&x, p, (size_t)n);\n"
     b"    *(__m128i *)&v = x; return v;\n}"),
    (b"static inline void wrv(uint64_t a, const V128 *v, int n) { memcpy((void *)(uintptr_t)a, v, (size_t)n); }",
     b"static inline void wrv(uint64_t a, const V128 *v, int n) {\n"
     b"    if (n == 16) _mm_storeu_si128((__m128i *)(uintptr_t)a, *(const __m128i *)v);\n"
     b"    else memcpy((void *)(uintptr_t)a, v, (size_t)n);\n}"),
    (b"static inline void vzero(V128 *v) { v->d[0] = 0; v->d[1] = 0; }",
     b"static inline void vzero(V128 *v) { *(__m128i *)v = _mm_setzero_si128(); }"),
]

# Recompia only: its functions keep the flags in a local "NxF F" and copy them to and from the Ctx around every call and at
# every return, where nothing reads them (game_units.py checks that). These types let the copies vanish; a function's start
# still takes them from the Ctx, which costs nothing unless they are used. See game_unit.h.
FLAG_TYPES = b"""
#define NXU_FLAG __attribute__((always_inline)) inline
struct NxFlagWord;
struct NxCtxFlag {             /* N, Z, C or V in the Ctx */
    uint32_t value;
    NXU_FLAG NxCtxFlag &operator=(uint32_t v) { value = v; return *this; }
    NXU_FLAG NxCtxFlag &operator=(const NxFlagWord &flag);
    NXU_FLAG operator uint32_t() const { return value; }
};
struct NxFlagWord {            /* the same in a function's own flags */
    uint32_t value;
    NXU_FLAG NxFlagWord(const NxCtxFlag &flag) : value(flag.value) {}
    NXU_FLAG NxFlagWord &operator=(uint32_t v) { value = v; return *this; }
    NXU_FLAG operator uint32_t() const { return value; }
#ifdef NXU_FLAGS_IN_CTX
    NXU_FLAG NxFlagWord &operator=(const NxCtxFlag &flag) { value = flag.value; return *this; }
#else
    NXU_FLAG NxFlagWord &operator=(const NxCtxFlag &) { return *this; }
#endif
};
#ifdef NXU_FLAGS_IN_CTX
NXU_FLAG NxCtxFlag &NxCtxFlag::operator=(const NxFlagWord &flag) { value = flag.value; return *this; }
#else
NXU_FLAG NxCtxFlag &NxCtxFlag::operator=(const NxFlagWord &) { return *this; }
#endif
"""
RECOMPIA_CTX_EDITS = [
    (b"    double df[2];    double f64[2];\n    V128 &operator=(const V128 &o) { *(__m128i *)this = *(const __m128i *)&o; return *this; }\n} V128;\n",
     b"    double df[2];    double f64[2];\n    V128 &operator=(const V128 &o) { *(__m128i *)this = *(const __m128i *)&o; return *this; }\n} V128;\n"
     + FLAG_TYPES),
    (b"    uint32_t N, Z, C, V;         /* PSTATE.NZCV, each 0 or 1 */", b"    NxCtxFlag N, Z, C, V;        /* PSTATE.NZCV, each 0 or 1 */"),
]
RECOMPIA_LOCALS_EDITS = [
    (b"    uint32_t N, Z, C, V;   // packed flags, each 0 or 1\n", b"    NxFlagWord N, Z, C, V;   // packed flags, each 0 or 1\n"),
    (b"(b as added: ~x for a subtract) or the logic result (a)\n",
     b"(b as added: ~x for a subtract) or the logic result (a)\n    bool L = uint32_t(N) != uint32_t(V);   // signed less than\n"),
]


# 12-07: the Arm reciprocal square-root estimate (FRSQRTE) searched for its result one step at a time, up to ~380
# multiplies per lane: ~12% of the game's job-thread time in a busy scene. The same values come from a table made
# with that loop (a in 128..511); the loop stays in the header as recip_sqrt_estimate_search.
RSQRTE_SEARCH = b"""static inline uint32_t recip_sqrt_estimate(uint32_t a) {       /* a in 128..511 */
    if (a < 256) a = a * 2 + 1;
    else { a = (a >> 1) << 1; a = (a + 1) * 2; }
    uint32_t b = 512;
    while ((uint64_t)a * (b + 1) * (b + 1) < (1ull << 28)) b++;
    return (b + 1) / 2;
}"""
RSQRTE_TABLE = b"""static const uint16_t recip_sqrt_estimate_table[384] = {
    511, 509, 507, 505, 503, 501, 499, 498, 496, 494, 492, 490, 489, 487, 485, 484,
    482, 480, 479, 477, 475, 474, 472, 471, 469, 468, 466, 465, 463, 462, 460, 459,
    457, 456, 454, 453, 452, 450, 449, 448, 446, 445, 444, 442, 441, 440, 439, 437,
    436, 435, 434, 432, 431, 430, 429, 428, 426, 425, 424, 423, 422, 421, 420, 419,
    418, 416, 415, 414, 413, 412, 411, 410, 409, 408, 407, 406, 405, 404, 403, 402,
    401, 400, 399, 398, 397, 396, 396, 395, 394, 393, 392, 391, 390, 389, 388, 387,
    387, 386, 385, 384, 383, 382, 382, 381, 380, 379, 378, 377, 377, 376, 375, 374,
    374, 373, 372, 371, 370, 370, 369, 368, 367, 367, 366, 365, 365, 364, 363, 362,
    361, 361, 360, 360, 359, 359, 357, 357, 356, 356, 355, 355, 353, 353, 352, 352,
    351, 351, 349, 349, 348, 348, 347, 347, 346, 346, 344, 344, 343, 343, 342, 342,
    341, 341, 340, 340, 338, 338, 337, 337, 336, 336, 335, 335, 334, 334, 333, 333,
    332, 332, 331, 331, 330, 330, 328, 328, 327, 327, 326, 326, 325, 325, 324, 324,
    323, 323, 322, 322, 321, 321, 320, 320, 319, 319, 318, 318, 317, 317, 316, 316,
    316, 316, 315, 315, 314, 314, 313, 313, 312, 312, 311, 311, 310, 310, 309, 309,
    308, 308, 307, 307, 307, 307, 306, 306, 305, 305, 304, 304, 303, 303, 302, 302,
    302, 302, 301, 301, 300, 300, 299, 299, 298, 298, 298, 298, 297, 297, 296, 296,
    295, 295, 294, 294, 294, 294, 293, 293, 292, 292, 291, 291, 291, 291, 290, 290,
    289, 289, 289, 289, 288, 288, 287, 287, 286, 286, 286, 286, 285, 285, 284, 284,
    284, 284, 283, 283, 282, 282, 282, 282, 281, 281, 280, 280, 280, 280, 279, 279,
    278, 278, 278, 278, 277, 277, 276, 276, 276, 276, 275, 275, 275, 275, 274, 274,
    273, 273, 273, 273, 272, 272, 272, 272, 271, 271, 270, 270, 270, 270, 269, 269,
    269, 269, 268, 268, 267, 267, 267, 267, 266, 266, 266, 266, 265, 265, 265, 265,
    264, 264, 264, 264, 263, 263, 262, 262, 262, 262, 261, 261, 261, 261, 260, 260,
    260, 260, 259, 259, 259, 259, 258, 258, 258, 258, 257, 257, 257, 257, 256, 256,
};
static inline uint32_t recip_sqrt_estimate(uint32_t a) {       /* a in 128..511 */
    return recip_sqrt_estimate_table[a - 128];
}"""


def edit(text, edits, name):
    for old, new in edits:
        if text.count(old) != 1:
            raise ValueError(f"Unsupported nxrecomp/{name}: {old[:60]!r}")
        text = text.replace(old, new)
    return text


def patch_fpexact(original):
    search = RSQRTE_SEARCH.replace(b"recip_sqrt_estimate(", b"recip_sqrt_estimate_search(", 1)
    return edit(original.replace(b"\r\n", b"\n"), [
        (RSQRTE_SEARCH, search + b"\n" + RSQRTE_TABLE),
        # only reached for a NaN: out of the way of the code that runs
        (b"static inline float fp_nan_result32(", b"__attribute__((noinline, cold)) static float fp_nan_result32("),
        (b"static inline double fp_nan_result64(", b"__attribute__((noinline, cold)) static double fp_nan_result64("),
    ], "fpexact.h")


def estimate_tables():
    """The estimates of FRSQRTE and FRECPE, placed in the top fraction bits of a float (recip_*_estimate of fpexact.h)."""
    def root(a):
        a = a * 2 + 1 if a < 256 else ((a >> 1 << 1) + 1) * 2
        b = 512
        while a * (b + 1) * (b + 1) < 1 << 28:
            b += 1
        return (b + 1) // 2

    roots = [root(0x80 | (i & 255) >> 1 if i & 256 else 0x100 | i) for i in range(512)]
    inverses = [((1 << 19) // ((256 + i) * 2 + 1) + 1) // 2 for i in range(256)]
    text = "namespace nxp {\n"
    for name, values in ("rsqrte_table", roots), ("recpe_table", inverses):
        text += f"inline constexpr uint32_t {name}[{len(values)}] = {{\n"
        for i in range(0, len(values), 8):
            text += "    " + " ".join(f"0x{(v & 255) << 15:06x}," for v in values[i:i + 8]) + "\n"
        text += "};\n"
    return text + "}\n"


def patch_neon(original):
    # The packed versions rely on the results of exactly this version.
    if hashlib.sha256(original).hexdigest() != "cc667aceafa6db6e9c6977a64b91f9926e68b08c58d1d07535ac41fe81813b9b":
        raise ValueError("Unsupported nxrecomp/neon.h for the PS5 packed helpers")
    text = original
    for name in REPLACED:
        text = re.sub(rb"\b" + name + rb"\(", name + b"_scalar(", text)
    end = text.rindex(b"#endif")
    packed = Path(__file__).with_name("neon_packed.h").read_bytes().replace(b"\r\n", b"\n")
    return text[:end] + estimate_tables().encode() + packed + b"\n" + text[end:]


def prepare(source, destination, flags):
    headers = {path.name: path.read_bytes() for path in sorted(source.glob("*.h"))}
    headers["neon.h"] = patch_neon(headers["neon.h"].replace(b"\r\n", b"\n"))
    headers["fpexact.h"] = patch_fpexact(headers["fpexact.h"])
    headers["ctx.h"] = edit(headers["ctx.h"].replace(b"\r\n", b"\n"), CTX_EDITS, "ctx.h")
    if "locals.h" in headers:
        headers["ctx.h"] = edit(headers["ctx.h"], RECOMPIA_CTX_EDITS, "ctx.h")
        headers["locals.h"] = edit(headers["locals.h"].replace(b"\r\n", b"\n"), RECOMPIA_LOCALS_EDITS, "locals.h")

    headers["game_unit.h"] = Path(__file__).with_name("game_unit.h").read_bytes().replace(b"\r\n", b"\n")

    digest = hashlib.sha256(Path(__file__).with_name("compile-game.sh").read_bytes())
    for flag in flags:
        digest.update(flag.encode() + b"\0")
    for name, contents in sorted(headers.items()):
        digest.update(name.encode() + b"\0" + hashlib.sha256(contents).digest())
    directory = destination / digest.hexdigest()
    include = directory / "include" / "nxrecomp"
    include.mkdir(parents=True, exist_ok=True)
    for name, contents in headers.items():
        path = include / name
        if not path.exists() or path.read_bytes() != contents:
            path.write_bytes(contents)
    return directory


if __name__ == "__main__":
    print(prepare(Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3:]))
