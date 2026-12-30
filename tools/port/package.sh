#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Packs a port for a release: its own files, Meridian, the finished shader converter, and the third-party sources and Python packages the build
# would fetch. Nothing of a game is in it: only files git knows are taken, and the player's copy is asked for on the player's computer.
#   meridian/tools/port/package.sh <version> [output folder]      from the port's folder
#   OFFLINE=1             fetches nothing: what is not on this computer is left out and named
#   SHADER_CONVERTER=<f>  a finished converter, instead of building it here
# The converter runs on systems as new as the one it is built on, or newer: build it on the oldest one you want to support.
set -euo pipefail
version=${1:?usage: package.sh <version> [output folder]}; version=${version#v}
[[ $version =~ ^[0-9]+\.[0-9]+\.[0-9]+([-+.][0-9A-Za-z.]+)?$ ]] || { echo "ERROR: $version is not a version like 1.2.0" >&2; exit 1; }
port=$PWD; out=$(realpath -m "${2:-release}")
M=$(cd "$(dirname "$0")/../.." && pwd)
stop() { echo "ERROR: $*" >&2; exit 1; }
[ -f game.sh ] && [ -f recomplauncher.json ] || stop "run this in the folder of a port that has game.sh and recomplauncher.json"
. ./game.sh
program=$(python3 -c 'import json; p = json.load(open("recomplauncher.json"))["start"]["program"]; print(p if isinstance(p, str) else p[0])')
[ -x "$program" ] || stop "recomplauncher.json starts $program, and there is no such program here"
for d in "$port" "$M"; do [ -z "$(git -C "$d" status --porcelain --untracked-files=no)" ] || stop "$d has changes that are not committed: they would be left out"; done
pinned=$(git ls-files -s meridian | awk '$1 == 160000 {print $2}')
[ -z "$pinned" ] || [ "$pinned" = "$(git -C "$M" rev-parse HEAD)" ] || stop "Meridian is not at the commit this port names ($pinned)"

name=$program-$version-linux-x86_64
work=$(mktemp -d); trap 'rm -rf "${work:?}"' EXIT
top=$work/$name; mkdir -p "$top/meridian"
git archive HEAD -- . ':(exclude).github' ':(exclude)meridian' | tar -x -C "$top"
git -C "$M" archive HEAD -- . ':(exclude).github' ':(exclude)examples' ':(exclude)*/tests/*' ':(exclude)tools/homebrew' ':(exclude)tools/tiling/oracle' \
  ':(exclude)tools/shader-converter/third_party' ':(exclude)tools/shader-converter/ampere' ':(exclude)tools/shader-converter/harness' | tar -x -C "$top/meridian"

echo "== Shader converter"
C=${SHADER_CONVERTER:-$M/tools/shader-converter/bin/spirv_harness}
[ -n "${SHADER_CONVERTER:-}" ] || "$M/tools/shader-converter/build.sh"
"$C" --version >/dev/null || stop "$C does not run"
install -D -m 755 "$C" "$top/meridian/tools/shader-converter/bin/spirv_harness"

echo "== Third-party sources"
mkdir -p "$top/deps"
cache=${NXRT_DEPS_DIR:-${XDG_CACHE_HOME:-$HOME/.cache}/nxrt/deps}
python3 - "$M/runtime/cmake" <<'PY' | while read -r url file sum; do
import pathlib, re, sys
for f in sorted(pathlib.Path(sys.argv[1]).glob("*.cmake")):
    for block in re.findall(r"^\s*FetchContent_Declare\((.*?)\)", f.read_text(encoding="utf-8"), re.S | re.M):
        repo, commit = re.search(r"\bGIT_REPOSITORY (\S+)", block), re.search(r"\bGIT_TAG ([0-9a-f]{40})\b", block)
        if repo and commit:
            print(repo[1], "git", commit[1])
            continue
        url = re.search(r"\bURL (\S+)", block)
        name = re.search(r"\bDOWNLOAD_NAME (\S+)", block)
        sum_ = re.search(r"\bURL_HASH SHA256=([0-9a-f]{64})", block)
        if not url or not sum_:
            sys.exit("ERROR: no archive with a checksum: " + block.split()[0])
        print(url[1], name[1] if name else url[1].rsplit("/", 1)[1], sum_[1])
PY
  if [ "$file" = git ]; then
    file=$(basename "$url" .git) to=$top/meridian/tools/textures/third_party
    [ "$file" = astc-encoder ] || { echo "ERROR: where does $file go?" >&2; exit 1; }      # runtime/cmake/gfx_deps.cmake looks there first
    git init -q --bare "$cache/$file.git"
    if ! git -C "$cache/$file.git" cat-file -e "$sum^{commit}" 2>/dev/null; then
      [ "${OFFLINE:-0}" != 1 ] || { echo "left out: $file"; continue; }
      git -C "$cache/$file.git" fetch -q --depth 1 "$url" "$sum"
    fi
    mkdir -p "$to/$file"; git -C "$cache/$file.git" archive "$sum" Source LICENSE.txt | tar -x -C "$to/$file"
  elif echo "$sum  $cache/$file" | sha256sum -c --status 2>/dev/null; then cp "$cache/$file" "$top/deps/$file"
  elif [ "${OFFLINE:-0}" = 1 ]; then echo "left out: $file"; continue
  else curl -fsSL --retry 3 -o "$top/deps/$file" "$url" && echo "$sum  $top/deps/$file" | sha256sum -c --status || { echo "ERROR: $url could not be fetched whole" >&2; exit 1; }; fi
  echo "$file"
done

echo "== Python packages"
# Compiled packages carry the Python version in their file names, so one folder serves them all.
if [ "${OFFLINE:-0}" = 1 ]; then echo "left out: Python packages"
else
  mkdir -p "$work/wheels" "$top/python"
  grep -E '^(capstone|lz4|pyelftools|zstandard)' "$M/recomp/requirements.txt" | sed 's/[;#].*//' > "$work/packages.txt"
  for v in 3.10 3.11 3.12 3.13 3.14; do
    python3 -m pip download -q --no-deps --only-binary=:all: --python-version "$v" --implementation cp --platform manylinux2014_x86_64 \
      --platform manylinux_2_17_x86_64 --platform manylinux_2_28_x86_64 -d "$work/wheels" -r "$work/packages.txt" || stop "no Python packages for Python $v"
  done
  for w in "$work"/wheels/*.whl; do python3 -c 'import sys, zipfile; zipfile.ZipFile(sys.argv[1]).extractall(sys.argv[2])' "$w" "$top/python"; echo "${w##*/}"; done
fi

{ echo "$version"; echo "$program $(git rev-parse HEAD)"; echo "Meridian $(git -C "$M" rev-parse HEAD)"; } > "$top/VERSION"
bad=$(find "$top" \( -iname '*.nup' -o -iname '*.nsp' -o -iname '*.xci' -o -iname '*.nca' -o -iname '*.keys' -o -iname '*.spv' -o -name recompdata -o -path "$top/dump" -o -path "$top/build" -o -path "$top/run" \) -print)
[ -z "$bad" ] || stop "these must not be in a release: $bad"
mkdir -p "$out"
tar -C "$work" --sort=name --owner=0 --group=0 --numeric-owner -cJf "$out/$name.tar.xz" "$name"
echo "RELEASE_OK: $out/$name.tar.xz ($(du -h "$out/$name.tar.xz" | cut -f1))"
