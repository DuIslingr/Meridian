# SPDX-License-Identifier: GPL-3.0-or-later
"""Switch NSO reading (LZ4 and ZBIC segments) and NSO->ELF conversion; adapted from smo-recomp tools/extract/nso.py (GPL-3.0-or-later), which in turn is adapted from ssbu-recomp tools/extract (nso2elf.py).
"""
import hashlib
import re
import struct

from . import zbic

OFF = 0x1000                                      # file offset of the image in the ELF files nso_to_elf writes


def lz4_block(src, size):
    """One LZ4 block, `size` bytes decompressed. The lz4 package when it is there; it has no ready-made build for Python 3.15 yet and
    would need a compiler and Python's headers, so without it the block is decoded here (seconds for a game's main)."""
    out = lz4_part(src, b'', size)
    if len(out) != size:
        raise ValueError(f'damaged LZ4 block: {len(out)} bytes instead of {size}')
    return out


def lz4_part(src, before, room):
    """The same for a block of at most `room` bytes whose matches may reach back into `before`, what was decompressed in front of it."""
    try:
        import lz4.block
    except ImportError:
        pass
    else:
        return lz4.block.decompress(src, uncompressed_size=room, dict=bytes(before[-0x10000:]))
    out = bytearray(before[-0x10000:])
    start = len(out)
    i, end = 0, len(src)
    while i < end:
        token = src[i]
        i += 1
        n = token >> 4
        if n == 15:
            while True:
                b = src[i]
                i += 1
                n += b
                if b != 255:
                    break
        if n > end - i:
            raise ValueError('damaged LZ4 block: literals run past the end')
        out += src[i:i + n]
        i += n
        if i >= end:                              # the last sequence has literals only
            break
        off = src[i] | src[i + 1] << 8
        i += 2
        n = (token & 15) + 4
        if n == 19:
            while True:
                b = src[i]
                i += 1
                n += b
                if b != 255:
                    break
        at = len(out) - off
        if off == 0 or at < 0 or len(out) - start + n > room:
            raise ValueError('damaged LZ4 block: bad match')
        if off >= n:
            out += out[at:at + n]
        else:                                     # the match overlaps what it writes: the last `off` bytes repeat
            out += (out[at:] * (n // off + 1))[:n]
    return bytes(out[start:])


def lz4_frame(d, size):
    """An LZ4 frame (lz4_Frame_format.md), `size` bytes decompressed; what follows its end mark is left out."""
    try:
        flags = d[4]
        if d[:4] != b'\x04\x22\x4d\x18' or flags >> 6 != 1:
            raise ValueError('not an LZ4 frame')
        at, out = 7 + (8 if flags & 8 else 0) + (4 if flags & 1 else 0), b''
        parts = []
        while True:
            word, = struct.unpack_from('<I', d, at)
            at += 4
            if not word:
                break
            n = word & 0x7fffffff
            if n > len(d) - at:
                raise ValueError('damaged LZ4 frame')
            parts.append((word >> 31, d[at:at + n]))
            at += n + (4 if flags & 16 else 0)    # a checksum of the block
    except (IndexError, struct.error):
        raise ValueError('damaged LZ4 frame') from None
    out = bytearray()
    try:
        for plain, part in parts:
            out += part if plain else lz4_part(part, out, size - len(out))
    except IndexError:
        raise ValueError('damaged LZ4 frame: a block ends too early') from None
    if len(out) != size:
        raise ValueError(f'damaged LZ4 frame: {len(out)} bytes instead of {size}')
    return bytes(out)


def nso_info(d):
    """Segments (decompressed), build id and integrity of an NSO."""
    if d[:4] != b'NSO0':
        raise ValueError('not an NSO executable')
    flags = struct.unpack_from('<I', d, 12)[0]
    segs = []
    for i, (ho, cso) in enumerate(((0x10, 0x60), (0x20, 0x64), (0x30, 0x68))):
        foff, moff, size = struct.unpack_from('<III', d, ho)
        csz = struct.unpack_from('<I', d, cso)[0]
        raw = d[foff:foff + csz]
        if flags & (1 << i):
            raw = zbic.decompress(raw, size) if flags & 0x80 or raw[:4] == zbic.MAGIC else lz4_block(raw, size)
        assert len(raw) == size
        ok = not flags & (8 << i) or hashlib.sha256(raw).digest() == d[0xA0 + i * 0x20:0xC0 + i * 0x20]
        segs.append({'vaddr': moff, 'size': size, 'data': raw, 'sha_ok': ok})
    return {'segments': segs, 'bss': struct.unpack_from('<I', d, 0x3c)[0], 'build_id': d[0x40:0x60].hex()}


def nso_to_elf(d):
    """NSO -> ELF64 (sections + program headers, image at file offset 0x1000)."""
    info = nso_info(d)
    (tv, text), (rv, ro), (dv, data) = [(s['vaddr'], s['data']) for s in info['segments']]
    bss = info['bss']
    mem = bytearray(dv + len(data))
    for v, r in ((tv, text), (rv, ro), (dv, data)):
        mem[v:v + len(r)] = r
    mod = struct.unpack_from('<I', text, 4)[0]
    assert mem[mod:mod + 4] == b'MOD0'
    dyn_off, bss_s, bss_e = struct.unpack_from('<iii', mem, mod + 4)
    bss_s, bss_e = mod + bss_s, mod + bss_e
    dyn = mod + dyn_off
    tags, n = {}, 0
    while True:
        t, v = struct.unpack_from('<qQ', mem, dyn + n * 16)
        n += 1
        if t == 0:
            break
        tags.setdefault(t, v)
    dynsz = n * 16
    symtab, strtab, strsz = tags[6], tags[5], tags[10]
    nsym = struct.unpack_from('<I', mem, tags[4] + 4)[0] if 4 in tags else (strtab - symtab) // 24
    names = [b'\0']
    secs = [bytes(64)]

    def sec(name, typ, fl, addr, off, size, link=0, info_=0, align=1, ent=0):
        ni = sum(len(x) for x in names)
        names.append(name.encode() + b'\0')
        secs.append(struct.pack('<IIQQQQIIQQ', ni, typ, fl, addr, off, size, link, info_, align, ent))
    sec('.text', 1, 6, tv, OFF + tv, len(text), align=16)
    assert rv <= symtab and symtab + nsym * 24 <= strtab
    sec('.rodata', 1, 2, rv, OFF + rv, symtab - rv, align=16)
    sec('.dynsym', 11, 2, symtab, OFF + symtab, nsym * 24, link=4, info_=1, align=8, ent=24)
    sec('.dynstr', 3, 2, strtab, OFF + strtab, strsz)
    r1 = strtab + strsz
    sec('.rodata.1', 1, 2, r1, OFF + r1, rv + len(ro) - r1)
    sec('.data', 1, 3, dv, OFF + dv, dyn - dv, align=16)
    sec('.dynamic', 6, 3, dyn, OFF + dyn, dynsz, link=4, align=8, ent=16)
    d1 = dyn + dynsz
    sec('.data.1', 1, 3, d1, OFF + d1, dv + len(data) - d1)
    sec('.bss', 8, 3, bss_s, OFF + dv + len(data), bss_e - bss_s, align=16)
    shstr_i = len(secs)
    shstr_off = OFF + len(mem)
    sec('.shstrtab', 3, 0, 0, shstr_off, 0)
    blob = b''.join(names)
    secs[-1] = secs[-1][:32] + struct.pack('<Q', len(blob)) + secs[-1][40:]
    shoff = (shstr_off + len(blob) + 7) & ~7

    def phdr(t, fl, v, fsz, msz, al):
        return struct.pack('<IIQQQQQQ', t, fl, OFF + v, v, v, fsz, msz, al)
    ph = (phdr(1, 5, tv, len(text), len(text), 0x1000) + phdr(1, 4, rv, len(ro), len(ro), 0x1000) +
          phdr(1, 6, dv, len(data), max(len(data), bss_e - dv, len(data) + bss), 0x1000) +
          phdr(2, 6, dyn, dynsz, dynsz, 8))
    eh = b'\x7fELF\x02\x01\x01' + bytes(9) + struct.pack('<HHIQQQIHHHHHH', 3, 183, 1, 0, 0x40, shoff, 0, 0x40, 0x38, 4,
                                                          0x40, len(secs), shstr_i)
    out = bytearray(eh + ph)
    out += bytes(OFF - len(out))
    out += mem
    out += blob
    out += bytes(shoff - len(out))
    out += b''.join(secs)
    meta = {'text': [tv, len(text)], 'rodata': [rv, len(ro)], 'data': [dv, len(data)], 'bss': [bss_s, bss_e - bss_s],
            'dynamic': dyn, 'dynsym': symtab, 'nsym': nsym, 'dynstr': strtab, 'mod0': mod, 'build_id': info['build_id'],
            'segments_sha_ok': all(s['sha_ok'] for s in info['segments']),
            'dt': {str(k): v for k, v in tags.items()}}
    return bytes(out), meta


def sdk_version(module):
    """The NintendoSDK a module was built with, from the version its own middleware tags carry
    ("NintendoSDK_<library>-<major>_<minor>_<micro>-Release"), as "7.3.2.0"; None when it carries none."""
    found = {m.groups() for m in re.finditer(rb'NintendoSDK_[A-Za-z0-9]+-(\d+)_(\d+)_(\d+)-Release', module)}
    if len(found) != 1:
        return None
    return '%s.%s.%s.0' % tuple(x.decode() for x in found.pop())
