/* SPDX-License-Identifier: GPL-3.0-or-later
 * The vector helpers of nxrecomp/neon.h with x86-64 vector instructions, for the recompiled game code.
 *
 * neon.h computes element by element, "written for correctness first". Its helpers stay available as v_..._scalar and define
 * the results: each one here gives the same bits for every input (test_neon_packed.cpp compares them). Where x86 and Arm
 * differ (which NaN comes out, estimates of unusual numbers) the lanes are checked and the scalar helper does the work.
 *
 * prepare-packed-floats.py appends this file to its private copy of neon.h. The generated code passes the operation, the
 * element size and the element count as literals, so they are template arguments and only the case in use is compiled. */
#if defined(__cplusplus) && defined(__x86_64__)
#include <immintrin.h>

#define NXP_FN __attribute__((always_inline)) static inline
#define NXP_COLD __attribute__((noinline, cold)) static

namespace nxp {

/* A register is always read and written whole: a narrower store followed by a whole load stalls the processor, and the
 * compiler could not pass the value on in a register either. */
NXP_FN __m128i load(const V128 *v) { return *reinterpret_cast<const __m128i *>(v); }
NXP_FN void store(V128 *v, __m128i x) { *reinterpret_cast<__m128i *>(v) = x; }
NXP_FN __m128 ps(__m128i x) { return _mm_castsi128_ps(x); }
NXP_FN __m128d pd(__m128i x) { return _mm_castsi128_pd(x); }
NXP_FN __m128i si(__m128 x) { return _mm_castps_si128(x); }
NXP_FN __m128i si(__m128d x) { return _mm_castpd_si128(x); }

/* The first BYTES bytes, the rest zero. */
template <int BYTES>
NXP_FN __m128i keep(__m128i x) {
    if constexpr (BYTES >= 16) return x;
    else if constexpr (BYTES == 8) return _mm_move_epi64(x);
    else if constexpr (BYTES == 4) return si(_mm_move_ss(_mm_setzero_ps(), ps(x)));
    else return _mm_and_si128(x, BYTES == 2 ? _mm_cvtsi32_si128(0xffff) : _mm_cvtsi32_si128(0xff));
}

template <int DBL>
NXP_FN int nans(__m128i a, __m128i b) {
    if constexpr (DBL) return _mm_movemask_pd(_mm_cmpunord_pd(pd(a), pd(b)));
    else return _mm_movemask_ps(_mm_cmpunord_ps(ps(a), ps(b)));
}

/* ---- floating point, three operands ---------------------------------------------------------------------------- */

template <int OP, int DBL, int N>
NXP_COLD __m128i slow3(__m128i a, __m128i b, __m128i acc) {
    V128 d, n, m;
    store(&d, acc);
    store(&n, a);
    store(&m, b);
    v_f3v_scalar(&d, &n, &m, OP, DBL, N);
    return load(&d);
}

template <int OP, int DBL, int N>
NXP_FN __m128i f3(__m128i a, __m128i b, __m128i acc) {
    constexpr int lanes = (1 << N) - 1, bytes = N * (DBL ? 8 : 4);
    (void)acc;
    if constexpr (OP == F_CMEQ || OP == F_CMGE || OP == F_CMGT) {
        __m128i r;
        if constexpr (DBL)
            r = si(OP == F_CMEQ ? _mm_cmpeq_pd(pd(a), pd(b)) : OP == F_CMGE ? _mm_cmpge_pd(pd(a), pd(b)) : _mm_cmpgt_pd(pd(a), pd(b)));
        else
            r = si(OP == F_CMEQ ? _mm_cmpeq_ps(ps(a), ps(b)) : OP == F_CMGE ? _mm_cmpge_ps(ps(a), ps(b)) : _mm_cmpgt_ps(ps(a), ps(b)));
        return keep<bytes>(r);
    } else if constexpr (OP == F_ADD || OP == F_SUB || OP == F_MUL || OP == F_DIV || OP == F_MLA || OP == F_MLS || OP == F_ABD ||
                         (OP == F_RECPS && !DBL)) {
        __m128i r;
        if constexpr (DBL) {
            if constexpr (OP == F_ADD) r = si(_mm_add_pd(pd(a), pd(b)));
            else if constexpr (OP == F_SUB || OP == F_ABD) r = si(_mm_sub_pd(pd(a), pd(b)));
            else if constexpr (OP == F_MUL) r = si(_mm_mul_pd(pd(a), pd(b)));
            else if constexpr (OP == F_DIV) r = si(_mm_div_pd(pd(a), pd(b)));
            else if constexpr (OP == F_MLA) r = si(_mm_fmadd_pd(pd(a), pd(b), pd(acc)));
            else r = si(_mm_fnmadd_pd(pd(a), pd(b), pd(acc)));
        } else {
            if constexpr (OP == F_ADD) r = si(_mm_add_ps(ps(a), ps(b)));
            else if constexpr (OP == F_SUB || OP == F_ABD) r = si(_mm_sub_ps(ps(a), ps(b)));
            else if constexpr (OP == F_MUL) r = si(_mm_mul_ps(ps(a), ps(b)));
            else if constexpr (OP == F_DIV) r = si(_mm_div_ps(ps(a), ps(b)));
            else if constexpr (OP == F_MLA) r = si(_mm_fmadd_ps(ps(a), ps(b), ps(acc)));
            else if constexpr (OP == F_MLS) r = si(_mm_fnmadd_ps(ps(a), ps(b), ps(acc)));
            else r = si(_mm_fnmadd_ps(ps(a), ps(b), _mm_set1_ps(2.0f)));
        }
        /* Every result that is not a NaN is the IEEE one on both processors. */
        if (__builtin_expect(nans<DBL>(r, r) & lanes, 0)) return slow3<OP, DBL, N>(a, b, acc);
        if constexpr (OP == F_ABD)
            r = _mm_and_si128(r, DBL ? _mm_set1_epi64x(0x7fffffffffffffffll) : _mm_set1_epi32(0x7fffffff));
        return keep<bytes>(r);
    } else if constexpr ((OP == F_MAX || OP == F_MIN || OP == F_MAXNM || OP == F_MINNM) && !DBL) {
        if (__builtin_expect(nans<0>(a, b) & lanes, 0)) return slow3<OP, DBL, N>(a, b, acc);
        /* x86 returns the second operand for +0 and -0: both orders, then +0 for the maximum and -0 for the minimum. */
        __m128i r;
        if constexpr (OP == F_MAX || OP == F_MAXNM) r = si(_mm_and_ps(_mm_max_ps(ps(a), ps(b)), _mm_max_ps(ps(b), ps(a))));
        else r = si(_mm_or_ps(_mm_min_ps(ps(a), ps(b)), _mm_min_ps(ps(b), ps(a))));
        return keep<bytes>(r);
    } else if constexpr (OP == F_RSQRTS && !DBL) {
        /* (3 - a * b) / 2 rounded once: halve the operand that stays exact, as fp_rsqrts32 does. */
        const __m128 magnitude = ps(_mm_set1_epi32(0x7fffffff)), least = _mm_set1_ps(2.0f * 1.17549435e-38f), half = _mm_set1_ps(0.5f);
        const __m128 small = _mm_cmplt_ps(_mm_and_ps(ps(a), magnitude), least);
        const __m128 x = _mm_blendv_ps(_mm_mul_ps(ps(a), half), ps(a), small);
        const __m128 y = _mm_blendv_ps(ps(b), _mm_mul_ps(ps(b), half), small);
        const __m128 r = _mm_fnmadd_ps(x, y, _mm_set1_ps(1.5f));
        const __m128 odd = _mm_or_ps(_mm_cmpunord_ps(r, r), _mm_and_ps(small, _mm_cmplt_ps(_mm_and_ps(ps(b), magnitude), least)));
        if (__builtin_expect(_mm_movemask_ps(odd) & lanes, 0)) return slow3<OP, DBL, N>(a, b, acc);
        return keep<bytes>(si(r));
    } else if constexpr (OP == F_ADDP) {
        __m128i x, y;
        if constexpr (DBL) {
            x = _mm_unpacklo_epi64(a, b);
            y = _mm_unpackhi_epi64(a, b);
        } else if constexpr (N == 4) {
            x = si(_mm_shuffle_ps(ps(a), ps(b), 0x88));
            y = si(_mm_shuffle_ps(ps(a), ps(b), 0xdd));
        } else {
            x = _mm_unpacklo_epi32(a, b);        /* a0 b0 a1 b1 */
            y = _mm_unpackhi_epi64(x, x);
        }
        __m128i r;
        if constexpr (DBL) r = si(_mm_add_pd(pd(x), pd(y)));
        else r = si(_mm_add_ps(ps(x), ps(y)));
        if (__builtin_expect(nans<DBL>(r, r) & lanes, 0)) return slow3<OP, DBL, N>(a, b, acc);
        return keep<bytes>(r);
    } else {
        return slow3<OP, DBL, N>(a, b, acc);
    }
}

template <int OP, int DBL, int N>
NXP_FN void f3v(V128 *d, const V128 *n, const V128 *m) { store(d, f3<OP, DBL, N>(load(n), load(m), load(d))); }

template <int LANE, int OP, int DBL, int N>
NXP_FN void f3e(V128 *d, const V128 *n, const V128 *m) {
    __m128i b;
    if constexpr (DBL) b = _mm_shuffle_epi32(load(m), LANE ? 0xee : 0x44);
    else b = si(_mm_shuffle_ps(ps(load(m)), ps(load(m)), LANE * 0x55));
    store(d, f3<OP, DBL, N>(load(n), b, load(d)));
}

/* ---- floating point, one operand ------------------------------------------------------------------------------- */

template <int OP, int DBL, int N>
NXP_COLD __m128i slow1(__m128i a) {
    V128 d, n;
    store(&n, a);
    v_f1v_scalar(&d, &n, OP, DBL, N);
    return load(&d);
}

NXP_FN __m128i lookup4(const uint32_t *table, __m128i index) {
    return _mm_setr_epi32((int)table[(uint32_t)_mm_cvtsi128_si32(index)], (int)table[(uint32_t)_mm_extract_epi32(index, 1)],
                          (int)table[(uint32_t)_mm_extract_epi32(index, 2)], (int)table[(uint32_t)_mm_extract_epi32(index, 3)]);
}
/* first <= x < first + count, unsigned, in each lane */
NXP_FN __m128i in_range(__m128i x, uint32_t first, uint32_t count) {
    const __m128i t = _mm_sub_epi32(x, _mm_set1_epi32((int)first));
    return _mm_cmpeq_epi32(_mm_min_epu32(t, _mm_set1_epi32((int)(count - 1))), t);
}

template <int OP, int DBL, int N>
NXP_FN void f1v(V128 *d, const V128 *n) {
    constexpr int lanes = (1 << N) - 1, bytes = N * (DBL ? 8 : 4);
    const __m128i a = load(n);
    __m128i r;
    if constexpr (OP == F1_ABS) {
        r = _mm_and_si128(a, DBL ? _mm_set1_epi64x(0x7fffffffffffffffll) : _mm_set1_epi32(0x7fffffff));
    } else if constexpr (OP == F1_NEG) {
        r = _mm_xor_si128(a, DBL ? _mm_set1_epi64x((long long)0x8000000000000000ull) : _mm_set1_epi32((int)0x80000000u));
    } else if constexpr (OP == F1_SQRT) {
        if constexpr (DBL) r = si(_mm_sqrt_pd(pd(a)));
        else r = si(_mm_sqrt_ps(ps(a)));
        if (__builtin_expect(nans<DBL>(r, r) & lanes, 0)) r = slow1<OP, DBL, N>(a);
    } else if constexpr (OP >= F1_CMEQ0 && OP <= F1_CMLE0) {
        if constexpr (DBL) {
            const __m128d x = pd(a), z = _mm_setzero_pd();
            r = si(OP == F1_CMEQ0 ? _mm_cmpeq_pd(x, z) : OP == F1_CMGT0 ? _mm_cmpgt_pd(x, z) : OP == F1_CMGE0 ? _mm_cmpge_pd(x, z) :
                   OP == F1_CMLT0 ? _mm_cmplt_pd(x, z) : _mm_cmple_pd(x, z));
        } else {
            const __m128 x = ps(a), z = _mm_setzero_ps();
            r = si(OP == F1_CMEQ0 ? _mm_cmpeq_ps(x, z) : OP == F1_CMGT0 ? _mm_cmpgt_ps(x, z) : OP == F1_CMGE0 ? _mm_cmpge_ps(x, z) :
                   OP == F1_CMLT0 ? _mm_cmplt_ps(x, z) : _mm_cmple_ps(x, z));
        }
    } else if constexpr (OP == F1_SCVTF && !DBL) {
        r = si(_mm_cvtepi32_ps(a));
    } else if constexpr (OP == F1_UCVTF && !DBL && N == 1) {
        r = si(_mm_set_ss((float)(uint32_t)_mm_cvtsi128_si32(a)));
    } else if constexpr (OP == F1_UCVTF && !DBL) {
        typedef uint32_t U4 __attribute__((vector_size(16)));
        typedef float F4 __attribute__((vector_size(16)));
        r = si((__m128)__builtin_convertvector((U4)a, F4));
    } else if constexpr (OP == F1_CVTZS && !DBL) {
        /* x86 gives 0x80000000 for everything that does not fit: right for too small, one off for too large, NaN is 0. */
        const __m128i high = si(_mm_cmpge_ps(ps(a), _mm_set1_ps(2147483648.0f)));
        r = _mm_and_si128(_mm_xor_si128(_mm_cvttps_epi32(ps(a)), high), si(_mm_cmpord_ps(ps(a), ps(a))));
    } else if constexpr (OP == F1_RSQRTE && !DBL && N > 1) {
        /* positive normal numbers: the estimate's table by the lowest exponent bit and the top eight fraction bits */
        const __m128i usual = in_range(a, 0x00800000u, 0x7f000000u);
        if (__builtin_expect((_mm_movemask_ps(ps(usual)) & lanes) != lanes, 0)) {
            r = slow1<OP, DBL, N>(a);
        } else {
            const __m128i estimate = lookup4(rsqrte_table, _mm_and_si128(_mm_srli_epi32(a, 15), _mm_set1_epi32(0x1ff)));
            const __m128i exponent = _mm_srli_epi32(_mm_sub_epi32(_mm_set1_epi32(380), _mm_srli_epi32(a, 23)), 1);
            r = _mm_or_si128(_mm_slli_epi32(_mm_and_si128(exponent, _mm_set1_epi32(0xff)), 23), estimate);
        }
    } else if constexpr (OP == F1_RECPE && !DBL && N > 1) {
        /* normal numbers whose estimate is a normal number too (exponents 1 to 252) */
        const __m128i magnitude = _mm_and_si128(a, _mm_set1_epi32(0x7fffffff));
        const __m128i usual = in_range(magnitude, 0x00800000u, 252u << 23);
        if (__builtin_expect((_mm_movemask_ps(ps(usual)) & lanes) != lanes, 0)) {
            r = slow1<OP, DBL, N>(a);
        } else {
            const __m128i estimate = lookup4(recpe_table, _mm_and_si128(_mm_srli_epi32(a, 15), _mm_set1_epi32(0xff)));
            const __m128i exponent = _mm_sub_epi32(_mm_set1_epi32(253), _mm_srli_epi32(magnitude, 23));
            r = _mm_or_si128(_mm_or_si128(_mm_slli_epi32(exponent, 23), estimate), _mm_and_si128(a, _mm_set1_epi32((int)0x80000000u)));
        }
    } else {
        v_f1v_scalar(d, n, OP, DBL, N);
        return;
    }
    store(d, keep<bytes>(r));
}

/* ---- integers -------------------------------------------------------------------------------------------------- */

template <int SZ>
NXP_FN __m128i equal(__m128i a, __m128i b) {
    if constexpr (SZ == 0) return _mm_cmpeq_epi8(a, b);
    else if constexpr (SZ == 1) return _mm_cmpeq_epi16(a, b);
    else if constexpr (SZ == 2) return _mm_cmpeq_epi32(a, b);
    else return _mm_cmpeq_epi64(a, b);
}
template <int SZ>
NXP_FN __m128i greater(__m128i a, __m128i b) {
    if constexpr (SZ == 0) return _mm_cmpgt_epi8(a, b);
    else if constexpr (SZ == 1) return _mm_cmpgt_epi16(a, b);
    else if constexpr (SZ == 2) return _mm_cmpgt_epi32(a, b);
    else return _mm_cmpgt_epi64(a, b);
}
template <int SZ>
NXP_FN __m128i add(__m128i a, __m128i b) {
    if constexpr (SZ == 0) return _mm_add_epi8(a, b);
    else if constexpr (SZ == 1) return _mm_add_epi16(a, b);
    else if constexpr (SZ == 2) return _mm_add_epi32(a, b);
    else return _mm_add_epi64(a, b);
}
template <int SZ>
NXP_FN __m128i sub(__m128i a, __m128i b) {
    if constexpr (SZ == 0) return _mm_sub_epi8(a, b);
    else if constexpr (SZ == 1) return _mm_sub_epi16(a, b);
    else if constexpr (SZ == 2) return _mm_sub_epi32(a, b);
    else return _mm_sub_epi64(a, b);
}
template <int SZ>
NXP_FN __m128i top_bits() {
    if constexpr (SZ == 0) return _mm_set1_epi8((char)0x80);
    else if constexpr (SZ == 1) return _mm_set1_epi16((short)0x8000);
    else if constexpr (SZ == 2) return _mm_set1_epi32((int)0x80000000u);
    else return _mm_set1_epi64x((long long)0x8000000000000000ull);
}
NXP_FN __m128i invert(__m128i a) { return _mm_xor_si128(a, _mm_set1_epi32(-1)); }

template <int OP, int SZ, int N>
NXP_FN void i3v(V128 *d, const V128 *n, const V128 *m) {
    const __m128i a = load(n), b = load(m);
    __m128i r;
    if constexpr (OP == I_ADD) r = add<SZ>(a, b);
    else if constexpr (OP == I_SUB) r = sub<SZ>(a, b);
    else if constexpr (OP == I_MUL && SZ == 1) r = _mm_mullo_epi16(a, b);
    else if constexpr (OP == I_MUL && SZ == 2) r = _mm_mullo_epi32(a, b);
    else if constexpr (OP == I_MLA && SZ == 1) r = _mm_add_epi16(load(d), _mm_mullo_epi16(a, b));
    else if constexpr (OP == I_MLA && SZ == 2) r = _mm_add_epi32(load(d), _mm_mullo_epi32(a, b));
    else if constexpr (OP == I_CMEQ) r = equal<SZ>(a, b);
    else if constexpr (OP == I_CMGT) r = greater<SZ>(a, b);
    else if constexpr (OP == I_CMGE) r = invert(greater<SZ>(b, a));
    else if constexpr (OP == I_CMHI) r = greater<SZ>(_mm_xor_si128(a, top_bits<SZ>()), _mm_xor_si128(b, top_bits<SZ>()));
    else if constexpr (OP == I_CMHS) r = invert(greater<SZ>(_mm_xor_si128(b, top_bits<SZ>()), _mm_xor_si128(a, top_bits<SZ>())));
    else if constexpr (OP == I_CMTST) r = invert(equal<SZ>(_mm_and_si128(a, b), _mm_setzero_si128()));
    else if constexpr (OP == I_SQADD && SZ < 2) r = SZ ? _mm_adds_epi16(a, b) : _mm_adds_epi8(a, b);
    else if constexpr (OP == I_UQADD && SZ < 2) r = SZ ? _mm_adds_epu16(a, b) : _mm_adds_epu8(a, b);
    else if constexpr (OP == I_SQSUB && SZ < 2) r = SZ ? _mm_subs_epi16(a, b) : _mm_subs_epi8(a, b);
    else if constexpr (OP == I_UQSUB && SZ < 2) r = SZ ? _mm_subs_epu16(a, b) : _mm_subs_epu8(a, b);
    else {
        v_i3v_scalar(d, n, m, OP, SZ, N);
        return;
    }
    store(d, keep<(N << SZ)>(r));
}

template <int OP, int SZ, int N>
NXP_FN void i1v(V128 *d, const V128 *n) {
    const __m128i a = load(n);
    __m128i r;
    if constexpr (OP == I1_NOT) r = invert(a);
    else if constexpr (OP == I1_NEG) r = sub<SZ>(_mm_setzero_si128(), a);
    else if constexpr (OP == I1_ABS && SZ == 0) r = _mm_abs_epi8(a);
    else if constexpr (OP == I1_ABS && SZ == 1) r = _mm_abs_epi16(a);
    else if constexpr (OP == I1_ABS && SZ == 2) r = _mm_abs_epi32(a);
    else if constexpr (OP == I1_CMEQ0) r = equal<SZ>(a, _mm_setzero_si128());
    else if constexpr (OP == I1_CNT && SZ == 0) {
        const __m128i bits = _mm_setr_epi8(0, 1, 1, 2, 1, 2, 2, 3, 1, 2, 2, 3, 2, 3, 3, 4), low = _mm_set1_epi8(15);
        r = _mm_add_epi8(_mm_shuffle_epi8(bits, _mm_and_si128(a, low)),
                         _mm_shuffle_epi8(bits, _mm_and_si128(_mm_srli_epi16(a, 4), low)));
    } else if constexpr (OP == I1_REV64 && SZ == 0) r = _mm_shuffle_epi8(a, _mm_setr_epi8(7, 6, 5, 4, 3, 2, 1, 0, 15, 14, 13, 12, 11, 10, 9, 8));
    else if constexpr (OP == I1_REV64 && SZ == 1) r = _mm_shufflehi_epi16(_mm_shufflelo_epi16(a, 0x1b), 0x1b);
    else if constexpr (OP == I1_REV64 && SZ == 2) r = _mm_shuffle_epi32(a, 0xb1);
    else {
        v_i1v_scalar(d, n, OP, SZ, N);
        return;
    }
    store(d, keep<(N << SZ)>(r));
}

template <int SHIFT, int SZ, int KIND, int N>
NXP_FN void shift(V128 *d, const V128 *n) {
    const __m128i a = load(n);
    __m128i r;
    if constexpr (SZ == 0 || (SZ == 3 && KIND == 1)) {
        v_shift_scalar(d, n, SHIFT, SZ, KIND, N);
        return;
    } else if constexpr (KIND == 0) r = SZ == 1 ? _mm_slli_epi16(a, SHIFT) : SZ == 2 ? _mm_slli_epi32(a, SHIFT) : _mm_slli_epi64(a, SHIFT);
    else if constexpr (KIND == 1) r = SZ == 1 ? _mm_srai_epi16(a, SHIFT) : _mm_srai_epi32(a, SHIFT);
    else r = SZ == 1 ? _mm_srli_epi16(a, SHIFT) : SZ == 2 ? _mm_srli_epi32(a, SHIFT) : _mm_srli_epi64(a, SHIFT);
    store(d, keep<(N << SZ)>(r));
}

template <int SHIFT, int SZ, int UNSIGNED, int UPPER>
NXP_FN void shll(V128 *d, const V128 *n) {
    __m128i a = load(n);
    if constexpr (UPPER) a = _mm_unpackhi_epi64(a, a);
    if constexpr (SZ == 0) a = _mm_slli_epi16(UNSIGNED ? _mm_cvtepu8_epi16(a) : _mm_cvtepi8_epi16(a), SHIFT);
    else if constexpr (SZ == 1) a = _mm_slli_epi32(UNSIGNED ? _mm_cvtepu16_epi32(a) : _mm_cvtepi16_epi32(a), SHIFT);
    else a = _mm_slli_epi64(UNSIGNED ? _mm_cvtepu32_epi64(a) : _mm_cvtepi32_epi64(a), SHIFT);
    store(d, a);
}

template <int SZ, int UPPER>
NXP_FN void xtn(V128 *d, const V128 *n) {
    __m128i a = load(n);
    if constexpr (SZ == 0) a = _mm_shuffle_epi8(a, _mm_setr_epi8(0, 2, 4, 6, 8, 10, 12, 14, -1, -1, -1, -1, -1, -1, -1, -1));
    else if constexpr (SZ == 1) a = _mm_shuffle_epi8(a, _mm_setr_epi8(0, 1, 4, 5, 8, 9, 12, 13, -1, -1, -1, -1, -1, -1, -1, -1));
    else a = _mm_move_epi64(_mm_shuffle_epi32(a, 0x88));
    store(d, UPPER ? _mm_unpacklo_epi64(load(d), a) : a);
}

template <int SZ, int N>
NXP_FN void addv(V128 *d, const V128 *n) {
    __m128i a = keep<(N << SZ)>(load(n));
    if constexpr (SZ == 0) {
        a = _mm_sad_epu8(a, _mm_setzero_si128());
        a = _mm_add_epi64(a, _mm_unpackhi_epi64(a, a));
    } else if constexpr (SZ == 2) {
        a = _mm_add_epi32(a, _mm_unpackhi_epi64(a, a));
        a = _mm_add_epi32(a, _mm_shuffle_epi32(a, 0x55));
    } else {
        v_addv_scalar(d, n, SZ, N);
        return;
    }
    store(d, keep<(1 << SZ)>(a));
}

/* ---- moving elements ------------------------------------------------------------------------------------------- */

template <int KIND, int Q>
NXP_FN void bitsel(V128 *d, const V128 *pn, const V128 *pm) {
    const __m128i x = load(d), n = load(pn), m = load(pm);
    const __m128i r = KIND == 1 ? _mm_or_si128(_mm_and_si128(x, n), _mm_andnot_si128(x, m))    /* bsl: mask in destination */
                    : KIND == 2 ? _mm_or_si128(_mm_andnot_si128(m, x), _mm_and_si128(n, m))    /* bit: insert if true */
                                : _mm_or_si128(_mm_and_si128(x, m), _mm_andnot_si128(m, n));   /* bif: insert if false */
    store(d, keep<(Q ? 16 : 8)>(r));
}

template <int SZ, int N>
NXP_FN void dup(V128 *d, uint64_t value) {
    __m128i r;
    if constexpr (SZ == 0) r = _mm_set1_epi8((char)value);
    else if constexpr (SZ == 1) r = _mm_set1_epi16((short)value);
    else if constexpr (SZ == 2) r = _mm_set1_epi32((int)value);
    else r = _mm_set1_epi64x((long long)value);
    store(d, keep<(N << SZ)>(r));
}

template <int IMM, int Q>
NXP_FN void ext(V128 *d, const V128 *n, const V128 *m) {
    const __m128i a = load(n), b = load(m);
    if constexpr (Q) store(d, _mm_alignr_epi8(b, a, IMM));
    else store(d, _mm_move_epi64(_mm_srli_si128(_mm_unpacklo_epi64(a, b), IMM)));
}

template <int OPCODE, int SZ, int N>
NXP_FN void perm(V128 *d, const V128 *n, const V128 *m) {
    constexpr int part = (OPCODE >> 2) & 1, kind = OPCODE & 3, bytes = N << SZ;
    const __m128i a = load(n), b = load(m);
    __m128i r;
    if constexpr (N == 2) {                        /* two elements: all three forms pick the same element of each */
        if constexpr (SZ == 3) r = part ? _mm_unpackhi_epi64(a, b) : _mm_unpacklo_epi64(a, b);
        else {
            static_assert(SZ == 2);
            r = _mm_unpacklo_epi32(a, b);          /* a0 b0 a1 b1 */
            if constexpr (part) r = _mm_unpackhi_epi64(r, r);
        }
    } else if constexpr (kind == 3) {              /* zip */
        if constexpr (bytes == 16 && part) r = SZ == 0 ? _mm_unpackhi_epi8(a, b) : SZ == 1 ? _mm_unpackhi_epi16(a, b) : _mm_unpackhi_epi32(a, b);
        else r = SZ == 0 ? _mm_unpacklo_epi8(a, b) : SZ == 1 ? _mm_unpacklo_epi16(a, b) : _mm_unpacklo_epi32(a, b);
        if constexpr (bytes == 8 && part) r = _mm_unpackhi_epi64(r, r);
    } else if constexpr (SZ == 2 && kind == 1) {   /* uzp */
        r = si(_mm_shuffle_ps(ps(a), ps(b), part ? 0xdd : 0x88));
    } else if constexpr (SZ == 2) {                /* trn */
        r = part ? _mm_unpacklo_epi32(_mm_shuffle_epi32(a, 0x0d), _mm_shuffle_epi32(b, 0x0d))
                 : _mm_unpacklo_epi32(_mm_shuffle_epi32(a, 0x08), _mm_shuffle_epi32(b, 0x08));
    } else {
        v_perm_scalar(d, n, m, OPCODE, SZ, N);
        return;
    }
    store(d, keep<bytes>(r));
}

template <int RD, int RN, int LEN, int RM, int Q, int TBX>
NXP_FN void tbl(Ctx *c) {
    const __m128i index = load(&c->v[RM]);
    __m128i r = _mm_setzero_si128();
    /* The shuffle gives 0 for an index with its top bit set; the saturating sum sets it for 16 and more. */
    for (int i = 0; i < LEN; ++i)
        r = _mm_or_si128(r, _mm_shuffle_epi8(load(&c->v[(RN + i) & 31]),
                                             _mm_adds_epu8(_mm_sub_epi8(index, _mm_set1_epi8((char)(16 * i))), _mm_set1_epi8(0x70))));
    if constexpr (TBX) {
        const __m128i inside = _mm_cmpeq_epi8(_mm_min_epu8(index, _mm_set1_epi8((char)(16 * LEN - 1))), index);
        r = _mm_blendv_epi8(load(&c->v[RD]), r, inside);
    }
    store(&c->v[RD], keep<(Q ? 16 : 8)>(r));
}

template <int SZ, int LANE>
NXP_FN uint64_t get(const V128 *v) {
    if constexpr (SZ == 0) return (uint8_t)_mm_extract_epi8(load(v), LANE);
    else if constexpr (SZ == 1) return (uint16_t)_mm_extract_epi16(load(v), LANE);
    else if constexpr (SZ == 2) return (uint32_t)_mm_extract_epi32(load(v), LANE);
    else return (uint64_t)_mm_extract_epi64(load(v), LANE);
}
template <int SZ, int LANE>
NXP_FN void set(V128 *v, uint64_t x) {
    if constexpr (SZ == 0) store(v, _mm_insert_epi8(load(v), (int)x, LANE));
    else if constexpr (SZ == 1) store(v, _mm_insert_epi16(load(v), (int)x, LANE));
    else if constexpr (SZ == 2) store(v, _mm_insert_epi32(load(v), (int)x, LANE));
    else store(v, _mm_insert_epi64(load(v), (long long)x, LANE));
}

}  // namespace nxp

