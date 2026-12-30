# SPDX-License-Identifier: GPL-3.0-or-later
"""The Switch 2 processor's additions a game can hold (Cortex-A78C, ARMv8.2): vectors of half-precision numbers, the scalar forms that go
with them, dot products and SQRDMLAH / SQRDMLSH. Helpers: include/nxrecomp/cxx_a78.h.

The lifter asks `wanted` first, before tier 1: tier 1 comes from a decoder for the Switch's Cortex-A57, where these encodings do not exist, and
took some for others (FMAXNM of halves for DUP)."""
from .base import Unhandled

MASKS = (
    (0x9f60c400, 0x0e400400), (0xdf60c400, 0x5e400400),      # three registers: vector, scalar
    (0x9f7e0c00, 0x0e780800), (0xdf7e0c00, 0x5e780800),      # two registers
    (0xbf7ffc00, 0x0e30c800), (0xbf7ffc00, 0x0e30f800),      # across a vector
    (0xff7ffc00, 0x5e30c800), (0xff7ffc00, 0x5e30f800), (0xfffffc00, 0x5e30d800),    # a pair
    (0xbff8fc00, 0x0f00fc00),                                # FMOV, immediate
    (0xbfc0b400, 0x0f001000), (0x9fc0f400, 0x0f009000),      # by element: FMLA / FMLS, FMUL / FMULX
    (0xffc0b400, 0x5f001000), (0xdfc0f400, 0x5f009000),
    (0x9ff0fc00, 0x0f10e400), (0x9ff0fc00, 0x0f10fc00),      # fixed point
    (0xdff0fc00, 0x5f10e400), (0xdff0fc00, 0x5f10fc00),
    (0x9f20f400, 0x0e009400), (0xbf20fc00, 0x0e809c00),      # SDOT / UDOT, USDOT
    (0x9f00f400, 0x0f00e000), (0xbf40f400, 0x0f00f000),      # by element (SUDOT too)
    (0xbf20f400, 0x2e008400), (0xff20f400, 0x7e008400),      # SQRDMLAH / SQRDMLSH
    (0xbf00d400, 0x2f00d000), (0xff00d400, 0x7f00d000),      # by element
)

TWO = {'fmaxnm': 'h_maxnm', 'fminnm': 'h_minnm', 'fmax': 'h_max', 'fmin': 'h_min', 'fmulx': 'h_mulx', 'fabd': 'h_abd', 'fcmeq': 'h_cmeq',
       'fcmge': 'h_cmge', 'fcmgt': 'h_cmgt', 'facge': 'h_acge', 'facgt': 'h_acgt', 'frecps': 'h_recps', 'frsqrts': 'h_rsqrts'}
ARITH = {'fadd': 'H_ADD', 'fsub': 'H_SUB', 'fmul': 'H_MUL', 'fdiv': 'H_DIV'}
PAIRS = {'faddp': 'h_add', 'fmaxp': 'h_max', 'fminp': 'h_min', 'fmaxnmp': 'h_maxnm', 'fminnmp': 'h_minnm'}
ACROSS = {'fmaxv': 'h_max', 'fminv': 'h_min', 'fmaxnmv': 'h_maxnm', 'fminnmv': 'h_minnm'}
ONE = {'fneg': 'h_neg', 'fabs': 'h_abs', 'fsqrt': 'h_sqrt', 'frecpe': 'h_recpe', 'frsqrte': 'h_rsqrte', 'frecpx': 'h_recpx'}
ZERO = {'fcmeq': 'h_cmeq', 'fcmge': 'h_cmge', 'fcmgt': 'h_cmgt', 'fcmle': 'h_cmle', 'fcmlt': 'h_cmlt'}


def wanted(w):
    return any(w & m == v for m, v in MASKS)


def half_imm(w):
    """VFPExpandImm for a half, of the abcdefgh field."""
    i = (w >> 11 & 0xe0) | (w >> 5 & 0x1f)
    return (i & 0x80) << 8 | (0x3000 if i & 0x40 else 0x4000) | (i & 0x3f) << 6


