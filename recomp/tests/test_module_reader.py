# SPDX-License-Identifier: GPL-3.0-or-later
"""Modules other than the usual ones: python recomp/tests/test_module_reader.py
32-bit programs, exception tables in every form .eh_frame_hdr may have, and what a game config adds."""
import os
import struct
import sys
import tempfile
import types
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
from nxrecomp import eh, ehtables  # noqa: E402
from nxrecomp import funcs, nro  # noqa: E402
from nxrecomp.nso import nso_to_elf  # noqa: E402
from nxrecomp.image import Image  # noqa: E402
from nxrecomp.program import SITE_KINDS, dead_sites, make_env  # noqa: E402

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


def one_function(aug, enc, fde_aug, cfa=b''):
    """An image with one CIE (augmentation `aug`, its data `enc`) and one FDE for [0x10, 0x20)."""
    cie = struct.pack('<IB', 0, 1) + aug + b'\0' + bytes([4, -8 & 0x7f, 30, len(enc)]) + enc
    cie += bytes(-len(cie) % 4)
    body = struct.pack('<I', len(cie)) + cie
    o = FRAME + len(body)
    fde = struct.pack('<Iii', o + 4 - FRAME, 0x10 - (o + 8), 0x10) + bytes([len(fde_aug)]) + fde_aug + cfa
    fde += bytes(-len(fde) % 4)
    img = Image('m', 0x7100000000, bytes(FRAME) + body + struct.pack('<I', len(fde)) + fde + bytes(4), (0, 0x100))
    img.eh_hdr = FRAME
    return img


class Functions(unittest.TestCase):
    def test_no_exception_table_in_a_relative_encoding(self):
        self.assertEqual(eh.all_fdes(one_function(b'zLR', b'\x1b\x1b', bytes(4)))[0][0].lsda, 0)
        fde = eh.all_fdes(one_function(b'zLR', b'\x1b\x1b', struct.pack('<i', 0x20)))[0][0]
        self.assertGreater(fde.lsda, FRAME)

    def test_unwind_rules_no_row_can_hold(self):
        # x30 at CFA - 8; one instruction on: the CFA is an expression; two on: x29 + 16; three on: x30 is in x9
        cfa = bytes([0x9e, 1, 0x41, 0x0f, 1, 0x30, 0x41, 0x0c, 29, 16, 0x41, 0x09, 30, 9])
        img, m = one_function(b'zR', b'\x1b', b'', cfa), []
        ehtables.emit(types.SimpleNamespace(img=img, base=img.base), m)
        rows = m[m.index('static const NxCfiRow eh_rows[] = {') + 1:]
        self.assertEqual([r.split(', ')[:3] for r in rows[:rows.index('};')]],
                         [['  { 0x%xULL' % (img.base + pc), reg, n] for pc, reg, n in ((0x10, '31', '1'), (0x14, '255', '0'), (0x18, '29', '1'), (0x1c, '255', '0'))])

    def types(self, enc, entry, static=False):
        """The type a catch clause names, by both readers: a table with one entry of encoding `enc`."""
        img = Image('m', 0x7100000000, b'', (0, 0x100))
        body = bytes([0xff, enc, 8 + len(entry), 1, 4, 0, 4, 8, 1, 1, 0]) + entry        # call site [0, 4) -> pad 8, action 1: filter 1
        img.mem, img.abs_is_addr = bytes(0x80) + body + bytes(16), static
        fde, rd = eh.Fde(0x10, 0x20, 0, 0x80, (0, 0), 0), eh.Reader(img)
        return eh.parse_lsda(rd, img, fde)[2], [a - img.base for a, _ in eh.parse_lsda_ex(rd, img, fde)[2]]

    def test_types_of_two_bytes(self):
        at = 0x80 + 11
        self.assertEqual(self.types(0x1a, struct.pack('<h', 0x40 - at)), ([0x40], [0x40]))
        self.assertEqual(self.types(0x12, struct.pack('<H', 0x9000)), ([0x9000 + at], [0x9000 + at]))

    def test_absolute_types_of_a_static_program(self):
        self.assertEqual(self.types(0x04, struct.pack('<Q', 0x7100000040), True), ([0x40], [0x40]))
        self.assertEqual(self.types(0x04, struct.pack('<Q', 0x40)), ([0x40], [0x40]))


