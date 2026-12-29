# SPDX-License-Identifier: GPL-3.0-or-later
"""Modules other than the usual ones: python recomp/tests/test_module_reader.py
32-bit programs, and exception tables in every form .eh_frame_hdr may have."""
import os
import struct
import sys
import types
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
from nxrecomp import eh  # noqa: E402
from nxrecomp.image import Image  # noqa: E402
from nxrecomp.program import SITE_KINDS, dead_sites  # noqa: E402

FRAME = 0x100
STARTS = (0x10, 0x20, 0x34)


def frame():
    """.eh_frame at FRAME: a CIE (version 1, "zR", pcrel sdata4) and an FDE per function; and the offsets of the FDEs."""
    cie = struct.pack('<IB3sBbBBB', 0, 1, b'zR\0', 4, -8 & 0x7f, 30, 1, 0x1b) + b'\0' * 3
    out, at = struct.pack('<I', len(cie)) + cie, []
    for start in STARTS:
        at.append(FRAME + len(out))
        o = at[-1]
        out += struct.pack('<IIiIB3x', 16, o + 4 - FRAME, start - (o + 8), 0x10, 0)
    return out + bytes(4), at


def uleb(v):
    out = b''
    while True:
        out += bytes([v & 0x7f | (0x80 if v > 0x7f else 0)])
        v >>= 7
        if not v:
            return out


def module(header):
    img = Image('m', 0x7100000000, b'', (0, 0x100))
    body, at = frame()
    hdr = FRAME + len(body)
    img.mem = bytes(FRAME) + body + (header(hdr, at) if header else b'')
    img.eh_hdr = hdr if header else FRAME
    return img


class Tables(unittest.TestCase):
    def starts(self, header):
        return tuple(f.start for f in eh.all_fdes(module(header))[0])

    def test_the_usual_table(self):
        def header(h, at):
            rows = b''.join(struct.pack('<ii', s - h, a - h) for s, a in zip(STARTS, at))
            return struct.pack('<4BiI', 1, 0x1b, 0x03, 0x3b, FRAME - (h + 4), len(STARTS)) + rows
        self.assertEqual(self.starts(header), STARTS)

    def test_other_encodings(self):
        def header(h, at):                               # absolute 8-byte pointers, uleb128 numbers
            rows = b''.join(struct.pack('<QQ', s, a) for s, a in zip(STARTS, at))
            return struct.pack('<4B', 1, 0x04, 0x01, 0x04) + struct.pack('<Q', FRAME) + uleb(len(STARTS)) + rows
        self.assertEqual(self.starts(header), STARTS)

    def test_no_table(self):
        self.assertEqual(self.starts(lambda h, at: struct.pack('<4Bi', 1, 0x1b, 0xff, 0xff, FRAME - (h + 4))), STARTS)

    def test_the_header_is_the_frame_itself(self):
        self.assertEqual(self.starts(None), STARTS)


def nso(dynamic):
    """An uncompressed NSO whose only segment holds MOD0 and a .dynamic."""
    text = struct.pack('<II4siiiiii', 0, 8, b'MOD0', 28, 0, 0, 0, 0, 0) + dynamic
    text += bytes(-len(text) % 16)
    head = bytearray(0x100)
    struct.pack_into('<4sIII', head, 0, b'NSO0', 0, 0, 0)
    n = len(text)
    for i, (off, addr, size) in enumerate(((0x100, 0, n), (0x100 + n, n, 0), (0x100 + n, n, 0))):
        struct.pack_into('<III', head, 0x10 + 16 * i, off, addr, size)
        struct.pack_into('<I', head, 0x60 + 4 * i, size)
    return bytes(head) + text


class Program32(unittest.TestCase):
    def test_a_32_bit_program_is_refused_by_name(self):
        entries = [(5, 0x40), (6, 0x40), (10, 1), (11, 16), (0, 0)]
        with self.assertRaisesRegex(ValueError, '32-bit'):
            Image.from_nso(nso(b''.join(struct.pack('<II', *e) for e in entries)), 0, 'main')

    def test_a_64_bit_one_is_not(self):
        entries = [(5, 0x40), (6, 0x40), (10, 1), (11, 24), (0, 0)]
        self.assertEqual(Image.from_nso(nso(b''.join(struct.pack('<QQ', *e) for e in entries)), 0, 'main').dt[11], 24)


class DeadSites(unittest.TestCase):
    def test_hooks_that_can_never_run_are_named(self):
        env = types.SimpleNamespace(text_lo=0x1000, text_hi=0x2000, sites={k: set() for k in SITE_KINDS})
        env.sites['entryhook'] = {0x1000, 0x1104, 0x9000}      # a function, inside one, outside the code
        env.sites['inline'] = {0x1108, 0x2000}
        self.assertEqual([(k, a) for k, a, _ in dead_sites(env, [0x1000, 0x1100])], [('entryhook', 0x1104), ('entryhook', 0x9000), ('inline', 0x2000)])


if __name__ == '__main__':
    unittest.main()
