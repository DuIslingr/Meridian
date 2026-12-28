#version 460
// SPDX-License-Identifier: GPL-3.0-or-later
// Six vertices per instance: a column of the target 1/8 wide, moved right with the instance number, in the colour of attribute 1.
layout(location = 1) in vec4 in_attr1;
layout(location = 0) out vec4 out_attr0;
void main() {
    const vec2 c = vec2[6](vec2(0, 0), vec2(1, 0), vec2(0, 1), vec2(0, 1), vec2(1, 0), vec2(1, 1))[gl_VertexIndex % 6];
    gl_Position = vec4(-1.0 + 0.25 * (float(gl_InstanceIndex - gl_BaseInstance) + c.x), 2.0 * c.y - 1.0, 0.5, 1.0);
    out_attr0 = in_attr1;
}
