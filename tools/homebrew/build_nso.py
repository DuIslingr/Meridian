# SPDX-License-Identifier: GPL-3.0-or-later
"""Builds small programs of our own as Switch modules, for tests that need no game.

    python build_nso.py <out> [--clang clang] [--lld ld.lld] [-I folder] <source.c|.cpp|.S>...

Compiles freestanding AArch64 code with clang, links it with module.ld and writes an NSO (uncompressed segments, hashes filled in), or, when <out>
ends in .nro, an NRO: a module that a program loads while it runs (--pack: a packed one, as system version 23 takes them). EXPORT (horizon.h) makes a function or a variable visible to other modules; what
an NRO uses and does not have is an import."""
import argparse
import hashlib
import os
import struct
import subprocess
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))


def segments(elf):
    """[(address, bytes)] for code, read-only data and data, and the size of the zeroed part."""
    shoff, = struct.unpack_from('<Q', elf, 0x28)
    shentsize, shnum = struct.unpack_from('<HH', elf, 0x3A)
    symbols, strings, parts = None, None, []
    heads = [struct.unpack_from('<IIQQQQIIQQ', elf, shoff + i * shentsize) for i in range(shnum)]
    for h in heads:
        _, kind, flags, addr, off, size, link = h[:7]
        if kind == 2:                                             # the symbol table
            symbols, strings = (off, size), heads[link][4]
        if flags & 2 and kind != 8 and size:                      # in memory, with contents
            parts.append((addr, elf[off:off + size]))
    value = {}
    for at in range(symbols[0], symbols[0] + symbols[1], 24):
        name, _, _, _, v, _ = struct.unpack_from('<IBBHQQ', elf, at)
        end = elf.index(b'\0', strings + name)
        value[elf[strings + name:end].decode()] = v
    ro, data, data_end = value['__ro_start'], value['__data_start'], value['__data_end']
    image = bytearray(data_end)
    for addr, body in parts:
        image[addr:addr + len(body)] = body
    text_end = max([a + len(b) for a, b in parts if a < ro])
    ro_end = max([a + len(b) for a, b in parts if a < data])
    return [(0, bytes(image[:text_end])), (ro, bytes(image[ro:ro_end])), (data, bytes(image[data:data_end]))], value['__bss_end'] - data_end


def nso(elf):
    segs, bss = segments(elf)
    head = bytearray(0x100)
    head[0:4] = b'NSO0'
    struct.pack_into('<I', head, 0x0C, 0b111000)                  # check the hashes; nothing is compressed
    off = 0x101                                                   # one byte of module name before the segments, as the SDK's tools do
    struct.pack_into('<I', head, 0x1C, 0x100)
    struct.pack_into('<I', head, 0x2C, 1)
    body = b'\0'
    for i, (addr, data) in enumerate(segs):
        struct.pack_into('<III', head, 0x10 + 0x10 * i, off, addr, len(data))
        struct.pack_into('<I', head, 0x60 + 4 * i, len(data))
        head[0xA0 + 0x20 * i:0xC0 + 0x20 * i] = hashlib.sha256(data).digest()
        body += data
        off += len(data)
    struct.pack_into('<I', head, 0x3C, max(bss, 0))
    head[0x40:0x60] = hashlib.sha256(body).digest()               # the build id: what the program is
    return bytes(head) + body


