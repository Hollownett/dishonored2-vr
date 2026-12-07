"""Read-only: raw qword dump of an object (with RTTI of pointed objects) to a file, for before/after diffs.
    python tools/doto/dump_ent.py 0xADDR SIZE out.txt"""
import struct, sys, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from live import Proc
p = Proc(); a = int(sys.argv[1], 16); n = int(sys.argv[2], 0)
b = p.read(a, n) or b''
with open(sys.argv[3], 'w') as f:
    for o in range(0, len(b), 8):
        q = struct.unpack_from('<Q', b, o)[0]; fl = struct.unpack_from('<2f', b, o)
        r = p.rtti(q) if 0x10000 < q < 0x7fff00000000 else None
        f.write(f'+{o:#06x} {q:#018x} {fl[0]:.4g} {fl[1]:.4g} {r or ""}\n')
print(len(b))
