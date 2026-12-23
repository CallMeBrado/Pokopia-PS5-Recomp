/* SPDX-License-Identifier: GPL-3.0-or-later
 * Compares every packed vector helper (neon_packed.h) with the scalar one it replaces, and the local flags of game_unit.h
 * with the ones in the Ctx, on unusual and random registers. With Recompia's headers also run it with -DNXU_LOCAL_REGISTERS.
 *   python prepare-packed-floats.py <nxrecomp headers> <dir>    prints the folder with the prepared copy
 *   clang++ -std=c++20 -O2 -march=znver2 -ffp-contract=off -I <folder>/include test_neon_packed.cpp -o test && ./test */
#include <nxrecomp/cxx.h>
/* the recompiler's own flag helpers, before game_unit.h replaces them */
static int plain_cond(const Ctx *c, int cc) { return cond(c, cc); }
static uint64_t plain_adds64(Ctx *c, uint64_t a, uint64_t b, uint32_t carry) { return adds64(c, a, b, carry); }
static uint32_t plain_adds32(Ctx *c, uint32_t a, uint32_t b, uint32_t carry) { return adds32(c, a, b, carry); }
static void plain_logic(Ctx *c, uint64_t r, bool wide) { if (wide) logic64(c, r); else logic32(c, (uint32_t)r); }
static void plain_set(Ctx *c, int nzcv) { set_nzcv(c, nzcv); }
static uint64_t plain_get(const Ctx *c) { return get_nzcv(c); }
static void plain_fcmp(Ctx *c, double a, double b) { fcmp(c, a, b); }
#include "game_unit.h"
#undef C
#include <cstdio>
#include <cstdlib>
#include <initializer_list>

/* A mod's hook in the middle of a function: sees the flags and turns them around. */
static uint64_t hook_saw;
static int hook(Ctx *c) { hook_saw = plain_get(c); plain_set(c, ~(int)(hook_saw >> 28) & 15); return (int)(hook_saw >> 28) & 1; }
extern "C" {
void (nx_site_inline)(__attribute__((noescape)) Ctx *c, uint64_t) { hook(c); }
int (nx_site_midhook)(__attribute__((noescape)) Ctx *c, uint64_t) { return hook(c); }
}

extern "C" { void stx_diag(__attribute__((noescape)) Ctx *, uint64_t, uint64_t, uint64_t, uint64_t, int) {} }

static uint64_t seed = 88172645463325252ull;
static uint64_t next() { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return seed; }

static uint32_t word() {
    static const uint32_t special[] = {0, 0x80000000u, 1, 0x80000001u, 0x007fffffu, 0x00800000u, 0x00ffffffu, 0x01000000u, 0x3f800000u,
        0xbf800000u, 0x3f000000u, 0x7f7fffffu, 0xff7fffffu, 0x7f800000u, 0xff800000u, 0x7fc00000u, 0xffc00000u, 0x7fc12345u,
        0x7f812345u, 0xffa00001u, 0x4f000000u, 0xcf000000u, 0x4effffffu, 0x4f800000u, 0x7e800000u, 0x7e000000u, 0x7fffffffu, 0xffffffffu};
    const uint64_t r = next();
    switch ((r >> 60) & 7) {
    case 0: return special[(r >> 32) % (sizeof special / sizeof *special)];
    case 1: return (uint32_t)r;
    case 2: return (uint32_t)(r % 41) - 20;
    default: return fp_bits32((float)((int32_t)(r % 2000001) - 1000000) / 1024.0f);    /* ordinary numbers */
    }
}
static V128 reg() {
    static const uint64_t special[] = {0, 1ull << 63, 1, 0x7ff0000000000000ull, 0xfff0000000000000ull, 0x7ff8000000000000ull,
        0x7ff0000000000123ull, 0xfff8000000000001ull, 0x3ff0000000000000ull, 0x0010000000000000ull, 0x7fefffffffffffffull};
    V128 v;
    const uint64_t r = next();
    if ((r & 7) == 0) for (int i = 0; i < 2; ++i) v.d[i] = special[next() % (sizeof special / sizeof *special)];
    else if ((r & 7) == 1) for (int i = 0; i < 2; ++i) v.df[i] = (double)((int64_t)(next() % 200001) - 100000) / 64;
    else if ((r & 7) == 2) for (int i = 0; i < 16; ++i) v.b[i] = (uint8_t)(next() % 70);
    else for (int i = 0; i < 4; ++i) v.w[i] = word();
    return v;
}

