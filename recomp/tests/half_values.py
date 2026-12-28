# SPDX-License-Identifier: GPL-3.0-or-later
"""Results of half-precision operations by exact rational arithmetic, for a78_cases.cpp: half_values.py <out.inc>"""
import random
import sys
from fractions import Fraction as Q

random.seed(5)


def val(h):
    e,f=h>>10&31,h&1023; s=-1 if h>>15 else 1
    return s*(Q(f,1<<24) if e==0 else Q(1024+f)*Q(2)**(e-25))
def rnd(q,neg0=False):
    if q==0: return 0x8000 if neg0 else 0
    s=0x8000 if q<0 else 0; q=abs(q)
    e=1
    while q>=Q(2)**(e-14) and e<40: e+=1
    ulp=Q(2)**(e-25); n=q/ulp; k=n.numerator//n.denominator; r=n-k
    if r>Q(1,2) or r==Q(1,2) and k&1: k+=1
    if k>=2048: k//=2; e+=1
    if k<1024: return s|k
    if e>=31: return s|0x7c00
    return s|e<<10|k-1024
SP=[0,0x8000,1,0x8001,0x3ff,0x400,0x3c00,0xbc00,0x3c01,0x7bff,0xfbff,0x3555,0x4200,0x1400,0x0a00,0x5bff]
def h():
    if random.random()<.25: return random.choice(SP)
    while 1:
        x=random.getrandbits(16)
        if (x>>10&31)!=31: return x
out = open(sys.argv[1], "w")
for op in ('add','sub','mul','div','mla','mls','recps','rsqrts'):
    k=0
    while k<400:
        d,a,b=h(),h(),h()
        if op in('mla','mls') and k%2:   # sums near a tie: the case a double rounding gets wrong
            a,b=random.choice([0x3c01,0x0401,0x1555,0x2001]),random.choice([0x3bff,0x0601,0x4401,0x1001]); 
        A,B,D=val(a),val(b),val(d)
        if op=='div' and B==0: continue
        sa,sb,sd=a>>15,b>>15,d>>15
        if op=='add': r,z=A+B,sa and sb
        elif op=='sub': r,z=A-B,sa and not sb
        elif op=='mul': r,z=A*B,sa^sb
        elif op=='div': r,z=A/B,sa^sb
        elif op=='mla': r,z=D+A*B,sd and (sa^sb)
        elif op=='mls': r,z=D-A*B,sd and not (sa^sb)
        elif op=='recps': r,z=2-A*B,False
        else: r,z=(3-A*B)/2,False
        # an underflowed product keeps its sign
        z = z if r==0 else r<0
        q=rnd(r); q = (q|0x8000 if z else q&0x7fff)
        print('    {%s, 0x%04x, 0x%04x, 0x%04x, 0x%04x},'%('k'+op.capitalize(),d,a,b,q), file=out); k+=1
