"""tools/spacewarp_prod_trace.py <sw-trace.csv> (a `spacewarp always` session with build/spacewarp-trace and no captures): production spacewarp smoothness from the per-frame trace (no captures, so the timing is undisturbed).
Real frames N at display D_N show the play space at P_N (O translation). The generated frame for the slot after N shows P_N + the model's
predicted step (steps_t: v1536; clock_t: the game clock on the display-time line; global: the clock without the line, derived from ahead_ms
and lat_off_ms). Errors, mm, while walking at a steady half rate (both neighbouring real intervals 2 periods):
  mid    against the straight interpolation between the real frames N and N+1 at the slot's display time
  line   against a line fitted through the real frames N-3..N+4 (the smooth path a viewer integrates); also the real frames' own deviation
"""
import csv, sys, math, statistics as st
import numpy as np
lines = open(sys.argv[1]).read().splitlines()
h = [i for i, l in enumerate(lines) if l.startswith("frame,")]
best = max(range(len(h)), key=lambda k: (h[k + 1] if k + 1 < len(h) else len(lines)) - h[k])
rows = list(csv.DictReader(lines[h[best]:(h[best + 1] if best + 1 < len(h) else len(lines))]))
by = {int(r["frame"]): r for r in rows}
F = lambda r, k: float(r[k])
P = lambda r: np.array([F(r, f"O_t{i}") for i in range(3)])
D = lambda r: int(r["display_ns"]) * 1e-9
res = {k: {"mid": [], "line": []} for k in ("steps", "clock", "global")}
real_dev = []; n = 0
for r in rows:
    f = int(r["frame"])
    win = [by.get(f + k) for k in range(-3, 5)]
    if any(w is None for w in win) or any(int(w["cut"]) for w in win): continue
    per = int(r["slot_ns"]) - int(r["display_ns"])
    gaps = [int(win[k + 1]["display_ns"]) - int(win[k]["display_ns"]) for k in range(7)]
    if any(abs(g - 2 * per) > per // 4 for g in gaps): continue           # a steady half rate around this frame
    nx = by[f + 1]
    if np.linalg.norm(P(nx) - P(r)) < .01: continue                        # walking
    slot = int(r["slot_ns"]) * 1e-9
    ts = np.array([D(w) for w in win]); ps = np.array([P(w) for w in win])
    A = np.stack([ts - ts.mean(), np.ones_like(ts)], 1)
    coef, *_ = np.linalg.lstsq(A, ps, rcond=None)
    line = lambda t: coef[0] * (t - ts.mean()) + coef[1]
    mid = P(r) + (P(nx) - P(r)) * (slot - D(r)) / (D(nx) - D(r))
    preds = {"steps": P(r) + np.array([F(r, f"steps_t{i}") for i in range(3)])}
    if int(r["clock_used"]) or int(r["clock_ok"]):
        c = np.array([F(r, f"clock_t{i}") for i in range(3)])
        preds["clock"] = P(r) + c
        a, lo = F(r, "ahead_ms"), F(r, "lat_off_ms")
        if a > 0: preds["global"] = P(r) + c * max(0, a - lo) / a
    for k, g in preds.items():
        res[k]["mid"].append(1000 * np.linalg.norm(g - mid)); res[k]["line"].append(1000 * np.linalg.norm(g - line(slot)))
    real_dev.append(1000 * np.linalg.norm(P(r) - line(D(r)))); n += 1
def s(v):
    if not v: return "-"
    v = sorted(v); return f"mean {st.mean(v):6.2f}  p50 {v[len(v)//2]:6.2f}  p90 {v[int(.9*len(v))]:6.2f}  max {v[-1]:6.2f}"
print(f"{n} steady half-rate walking frames")
for k in res:
    for m in ("mid", "line"): print(f"  {k:6s} vs {m:4s}: {s(res[k][m])}")
print(f"  the real frames' own deviation from that line: {s(real_dev)}")
