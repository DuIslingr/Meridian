#version 450
// SPDX-License-Identifier: GPL-3.0-or-later
// A texture and a sampler bound apart, slot 1 of each: words 92 and 348 of c[2], packed as the translator does. Read past the right edge.
layout(set = 2, binding = 0) uniform sampler2D fp_t_cb196610_1057005C;
layout(location = 0) out vec4 out_attr0;
void main() { out_attr0 = textureLod(fp_t_cb196610_1057005C, vec2(1.25, 0.5), 0.0); }
