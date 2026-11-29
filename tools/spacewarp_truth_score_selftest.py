"""Self-test for spacewarp_truth_score.py: synthetic captures, plain asserts. python tools/spacewarp_truth_score_selftest.py"""
import json, os, sys, tempfile
import numpy as np
from PIL import Image
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import spacewarp_truth_score as S


def write(d, name, img, fmt=28, bgra=False):
    h, w, _ = img.shape
    rgba = np.dstack([img[..., ::-1] if bgra else img, np.full((h, w), 255, np.uint8)])
    rgba.tofile(f'{d}/{name}.rgba')
    json.dump({'width': w, 'height': h, 'format': fmt}, open(f'{d}/{name}.json', 'w'))


def score(d, args=()):
    return S.main([d, *args])[0]


def flat(v=90, w=64, h=48):
    return np.full((h, w, 3), v, np.uint8)


def main():
    with tempfile.TemporaryDirectory() as d:
        # (e) missing variants: truth only scores nothing; oracle without predicted/ids/cells scores all + edges only
        write(d, 'sw-truth-00-e0-truth', flat())
        assert score(d) == []
        # (a) identical
        write(d, 'sw-truth-00-e0-oracle', flat())
        write(d, 'sw-truth-00-e0-source', flat())
        rows = score(d)
        assert [r['variant'] for r in rows] == ['oracle']
        m = rows[0]['layers']['all']
        assert m['defect_share'] == 0 and m['defect_largest'] == 0 and m['psnr'] >= 99 and abs(m['ssim'] - 1) < 1e-6, m
        assert m['flicker'] == 0 and 'hands' not in rows[0]['layers']
    with tempfile.TemporaryDirectory() as d:
        # (b) 1 px horizontal shift of a sharp vertical edge: absorbed by the +-1 px match, displacement about 1 px
        T = flat(0)
        T[:, 32:] = 200
        G = np.roll(T, 1, axis=1)
        G[:, 0] = T[:, 0]
        write(d, 'sw-truth-01-e1-truth', T)
        write(d, 'sw-truth-01-e1-oracle', G)
        m = score(d)[0]['layers']['all']
        assert m['defect_share'] == 0 and 0.9 <= m['edge_p50'] <= 1.1 and m['psnr'] < 99, m
    with tempfile.TemporaryDirectory() as d:
        # (c) wrong-colour square; the +-1 px match absorbs its 1 px rim, so a 22x22 square leaves one 20x20 = 400 px region
        T = flat(90, 80, 80)
        G = T.copy()
        G[20:42, 20:42] = (250, 20, 20)
        write(d, 'sw-truth-02-e0-truth', T)
        write(d, 'sw-truth-02-e0-oracle', G)
        ids = np.zeros((40, 40), np.uint8)  # half render size: nearest upscale to the image
        ids[10:21, 10:21] = 1
        ids.tofile(f'{d}/sw-truth-02-e0-ids.r8')
        json.dump({'width': 40, 'height': 40}, open(f'{d}/sw-truth-02-e0-ids.json', 'w'))
        r = score(d)[0]['layers']
        assert r['all']['defect_regions'] == 1 and r['all']['defect_largest'] == 400, r['all']
        assert r['hands']['pixels'] == 22 * 22 and r['hands']['defect_largest'] == 400 and r['world']['defect_largest'] == 0, r
        # the no-scipy label fallback agrees
        m = np.zeros((10, 10), bool)
        m[1:3, 1:3] = 1
        m[3, 3] = 1
        m[8, 8] = 1
        want = sorted(S.label8(m)[0])
        keep, S._ndi = S._ndi, None
        assert sorted(S.label8(m)[0]) == want == [1, 5]
        S._ndi = keep
        score(d, ['--sheets', d + '/sh'])
        assert os.path.exists(d + '/sh/sw-truth-02-e0-oracle.png')
    with tempfile.TemporaryDirectory() as d:
        # (d) BGRA (format 87) is swapped back to RGB: a BGRA-stored copy of T scores as identical
        T = np.zeros((48, 64, 3), np.uint8)
        T[..., 0] = 200
        T[..., 2] = 30
        write(d, 'sw-truth-03-e0-truth', T)
        write(d, 'sw-truth-03-e0-oracle', T, fmt=87, bgra=True)
        write(d, 'sw-truth-03-e0-source', T)
        m = score(d)[0]['layers']['all']
        assert m['defect_share'] == 0 and m['psnr'] >= 99, m
        os.makedirs(d + '/fl')
        write(d + '/fl', 'sw-truth-00-e0-truth', T)
        write(d + '/fl', 'sw-truth-00-e0-source', T)
        rows, floor = S.main([d, '--floor', d + '/fl', '--json', d + '/o.json'])
        assert floor['all']['psnr'] >= 99 and 'margin' in rows[0]['layers']['all']
        assert 'results' in json.load(open(d + '/o.json'))
    # (f) words/cells: 1:1 grid, hand block + FILLED block, defect only in the FILLED block -> 100% holes
    def grid(d, name, a):
        a.astype('<u4').tofile(f'{d}/{name}.rgba')
        json.dump({'width': a.shape[1], 'height': a.shape[0], 'format': 42}, open(f'{d}/{name}.json', 'w'))
    for scale in (1, 2):  # grid 16x16 vs image 16x16, then grid 8x8 vs image 16x16
        with tempfile.TemporaryDirectory() as d:
            n = 16 // scale
            T = flat(90, 16, 16)
            T = np.tile(T, (8, 8, 1))  # 128x128 so layers clear the 64 px floor
            k = 128 // n  # image px per cell
            cells = np.arange(n * n, dtype=np.uint32).reshape(n, n)
            words = np.zeros(n * n, np.uint32)
            hb = (slice(0, n // 2), slice(0, n // 2))
            fb = (slice(n // 2, n), slice(n // 2, n))
            words[cells[hb].ravel()] = 1  # hand
            cells[fb] |= 0x40000000  # FILLED
            G = T.copy()
            G[64 + 8:128 - 8, 64 + 8:128 - 8] = (250, 20, 20)  # inside the filled quadrant
            grid(d, 'sw-truth-00-e0-words', words.reshape(n, n))
            grid(d, 'sw-truth-00-e0-cells', cells)
            write(d, 'sw-truth-00-e0-truth', T)
            write(d, 'sw-truth-00-e0-oracle', G)
            rows = S.main([d, '--json', d + '/o.json', '--sheets', d + '/sh'])[0]
            at, ly = rows[0]['attribution'], rows[0]['layers']
            assert at['holes'] == 100.0 and at['hands'] == 0 and at['unreached'] == 0, at
            assert ly['holes']['pixels'] == 64 * 64 and ly['hands']['pixels'] == 64 * 64 and ly['hands']['defect_share'] == 0, ly
            assert ly['world']['pixels'] == 2 * 64 * 64 and ly['holes']['defect_share'] > 0, ly
            assert json.load(open(d + '/o.json'))['results'][0]['attribution']['holes'] == 100.0
            assert Image.open(d + '/sh/sw-truth-00-e0-oracle.png').size == (5 * 128, 128)
    print('selftest ok')


if __name__ == '__main__':
    main()
