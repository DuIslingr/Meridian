#version 450
// SPDX-License-Identifier: GPL-3.0-or-later
// A triangle over the whole target at depth 0.5, made from the vertex number alone: no vertex attributes.
void main() {
    const vec2 p = vec2((gl_VertexIndex & 1) * 4 - 1, (gl_VertexIndex >> 1) * 4 - 1);
    gl_Position = vec4(p, 0.5, 1.0);
}