static unsigned long long checks;
static void same(const V128 &want, const V128 &got, const char *what, const V128 &d, const V128 &n, const V128 &m) {
    ++checks;
    if (want.d[0] == got.d[0] && want.d[1] == got.d[1]) return;
    printf("%s differs\n", what);
    for (const V128 *v : {&d, &n, &m, &want, &got}) printf("  %08x %08x %08x %08x\n", v->w[0], v->w[1], v->w[2], v->w[3]);
    exit(1);
}

#define CHECK(scalar, packed) do { \
        for (int k_ = 0; k_ < rounds; ++k_) { \
            const V128 d0 = reg(), n = reg(), m = reg(); \
            V128 a, b, d; \
            d = d0; scalar; a = d; \
            d = d0; packed; b = d; \
            same(a, b, #packed, d0, n, m); \
        } } while (0)
#define F3(op, dbl, count) CHECK(v_f3v_scalar(&d, &n, &m, op, dbl, count), v_f3v(&d, &n, &m, op, dbl, count))
#define FE(op, dbl, count, lane) CHECK(v_f3e_scalar(&d, &n, &m, lane, op, dbl, count), v_f3e(&d, &n, &m, lane, op, dbl, count))
#define F3ALL(op) F3(op, 0, 1); F3(op, 0, 2); F3(op, 0, 4); F3(op, 1, 1); F3(op, 1, 2)
#define FEALL(op) FE(op, 0, 1, 0); FE(op, 0, 1, 3); FE(op, 0, 2, 1); FE(op, 0, 4, 0); FE(op, 0, 4, 1); FE(op, 0, 4, 2); FE(op, 0, 4, 3); \
        FE(op, 1, 1, 0); FE(op, 1, 2, 1)
#define F1(op, dbl, count) CHECK(v_f1v_scalar(&d, &n, op, dbl, count), v_f1v(&d, &n, op, dbl, count))
#define F1ALL(op) F1(op, 0, 1); F1(op, 0, 2); F1(op, 0, 4); F1(op, 1, 1); F1(op, 1, 2)
#define SIZES(X, op) X(op, 0, 8); X(op, 0, 16); X(op, 1, 4); X(op, 1, 8); X(op, 2, 2); X(op, 2, 4); X(op, 3, 1); X(op, 3, 2)
#define I3(op, sz, count) CHECK(v_i3v_scalar(&d, &n, &m, op, sz, count), v_i3v(&d, &n, &m, op, sz, count))
#define I1(op, sz, count) CHECK(v_i1v_scalar(&d, &n, op, sz, count), v_i1v(&d, &n, op, sz, count))
#define SHIFT(by, sz, count) CHECK(v_shift_scalar(&d, &n, by, sz, 0, count), v_shift(&d, &n, by, sz, 0, count)); \
        CHECK(v_shift_scalar(&d, &n, by, sz, 1, count), v_shift(&d, &n, by, sz, 1, count)); \
        CHECK(v_shift_scalar(&d, &n, by, sz, 2, count), v_shift(&d, &n, by, sz, 2, count))
#define SHLL(by, sz) CHECK(v_shll_scalar(&d, &n, by, sz, 0, 0), v_shll(&d, &n, by, sz, 0, 0)); CHECK(v_shll_scalar(&d, &n, by, sz, 1, 0), v_shll(&d, &n, by, sz, 1, 0)); \
        CHECK(v_shll_scalar(&d, &n, by, sz, 0, 1), v_shll(&d, &n, by, sz, 0, 1)); CHECK(v_shll_scalar(&d, &n, by, sz, 1, 1), v_shll(&d, &n, by, sz, 1, 1))
#define XTN(sz) CHECK(v_xtn_scalar(&d, &n, sz, 0), v_xtn(&d, &n, sz, 0)); CHECK(v_xtn_scalar(&d, &n, sz, 1), v_xtn(&d, &n, sz, 1))
#define ADDV(op, sz, count) CHECK(v_addv_scalar(&d, &n, sz, count), v_addv(&d, &n, sz, count))
#define BITSEL(kind) CHECK(v_bitsel_scalar(&d, &n, &m, kind, 0), v_bitsel(&d, &n, &m, kind, 0)); CHECK(v_bitsel_scalar(&d, &n, &m, kind, 1), v_bitsel(&d, &n, &m, kind, 1))
#define DUP(op, sz, count) CHECK(v_dup_scalar(&d, n.d[0], sz, count), v_dup(&d, n.d[0], sz, count))
#define EXT(imm) CHECK(v_ext_scalar(&d, &n, &m, imm, 1), v_ext(&d, &n, &m, imm, 1)); \
        CHECK(v_ext_scalar(&d, &n, &m, (imm) & 7, 0), v_ext(&d, &n, &m, (imm) & 7, 0))