#define v_f3v(d, n, m, op, dbl, count) nxp::f3v<op, dbl, count>(d, n, m)
#define v_f3e(d, n, m, lane, op, dbl, count) nxp::f3e<lane, op, dbl, count>(d, n, m)
#define v_f1v(d, n, op, dbl, count) nxp::f1v<op, dbl, count>(d, n)
#define v_i3v(d, n, m, op, sz, count) nxp::i3v<op, sz, count>(d, n, m)
#define v_i1v(d, n, op, sz, count) nxp::i1v<op, sz, count>(d, n)
#define v_shift(d, n, by, sz, kind, count) nxp::shift<by, sz, kind, count>(d, n)
#define v_shll(d, n, by, sz, is_unsigned, upper) nxp::shll<by, sz, is_unsigned, upper>(d, n)
#define v_xtn(d, n, sz, upper) nxp::xtn<sz, upper>(d, n)
#define v_addv(d, n, sz, count) nxp::addv<sz, count>(d, n)
#define v_bitsel(d, n, m, kind, q) nxp::bitsel<kind, q>(d, n, m)
#define v_dup(d, value, sz, count) nxp::dup<sz, count>(d, value)
#define v_ext(d, n, m, imm, q) nxp::ext<imm, q>(d, n, m)
#define v_perm(d, n, m, opcode, sz, count) nxp::perm<opcode, sz, count>(d, n, m)
#define v_tbl(c, rd, rn, len, rm, q, tbx) nxp::tbl<rd, rn, len, rm, q, tbx>(c)
#define vget(v, sz, lane) nxp::get<sz, lane>(v)
#define vset(v, sz, lane, x) nxp::set<sz, lane>(v, x)
#endif
