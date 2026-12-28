#version 450
// SPDX-License-Identifier: GPL-3.0-or-later
// The colour of uniform block 0.
layout(set = 0, binding = 22) uniform fp_c3_t { vec4 color; } fp_c3;
layout(location = 0) out vec4 out_attr0;
void main() { out_attr0 = fp_c3.color; }