#define PERM(op, sz, count) CHECK(v_perm_scalar(&d, &n, &m, op, sz, count), v_perm(&d, &n, &m, op, sz, count))
#define PERMALL(op) PERM(op, 0, 8); PERM(op, 0, 16); PERM(op, 1, 4); PERM(op, 1, 8); PERM(op, 2, 2); PERM(op, 2, 4); PERM(op, 3, 2)
#define GETSET(sz, lane) CHECK((vset)(&d, sz, lane, (vget)(&n, sz, lane)), vset(&d, sz, lane, vget(&n, sz, lane)))
#define TBL(len, q, tbx) for (int k = 0; k < rounds; ++k) { \
        static Ctx a, b; \
        for (int i = 0; i < 32; ++i) a.v[i] = b.v[i] = reg(); \
        for (int i = 0; i < 16; ++i) a.v[9].b[i] = b.v[9].b[i] = (uint8_t)(next() % 80 + (next() % 9 ? 0 : 176)); \
        const V128 d0 = a.v[4]; \
        v_tbl_scalar(&a, 4, 30, len, 9, q, tbx); v_tbl(&b, 4, 30, len, 9, q, tbx); \
        same(a.v[4], b.v[4], "tbl", d0, a.v[30], a.v[9]); }

static uint64_t whole() {
    static const uint64_t special[] = {0, 1, ~0ull, 1ull << 63, ~(1ull << 63), 1ull << 31, 0x7fffffff, 0xffffffff, 0xffffffff80000000ull};
    const uint64_t r = next();
    return r & 1 ? special[(r >> 32) % (sizeof special / sizeof *special)] : r & 2 ? (uint64_t)((int64_t)r >> 58) : next();
}
#ifdef NXU_LOCAL_REGISTERS
/* Recompia's own flags. compare: 64 or 32 after a - b, whose conditions fx_cc_sub... reads from the operands */
template <int CC>
static void same_conditions(const Ctx *c, const NxF &F, int compare = 0) {
    ++checks;
    const bool want = plain_cond(c, CC) != 0;
    if (want != fx_cond(F, CC) || plain_get(c) != fx_get_nzcv(F) || (compare == 64 && want != (fx_cc_sub64(F, CC) != 0))
        || (compare == 32 && want != (fx_cc_sub32(F, CC) != 0))) { printf("condition %d differs\n", CC); exit(1); }
    if constexpr (CC < 15) same_conditions<CC + 1>(c, F, compare);
}
static void flags(int rounds) {
    static Ctx plain;
    Ctx *const c = &plain;
    NxF F = {c->N, c->Z, c->C, c->V, 0, 0};
    for (int i = 0; i < rounds; ++i) {
        const uint64_t a = whole(), b = next() % 4 ? whole() : a;
        const V128 x = reg(), y = reg();
        for (uint32_t carry = 0; carry < 2; ++carry) {
            if (plain_adds64(c, a, ~b, carry) != fx_adds64(F, a, ~b, carry)) exit(printf("adds64 differs\n"));
            same_conditions<0>(c, F, carry ? 64 : 0);
            if (plain_adds32(c, (uint32_t)a, ~(uint32_t)b, carry) != fx_adds32(F, (uint32_t)a, ~(uint32_t)b, carry)) exit(printf("adds32 differs\n"));
            same_conditions<0>(c, F, carry ? 32 : 0);
        }
        plain_logic(c, a, true); fx_logic64(F, a); same_conditions<0>(c, F);
        plain_logic(c, a, false); fx_logic32(F, (uint32_t)a); same_conditions<0>(c, F);
        plain_fcmp(c, x.df[0], y.df[0]); fx_fcmp(F, x.df[0], y.df[0]); same_conditions<0>(c, F);
        plain_fcmp(c, x.f[0], y.f[0]); fx_fcmp(F, (double)x.f[0], (double)y.f[0]); same_conditions<0>(c, F);
        /* the copies around a call are gone, a function's start still reads the Ctx, a hook sees and sets the flags */
        plain_set(c, (int)(a & 15)); fx_set_nzcv(F, (int)(b & 15));
        c->N = F.N; c->Z = F.Z; c->C = F.C; c->V = F.V;
        if (plain_get(c) != (a & 15) << 28) exit(printf("a copy to the Ctx is left\n"));
        F.N = c->N; F.Z = c->Z; F.C = c->C; F.V = c->V;
        if (fx_get_nzcv(F) != (b & 15) << 28) exit(printf("a copy from the Ctx is left\n"));
        { NxF G = {c->N, c->Z, c->C, c->V, 0, 0}; same_conditions<0>(c, G); }
        if (nx_site_midhook(c, 0) != (int)(b & 1) || hook_saw != (b & 15) << 28 || fx_get_nzcv(F) != (~b & 15) << 28) exit(printf("the hook's flags differ\n"));
        same_conditions<0>(c, F);
        nx_site_inline(c, 0);
        if (hook_saw != (~b & 15) << 28 || fx_get_nzcv(F) != (b & 15) << 28) exit(printf("the inline hook's flags differ\n"));
        same_conditions<0>(c, F);
    }
}
#else
template <int CC>
static void same_conditions(const Ctx *c, const nxu::Flags &nxu_flags) {
    ++checks;
    if ((plain_cond(c, CC) != 0) != (cond(c, CC)) || plain_get(c) != get_nzcv(c)) { printf("condition %d differs\n", CC); exit(1); }
    if constexpr (CC < 15) same_conditions<CC + 1>(c, nxu_flags);
}
static void flags(int rounds) {
    static Ctx plain;
    Ctx *const c = &plain;
    nxu::Flags nxu_flags{};
    for (int i = 0; i < rounds; ++i) {
        const uint64_t a = whole(), b = next() % 4 ? whole() : a;
        const V128 x = reg(), y = reg();
        for (uint32_t carry = 0; carry < 2; ++carry) {
            if (plain_adds64(c, a, ~b, carry) != adds64(c, a, ~b, carry)) exit(printf("adds64 differs\n"));
            same_conditions<0>(c, nxu_flags);
            if (plain_adds32(c, (uint32_t)a, ~(uint32_t)b, carry) != adds32(c, (uint32_t)a, ~(uint32_t)b, carry)) exit(printf("adds32 differs\n"));
            same_conditions<0>(c, nxu_flags);
        }
        plain_logic(c, a, true); logic64(c, a); same_conditions<0>(c, nxu_flags);
        plain_logic(c, a, false); logic32(c, (uint32_t)a); same_conditions<0>(c, nxu_flags);
        plain_set(c, (int)(a & 15)); set_nzcv(c, (int)(a & 15)); same_conditions<0>(c, nxu_flags);
        plain_fcmp(c, x.df[0], y.df[0]); fcmp(c, x.df[0], y.df[0]); same_conditions<0>(c, nxu_flags);
        plain_fcmp(c, x.f[0], y.f[0]); fcmp(c, (double)x.f[0], (double)y.f[0]); same_conditions<0>(c, nxu_flags);
        plain_fcmp(c, x.f[1], x.f[1]); fcmp(c, (double)x.f[1], (double)x.f[1]); same_conditions<0>(c, nxu_flags);
        /* a function's start reads the Ctx, a hook sees and sets the flags */
        plain_set(c, (int)(a & 15)); nxu_flags = nxu::from(c); same_conditions<0>(c, nxu_flags);
        plain_set(c, 0);
        if (nx_site_midhook(c, 0) != (int)(a & 1) || hook_saw != (a & 15) << 28) exit(printf("the hook's flags differ\n"));
        same_conditions<0>(c, nxu_flags);
        plain_set(c, 0); nx_site_inline(c, 0);
        if (hook_saw != (~a & 15) << 28) exit(printf("the inline hook's flags differ\n"));
        same_conditions<0>(c, nxu_flags);
    }
}
#endif

