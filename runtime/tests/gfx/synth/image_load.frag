#version 450
// SPDX-License-Identifier: GPL-3.0-or-later
// The pixel's texel of image slot 0.
layout(set = 3, binding = 0, rgba8) uniform readonly image2D fp_i_cb2_48_rgba8;
layout(location = 0) out vec4 out_attr0;
void main() { out_attr0 = imageLoad(fp_i_cb2_48_rgba8, ivec2(gl_FragCoord.xy)); }
