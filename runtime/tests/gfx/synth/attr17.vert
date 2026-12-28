#version 450
// SPDX-License-Identifier: GPL-3.0-or-later
// 17 attributes. Position from 0, colour from 16, alpha the mean of the first components of 1 to 15; 17 is one the game does not set.
layout(location = 0) in vec4 in_attr0;
layout(location = 1) in vec4 in_attr1[15];
layout(location = 16) in vec4 in_attr16;
layout(location = 17) in vec4 in_attr17;
layout(location = 0) out vec4 out_attr0;
void main() {
    gl_Position = vec4(in_attr0.xy, 0.5, 1.0);
    float sum = 0.0;
    for (int i = 0; i < 15; ++i) sum += in_attr1[i].x;
    out_attr0 = vec4(in_attr16.rgb * in_attr17.w, sum / 15.0);
}
