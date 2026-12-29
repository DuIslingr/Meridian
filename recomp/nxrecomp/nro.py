# SPDX-License-Identifier: GPL-3.0-or-later
"""NRO files: program modules a game loads while it runs (nn::ro, the service ldr:ro).

    python -m nxrecomp nros --base 0x7300000000 --index 13 <file.nro or folder>...

lists what a build has to lift, one line per module: `<name>;<guest address>;<module index>;<file>` (cmake/NxrtGame.cmake reads it). The console
puts such a module at a free address when the game loads it. Its translation holds addresses, so each one gets an address of its own here, and the
runtime (runtime/src/services/ro.cpp) maps the file there when the game loads it.

Layout of the file: https://switchbrew.org/wiki/NRO. The file is the memory image: the word at 4 is the offset of MOD0, as in an NSO's code; the
header at 0x10 ("NRO0") has the size at 0x18, flags at 0x1c, (offset, size) of code, read-only data and data from 0x20, the size of .bss at 0x38
and the module id at 0x40.

System version 23 brought two flags: 1, the headers have the first page for themselves; 2, everything behind that page is an LZ4 frame. Then a second
header at 0x80 ("NRA0") has the size of the packed file at 0x90, and at 0xe0 the SHA-256 of the unpacked bytes behind the first page. (Learned from
Atmosphere's stratosphere/ro, GPL-2.0: facts only.)"""
import hashlib
import os
import re
import struct
import sys
import zlib

from . import nso

SPACE = 0x100000000                               # runtime/include/nxrt/memory.h kNroSize
PAGE = 0x1000
ALIGN = 0x10000                                   # where the runtime may start a module (kAllocGranularity)


def is_nro(d):
    return d[0x10:0x14] == b'NRO0'


def nro_info(d):
    """Segments, .bss size and identity of an NRO. What follows the module in the file (a homebrew program's icon and RomFS) is left out."""
    if len(d) < 0x80 or not is_nro(d):
        raise ValueError('not an NRO')
    size, flags = struct.unpack_from('<II', d, 0x18)
    parts = [struct.unpack_from('<II', d, 0x20 + 8 * i) for i in range(3)]
    bss, = struct.unpack_from('<I', d, 0x38)
    if size > len(d):
        raise ValueError('damaged NRO: its header says 0x%x bytes, the file has 0x%x' % (size, len(d)))
    if flags & 2:
        d = unpack(d, sum(parts[2]), flags)
        size = len(d)
    at = 0
    for off, length in parts:
        if off != at or off & 0xfff or length & 0xfff:
            raise ValueError('damaged NRO: its parts do not follow each other in whole pages')
        at = off + length
    if at != size:
        raise ValueError('damaged NRO: its parts are 0x%x bytes, its header says 0x%x' % (at, size))
    return {'segments': [{'vaddr': o, 'size': n, 'data': d[o:o + n]} for o, n in parts], 'bss': bss, 'build_id': d[0x40:0x60].hex(),
            'image_size': (size + bss + 0xfff) & ~0xfff, 'header': PAGE if flags & 1 else 0x80,
            # The code and the read-only data, which hold everything the translation was made from. The game may change the rest before it loads.
            'code_crc': zlib.crc32(d[:parts[2][0]])}


def unpack(d, size, flags):
    """The memory image, `size` bytes, of a packed NRO."""
    if not flags & 1 or struct.unpack_from('<I', d, 0x3c)[0] != 0x80 or d[0x80:0x84] != b'NRA0':
        raise ValueError('damaged NRO: it is packed, but its second header is missing')
    packed, = struct.unpack_from('<I', d, 0x90)
    body = nso.lz4_frame(d[PAGE:packed], size - PAGE)
    if hashlib.sha256(body).digest() != d[0xe0:0x100]:
        raise ValueError('damaged NRO: what it unpacks to has another checksum')
    return d[:PAGE] + body


def find(paths):
    """[(name shown and sorted by, file)] of every .nro below the folders and of the files given."""
    out = []
    for p in paths:
        if os.path.isdir(p):
            for folder, _, files in os.walk(p):
                out += [(os.path.relpath(os.path.join(folder, f), p).replace(os.sep, '/'), os.path.join(folder, f)) for f in files if f.lower().endswith('.nro')]
        else:
            out.append((os.path.basename(p), p))
    return sorted(out)


def plan(paths, base, index, note=lambda s: None):
    """[(module name, guest address, module index, file)]. The same module in two files counts once."""
    rows, seen, names, at = [], {}, set(), base
    for shown, path in find(paths):
        with open(path, 'rb') as f:
            d = f.read()
        try:
            info = nro_info(d)
        except ValueError as e:
            raise ValueError('%s: %s' % (path, e)) from None
        key = (info['build_id'], info['code_crc'])
        if key in seen:
            note('%s is the same module as %s' % (shown, seen[key]))
            continue
        seen[key] = shown
        stem = 'nro_' + re.sub(r'[^A-Za-z0-9]', '_', os.path.splitext(os.path.basename(path))[0])
        name, n = stem, 2
        while name.lower() in names:
            name, n = '%s_%d' % (stem, n), n + 1
        names.add(name.lower())
        rows.append((name, at, index + len(rows), path))
        at += (info['image_size'] + ALIGN - 1) // ALIGN * ALIGN + ALIGN            # nothing between two modules
        if at > base + SPACE:
            raise ValueError('the modules need more than the %d GiB there are for them (up to %s)' % (SPACE >> 30, shown))
    return rows


def main(a):
    try:
        rows = plan(a.paths, int(a.base, 16), a.index, lambda s: print('nxrecomp: ' + s, file=sys.stderr))
    except (OSError, ValueError) as e:
        print('nxrecomp: %s' % e, file=sys.stderr)
        return 1
    for name, base, index, path in rows:
        print('%s;0x%x;%d;%s' % (name, base, index, path.replace(os.sep, '/')))
    return 0
