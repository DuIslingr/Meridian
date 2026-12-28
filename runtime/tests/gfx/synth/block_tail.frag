#version 450
// SPDX-License-Identifier: GPL-3.0-or-later
// Red: the last vec4 of uniform block 0's first 256 bytes. Green: the vec4 after it. Blue: its first.
layout(set = 0, binding = 22) uniform fp_c3_t { vec4 v[4096]; } fp_c3;
layout(location = 0) out vec4 out_attr0;
void main() { out_attr0 = vec4(fp_c3.v[15].x, fp_c3.v[16].x, fp_c3.v[0].x, 1.0); }
