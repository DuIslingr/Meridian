#version 460
// SPDX-License-Identifier: GPL-3.0-or-later
// Writes the vertex number, the base vertex and the draw's number to storage buffer 0, four words a vertex. Draws nothing.
layout(std430, set = 1, binding = 0) buffer vp_s0_t { uint data[]; } vp_s0;
layout(location = 0) out vec4 out_attr0;
void main() {
    const uint at = gl_VertexIndex * 4;
    vp_s0.data[at] = gl_VertexIndex;
    vp_s0.data[at + 1] = gl_BaseVertex;
    vp_s0.data[at + 2] = gl_DrawID;
    vp_s0.data[at + 3] = 1;
    gl_Position = vec4(4.0, 4.0, 0.5, 1.0);
    gl_PointSize = 1.0;
    out_attr0 = vec4(0.0);
}
