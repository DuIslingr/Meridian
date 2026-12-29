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
from nxrecomp.program import Env, lift_function, write_module_files  # noqa: E402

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


if __name__ == '__main__':
    unittest.main()
