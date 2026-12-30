# Compiles the shaders of nvn_count_sum.cpp, nvn_merge.cpp and nvn_tex_reload.cpp (GLSL below) with glslc (Vulkan SDK) into src/gfx/nvn/*_shader.inc (uint32 arrays).
# The .inc files are committed, so building the runtime does not need the SDK. Run: python -I scripts/gen_nvn_compute_shaders.py
import os, shutil, struct, subprocess, tempfile

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
glslc = shutil.which("glslc") or r"C:\VulkanSDK\1.4.363.0\Bin\glslc.exe"

COMP = r"""#version 450
// 64-bit sum: v[0] = (keep ? v[0] : 0) + v[1] + .. + v[count]
layout(local_size_x = 1) in;
layout(set = 0, binding = 0, std430) buffer Counts { uvec2 v[]; };
layout(push_constant) uniform Push { uint count; uint keep; };
void main() {
    uvec2 sum = keep != 0u ? v[0] : uvec2(0u);
    for (uint i = 1u; i <= count; ++i) {
        uint carry;
        sum.x = uaddCarry(sum.x, v[i].x, carry);
        sum.y += v[i].y + carry;
    }
    v[0] = sum;
}
"""

SCALE = r"""#version 450
// Counts taken at another render scale: v[w[i].x] = v[w[i].x] * uintBitsToFloat(w[i].y), to the nearest, and at least 1 if it was not 0
layout(local_size_x = 64) in;
layout(set = 0, binding = 0, std430) buffer Counts { uvec2 v[]; };
layout(set = 0, binding = 1, std430) readonly buffer Which { uvec2 w[]; };
layout(push_constant) uniform Push { uint count; uint first; };
void main() {
    if (gl_GlobalInvocationID.x >= count) return;
    uvec2 which = w[first + gl_GlobalInvocationID.x];
    uvec2 n = v[which.x];
    if (n == uvec2(0u)) return;
    float f = max(1.0, round((float(n.y) * 4294967296.0 + float(n.x)) * uintBitsToFloat(which.y)));
    uint high = uint(f / 4294967296.0);
    v[which.x] = uvec2(uint(f - float(high) * 4294967296.0), high);
}
"""

MERGE = r"""#version 450
// Words two sides write (nvn_merge.h). mode 0: d = a where a differs from b. mode 1: d = a where d is still b. mode 2: mode 1, and b = a there.
layout(local_size_x = 64) in;
layout(set = 0, binding = 0, std430) readonly buffer A { uint a[]; };
layout(set = 0, binding = 1, std430) buffer B { uint b[]; };
layout(set = 0, binding = 2, std430) buffer D { uint d[]; };
layout(push_constant) uniform Push { uint at_a; uint at_b; uint at_d; uint words; uint mode; };
void main() {
    uint i = gl_GlobalInvocationID.x;
    if (i >= words) return;
    uint now = a[at_a + i], was = b[at_b + i];
    if (now == was) return;
    if (mode != 0u) {
        if (d[at_d + i] != was) return;
        if (mode == 2u) b[at_b + i] = now;
    }
    d[at_d + i] = now;
}
"""

RELOAD = r"""#version 450
// One level of one layer of a block-linear texture to rows, a 4-byte word per invocation (any row size, any block height and depth)
layout(local_size_x = 64) in;
layout(set = 0, binding = 0, std430) readonly buffer Src { uint s[]; };
layout(set = 0, binding = 1, std430) writeonly buffer Dst { uint d[]; };
layout(push_constant) uniform P {
    uint src, dst;      // first word of the level in Src, of its rows in Dst
    uint first;         // of the words of the level, for a level that takes several dispatches
    uint row;           // words in a row
    uint rows, slices;  // rows of blocks in a slice, slices of a volume
    uint gobs_x;        // GOBs in a row
    uint ys, zs;        // log2 of the block height and depth in GOBs
    uint sw2;           // 1: Switch 2 GOB byte order, 0: Maxwell
} p;
void main() {
    uint i = p.first + gl_GlobalInvocationID.x;
    uint slice = p.row * p.rows;
    if (i >= slice * p.slices) return;
    uint z = i / slice, in_slice = i - z * slice, y = in_slice / p.row, x = (in_slice - y * p.row) * 4u;
    uint gx = x >> 6, piece = (x >> 4) & 3u, gy = y >> 3, yr = y & 7u, bh = 1u << p.ys, bd = 1u << p.zs;
    uint rows_of_blocks = (p.rows + 8u * bh - 1u) >> (3u + p.ys);
    uint block = ((z >> p.zs) * rows_of_blocks + (gy >> p.ys)) * p.gobs_x + gx;
    uint gob = block * bh * bd + (z & (bd - 1u)) * bh + (gy & (bh - 1u));
    uint at = p.sw2 != 0u ? (piece >> 1) * 256u + (yr >> 2) * 128u + (piece & 1u) * 64u + ((yr >> 1) & 1u) * 32u + (yr & 1u) * 16u
                          : (piece >> 1) * 256u + (piece & 1u) * 32u + (yr >> 1) * 64u + (yr & 1u) * 16u;
    d[p.dst + i] = s[p.src + gob * 128u + ((at + (x & 15u)) >> 2)];
}
"""

