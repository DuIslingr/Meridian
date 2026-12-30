# SPDX-License-Identifier: GPL-3.0-or-later
"""ZBIC, the compression of some Switch 2 program files: zstd (RFC 8878) with another magic number and another way to write its probability tables.

A zstd block begins with up to four tables (the Huffman weights of its literals, and the codes of its sequences); everything behind them is a bit
stream that both formats share. So a ZBIC frame is made into a zstd frame by writing these few bytes anew, and any zstd library does the rest.

The table: byte 0 has in bit 7 whether counts of -1 ("less than one") occur and in the other bits how many bytes follow. Those are one number, the
last byte first, from which each value is taken by division. The counts are kept as sums from the first symbol on, in binary interpolative coding:
the sum in the middle of an interval is a number between the sums at its ends. What the format is was learned from ScarletNX (GPL-3.0-or-later,
src/common/utilities/zbic.c, commit e1ceb819b) and Atmosphere (GPL-2.0: facts only). The runtime has the same in runtime/src/loader/unpack.cpp."""
import struct

MAGIC, ZSTD_MAGIC = b'ZBIC', b'\x28\xb5\x2f\xfd'
FILL = 1 << 40                                    # the number is kept at least this large while there are bytes


def read_table(d):
    """(counts of the symbols, table log, bytes used)"""
    low, left = d[0] >> 7, d[0] & 0x7f
    if left >= len(d):
        raise ValueError('damaged ZBIC table')
    used, value = left + 1, 0

    def take(radix):
        nonlocal value, left
        while left and value < FILL:
            value, left = value << 8 | d[left], left - 1
        value, digit = divmod(value, radix)
        return digit

    last = take(52) + 1
    log = take(8) + 5
    total = take(1 << log) + (last + 2 if low else 1)
    end = 1 << last.bit_length()
    sums = [0] * (end + 1)
    sums[end] = total
    todo = [(0, end)]
    while todo:
        a, b = todo.pop()
        if b - a < 2:
            continue
        mid = (a + b) // 2
        if sums[a] > sums[b]:
            raise ValueError('damaged ZBIC table')
        # equal ends: nothing is stored for what lies between, and neither for the intervals below, whose ends are equal too
        sums[mid] = sums[a] + (take(sums[b] - sums[a] + 1) if sums[a] != sums[b] else 0)
        todo += [(a, mid), (mid, b)]              # the upper half first
    if sums[1]:
        take(sums[1] + 1)                         # stored for the interval [0, 1] and of no use
    counts = [sums[i + 1] - sums[i] - low for i in range(last + 1)]
    if left or min(counts) < -1 or sum(map(abs, counts)) != 1 << log:
        raise ValueError('damaged ZBIC table')
    return counts, log, used