def nso(dynamic, bss=(0, 0)):
    """An uncompressed NSO whose only segment holds MOD0 and a .dynamic."""
    text = struct.pack('<II4siiiiii', 0, 8, b'MOD0', 28, *bss, 0, 0, 0) + dynamic
    return segments(text + bytes(-len(text) % 16), b'', b'')


def segments(*parts):
    head = bytearray(0x100)
    struct.pack_into('<4sIII', head, 0, b'NSO0', 0, 0, 0)
    addr = 0
    for i, part in enumerate(parts):
        struct.pack_into('<III', head, 0x10 + 16 * i, 0x100 + addr, addr, len(part))
        struct.pack_into('<I', head, 0x60 + 4 * i, len(part))
        addr += len(part)
    return bytes(head) + b''.join(parts)


class Program32(unittest.TestCase):
    def test_a_32_bit_program_is_refused_by_name(self):
        entries = [(5, 0x40), (6, 0x40), (10, 1), (11, 16), (0, 0)]
        with self.assertRaisesRegex(ValueError, '32-bit'):
            Image.from_nso(nso(b''.join(struct.pack('<II', *e) for e in entries)), 0, 'main')

    def test_a_64_bit_one_is_not(self):
        entries = [(5, 0x40), (6, 0x40), (10, 1), (11, 24), (0, 0)]
        self.assertEqual(Image.from_nso(nso(b''.join(struct.pack('<QQ', *e) for e in entries)), 0, 'main').dt[11], 24)


class Reader(unittest.TestCase):
    DYNAMIC = b''.join(struct.pack('<QQ', *e) for e in [(5, 0x90), (6, 0x90), (10, 1), (0, 0)])

    def test_bss_lies_where_mod0_says(self):
        data = nso(self.DYNAMIC, (0xff8, 0x11f8))                   # from MOD0, which is at 8
        self.assertEqual(Image.from_nso(data, 0x7100000000, 'main').bss, (0x1000, 0x200))
        text = struct.pack('<II4siiiiii', 0, 8, b'MOD0', 0x38, 0xff8, 0x11f8, 0, 0, 0) + bytes(12)       # and with three segments
        dynamic = b''.join(struct.pack('<QQ', *e) for e in [(5, 0x30), (6, 0x30), (10, 1), (0, 0)])
        self.assertEqual(nso_to_elf(segments(text, bytes(16), dynamic))[1]['bss'], [0x1000, 0x200])

    def test_patches_a_game_config_names(self):
        with tempfile.TemporaryDirectory() as d:
            files = {n: os.path.join(d, n) for n in ('main', 'config.py', 'config.txt', 'given.txt')}
            with open(files['main'], 'wb') as f:
                f.write(nso(self.DYNAMIC))
            for name, text in (('config.txt', '7100000000 00000000 d503201f'), ('given.txt', '7100000000 00000000 d65f03c0'),
                               ('config.py', 'from nxrecomp.config import GameConfig\nclass Config(GameConfig):\n    patches = %r\n' % files['config.txt'])):
                with open(files[name], 'w') as f:
                    f.write(text)
            spec = dict(kind='nso', path=files['main'], base=0x7100000000, name='main', game=files['config.py'], ends={}, jt={}, pads=[], catchers=[])
            self.assertEqual(make_env(spec).word(0x7100000000), 0xd503201f)
            self.assertEqual(make_env(dict(spec, patches=files['given.txt'])).word(0x7100000000), 0xd65f03c0)     # the command line's come first


