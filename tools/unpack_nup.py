#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Unpack a .nup package of your own game into the folders a port reads: exefs/, romfs/ and dlc/<title id>/romfs/.

    tools/unpack_nup.py game.nup                 what is in it
    tools/unpack_nup.py game.nup --out dump      unpack it; a run that was stopped continues where it was
    tools/unpack_nup.py game.nup --out dump --only exefs

A .nup holds plain files: nothing is decrypted here and no keys are used. The layout is the format's own SPEC.md
(github.com/a55uka/nup, format 1), the same as in runtime/src/loader/nup.cpp. Files stored compressed need Python 3.14 or `zstandard`.

Which part goes where:
  exefs   the newest package with a program, and of those the one with the most modules
  romfs   the game's, with each update laid over it. A game whose data is an add-on (Xenoblade 3 on the Switch 2): the largest add-on;
          romfs is then a link to its folder in dlc/
  dlc     every other add-on
"""
import argparse
import os
import struct
import sys

NONE = 0xFFFFFFFF
ZSTD = b"\x28\xb5\x2f\xfd"
STEP = 8 << 20


class Bad(Exception):
    pass


def zstd_reader():
    try:
        from compression import zstd                    # Python 3.14
        return zstd.ZstdDecompressor
    except ImportError:
        pass
    try:
        import zstandard
        return lambda: zstandard.ZstdDecompressor().decompressobj()
    except ImportError:
        raise Bad("this package holds compressed files: install the Python package 'zstandard', or use Python 3.14") from None


class Nup:
    def __init__(self, path):
        self.f = open(path, "rb")
        real = os.fstat(self.f.fileno()).st_size
        head = self.f.read(0x80)
        if len(head) < 0x80 or head[:4] != b"NUP\x01":
            raise Bad("not a .nup package")
        toc_at, toc_size = struct.unpack_from("<QQ", head, 0x08)
        size, = struct.unpack_from("<Q", head, 0x40)
        if size != real or not 0x30 <= toc_size <= 1 << 30 or toc_at > real - toc_size:
            raise Bad("the package is damaged or incomplete")
        self.size = real
        self.f.seek(toc_at)
        b = self.b = self.f.read(toc_size)
        if b[:4] != b"TOC\x01":
            raise Bad("the table of contents is damaged")
        packages, self.dirs, self.files, self.pool, self.pool_size = struct.unpack_from("<IQQQQ", b, 4)
        self.dir_at = 0x30 + 0x40 * packages
        self.file_at = self.dir_at + 0x18 * self.dirs
        self.child_at = self.file_at + 0x50 * self.files
        if self.child_at > self.pool or self.pool + self.pool_size > toc_size:
            raise Bad("the table of contents is damaged")
        self.packages = []
        for i in range(packages):
            title, _, exefs, romfs, version = struct.unpack_from("<QIIII", b, 0x30 + 0x40 * i)
            self.packages.append({"id": title, "exefs": exefs, "romfs": romfs, "version": version, "kind": b[0x30 + 0x40 * i + 0x18]})

    def name(self, record):
        at, n = struct.unpack_from("<II", self.b, record)
        if not n or at + n > self.pool_size:
            raise Bad("a file name is damaged")
        s = self.b[self.pool + at:self.pool + at + n].decode("utf-8")
        if s in (".", "..") or any(c in s for c in "/\\:\0"):       # it becomes a path on this computer
            raise Bad("a file name is not allowed: %r" % s)
        return s

    def walk(self, folder, prefix="", depth=0):
        """(path, size, offset, stored size, codec) of every file below a folder."""
        if folder >= self.dirs or depth > 64:
            raise Bad("the folder tree is damaged")
        first, count = struct.unpack_from("<II", self.b, self.dir_at + 0x18 * folder + 8)
        if self.child_at + 4 * (first + count) > self.pool:
            raise Bad("the folder tree is damaged")
        for child in struct.unpack_from("<%dI" % count, self.b, self.child_at + 4 * first):
            if child < self.dirs:
                yield from self.walk(child, prefix + self.name(self.dir_at + 0x18 * child) + "/", depth + 1)
                continue
            if child - self.dirs >= self.files:
                raise Bad("the folder tree is damaged")
            r = self.file_at + 0x50 * (child - self.dirs)
            size, at, stored = struct.unpack_from("<QQQ", self.b, r + 8)
            if at > self.size or stored > self.size - at:
                raise Bad("%s lies outside the package" % (prefix + self.name(r)))
            yield prefix + self.name(r), size, at, stored, self.b[r + 0x40]

    def unpack(self, entry, target):
        path, size, at, stored, codec = entry
        if codec not in (0, 1):
            raise Bad("%s is stored in a way this program does not know (%d)" % (path, codec))
        self.f.seek(at)
        packed = codec == 1 or stored != size
        out = zstd_reader()() if packed and size else None
        left, written = stored if packed else size, 0
        with open(target + ".part", "wb") as g:
            while left:
                data = self.f.read(min(left, STEP))
                if not data:
                    raise Bad("the package ends too early")
                left -= len(data)
                data = out.decompress(data) if out else data
                written += len(data)
                if written > size:
                    raise Bad("%s is damaged" % path)
                g.write(data)
        if written != size:
            raise Bad("%s is damaged" % path)
        os.replace(target + ".part", target)


def plan(nup):
    """[(package, 'exefs' or 'romfs', folder below the output)], and the folder romfs is a link to (or None)."""
    programs = [p for p in nup.packages if p["exefs"] != NONE]
    if not programs:
        raise Bad("the package holds no program")
    addons = [p for p in nup.packages if p["exefs"] == NONE and p["romfs"] != NONE]
    best = max(programs, key=lambda p: (p["version"], sum(1 for _ in nup.walk(p["exefs"])), p["id"]))
    jobs, link = [(best, "exefs", "exefs")], None
    data = sorted((p for p in programs if p["romfs"] != NONE), key=lambda p: (p["version"], p["id"]))
    jobs += [(p, "romfs", "romfs") for p in data]
    if not data and addons:
        largest = max(addons, key=lambda p: sum(e[1] for e in nup.walk(p["romfs"])))
        link = "dlc/%016x/romfs" % largest["id"]
    jobs += [(p, "romfs", "dlc/%016x/romfs" % p["id"]) for p in addons]
    return jobs, link


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("package")
    ap.add_argument("--out", help="the folder to unpack into (without it: only list)")
    ap.add_argument("--only", choices=("exefs", "romfs"))
    a = ap.parse_args(argv)
    try:
        nup = Nup(a.package)
        jobs, link = plan(nup)
        layers = sum(folder == "romfs" for _, _, folder in jobs)       # a file of an update can have the size of the one below it
        for package, part, folder in jobs:
            if a.only and (a.only == "exefs") != (part == "exefs"):
                continue
            entries = list(nup.walk(package[part]))
            total, done, shown = sum(e[1] for e in entries), 0, -1
            print("%016X version %d: %d files, %.2f GB -> %s" % (package["id"], package["version"], len(entries), total / 1e9, folder), flush=True)
            for e in entries if a.out else ():
                target = os.path.join(a.out, *folder.split("/"), *e[0].split("/"))
                if layers > 1 and folder == "romfs" or not os.path.isfile(target) or os.path.getsize(target) != e[1]:
                    os.makedirs(os.path.dirname(target), exist_ok=True)
                    nup.unpack(e, target)
                done += e[1]
                if total and done * 20 // total != shown:
                    shown = done * 20 // total
                    print("  %3d %%" % (100 * done // total), flush=True)
        if link and a.out and a.only != "exefs" and not os.path.lexists(os.path.join(a.out, "romfs")):
            if os.name == "nt":      # there a link needs rights that players seldom have, a junction none
                import _winapi
                _winapi.CreateJunction(os.path.abspath(os.path.join(a.out, link)), os.path.join(a.out, "romfs"))
            else:
                os.symlink(link, os.path.join(a.out, "romfs"))
    except Bad as e:
        print("ERROR: %s" % e, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
