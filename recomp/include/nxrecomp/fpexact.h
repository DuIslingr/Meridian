/* SPDX-License-Identifier: GPL-3.0-or-later
 * Bit-exact AArch64 behaviour for the few floating-point operations where x86 differs: reciprocal estimates, the sign
 * of generated NaNs, FMAX/FMIN, half-precision conversion. Included by ctx.h. Adapted from smo-recomp
 * runtime/core/fpexact.h (GPL-3.0-or-later); the estimate algorithms follow the Arm architecture manual pseudocode. */
#ifndef NXRECOMP_FPEXACT_H
#define NXRECOMP_FPEXACT_H

#if (defined(__x86_64__) || defined(_M_X64)) && defined(__F16C__) && !defined(NX_NO_SIMD)
#include <immintrin.h>
#define NX_X86_F16C 1
#endif

/* x86 produces a negative quiet NaN for invalid operations, AArch64 a positive one. */
static inline float fnan32(float r) {
    uint32_t b;
    memcpy(&b, &r, 4);
    if (b == 0xffc00000u) { b = 0x7fc00000u; memcpy(&r, &b, 4); }
    return r;
}
static inline double fnan64(double r) {
    uint64_t b;
    memcpy(&b, &r, 8);
    if (b == 0xfff8000000000000ull) { b = 0x7ff8000000000000ull; memcpy(&r, &b, 8); }
    return r;
}

static inline uint32_t recip_estimate(uint32_t a) {            /* a in 256..511 */
    a = a * 2 + 1;
    uint32_t b = (1u << 19) / a;
    return (b + 1) / 2;
}
static inline uint32_t recip_sqrt_estimate_loop(uint32_t a) {  /* a in 128..511 */
    if (a < 256) a = a * 2 + 1;
    else { a = (a >> 1) << 1; a = (a + 1) * 2; }
    uint32_t b = 512;
    while ((uint64_t)a * (b + 1) * (b + 1) < (1ull << 28)) b++;
    return (b + 1) / 2;
}
/* recip_sqrt_estimate_loop for every a in 128..511, made by running it: the loop takes up to 510 steps (170 on average) per lane. */
static const uint16_t nx_rsqrt_estimates[384] = {
    511, 509, 507, 505, 503, 501, 499, 498, 496, 494, 492, 490, 489, 487, 485, 484, 482, 480, 479, 477, 475, 474, 472, 471,
    469, 468, 466, 465, 463, 462, 460, 459, 457, 456, 454, 453, 452, 450, 449, 448, 446, 445, 444, 442, 441, 440, 439, 437,
    436, 435, 434, 432, 431, 430, 429, 428, 426, 425, 424, 423, 422, 421, 420, 419, 418, 416, 415, 414, 413, 412, 411, 410,
    409, 408, 407, 406, 405, 404, 403, 402, 401, 400, 399, 398, 397, 396, 396, 395, 394, 393, 392, 391, 390, 389, 388, 387,
    387, 386, 385, 384, 383, 382, 382, 381, 380, 379, 378, 377, 377, 376, 375, 374, 374, 373, 372, 371, 370, 370, 369, 368,
    367, 367, 366, 365, 365, 364, 363, 362, 361, 361, 360, 360, 359, 359, 357, 357, 356, 356, 355, 355, 353, 353, 352, 352,
    351, 351, 349, 349, 348, 348, 347, 347, 346, 346, 344, 344, 343, 343, 342, 342, 341, 341, 340, 340, 338, 338, 337, 337,
    336, 336, 335, 335, 334, 334, 333, 333, 332, 332, 331, 331, 330, 330, 328, 328, 327, 327, 326, 326, 325, 325, 324, 324,
    323, 323, 322, 322, 321, 321, 320, 320, 319, 319, 318, 318, 317, 317, 316, 316, 316, 316, 315, 315, 314, 314, 313, 313,
    312, 312, 311, 311, 310, 310, 309, 309, 308, 308, 307, 307, 307, 307, 306, 306, 305, 305, 304, 304, 303, 303, 302, 302,
    302, 302, 301, 301, 300, 300, 299, 299, 298, 298, 298, 298, 297, 297, 296, 296, 295, 295, 294, 294, 294, 294, 293, 293,
    292, 292, 291, 291, 291, 291, 290, 290, 289, 289, 289, 289, 288, 288, 287, 287, 286, 286, 286, 286, 285, 285, 284, 284,
    284, 284, 283, 283, 282, 282, 282, 282, 281, 281, 280, 280, 280, 280, 279, 279, 278, 278, 278, 278, 277, 277, 276, 276,
    276, 276, 275, 275, 275, 275, 274, 274, 273, 273, 273, 273, 272, 272, 272, 272, 271, 271, 270, 270, 270, 270, 269, 269,
    269, 269, 268, 268, 267, 267, 267, 267, 266, 266, 266, 266, 265, 265, 265, 265, 264, 264, 264, 264, 263, 263, 262, 262,
    262, 262, 261, 261, 261, 261, 260, 260, 260, 260, 259, 259, 259, 259, 258, 258, 258, 258, 257, 257, 257, 257, 256, 256,
};
static inline uint32_t recip_sqrt_estimate(uint32_t a) {       /* a in 128..511 */
    return a - 128 < 384 ? nx_rsqrt_estimates[a - 128] : recip_sqrt_estimate_loop(a);
}

