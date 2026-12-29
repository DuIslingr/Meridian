# SPDX-License-Identifier: GPL-3.0-or-later
"""Random small functions full of flags, each lifted twice, for flag_programs.cpp: flag_programs.py <out.inc>
Once with the flags in the Ctx, once in a local (nxrecomp/flags.py). A program is a function with branches, a loop and tail branches into a
second function, which turns the flags it is entered with into a number."""
import os
import random
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
from nxrecomp.config import GameConfig  # noqa: E402
from nxrecomp.image import Image  # noqa: E402
from nxrecomp.program import Env, lift_function  # noqa: E402

BASE, RET, COUNT = 0x7100000000, 0xd65f03c0, 400
R = random.Random(20261228)


def reg():
    return R.choice((0, 1, 2, 3, 4, 5, 6, 7, 31))


def flag_writer():
    sf, d = R.getrandbits(1) << 31, R.choice((reg(), 31))
    kind = R.randrange(11)
    if kind < 3:
        return sf | (0x2b000000, 0x6b000000, 0x6b000000)[kind] | reg() << 16 | reg() % 31 << 5 | d
    if kind == 3:
        return sf | R.choice((0x31000000, 0x71000000)) | R.choice((0, 1, 5, 0xfff)) << 10 | reg() % 31 << 5 | d
    if kind == 4:
        return sf | R.choice((0x6a000000, 0x6a200000)) | reg() << 16 | reg() << 5 | d
    if kind == 5:
        return sf | R.choice((0x3a000000, 0x7a000000)) | reg() << 16 | reg() << 5 | d
    if kind == 6:
        return sf | R.choice((0x3a400000, 0x7a400000)) | reg() << 16 | R.randrange(16) << 12 | reg() << 5 | R.randrange(16)
    if kind == 7:
        return sf | R.choice((0x3a400800, 0x7a400800)) | R.randrange(32) << 16 | R.randrange(16) << 12 | reg() << 5 | R.randrange(16)
    if kind == 8:
        return R.choice((0x1e602000, 0x1e202000)) | R.randrange(4) << 16 | R.randrange(4) << 5 | R.choice((0, 0x10))
    if kind == 9:
        return R.choice((0x1e600400, 0x1e200400)) | R.randrange(4) << 16 | R.randrange(16) << 12 | R.randrange(4) << 5 | R.randrange(16)
    return 0xd51b4200 | reg()


def flag_reader():
    sf, kind = R.getrandbits(1) << 31, R.randrange(5)
    if kind < 3:
        return sf | (0x1a800000, 0x1a800400, 0x5a800000)[kind] | reg() << 16 | R.randrange(16) << 12 | reg() << 5 | reg() % 31
    if kind == 3:
        return sf | R.choice((0x1a000000, 0x5a000000)) | reg() << 16 | reg() << 5 | reg() % 31
    return 0xd53b4200 | reg() % 31


def other():
    return 1 << 31 | R.choice((0x0b000000, 0x4a000000, 0x2a000000)) | reg() << 16 | reg() % 31 << 5 | reg() % 31


def program():
    """(words of the first function, words of the second)"""
    n = R.randrange(8, 40)
    out = [R.choice((flag_writer, flag_writer, flag_reader, flag_reader, other))() for _ in range(n)]
    loop = R.randrange(0, n - 4)
    out[n - 1] = 0xf10005ef                                              # subs x15, x15, #1
    out += [0x54000001 | ((loop - n) & 0x7ffff) << 5]                    # b.ne to the start of the loop
    for _ in range(R.randrange(0, 4)):
        out.append(R.choice((flag_writer, flag_reader))())
    ends = [[RET], [0x14000000], [flag_reader(), RET], [flag_writer(), 0x14000000], [flag_writer()]]
    out += R.choice(ends)
    size = len(out)
    for i in range(n - 1):
        if i in (loop, loop - 1):
            continue
        k = R.randrange(12)
        if k < 2:                                                        # b.cond forward
            out[i] = 0x54000000 | (R.randrange(i + 1, n) - i) << 5 | R.randrange(16)
        elif k == 2:                                                     # cbz forward
            out[i] = 0xb4000000 | (R.randrange(i + 1, n) - i) << 5 | reg()
        elif k == 3 and R.randrange(3) == 0:                             # b.cond into the second function
            out[i] = 0x54000000 | (size - i) << 5 | R.randrange(14)
    return [w | (size - i) if w == 0x14000000 else w for i, w in enumerate(out)]


# cmp x0, x1; b.eq into the second function as the last instruction: it goes on there either way
FIXED = [[0xeb01001f, 0x54000020], [0xeb01001f, 0x5400002b], [0xba020020, 0x54000040, 0xab01001f, 0x54000023]]
SECOND = [0xd53b4208, 0x1a9f17e9, 0x1a9fa7ea, RET]                       # mrs x8, nzcv; cset w9, eq; cset w10, lt; ret


def lifted(words, local, name, split):
    mem = struct.pack('<%dI' % len(words), *words)
    cfg = GameConfig()
    cfg.local_flags = local
    env = Env(Image('main', BASE, mem, (0, len(mem))), cfg)
    second = (len(words) - len(SECOND)) * 4
    env.compute_starts((0, second))
    if split:                                                            # unwind tables would end the first function here
        env.starts, env.ends = [BASE, BASE + second], {BASE: BASE + second, BASE + second: BASE + len(mem)}
    todo, done, text = [BASE, BASE + second], {}, []
    while todo:
        a = todo.pop()
        if a in done:
            continue
        done[a] = lift_function(env, a)[0]
        text.append(done[a])
        todo += [w for w in env.wanted if w not in done]
    decl = ''.join('void f_%x(Ctx *__restrict c);\n' % a for a in sorted(done))
    return 'namespace %s {\n%s%s\n}\n' % (name, decl, '\n'.join(text)), sum('NxFlags F;' in t for t in done.values()), len(done)


def main():
    out, local, total = [], 0, 0
    programs = [program() for _ in range(COUNT)] + FIXED
    for i, first in enumerate(programs):
        words = first + SECOND
        out.append(lifted(words, False, 'ctx%d' % i, i >= COUNT)[0])
        text, a, b = lifted(words, True, 'loc%d' % i, i >= COUNT)
        out.append(text)
        local, total = local + a, total + b
    if local < total * 0.95:
        sys.exit('only %d of %d functions keep their flags in a local' % (local, total))
    out.append('static const struct { void (*ctx)(Ctx *), (*local)(Ctx *); } kPrograms[] = {')
    out += ['    {ctx%d::f_%x, loc%d::f_%x},' % (i, BASE, i, BASE) for i in range(len(programs))]
    out.append('};\n')
    with open(sys.argv[1], 'w') as f:
        f.write('\n'.join(out))


main()
