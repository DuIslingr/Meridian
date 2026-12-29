#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Find the shaders stored in the files of a Monolith Soft game: used by shaders_from_dump.py.

They lie in xbc1 records of the .ard archives (zlib or zstd; a record can hold more records) or in plain files, in groups: control
sections one after the other, then the code, from the next multiple of 0x1000 after the last control section, each block at the next
multiple of 0x100. A block is known by the first 16 hex digits of the SHA-1 of its code, as in the runtime.

From extract_embedded.py of xc2-ns2-recomp and xc3_extract.py of XC3-PC-PORT.
"""
import hashlib
import mmap
import os
import struct
import zlib

try:
    from compression.zstd import decompress as zstd_decompress   # Python 3.14
except ImportError:
    import zstandard

    def zstd_decompress(payload):
        return zstandard.ZstdDecompressor().decompressobj().decompress(payload)

XBC1 = b"xbc1"
CONTROL_MAGIC = b"\x34\x12\x76\x98"
CONTROL_SIZE = 0xd8
CONTROL_ID = 201
# The older control section (id 1, the Maxwell shaders Xenoblade 1's Switch 2 Edition still ships): 0x848 bytes, the same group layout, and
# the code block has 0x30 bytes before its SPH (graphics). Compute has none: stage 5 at +0x714.
CONTROL_SIZE_V1 = 0x848


def control_size(data, at):
    """The size of the control section at data[at:], 0 if it is none that is known."""
    if at + 8 > len(data):
        return 0
    size = {CONTROL_ID: CONTROL_SIZE, 1: CONTROL_SIZE_V1}.get(struct.unpack_from("<I", data, at + 4)[0], 0)
    return size if at + size <= len(data) else 0


def code_size(data, at, size):
    return struct.unpack_from("<I", data, at + (0x44 if size == CONTROL_SIZE else 0x704))[0]


STAGE = {0: "vertex", 1: "fragment", 2: "geometry", 3: "tess_control", 4: "tess_eval", 5: "compute"}
MANIFEST_COLUMNS = ("id\tstage\tcode_off\tcode_size\tctrl_off\tctrl_size\tprogram_start\tprogram_bytes"
                    "\tconst_off\tconst_size\tcode_sha1_16\tcode_file\tctrl_file\n")


def inflate(buf, off):
    """The unpacked xbc1 record at buf[off:]; None if it is none."""
    if off + 0x30 > len(buf):
        return None
    kind, unc, comp = struct.unpack_from("<III", buf, off + 4)
    if comp == 0 or unc == 0 or unc > 0x40000000 or off + 0x30 + comp > len(buf):
        return None
    payload = bytes(buf[off + 0x30:off + 0x30 + comp])
    try:
        if kind == 3:
            data = zstd_decompress(payload)
        elif kind == 1:
            data = zlib.decompress(payload)
        elif kind == 0:
            data = payload[:unc]
        else:
            return None
    except Exception:
        return None
    return data if len(data) == unc else None


def groups(data):
    """(code, control section) of every block of every group in data."""
    ctrls, sizes = [], {}
    j = data.find(CONTROL_MAGIC)
    while j >= 0:
        size = control_size(data, j)
        if size:
            ctrls.append(j)
            sizes[j] = size
        j = data.find(CONTROL_MAGIC, j + 4)
    if not ctrls:
        return
    # Packages such as cmn_assets.wipac: each program is [control][code], the code 8, 0x20 or 0x98 bytes behind the control section. All three
    # are tried: a wrong one gives a hash the game never asks for, and the converter drops what is no code.
    alone = [c for i, c in enumerate(ctrls)
             if (i == 0 or c - ctrls[i - 1] - sizes[ctrls[i - 1]] >= 0x100) and (i + 1 == len(ctrls) or ctrls[i + 1] - c - sizes[c] >= 0x100)]
    for c in alone:
        cs = code_size(data, c, sizes[c])
        if 0 < cs < 0x100000:
            for gap in (8, 0x20, 0x98):
                at = c + sizes[c] + gap
                if at + cs <= len(data):
                    yield data[at:at + cs], data[c:c + sizes[c]]
    # ndsr.pck: the code lies before the control sections, and entries of 16 bytes describe each program:
    # [control][?][code][(size << 4) | flags].
    if data[:4] == b"NDSR":
        lo, hi, any_found = ctrls[0], ctrls[-1] + sizes[ctrls[-1]], False
        for k in range(0, len(data) - 16, 4):
            ctrl, _unused, code_off, field = struct.unpack_from("<IIII", data, k)
            if ctrl in sizes and 0 < code_off < lo:
                size = field >> 4
                if size and code_off + size <= len(data):
                    any_found = True
                    yield data[code_off:code_off + size], data[ctrl:ctrl + sizes[ctrl]]
        if any_found:
            return   # all of it is in those entries; the rules below would take weights for code
    runs, cur = [], [ctrls[0]]
    for c in ctrls[1:]:
        # A small gap between control sections (0x30 bytes in shd_post.wishp) does not end the group.
        if c - (cur[-1] + sizes[cur[-1]]) < 0x100:
            cur.append(c)
        else:
            runs.append(cur)
            cur = [c]
    runs.append(cur)
    for run in runs:
        if len(run) == 1:
            continue   # a single control section: tried above
        pos = (run[-1] + sizes[run[-1]] + 0xfff) & ~0xfff
        if pos >= len(data):
            continue
        for c in run:
            cs = code_size(data, c, sizes[c])
            if cs == 0 or pos + cs > len(data):
                break
            yield data[pos:pos + cs], data[c:c + sizes[c]]
            pos += (cs + 0xff) & ~0xff


SPH_SHADER_TYPE = {0: 1, 3: 2, 4: 3, 2: 4, 1: 5}   # stage of the control section -> shader type of the header


def plausible(code, ctrl):
    """A graphics shader's code starts with its header: type 1 (2 for fragment shaders), version 4, and the shader type of its stage. Wrong
    candidates hardly ever have that. They stay out, because some crash a graphics driver although spirv-val accepts them. Compute shaders have
    no header and pass."""
    if len(ctrl) == CONTROL_SIZE_V1:
        size, _, _, _, start = struct.unpack_from("<5I", ctrl, 0x6f8)
        if start + max(size, 0x50) > len(code):
            return False
        if struct.unpack_from("<I", ctrl, 0x714)[0] == 5:
            return True
        w = struct.unpack_from("<I", code, start)[0]
        kind = (w >> 10) & 0xf
        return 1 <= kind <= 5 and (w & 0x1f) == (2 if kind == 5 else 1) and ((w >> 5) & 0x1f) in (3, 4)
    st = struct.unpack_from("<H", ctrl, 0x56)[0]
    if st == 5:
        return True
    if st not in SPH_SHADER_TYPE or len(code) < 0x50:
        return False
    w = struct.unpack_from("<I", code, 0)[0]
    return (w & 0x1f) == (2 if st == 1 else 1) and ((w >> 5) & 0x1f) == 4 and ((w >> 10) & 0xf) == SPH_SHADER_TYPE[st]


def scan_buffer(data, depth=0):
    """The blocks in data and in the xbc1 records inside it."""
    out = [g for g in groups(data) if plausible(*g)]
    if depth < 3:
        j = data.find(XBC1)
        while j >= 0:
            inner = inflate(data, j)
            if inner is not None:
                out.extend(scan_buffer(inner, depth + 1))
            j = data.find(XBC1, j + 4)
    return out


def work(args):
    """A part of a file: the xbc1 records that begin in [lo, hi)."""
    path, lo, hi = args
    res, nrec = {}, 0
    with open(path, "rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as m:
        # Groups that are not compressed lie in the file itself.
        for code, ctrl in groups(m[lo:min(hi + 0x400000, len(m))]):
            if not plausible(code, ctrl):
                continue
            res.setdefault(hashlib.sha1(code).hexdigest()[:16], (code, ctrl))
        j = m.find(XBC1, lo, hi)
        while j >= 0:
            data = inflate(m, j)
            if data is not None:
                nrec += 1
                for code, ctrl in scan_buffer(data, 1):
                    res.setdefault(hashlib.sha1(code).hexdigest()[:16], (code, ctrl))
            j = m.find(XBC1, j + 4, hi)
    return nrec, res


def write_blocks(blocks, out):
    """The folder spirv_harness --batch reads: code_<hash>.bin, ctrl_<hash>.bin and manifest.tsv."""
    os.makedirs(out, exist_ok=True)
    with open(os.path.join(out, "manifest.tsv"), "w", newline="\n") as man:
        man.write(MANIFEST_COLUMNS)
        for h in sorted(blocks):
            code, ctrl = blocks[h]
            with open(os.path.join(out, "code_%s.bin" % h), "wb") as f:
                f.write(code)
            with open(os.path.join(out, "ctrl_%s.bin" % h), "wb") as f:
                f.write(ctrl)
            if len(ctrl) == CONTROL_SIZE_V1:
                kind = 5 if struct.unpack_from("<I", ctrl, 0x714)[0] == 5 else {5: 1, 4: 2, 2: 3, 3: 4}.get((struct.unpack_from("<I", code, struct.unpack_from("<I", ctrl, 0x708)[0])[0] >> 10) & 0xf, 0)
                ps, const_size, const_off, _, start = struct.unpack_from("<5I", ctrl, 0x6f8)
            else:
                kind, start = struct.unpack_from("<H", ctrl, 0x56)[0], 0
                ps, const_size, const_off = struct.unpack_from("<3I", ctrl, 0x38)
            man.write("run_%s\t%s\t0x0\t0x%x\t0x0\t0x%x\t0x%x\t0x%x\t0x%x\t0x%x\t%s\tcode_%s.bin\tctrl_%s.bin\n" % (
                h, STAGE.get(kind, "unknown"), len(code), len(ctrl), start, ps, const_off, const_size, h, h, h))