STORE = r"""#version 450
// A box of rows into one level of one layer of a block-linear texture, a 4-byte word per invocation: the part of the level that one piece of memory holds
layout(local_size_x = 64) in;
layout(set = 0, binding = 0, std430) readonly buffer Src { uint s[]; };
layout(set = 0, binding = 1, std430) writeonly buffer Dst { uint d[]; };
layout(push_constant) uniform P {
    uint src, dst;          // words: the box's first in Src, the piece's first in Dst
    uint first;             // of the words of the box, for one that takes several dispatches
    uint row, slice;        // words from one row, one slice of the box to the next in Src
    uint x, y, z, w, h, d;  // the box: words, rows of blocks, slices
    uint rows, gobs_x;      // of the level: rows of blocks, GOBs in a row
    uint shape;             // log2 of the block height and (<< 8) depth in GOBs; 1 << 16: Switch 2 GOB byte order
    uint from, to;          // the words of the level that the piece holds
} p;
void main() {
    uint i = p.first + gl_GlobalInvocationID.x;
    if (i >= p.w * p.h * p.d) return;
    uint bz = i / (p.w * p.h), in_slice = i - bz * p.w * p.h, by = in_slice / p.w, bx = in_slice - by * p.w;
    uint x = (p.x + bx) * 4u, y = p.y + by, z = p.z + bz, ys = p.shape & 255u, zs = (p.shape >> 8) & 255u;
    uint gx = x >> 6, piece = (x >> 4) & 3u, gy = y >> 3, yr = y & 7u, bh = 1u << ys, bd = 1u << zs;
    uint rows_of_blocks = (p.rows + 8u * bh - 1u) >> (3u + ys);
    uint block = ((z >> zs) * rows_of_blocks + (gy >> ys)) * p.gobs_x + gx;
    uint gob = block * bh * bd + (z & (bd - 1u)) * bh + (gy & (bh - 1u));
    uint at = (p.shape >> 16) != 0u ? (piece >> 1) * 256u + (yr >> 2) * 128u + (piece & 1u) * 64u + ((yr >> 1) & 1u) * 32u + (yr & 1u) * 16u
                                    : (piece >> 1) * 256u + (piece & 1u) * 32u + (yr >> 1) * 64u + (yr & 1u) * 16u;
    uint word = gob * 128u + ((at + (x & 15u)) >> 2);
    if (word < p.from || word >= p.to) return;
    d[p.dst + word - p.from] = s[p.src + bz * p.slice + by * p.row + bx];
}
"""

for inc, shaders in (("count_sum_shader.inc", (("kCountSumComp", COMP), ("kCountScaleComp", SCALE))), ("merge_shader.inc", (("kMergeComp", MERGE),)), ("tex_reload_shader.inc", (("kReloadComp", RELOAD), ("kStoreComp", STORE)))):
    out = ["// GENERATED by scripts/gen_nvn_compute_shaders.py from the GLSL in that script: do not edit\n"]
    for name, text in shaders:
        with tempfile.TemporaryDirectory() as tmp:
            src = os.path.join(tmp, "shader.comp")
            with open(src, "w", newline="\n") as f:
                f.write(text)
            spv = subprocess.run([glslc, "-O", "--target-env=vulkan1.3", "-o", "-", "-fshader-stage=comp", src], capture_output=True, check=True).stdout
        words = struct.unpack("<%dI" % (len(spv) // 4), spv)
        out.append("static const uint32_t %s[] = {\n" % name)
        for i in range(0, len(words), 8):
            out.append("    " + ", ".join("0x%08x" % w for w in words[i:i + 8]) + ",\n")
        out.append("};\n")
    with open(os.path.join(root, "src", "gfx", "nvn", inc), "w", newline="\n") as f:
        f.write("".join(out))