/* FPCR.FZ: arithmetic takes a subnormal operand for a zero (nx_set_fpcr puts it into MXCSR.DAZ). */
static inline int fp_flushes(void) {
#ifdef NX_X86_VEC
    return (_mm_getcsr() & 0x40) != 0;
#else
    return 0;
#endif
}

/* FPCR.RMode as MXCSR.RC has it: 0 nearest, 1 down, 2 up, 3 towards zero. */
static inline unsigned fp_rounding(void) {
#ifdef NX_X86_VEC
    return _mm_getcsr() >> 13 & 3;
#else
    return 0;
#endif
}

/* The slow paths below stay out of line and are told apart from ordinary calls: they read and write no memory of the guest, so the code around them
 * may keep guest registers in host registers across every arithmetic instruction. */
#if defined(__GNUC__) || defined(__clang__)
#define FP_COLD static __attribute__((noinline, cold, const, unused))
#define FP_NUM(r) __builtin_expect((r) == (r), 1)
#else
#define FP_COLD static inline
#define FP_NUM(r) ((r) == (r))
#endif

#if defined(__GNUC__) || defined(__clang__)
#define FP_APART static __attribute__((noinline, cold, unused))
#else
#define FP_APART static inline
#endif

/* FPCR.DN: every NaN an operation gives is the default one. MXCSR has no such mode, so the thread keeps it here (nx_set_fpcr, and the runtime
 * where a guest thread or fiber starts or goes on). Only functions that stay out of line touch it: a fiber can go on in another thread, and code
 * around a call may remember where the first thread's variables are. Asked for only once a NaN is there. */
#ifdef __cplusplus
inline thread_local uint32_t nx_fp_dn = 0;
#else
__attribute__((weak)) _Thread_local uint32_t nx_fp_dn = 0;
#endif
FP_APART void fp_dn_put(uint64_t fpcr) { nx_fp_dn = (uint32_t)(fpcr >> 25 & 1); }
FP_COLD uint16_t fp_nan_out16(uint16_t nan) { return nx_fp_dn ? (uint16_t)0x7e00u : nan; }
FP_COLD uint32_t fp_nan_out32(uint32_t nan) { return nx_fp_dn ? 0x7fc00000u : nan; }
FP_COLD uint64_t fp_nan_out64(uint64_t nan) { return nx_fp_dn ? 0x7ff8000000000000ull : nan; }

/* FPSR marks an operation done on bit patterns leaves (1 invalid, 2 division by zero, 4 overflow, 8 underflow, 16 inexact), put where the host's
 * own arithmetic leaves them (nx_get_fpsr). */
FP_APART void fp_raise(unsigned marks) {
#ifdef NX_X86_VEC
    unsigned f = (marks & 1u) | (marks & 0x1eu) << 1, now = _mm_getcsr();
    if (~now & f) _mm_setcsr(now | f);
#else
    (void)marks;
#endif
}

