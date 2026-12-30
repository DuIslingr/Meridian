#version 450
// SPDX-License-Identifier: GPL-3.0-or-later
// Attribute 0: x and y on the screen and w. The same value goes to z and w, as skies do that lie exactly on the far plane.
layout(location = 0) in vec4 in_attr0;
void main() {
    gl_Position.xy = in_attr0.xy * in_attr0.z;
    const float w = in_attr0.z;
    gl_Position.z = w;
    gl_Position.w = w;
}
