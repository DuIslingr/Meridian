"""How program files are compressed: LZ4 (the built-in decoder against the lz4 package) and ZBIC. python recomp/tests/test_nso_lz4.py [an NSO file ...]"""
import hashlib
import os
import random
import struct
import sys
import unittest
from unittest import mock

import lz4.block

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
from nxrecomp import nso, zbic  # noqa: E402

FILES = []


DATA = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'runtime', 'tests', 'data')


def sample():
    """What runtime/tests/data/sample.lz4 (packed by the lz4 package) and sample.zbic (by kinnay's zbic) hold; the same in test_unpack.cpp."""
    words = [b'mov', b'add x0', b'ldr', b', [sp]', b'\0\0\0', b'\x1f\x20\x03\xd5', b'ret\n', b'b.eq ']
    out, x = bytearray(), 1
    while len(out) < 200000:
        x = (x * 1103515245 + 12345) & 0x7fffffff
        r = x >> 16
        out += words[r & 7] if r & 0x18 else bytes([r >> 5 & 0xff & (r >> 9 | 0x81)])
    return bytes(out[:200000])


def packed(name):
    with open(os.path.join(DATA, name), 'rb') as f:
        return f.read()


def own(src, size):
    with mock.patch.dict(sys.modules, {"lz4": None, "lz4.block": None}):
        return nso.lz4_block(src, size)


def read_zstd_table(d):
    """RFC 8878, 4.1.1, read by its text."""
    bits, at = int.from_bytes(d, 'little'), 4
    log = (bits & 15) + 5
    left, counts = (1 << log) + 1, []
    while left > 1:
        width = left.bit_length()
        few = (1 << width) - 1 - left             # so many values take a bit less
        v = bits >> at & (1 << width) - 1
        low = v & (1 << width - 1) - 1
        if low < few:
            v, at = low, at + width - 1
        else:
            v, at = v - few if v >= 1 << width - 1 else v, at + width
        counts.append(v - 1)
        left -= abs(v - 1)
        while v == 1:
            more = bits >> at & 3
            at += 2
            counts += [0] * more
            if more < 3:
                break
    return counts, log, (at + 7) // 8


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

    def test_frames(self):
        d, want = packed('sample.lz4'), sample()
        self.assertEqual(nso.lz4_frame(d + b'more', len(want)), want)
        with mock.patch.dict(sys.modules, {"lz4": None, "lz4.block": None}):
            self.assertEqual(nso.lz4_frame(d, len(want)), want)
            for bad, size in ((bytes.fromhex('04224d1860408201000000f000000000'), 15), (d, len(want) - 1), (d, len(want) + 1), (d[:-9], len(want)), (d[:3], len(want)), (b'x' + d[1:], len(want))):
                with self.assertRaises(ValueError):
                    nso.lz4_frame(bad, size)

    def test_zbic(self):
        d, want = packed('sample.zbic'), sample()
        try:
            self.assertEqual(zbic.decompress(d, len(want)), want)
        except ValueError as e:
            if 'pip install' not in str(e):
                raise
            self.skipTest(str(e))
        self.assertEqual(zbic.decompress(d + d, 2 * len(want)), want + want)
        with self.assertRaises(ValueError):
            zbic.decompress(d, len(want) + 1)
        with self.assertRaises(ValueError):
            zbic.decompress(d + d, len(want))
        for n in (0, 3, 4, 7, 9, 200, len(d) - 5, len(d) - 1):
            with self.assertRaises(ValueError):
                zbic.to_zstd(d[:n] or b'x')

    def test_every_table_comes_out_as_zstd_writes_it(self):
        # the predefined tables of RFC 8878, 3.1.1.3.2.2, and one with runs of zeros
        for counts, log in (([4, 3, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 3, 2, 1, 1, 1, 1, 1, -1, -1, -1, -1], 6),
                                  ([30, 0, 0, 0, 0, 1, 1], 5)):
            got = zbic.write_table(counts, log)
            self.assertEqual(read_zstd_table(got), (counts, log, len(got)))

    def test_damaged_part_is_named(self):
        part = [bytes(16), b'abcd' * 4, bytes(range(16))]
        d = bytearray(0x100)
        d[:4] = b'NSO0'
        for i, p in enumerate(part):
            struct.pack_into('<III', d, 0x10 + 16 * i, len(d), 0x1000 * i, len(p))
            struct.pack_into('<I', d, 0x60 + 4 * i, len(p))
            d[0xA0 + 32 * i:0xC0 + 32 * i] = hashlib.sha256(p).digest()
            d += p
        d[-1] ^= 1
        self.assertTrue(all(s['sha_ok'] for s in nso.nso_info(bytes(d))['segments']))     # the header does not ask for the check
        struct.pack_into('<I', d, 12, 0x38)
        self.assertEqual([s['sha_ok'] for s in nso.nso_info(bytes(d))['segments']], [True, True, False])

    def test_game_files(self):
        for f in FILES:
            with open(f, "rb") as fh, mock.patch.dict(sys.modules, {"lz4": None, "lz4.block": None}):
                info = nso.nso_info(fh.read())
            self.assertTrue(all(s["sha_ok"] for s in info["segments"]), f)


if __name__ == "__main__":
    FILES += sys.argv[1:]
    del sys.argv[1:]
    unittest.main()
