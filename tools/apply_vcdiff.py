#!/usr/bin/env python3
"""Applies a plain VCDIFF (RFC 3284) delta, as written by xdelta3 with
"-S none -A" (no secondary compressor, no app header), without xdelta3.
Checks xdelta3's per-window Adler-32 when present.

The Linux counterpart of apply_vcdiff.ps1; the two decode identically.

  apply_vcdiff.py <original> <file.vcdiff> <new file>
"""
import sys

NOOP, ADD, RUN, COPY = 0, 1, 2, 3


def _code_table():
    """RFC 3284 section 5.6, the default instruction code table."""
    t = []
    t.append(((RUN, 0, 0), (NOOP, 0, 0)))
    for s in range(0, 18):
        t.append(((ADD, s, 0), (NOOP, 0, 0)))
    for m in range(9):
        t.append(((COPY, 0, m), (NOOP, 0, 0)))
        for s in range(4, 19):
            t.append(((COPY, s, m), (NOOP, 0, 0)))
    for m in range(6):
        for a in range(1, 5):
            for c in range(4, 7):
                t.append(((ADD, a, 0), (COPY, c, m)))
    for m in range(6, 9):
        for a in range(1, 5):
            t.append(((ADD, a, 0), (COPY, 4, m)))
    for m in range(9):
        t.append(((COPY, 4, m), (ADD, 1, 0)))
    assert len(t) == 256, "code table"
    return t


TABLE = _code_table()


class VcdiffError(Exception):
    pass


def _varint(b, p):
    v = 0
    while True:
        x = b[p]
        p += 1
        v = v * 128 + (x & 0x7F)
        if not x & 0x80:
            return v, p


def _adler32(b):
    a, s = 1, 0
    for x in b:
        a = (a + x) % 65521
        s = (s + a) % 65521
    return (s << 16) | a


def apply(src: bytes, d: bytes) -> bytes:
    if len(d) < 5 or d[:4] != b"\xd6\xc3\xc4\x00":
        raise VcdiffError("not a VCDIFF file")
    p = 4
    hdr = d[p]
    p += 1
    if hdr & 0x01:
        raise VcdiffError("secondary compression is not supported")
    if hdr & 0x02:
        raise VcdiffError("custom code tables are not supported")
    if hdr & 0x04:
        n, p = _varint(d, p)
        p += n

    out = bytearray()
    while p < len(d):
        win = d[p]
        p += 1
        if win & 0x03:
            seg_len, p = _varint(d, p)
            seg_pos, p = _varint(d, p)
            frm = src if win & 0x01 else out
            if seg_pos + seg_len > len(frm):
                raise VcdiffError("source segment out of range")
            seg = bytes(frm[seg_pos:seg_pos + seg_len])
        else:
            seg = b""
        _, p = _varint(d, p)                      # length of the delta encoding
        tlen, p = _varint(d, p)
        if d[p] != 0:
            raise VcdiffError("compressed sections are not supported")
        p += 1
        data_len, p = _varint(d, p)
        inst_len, p = _varint(d, p)
        addr_len, p = _varint(d, p)
        has_sum = bool(win & 0x04)
        if has_sum:
            want = int.from_bytes(d[p:p + 4], "big")
            p += 4
        dp, ip = p, p + data_len
        ap = ip + inst_len
        inst_end = ap
        p = ap + addr_len

        t = bytearray()
        slen = len(seg)
        near = [0, 0, 0, 0]
        next_slot = 0
        same = [0] * (3 * 256)
        while ip < inst_end:
            code = d[ip]
            ip += 1
            for typ, size, mode in TABLE[code]:
                if typ == NOOP:
                    continue
                if size == 0:
                    size, ip = _varint(d, ip)
                if len(t) + size > tlen:
                    raise VcdiffError("instruction overruns the target window")
                if typ == ADD:
                    t += d[dp:dp + size]
                    dp += size
                elif typ == RUN:
                    t += bytes([d[dp]]) * size
                    dp += 1
                else:
                    here = slen + len(t)
                    if mode == 0:
                        addr, ap = _varint(d, ap)
                    elif mode == 1:
                        v, ap = _varint(d, ap)
                        addr = here - v
                    elif mode < 6:
                        v, ap = _varint(d, ap)
                        addr = near[mode - 2] + v
                    else:
                        addr = same[(mode - 6) * 256 + d[ap]]
                        ap += 1
                    near[next_slot] = addr
                    next_slot = (next_slot + 1) % 4
                    same[addr % (3 * 256)] = addr
                    if addr < 0 or addr >= here:
                        raise VcdiffError("bad copy address")
                    if addr + size <= slen:
                        t += seg[addr:addr + size]
                    else:
                        # May overlap the bytes it is producing: copy one at a time.
                        for j in range(size):
                            a = addr + j
                            t.append(seg[a] if a < slen else t[a - slen])
        if len(t) != tlen:
            raise VcdiffError("target window is short")
        if has_sum and _adler32(t) != want:
            raise VcdiffError("window checksum mismatch")
        out += t
    return bytes(out)


def main(argv):
    if len(argv) != 4:
        sys.exit(__doc__.strip())
    with open(argv[1], "rb") as f:
        src = f.read()
    with open(argv[2], "rb") as f:
        delta = f.read()
    try:
        result = apply(src, delta)
    except VcdiffError as e:
        sys.exit(f"{argv[2]}: {e}")
    with open(argv[3], "wb") as f:
        f.write(result)
    print(f"wrote {argv[3]} ({len(result)} bytes)")


if __name__ == "__main__":
    main(sys.argv)
