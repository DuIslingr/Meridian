#version 450
// SPDX-License-Identifier: GPL-3.0-or-later
// Mip level "level" of texture binding 0 at the middle of the picture.
layout(set = 0, binding = 22) uniform fp_c3_t { vec4 level; } fp_c3;
layout(set = 2, binding = 0) uniform sampler2D fp_t_tcb_8;
layout(location = 0) out vec4 out_attr0;
void main() { out_attr0 = textureLod(fp_t_tcb_8, vec2(0.5), fp_c3.level.x); }