def lz4_block(d):
    """A plain LZ4 compressor: the last place where the same four bytes stood is the match."""
    def length(n):
        return b'' if n < 15 else b'\xff' * ((n - 15) // 255) + bytes([(n - 15) % 255])

    out, last, i, done = bytearray(), {}, 0, 0
    while i < len(d) - 12:                            # the format wants the end as literals
        m = last.get(d[i:i + 4], -1)
        last[d[i:i + 4]] = i
        if m < 0 or i - m > 0xffff:
            i += 1
            continue
        n = 4
        while i + n < len(d) - 5 and d[m + n] == d[i + n]:
            n += 1
        lit = d[done:i]
        out += bytes([min(len(lit), 15) << 4 | min(n - 4, 15)]) + length(len(lit)) + lit + struct.pack('<H', i - m) + length(n - 4)
        i += n
        done = i
    lit = d[done:]
    return bytes(out + bytes([min(len(lit), 15) << 4]) + length(len(lit)) + lit)


def pack(d):
    """The same NRO with everything behind its first page as an LZ4 frame."""
    head, body = bytearray(d[:0x1000]), d[0x1000:]
    block = lz4_block(body)
    frame = b'\x04\x22\x4d\x18\x60\x70\x73' + struct.pack('<I', len(block)) + block + bytes(4)      # blocks of up to 4 MiB, no checksums
    size = 0x1000 + len(frame)
    whole = (size + 0xfff) & ~0xfff
    if len(body) > 1 << 22 or whole >= len(d):
        raise SystemExit('this module cannot be packed')
    struct.pack_into('<II', head, 0x18, whole, 3)
    struct.pack_into('<I', head, 0x3c, 0x80)
    struct.pack_into('<4s12x4I', head, 0x80, b'NRA0', size, 0, 0x20, 0xe0)
    head[0xe0:0x100] = hashlib.sha256(body).digest()
    return bytes(head) + frame + bytes(whole - size)


def nro(elf):
    """The file is the memory image, in whole pages."""
    segs, bss = segments(elf)
    (_, text), (ro, consts), (data, values) = segs
    end = (data + len(values) + 0xfff) & ~0xfff
    out = bytearray(end)
    for addr, body in segs:
        out[addr:addr + len(body)] = body
    out[0x10:0x14] = b'NRO0'
    struct.pack_into('<I', out, 0x18, end)
    struct.pack_into('<6I', out, 0x20, 0, ro, ro, data - ro, data, end - data)
    struct.pack_into('<I', out, 0x38, max((data + len(values) + bss + 0xfff & ~0xfff) - end, 0))
    out[0x40:0x60] = hashlib.sha256(out).digest()
    return bytes(out)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('out')
    ap.add_argument('sources', nargs='+')
    ap.add_argument('--clang', default='clang')
    ap.add_argument('--lld', default='ld.lld')
    ap.add_argument('-I', dest='include', action='append', default=[])
    ap.add_argument('--pack', action='store_true')
    a = ap.parse_args()
    module = a.out.endswith('.nro')
    with tempfile.TemporaryDirectory() as tmp:
        objects = []
        for i, src in enumerate([os.path.join(HERE, 'nro0.S' if module else 'crt0.S')] + a.sources):
            obj = os.path.join(tmp, '%d.o' % i)
            subprocess.run([a.clang, '--target=aarch64-none-elf', '-march=armv8-a+crypto+crc', '-O2', '-fPIC', '-ffreestanding', '-nostdlib', '-fno-stack-protector',
                            *(['-DHEADER_PAGE'] if a.pack else []), '-fno-exceptions', '-funwind-tables', '-fvisibility=hidden', *('-I' + d for d in [HERE] + a.include), '-c', src, '-o', obj], check=True)
            objects.append(obj)
        elf = os.path.join(tmp, 'module.elf')
        subprocess.run([a.lld, '-m', 'aarch64elf', *(['-shared'] if module else ['-pie', '--export-dynamic']), '-Bsymbolic', '--no-dynamic-linker', '--eh-frame-hdr', '--hash-style=both', '-z', 'max-page-size=4096',
                        '-T', os.path.join(HERE, 'module.ld'), '-o', elf] + objects, check=True)
        with open(elf, 'rb') as f:
            out = (nro if module else nso)(f.read())
        if a.pack:
            out = pack(out)
    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    with open(a.out, 'wb') as f:
        f.write(out)


if __name__ == '__main__':
    main()
