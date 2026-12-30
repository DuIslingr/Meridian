#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""unpack_nup.py with packages made here: python3 tools/test_unpack_nup.py"""
import io
import os
import struct
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import unpack_nup  # noqa: E402

NONE = unpack_nup.NONE


def make(path, packages, codec=0, rename=None):
    """packages: [(title id, version, {exefs files} or None, {romfs files} or None)]"""
    dirs, files, children, pool, data = [], [], [], bytearray(), bytearray()

    def text(s):
        s = (rename or {}).get(s, s).encode()
        pool.extend(s)
        return len(pool) - len(s), len(s)

    def folder(name, tree):
        me = len(dirs)
        dirs.append(None)
        kids = []
        for k, v in tree.items():
            if isinstance(v, dict):
                kids.append(("d", folder(k, v)))
            else:
                files.append((text(k), len(v), 0x80 + len(data), len(v)))
                data.extend(v)
                kids.append(("f", len(files) - 1))
        dirs[me] = (text(name), len(children), len(kids))
        children.extend(kids)
        return me

    rows = [(t, folder("exefs", e) if e else NONE, folder("romfs", r) if r else NONE, v) for t, v, e, r in packages]
    b = b"TOC\x01" + struct.pack("<IQQQQ", len(rows), len(dirs), len(files), 0, 0)
    b = b.ljust(0x30, b"\0")
    b += b"".join(struct.pack("<QIIII", t, 0, e, r, v).ljust(0x40, b"\0") for t, e, r, v in rows)
    b += b"".join(struct.pack("<IIII", *n, first, count).ljust(0x18, b"\0") for n, first, count in dirs)
    b += b"".join((struct.pack("<IIQQQ", *n, size, at, stored).ljust(0x40, b"\0") + bytes([codec])).ljust(0x50, b"\0") for n, size, at, stored in files)
    b += b"".join(struct.pack("<I", i + (len(dirs) if kind == "f" else 0)) for kind, i in children)
    b = bytearray(b)
    struct.pack_into("<QQ", b, 0x18, len(b), len(pool))
    b += pool
    head = bytearray(0x80)
    head[:4] = b"NUP\x01"
    struct.pack_into("<QQ", head, 8, 0x80 + len(data), len(b))
    struct.pack_into("<Q", head, 0x40, 0x80 + len(data) + len(b))
    with open(path, "wb") as f:
        f.write(head + data + b)


class Unpack(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.nup, self.out = os.path.join(self.tmp.name, "a.nup"), os.path.join(self.tmp.name, "out")

    def tearDown(self):
        self.tmp.cleanup()

    def run_it(self, *more):
        with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()) as err:
            return unpack_nup.main([self.nup, "--out", self.out, *more]), err.getvalue()

    def read(self, *path):
        with open(os.path.join(self.out, *path), "rb") as f:
            return f.read()

    def test_an_update_lies_over_the_game(self):
        make(self.nup, [(1, 0, {"main": b"old"}, {"a": b"one", "d": {"b": b"two"}}), (1, 5, {"main": b"new"}, {"d": {"b": b"TWO"}}), (9, 0, None, {"x": b"add-on"})])
        for _ in range(2):      # again over what is there
            self.assertEqual(self.run_it()[0], 0)
            self.assertEqual((self.read("exefs", "main"), self.read("romfs", "a"), self.read("romfs", "d", "b")), (b"new", b"one", b"TWO"))
            self.assertEqual(self.read("dlc", "%016x" % 9, "romfs", "x"), b"add-on")

    def test_a_game_whose_data_is_an_addon(self):
        make(self.nup, [(1, 0, {"main": b"m"}, None), (8, 0, None, {"small": b"s"}), (9, 0, None, {"big": b"b" * 99})])
        self.assertEqual(self.run_it()[0], 0)
        romfs = os.path.join(self.out, "romfs")
        self.assertTrue(os.path.isjunction(romfs) if os.name == "nt" else os.path.islink(romfs))
        self.assertEqual(self.read("romfs", "big"), b"b" * 99)
        self.assertEqual(self.read("dlc", "%016x" % 8, "romfs", "small"), b"s")

    def test_only_the_program(self):
        make(self.nup, [(1, 0, {"main": b"m"}, {"a": b"a"})])
        self.assertEqual(self.run_it("--only", "exefs")[0], 0)
        self.assertEqual(os.listdir(self.out), ["exefs"])

    def test_a_name_cannot_leave_the_folder(self):
        for name in ("..", "../x", "a\\b", "C:x"):
            make(self.nup, [(1, 0, {"main": b"m"}, None)], rename={"main": name})
            rc, err = self.run_it()
            self.assertEqual(rc, 1)
            self.assertIn("not allowed", err)
            self.assertFalse(os.path.exists(os.path.join(self.tmp.name, "x")))

    def test_damaged_packages(self):
        make(self.nup, [(1, 0, {"main": b"m" * 50}, None)])
        with open(self.nup, "rb") as f:
            good = f.read()
        for bad in (good[:-1], b"", b"NUP\x02" + good[4:], good[:0x10] + b"\xff" * 8 + good[0x18:]):
            with open(self.nup, "wb") as f:
                f.write(bad)
            self.assertEqual(self.run_it()[0], 1)
        make(self.nup, [(1, 0, {"main": b"m"}, None)], codec=7)
        self.assertIn("does not know", self.run_it()[1])


if __name__ == "__main__":
    unittest.main()
