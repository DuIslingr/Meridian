#version 450
// SPDX-License-Identifier: GPL-3.0-or-later
// Writes the bits of uniform block 0's first word into image slot 0, seen as 32-bit integers.
layout(set = 0, binding = 22) uniform fp_c3_t { uvec4 value; } fp_c3;
layout(set = 3, binding = 0, r32ui) uniform writeonly uimage2D fp_i_cb2_48_r32ui;
layout(location = 0) out vec4 out_attr0;
void main() {
    imageStore(fp_i_cb2_48_r32ui, ivec2(gl_FragCoord.xy), fp_c3.value);
    out_attr0 = vec4(1.0);
}
