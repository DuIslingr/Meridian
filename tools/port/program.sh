# SPDX-License-Identifier: GPL-3.0-or-later
# What a port's own program does. The port has a small script with the port's name that goes to its own folder and sources this:
#   <port> [options for the game]          plays
#   <port> --prepare [--game=<copy>]       builds it first, from a .nup file or a folder with exefs/ and romfs/; without --game from what is there
# With RECOMPLAUNCHER_DATA set, everything that is made goes into that folder, and dump/, build/ and run/ are links into it (docs/RECOMPLAUNCHER.md).
# The port's folder has game.sh, build.sh, play.sh and defaults/ (docs/RECOMPLAUNCHER.md).
set -uo pipefail
. ./game.sh
TOP=$PWD
DATA=${RECOMPLAUNCHER_DATA:-}; DATA=${DATA%/}
MERIDIAN=${MERIDIAN_DIR:-$TOP/meridian}
TITLE=${TITLE:-$GAME}

progress() { printf 'progress %s %s\n' "$1" "$2"; }
stop() { printf '%s\n' "$1"; exit "${2:-1}"; }
wrong() { printf 'wrong-input game %s\n' "$1"; exit 1; }
ours() { [ -n "$DATA" ] && { [ "$(readlink dump)" = recompdata/dump ] || [ "$(readlink dump)" = "$DATA/dump" ]; }; }      # dump/ is the link place() made
build_id() { od -An -v -tx1 -j64 -N20 "$1" 2>/dev/null | tr -d ' \n'; }

# Everything made by the port goes to DATA. A folder or link of the player's own is left alone, and DATA then points at it.
place() {
  local d link at
  mkdir -p "$DATA" || stop "$DATA cannot be written to."
  for d in dump build run; do
    link=$DATA/$d
    [ "$DATA" != "$TOP/recompdata" ] || link=recompdata/$d
    if [ ! -e "$d" ] && [ ! -L "$d" ]; then ln -s "$link" "$d" || stop "$TOP cannot be written to."; fi
    at=$(readlink "$d" 2>/dev/null) || at=
    if [ "$at" = "$link" ]; then
      [ "$d" = dump ] || mkdir -p "$DATA/$d" || stop "$DATA cannot be written to."
    else
      [ -e "$DATA/$d" ] || [ -L "$DATA/$d" ] || ln -s "$TOP/$d" "$DATA/$d"
    fi
  done
}

# The port's own files as "md5  name" lines: what a new release changed.
sources() {
  find -H build.sh game.sh CMakeLists.txt scripts lift sites src "$MERIDIAN" \( -name .git -o -name __pycache__ -o -name docs -o -name tests \) -prune \
    -o -type f ! -name '*.md' -print0 2>/dev/null | LC_ALL=C sort -z | xargs -0 md5sum
}

# What a copy is known by: cheap to work out, also for a file of 30 GB.
copy_key() {
  if [ -d "$1" ]; then { echo "$1"; stat -c '%s %Y' "$1/exefs/main"; ls "$1/dlc" 2>/dev/null; } | md5sum | cut -c1-32
  else { stat -c %s "$1"; head -c 1048576 "$1"; tail -c 4194304 "$1"; } | md5sum | cut -c1-32; fi
}

# Stage, share of the stage that is done and text, from the log of the work so far.
state() {
  local stage n all
  stage=$(grep -a '^== ' "$LOG" | tail -n 1)
  case $stage in
    "== Unpacking"*) n=$(grep -aoE '^ +[0-9]+ %$' "$LOG" | tail -n 1 | tr -dc 0-9)
      echo "0.02 0.15 ${n:-0} 100 Unpacking your copy" ;;
    "== Translating"*) set -- $MODULES; all=$#
      n=$(sed -n '/^== Translating/,$p' "$LOG" | grep -acE "^(${MODULES// /|})(: up to date)?$")
      echo "0.15 0.28 $((n > 0 ? n - 1 : 0)) $all Translating the game's program" ;;
    "== Compiling"*) all=$(grep -aoE '^[0-9]+ files to compile' "$LOG" | tail -n 1 | tr -dc 0-9)
      n=$(find -L build/obj -name '*.o' -newer build/obj/todo.txt 2>/dev/null | wc -l)
      echo "0.28 0.72 $n ${all:-1} Compiling it" ;;
    "== Building"*) n=$(grep -aoE '^\[[0-9]+/[0-9]+\]' "$LOG" | tail -n 1 | tr -d '[]')
      echo "0.72 0.84 ${n%/*} ${n#*/} Building the port" ;;
    "== Converting"*) n=$(grep -aoE '^PROGRESS [0-9.]+' "$LOG" | tail -n 1 | cut -c10-)
      echo "0.84 0.99 $(awk -v x="${n:-0}" 'BEGIN{printf "%d", x * 100}') 100 Converting the game's shaders" ;;
    *) echo "0.02 0.02 0 1 Starting" ;;
  esac
}

