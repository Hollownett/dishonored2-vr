"""Truth scorer for spacewarp truth captures (docs/SPACEWARP-NATIVE-QUALITY-PLAN.md 5.3-5.6). numpy + PIL (scipy optional).

Per capture sw-truth-NN-eE-{truth,oracle,predicted,source}.rgba/.json (+ optional -ids.r8, -cells.r8 with .json width/height), G = oracle or
predicted, T = truth, R = source. Layers: all, hands(ids 1,2), held(3,4), body(5), body_items(6-13), world(0), edges, disoccluded(cells 1-5).
Metrics per layer:
  psnr/ssim  G vs T on linear-light luminance (sRGB decoded; SSIM 11x11 gaussian sigma 1.5, C1=.01^2 C2=.03^2); PSNR inf when identical
  def%/big   pixels with max-channel |G-T| > --defect levels even after the best of the 9 +-1 px shifts, 8-connected: share of the layer (%)
             and the largest region (px)
  e50/e95    edge displacement: from each T luminance-edge pixel in the layer (dilated 8 px when ids exist) to the nearest G edge pixel (cap 9 px)
  flicker    mean((|G-R| + |G-T| - |T-R|)/2) in 8-bit levels, when the source exists
--floor DIR scores truth vs source of still-scene pairs with the same metrics; margins are metric minus the floor's mean.

    python tools/spacewarp_truth_score.py <capture dir> [--floor DIR] [--json OUT] [--sheets DIR] [--defect 24] [--edge 24]
"""
import argparse, glob, json, os, re
import numpy as np
from PIL import Image

try:
    from scipy import ndimage as _ndi
except ImportError:
    _ndi = None

LAYERS = {'hands': (1, 2), 'held': (3, 4), 'body': (5,), 'body_items': tuple(range(6, 14)), 'world': (0,)}
_C = np.arange(256) / 255
_LIN = np.where(_C <= 0.04045, _C / 12.92, ((_C + 0.055) / 1.055) ** 2.4)


def load(stem):
    meta = json.load(open(stem + '.json'))
    w, h, fmt = meta['width'], meta['height'], meta['format']
    img = np.fromfile(stem + '.rgba', np.uint8).reshape(h, w, 4)[..., :3]
    return img[..., ::-1].copy() if fmt in (87, 88, 90, 91) else img  # B8G8R8A8 / B8G8R8X8 families: to RGB