int main(int argc, char **argv) {
    const int rounds = argc > 1 ? atoi(argv[1]) : 200000;
    flags(rounds);
    F3ALL(F_ADD); F3ALL(F_SUB); F3ALL(F_MUL); F3ALL(F_DIV); F3ALL(F_MLA); F3ALL(F_MLS); F3ALL(F_MAX); F3ALL(F_MIN); F3ALL(F_MAXNM);
    F3ALL(F_MINNM); F3ALL(F_ABD); F3ALL(F_CMEQ); F3ALL(F_CMGE); F3ALL(F_CMGT); F3ALL(F_RECPS); F3ALL(F_RSQRTS);
    F3(F_ADDP, 0, 2); F3(F_ADDP, 0, 4); F3(F_ADDP, 1, 2);
    FEALL(F_MUL); FEALL(F_MLA); FEALL(F_MLS);
    F1ALL(F1_ABS); F1ALL(F1_NEG); F1ALL(F1_SQRT); F1ALL(F1_RSQRTE); F1ALL(F1_RECPE); F1ALL(F1_SCVTF); F1ALL(F1_UCVTF); F1ALL(F1_CVTZS);
    F1ALL(F1_CVTZU); F1ALL(F1_CMEQ0); F1ALL(F1_CMGT0); F1ALL(F1_CMGE0); F1ALL(F1_CMLT0); F1ALL(F1_CMLE0);
    SIZES(I3, I_ADD); SIZES(I3, I_SUB); SIZES(I3, I_MUL); SIZES(I3, I_CMEQ); SIZES(I3, I_CMGT); SIZES(I3, I_CMHI); SIZES(I3, I_CMGE);
    SIZES(I3, I_CMHS); SIZES(I3, I_CMTST); SIZES(I3, I_SQADD); SIZES(I3, I_UQADD); SIZES(I3, I_SQSUB); SIZES(I3, I_UQSUB); SIZES(I3, I_MLA);
    SIZES(I1, I1_NOT); SIZES(I1, I1_NEG); SIZES(I1, I1_ABS); SIZES(I1, I1_CMEQ0); SIZES(I1, I1_CNT);
    I1(I1_REV64, 0, 8); I1(I1_REV64, 0, 16); I1(I1_REV64, 1, 4); I1(I1_REV64, 1, 8); I1(I1_REV64, 2, 2); I1(I1_REV64, 2, 4);
    SHIFT(1, 0, 8); SHIFT(7, 0, 16); SHIFT(1, 1, 4); SHIFT(15, 1, 8); SHIFT(1, 2, 2); SHIFT(31, 2, 4); SHIFT(7, 2, 4); SHIFT(9, 3, 1); SHIFT(63, 3, 2);
    CHECK(v_shift_scalar(&d, &n, 16, 1, 1, 8), v_shift(&d, &n, 16, 1, 1, 8)); CHECK(v_shift_scalar(&d, &n, 32, 2, 1, 4), v_shift(&d, &n, 32, 2, 1, 4));
    CHECK(v_shift_scalar(&d, &n, 16, 1, 2, 8), v_shift(&d, &n, 16, 1, 2, 8)); CHECK(v_shift_scalar(&d, &n, 32, 2, 2, 4), v_shift(&d, &n, 32, 2, 2, 4));
    SHLL(0, 0); SHLL(3, 0); SHLL(0, 1); SHLL(15, 1); SHLL(0, 2); SHLL(20, 2);
    XTN(0); XTN(1); XTN(2);
    SIZES(ADDV, 0); SIZES(DUP, 0);
    BITSEL(1); BITSEL(2); BITSEL(3);
    EXT(0); EXT(1); EXT(2); EXT(3); EXT(4); EXT(5); EXT(6); EXT(7); EXT(8); EXT(9); EXT(10); EXT(11); EXT(12); EXT(13); EXT(14); EXT(15);
    PERMALL(1); PERMALL(2); PERMALL(3); PERMALL(5); PERMALL(6); PERMALL(7);
    GETSET(0, 0); GETSET(0, 15); GETSET(1, 3); GETSET(1, 7); GETSET(2, 0); GETSET(2, 1); GETSET(2, 2); GETSET(2, 3); GETSET(3, 0); GETSET(3, 1);
    TBL(1, 0, 0); TBL(1, 1, 0); TBL(2, 1, 0); TBL(3, 0, 0); TBL(4, 1, 0); TBL(1, 1, 1); TBL(2, 0, 1); TBL(4, 1, 1);
    printf("%llu comparisons, all equal\n", checks);
}