# Runs `work` with its output in LOG, and tells how far it is. Stopping this program stops the work too.
follow() {
  local pid from to n all text now said= share most=0 quiet=0
  export -f work; export COPY OUT TOP MERIDIAN
  setsid bash -c work > "$LOG" 2>&1 &
  pid=$!
  echo "$pid" > build/.lock
  trap 'kill -TERM -- "-$pid" 2>/dev/null; exit 130' INT TERM HUP
  while kill -0 "$pid" 2>/dev/null; do
    sleep 1
    read -r from to n all text < <(state)
    share=$(awk -v a="$from" -v b="$to" -v n="${n:-0}" -v m="${all:-1}" 'BEGIN{if (m < 1) m = 1; x = n / m; if (x > 1) x = 1; printf "%d", 100 * (a + (b - a) * x) + 0.5}')
    [ "$share" -ge "$most" ] && most=$share || share=$most          # a package with several parts starts again at 0
    now="$share $text"
    if [ "$now" != "$said" ] || [ $((quiet += 1)) -ge 300 ]; then progress "$(printf '0.%02d' "$share")" "$text"; said=$now quiet=0; fi
  done
  wait "$pid"
}

# In a process group of its own.
work() {
  set -euo pipefail
  if [ -n "$COPY" ]; then
    echo "== Unpacking"
    "$NX_PYTHON" -B "$MERIDIAN/tools/unpack_nup.py" "$COPY" --out "$OUT"
  fi
  ./build.sh
}

