#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Fill the shader cache from the player's own dump: every shader stored in the game's files, converted to SPIR-V.

    python3 addons/monolith/tools/shaders_from_dump.py --dump dump --cache run/shader_cache/spirv \
        --converter tools/shader-converter/bin/spirv_harness

The new cache is built beside the old one and takes its place at the end, so a run that is stopped or fails leaves the old one as it
was. Shaders the port converted while the game ran (they are in no file) are taken over when the same converter made them;
otherwise the port converts them again when the game asks. translator.txt in the cache holds the converter's version.

Progress lines are "PROGRESS <0..1> <text>". Exit codes: 0 done, 3 no game files or no shaders found, 4 converter missing, 5 it failed.
"""
import argparse
import os
import shutil
import subprocess
import sys
import threading
import time
from concurrent.futures import ProcessPoolExecutor

import shader_blocks

STAMP = "translator.txt"
CHUNK = 256 << 20
NO_SHADERS = {"exefs", "sound", "movie", "movie4", "stream"}   # folders not worth reading (only used without archives)


def progress(fraction, text):
    print("PROGRESS %.3f %s" % (fraction, text), flush=True)


def game_files(dump):
    """The files to read, each once (romfs can be a link to the add-on content's folder that holds the same files): every .ard below the
    dump; for a game without archives (Xenoblade 1) the loose files of its romfs, without sound and films."""
    found, loose, seen = {}, {}, set()
    for top, dirs, files in os.walk(dump, followlinks=True):
        real = os.path.realpath(top)
        if real in seen:
            dirs[:] = []
            continue
        seen.add(real)
        for name in files:
            p = os.path.realpath(os.path.join(top, name))
            if name.endswith(".ard"):
                if os.path.getsize(p) > 0:
                    found[p] = True
            elif not NO_SHADERS.intersection(os.path.relpath(top, dump).split(os.sep)) and os.path.getsize(p) >= shader_blocks.CONTROL_SIZE:
                loose[p] = True
    return sorted(found or loose)


def pieces(files):
    """(bytes, [(file, from, to), ...]) for one worker each: big files in parts, small ones together."""
    out, small, size = [], [], 0
    for p in files:
        n = os.path.getsize(p)
        if n >= CHUNK // 4:
            out += [(min(CHUNK, n - lo), [(p, lo, min(lo + CHUNK, n))]) for lo in range(0, n, CHUNK)]
            continue
        small.append((p, 0, n))
        size += n
        if size >= CHUNK // 4 or len(small) >= 500:
            out.append((size, small))
            small, size = [], 0
    return out + ([(size, small)] if small else [])


def read_piece(parts):
    res = {}
    for part in parts:
        for h, v in shader_blocks.work(part)[1].items():
            res.setdefault(h, v)
    return res


def default_jobs():
    """One job per core but one, and no more than one per GB of memory that is free now."""
    jobs = max(1, (os.cpu_count() or 2) - 1)
    try:
        with open("/proc/meminfo") as f:
            free = next(int(l.split()[1]) for l in f if l.startswith("MemAvailable:")) >> 20
        jobs = min(jobs, max(1, free))
    except (OSError, StopIteration):
        pass
    return min(jobs, 16)


def read_rows(path):
    """results.tsv: (header, {hash: line})."""
    try:
        with open(path, encoding="utf-8") as f:
            head = f.readline().rstrip("\r\n")
            return head, {l.split("\t", 1)[0]: l.rstrip("\r\n") for l in f if l.strip()}
    except OSError:
        return "", {}


def version_of(converter):
    try:
        r = subprocess.run([converter, "--version"], capture_output=True, text=True, timeout=60)
    except (OSError, subprocess.TimeoutExpired):
        return ""
    return r.stdout.strip() if r.returncode == 0 else ""


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--dump", required=True, help="folder with exefs, romfs and (add-on content) dlc")
    ap.add_argument("--cache", required=True, help="the cache folder, .../shader_cache/spirv")
    ap.add_argument("--converter", required=True, help="the spirv_harness program")
    ap.add_argument("--jobs", type=int, default=0)
    a = ap.parse_args(argv)
    jobs = a.jobs or default_jobs()
    cache = os.path.abspath(a.cache)

    version = version_of(a.converter)
    if not version:
        print("ERROR: %s does not run" % a.converter, flush=True)
        return 4
    files = game_files(a.dump)
    if not files:
        print("ERROR: no game files in " + a.dump, flush=True)
        return 3

    work, new, old = cache + ".blocks", cache + ".new", cache + ".old"
    if not os.path.isdir(cache) and os.path.isdir(old):
        os.rename(old, cache)   # stopped between the two renames at the end of an earlier run
    for d in (work, new, old):
        shutil.rmtree(d, ignore_errors=True)
    os.makedirs(work)
    t0 = time.time()
    try:
        # 1. the shaders in the game files
        tasks = pieces(files)
        total = sum(n for n, _ in tasks)
        blocks, done = {}, 0
        progress(0, "Reading shaders from the game files...")
        with ProcessPoolExecutor(min(jobs, len(tasks))) as ex:
            for (size, _), res in zip(tasks, ex.map(read_piece, [t for _, t in tasks])):
                for h, v in res.items():
                    blocks.setdefault(h, v)
                done += size
                progress(0.4 * done / total, "Reading shaders from the game files (%.1f / %.1f GB)..." % (done / 1e9, total / 1e9))
        if not blocks:
            print("ERROR: no shaders found in the game files", flush=True)
            return 3
        shader_blocks.write_blocks(blocks, work)
        count = len(blocks)
        del blocks
        print("%d shaders in %d files, read in %.0f s" % (count, len(files), time.time() - t0), flush=True)

        # 2. to SPIR-V
        t1 = time.time()
        p = subprocess.Popen([a.converter, "--batch", work, "--out", new, "--jobs", str(jobs), "--no-val"],
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
        tail = []
        reader = threading.Thread(target=lambda: [tail.append(l) or (len(tail) > 40 and tail.pop(0)) for l in p.stdout], daemon=True)
        reader.start()
        while p.poll() is None:
            time.sleep(0.5)
            try:
                n = sum(1 for e in os.scandir(new) if e.name.endswith(".spv"))
            except OSError:
                n = 0
            progress(0.4 + 0.55 * min(1.0, n / count), "Converting shaders (%d / %d)..." % (n, count))
        reader.join(5)
        if p.returncode != 0:
            print("".join(tail[-20:]) + "ERROR: the converter ended with code %d" % p.returncode, flush=True)
            return 5

        # 3. the list the port reads: only shaders that have a file
        progress(0.95, "Finishing the shader cache...")
        have = {e.name[:-4] for e in os.scandir(new) if e.name.endswith(".spv")}
        head, rows = read_rows(os.path.join(new, "results.tsv"))
        rows = {h: l for h, l in rows.items() if h in have}
        if "resources" not in head.split("\t") or len(rows) < count * 0.9:
            print("ERROR: only %d of %d shaders could be converted" % (len(rows), count), flush=True)
            return 5
        made = len(rows)
        # what the converter left out or found odd, by message: such shaders may draw wrong
        at, notes = head.split("\t").index("translator_messages") if "translator_messages" in head.split("\t") else -1, {}
        for line in rows.values() if at >= 0 else ():
            for note in filter(None, line.split("\t")[at].split(" | ")):
                notes[note] = notes.get(note, 0) + 1
        for note, n in sorted(notes.items(), key=lambda kv: -kv[1])[:20]:
            print("NOTE: %d shaders: %s" % (n, note), flush=True)
        try:
            with open(os.path.join(cache, STAMP), encoding="utf-8") as f:
                same = f.read().strip() == version
        except OSError:
            same = False
        old_head, old_rows = read_rows(os.path.join(cache, "results.tsv"))
        if same and old_head == head:
            for h, line in old_rows.items():
                src = os.path.join(cache, h + ".spv")
                if h not in rows and os.path.isfile(src):
                    shutil.copy2(src, os.path.join(new, h + ".spv"))
                    rows[h] = line
        with open(os.path.join(new, "results.tsv"), "w", encoding="utf-8", newline="\n") as f:
            f.write(head + "\n" + "".join(l + "\n" for l in rows.values()))
        with open(os.path.join(new, STAMP), "w", encoding="utf-8") as f:
            f.write(version + "\n")

        if os.path.isdir(cache):
            os.rename(cache, old)
        os.rename(new, cache)
        shutil.rmtree(old, ignore_errors=True)
        progress(1, "Shaders ready.")
        print("%d converted in %.0f s, %d not supported by the converter, %d from earlier play; %.0f s in all" % (
            made, time.time() - t1, count - made, len(rows) - made, time.time() - t0), flush=True)
        return 0
    finally:
        shutil.rmtree(work, ignore_errors=True)
        shutil.rmtree(new, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
