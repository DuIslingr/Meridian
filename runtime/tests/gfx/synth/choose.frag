#version 450
// SPDX-License-Identifier: GPL-3.0-or-later
// choose.comp as a pixel shader: a colour from the storage buffer uniform block 0's x picks; blue is the buffer's size.
layout(set = 0, binding = 19) uniform fp_c0_t { vec4 data[4096]; } fp_c0;
layout(set = 0, binding = 22) uniform fp_c3_t { vec4 value; } fp_c3;
layout(std430, set = 1, binding = 16) readonly buffer fp_s0_t { float data[]; } fp_s0;
layout(std430, set = 1, binding = 17) readonly buffer fp_s1_t { float data[]; } fp_s1;
layout(location = 0) out vec4 out_attr0;
void main() {
    uvec3 a = floatBitsToUint(fp_c0.data[81].xyz), b = floatBitsToUint(fp_c0.data[82].xyz), t = fp_c3.value.x != 0.0 ? b : a;
    vec2 v = vec2(0.0);
    if (t.x - a.x < a.z && t.y == a.y) v = vec2(fp_s0.data[0], fp_s0.data[1]);
    else if (t.x - b.x < b.z && t.y == b.y) v = vec2(fp_s1.data[0], fp_s1.data[1]);
    out_attr0 = vec4(v, float(t.z) / 255.0, 1.0);
}
