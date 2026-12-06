#!/usr/bin/env python3
"""Make Kestrel Blue from YOUR OWN Pokemon Blue or PureBlue 2.7.8 file. Python 3, no extra packages.

  python3 kestrel_blue.py Blue.gb --bps Pokemon_PureBlue_v2.7.8.bps      # from Pokemon Blue (USA/Europe)
  python3 kestrel_blue.py PureBlue.gbc                                   # from the official PureBlue 2.7.8
Options: --out DIR (default: next to your file), --only split|classic|pure

Kestrel Blue = PureBlue 2.7.8 (PureRGB by Vortyne) + Kestrel's physical/special split + Ultra Ball fix.
Your input file is only read. Get the PureBlue patch from https://github.com/Vortyne/pureRGB/releases/tag/v2.7.8
"""
import sys, os, zlib, struct, hashlib, argparse

BLUE = "d7037c83e1ae5b39bde3c30787637ba1d4c48ce2"
PURE = "2bda54862e47baa913ec270e7e73ac6e4143c0e8"
HERE = os.path.dirname(os.path.abspath(__file__))
OUT = {
    "split": ("kestrel-blue.ips", "9a759ebe7d29794b6b050524cfc8c8eef49b945d", "KestrelBlue.gbc"),
    "classic": ("kestrel-blue-classic.ips", "04e1406ea14a723e40d1d4cf12d5833d4009aaf5", "KestrelBlueClassic.gbc"),
    "pure": (None, PURE, "PureBlue-2.7.8.gbc"),
}

def bps_apply(src, patch):
    if patch[:4] != b"BPS1":
        raise ValueError("not a BPS patch")
    pos = 4
    def num():
        nonlocal pos
        data, shift = 0, 1
        while True:
            x = patch[pos]; pos += 1
            data += (x & 0x7F) * shift
            if x & 0x80: break
            shift <<= 7
            data += shift
        return data
    src_size, tgt_size, meta = num(), num(), num()
    pos += meta
    s_crc, t_crc, p_crc = struct.unpack("<III", patch[-12:])
    if zlib.crc32(patch[:-4]) != p_crc: raise ValueError("BPS patch is corrupt")
    if len(src) != src_size or zlib.crc32(src) != s_crc: raise ValueError("source ROM does not match the patch")
    out = bytearray(tgt_size)
    o = 0; src_rel = 0; tgt_rel = 0
    end = len(patch) - 12
    while pos < end:
        d = num(); action, length = d & 3, (d >> 2) + 1
        if action == 0:                       # SourceRead
            out[o:o+length] = src[o:o+length]; o += length
        elif action == 1:                     # TargetRead
            out[o:o+length] = patch[pos:pos+length]; pos += length; o += length
        elif action == 2:                     # SourceCopy
            d = num(); src_rel += (-1 if d & 1 else 1) * (d >> 1)
            out[o:o+length] = src[src_rel:src_rel+length]; src_rel += length; o += length
        else:                                 # TargetCopy
            d = num(); tgt_rel += (-1 if d & 1 else 1) * (d >> 1)
            for _ in range(length):
                out[o] = out[tgt_rel]; o += 1; tgt_rel += 1
    if zlib.crc32(out) != t_crc: raise ValueError("patched ROM failed its CRC check")
    return bytes(out)

def ips_apply(src, patch):
    if patch[:5] != b"PATCH": raise ValueError("not an IPS patch")
    out = bytearray(src); pos = 5
    while patch[pos:pos+3] != b"EOF":
        off = int.from_bytes(patch[pos:pos+3], "big"); n = int.from_bytes(patch[pos+3:pos+5], "big"); pos += 5
        if n == 0:
            rl = int.from_bytes(patch[pos:pos+2], "big"); out[off:off+rl] = patch[pos+2:pos+3] * rl; pos += 3
        else:
            out[off:off+n] = patch[pos:pos+n]; pos += n
    return bytes(out)


def sha1(b): return hashlib.sha1(b).hexdigest()

def main():
    ap = argparse.ArgumentParser(description="Make Kestrel Blue from your own game file.")
    ap.add_argument("game"); ap.add_argument("--bps"); ap.add_argument("--out"); ap.add_argument("--only", choices=list(OUT))
    a = ap.parse_args()
    base = open(a.game, "rb").read(); h = sha1(base)
    if h == BLUE:
        if not a.bps: sys.exit("This is Pokemon Blue. Also give --bps Pokemon_PureBlue_v2.7.8.bps (from the PureRGB 2.7.8 release).")
        pure = bps_apply(base, open(a.bps, "rb").read())
        if sha1(pure) != PURE: sys.exit("That patch did not make PureBlue 2.7.8. Kestrel Blue needs exactly version 2.7.8.")
    elif h == PURE:
        pure = base
    else:
        sys.exit("Need Pokemon Blue (USA/Europe, sha1 %s) or PureBlue 2.7.8 (sha1 %s). This file is %s." % (BLUE, PURE, h))
    out = a.out or os.path.dirname(os.path.abspath(a.game)); os.makedirs(out, exist_ok=True)
    for kind, (ips, want, name) in OUT.items():
        if a.only and kind != a.only: continue
        rom = ips_apply(pure, open(os.path.join(HERE, ips), "rb").read()) if ips else pure
        if sha1(rom) != want: sys.exit(name + " failed its check; nothing written for it.")
        p = os.path.join(out, name)
        if os.path.abspath(p) == os.path.abspath(a.game): continue
        open(p, "wb").write(rom); print("made", p)

if __name__ == "__main__":
    main()