def write_table(counts, log):
    """The same table as zstd has it (RFC 8878, 4.1.1)."""
    bits, n = log - 5, 4
    remaining, i = (1 << log) + 1, 0

    def put(v, width):
        nonlocal bits, n
        bits, n = bits | v << n, n + width

    while remaining > 1:
        c = counts[i]
        i += 1
        width = remaining.bit_length()            # for a value of 0 to `remaining`; the smallest ones take a bit less
        half = 1 << width - 1
        short = 2 * half - 1 - remaining
        v = c + 1
        if v < short:
            put(v, width - 1)
        else:
            put(v + short if v >= half else v, width)
        remaining -= abs(c)
        if c == 0:                                # how many more zeros follow, in threes
            zeros = 0
            while remaining > 1 and counts[i] == 0:
                i, zeros = i + 1, zeros + 1
            for _ in range(zeros // 3):
                put(3, 2)
            put(zeros % 3, 2)
    return bits.to_bytes((n + 7) // 8, 'little')


def table(d):
    counts, log, used = read_table(d)
    return write_table(counts, log), used


def literals(b):
    """The literals section of a compressed block, and its length in `b`."""
    kind, form = b[0] & 3, b[0] >> 2 & 3
    if kind < 2:                                  # stored, or one byte that repeats
        head = (1, 2, 1, 3)[form]
        size = int.from_bytes(b[:head], 'little') >> (4 if form & 1 else 3)
        n = head + (size if kind == 0 else 1)
        return b[:n], n
    head, width = ((3, 10), (3, 10), (4, 14), (5, 18))[form]
    v = int.from_bytes(b[:head], 'little') >> 4
    size, packed = v & (1 << width) - 1, v >> width
    n = head + packed
    body = b[head:n]
    if kind == 3 or body[0] >= 128:               # no Huffman table, or one that is stored plainly
        return b[:n], n
    new, used = table(body[1:1 + body[0]])
    weights = new + body[1 + used:1 + body[0]]
    if len(weights) > 127:
        raise ValueError('a Huffman table of this ZBIC file does not fit into a zstd one')
    body = bytes([len(weights)]) + weights + body[1 + body[0]:]
    while len(body) >> width:                     # the sizes need a longer field
        if form in (0, 3):
            raise ValueError('a block of this ZBIC file does not fit into a zstd one')
        form += 1
        head, width = ((3, 10), (3, 10), (4, 14), (5, 18))[form]
    return (kind | form << 2 | size << 4 | len(body) << 4 + width).to_bytes(head, 'little') + body, n


def block(b):
    out, at = literals(b)
    n = b[at]
    head = 1 if n < 128 else 2 if n < 255 else 3
    out += b[at:at + head]
    at += head
    if n:
        modes = b[at]
        out += b[at:at + 1]
        at += 1
        for shift in (6, 4, 2):                   # literal lengths, offsets, match lengths
            mode = modes >> shift & 3
            if mode == 1:                         # one symbol
                out += b[at:at + 1]
                at += 1
            elif mode == 2:
                new, used = table(b[at:])
                out += new
                at += used
    return out + b[at:]


def to_zstd(d):
    """The zstd frames for these ZBIC frames."""
    out, at = [], 0
    try:
        while at < len(d):
            if d[at:at + 4] != MAGIC:
                raise ValueError('not a ZBIC frame')
            flags = d[at + 4]
            single = flags >> 5 & 1
            head = 5 + (not single) + (0, 1, 2, 4)[flags & 3] + (single, 2, 4, 8)[flags >> 6]
            out += [ZSTD_MAGIC, d[at + 4:at + head]]
            at += head
            last = 0
            while not last:
                v = int.from_bytes(d[at:at + 3], 'little')
                last, kind, size = v & 1, v >> 1 & 3, v >> 3
                at += 3
                body = d[at:at + (1 if kind == 1 else size)]
                at += 1 if kind == 1 else size
                if at > len(d):
                    raise ValueError('a ZBIC file ends too early')
                if kind == 2:
                    body = block(body)
                    size = len(body)
                out += [struct.pack('<I', last | kind << 1 | size << 3)[:3], body]
            n = 4 if flags & 4 else 0             # a checksum of the content
            if at + n > len(d):
                raise ValueError('a ZBIC file ends too early')
            out.append(d[at:at + n])
            at += n
    except IndexError:
        raise ValueError('a ZBIC file ends too early') from None
    return b''.join(out)


def decompress(d, size):
    z = to_zstd(bytes(d))
    try:
        from compression import zstd              # Python 3.14
        out = b''
        while z and len(out) <= size:            # frame by frame, and never much more than was announced
            one = zstd.ZstdDecompressor()
            out += one.decompress(z, size + 1 - len(out))
            if not one.eof:
                raise ValueError('damaged ZBIC data: 0x%x bytes are announced, and there are more or the end is missing' % size)
            z = one.unused_data
    except ImportError:
        try:
            import zstandard
        except ImportError:
            raise ValueError('this file is compressed with ZBIC: Python 3.14 or the package zstandard is needed (pip install zstandard)') from None
        out = b''
        with zstandard.ZstdDecompressor().stream_reader(z, read_across_frames=True) as r:       # decompress() stops behind the first frame
            while len(out) <= size and (part := r.read(size + 1 - len(out))):
                out += part
    if len(out) != size:
        raise ValueError('damaged ZBIC data: 0x%x bytes instead of 0x%x' % (len(out), size))
    return out
