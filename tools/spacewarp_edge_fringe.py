"""tools/spacewarp_edge_fringe.py <group dir>...: paired truth captures (sw-truth-NN-eE-{truth,predicted,alt}) scored ONLY in the edge band (within
2 px of a strong edge of the truth image) at a low threshold (6 levels), raw and after the best +-1 px shift. The 24-level truth scorer never
saw 1-2 px fringes; v1548 (Fable 5.2): the stereo / temporal fills paint the holes at every depth edge from another view, a 45 Hz shimmer."""
import glob, json, os, sys
import numpy as np
def load(stem):
    m = json.load(open(stem + '.json')); return np.fromfile(stem + '.rgba', np.uint8).reshape(m['height'], m['width'], 4)[..., :3].astype(np.int16)
def shift_min(g, t):
    best = None
    for dy in (-1, 0, 1):
        for dx in (-1, 0, 1):
            d = np.abs(np.roll(np.roll(g, dy, 0), dx, 1) - t).max(2)
            best = d if best is None else np.minimum(best, d)
    return best
for gdir in sys.argv[1:]:
    rows = []
    for tr in sorted(glob.glob(os.path.join(gdir, 'sw-truth-*-truth.json'))):
        stem = tr[:-len('-truth.json')]
        if not os.path.exists(stem + '-alt.json'): continue
        T, P, A = load(stem + '-truth'), load(stem + '-predicted'), load(stem + '-alt')
        if T.shape != P.shape or T.shape != A.shape: continue
        L = T.mean(2); gx = np.abs(np.diff(L, axis=1, prepend=L[:, :1])); gy = np.abs(np.diff(L, axis=0, prepend=L[:1]))
        e = (np.maximum(gx, gy) > 24)
        for _ in range(2): e = e | np.roll(e, 1, 0) | np.roll(e, -1, 0) | np.roll(e, 1, 1) | np.roll(e, -1, 1)
        n = e.sum()
        if n < 100: continue
        r = lambda G: (100 * (np.abs(G - T).max(2)[e] > 6).mean(), 100 * (shift_min(G, T)[e] > 6).mean())
        rows.append((os.path.basename(stem), *r(P), *r(A)))
    if not rows: print(gdir, 'no paired captures'); continue
    a = np.array([r[1:] for r in rows])
    print(f"{os.path.basename(gdir):24s} n={len(rows):2d}  edge-band >6 levels: production raw {a[:,0].mean():5.1f}% shifted {a[:,1].mean():5.1f}%   alt raw {a[:,2].mean():5.1f}% shifted {a[:,3].mean():5.1f}%")