prepare() {
  local copy=$1 key= parts made list left tmp id needed room f
  [ -f "$MERIDIAN/cmake/NxrtGame.cmake" ] || stop "Meridian is missing in $MERIDIAN."
  mkdir -p build || stop "$TOP/build cannot be written to."
  # A run that was cut off can have left its work behind: that ends first.
  exec 9<>build/.lock
  if ! flock -n 9; then
    left=$(cat build/.lock); [ -z "$left" ] || kill -TERM -- "-$left" 2>/dev/null
    flock -w 20 9 || stop "Another build of $TITLE is still running. Wait for it to end, then try again."
  fi
  progress 0.01 "Checking"
  LOG=build/prepare.log COPY= OUT=$TOP/dump
  export CCACHE_DISABLE=1                        # its files would lie outside of the port's folder
  [ -n "$DATA" ] || unset CCACHE_DISABLE

  if [ -n "$copy" ]; then
    case $copy in /*) ;; *) copy=$TOP/$copy;; esac
    [ -e "$copy" ] || wrong "It is not there: $copy"
    copy=$(realpath "$copy")
    if [ -d "$copy" ]; then
      [ -f "$copy/exefs/main" ] && [ -d "$copy/romfs" ] || wrong "This folder has no exefs/main and romfs. Choose the folder that holds both, or a .nup file."
      [ "$(build_id "$copy/exefs/main")" = "$BUILD_ID" ] || wrong "This is another version of the game. $TITLE is made for $VERSION_TEXT."
    else
      [ "$(head -c 4 "$copy" | od -An -tx1 | tr -d ' \n')" = 4e555001 ] || wrong "This is not a .nup file. Encrypted packages (.nsp, .xci) cannot be read."
    fi
    if [ -n "${NEEDS_ADDON:-}" ] && [ -d "$copy" ] && [ ! -d "$copy/dlc/$NEEDS_ADDON/romfs" ]; then
      wrong "The add-on data is missing, and the game does not start without it: dlc/$NEEDS_ADDON/romfs."
    fi
    key=$(copy_key "$copy")
  elif [ ! -f dump/exefs/main ]; then
    wrong "Choose your copy of the game: a .nup file, or a folder with exefs and romfs."
  fi

  # Nothing to do when neither the port, the copy nor the processor changed.
  list=$(sources)
  parts="$(md5sum <<< "$list" | cut -c1-32) $(grep -m 1 '^flags' /proc/cpuinfo | md5sum | cut -c1-32)"
  made=$(cat build/.made_from 2>/dev/null) || made=
  if [ "$made" = "$parts" ] && { [ -z "$key" ] || [ "$key" = "$(cat build/.copy 2>/dev/null)" ]; } &&
     [ -x "build/boot/${GAME}_boot" ] && [ -f run/shader_cache/made_from.txt ] && [ -f dump/exefs/main ]; then
    progress 1 "Already built"; exit 0
  fi
  rm -f build/.made_from

  [ ! -d python ] || export PYTHONPATH=$TOP/python${PYTHONPATH:+:$PYTHONPATH}
  CONVERTER=${SHADER_CONVERTER:-$MERIDIAN/tools/shader-converter/bin/spirv_harness} "$MERIDIAN/tools/port/needs.sh" || exit 1
  if [ -z "${NX_PYTHON:-}" ]; then NX_PYTHON=$(command -v python3); [ ! -x .venv/bin/python ] || NX_PYTHON=$TOP/.venv/bin/python; fi
  export NX_PYTHON
  "$NX_PYTHON" -c 'import capstone, lz4, elftools, sys
if sys.version_info < (3, 14): import zstandard' 2>/dev/null ||
    stop "The Python packages of the translator are missing: python3 -m venv .venv && .venv/bin/pip install -r $MERIDIAN/recomp/requirements.txt"

  if [ -n "$key" ] && [ "$key" != "$(cat build/.copy 2>/dev/null)" ]; then
    if [ -d "$copy" ]; then
      if ours; then ln -sfn "$copy" "$DATA/dump"
      elif [ ! -e dump ] && [ ! -L dump ]; then ln -s "$copy" dump
      else [ dump -ef "$copy" ] || stop "$TOP/dump is there already. Take it away to use another copy, or leave --game out."; fi
    else
      # The program first: a package of another version changes nothing.
      tmp=$(mktemp -d) || stop "There is no room for temporary files."
      if ! "$NX_PYTHON" -B "$MERIDIAN/tools/unpack_nup.py" "$copy" --out "$tmp" --only exefs > "$LOG" 2>&1; then
        rm -rf "${tmp:?}"; wrong "$(tail -n 1 "$LOG" | sed 's/^ERROR: //')"
      fi
      id=$(build_id "$tmp/exefs/main"); rm -rf "${tmp:?}"
      [ "$id" = "$BUILD_ID" ] || wrong "This package holds another version of the game. $TITLE is made for $VERSION_TEXT."
      if [ -n "${NEEDS_ADDON:-}" ] && ! grep -qi "dlc/$NEEDS_ADDON/romfs" <<< "$("$NX_PYTHON" -B "$MERIDIAN/tools/unpack_nup.py" "$copy")"; then
        wrong "The add-on data ($NEEDS_ADDON) is not in this package, and the game does not start without it."
      fi
      COPY=$copy
      if ours; then
        # Unpacked files of another copy go; those of this one, from a run that was cut off, are used.
        OUT=$DATA/game
        [ "$(cat "$DATA/game/.copy" 2>/dev/null)" = "$key" ] || rm -rf "${DATA:?}/game"
        mkdir -p "$OUT" && echo "$key" > "$OUT/.copy" || stop "$DATA cannot be written to."
        ln -sfn game "$DATA/dump"
      fi
      needed=$(($(stat -c %s "$copy") / 1048576 + 3072))
      [ ! -d "$OUT" ] || needed=$((needed - $(du -sm "$OUT/" | cut -f1)))
      room=$(df -Pm "$(dirname "$OUT")" | awk 'NR == 2 {print $4}')
      [ "$room" -ge "$needed" ] || stop "Not enough free space: about $((needed / 1024 + 1)) GB are needed, $((room / 1024)) GB are free."
    fi
  fi

  # Files of a new release can be older than what was built from the last one: those that changed count as new.
  if [ -f build/.sources ]; then
    comm -13 <(LC_ALL=C sort build/.sources) <(LC_ALL=C sort <<< "$list") | cut -c35- | tr '\n' '\0' | xargs -0 -r touch -c --
  fi
  printf '%s\n' "$list" > build/.sources

  if ! follow; then
    grep -avE '^PROGRESS|^ +[0-9]+ %$|^\[[0-9]+/|^ERROR' "$LOG" | tail -n 7
    echo "Everything that was printed is in $(realpath "$LOG")"
    if grep -aq 'No space left on device' "$LOG"; then echo "The drive is full. Make room, then set it up again: it goes on where it stopped."
    else grep -a '^ERROR' "$LOG" | tail -n 1; fi
    exit 1
  fi
  mkdir -p run && for f in defaults/*.ini; do [ -e "run/${f##*/}" ] || cp "$f" "run/${f##*/}" || stop "$TOP/run cannot be written to."; done
  [ -z "$key" ] || echo "$key" > build/.copy
  if [ -n "$DATA" ] && [ -d "$DATA/game" ] && [ -L "$DATA/dump" ] && [ "$(readlink "$DATA/dump")" != game ]; then rm -rf "${DATA:?}/game"; fi
  echo "$parts" > build/.made_from
  progress 1 "Ready to play"
}

[ -z "$DATA" ] || place
if [ "${1:-}" = --prepare ]; then
  shift; copy=
  while [ $# -gt 0 ]; do
    case $1 in --game=*) copy=${1#--game=};; --game) shift; copy=${1:-};; *) stop "unknown option: $1";; esac
    shift
  done
  prepare "$copy"
  exit 0
fi
[ -x "build/boot/${GAME}_boot" ] || stop "$TITLE has not been built from your copy of the game yet: ${0##*/} --prepare --game=<your game.nup>" 20
exec ./play.sh "$@"
