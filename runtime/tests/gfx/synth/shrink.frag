#version 450
// SPDX-License-Identifier: GPL-3.0-or-later
// Texture binding 0 at half its size: every pixel's middle lies on an edge between two texels.
layout(set = 2, binding = 0) uniform sampler2D fp_t_tcb_8;
layout(location = 0) out vec4 out_attr0;
void main() { out_attr0 = texture(fp_t_tcb_8, gl_FragCoord.xy * 2.0 / vec2(textureSize(fp_t_tcb_8, 0))); }
