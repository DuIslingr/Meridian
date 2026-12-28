# SPDX-License-Identifier: GPL-3.0-or-later
"""Branches that are calls or returns only by what x30 holds: python recomp/tests/test_control_flow.py
The code cave cases after MorpheusCode117/xc3-ns2-recomp a741325 (GPL-3.0-or-later)."""
import os
import struct
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
from nxrecomp import funcs  # noqa: E402
from nxrecomp.image import Image  # noqa: E402
from nxrecomp.program import Env, lift_function  # noqa: E402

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


if __name__ == '__main__':
    unittest.main()
