# SPDX-License-Identifier: GPL-3.0-or-later
"""Branches that are calls or returns only by what x30 holds, and how functions join: python recomp/tests/test_control_flow.py
The code cave cases after MorpheusCode117/xc3-ns2-recomp a741325 (GPL-3.0-or-later)."""
import os
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
from nxrecomp import funcs, jumptables  # noqa: E402
from nxrecomp.image import Image  # noqa: E402
from nxrecomp.program import Env, lift_function, load_missed, write_module_files  # noqa: E402

BASE = 0x7100000000
ADR_X30_8, ADR_X30_12, RET, MOV_X2_3 = 0x1000005e, 0x1000007e, 0xd65f03c0, 0xd2800062
JUMP = '{ f_%x(c); return; }' % (BASE + 0x20)
CALL = 'c->x[30] = 0x%xULL; f_%x(c);' % (BASE + 8, BASE + 0x20)


def image(words):
    mem = struct.pack('<%dI' % len(words), *words)
    return Image('main', BASE, mem, (0, len(mem)))


def cave(first):
    """0x00 first; b 0x20; mov x0, #1; ret; padding; 0x20: mov x1, #2; ret"""
    return image([first, 0x14000007, 0xd2800020, RET, 0, 0, 0, 0, 0xd2800041, RET])


def lifted(img, entry=0, extra=()):
    env = Env(img)
    env.compute_starts(extra)
    return lift_function(env, BASE + entry)[0]


class ControlFlow(unittest.TestCase):
    def test_adr_x30_and_b_are_a_call(self):
        rows = {r['start']: r for r in funcs.analyse(cave(ADR_X30_8))[0]}
        self.assertIn('B', rows[0x20]['src'])
        self.assertNotIn(8, rows)
        self.assertGreaterEqual(rows[0]['end'], 0x10)
        text = lifted(cave(ADR_X30_8))
        self.assertLess(text.index(CALL), text.index('c->x[0] = (uint64_t)(0x1ULL);'))

    def test_a_lone_b_is_a_jump(self):
        for first in (MOV_X2_3, ADR_X30_12):
            self.assertIn(JUMP, lifted(cave(first)))
        self.assertIn(JUMP, lifted(cave(ADR_X30_8), 4, (4,)))       # the adr belongs to the function before

    def test_ret(self):
        self.assertIn('call_indirect(c, c->x[17]); return;', lifted(image([0xd65f0220, 0])))
        for word in (RET, 0xd65f0bff, 0xd65f0fff):                  # ret, retaa, retab
            self.assertNotIn('call_indirect', lifted(image([word, 0])))


NOP, CMP_X0_0 = 0xd503201f, 0xf100001f


class Joints(unittest.TestCase):
    """A function that goes on in the next one, one that only leads to another, and those the port replaces."""

    def env(self, words, *starts):
        env = Env(image(words))
        env.starts = [BASE + s for s in starts]
        env.ends = dict(zip(env.starts, env.starts[1:] + [BASE + 4 * len(words)]))
        return env

    def test_falling_into_the_next_function(self):
        env = self.env([NOP, NOP, RET], 0, 8)
        self.assertIn('  f_%x(c); return;' % (BASE + 8), lift_function(env, BASE)[0])
        self.assertIn(BASE + 8, env.wanted)
        env.overrides[BASE + 8] = 'mine'
        self.assertIn('  h_mine(c); return;', lift_function(env, BASE)[0])

    def test_a_hook_on_the_last_instruction(self):
        env = self.env([NOP, NOP, RET], 0, 8)
        env.sites['inline'].add(BASE + 4)
        self.assertIn('  f_%x(c); return;' % (BASE + 8), lift_function(env, BASE)[0])
        env.sites['inline'].add(BASE + 8)
        self.assertNotIn('fell off', lift_function(env, BASE + 8)[0])

    def test_a_stub_of_a_function_of_the_module(self):
        env = self.env([NOP, RET, NOP, RET], 0, 8)
        env.plt_entry = lambda a: (1, 1, 8) if a == BASE else None
        self.assertEqual(lift_function(env, BASE)[0], 'void f_%x(Ctx *__restrict c) { f_%x(c); }' % (BASE, BASE + 8))
        self.assertIn(BASE + 8, env.wanted)
        env.overrides[BASE + 8] = 'mine'
        self.assertIn('{ h_mine(c); }', lift_function(env, BASE)[0])

    def test_one_row_for_an_address(self):
        env = self.env([RET, RET, RET], 0, 4, 8)
        env.overrides = {BASE + 4: 'mine', BASE + 0x40: 'other'}
        with tempfile.TemporaryDirectory() as d:
            write_module_files(env, d, env.starts, [], [])
            with open(os.path.join(d, 'module_main.cpp')) as f:
                text = f.read()
        rows = text[text.index('fns[] = {'):text.index('};')].split('\n')[1:-1]
        self.assertEqual(rows, ['  { 0x%xULL, %s },' % (BASE + a, n) for a, n in
                                ((0, 'f_%x' % BASE), (4, 'h_mine'), (8, 'f_%x' % (BASE + 8)), (0x40, 'h_other'))])
        self.assertIn(', fns, 4, ', text)

    def test_a_jump_table_as_patched(self):
        # cmp x0, #0; b.hi 0x24; adr x1, 0x28; ldrb w2, [x1, x0]; adr x3, 0x1c; add x3, x3, x2, lsl #2; nop; 0x1c: mov x0, #1; ret; ret; the table
        env = self.env([CMP_X0_0, 0x54000108, 0x10000101, 0x38606822, 0x10000063, 0x8b020863, NOP, 0xd2800020, RET, RET, 0x00000100], 0, 0x28)
        jumptables.resolve(env)
        self.assertEqual(env.jt, {})
        env.patches = {BASE: 0xf100041f, BASE + 0x18: 0xd61f0060}       # cmp x0, #1; br x3
        jumptables.resolve(env)
        self.assertEqual(env.jt, {BASE + 0x18: [BASE + 0x1c, BASE + 0x20]})

    def test_a_call_of_setjmp_as_patched(self):
        env = self.env([NOP, RET, RET], 0, 0xc)
        env.img.symbols, env.img.symtab_is_dynamic = lambda: [('setjmp', 0, 0, 1, BASE + 8)], False
        self.assertEqual(env._setjmp_calls(), [])
        env.patches = {BASE: 0x94000002}                                # bl setjmp
        self.assertEqual(env._setjmp_calls(), [BASE])