def nro_file(ident=1, code=0xd65f03c0, bss=0x1800):
    """An NRO whose MOD0 lies behind its code, as some linkers put it. Its code: a function at 0x80 that calls one at 0x90."""
    d = bytearray(0x3000)
    struct.pack_into('<II', d, 0, 0, 0x1000)
    struct.pack_into('<4sIII', d, 0x10, b'NRO0', 0, len(d), 0)
    struct.pack_into('<6I', d, 0x20, 0, 0x1000, 0x1000, 0x1000, 0x2000, 0x1000)
    struct.pack_into('<I', d, 0x38, bss)
    d[0x40:0x60] = bytes([ident]) * 32
    struct.pack_into('<5I', d, 0x80, 0x94000004, code, 0xd65f03c0, 0xd503201f, 0xd65f03c0)
    struct.pack_into('<4s6i', d, 0x1000, b'MOD0', 0x1000, 0x2000, 0x2000 + bss, 0x40, 0x40, 0)
    hdr = 0x1040
    struct.pack_into('<4BiI', d, hdr, 1, 0x1b, 0x03, 0x3b, 0x20, 0)
    struct.pack_into('<QQQQQQQQ', d, 0x2000, 5, 0x1100, 6, 0x1100, 10, 1, 0, 0)
    return bytes(d)


