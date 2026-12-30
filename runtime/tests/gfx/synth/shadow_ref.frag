#version 450
// SPDX-License-Identifier: GPL-3.0-or-later
// Shadow lookups with the first number of uniform block 0 as the reference depth: plain, a gather, with a level. The support buffer is declared and not
// read, as the translators do.
layout(set = 0, binding = 0, std140) uniform Support {
    uint alpha_test; uint bgra[8]; vec4 viewport; vec4 other; int frag_scale_count; float render_scale[73]; ivec4 tfe; int more;
} support_buffer;
layout(set = 0, binding = 22) uniform fp_c3_t { vec4 color; } fp_c3;
layout(set = 2, binding = 0) uniform sampler2DShadow fp_t_tcb_8;
layout(location = 0) out vec4 out_attr0;
void main() {
    out_attr0 = vec4(texture(fp_t_tcb_8, vec3(0.5, 0.5, fp_c3.color.x)), textureGather(fp_t_tcb_8, vec2(0.5), fp_c3.color.x).x,
                     textureLod(fp_t_tcb_8, vec3(0.5, 0.5, fp_c3.color.x), 0.0), 1.0);
}
