#version 450
// SPDX-License-Identifier: GPL-3.0-or-later
// Texture binding 0 at the middle of the pixel, as the game's sampler reads it.
layout(set = 2, binding = 0) uniform sampler2D fp_t_tcb_8;
layout(location = 0) out vec4 out_attr0;
void main() { out_attr0 = texture(fp_t_tcb_8, gl_FragCoord.xy / vec2(textureSize(fp_t_tcb_8, 0))); }
