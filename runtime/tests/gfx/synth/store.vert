#version 450
// SPDX-License-Identifier: GPL-3.0-or-later
// Writes uniform block 0's word to storage buffer 0, one word a vertex. Draws nothing.
layout(set = 0, binding = 4) uniform vp_c3_t { uvec4 value; } vp_c3;
layout(std430, set = 1, binding = 0) buffer vp_s0_t { uint data[]; } vp_s0;
layout(location = 0) out vec4 out_attr0;
void main() {
    vp_s0.data[gl_VertexIndex] = vp_c3.value.x;
    gl_Position = vec4(4.0, 4.0, 0.5, 1.0);
    gl_PointSize = 1.0;
    out_attr0 = vec4(0.0);
}
