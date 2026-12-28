// CPUID and XGETBV for MSVC, clang and GCC. GPL-3.0-or-later.
#pragma once
#if defined(_MSC_VER)
#include <intrin.h>
namespace a2b_cpu {
inline void cpuid(int r[4], int leaf, int sub = 0) { __cpuidex(r, leaf, sub); }
inline unsigned long long xcr0() { return _xgetbv(0); }
}  // namespace a2b_cpu
#else
#include <cpuid.h>
namespace a2b_cpu {
inline void cpuid(int r[4], int leaf, int sub = 0) { __cpuid_count(leaf, sub, r[0], r[1], r[2], r[3]); }
inline unsigned long long xcr0() {   // only with OSXSAVE; written out because the intrinsic needs -mxsave
    unsigned lo = 0, hi = 0;
    __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    return (static_cast<unsigned long long>(hi) << 32) | lo;
}
}  // namespace a2b_cpu
#endif
