    // status flags (FPSR) are not kept: cumulative saturation, inexact, invalid
    {"SQDMULH.8H (saturate)", "FPSR"},
    {"SQDMULH.4S (saturate)", "FPSR"},
    {"SQRDMULH QC flag when output invalidated", "FPSR"},
    {"SQABS", "X0"},
    {"SQABS", "X1"},
    {"SQABS", "X2"},
    {"SQABS", "X3"},
    {"FRINT through the soft-float fallback", "FPSR"},
    {"SQSHLU saturates 8/16/64-bit lanes", "FPSR"},
    {"FPToFixed", "FPSR"},
    // default NaNs (FPCR.DN) are not made
    {"", "a NaN under FPCR.DN"},
    {"FMLA.4S (0x80800000)", "V11 low"},
    {"FMLA.4S (0x80800000)", "V11 high"},
    // flush to zero: infinity times a denormal next to a NaN; Arm finds a result tiny before it rounds, x86 after
#ifndef _WIN32   // comes out right there
    {"FMLA.4S (denormal)", "V12 low"},
#endif
    {"FMADD (0x80800000)", "V25 low"},