class Missed(unittest.TestCase):
    def test_functions_a_run_found_missing(self):
        img = cave(MOV_X2_3)
        img.meta['build_id'] = 'ab' * 20 + '0' * 24
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, 'game_missed.txt')
            self.assertEqual(load_missed(path, img), [])                    # not written yet
            with open(path, 'w') as f:
                f.write('main 0x8 %s\nsdk 0x4 -\nmain 0xc -\nmain 0x8 %s\nmain 0x4 %s\nmain 0x6 -\nmain 0x4000 -\n' % ('AB' * 20, 'ab' * 20, 'cd' * 20))
            said = []
            self.assertEqual(load_missed(path, img, said.append), [8, 0xc])
            self.assertIn('3 lines are for another build', said[0])
            self.assertIn('void f_%x(' % (BASE + 8), lifted(img, 8, load_missed(path, img, said.append)))
            with open(path, 'w') as f:
                f.write('main here\n')
            self.assertRaises(ValueError, load_missed, path, img)


class JumpTables(unittest.TestCase):
    """`br` through a table: the entries' size, sign and scale, and where the table ends."""

    LDRH, LDRB = 0x78605841, 0x38604841                             # ldrh w1, [x2, w0, uxtw #1]; ldrb w1, [x2, w0, uxtw]
    SXTH, SXTB, UXTB, LSL = 0x8b21a861, 0x8b218861, 0x8b210861, 0x8b010861     # add x1, x3, w1, <extend> #2
    BR, ANCHOR = 0x18, 0x1c

    def table(self, load, add, form, entries, bound=None):
        """The jump's targets. The anchor is the instruction behind the br, as GCC and clang have it; eight more follow, then the table."""
        words = [NOP, NOP, 0x10000002 | (0x3c - 8) // 4 << 5, 0x10000003 | (self.ANCHOR - 0xc) // 4 << 5,      # adr x2, table; adr x3, anchor
                 load, add, 0xd61f0020] + [RET] * 8
        if bound is not None:
            words[:2] = 0x7100001f | bound - 1 << 10, 0x54000008 | 6 << 5       # cmp w0, #bound - 1; b.hi anchor
        code = struct.pack('<15I', *words)
        env = Env(Image('main', BASE, code + struct.pack('<%d%s' % (len(entries), form), *entries), (0, len(code))))
        env.starts, env.ends = [BASE], {BASE: BASE + len(code)}
        jumptables.resolve(env)
        return [t - BASE - self.ANCHOR for t in env.jt.get(BASE + self.BR, [])], env

    def test_gcc_signed_entries(self):
        self.assertEqual(self.table(self.LDRH, self.SXTH, 'h', [0, 3, -7, 2], 4)[0], [-0x1c, 0, 8, 12])
        self.assertEqual(self.table(self.LDRB, self.SXTB, 'b', [1, -6], 2)[0], [-0x18, 4])
        self.assertEqual(self.table(self.LDRB, self.UXTB, 'B', [1, 7], 2)[0], [4, 0x1c])

    def test_clang_entries(self):
        self.assertEqual(self.table(self.LDRB, self.LSL, 'B', [0, 5, 5], 3)[0], [0, 0x14])

    def test_an_entry_that_leads_nowhere(self):
        """The table was not understood: every instruction of the function stays a target."""
        got, env = self.table(self.LDRB, self.LSL, 'B', [0, 200, 1], 3)
        self.assertEqual(got, [])
        self.assertIn('goto L_dispatch', lift_function(env, BASE)[0])

    def test_a_computed_goto(self):
        """An interpreter's table of labels, whose address is in a register: ldr x1, [x20, x0, lsl #3]; br x1. The labels are inside the function."""
        words = [0xf8607a81, 0xd61f0020, 0xd2800020, RET, 0xd2800040, RET]
        for labels, inside in (((8, 0x10), True), ((), False), ((0,), False)):
            code = struct.pack('<6I', *words)
            img = Image('main', BASE, code, (0, len(code)))
            img.relocs = lambda: [(0x100 + 8 * k, 0x403, a) for k, a in enumerate(labels)]
            env = Env(img)
            env.starts, env.ends = [BASE], {BASE: BASE + len(code)}
            jumptables.resolve(env)
            self.assertEqual(env.br_open, [BASE + 4] if inside else [])
            self.assertEqual('goto L_dispatch' in lift_function(env, BASE)[0], inside)

    def test_a_long_table_without_a_bound(self):
        """Tables of 502 entries exist whose bound is on another copy of the index."""
        self.assertEqual(self.table(self.LDRB, self.LSL, 'B', [0] * 400 + [3] + [255] * 8)[0], [0, 12])


if __name__ == '__main__':
    unittest.main()
