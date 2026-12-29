# SPDX-License-Identifier: GPL-3.0-or-later
"""Loops that wait for another thread, lifted, for wait_programs.cpp: wait_programs.py <out.inc>
Each waits until the word at x1 is 1. And loops that walk over memory, whose loads must stay plain."""
import os
import re
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
from nxrecomp.image import Image  # noqa: E402
from nxrecomp.program import Env, lift_function  # noqa: E402

BASE, RET, NOP = 0x7100000000, 0xd65f03c0, 0xd503201f
WAITS = {
    'cbz': [0xb9400020, 0x34ffffe0, RET],                                       # ldr w0,[x1]; cbz w0,.-4
    'cmp': [0xb9400020, 0x7100041f, 0x54ffffc1, RET],                           # ldr w0,[x1]; cmp w0,#1; b.ne
    'byte_bit': [0x39400020, 0x3607ffe0, RET],                                  # ldrb w0,[x1]; tbz w0,#0
    'through_a_pointer': [0xf9400043, 0xb9400060, 0x34ffffc0, RET],             # ldr x3,[x2]; ldr w0,[x3]; cbz w0
    'counting': [0x91000484, 0xb9400020, 0x34ffffc0, RET],                      # add x4,x4,#1; ldr w0,[x1]; cbz w0
    'leaves_in_the_middle': [0xb9400020, 0x35000060, NOP, 0x17fffffd, RET],     # ldr w0,[x1]; cbnz w0,.+12; nop; b .-12
    'address_rebuilt': [0xaa0103e5, 0xb94000a0, 0x34ffffc0, 0xd2800005, RET],   # mov x5,x1; ldr w0,[x5]; cbz w0; mov x5,#0
    'two_in_a_pair': [0x29400c20, 0x34ffffe0, RET],                             # ldp w0,w3,[x1]; cbz w0
    'as_a_float': [0xbd400020, 0x1e260000, 0x34ffffc0, RET],                    # ldr s0,[x1]; fmov w0,s0; cbz w0
    'unprivileged': [0xb8400820, 0x34ffffe0, RET],                              # ldtr w0,[x1]; cbz w0
    'write_back_by_0': [0xb8400420, 0x34ffffe0, RET],                           # ldr w0,[x1],#0; cbz w0
    # for each of two entries of the list at x2: x3 = its pointer; wait until the word there is not 0
    'inside_a_walk': [0xd2800046, 0xf8408443, 0xb9400060, 0x34ffffe0, 0xd10004c6, 0xb5ffff86, RET],
}
WALKS = {
    'post_index': [0xb8404420, 0x35ffffe0, RET],                                # ldr w0,[x1],#4; cbnz w0
    # mov x5,x1; { ldr w0,[x5],#4; cbnz w0 }; sub x4,x4,#1; cbnz x4,<the mov>
    'walked_again_and_again': [0xaa0103e5, 0xb84044a0, 0x35ffffe0, 0xd1000484, 0xb5ffff84, RET],
    'list': [0xf9400021, 0xb5ffffe1, RET],                                      # ldr x1,[x1]; cbnz x1
    # ldr q0,[x1]; str q0,[x2],#16; subs x4,x4,#1; b.ne: a loop that works, with a constant
    'a_constant': [0x3dc00020, 0x3c810440, 0xf1000484, 0x54ffffa1, RET],
    'indexed': [0xb8647820, 0x91000484, 0x35ffffc0, RET],                       # ldr w0,[x1,x4,lsl #2]; add x4,x4,#1; cbnz w0
}


def lifted(words):
    mem = struct.pack('<%dI' % len(words), *words)
    env = Env(Image('main', BASE, mem, (0, len(mem))))
    env.starts, env.ends = [BASE], {BASE: BASE + len(mem)}            # one function, whatever the search makes of so few instructions
    return lift_function(env, BASE)[0]


def main():
    out = []
    for name, words in WAITS.items():
        out.append('namespace %s {\n%s\n}' % (name, lifted(words)))
    for name, words in WALKS.items():
        if re.search(r'rdv\d|nx_pollv|ld_poll', lifted(words)):
            sys.exit(name + ': its loads are not waits')
    out.append('static const struct { const char *name; void (*run)(Ctx *); } kWaits[] = {')
    out += ['    {"%s", %s::f_%x},' % (n, n, BASE) for n in WAITS]
    out.append('};\n')
    with open(sys.argv[1], 'w') as f:
        f.write('\n'.join(out))


main()
