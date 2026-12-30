# SPDX-License-Identifier: GPL-3.0-or-later
"""The condition flags of a lifted function in a local variable.

The instruction lifter keeps N, Z, C and V in the Ctx: every compare writes all four, and because a call or a return follows sooner or later the
C++ compiler has to compute and store them although hardly anything reads them there. AAPCS64 code neither passes flags to a function nor
reads those a call leaves, so a lifted function can keep them in a local `NxFlags F` (nxrecomp/ctx.h) and write the Ctx only where it goes on
in another function by a branch (function discovery may have split one in two there).

A compare stores its operands in F. A reader that only compares of one kind reach computes its condition from them, so `cmp x1, x2; b.lt`
becomes one signed compare of the host. A reader that several kinds reach uses F.nz, the four flags packed, which those definitions then
write as well. Definitions that are only known packed (ccmp, fccmp, adcs, msr nzcv) always write F.nz.

A function is left as it is when something in it needs the flags in the Ctx: a hook, a landing pad, the dispatch of an unresolved branch, a
read of flags a call may have changed, or a statement this file does not know.

After TotK Recomp's recomp/flags.py (MIT, Copyright (c) 2026 Valiantsin Dzerakh), by way of Monado-Reborn's port of it.
"""
import re

NAMES = re.compile(r'\b(?:nx::)?(adds32|adds64|logic32|logic64|fcmp(?:<\w+>)?|set_nzcv)\(c, ')
COND = re.compile(r'\b(?:nx::)?cond\(c, (\d+)\)')
GET = re.compile(r'\b(?:nx::)?get_nzcv\(c\)')
CARRY = re.compile(r'c->C\b')
LEFT = re.compile(r'c->[NZCV]\b|\b(?:cond|get_nzcv|set_nzcv|adds32|adds64|subs32|subs64|logic32|logic64|fcmp\w*(?:<\w+>)?)\(c\b')
GOTO = re.compile(r'\bgoto L_([0-9a-f]+);')
CALL = re.compile(r'\b(\w+)\(c[,)]')
TAIL = re.compile(r'\b(?:(?:f|h)_\w+\(c\)|call_indirect\(c, [^;]*\)); return;')
# Functions of the lifted code that take the Ctx and leave the flags alone.
PLAIN = re.compile(r'^(?:adds32|adds64|logic32|logic64|fcmp|set_nzcv|get_nzcv|cond|v_\w+|ldx\w+|stl?x\w+|nx_set_fpcr|nx_[sdh]2[sdh]|nx_[gs]et_fpsr|guest_mrs|guest_msr)$')
ENTRY, AFTER_CALL = 'entry', 'call'


class Unknown(Exception):
    pass


def split_args(text, i):
    """The arguments of the call whose '(' is at text[i], and the position after its ')'."""
    depth, out, start = 0, [], i + 1
    for k in range(i, len(text)):
        ch = text[k]
        if ch in '([{':
            depth += 1
        elif ch in ')]}':
            depth -= 1
            if not depth:
                out.append(text[start:k].strip())
                return out, k + 1
        elif ch == ',' and depth == 1:
            out.append(text[start:k].strip())
            start = k + 1
    raise Unknown('unbalanced: ' + text)


def definitions(stmt):
    """[(name, args, start, end)] of the flag writes in a statement."""
    out, pos = [], 0
    while True:
        m = NAMES.search(stmt, pos)
        if not m:
            return out
        args, end = split_args(stmt, stmt.index('(', m.start()))
        out.append((m[1], args[1:], m.start(), end))
        pos = m.end()          # a definition inside another one's arguments is seen too, and refused below


def kind_of(name, args):
    """What the definition stores: sub, add, logic (with the size), fp, or nz (packed only)."""
    if name.startswith('adds'):
        return {'1': 'sub', '0': 'add'}[args[2]] + name[4:] if args[2] in ('0', '1') else 'nz'
    if name.startswith('logic'):
        return name
    return 'fp' if name.startswith('fcmp') and len(args) == 2 else 'nz'


def effect(stmt):
    """(reads the flags, the kind it leaves or None)."""
    reads = any(int(m[1]) < 14 for m in COND.finditer(stmt)) or bool(GET.search(stmt) or CARRY.search(stmt))
    defs = definitions(stmt)
    if not defs:
        return reads, None
    if len(defs) == 1 and not re.search(r'\bif \(', stmt):
        return reads, kind_of(defs[0][0], defs[0][1])
    if len(defs) == 2 and stmt.startswith('if (cond(c, ') and '; else ' in stmt and defs[0][3] <= stmt.index('; else ') < defs[1][2]:
        return reads, 'nz'                                    # ccmp, fccmp: one of the two
    if len(defs) == 2 and stmt.startswith('if (nx::cond(c, ') and '; else ' in stmt and defs[0][3] <= stmt.index('; else ') < defs[1][2]:
        return reads, 'nz'
    raise Unknown('flag writes: ' + stmt)


