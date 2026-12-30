#version 450
// SPDX-License-Identifier: GPL-3.0-or-later
// image_store.frag with the image's handle in uniform block 0, at byte 32.
layout(set = 0, binding = 22) uniform fp_c3_t { vec4 value; } fp_c3;
layout(set = 3, binding = 0, rgba8) uniform writeonly image2D fp_i_cb3_8_rgba8;
layout(location = 0) out vec4 out_attr0;
void main() {
    imageStore(fp_i_cb3_8_rgba8, ivec2(gl_FragCoord.xy), fp_c3.value);
    out_attr0 = fp_c3.value;
}