/* Generic implementations on (sign, biased exponent, fraction left-aligned to 52 bits). */
static inline uint64_t fp_recpe_bits(uint64_t bits, int dbl) {
    int ebits = dbl ? 11 : 8, fbits = dbl ? 52 : 23;
    uint64_t sign = bits >> (ebits + fbits);
    int64_t exp = (int64_t)((bits >> fbits) & ((1u << ebits) - 1));
    uint64_t frac = bits & ((1ull << fbits) - 1);
    int64_t emax = (1 << ebits) - 1;
    uint64_t signbit = sign << (ebits + fbits);
    if (exp == emax) {
        if (frac) {                                             /* NaN: quieten */
            if (!(frac >> (fbits - 1))) fp_raise(1);
            bits |= 1ull << (fbits - 1);
            return dbl ? fp_nan_out64(bits) : fp_nan_out32((uint32_t)bits);
        }
        return signbit;                                         /* infinity -> zero */
    }
    if (exp == 0 && frac && fp_flushes()) frac = 0;
    if (exp == 0 && frac == 0) { fp_raise(2); return signbit | ((uint64_t)emax << fbits); }   /* zero -> infinity */
    if (exp == 0 && frac < (1ull << (fbits - 2))) {             /* overflow: infinity, or the largest number when rounding towards 0 */
        const unsigned rc = fp_rounding();
        fp_raise(4 | 16);
        return (signbit | ((uint64_t)emax << fbits)) - (rc && rc != (sign ? 1u : 2u));
    }
    uint64_t f52 = frac << (52 - fbits);
    if (exp == 0) {
        if ((f52 >> 51) == 0) { exp = -1; f52 = (f52 << 2) & ((1ull << 52) - 1); }
        else f52 = (f52 << 1) & ((1ull << 52) - 1);
    }
    uint32_t scaled = 0x100 | (uint32_t)(f52 >> 44);
    int64_t rexp = (dbl ? 2045 : 253) - exp;
    if (rexp <= 0 && fp_flushes()) { fp_raise(8); return signbit; }   /* a subnormal result */
    uint64_t rf = (uint64_t)(recip_estimate(scaled) & 0xff) << 44;
    if (rexp == 0) rf = (1ull << 51) | (rf >> 1);
    else if (rexp == -1) { rf = (1ull << 50) | (rf >> 2); rexp = 0; }
    return signbit | ((uint64_t)rexp << fbits) | (rf >> (52 - fbits));
}
static inline uint64_t fp_rsqrte_bits(uint64_t bits, int dbl) {
    int ebits = dbl ? 11 : 8, fbits = dbl ? 52 : 23;
    uint64_t sign = bits >> (ebits + fbits);
    int64_t exp = (int64_t)((bits >> fbits) & ((1u << ebits) - 1));
    uint64_t frac = bits & ((1ull << fbits) - 1);
    int64_t emax = (1 << ebits) - 1;
    uint64_t default_nan = ((uint64_t)emax << fbits) | (1ull << (fbits - 1));
    if (exp == emax && frac) {                                                    /* NaN: quieten */
        if (!(frac >> (fbits - 1))) fp_raise(1);
        bits |= 1ull << (fbits - 1);
        return dbl ? fp_nan_out64(bits) : fp_nan_out32((uint32_t)bits);
    }
    if (exp == 0 && frac && fp_flushes()) frac = 0;
    if (exp == 0 && frac == 0) { fp_raise(2); return (sign << (ebits + fbits)) | ((uint64_t)emax << fbits); }   /* zero -> infinity */
    if (sign) { fp_raise(1); return default_nan; }                                /* negative -> NaN */
    if (exp == emax) return 0;                                                    /* +infinity -> +0 */
    uint64_t f52 = frac << (52 - fbits);
    if (exp == 0) {
        while ((f52 >> 51) == 0) { f52 = (f52 << 1) & ((1ull << 52) - 1); exp--; }
        f52 = (f52 << 1) & ((1ull << 52) - 1);
    }
    uint32_t scaled = (exp & 1) == 0 ? 0x100 | (uint32_t)(f52 >> 44) : 0x80 | (uint32_t)(f52 >> 45);
    int64_t rexp = ((dbl ? 3068 : 380) - exp) / 2;
    uint64_t est = recip_sqrt_estimate(scaled) & 0xff;
    return ((uint64_t)rexp << fbits) | (est << (fbits - 8));
}

static inline float recpe_f(float x) { uint32_t b; memcpy(&b, &x, 4); b = (uint32_t)fp_recpe_bits(b, 0); memcpy(&x, &b, 4); return x; }
static inline double recpe_d(double x) { uint64_t b; memcpy(&b, &x, 8); b = fp_recpe_bits(b, 1); memcpy(&x, &b, 8); return x; }
static inline float rsqrte_f(float x) { uint32_t b; memcpy(&b, &x, 4); b = (uint32_t)fp_rsqrte_bits(b, 0); memcpy(&x, &b, 4); return x; }
static inline double rsqrte_d(double x) { uint64_t b; memcpy(&b, &x, 8); b = fp_rsqrte_bits(b, 1); memcpy(&x, &b, 8); return x; }

/* FCVT between half precision and single / double: FPConvert of the Arm manual with the rounding FPCR asks for. A NaN keeps its sign and the
 * top bits of its payload and becomes quiet (FPConvertNaN). ahp: FPCR.AHP, the "alternative" half precision without infinities and NaNs, whose
 * exponent 31 is one more power of two. Done on the bit patterns, so there is one rounding and no dependence on the host's conversions. */
