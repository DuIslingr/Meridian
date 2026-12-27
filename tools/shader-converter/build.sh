#!/usr/bin/env bash
# Builds the shader converter as one program that needs no .NET on the player's machine:
#   tools/shader-converter/build.sh [output folder]      (default: tools/shader-converter/bin)
# Needs the .NET 11 SDK, clang and `patch`. The compiler packages (ILCompiler) come from NuGet on the first build;
# OFFLINE=1 takes them from ~/.nuget/packages only.
set -euo pipefail
cd "$(dirname "$0")"
out="$(realpath -m "${1:-bin}")"
src=()
if [ "${OFFLINE:-0}" = 1 ]; then src=(--source "$HOME/.nuget/packages"); fi
dotnet publish harness/SpirvHarness.csproj -c Release -r linux-x64 "${src[@]}" \
  -p:PublishAot=true -p:IlcOptimizationPreference=Speed -p:DebugType=none -p:NuGetAudit=false -o "$out"
echo "CONVERTER_OK: $out/spirv_harness (translations version $("$out/spirv_harness" --version))"
