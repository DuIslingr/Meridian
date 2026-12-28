#version 450
// SPDX-License-Identifier: GPL-3.0-or-later
// Writes the first number of uniform block 0 as the depth.
layout(set = 0, binding = 22) uniform fp_c3_t { vec4 color; } fp_c3;
layout(location = 0) out vec4 out_attr0;
void main() {
    out_attr0 = fp_c3.color;
    gl_FragDepth = fp_c3.color.x;
}