static inline uint16_t fp_to_half_bits(uint64_t bits, int dbl, int ahp) {
    int ebits = dbl ? 11 : 8, fbits = dbl ? 52 : 23;
    uint16_t sign = (uint16_t)(((bits >> (ebits + fbits)) & 1) << 15);
    int64_t exp = (int64_t)((bits >> fbits) & ((1u << ebits) - 1));
    uint64_t frac = bits & ((1ull << fbits) - 1);
    int64_t emax = (1 << ebits) - 1, bias = emax >> 1;
    if (exp == emax) {
        if (ahp || (frac && !(frac >> (fbits - 1)))) fp_raise(1);
        if (ahp) return (uint16_t)(frac ? sign : sign | 0x7fff);
        if (frac) return fp_nan_out16((uint16_t)(sign | 0x7e00 | ((frac >> (fbits - 10)) & 0x1ff)));   /* payload bits below the quiet bit */
        return (uint16_t)(sign | 0x7c00);                                                 /* infinity */
    }
    if (exp == 0 && (frac == 0 || fp_flushes())) return sign;
    uint64_t m;                                    /* value = m * 2^(e - fbits), bit fbits of m set */
    int64_t e;
    if (exp) { m = frac | (1ull << fbits); e = exp - bias; }
    else { m = frac; e = 1 - bias; while (!(m >> fbits)) { m <<= 1; e--; } }
    const unsigned rc = fp_rounding();
    const int away = rc == (sign ? 1u : 2u);                                              /* what is cut off makes the number larger */
    const uint16_t most = (uint16_t)(sign | (ahp ? 0x7fff : rc && !away ? 0x7bff : 0x7c00));   /* overflow: infinity, or the largest number when rounding towards 0 */
    const unsigned over = ahp ? 1 : 4 | 16;
    if (e > 15 + ahp) { fp_raise(over); return most; }
    int64_t sh = fbits - 10 + (e < -14 ? -14 - e : 0);                                    /* below 2^-14 the result is subnormal */
    if (sh > fbits + 1) { fp_raise(8 | 16); return (uint16_t)(sign | away); }             /* less than half the smallest subnormal */
    uint64_t q = m >> sh, rem = m & ((1ull << sh) - 1), half = 1ull << (sh - 1);
    if (rc ? away && rem : rem > half || (rem == half && (q & 1))) q++;
    uint32_t r = e < -14 ? (uint32_t)q : (uint32_t)(((uint64_t)(e + 15) << 10) + (q - 0x400));   /* a carry out of the fraction moves into the exponent */
    if (r >= (ahp ? 0x8000u : 0x7c00u)) { fp_raise(over); return most; }
    if (rem) fp_raise(e < -14 ? 8 | 16 : 16);
    return (uint16_t)(sign | r);
}
static inline uint64_t fp_from_half_bits(uint16_t h, int dbl, int ahp) {
    int ebits = dbl ? 11 : 8, fbits = dbl ? 52 : 23;
    uint64_t sign = (uint64_t)(h >> 15) << (ebits + fbits), frac = h & 0x3ff, emax = (1u << ebits) - 1;
    int64_t exp = (h >> 10) & 31, bias = (int64_t)(emax >> 1), e;
    if (exp == 31 && !ahp) {
        if (frac) {
            const uint64_t nan = sign | (emax << fbits) | (1ull << (fbits - 1)) | ((frac & 0x1ff) << (fbits - 10));
            if (!(frac & 0x200)) fp_raise(1);
            return dbl ? fp_nan_out64(nan) : fp_nan_out32((uint32_t)nan);
        }
        return sign | (emax << fbits);
    }
    if (exp == 0) {
        if (!frac) return sign;
        e = -14;
        while (!(frac & 0x400)) { frac <<= 1; e--; }
        frac &= 0x3ff;
    } else e = exp - 15;
    return sign | ((uint64_t)(e + bias) << fbits) | (frac << (fbits - 10));
}
static inline uint16_t f32_to_half(float x) {
#ifdef NX_X86_F16C
    if (__builtin_expect(x == x, 1))
        return (uint16_t)_mm_cvtsi128_si32(_mm_cvtps_ph(_mm_set_ss(x), _MM_FROUND_CUR_DIRECTION));
#endif
    uint32_t b; memcpy(&b, &x, 4); return fp_to_half_bits(b, 0, 0);
}
static inline uint16_t f64_to_half(double x) { uint64_t b; memcpy(&b, &x, 8); return fp_to_half_bits(b, 1, 0); }
static inline float half_to_f32(uint16_t h) {
#ifdef NX_X86_F16C
    if (__builtin_expect((h & 0x7fffu) <= 0x7c00u, 1))
        return _mm_cvtss_f32(_mm_cvtph_ps(_mm_cvtsi32_si128((int)h)));
#endif
    uint32_t b = (uint32_t)fp_from_half_bits(h, 0, 0); float x; memcpy(&x, &b, 4); return x;
}
static inline double half_to_f64(uint16_t h) {
#ifdef NX_X86_F16C
    if (__builtin_expect((h & 0x7fffu) <= 0x7c00u, 1))
        return (double)_mm_cvtss_f32(_mm_cvtph_ps(_mm_cvtsi32_si128((int)h)));
#endif
    uint64_t b = fp_from_half_bits(h, 1, 0); double x; memcpy(&x, &b, 8); return x;
}

