/* SPDX-License-Identifier: GPL-3.0-or-later
 * Included in front of every unit of recompiled game code (game_units.py). Does two things to the code that
 * follows, both without changing what it computes (test_neon_packed.cpp).
 *
 * Flags. Pokopia Recomp (game 2.0.1, sdk, subsdk0) keeps N, Z, C and V in the Ctx: four stores for every compare. Recompia
 * (3.0.0's main; NXU_LOCAL_REGISTERS) has them in a local variable, but copies it to and from the Ctx around every call and at
 * every return. No function of the game reads flags that its callee has set (game_units.py checks that), so here they live in a
 * local variable of each function and stay there. The exceptions: a mod's hook in the middle of a function sees them and may set
 * them, and a function may begin with the flags of whoever continues in it. Both go through the Ctx. The units that call such a
 * function directly keep all flags there (NXU_FLAGS_IN_CTX).
 * Comparisons are also kept as such: the compiler cannot see "a < b" in the usual formula with the sign bits.
 *
 * Fences. The recompiler makes a full fence of every DMB. x86 needs no instruction for the load and store variants, nor for a
 * full one that follows a successful store-exclusive (a locked instruction). The unit's nxu_full_fences lists the lines of
 * the others. */
#ifndef POKOPIA_GAME_UNIT_H
#define POKOPIA_GAME_UNIT_H
#include <nxrecomp/cxx.h>

#define NXU_FN __attribute__((always_inline)) static inline
namespace nxu {

struct Flags {
    bool N, Z, C, V;
    bool L;            /* N != V: signed less than */
};

template <typename U, typename S, typename F>
NXU_FN U adds(F &f, U a, U b, uint32_t carry) {
    S sum;
    if (carry == 1) {                                  /* a + ~y + 1 is a - y: how the recompiler writes a compare */
        const U y = (U)~b;
        const U r = (U)(a - y);
        f.V = __builtin_sub_overflow((S)a, (S)y, &sum);
        f.N = (S)r < 0;
        f.Z = a == y;
        f.C = a >= y;
        f.L = (S)a < (S)y;
        return r;
    }
    const U r = (U)(a + b + carry);
    f.V = (((a ^ r) & (b ^ r)) >> (sizeof(U) * 8 - 1)) != 0;
    f.N = (S)r < 0;
    f.Z = r == 0;
    f.C = r < a || (carry && r == a);
    f.L = f.N != f.V;
    return r;
}
/* Recompia's flags also keep the operands, for fx_cc_... */
template <typename U, typename S, typename F>
NXU_FN U adds_kept(F &f, U a, U b, uint32_t carry) {
    f.a = a;
    f.b = b;
    return adds<U, S>(f, a, b, carry);
}
template <typename U, typename S, typename F>
NXU_FN U logic(F &f, U r) {
    f.N = (S)r < 0;
    f.L = (S)r < 0;
    f.Z = r == 0;
    f.C = false;
    f.V = false;
    return r;
}
template <typename U, typename S, typename F>
NXU_FN U logic_kept(F &f, U r) {
    f.a = r;
    return logic<U, S>(f, r);
}
template <typename F>
NXU_FN void set(F &f, int nzcv) {
    f.N = ((nzcv >> 3) & 1) != 0;
    f.Z = ((nzcv >> 2) & 1) != 0;
    f.C = ((nzcv >> 1) & 1) != 0;
    f.V = (nzcv & 1) != 0;
    f.L = f.N != f.V;
}
template <typename F>
NXU_FN uint64_t get(const F &f) {
    return (uint64_t)f.N << 31 | (uint64_t)f.Z << 30 | (uint64_t)f.C << 29 | (uint64_t)f.V << 28;
}
template <typename F>
NXU_FN void compare(F &f, double a, double b) {
    f.N = a < b;
    f.Z = a == b;
    f.C = !(a < b);
    f.V = __builtin_isunordered(a, b);
    f.L = !(a >= b);
}
template <int CC, typename F>
NXU_FN bool cond(const F &f) {
    constexpr int kind = CC >> 1;
    if constexpr (kind == 7) return true;
    else {
        const bool Z = f.Z, r = kind == 0 ? Z : kind == 1 ? (bool)f.C : kind == 2 ? (bool)f.N : kind == 3 ? (bool)f.V : kind == 4 ? f.C && !Z
                                : kind == 5 ? !f.L : !f.L && !Z;
        return (CC & 1) ? !r : r;
    }
}

/* The flags of the Ctx, for a function's start; the compiler drops this wherever the function sets its own first. */
NXU_FN Flags from(const Ctx *c) {
    return {(uint32_t)c->N != 0, (uint32_t)c->Z != 0, (uint32_t)c->C != 0, (uint32_t)c->V != 0, (uint32_t)c->N != (uint32_t)c->V};
}
/* Around a mod's hook. */
template <typename F>
NXU_FN void publish(Ctx *c, const F &f) {
    c->N = (uint32_t)f.N;
    c->Z = (uint32_t)f.Z;
    c->C = (uint32_t)f.C;
    c->V = (uint32_t)f.V;
}
template <typename F>
NXU_FN int take(int result, F &f, const Ctx *c) {
    f.N = (uint32_t)c->N;
    f.Z = (uint32_t)c->Z;
    f.C = (uint32_t)c->C;
    f.V = (uint32_t)c->V;
    f.L = (uint32_t)c->N != (uint32_t)c->V;
    return result;
}

template <bool FULL>
NXU_FN void fence() {
    if constexpr (FULL) __atomic_thread_fence(__ATOMIC_SEQ_CST);
    else __atomic_thread_fence(__ATOMIC_ACQ_REL);      /* the compiler still keeps the order */
}
template <int COUNT>
constexpr bool listed(const int (&lines)[COUNT], int line) {
    for (int i = 0; i < COUNT; ++i)
        if (lines[i] == line) return true;
    return false;
}

}  // namespace nxu

