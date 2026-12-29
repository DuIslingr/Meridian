"""The built-in LZ4 block decoder against the lz4 package: python recomp/tests/test_nso_lz4.py [an NSO file ...]"""
import os
import random
import sys
import unittest
from unittest import mock

import lz4.block

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
from nxrecomp import nso  # noqa: E402

FILES = []


def own(src, size):
    with mock.patch.dict(sys.modules, {"lz4": None, "lz4.block": None}):
        return nso.lz4_block(src, size)


class Lz4(unittest.TestCase):
    def test_same_as_the_package(self):
        r = random.Random(1)
        cases = [b"", b"a", b"ab" * 5000, bytes(100000), r.randbytes(70000)]
        for _ in range(300):
            cases.append(b"".join(r.randbytes(r.randint(1, 40)) * r.randint(1, 30) for _ in range(r.randint(1, 40))))
        for d in cases:
            for mode in ("default", "high_compression"):
                self.assertEqual(own(lz4.block.compress(d, mode=mode, store_size=False), len(d)), d)

    def test_damaged_blocks_are_refused(self):
        good = lz4.block.compress(b"hello hello hello hello " * 50, store_size=False)
        for bad, size in ((good, 10), (good, 5000), (good[:-3], 1200), (b"\x14a\x00\x00", 9), (b"\xf0", 40)):
            with self.assertRaises((ValueError, IndexError)):
                own(bad, size)

    def test_game_files(self):
        for f in FILES:
            with open(f, "rb") as fh, mock.patch.dict(sys.modules, {"lz4": None, "lz4.block": None}):
                info = nso.nso_info(fh.read())
            self.assertTrue(all(s["sha_ok"] for s in info["segments"]), f)


if __name__ == "__main__":
    FILES += sys.argv[1:]
    del sys.argv[1:]
    unittest.main()