/* FMAX / FMIN / FMAXNM / FMINNM (FPMax, FPMin, FPMaxNum, FPMinNum of the Arm manual), on bit patterns.
 * A signalling NaN operand wins (first operand first) and is returned quiet; then a quiet NaN (first operand first),
 * except that the NM forms return the other operand when exactly one operand is a quiet NaN and none is signalling.
 * +0 is greater than -0. The C library's fmax / fmin do neither. MAXSS / MINSS return the second operand unless the first is greater /
 * smaller, and a zero for a subnormal one under FPCR.FZ. */
FP_COLD uint32_t fp_maxmin_nan32(uint32_t a, uint32_t b, int num) {
    int na = (a & 0x7fffffffu) > 0x7f800000u, nb = (b & 0x7fffffffu) > 0x7f800000u;
    int sa = na && !(a & 0x00400000u), sb = nb && !(b & 0x00400000u);
    if (num && !sa && !sb && na != nb) return na ? b : a;
    if (sa | sb) fp_raise(1);
    return fp_nan_out32((sa ? a : sb ? b : na ? a : b) | 0x00400000u);
}
FP_COLD uint64_t fp_maxmin_nan64(uint64_t a, uint64_t b, int num) {
    int na = (a & 0x7fffffffffffffffull) > 0x7ff0000000000000ull, nb = (b & 0x7fffffffffffffffull) > 0x7ff0000000000000ull;
    int sa = na && !(a & 0x0008000000000000ull), sb = nb && !(b & 0x0008000000000000ull);
    if (num && !sa && !sb && na != nb) return na ? b : a;
    if (sa | sb) fp_raise(1);
    return fp_nan_out64((sa ? a : sb ? b : na ? a : b) | 0x0008000000000000ull);
}
static inline uint32_t fp_maxmin32_bits(uint32_t a, uint32_t b, int is_min, int num) {
    int na = (a & 0x7fffffffu) > 0x7f800000u, nb = (b & 0x7fffffffu) > 0x7f800000u;
    if (na | nb) return fp_maxmin_nan32(a, b, num);
    if (((a | b) & 0x7fffffffu) == 0) return is_min ? (a | b) : (a & b);
    float fa, fb;
    memcpy(&fa, &a, 4); memcpy(&fb, &b, 4);
#ifdef NX_X86_VEC
    fa = _mm_cvtss_f32(is_min ? _mm_min_ss(_mm_set_ss(fa), _mm_set_ss(fb)) : _mm_max_ss(_mm_set_ss(fa), _mm_set_ss(fb)));
    memcpy(&a, &fa, 4);
    return a;
#endif
    return (is_min ? fa < fb : fa > fb) ? a : b;
}
static inline uint64_t fp_maxmin64_bits(uint64_t a, uint64_t b, int is_min, int num) {
    int na = (a & 0x7fffffffffffffffull) > 0x7ff0000000000000ull, nb = (b & 0x7fffffffffffffffull) > 0x7ff0000000000000ull;
    if (na | nb) return fp_maxmin_nan64(a, b, num);
    if (((a | b) & 0x7fffffffffffffffull) == 0) return is_min ? (a | b) : (a & b);
    double fa, fb;
    memcpy(&fa, &a, 8); memcpy(&fb, &b, 8);
#ifdef NX_X86_VEC
    fa = _mm_cvtsd_f64(is_min ? _mm_min_sd(_mm_set_sd(fa), _mm_set_sd(fb)) : _mm_max_sd(_mm_set_sd(fa), _mm_set_sd(fb)));
    memcpy(&a, &fa, 8);
    return a;
#endif
    return (is_min ? fa < fb : fa > fb) ? a : b;
}
static inline float fp_maxmin32(float x, float y, int is_min, int num) {
    uint32_t a, b;
    memcpy(&a, &x, 4); memcpy(&b, &y, 4);
    a = fp_maxmin32_bits(a, b, is_min, num);
    memcpy(&x, &a, 4);
    return x;
}
static inline double fp_maxmin64(double x, double y, int is_min, int num) {
    uint64_t a, b;
    memcpy(&a, &x, 8); memcpy(&b, &y, 8);
    a = fp_maxmin64_bits(a, b, is_min, num);
    memcpy(&x, &a, 8);
    return x;
}

/* ---- Exact NaN rules of the arithmetic. The host result is used whenever it is not a NaN: x86 SSE /
 * the C library already give the IEEE value for every non-NaN case. When the host result is a NaN, the result is
 * recomputed from the operand bit patterns, in Arm operand order: the first signalling NaN operand, quietened (quiet
 * bit set, payload and sign kept); else the first quiet NaN operand, unchanged; else (invalid operation, no NaN
 * operand) the positive default NaN, which FPCR.DN asks for in every case. Operands that the Arm pseudocode negates (FPNeg) are passed already negated, so a
 * NaN taken from them keeps the flipped sign. Pure sign operations (fneg, fabs, fcsel, fmov) never go through here. */