class XA78:
    def a78(self, w, i, ops):
        """The statement for a word `wanted` took, `i` its Capstone instruction; Unhandled when it is none of this module's."""
        mn = i.mnemonic
        rd, rn, rm = w & 31, w >> 5 & 31, w >> 16 & 31
        d, a, b = 'c->v[%d]' % rd, 'c->v[%d]' % rn, 'c->v[%d]' % rm
        scalar = bool(w >> 28 & 1)
        quad = w >> 30 & 1
        by_element = (w >> 24 & 0x1f) in (0x0f, 0x1f)

        if mn in ('sdot', 'udot', 'usdot', 'sudot'):
            index = ((w >> 11 & 1) << 1 | (w >> 21 & 1)) if by_element else -1
            signs = {'sdot': 'true, true', 'udot': 'false, false', 'usdot': 'false, true', 'sudot': 'true, false'}[mn]
            return '%s = nx::dot<%d, %s, %d>(%s, %s, %s);' % (d, 4 if quad else 2, signs, index, d, a, b)
        if mn in ('sqrdmlah', 'sqrdmlsh'):
            size = w >> 22 & 3
            if size not in (1, 2):
                raise Unhandled('element size')
            index = -1
            if by_element:
                index = (w >> 11 & 1) << 1 | (w >> 21 & 1)
                if size == 1:
                    index = index << 1 | (w >> 20 & 1)
                    b = 'c->v[%d]' % (rm & 15)
            lanes = 1 if scalar else (8 >> (size - 1)) >> (1 - quad)
            return '{ uint64_t q = 0; %s = nx::rdmla<%d, %d, %s, %d>(%s, %s, %s, q); v_qc(c, q); }' % (d, 8 << size, lanes, 'true' if mn == 'sqrdmlsh' else 'false', index, d, a, b)

        n = 1 if scalar else 8 if quad else 4
        if mn == 'fmov' and by_element:
            h = half_imm(w)
            v = h * 0x0001000100010001
            return '{ V128 r = nx::vzero(); r.u64[0] = 0x%xULL; r.u64[1] = 0x%xULL; %s = r; }' % (v, v if quad else 0, d)
        if mn in ACROSS and not scalar:
            return '%s = nx::h_across<%d>(%s, nx::%s);' % (d, n, a, ACROSS[mn])
        if mn in PAIRS:
            if scalar:
                return '%s = nx::h_across<2>(%s, nx::%s);' % (d, a, PAIRS[mn])
            return '%s = nx::h_pairs<%d>(%s, %s, nx::%s);' % (d, n, a, b, PAIRS[mn])
        fixed = by_element and mn[:5] in ('scvtf', 'ucvtf', 'fcvtz')
        frac = 32 - (w >> 16 & 31) if fixed else 0
        if mn in ('scvtf', 'ucvtf'):
            return '%s = nx::h_map<%d>(%s, nx::h_fromint<%s, %d>);' % (d, n, a, 'int16_t' if mn[0] == 's' else 'uint16_t', frac)
        if mn.startswith('fcvt') and len(mn) == 6 and mn[4] in 'zanpm':
            return '%s = nx::h_map<%d>(%s, nx::h_toint<%s, \'%s\', %d>);' % (d, n, a, 'int16_t' if mn[5] == 's' else 'uint16_t', mn[4], frac)
        if mn.startswith('frint') and len(mn) == 6:
            return '%s = nx::h_map<%d>(%s, nx::h_rint<\'%s\'>);' % (d, n, a, mn[5])
        two_registers = (w & 0x9f7e0c00) == 0x0e780800 or (w & 0xdf7e0c00) == 0x5e780800
        if two_registers:
            if mn in ZERO:
                return '%s = nx::h_zip<%d>(%s, nx::vzero(), nx::%s);' % (d, n, a, ZERO[mn])
            if mn in ONE:
                return '%s = nx::h_map<%d>(%s, nx::%s);' % (d, n, a, ONE[mn])
            raise Unhandled('half-precision lanes')
        if by_element:
            index = (w >> 11 & 1) << 2 | (w >> 21 & 1) << 1 | (w >> 20 & 1)
            b = 'nx::h_dup(c->v[%d].u16[%d])' % (rm & 15, index)
        if mn in ARITH:
            return '%s = nx::h_arith<%d, nx::%s>(%s, %s);' % (d, n, ARITH[mn], a, b)
        if mn in ('fmla', 'fmls'):
            return '%s = nx::h_acc<%d>(%s, %s, %s, nx::%s);' % (d, n, d, a, b, 'h_mla' if mn == 'fmla' else 'h_mls')
        if mn in TWO:
            return '%s = nx::h_zip<%d>(%s, %s, nx::%s);' % (d, n, a, b, TWO[mn])
        raise Unhandled('half-precision lanes')
