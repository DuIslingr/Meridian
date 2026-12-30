#version 450
// SPDX-License-Identifier: GPL-3.0-or-later
// Writes a half float into storage buffer 0 for every vertex the way translated shaders store 16 bits: with a compare-and-swap loop.
layout(set = 1, binding = 0, std430) buffer s0_t { uint data[]; } s0;
layout(location = 0) in vec4 in_attr0;
void main() {
    const uint low = packHalf2x16(vec2(fma(in_attr0.x, in_attr0.y, in_attr0.z), 0.0)) & 0xffffu;
    const uint i = uint(gl_VertexIndex);
    uint old, was;
    do {
        old = s0.data[i];
        was = atomicCompSwap(s0.data[i], old, (old & 0xffff0000u) | low);
    } while (was != old);
    gl_Position = in_attr0;
    gl_PointSize = 1.0;
}