#define FP_QBIT32 0x00400000u
#define FP_QBIT64 0x0008000000000000ull

static inline uint32_t fp_bits32(float x) { uint32_t b; memcpy(&b, &x, 4); return b; }
static inline float fp_from_bits32(uint32_t b) { float x; memcpy(&x, &b, 4); return x; }
static inline uint64_t fp_bits64(double x) { uint64_t b; memcpy(&b, &x, 8); return b; }
static inline double fp_from_bits64(uint64_t b) { double x; memcpy(&x, &b, 8); return x; }

static inline int fp_nan32b(uint32_t b) { return (b & 0x7fffffffu) > 0x7f800000u; }
static inline int fp_snan32b(uint32_t b) { return fp_nan32b(b) && !(b & FP_QBIT32); }
static inline int fp_inf32b(uint32_t b) { return (b & 0x7fffffffu) == 0x7f800000u; }
static inline int fp_zero32b(uint32_t b) { return (b & 0x7fffffffu) == 0; }
static inline int fp_nan64b(uint64_t b) { return (b & 0x7fffffffffffffffull) > 0x7ff0000000000000ull; }
static inline int fp_snan64b(uint64_t b) { return fp_nan64b(b) && !(b & FP_QBIT64); }
static inline int fp_inf64b(uint64_t b) { return (b & 0x7fffffffffffffffull) == 0x7ff0000000000000ull; }
static inline int fp_zero64b(uint64_t b) { return (b & 0x7fffffffffffffffull) == 0; }
/* Infinity times zero, in either order. fz: a subnormal is a zero too (fp_flushes, asked for only beside an infinity). */
static inline int fp_inf_zero32(uint32_t a, uint32_t b, int fz) {
    uint32_t some = fz ? 0x7f800000u : 0x7fffffffu;
    return (fp_inf32b(a) && !(b & some)) || (!(a & some) && fp_inf32b(b));
}
static inline int fp_inf_zero64(uint64_t a, uint64_t b, int fz) {
    uint64_t some = fz ? 0x7ff0000000000000ull : 0x7fffffffffffffffull;
    return (fp_inf64b(a) && !(b & some)) || (!(a & some) && fp_inf64b(b));
}

/* The NaN result for n operands (ARM order; unused operands are ignored). */
FP_COLD float fp_nan_result32(int n, float x0, float x1, float x2) {
    uint32_t op[3] = { fp_bits32(x0), fp_bits32(x1), fp_bits32(x2) };
    uint32_t res = 0x7fc00000u;
    int i, found = 0;
    for (i = 0; i < n && !found; i++) if (fp_snan32b(op[i])) { res = op[i] | FP_QBIT32; found = 1; }
    for (i = 0; i < n && !found; i++) if (fp_nan32b(op[i])) { res = op[i]; found = 1; }
    return fp_from_bits32(fp_nan_out32(res));
}
FP_COLD double fp_nan_result64(int n, double x0, double x1, double x2) {
    uint64_t op[3] = { fp_bits64(x0), fp_bits64(x1), fp_bits64(x2) };
    uint64_t res = 0x7ff8000000000000ull;
    int i, found = 0;
    for (i = 0; i < n && !found; i++) if (fp_snan64b(op[i])) { res = op[i] | FP_QBIT64; found = 1; }
    for (i = 0; i < n && !found; i++) if (fp_nan64b(op[i])) { res = op[i]; found = 1; }
    return fp_from_bits64(fp_nan_out64(res));
}

static inline float fp_add32(float a, float b) { float r = a + b; return FP_NUM(r) ? r : fp_nan_result32(2, a, b, 0); }
static inline float fp_sub32(float a, float b) { float r = a - b; return FP_NUM(r) ? r : fp_nan_result32(2, a, b, 0); }
static inline float fp_mul32(float a, float b) { float r = a * b; return FP_NUM(r) ? r : fp_nan_result32(2, a, b, 0); }
static inline float fp_div32(float a, float b) { float r = a / b; return FP_NUM(r) ? r : fp_nan_result32(2, a, b, 0); }
static inline float fp_sqrt32(float a) { float r = sqrtf(a); return FP_NUM(r) ? r : fp_nan_result32(1, a, 0, 0); }
static inline float fp_neg32(float a) { return fp_from_bits32(fp_bits32(a) ^ 0x80000000u); }
static inline float fp_abs32(float a) { return fp_from_bits32(fp_bits32(a) & 0x7fffffffu); }

