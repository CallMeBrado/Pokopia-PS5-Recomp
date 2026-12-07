#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Prepare a private copy of Pokopia Recomp's headers for the PS5 main-module build."""

import hashlib
from pathlib import Path
import sys


# nxrecomp/ctx.h and cxx.h use relative includes. Copy their siblings together so
# only the selected translation units see the replacement, without editing the SDK.
PACKED = r"""#if defined(POKOPIA_PACKED_FLOAT32) && defined(__x86_64__) && defined(__clang__)
typedef float NxFloat4 __attribute__((vector_size(16)));
static __attribute__((noinline)) void v_repair_nan4(V128 *out, const V128 *a, const V128 *b, unsigned mask) {
    for (int i = 0; i < 4; ++i)
        if (mask & (1u << i))
            out->f[i] = fp_nan_result32(2, a->f[i], b->f[i], 0);
}

__attribute__((always_inline)) static inline void v_f3v(V128 *d, const V128 *pn, const V128 *pm, int op, int dbl, int n) {
    if (!dbl && n == 4 && (unsigned)op <= F_MUL) {
        const V128 a = *pn, b = *pm;
        V128 r;
        NxFloat4 left, right, value;
        __builtin_memcpy(&left, &a, sizeof left);
        __builtin_memcpy(&right, &b, sizeof right);
        if (op == F_ADD) value = left + right;
        else if (op == F_SUB) value = left - right;
        else value = left * right;
        __builtin_memcpy(&r, &value, sizeof r);
        /* Check the arithmetic result as the scalar helper does. A floating
         * comparison also preserves its MXCSR denormal-operand flag. */
        const NxFloat4 nan_lanes = __builtin_ia32_cmpps(value, value, 3);
        const unsigned mask = (unsigned)__builtin_ia32_movmskps(nan_lanes);
        if (__builtin_expect(mask != 0, 0)) {
            /* Copies: passing the addresses of a, b and r (pointers into the Ctx) to the out-of-line repair made
             * every vector value live in memory, a store and reload per operation (12-07: a quarter of the job
             * threads' time in one culling loop). */
            V128 ra = a, rb = b, rr = r;
            v_repair_nan4(&rr, &ra, &rb, mask);
            r = rr;
        }
        *d = r;
        return;
    }
    v_f3v_scalar(d, pn, pm, op, dbl, n);
}
#else
#define v_f3v v_f3v_scalar
#endif"""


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


def patch_fpexact(original):
    text = original.replace(b"\r\n", b"\n")
    if text.count(RSQRTE_SEARCH) != 1:
        raise ValueError("Unsupported nxrecomp/fpexact.h for the PS5 FRSQRTE table")
    search = RSQRTE_SEARCH.replace(b"recip_sqrt_estimate(", b"recip_sqrt_estimate_search(", 1)
    return text.replace(RSQRTE_SEARCH, search + b"\n" + RSQRTE_TABLE)


def prepare(source, destination, flags):
    headers = {path.name: path.read_bytes() for path in source.glob("*.h")}
    original = headers["neon.h"].replace(b"\r\n", b"\n")
    # The splice relies on the scalar operation ordering and NaN rules of this version.
    if hashlib.sha256(original).hexdigest() != "cc667aceafa6db6e9c6977a64b91f9926e68b08c58d1d07535ac41fe81813b9b":
        raise ValueError("Unsupported nxrecomp/neon.h for the PS5 packed-float helper")
    signature = b"static inline void v_f3v("
    start = original.index(signature)
    end = original.index(b"\n}", start) + 2
    scalar = original[start:end].replace(b"v_f3v(", b"v_f3v_scalar(", 1)
    headers["neon.h"] = original[:start] + scalar + b"\n\n" + PACKED.encode() + original[end:]
    headers["fpexact.h"] = patch_fpexact(headers["fpexact.h"])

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