def load_r8(stem, size):
    """one byte per pixel, nearest-neighbour upscaled to size (h, w); None when missing"""
    if not (os.path.exists(stem + '.r8') and os.path.exists(stem + '.json')):
        return None
    m = json.load(open(stem + '.json'))
    a = np.fromfile(stem + '.r8', np.uint8).reshape(m['height'], m['width'])
    h, w = size
    return a[(np.arange(h) * a.shape[0] // h)[:, None], (np.arange(w) * a.shape[1] // w)[None, :]]


def load_u32(stem):
    """R32_UINT grid (gh, gw) of little-endian uint32; None when missing"""
    if not (os.path.exists(stem + '.rgba') and os.path.exists(stem + '.json')):
        return None
    m = json.load(open(stem + '.json'))
    return np.fromfile(stem + '.rgba', '<u4').reshape(m['height'], m['width'])


# words/cells layers: name -> flat sheet colour
WC_COLORS = {'hands': (0, 255, 0), 'rig': (255, 255, 0), 'movers': (0, 255, 255), 'body': (255, 0, 255),
             'world': (60, 60, 60), 'sky': (0, 0, 255), 'holes': (255, 0, 0), 'unreached': (255, 255, 255)}


def wc_layers(words, cells, size):
    """{layer: bool mask (h, w)} from the render-grid words/cells, each output pixel mapped to its cell"""
    h, w = size
    gh, gw = cells.shape
    cy = np.minimum(((np.arange(h) + .5) * gh / h).astype(int), gh - 1)
    cx = np.minimum(((np.arange(w) + .5) * gw / w).astype(int), gw - 1)
    c = cells[cy[:, None], cx[None, :]]
    empty = c == 0xFFFFFFFF
    sky = ~empty & ((c & 0x80000000) != 0)
    filled = ~empty & ~sky & ((c & 0x40000000) != 0)
    ok = ~empty & ~sky
    src = np.where(ok, c & 0x3FFFFFFF, 0).astype(np.int64)
    cls = words.ravel()[np.minimum(src, words.size - 1)] & 7
    solid = ok & ~filled
    return {'hands': solid & ((cls == 1) | (cls == 2)), 'rig': solid & (cls == 3), 'movers': solid & (cls == 4),
            'body': solid & ((cls == 5) | (cls == 6)), 'world': solid & (cls == 0), 'sky': sky,
            'holes': filled, 'unreached': empty}


def lum(img):
    l = _LIN[img]
    return l[..., 0] * .2126 + l[..., 1] * .7152 + l[..., 2] * .0722


def grow(mask, r):
    """mask dilated by a (2r+1) square (integral image)"""
    if r <= 0:
        return mask
    c = np.pad(mask.astype(np.int32), ((1, 0), (1, 0))).cumsum(0).cumsum(1)
    h, w = mask.shape
    y0, y1 = np.clip(np.arange(h) - r, 0, h), np.clip(np.arange(h) + r + 1, 0, h)
    x0, x1 = np.clip(np.arange(w) - r, 0, w), np.clip(np.arange(w) + r + 1, 0, w)
    return (c[y1][:, x1] - c[y0][:, x1] - c[y1][:, x0] + c[y0][:, x0]) > 0


def blur(a, sigma=1.5, n=11):
    k = np.exp(-((np.arange(n) - n // 2) ** 2) / (2 * sigma ** 2))
    k /= k.sum()
    p = n // 2
    a = np.pad(a, p, mode='reflect')
    a = sum(k[i] * a[:, i:i + a.shape[1] - 2 * p] for i in range(n))
    return sum(k[i] * a[i:i + a.shape[0] - 2 * p] for i in range(n))


def ssim_map(a, b):
    c1, c2 = .01 ** 2, .03 ** 2
    ma, mb = blur(a), blur(b)
    va, vb, cab = blur(a * a) - ma * ma, blur(b * b) - mb * mb, blur(a * b) - ma * mb
    return ((2 * ma * mb + c1) * (2 * cab + c2)) / ((ma * ma + mb * mb + c1) * (va + vb + c2))


def label8(mask):
    """(region sizes, label image) of the 8-connected regions of a bool mask"""
    if _ndi is not None:
        lab, n = _ndi.label(mask, structure=np.ones((3, 3)))
        return (np.bincount(lab.ravel())[1:] if n else np.zeros(0, int)), lab
    lab = np.zeros(mask.shape, np.int32)
    sizes = []
    for y, x in zip(*np.nonzero(mask)):
        if lab[y, x]:
            continue
        sizes.append(0)
        k = len(sizes)
        lab[y, x] = k
        st = [(y, x)]
        while st:
            cy, cx = st.pop()
            sizes[-1] += 1
            for ny in range(max(cy - 1, 0), min(cy + 2, mask.shape[0])):
                for nx in range(max(cx - 1, 0), min(cx + 2, mask.shape[1])):
                    if mask[ny, nx] and not lab[ny, nx]:
                        lab[ny, nx] = k
                        st.append((ny, nx))
    return np.array(sizes, int), lab


def shifted_min_diff(G, T):
    """per pixel: min over the 9 +-1 px shifts of max-channel |G shifted - T| (edge replicated)"""
    h, w, _ = G.shape
    P = np.pad(G.astype(np.int16), ((1, 1), (1, 1), (0, 0)), mode='edge')
    Ti = T.astype(np.int16)
    return np.min([np.abs(P[1 + dy:1 + dy + h, 1 + dx:1 + dx + w] - Ti).max(axis=2) for dy in (-1, 0, 1) for dx in (-1, 0, 1)], axis=0)


def edge_map(L, thr):
    """forward-difference edge on perceptual-ish levels (cbrt of linear luminance x 255): one pixel wide for a step"""
    s = np.cbrt(L) * 255
    e = np.zeros(L.shape, bool)
    e[:, :-1] |= np.abs(np.diff(s, axis=1)) > thr
    e[:-1, :] |= np.abs(np.diff(s, axis=0)) > thr
    return e


def edge_displacement(Te, Ge, region, cap=9, r=8):
    """(p50, p95) distance from each T edge pixel in region to the nearest G edge pixel (brute force within r, capped)"""
    pts = Te & region
    if not pts.any():
        return None
    h, w = Te.shape
    P = np.pad(Ge, r)
    best = np.full((h, w), float(cap))
    for dy in range(-r, r + 1):
        for dx in range(-r, r + 1):
            d = np.hypot(dy, dx)
            if d >= cap:
                continue
            best[P[r + dy:r + dy + h, r + dx:r + dx + w] & (d < best)] = d
    v = best[pts]
    return float(np.percentile(v, 50)), float(np.percentile(v, 95))


def layer_masks(ids, cells, T):
    h, w = T.shape[:2]
    m = {'all': np.ones((h, w), bool)}
    band = edge_map(lum(T), 48)  # strong luminance gradient
    if ids is not None:
        for k, v in LAYERS.items():
            m[k] = np.isin(ids, v)
        band[:, :-1] |= ids[:, :-1] != ids[:, 1:]
        band[:-1, :] |= ids[:-1, :] != ids[1:, :]
    m['edges'] = grow(band, 1)  # 3 px band
    if cells is not None:
        m['disoccluded'] = (cells >= 1) & (cells <= 5)
    return m


def score(T, G, R, ids, cells, a, want_sheet=False, wc=None, attr=None):
    """-> ({layer: metrics}, sheet image or None)"""
    Tl, Gl = lum(T), lum(G)
    masks = layer_masks(ids, cells, T)
    wcm = wc_layers(*wc, T.shape[:2]) if wc else {}
    for k, v in wcm.items():
        if k != 'sky' and v.sum() >= 64:  # sky is only a colour on the sheet / attribution; scored layers need 64 px
            masks[k + '*' if k in masks else k] = v
    ssim = ssim_map(Tl, Gl)
    defect = shifted_min_diff(G, T) > a.defect
    Te, Ge = edge_map(Tl, a.edge), edge_map(Gl, a.edge)
    if R is not None:
        Rf, Tf, Gf = R.astype(np.float32), T.astype(np.float32), G.astype(np.float32)
        flick = ((np.abs(Gf - Rf) + np.abs(Gf - Tf) - np.abs(Tf - Rf)) / 2).mean(axis=2)
    if attr is not None and wcm:
        nd = int(defect.sum())
        attr.update({k: (100.0 * int((defect & v).sum()) / nd if nd else 0.0) for k, v in wcm.items()})
        attr['defect_pixels'] = nd
    out = {}
    for name, m in masks.items():
        n = int(m.sum())
        if not n:
            continue
        mse = float(((Tl - Gl) ** 2)[m].mean())
        d = defect & m
        sz = label8(d)[0]
        r = {'pixels': n, 'psnr': float('inf') if mse == 0 else float(10 * np.log10(1 / mse)), 'ssim': float(ssim[m].mean()),
             'defect_share': float(d.sum() / n), 'defect_largest': int(sz.max()) if len(sz) else 0, 'defect_regions': int(len(sz))}
        if ids is not None or name in ('all', 'edges'):
            e = edge_displacement(Te, Ge, grow(m, 8) if ids is not None and name not in ('all', 'edges') else m)
            if e:
                r['edge_p50'], r['edge_p95'] = e
        if R is not None:
            r['flicker'] = float(flick[m].mean())
        out[name] = r
    sheet = None
    if want_sheet:
        heat = np.clip(np.abs(G.astype(np.float32) - T).mean(axis=2) / 64, 0, 1)
        hm = (np.stack([heat, heat ** 2, np.zeros_like(heat)], -1) * 255).astype(np.uint8)
        p = np.pad(defect, 1)
        rim = defect & ~(p[:-2, 1:-1] & p[2:, 1:-1] & p[1:-1, :-2] & p[1:-1, 2:])
        ol = T.copy()
        ol[grow(rim, 1)] = (0, 255, 0)
        panels = [T, G, hm, ol]
        if wcm:
            col = np.zeros(T.shape, np.uint8)
            for k, v in wcm.items():  # holes / sky / unreached are disjoint from the class layers
                col[v] = WC_COLORS[k]
            panels.append(((T.astype(np.uint16) + col) // 2).astype(np.uint8))
        sheet = np.concatenate(panels, axis=1)  # T | G | |G-T| heatmap | T with defect regions outlined
    return out, sheet


def exists(stem):
    return os.path.exists(stem + '.json') and os.path.exists(stem + '.rgba')


def run(d, variants, a, sheets=None):
    keys = set()
    for f in glob.glob(os.path.join(d, 'sw-truth-*-e?-truth.json')):
        m = re.match(r'(sw-truth-\d+)-e(\d)-truth\.json$', os.path.basename(f))
        if m:
            keys.add((m.group(1), int(m.group(2))))
    res = []
    for pre, e in sorted(keys):
        base = f'{d}/{pre}-e{e}-'
        if not exists(base + 'truth'):
            continue
        T = load(base + 'truth')
        R = load(base + 'source') if exists(base + 'source') else None
        ids, cells = load_r8(base + 'ids', T.shape[:2]), load_r8(base + 'cells', T.shape[:2])
        words, gcells = load_u32(base + 'words'), load_u32(base + 'cells')
        wc = (words, gcells) if words is not None and gcells is not None and words.shape == gcells.shape else None
        for v in variants:
            if not exists(base + v):
                continue
            G = load(base + v)
            if G.shape != T.shape:
                print(f'skip {pre} e{e} {v}: size {G.shape} != {T.shape}')
                continue
            attr = {}
            layers, sheet = score(T, G, R, ids, cells, a, bool(sheets), wc, attr)
            res.append({'capture': pre, 'eye': e, 'variant': v, 'layers': layers, **({'attribution': attr} if attr else {})})
            if sheet is not None:
                os.makedirs(sheets, exist_ok=True)
                Image.fromarray(sheet).save(f'{sheets}/{pre}-e{e}-{v}.png')
    return res


def floor_means(rows):
    acc = {}
    for r in rows:
        for l, m in r['layers'].items():
            for k, v in m.items():
                if k != "pixels" and not np.isnan(v):
                    acc.setdefault(l, {}).setdefault(k, []).append(v)
    return {l: {k: float(np.mean(v)) for k, v in d.items()} for l, d in acc.items()}


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument('src')
    ap.add_argument('--floor', help='dir of still-scene sw-truth-NN-eE-truth/-source pairs')
    ap.add_argument('--json')
    ap.add_argument('--sheets')
    ap.add_argument('--defect', type=float, default=24, help='levels')
    ap.add_argument('--edge', type=float, default=24, help='step (perceptual 8-bit levels) that counts as a luminance edge')
    a = ap.parse_args(argv)
    rows = run(a.src, ('oracle', 'predicted', 'alt'), a, a.sheets)   # alt: the paired truth-mode pass with options flipped (spacewarp alt)
    floor = None
    if a.floor:
        floor = floor_means(run(a.floor, ('source',), a)) or None  # truth vs source of a still scene = the noise floor
        if not floor:
            print('floor: no scorable pairs')
    f = lambda x, p=2: 'inf' if x == float('inf') else f'{x:.{p}f}'
    print(f'{"capture":<14}{"e":>2} {"variant":<9}{"layer":<12}{"px":>9}{"psnr":>8}{"ssim":>7}{"def%":>8}{"big":>7}{"e50":>6}{"e95":>6}{"flick":>7}'
          + ('   margin: psnr def% flick' if floor else ''))
    for r in rows:
        for l, m in r['layers'].items():
            line = (f'{r["capture"]:<14}{r["eye"]:>2} {r["variant"]:<9}{l:<12}{m["pixels"]:>9}{f(m["psnr"], 1):>8}{f(m["ssim"], 3):>7}'
                    f'{m["defect_share"] * 100:>8.3f}{m["defect_largest"]:>7}{f(m["edge_p50"], 1) if "edge_p50" in m else "-":>6}'
                    f'{f(m["edge_p95"], 1) if "edge_p95" in m else "-":>6}{f(m["flicker"]) if "flicker" in m else "-":>7}')
            if floor and l in floor:
                mg = {k: m[k] - floor[l][k] for k in ('psnr', 'defect_share', 'flicker')
                      if k in m and k in floor[l] and np.isfinite(m[k]) and np.isfinite(floor[l][k])}
                m['margin'] = mg
                line += '   ' + ' '.join(f'{mg[k] * (100 if k == "defect_share" else 1):+.2f}' if k in mg else '-' for k in ('psnr', 'defect_share', 'flicker'))
            print(line)
        if 'attribution' in r:
            at = r['attribution']
            print(f'{r["capture"]:<14}{r["eye"]:>2} {r["variant"]:<9}attribution ({at["defect_pixels"]} defect px): '
                  + ' '.join(f'{k} {v:.1f}%' for k, v in at.items() if k != 'defect_pixels'))
    if floor:
        print('floor (mean over still pairs):')
        for l, d in floor.items():
            print(f'  {l:<12} psnr {f(d["psnr"], 1)} ssim {f(d["ssim"], 3)} def% {d["defect_share"] * 100:.3f} flick {f(d["flicker"]) if "flicker" in d else "-"}')
    if a.json:
        json.dump({'results': rows, 'floor': floor}, open(a.json, 'w'), indent=1)
    return rows, floor


if __name__ == '__main__':
    main()
