# Applies a plain VCDIFF (RFC 3284) delta, as written by xdelta3 with
# "-S none -A" (no secondary compressor, no app header), on Windows without
# xdelta3. Checks xdelta3's per-window Adler-32 when present.
#
#   .\apply_vcdiff.ps1 -Source <original> -Delta <file.vcdiff> -Output <new file>
param(
    [Parameter(Mandatory)] [string] $Source,
    [Parameter(Mandatory)] [string] $Delta,
    [Parameter(Mandatory)] [string] $Output
)
$ErrorActionPreference = 'Stop'

if (-not ('Em2Coop.Vcdiff' -as [type])) {
Add-Type -TypeDefinition @'
using System;
using System.IO;

namespace Em2Coop {
public static class Vcdiff {
    struct Inst { public byte Type, Size, Mode; }   // 0 NOOP, 1 ADD, 2 RUN, 3 COPY
    static readonly Inst[,] Table = BuildTable();

    static Inst[,] BuildTable() {
        var t = new Inst[256, 2];
        int i = 0;
        t[i++, 0] = new Inst { Type = 2, Size = 0 };
        for (int s = 0; s <= 17; s++) t[i++, 0] = new Inst { Type = 1, Size = (byte)s };
        for (int m = 0; m < 9; m++) {
            t[i++, 0] = new Inst { Type = 3, Size = 0, Mode = (byte)m };
            for (int s = 4; s <= 18; s++) t[i++, 0] = new Inst { Type = 3, Size = (byte)s, Mode = (byte)m };
        }
        for (int m = 0; m < 6; m++)
            for (int a = 1; a <= 4; a++)
                for (int c = 4; c <= 6; c++) {
                    t[i, 0] = new Inst { Type = 1, Size = (byte)a };
                    t[i++, 1] = new Inst { Type = 3, Size = (byte)c, Mode = (byte)m };
                }
        for (int m = 6; m < 9; m++)
            for (int a = 1; a <= 4; a++) {
                t[i, 0] = new Inst { Type = 1, Size = (byte)a };
                t[i++, 1] = new Inst { Type = 3, Size = 4, Mode = (byte)m };
            }
        for (int m = 0; m < 9; m++) {
            t[i, 0] = new Inst { Type = 3, Size = 4, Mode = (byte)m };
            t[i++, 1] = new Inst { Type = 1, Size = 1 };
        }
        if (i != 256) throw new Exception("code table");
        return t;
    }

    static long Varint(byte[] b, ref int p) {
        long v = 0;
        while (true) {
            byte x = b[p++];
            v = v * 128 + (x & 0x7f);
            if ((x & 0x80) == 0) return v;
        }
    }

    static uint Adler32(byte[] b, int off, int len) {
        uint a = 1, s = 0;
        for (int i = 0; i < len; i++) { a = (a + b[off + i]) % 65521; s = (s + a) % 65521; }
        return (s << 16) | a;
    }

    public static byte[] Apply(byte[] src, byte[] d) {
        int p = 0;
        if (d.Length < 5 || d[0] != 0xD6 || d[1] != 0xC3 || d[2] != 0xC4 || d[3] != 0)
            throw new Exception("not a VCDIFF file");
        p = 4;
        byte hdr = d[p++];
        if ((hdr & 0x01) != 0) throw new Exception("secondary compression is not supported");
        if ((hdr & 0x02) != 0) throw new Exception("custom code tables are not supported");
        if ((hdr & 0x04) != 0) { long n = Varint(d, ref p); p += (int)n; }

        var outp = new MemoryStream();
        while (p < d.Length) {
            byte win = d[p++];
            byte[] seg = null;
            if ((win & 0x03) != 0) {
                long segLen = Varint(d, ref p), segPos = Varint(d, ref p);
                byte[] from = (win & 0x01) != 0 ? src : outp.ToArray();
                if (segPos + segLen > from.Length) throw new Exception("source segment out of range");
                seg = new byte[segLen];
                Buffer.BlockCopy(from, (int)segPos, seg, 0, (int)segLen);
            } else seg = new byte[0];
            Varint(d, ref p);                        // length of the delta encoding
            int tlen = (int)Varint(d, ref p);
            byte deltaInd = d[p++];
            if (deltaInd != 0) throw new Exception("compressed sections are not supported");
            int dataLen = (int)Varint(d, ref p), instLen = (int)Varint(d, ref p), addrLen = (int)Varint(d, ref p);
            bool hasSum = (win & 0x04) != 0;
            uint sum = 0;
            if (hasSum) { sum = ((uint)d[p] << 24) | ((uint)d[p + 1] << 16) | ((uint)d[p + 2] << 8) | (uint)d[p + 3]; p += 4; }
            int dp = p, ip = p + dataLen, ap = ip + instLen, end = ap + addrLen;
            p = end;

            var t = new byte[tlen];
            int tp = 0, slen = seg.Length;
            long[] near = new long[4]; int nextSlot = 0;
            long[] same = new long[3 * 256];
            int instEnd = ap;
            while (ip < instEnd) {
                int code = d[ip++];
                for (int k = 0; k < 2; k++) {
                    Inst ins = Table[code, k];
                    if (ins.Type == 0) continue;
                    int size = ins.Size != 0 ? ins.Size : (int)Varint(d, ref ip);
                    if (tp + size > tlen) throw new Exception("instruction overruns the target window");
                    if (ins.Type == 1) {
                        Buffer.BlockCopy(d, dp, t, tp, size); dp += size; tp += size;
                    } else if (ins.Type == 2) {
                        byte v = d[dp++];
                        for (int j = 0; j < size; j++) t[tp++] = v;
                    } else {
                        long here = slen + tp, addr;
                        int m = ins.Mode;
                        if (m == 0) addr = Varint(d, ref ap);
                        else if (m == 1) addr = here - Varint(d, ref ap);
                        else if (m < 6) addr = near[m - 2] + Varint(d, ref ap);
                        else addr = same[(m - 6) * 256 + d[ap++]];
                        near[nextSlot] = addr; nextSlot = (nextSlot + 1) % 4;
                        same[addr % (3 * 256)] = addr;
                        if (addr < 0 || addr >= here) throw new Exception("bad copy address");
                        for (int j = 0; j < size; j++) {
                            long a = addr + j;
                            t[tp++] = a < slen ? seg[a] : t[a - slen];
                        }
                    }
                }
            }
            if (tp != tlen) throw new Exception("target window is short");
            if (hasSum && Adler32(t, 0, tlen) != sum) throw new Exception("window checksum mismatch");
            outp.Write(t, 0, tlen);
        }
        return outp.ToArray();
    }
}
}
'@
}

$src = [IO.File]::ReadAllBytes((Resolve-Path -LiteralPath $Source))
$patch = [IO.File]::ReadAllBytes((Resolve-Path -LiteralPath $Delta))
$result = [Em2Coop.Vcdiff]::Apply($src, $patch)
[IO.File]::WriteAllBytes([IO.Path]::GetFullPath($Output), $result)
"wrote $Output ($($result.Length) bytes)"