def packed(name, args):
    """An expression that writes F.nz."""
    if name.startswith('adds'):
        return 'fadc%s(&F, %s, %s, %s)' % (name[4:], *args)
    if name.startswith('logic'):
        return 'flogic%s_nz(&F, %s)' % (name[5:], args[0])
    if name.startswith('fcmp') and len(args) == 2:
        return 'F.nz = nz_fp(%s, %s)' % tuple(args)
    if name == 'set_nzcv':
        return 'F.nz = (%s) & 15' % args[0]
    raise Unknown(name)


def stored(name, args):
    """An expression that writes F's operands; its value is that of the original."""
    if name.startswith('adds'):
        n = name[4:]
        return 'fsub%s(&F, %s, ~(uint%s_t)(%s))' % (n, args[0], n, args[1]) if args[2] == '1' else 'fadd%s(&F, %s, %s)' % (n, args[0], args[1])
    if name.startswith('logic'):
        return 'f%s(&F, %s)' % (name, args[0])
    return 'fcmp_f(&F, %s, %s)' % tuple(args)


def rewrite(pcs, stmts, open_end):
    """The statements of a function with its flags in F, and the declaration of F; None when the function has to stay as it is or uses no
    flags. pcs[i] is the address of stmts[i]. open_end: the last statement goes on in the function after this one."""
    n = len(stmts)
    index = {pc: i for i, pc in enumerate(pcs)}
    effects = [effect(s) for s in stmts]
    if not any(r or k for r, k in effects):
        return None
    succ, calls, exits = [], set(), set()
    for i, s in enumerate(stmts):
        out = []
        for t in GOTO.findall(s):
            if int(t, 16) not in index:
                raise Unknown('branch: ' + s)
            out.append(index[int(t, 16)])
        rest = TAIL.sub('', s)
        if rest != s:
            exits.add(i)
        if 'goto L_dispatch' in s or 'nx_site_' in s or 'nx_hook_' in s:
            raise Unknown('dispatch or hook')
        if any(not PLAIN.match(m[1]) for m in CALL.finditer(rest)):
            calls.add(i)
        elif 'return;' in rest and not s.startswith('return;') and not re.match(r'if \(.*\) return;$', s):
            raise Unknown('return: ' + s)
        if not s.startswith(('return;', 'goto', '{ jt', '{ f_', '{ h_', '{ call_indirect', 'switch (')) and i + 1 < n:
            out.append(i + 1)
        succ.append(out)

    reach = [set() for _ in range(n)]
    reach[0].add(ENTRY)
    work = [0]
    while work:
        i = work.pop()
        out = {i} if effects[i][1] else {AFTER_CALL} if i in calls else reach[i]
        for s in succ[i]:
            if not out <= reach[s]:
                reach[s] |= out
                work.append(s)

    pack, entry = set(), False

    def use(r):
        nonlocal entry
        kinds = {'nz' if d == ENTRY else effects[d][1] for d in r}
        entry |= ENTRY in r
        if len(kinds) == 1:
            return kinds.pop()
        pack.update(d for d in r if d != ENTRY)
        return 'nz'

    reader, leave = [None] * n, [None] * n
    for i, (reads, _) in enumerate(effects):
        if reads:
            if AFTER_CALL in reach[i]:
                raise Unknown('flags read after a call')
            reader[i] = use(reach[i])
    for i in sorted(exits | ({n - 1} if open_end else set())):
        r = ({i} if effects[i][1] else reach[i]) - {AFTER_CALL}
        if r and r != {ENTRY}:                  # the flags of the entry are still in the Ctx
            leave[i] = use(r)

    out = []
    for i, s in enumerate(stmts):
        rk, dk = reader[i], effects[i][1]
        defs = definitions(s)
        for name, args, a, b in reversed(defs):
            s = s[:a] + (packed(name, args) if dk == 'nz' else stored(name, args)) + s[b:]
        if rk:
            s = COND.sub(lambda m: 'fc_%s(&F, %s)' % (rk, m[1]) if int(m[1]) < 14 else '1', s)
            s = GET.sub('((uint64_t)fnz_%s(&F) << 28)' % rk, s)
            s = CARRY.sub('(uint32_t)fc_%s(&F, 2)' % rk, s)
        elif effects[i][0] is False:
            s = COND.sub('1', s)
        if dk and dk != 'nz' and i in pack:
            s += ' F.nz = fnz_%s(&F);' % dk
        if leave[i]:
            p = 'set_nzcv(c, fnz_%s(&F)); ' % leave[i]
            if i in exits:
                s = TAIL.sub(lambda m: p + m[0], s)
            if i not in exits or (open_end and i == n - 1):     # a conditional branch out as the last statement leaves both ways
                s += ' ' + p.strip()
        if LEFT.search(s.replace('set_nzcv(c, fnz_', '')):
            raise Unknown('left over: ' + s)
        out.append(s)
    return out, 'NxFlags F;' + (' F.nz = nz_of(c);' if entry else '')
