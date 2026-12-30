#version 450
// SPDX-License-Identifier: GPL-3.0-or-later
// attr.vert with a colour that is not interpolated.
layout(location = 0) in vec4 in_attr0;
layout(location = 1) in vec4 in_attr1;
layout(location = 0) flat out vec4 out_attr0;
void main() {
    gl_Position = vec4(in_attr0.xy, 0.5, 1.0);
    out_attr0 = in_attr1;
}
