#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Looks for everything a port's build needs, before the long work starts, and names all that is missing at once.
#   tools/port/needs.sh          exit code 1 when something is missing
#   CONVERTER=<file>             a finished shader converter: the .NET SDK and `patch` are not needed then
set -uo pipefail
export LC_ALL=C
cxx=${CXXC:-clang++}; cxx=${cxx#ccache }
missing=() apt=() pacman=() dnf=()
need() {      # what it is called, then its packages in Debian and Ubuntu, Arch, Fedora
  missing+=("$1"); apt+=($2); pacman+=($3); dnf+=($4)
}
have() { command -v "$1" >/dev/null 2>&1; }

if ! have "$cxx"; then need "clang 17 or later" clang clang clang
elif ! echo 'int x;' | "$cxx" -fdenormal-fp-math=dynamic -x c++ -c - -o /dev/null 2>/dev/null; then
  need "clang 17 or later (this is $("$cxx" --version | head -n 1))" clang-19 clang clang
fi
have ld.lld || need lld lld lld lld
have cmake || need "CMake 3.25 or later" cmake cmake cmake
if have cmake; then
  v=$(cmake --version | head -n 1 | grep -oE '[0-9]+\.[0-9]+' | head -n 1)
  [ "$(printf '%s\n' 3.25 "$v" | sort -V | head -n 1)" = 3.25 ] || need "CMake 3.25 or later (this is $v)" cmake cmake cmake
fi
have ninja || need Ninja ninja-build ninja ninja-build
have python3 || need "Python 3" python3 python python3
if [ -z "${CONVERTER:-}" ] || [ ! -x "$CONVERTER" ]; then
  have dotnet || need "the .NET 11 SDK" dotnet-sdk-11.0 dotnet-sdk dotnet-sdk-11.0
  have patch || need patch patch patch patch
fi
if ! have pkg-config; then need pkg-config pkg-config pkgconf pkgconf-pkg-config
else
  lib() { pkg-config --exists $1 || need "$2" "$3" "$4" "$5"; }
  lib "libavcodec libavutil" FFmpeg "libavcodec-dev libavutil-dev" ffmpeg ffmpeg-free-devel
  lib opus Opus libopus-dev opus opus-devel
  lib vpx libvpx libvpx-dev libvpx libvpx-devel
  lib dav1d dav1d libdav1d-dev dav1d libdav1d-devel
  lib "vorbis ogg" libvorbis libvorbis-dev libvorbis libvorbis-devel
  # SDL is built along with the port. It leaves out what it finds no headers for, and a game without a window or without sound helps nobody.
  pkg-config --exists x11 xext xcursor xi xrandr xfixes xscrnsaver ||
    pkg-config --exists wayland-client wayland-egl wayland-cursor egl xkbcommon ||
    need "the headers of X11 or Wayland" "libx11-dev libxext-dev libxcursor-dev libxi-dev libxrandr-dev libxfixes-dev libxss-dev libxkbcommon-dev" \
      "libx11 libxext libxcursor libxi libxrandr libxfixes libxss libxkbcommon" \
      "libX11-devel libXext-devel libXcursor-devel libXi-devel libXrandr-devel libXfixes-devel libXScrnSaver-devel libxkbcommon-devel"
  pkg-config --exists libpipewire-0.3 || pkg-config --exists libpulse || pkg-config --exists alsa ||
    need "the headers of PipeWire, PulseAudio or ALSA" libpulse-dev libpulse pulseaudio-libs-devel
fi
[ ${#missing[@]} -gt 0 ] || exit 0

if have apt-get; then how="sudo apt install ${apt[*]}"
elif have pacman; then how="sudo pacman -S --needed ${pacman[*]}"
elif have dnf; then how="sudo dnf install ${dnf[*]}"
else how=; fi
list=$(printf '%s, ' "${missing[@]}")
[ -z "$how" ] || echo "To install: $how"
echo "ERROR: missing on this computer: ${list%, }" 
exit 1