#ifdef NXU_FLAGS_IN_CTX
/* the recompiler's own code */
#elif defined(NXU_LOCAL_REGISTERS)
#define fx_adds32(f, x, y, carry) nxu::adds_kept<uint32_t, int32_t>(f, x, y, carry)
#define fx_adds64(f, x, y, carry) nxu::adds_kept<uint64_t, int64_t>(f, x, y, carry)
#define fx_logic32(f, r) nxu::logic_kept<uint32_t, int32_t>(f, r)
#define fx_logic64(f, r) nxu::logic_kept<uint64_t, int64_t>(f, r)
#define fx_set_nzcv(f, nzcv) nxu::set(f, nzcv)
#define fx_get_nzcv(f) nxu::get(f)
#define fx_fcmp(f, x, y) nxu::compare(f, x, y)
#define fx_cond(f, cc) nxu::cond<cc>(f)
#define nx_site_inline(c, site) (nxu::publish(c, F), nx_site_inline(c, site), (void)nxu::take(0, F, c))
#define nx_site_midhook(c, site) (nxu::publish(c, F), nxu::take(nx_site_midhook(c, site), F, c))
#else
/* Every function begins with "c->fn = <its address>;". */
#define fn fn = 0; nxu::Flags nxu_flags = nxu::from(c); c->fn
#define adds32(c, a, b, carry) nxu::adds<uint32_t, int32_t>(nxu_flags, a, b, carry)
#define adds64(c, a, b, carry) nxu::adds<uint64_t, int64_t>(nxu_flags, a, b, carry)
#define logic32(c, r) nxu::logic<uint32_t, int32_t>(nxu_flags, r)
#define logic64(c, r) nxu::logic<uint64_t, int64_t>(nxu_flags, r)
#define set_nzcv(c, nzcv) nxu::set(nxu_flags, nzcv)
#define get_nzcv(c) nxu::get(nxu_flags)
#define fcmp(c, a, b) nxu::compare(nxu_flags, a, b)
#define cond(c, cc) nxu::cond<cc>(nxu_flags)
#define C flag_value(nxu_flags.C)                      /* c->C, the carry of ADC and SBC */
#define nx_site_inline(c, site) (nxu::publish(c, nxu_flags), nx_site_inline(c, site), (void)nxu::take(0, nxu_flags, c))
#define nx_site_midhook(c, site) (nxu::publish(c, nxu_flags), nxu::take(nx_site_midhook(c, site), nxu_flags, c))
#endif
#define __atomic_thread_fence(order) nxu::fence<nxu::listed(nxu_full_fences, __LINE__)>()
#endif