class LoadedModules(unittest.TestCase):
    def test_reading_one(self):
        d = nro_file()
        img = Image.from_nro(d + b'ASET and an icon', 0x7300000000, 'nro_a')
        self.assertEqual((img.text, img.bss, img.mem), ((0, 0x1000), (0x3000, 0x1800), d))
        self.assertEqual((img.meta['build_id'], img.meta['image_size']), ('01' * 32, 0x5000))
        self.assertEqual(img.meta['code_crc'], Image.from_nro(d[:-1] + b'x', 0, 'a').meta['code_crc'])          # data does not count
        self.assertNotEqual(img.meta['code_crc'], Image.from_nro(nro_file(code=0xd503201f), 0, 'a').meta['code_crc'])

    def test_functions_before_a_mod0_behind_the_code_are_found(self):
        self.assertIn(0x90, [r['start'] for r in funcs.analyse(Image.from_nro(nro_file(), 0x7300000000, 'nro_a'))[0]])

    def test_the_header_of_a_newer_program_module_is_not_code(self):
        text = bytearray(struct.pack('<8I', 1, 0x1000, 0x1034, 0, 0, 0, 0, 0)) + struct.pack('<5I', 0x94000002, 0xd65f03c0, 0xd65f03c0, 0, 0)
        ro = bytearray(0x100)
        struct.pack_into('<4s6i', ro, 0, b'MOD0', 0x1000, 0x1100, 0x1100, 0x40, 0x40, 0)
        struct.pack_into('<4BiI', ro, 0x40, 1, 0x1b, 0x03, 0x3b, 0x20, 0)
        data = bytearray(0x100)
        struct.pack_into('<QQQQQQQQQQ', data, 0, 5, 0x1080, 6, 0x1080, 7, 0x2080, 8, 48, 0, 0)
        struct.pack_into('<QQqQQq', data, 0x80, 0x20c0, 0x403, 8, 0x20c8, 0x403, 0x28)       # pointers: into the header, to the second function
        img = Image.from_nso(segments(bytes(text).ljust(0x1000, b'\0'), bytes(ro).ljust(0x1000, b'\0'), bytes(data)), 0x7100000000, 'main')
        starts = [r['start'] for r in funcs.analyse(img)[0]]
        self.assertNotIn(8, starts)
        self.assertIn(0x28, starts)
        self.assertNotIn(0, starts)

    def test_code_nothing_refers_to_is_found_with_mod0_behind_the_code(self):
        # 0x20: a stub nobody calls, in front of 0x28, the target of a branch
        text = bytearray(struct.pack('<8I', 1, 0x1000, 0x1034, 0, 0, 0, 0, 0)) + struct.pack('<4I', 0xd2800020, 0xd65f03c0, 0x94000000, 0xd65f03c0)
        ro = bytearray(0x100)
        struct.pack_into('<4s6i', ro, 0, b'MOD0', 0x1000, 0x1100, 0x1100, 0x40, 0x40, 0)
        struct.pack_into('<4BiI', ro, 0x40, 1, 0x1b, 0x03, 0x3b, 0x20, 0)
        data = bytearray(0x100)
        struct.pack_into('<6Q', data, 0, 5, 0x1080, 6, 0x1080, 0, 0)
        img = Image.from_nso(segments(bytes(text).ljust(0x1000, b'\0'), bytes(ro).ljust(0x1000, b'\0'), bytes(data)), 0x7100000000, 'main')
        rows = {r['start']: r['src'] for r in funcs.analyse(img)[0]}
        self.assertEqual(rows.get(0x20), 'G')
        self.assertNotIn(0, rows)

    def test_functions_only_the_loader_calls_start_functions(self):
        # 0x30: a function that is a branch's target, with DT_INIT, DT_FINI and the resolver of an IFUNC directly behind it: no gap to find them in
        text = bytearray(struct.pack('<8I', 0, 8, 0, 0, 0, 0, 0, 0)).ljust(0x30, b'\0') + struct.pack('<8I', *[0xd503201f] * 7, 0xd65f03c0) + struct.pack('<I', 0x97fffff8)
        ro = bytearray(0x100)
        struct.pack_into('<4s6i', ro, 0, b'MOD0', 0x1000, 0x1100, 0x1100, 0x40, 0x40, 0)
        struct.pack_into('<4BiI', ro, 0x40, 1, 0x1b, 0x03, 0x3b, 0x20, 0)
        data = bytearray(0x100)
        tags = 5, 0x1080, 6, 0x1080, 7, 0x2090, 8, 24, 12, 0x38, 13, 0x40, 0, 0
        struct.pack_into('<%dQ' % len(tags), data, 0, *tags)
        struct.pack_into('<QQq', data, 0x90, 0x20c0, 0x408, 0x44)
        text[4:8] = struct.pack('<I', 0x1000)
        img = Image.from_nso(segments(bytes(text).ljust(0x1000, b'\0'), bytes(ro).ljust(0x1000, b'\0'), bytes(data)), 0x7100000000, 'main')
        starts = [r['start'] for r in funcs.analyse(img)[0]]
        for a in (0x30, 0x38, 0x40, 0x44):
            self.assertIn(a, starts)

    def test_damaged_ones_are_refused(self):
        for at, value in ((0x18, 0x4000), (0x18, 0x2000), (0x28, 0x1800), (0x2c, 0x1001), (0x10, 0)):
            d = bytearray(nro_file())
            struct.pack_into('<I', d, at, value)
            with self.assertRaises(ValueError, msg='%x at %x' % (value, at)):
                nro.nro_info(bytes(d))

    def test_every_module_gets_its_own_place(self):
        with tempfile.TemporaryDirectory() as d:
            for name, data in (('b/x.nro', nro_file(1)), ('a/x-1.nro', nro_file(2, bss=0x20000)), ('a/x_1.NRO', nro_file(3)), ('c/copy.nro', nro_file(1)),
                               ('c/other.bin', b'')):
                os.makedirs(os.path.join(d, os.path.dirname(name)), exist_ok=True)
                with open(os.path.join(d, name), 'wb') as f:
                    f.write(data)
            notes = []
            rows = nro.plan([d], 0x7300000000, 5, notes.append)
            self.assertEqual([(n, a, i, os.path.relpath(p, d).replace(os.sep, '/')) for n, a, i, p in rows],
                             [('nro_x_1', 0x7300000000, 5, 'a/x-1.nro'), ('nro_x_1_2', 0x7300040000, 6, 'a/x_1.NRO'), ('nro_x', 0x7300060000, 7, 'b/x.nro')])
            self.assertEqual(notes, ['c/copy.nro is the same module as b/x.nro'])
            with open(os.path.join(d, 'bad.nro'), 'wb') as f:
                f.write(b'NRO0' * 64)
            with self.assertRaisesRegex(ValueError, 'bad.nro'):
                nro.plan([d], 0x7300000000, 5)


class DeadSites(unittest.TestCase):
    def test_hooks_that_can_never_run_are_named(self):
        env = types.SimpleNamespace(text_lo=0x1000, text_hi=0x2000, sites={k: set() for k in SITE_KINDS})
        env.sites['entryhook'] = {0x1000, 0x1104, 0x9000}      # a function, inside one, outside the code
        env.sites['inline'] = {0x1108, 0x2000}
        self.assertEqual([(k, a) for k, a, _ in dead_sites(env, [0x1000, 0x1100])], [('entryhook', 0x1104), ('entryhook', 0x9000), ('inline', 0x2000)])


if __name__ == '__main__':
    unittest.main()
