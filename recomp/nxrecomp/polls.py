# SPDX-License-Identifier: GPL-3.0-or-later
"""Loops that wait for memory another thread changes.

    L: ldr w0, [x1]
       cbz w0, L

As C++ this is a loop that reads the same plain variable again and again, and a compiler may assume that no other thread writes it and that
the loop ends: clang read the word once and went on, so the game's thread did not wait at all. A load inside a loop therefore reads through a
volatile pointer (rdv32 and so on, nxrecomp/ctx.h) when its address does not move on from one pass to the next. The loads of a loop that walks
over memory stay as they are, also when a loop around it walks over the same memory again: no compiler keeps a whole array in registers.

That such loops need care: mario-tennis-fever-recomp's and TotK Recomp's spin_waits.py, which look for them for the scheduler's sake.
"""
import re

GOTO = re.compile(r'\bgoto L_([0-9a-f]+);')
LOAD = re.compile(r'\brd(8|16|32|64)\(')
WRITE = re.compile(r'c->x\[(\d+)\] = ')
STEP = re.compile(r'c->x\[(\d+)\] [-+]= ')                      # a write that reads as well
REG = re.compile(r'c->x\[(\d+)\]')
LEAVES = ('return;', 'goto', '{ jt', '{ f_', '{ h_', '{ call_indirect', 'switch (')


def accesses(stmt):
    """(registers read, registers written)."""
    writes = {int(r) for r in WRITE.findall(stmt) + STEP.findall(stmt)}
    return {int(r) for r in REG.findall(WRITE.sub('', stmt))}, writes


def loop_body(head, back, preds):
    """The statements of the natural loop of the branch back -> head."""
    body, todo = {head, back}, [back] if back != head else []
    while todo:
        for p in preds[todo.pop()]:
            if p not in body:
                body.add(p)
                todo.append(p)
    return body


def moving(head, body, succ, acc):
    """The registers whose value changes from pass to pass by what the loop itself computes."""
    inside, live = set(body), {i: set() for i in body}
    changed = True
    while changed:                                                   # registers read before they are written, from each statement on
        changed = False
        for i in reversed(body):
            out = set().union(*(live[s] for s in succ[i] if s in inside and s != head)) if succ[i] else set()
            now = acc[i][0] | (out - acc[i][1])
            if now != live[i]:
                live[i], changed = now, True
    defs = {}
    for i in body:
        for r in acc[i][1]:
            defs.setdefault(r, []).append(i)
    move = {r for r in defs if r in live[head]}
    changed = True
    while changed:
        changed = False
        for r, at in defs.items():
            if r not in move and all(acc[i][0] & move for i in at):
                move.add(r)
                changed = True
    return move


def rewrite(pcs, stmts):
    """The statements, with the loads a loop may wait on made volatile."""
    index = {pc: i for i, pc in enumerate(pcs)}
    succ = []
    for i, s in enumerate(stmts):
        out = [index[int(t, 16)] for t in GOTO.findall(s) if int(t, 16) in index]
        if not s.startswith(LEAVES) and i + 1 < len(stmts):
            out.append(i + 1)
        succ.append(out)
    backs = [(t, i) for i, out in enumerate(succ) for t in out if t <= i]
    if not backs:
        return stmts
    preds = [[] for _ in stmts]
    for i, out in enumerate(succ):
        for t in out:
            preds[t].append(i)
    acc = [accesses(s) for s in stmts]
    loops = {}
    for head, back in backs:
        loops.setdefault(head, set()).update(loop_body(head, back, preds))
    waits, seen = set(), set()
    for head, body in sorted(loops.items(), key=lambda kv: len(kv[1])):    # the innermost loop around a load decides
        loads = [i for i in body if i not in seen and LOAD.search(stmts[i])]
        seen.update(body)
        if loads:
            move = moving(head, sorted(body), succ, acc)
            waits.update(i for i in loads if not acc[i][0] & move)
    return [LOAD.sub(r'rdv\1(', s) if i in waits else s for i, s in enumerate(stmts)]
