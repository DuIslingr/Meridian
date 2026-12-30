# SPDX-License-Identifier: GPL-3.0-or-later
"""python -m nxrecomp <command> ...   (see README.md)

  lift   <input> <outdir> [--game NAME] [--kind nso|nro|nx_elf|static_elf] [--base 0x..] [--name N] [--jobs J] [--shards S]
         [--patches FILE] [--missed FILE]
                                     lift every function of one module
  cover  <input> [--game NAME] ...   per-instruction-word translation coverage of .text
  nros   [--base 0x..] [--index N] <file.nro or folder>...
                                     the modules a game loads while it runs, with the address each is lifted for (nro.py)
  funcs  -> python -m nxrecomp.funcs
"""
import argparse
import sys

from .config import default_base


def spec_from(a):
    kind = a.kind
    if not kind:
        magic = open(a.input, 'rb').read(0x14)
        kind = 'nso' if magic[:4] == b'NSO0' else 'nro' if magic[0x10:] == b'NRO0' else 'static_elf'
    return {'kind': kind, 'path': a.input, 'base': int(a.base, 16) if a.base else default_base(a.name), 'name': a.name, 'game': a.game, 'patches': a.patches, 'sites': a.sites, 'index': a.index,
            'missed': getattr(a, 'missed', None)}


def main(argv=None):
    ap = argparse.ArgumentParser(prog='nxrecomp')
    sub = ap.add_subparsers(dest='cmd', required=True)
    for name in ('lift', 'cover'):
        p = sub.add_parser(name)
        p.add_argument('input')
        if name == 'lift':
            p.add_argument('outdir')
            p.add_argument('--jobs', type=int, default=8)
            p.add_argument('--shards', type=int, default=0)
            p.add_argument('--missed', help='functions a run of the game found missing: the "<program>_missed.txt" the runtime writes (program.load_missed)')
        p.add_argument('--game', default='generic', help="the game's config file (class Config, see config.py)")
        p.add_argument('--kind', choices=['nso', 'nro', 'nx_elf', 'static_elf'])
        p.add_argument('--base', help='guest address of the module; default: by its name (config.default_base)')
        p.add_argument('--name', default='main')
        p.add_argument('--patches')
        p.add_argument('--index', type=int, help='module index (NxModule.index, import ids); default: position in the game config')
        p.add_argument('--sites', help='site list: patches, inline callouts, hooks (see program.load_sites)')
    p = sub.add_parser('nros')
    p.add_argument('paths', nargs='+')
    p.add_argument('--base', default='0x7300000000')
    p.add_argument('--index', type=int, default=0)
    a = ap.parse_args(argv)
    if a.cmd == 'nros':
        from . import nro
        return nro.main(a)
    spec = spec_from(a)
    from . import program
    if a.cmd == 'lift':
        program.lift_module(spec, a.outdir, a.jobs, a.shards)
        return 0
    from .config import load_game
    img = program.open_image(spec)
    ok, bad, _ = program.cover(img, load_game(a.game))
    return 0 if not bad else 1


if __name__ == '__main__':
    sys.exit(main())