static inline double fp_add64(double a, double b) { double r = a + b; return FP_NUM(r) ? r : fp_nan_result64(2, a, b, 0); }
static inline double fp_sub64(double a, double b) { double r = a - b; return FP_NUM(r) ? r : fp_nan_result64(2, a, b, 0); }
static inline double fp_mul64(double a, double b) { double r = a * b; return FP_NUM(r) ? r : fp_nan_result64(2, a, b, 0); }
static inline double fp_div64(double a, double b) { double r = a / b; return FP_NUM(r) ? r : fp_nan_result64(2, a, b, 0); }
static inline double fp_sqrt64(double a) { double r = sqrt(a); return FP_NUM(r) ? r : fp_nan_result64(1, a, 0, 0); }
static inline double fp_neg64(double a) { return fp_from_bits64(fp_bits64(a) ^ 0x8000000000000000ull); }
static inline double fp_abs64(double a) { return fp_from_bits64(fp_bits64(a) & 0x7fffffffffffffffull); }

/* The C library's fmaf. Microsoft's, on a processor level without the instruction, rounds twice (0x80045285 for 0x80045284), so there the sum is
 * made here: the product of two floats is exact as a double, and the sum is rounded to odd, which the second rounding cannot spoil. */
#if defined(_WIN32) && !defined(__FMA__)
static inline float fp_fmaf(float n, float m, float a) {
    double p = (double)n * (double)m, s = p + (double)a;
    if (!(fabs(s) <= 1.7976931348623157e308) || (_mm_getcsr() & 0x6000)) return (float)s;   /* not finite, or not round to nearest */
    double b = s - p, e = (p - (s - b)) + ((double)a - b);
    uint64_t u = fp_bits64(s);
    if (e != 0 && !(u & 1)) u += (e > 0) == (s > 0) ? 1 : (uint64_t)-1;
    return (float)fp_from_bits64(u);
}
#else
static inline float fp_fmaf(float n, float m, float a) { return fmaf(n, m, a); }
#endif

/* Fused n * m + a. NaN order is addend, n, m (measured on Unicorn, not the order of the operands in the encoding). A quiet
 * NaN addend with an invalid product (inf * 0) gives the default NaN, not the addend, and marks it; x86 leaves that one unmarked. */
FP_COLD float fp_fma_nan32(float n, float m, float a, int fz) {
    uint32_t bn = fp_bits32(n), bm = fp_bits32(m), ba = fp_bits32(a);
    if (fp_nan32b(ba) && !fp_snan32b(ba) && fp_inf_zero32(bn, bm, fz)) {
        fp_raise(1);
        return fp_from_bits32(0x7fc00000u);
    }
    return fp_nan_result32(3, a, n, m);       /* the addend has the first place (Unicorn, probed), then n, then m */
}
static inline float fp_fma32(float n, float m, float a) { float r = fp_fmaf(n, m, a); return FP_NUM(r) ? r : fp_fma_nan32(n, m, a, fp_flushes()); }
FP_COLD double fp_fma_nan64(double n, double m, double a, int fz) {
    uint64_t bn = fp_bits64(n), bm = fp_bits64(m), ba = fp_bits64(a);
    if (fp_nan64b(ba) && !fp_snan64b(ba) && fp_inf_zero64(bn, bm, fz)) {
        fp_raise(1);
        return fp_from_bits64(0x7ff8000000000000ull);
    }
    return fp_nan_result64(3, a, n, m);
}
static inline double fp_fma64(double n, double m, double a) { double r = fma(n, m, a); return FP_NUM(r) ? r : fp_fma_nan64(n, m, a, fp_flushes()); }

/* FPRecipStepFused (FRECPS) and FPRecipSqrtStepFused (FRSQRTS): the inf * 0 cases are fixed values, else a fused step. */
static inline float fp_recps32(float a, float b) {
    uint32_t ba = fp_bits32(a), bb = fp_bits32(b);
    if ((fp_inf32b(ba) || fp_inf32b(bb)) && fp_inf_zero32(ba, bb, fp_flushes())) return 2.0f;
    return fp_fma32(fp_neg32(a), b, 2.0f);
}
static inline float fp_rsqrts32(float a, float b) {
    uint32_t ba = fp_bits32(a), bb = fp_bits32(b);
    if ((fp_inf32b(ba) || fp_inf32b(bb)) && fp_inf_zero32(ba, bb, fp_flushes())) return 1.5f;
    /* (3 - a*b) / 2, rounded once. Halving a normal operand is exact, so fold the / 2 into it: the fused multiply-add then
     * cannot overflow in the intermediate product (a = 1.5, b = FLT_MAX has the finite result -0.75 * FLT_MAX). */
    float na = fp_neg32(a);
    if (a == a && b == b) {
        if (fabsf(a) >= 2.0f * 1.17549435e-38f) return fp_fmaf(na * 0.5f, b, 1.5f);
        if (fabsf(b) >= 2.0f * 1.17549435e-38f) return fp_fmaf(na, b * 0.5f, 1.5f);
    }
    return fp_fma32(na, b, 3.0f) * 0.5f;
}
static inline double fp_recps64(double a, double b) {
    uint64_t ba = fp_bits64(a), bb = fp_bits64(b);
    if ((fp_inf64b(ba) || fp_inf64b(bb)) && fp_inf_zero64(ba, bb, fp_flushes())) return 2.0;
    return fp_fma64(fp_neg64(a), b, 2.0);
}
static inline double fp_rsqrts64(double a, double b) {
    uint64_t ba = fp_bits64(a), bb = fp_bits64(b);
    if ((fp_inf64b(ba) || fp_inf64b(bb)) && fp_inf_zero64(ba, bb, fp_flushes())) return 1.5;
    double na = fp_neg64(a);
    if (a == a && b == b) {
        if (fabs(a) >= 2.0 * 2.2250738585072014e-308) return fma(na * 0.5, b, 1.5);
        if (fabs(b) >= 2.0 * 2.2250738585072014e-308) return fma(na, b * 0.5, 1.5);
    }
    return fp_fma64(na, b, 3.0) * 0.5;
}

