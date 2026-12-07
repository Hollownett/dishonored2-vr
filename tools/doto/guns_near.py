"""Read-only: DOTO entities whose name, class or decl looks like a gun, with distance to the player.

    python tools/doto/guns_near.py [--all-near 1.5]
Entities array game+0x327770 (D2 0x3130b0); DOTO entity fields below 0x2b8 are D2's +8 (name +0x28, origin +0x80).
"""
import argparse
import math
import re
import struct
import sys
import os

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from live import Proc, DOTO  # noqa: E402

GUN = re.compile(r'gun|gauss|voltaic|pistol|crossbow|weapon|arm', re.I)


def s(p, ptr, n=96):
    if not ptr or not (0x10000 <= ptr < 0x7fff00000000):
        return ''
    b = p.read(ptr, n)
    return b.split(b'\0')[0].decode('latin1', 'replace') if b else ''


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--all-near', type=float, default=0.0, help='also list every entity within this many metres')
    a = ap.parse_args()
    p = Proc()
    g = p.u64(p.base + DOTO['game'])
    arr = g + 0x327770
    pl = p.u64(arr)
    po = p.f32(pl + 0x310, 3)
    print(f'player {pl:#x} at {po}')
    for i in range(0, 0x4000):
        e = p.u64(arr + 8 * i)
        if not e:
            continue
        name = s(p, p.u64(e + 0x28) or 0)
        cls = p.rtti(e) or '?'
        pos = p.f32(e + 0x80, 3)
        d = math.dist(pos, po) if pos and po and all(map(math.isfinite, pos)) else -1
        if GUN.search(name) or GUN.search(cls) or (a.all_near and 0 <= d <= a.all_near):
            print(f'[{i}] {e:#x} {cls:32s} {name:40s} d={d:.2f} pos={tuple(round(x, 2) for x in pos) if pos else None}')


if __name__ == '__main__':
    main()
