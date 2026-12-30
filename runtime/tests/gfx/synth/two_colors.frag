#version 450
// SPDX-License-Identifier: GPL-3.0-or-later
// Uniform block 0's colour into target 0, the same with red and green changed over into target 1.
layout(set = 0, binding = 22) uniform fp_c3_t { vec4 value; } fp_c3;
layout(location = 0) out vec4 out_attr0;
layout(location = 1) out vec4 out_attr1;
void main() {
    out_attr0 = fp_c3.value;
    out_attr1 = fp_c3.value.yxzw;
}