/* FCVT between single and double (FPConvert). A signalling NaN becomes quiet with its payload kept (the
 * top payload bits), sign kept. The host conversion does not quieten every such NaN (measured on Unicorn), so the NaN
 * case is done on the bit patterns. */
FP_COLD float fp_d2s_nan(uint64_t b) {
    if (!(b & FP_QBIT64)) fp_raise(1);
    return fp_from_bits32(fp_nan_out32(((uint32_t)(b >> 32) & 0x80000000u) | 0x7f800000u | 0x00400000u | ((uint32_t)(b >> 29) & 0x3fffffu)));
}
FP_COLD double fp_s2d_nan(uint32_t b) {
    if (!(b & FP_QBIT32)) fp_raise(1);
    return fp_from_bits64(fp_nan_out64(((uint64_t)(b & 0x80000000u) << 32) | 0x7ff0000000000000ull | FP_QBIT64 | ((uint64_t)(b & 0x3fffffu) << 29)));
}
static inline float fp_d2s(double x) { return FP_NUM(x) ? (float)x : fp_d2s_nan(fp_bits64(x)); }
static inline double fp_s2d(float x) { return FP_NUM(x) ? (double)x : fp_s2d_nan(fp_bits32(x)); }

/* To the nearest integer, ties away from zero, whatever the rounding mode is. Not round() / roundf(): clang makes an addition of them (SSE4.1 and
 * up) that follows the mode of the moment. The difference below is exact: a number with a fraction and its whole part are that close.
 * A number too large for a fraction stays out of it: infinity minus infinity would mark an invalid operation in FPSR. So does a NaN, which trunc()
 * makes a quiet one, with that mark if it was a signalling one. */
static inline float fp_round_away32(float x) {
    if (!__builtin_isless(fabsf(x), 8388608.0f)) return truncf(x);
    float y = __builtin_isless(fabsf(x), 8388608.0f) ? x : 0.0f, t = truncf(y);
    return fabsf(y - t) >= 0.5f ? t + copysignf(1.0f, x) : t;
}
static inline double fp_round_away64(double x) {
    if (!__builtin_isless(fabs(x), 4503599627370496.0)) return trunc(x);
    double y = __builtin_isless(fabs(x), 4503599627370496.0) ? x : 0.0, t = trunc(y);
    return fabs(y - t) >= 0.5 ? t + copysign(1.0, x) : t;
}

/* FRINTx: mode 0 as FPCR says (FRINTX; nx_set_fpcr), 6 the same without the "inexact" mark (FRINTI), 5 nearest-even (FRINTN), 1 nearest ties away (FRINTA),
 * 2 floor (FRINTM), 3 ceiling (FRINTP), 4 towards zero (FRINTZ). A quiet NaN stays; a signalling NaN is quietened
 * (payload and sign kept), which trunc() does with the "invalid" mark that goes with it; the sign of a zero result is that of the operand. */
static inline float fp_frint32(float x, int mode) {
    if (fp_nan32b(fp_bits32(x))) return fp_from_bits32(fp_nan_out32(fp_bits32(truncf(x))));
    switch (mode) {
    case 1: return fp_round_away32(x);
    case 2: return floorf(x);
    case 3: return ceilf(x);
    case 4: return truncf(x);
    case 5: return __builtin_roundevenf(x);
    case 6: return nearbyintf(x);
    default: return rintf(x);
    }
}
static inline double fp_frint64(double x, int mode) {
    if (fp_nan64b(fp_bits64(x))) return fp_from_bits64(fp_nan_out64(fp_bits64(trunc(x))));
    switch (mode) {
    case 1: return fp_round_away64(x);
    case 2: return floor(x);
    case 3: return ceil(x);
    case 4: return trunc(x);
    case 5: return __builtin_roundeven(x);
    case 6: return nearbyint(x);
    default: return rint(x);
    }
}

#endif
