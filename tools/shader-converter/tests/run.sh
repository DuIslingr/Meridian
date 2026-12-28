#!/usr/bin/env bash
# Converts the test programs with a built converter, checks them and runs them on the GPU:
#   tools/shader-converter/tests/run.sh <spirv_harness> [work folder]
# Without a GPU: VK_DRIVER_FILES=<lvp_icd.json> (Mesa's software driver).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
conv="$(realpath "$1")"
work="${2:-$(mktemp -d)}"
mkdir -p "$work"
"$conv" --warp-tests "$work/warp"
"$conv" --op-tests "$work/ops"
for f in "$work"/warp/*.spv "$work"/ops/*.spv; do spirv-val --target-env vulkan1.3 "$f" || { echo "invalid: $f"; exit 1; }; done
cat > "$work/screen.vert" <<'V'
#version 450
void main() { gl_Position = vec4(gl_VertexIndex == 1 ? 3 : -1, gl_VertexIndex == 2 ? 3 : -1, 0, 1); }
V
glslangValidator -V --quiet "$work/screen.vert" -o "$work/screen.spv"
"${CXX:-clang++}" -std=c++20 -O1 "$here/run_programs.cpp" -o "$work/run_programs" -lvulkan
"$work/run_programs" "$work/ops" "$work/screen.spv"
