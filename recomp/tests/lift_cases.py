# SPDX-License-Identifier: GPL-3.0-or-later
"""Lifts every instruction word of a64_ported_cases.h on its own, for a64_cases.cpp: lift_cases.py <the table> <out.inc>
With a .cpp in place of the table: the words that begin the rows of its own table (a78_cases.cpp).

A step is a function that runs one word and leaves the address of the next one in g_next."""
import os
import re
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
from nxrecomp.lift import Lifter, Unimpl  # noqa: E402

CODE = 0x10000


class Env:
    wanted = {}
    jt = {}

    def call(self, target):
        return 'g_next = 0x%xULL;' % target


def step(fn, name, word, pc, notes):
    if word & 0xfffffc1f == 0xd65f0000:                  # ret xN ends a lifted function: here it goes on at the address
        body = 'g_next = c->x[%d];' % (word >> 5 & 31)
    else:
        try:
            body = fn.lift(word, pc)
        except Unimpl as e:
            notes.append('%08x %s' % (word, e))
            body = 'guest_unimpl(0x%x, 0x%08x, "");' % (pc, word)
    labels = ''.join(' L_%s: g_next = 0x%sULL; return;' % (t, t) for t in sorted(set(re.findall(r'goto L_([0-9a-f]+);', body))))
    return 'static void %s(Ctx *c) { g_next = 0x%xULL; %s return;%s }\n' % (name, pc + 4, body, labels)


def main():
    text = open(sys.argv[1]).read()
    if sys.argv[1].endswith('.cpp'):
        fn, notes = Lifter(CODE - 0x8000, CODE + 0x100000, Env()), []
        words = [int(w, 16) for w in re.findall(r'^    \{(0x[0-9a-f]{8}),', text, re.M)]
        with open(sys.argv[2], 'w') as f:
            f.writelines(step(fn, 'word_%d' % i, w, CODE, notes) for i, w in enumerate(words))
            f.write('static const Step g_steps[] = {%s};\n' % ', '.join('word_%d' % i for i in range(len(words))))
        for n in notes:
            print('not translated: ' + n)
        return 1 if notes else 0
    script, rest = text.split('static const SnxA64pMinMaxWord snx_a64p_minmax_words[]')
    script = script[script.index('snx_a64p_script[] = {'):]
    minmax, fixed = rest.split('static const SnxA64pFixed snx_a64p_fixed[]')
    fn = Lifter(CODE - 0x8000, CODE + 0x100000, Env())
    out, notes, table = [], [], []
    k = 0
    for m in re.finditer(r'^    SNX_A64P_(CASE\(|W\((0x[0-9A-Fa-f]+))', script, re.M):
        if not m[2]:
            k = 0
            continue
        out.append(step(fn, 'script_%d' % len(table), int(m[2], 16), CODE + 4 * k, notes))
        table.append('script_%d' % len(table))
        k += 1
    out.append('static const Step g_script_steps[] = {%s};\n' % ', '.join(table))
    words = [int(w, 16) for w in re.findall(r'^    \{(0x[0-9A-Fa-f]+)u,', minmax, re.M)]
    out += [step(fn, 'minmax_%d' % i, w, CODE, notes) for i, w in enumerate(words)]
    out.append('static const Step g_minmax_steps[] = {%s};\n' % ', '.join('minmax_%d' % i for i in range(len(words))))
    rows = re.findall(r'^    \{0x[0-9A-Fa-f]+(?:ull)?, (\d+), (\d+), (\d+),', fixed, re.M)
    rounding = [0x00000, 0x80000, 0x100000, 0x180000, 0x40000]          # to nearest, up, down, to zero, away from ties
    for i, (fp, width, rm) in enumerate(rows):
        w = 0x1E200000 | (0x80000000 if width == '64' else 0) | (0x400000 if fp == '64' else 0) | rounding[int(rm)]
        out.append(step(fn, 'fixed_%d' % i, w, CODE, notes))
    out.append('static const Step g_fixed_steps[] = {%s};\n' % ', '.join('fixed_%d' % i for i in range(len(rows))))
    with open(sys.argv[2], 'w') as f:
        f.writelines(out)
    for n in notes:
        print('not translated: ' + n)
    return 1 if notes else 0


sys.exit(main())
