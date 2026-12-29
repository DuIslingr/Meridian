#version 450
// SPDX-License-Identifier: GPL-3.0-or-later
// The colour of uniform block 0, with the left half of a 32 pixel wide target cut out.
layout(set = 0, binding = 22) uniform fp_c3_t { vec4 color; } fp_c3;
layout(location = 0) out vec4 out_attr0;
void main() {
    if (gl_FragCoord.x < 16.0) discard;
    out_attr0 = fp_c3.color;
}
