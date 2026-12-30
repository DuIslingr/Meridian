// SPDX-License-Identifier: GPL-3.0-or-later
// What the Switch 2's Cortex-A78C has beyond the Switch's Cortex-A57 and the lifter can meet in a game: vectors of half-precision numbers
// (FEAT_FP16), dot products and rounding multiply-accumulates (nxrecomp/lift/tier2/x_a78.py). Included at the end of cxx.h.
// The halves are exact: computed in float or double, whose extra bits hold everything a half's rounding needs, with Arm's NaN rules on the bits.
#pragma once
namespace nx {

inline bool h_nan(uint16_t h) { return (h & 0x7fff) > 0x7c00; }
inline bool h_snan(uint16_t h) { return h_nan(h) && !(h & 0x0200); }
inline bool h_inf(uint16_t h) { return (h & 0x7fff) == 0x7c00; }
inline bool h_zero(uint16_t h) { return !(h & 0x7fff); }
constexpr uint16_t kHalfNan = 0x7e00;

// The NaN an operation gives (0: no operand is one): the first signalling operand, made quiet, or else the first quiet one.
template <typename... T>
inline uint16_t h_pick(T... v) {
    const uint16_t a[] = {uint16_t(v)...};
    for (uint16_t h : a) if (h_snan(h)) { fp_raise(1); return fp_nan_out16(h | 0x0200); }
    for (uint16_t h : a) if (h_nan(h)) return fp_nan_out16(h);
    return 0;
}
inline uint16_t h_round(float r) { return r == r ? f32_to_half(r) : kHalfNan; }

inline uint16_t h_add(uint16_t a, uint16_t b) { const uint16_t n = h_pick(a, b); return n ? n : h_round(half_to_f32(a) + half_to_f32(b)); }
inline uint16_t h_sub(uint16_t a, uint16_t b) { const uint16_t n = h_pick(a, b); return n ? n : h_round(half_to_f32(a) - half_to_f32(b)); }
inline uint16_t h_mul(uint16_t a, uint16_t b) { const uint16_t n = h_pick(a, b); return n ? n : h_round(half_to_f32(a) * half_to_f32(b)); }
inline uint16_t h_div(uint16_t a, uint16_t b) { const uint16_t n = h_pick(a, b); return n ? n : h_round(half_to_f32(a) / half_to_f32(b)); }
inline uint16_t h_nmul(uint16_t a, uint16_t b) { return h_mul(a, b) ^ 0x8000; }
inline uint16_t h_abd(uint16_t a, uint16_t b) { return h_sub(a, b) & 0x7fff; }
inline uint16_t h_mulx(uint16_t a, uint16_t b) {
    if ((h_inf(a) && h_zero(b)) || (h_zero(a) && h_inf(b))) return uint16_t(((a ^ b) & 0x8000) | 0x4000);
    return h_mul(a, b);
}

// a * b + d, rounded once. The product is exact in a double; the sum need not be, so its last bit is made odd when something was cut off, which
// keeps the second rounding (to a half) right.
inline uint16_t h_mla(uint16_t d, uint16_t a, uint16_t b) {
    const uint16_t n = h_pick(d, a, b);
    if (n) {
        if (h_snan(d) || h_snan(a) || h_snan(b) || !h_nan(d) || !((h_inf(a) && h_zero(b)) || (h_zero(a) && h_inf(b)))) return n;
        fp_raise(1);
        return kHalfNan;
    }
    const double p = half_to_f64(a) * half_to_f64(b), c = half_to_f64(d);
    double s = p + c;
    if (!(s == s)) return kHalfNan;
    if (std::isinf(s)) return f64_to_half(s);
    const double t = s - p, e = (p - (s - t)) + (c - t);
    if (e != 0) {
        uint64_t u;
        std::memcpy(&u, &s, 8);
        if (!(u & 1)) u += (e > 0) == (s > 0) ? 1 : -1;
        std::memcpy(&s, &u, 8);
    }
    return f64_to_half(s);
}
inline uint16_t h_mls(uint16_t d, uint16_t a, uint16_t b) { return h_mla(d, a ^ 0x8000, b); }
inline uint16_t h_recps(uint16_t a, uint16_t b) {
    if ((h_inf(a) && h_zero(b)) || (h_zero(a) && h_inf(b))) return 0x4000;
    return h_mla(0x4000, a ^ 0x8000, b);
}
inline uint16_t h_rsqrts(uint16_t a, uint16_t b) {
    if ((h_inf(a) && h_zero(b)) || (h_zero(a) && h_inf(b))) return 0x3e00;
    a ^= 0x8000;
    if (const uint16_t n = h_pick(a, b)) return n;
    return f64_to_half((3.0 + half_to_f64(a) * half_to_f64(b)) / 2);
}

template <bool Min, bool Num>
inline uint16_t h_maxmin(uint16_t a, uint16_t b) {
    if (Num && !h_snan(a) && !h_snan(b) && h_nan(a) != h_nan(b)) return h_nan(a) ? b : a;
    if (const uint16_t n = h_pick(a, b)) return n;
    if (h_zero(a) && h_zero(b)) return Min ? a | b : a & b;
    const float x = half_to_f32(a), y = half_to_f32(b);
    return (Min ? x < y : x > y) ? a : b;
}
inline uint16_t h_max(uint16_t a, uint16_t b) { return h_maxmin<false, false>(a, b); }
inline uint16_t h_min(uint16_t a, uint16_t b) { return h_maxmin<true, false>(a, b); }
inline uint16_t h_maxnm(uint16_t a, uint16_t b) { return h_maxmin<false, true>(a, b); }
inline uint16_t h_minnm(uint16_t a, uint16_t b) { return h_maxmin<true, true>(a, b); }

inline uint16_t h_cmeq(uint16_t a, uint16_t b) { return half_to_f32(a) == half_to_f32(b) ? 0xffff : 0; }
inline uint16_t h_cmge(uint16_t a, uint16_t b) { return half_to_f32(a) >= half_to_f32(b) ? 0xffff : 0; }
inline uint16_t h_cmgt(uint16_t a, uint16_t b) { return half_to_f32(a) > half_to_f32(b) ? 0xffff : 0; }
inline uint16_t h_cmle(uint16_t a, uint16_t b) { return h_cmge(b, a); }
inline uint16_t h_cmlt(uint16_t a, uint16_t b) { return h_cmgt(b, a); }
inline uint16_t h_acge(uint16_t a, uint16_t b) { return h_cmge(a & 0x7fff, b & 0x7fff); }
inline uint16_t h_acgt(uint16_t a, uint16_t b) { return h_cmgt(a & 0x7fff, b & 0x7fff); }

inline uint16_t h_neg(uint16_t a) { return a ^ 0x8000; }
inline uint16_t h_abs(uint16_t a) { return a & 0x7fff; }
inline uint16_t h_sqrt(uint16_t a) { const uint16_t n = h_pick(a); return n ? n : h_round(std::sqrt(half_to_f32(a))); }
inline uint16_t h_recpe(uint16_t a) { const uint16_t n = h_pick(a); return n ? n : h_round(recpe_f(half_to_f32(a))); }
inline uint16_t h_rsqrte(uint16_t a) { const uint16_t n = h_pick(a); return n ? n : h_round(rsqrte_f(half_to_f32(a))); }
inline uint16_t h_recpx(uint16_t a) {
    if (const uint16_t n = h_pick(a)) return n;
    const unsigned e = a >> 10 & 31;
    return uint16_t((a & 0x8000) | (e ? (~e & 31) << 10 : 30u << 10));
}

// Rounding to a whole number: 'n' to nearest even, 'a' to nearest away from 0, 'p' up, 'm' down, 'z' to 0, 'x' as FPCR says, 'i' the same without the "inexact" mark.
template <char Mode>
inline float whole(float v) {
    if constexpr (Mode == 'n') return round_even(v);
    else if constexpr (Mode == 'a') return round_away(v);
    else if constexpr (Mode == 'p') return std::ceil(v);
    else if constexpr (Mode == 'm') return std::floor(v);
    else if constexpr (Mode == 'z') return std::trunc(v);
    else if constexpr (Mode == 'i') return std::nearbyint(v);
    else return std::rint(v);
}
template <char Mode>
inline uint16_t h_rint(uint16_t a) {
    if (const uint16_t n = h_pick(a)) return n;
    return f32_to_half(whole<Mode>(half_to_f32(a))) | (a & 0x8000);
}
// To a 16-bit integer (or 32 / 64 bits), times 2^Frac, saturated; a NaN is 0.
template <typename I, char Mode, int Frac>
inline I h_toint(uint16_t a) {
    if (h_nan(a)) return 0;
    return fcvt_sat<I>(double(whole<Mode>(half_to_f32(a) * float(1ull << Frac))));
}
template <typename I, int Frac>
inline uint16_t h_fromint(uint16_t a) { return f32_to_half(float(I(a)) / float(1u << Frac)); }
// A 32 or 64-bit integer divided by `scale` (a power of two), rounded once. What a double cannot hold of 64 bits leaves its last bit odd.
template <typename I>
inline uint16_t h_fromfixed(I a, double scale) {
    if constexpr (sizeof(I) == 8) {
        const bool neg = a < 0;
        uint64_t m = neg ? 0 - uint64_t(a) : uint64_t(a);
        if (m >> 53) m = (m & ~uint64_t(0xfff)) | (m & 0xfff ? 0x1000 : 0);
        return f64_to_half((neg ? -double(m) : double(m)) / scale);
    }
    return f64_to_half(double(a) / scale);
}

// Four, eight or one (the rest of the register is cleared) lanes.
template <int N, typename F>
inline V128 h_map(const V128& a, F f) {
    V128 r = vzero();
    for (int i = 0; i < N; i++) r.u16[i] = f(a.u16[i]);
    return r;
}
template <int N, typename F>
inline V128 h_zip(const V128& a, const V128& b, F f) {
    V128 r = vzero();
    for (int i = 0; i < N; i++) r.u16[i] = f(a.u16[i], b.u16[i]);
    return r;
}
template <int N, typename F>
inline V128 h_acc(const V128& d, const V128& a, const V128& b, F f) {
    V128 r = vzero();
    for (int i = 0; i < N; i++) r.u16[i] = f(d.u16[i], a.u16[i], b.u16[i]);
    return r;
}
template <int N, typename F>
inline V128 h_pairs(const V128& a, const V128& b, F f) {
    V128 r = vzero();
    for (int i = 0; i < N / 2; i++) r.u16[i] = f(a.u16[2 * i], a.u16[2 * i + 1]), r.u16[N / 2 + i] = f(b.u16[2 * i], b.u16[2 * i + 1]);
    return r;
}
// Across a vector, in Arm's order: the halves of the vector first, then those.
template <int N, typename F>
inline V128 h_across(const V128& a, F f) {
    V128 r = vzero();
    uint16_t t[N];
    std::memcpy(t, a.u16, sizeof t);
    for (int n = N; n > 1; n /= 2)
        for (int i = 0; i < n / 2; i++) t[i] = f(t[2 * i], t[2 * i + 1]);
    r.u16[0] = t[0];
    return r;
}
inline V128 h_dup(uint16_t h) {
    V128 r;
    for (auto& v : r.u16) v = h;
    return r;
}

// a op b for whole vectors: eight at once unless a NaN comes out, whose bits the element code gets right.
enum { H_ADD, H_SUB, H_MUL, H_DIV };
template <int N, int Op>
inline V128 h_arith(const V128& a, const V128& b) {
#if defined(NX_X86_F16C) && defined(__AVX__)
    const __m256 x = _mm256_cvtph_ps(_mm_load_si128(reinterpret_cast<const __m128i*>(&a))), y = _mm256_cvtph_ps(_mm_load_si128(reinterpret_cast<const __m128i*>(&b)));
    const __m256 z = Op == H_ADD ? _mm256_add_ps(x, y) : Op == H_SUB ? _mm256_sub_ps(x, y) : Op == H_MUL ? _mm256_mul_ps(x, y) : _mm256_div_ps(x, y);
    if (!(_mm256_movemask_ps(_mm256_cmp_ps(z, z, _CMP_UNORD_Q)) & ((1 << N) - 1))) {
        const __m128i h = _mm256_cvtps_ph(z, _MM_FROUND_CUR_DIRECTION);
        V128 r;
        _mm_store_si128(reinterpret_cast<__m128i*>(&r), N == 8 ? h : N == 4 ? _mm_move_epi64(h) : _mm_and_si128(h, _mm_cvtsi32_si128(0xffff)));
        return r;
    }
#endif
    return h_zip<N>(a, b, Op == H_ADD ? h_add : Op == H_SUB ? h_sub : Op == H_MUL ? h_mul : h_div);
}

// SDOT / UDOT / USDOT / SUDOT: each 32-bit lane gains the sum of four byte products. Index: the group of four bytes of b all lanes take, or -1.
// After pokopia-recomp cfeae4c93 (GPL-3.0-or-later).
template <int N, bool SignedA, bool SignedB, int Index>
inline V128 dot(const V128& d, const V128& a, const V128& b) {
    V128 r = vzero();
    for (int l = 0; l < N; l++) {
        int32_t t = 0;
        for (int j = 0; j < 4; j++) {
            const int k = 4 * (Index < 0 ? l : Index) + j;
            t += (SignedA ? int32_t(a.s8[4 * l + j]) : int32_t(a.u8[4 * l + j])) * (SignedB ? int32_t(b.s8[k]) : int32_t(b.u8[k]));
        }
        r.u32[l] = d.u32[l] + uint32_t(t);
    }
    return r;
}

// SQRDMLAH / SQRDMLSH: d +- 2ab in fixed point, rounded and saturated once.
template <int Bits, int N, bool Subtract, int Index>
inline V128 rdmla(const V128& d, const V128& a, const V128& b, uint64_t& q) {
    V128 r = vzero();
    const auto one = [&q](int64_t acc, int64_t x, int64_t y) {
        const int64_t v = (acc * (int64_t(1) << (Bits - 1)) + (Subtract ? -x * y : x * y) + (int64_t(1) << (Bits - 2))) >> (Bits - 1);
        const int64_t top = (int64_t(1) << (Bits - 1)) - 1;
        const int64_t r = v > top ? top : v < -top - 1 ? -top - 1 : v;
        q |= uint64_t(r ^ v);
        return r;
    };
    for (int l = 0; l < N; l++)
        if constexpr (Bits == 16) r.s16[l] = int16_t(one(d.s16[l], a.s16[l], b.s16[Index < 0 ? l : Index]));
        else r.s32[l] = int32_t(one(d.s32[l], a.s32[l], b.s32[Index < 0 ? l : Index]));
    return r;
}

}  // namespace nx
