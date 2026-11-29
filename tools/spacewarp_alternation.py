"""tools/spacewarp_alternation.py <sw-trace.csv>... : the 45 Hz alternation of the DISPLAYED world while walking (real N, generated N, real N+1, ...).
Per displayed sample: half its second difference of the play-space position (mm), steady half rate only. Predictors from the trace columns:
steps (v1536), clock_line (v1546 production: clock velocity to the display-time line), lead (v1547: clock velocity x (slot - display)),
oracle (the midpoint of the real frames N and N+1; not causal). 2026-11-29 (Fable 5.2: the line target turned the real frames' own offsets
from that line into an alternating offset at 45 Hz, the user's "image trembles")."""
import csv, sys, statistics as st
import numpy as np
def rows_of(path):
    lines = open(path).read().splitlines()
    h = [i for i, l in enumerate(lines) if l.startswith("frame,")]
    best = max(range(len(h)), key=lambda k: (h[k + 1] if k + 1 < len(h) else len(lines)) - h[k])
    return list(csv.DictReader(lines[h[best]:(h[best + 1] if best + 1 < len(h) else len(lines))]))
for path in sys.argv[1:]:
    rows = rows_of(path); by = {int(r["frame"]): r for r in rows}
    P = lambda r: np.array([float(r[f"O_t{i}"]) for i in range(3)])
    preds = {"steps": lambda r: np.array([float(r[f"steps_t{i}"]) for i in range(3)]),
             "clock_line": lambda r: np.array([float(r[f"clock_t{i}"]) for i in range(3)]),
             "lead": lambda r: np.array([float(r[f"clock_t{i}"]) for i in range(3)]) * ((int(r["slot_ns"]) - int(r["display_ns"])) * 1e-6 / float(r["ahead_ms"])),
             "oracle": lambda r: (P(by[int(r["frame"]) + 1]) - P(r)) * .5}
    out = {k: [] for k in preds}
    for r in rows:
        f = int(r["frame"]); win = [by.get(f + k) for k in (-1, 0, 1, 2)]
        if any(w is None for w in win) or any(int(w["cut"]) for w in win): continue
        per = int(r["slot_ns"]) - int(r["display_ns"])
        if any(abs(int(win[k + 1]["display_ns"]) - int(win[k]["display_ns"]) - 2 * per) > per // 4 for k in range(3)): continue
        if np.linalg.norm(P(win[2]) - P(win[1])) < .01: continue   # walking
        if not all(int(w["clock_ok"]) and float(w["ahead_ms"]) > 0 for w in win[:3]): continue
        for k, fn in preds.items():
            seq = []
            for w in win[:3]: seq += [P(w), P(w) + fn(w)]
            seq.append(P(win[3]))
            for i in range(1, len(seq) - 1): out[k].append(500 * np.linalg.norm(seq[i + 1] - 2 * seq[i] + seq[i - 1]))
    print(path)
    for k, v in out.items():
        if v: v = sorted(v); print(f"  {k:10s} mean {st.mean(v):5.2f}  p50 {v[len(v)//2]:5.2f}  p90 {v[int(.9*len(v))]:5.2f} mm  (n {len(v)})")
