"""tools/spacewarp_trace_loco.py <sw-trace.csv> [--rows] (build/spacewarp-trace writes sw-trace.csv; docs/SPACEWARP-NATIVE-QUALITY-PLAN.md 9.1): scores the spacewarp locomotion predictors and the drawn rig against the next real frame.

Each row = one real frame (eye 0) from build/spacewarp-trace. For row N whose next row N+1 is the next frame AND sits at N's target slot
(display(N+1) == slot(N)), the actual play-space step is O(N+1) O(N)^-1. Predictors (translation error in mm, world):
  steps   the v1536 display-time steps (newest step / 3-frame average), logged per row
  clock   the build's game-clock model as logged (its target: smooth outside truth mode, whole ticks in truth mode)
  smooth  offline: speed = newest step with game time in it, target = (slot - display) + (GLOBAL - GAME)
  ticks   offline: the same speed, target rounded to the next real frame's whole ticks
Also: speed per game second vs per display second (the tick hypothesis), and the drawn grips' / elbows' local (play-space) motion:
predicted by repeating the last local step vs the real next local position, split walking / standing.
"""
import csv, sys, math, statistics as st

# a file can hold several sessions (the sim's menu session writes its own header): the longest one
_sessions, _cur, _hdr = [], [], None
for _line in open(sys.argv[1]):
    if _line.startswith("frame,"):
        if _cur: _sessions.append((_hdr, _cur))
        _hdr, _cur = _line, []
    elif _hdr: _cur.append(_line)
if _cur: _sessions.append((_hdr, _cur))
_hdr, _body = max(_sessions, key=lambda s: len(s[1]))
rows = list(csv.DictReader([_hdr] + _body))
print("sessions:", [len(b) for h, b in _sessions])
F = lambda r, k: float(r[k])
def O(r):
    t = [F(r, f"O_t{i}") for i in range(3)]; R = [F(r, f"O_r{i}") for i in range(9)]
    return R, t
def mul(a, b):  # rigid (R row-major 3x3, t)
    Ra, ta = a; Rb, tb = b
    R = [sum(Ra[i * 3 + k] * Rb[k * 3 + j] for k in range(3)) for i in range(3) for j in range(3)]
    t = [sum(Ra[i * 3 + k] * tb[k] for k in range(3)) + ta[i] for i in range(3)]
    return R, t
def inv(a):
    R, t = a; Rt = [R[j * 3 + i] for i in range(3) for j in range(3)]
    return Rt, [-sum(Rt[i * 3 + k] * t[k] for k in range(3)) for i in range(3)]
def norm(v): return math.sqrt(sum(x * x for x in v))
def sub(a, b): return [x - y for x, y in zip(a, b)]
def scale(a, s): return [x * s for x in a]

byframe = {int(r["frame"]): r for r in rows}
res = {k: {"walk": [], "still": [], "walk_regular": []} for k in ("steps", "clock", "smooth", "ticks", "dispref", "zero")}
# the display-referenced smooth timeline: a running mean of each frame's display time minus its game time (the latency the frames share)
lat_ema = {}; _ema = None
for r in rows:
    x = int(r["display_ns"]) * 1e-9 - F(r, "game")
    if not int(r["clock_ok"]): _ema = None; continue
    _ema = x if _ema is None or abs(x - _ema) > .05 else _ema + (x - _ema) / 16
    lat_ema[int(r["frame"])] = _ema
speeds, tickrows = [], []
hand = {k: {"walk": [], "still": []} for k in ("drawn_repeat", "drawn_ctrl", "elbow_repeat", "drawn_jitter", "elbow_jitter")}
n_pairs = 0
for r in rows:
    f = int(r["frame"]); nx = byframe.get(f + 1); pv = byframe.get(f - 1)
    if not nx or int(nx["display_ns"]) != int(r["slot_ns"]) or int(r["cut"]) or int(nx["cut"]): continue
    a = mul(O(nx), inv(O(r)))[1]   # the actual step (translation, world)
    walk = norm(a) > .005
    k = "walk" if walk else "still"
    period = int(r["slot_ns"]) - int(r["display_ns"])
    regular = walk and pv and int(r["display_ns"]) - int(pv["display_ns"]) == period and abs((F(nx, "global") - F(r, "global")) * 1e9 - period) < .15 * period and abs((F(r, "global") - F(pv, "global")) * 1e9 - period) < .15 * period
    def put(name, v):
        res[name][k].append(v)
        if regular: res[name]["walk_regular"].append(v)
    n_pairs += 1
    put("steps", 1000 * norm(sub([F(r, f"steps_t{i}") for i in range(3)], a)))
    put("clock", 1000 * norm(sub([F(r, f"clock_t{i}") for i in range(3)], a)) if int(r["clock_used"]) else float("nan"))
    put("zero", 1000 * norm(a))
    # offline game-clock predictors: the newest step with game time in it
    if int(r["clock_ok"]) and pv and int(pv["clock_ok"]):
        g, gl = F(r, "game"), F(r, "global")
        src = None
        for back in (1, 2, 3):
            q = byframe.get(f - back)
            if not q or not int(q["clock_ok"]) or int(q["cut"]): break
            dg = g - F(q, "game")
            if dg > .5 / 120: src = (q, dg); break
        if src:
            q, dg = src
            step = mul(O(r), inv(O(q)))[1]
            lead = (int(r["slot_ns"]) - int(r["display_ns"])) * 1e-9
            smooth = lead + (gl - g); ticks = math.floor(smooth * 120 + .5) / 120
            put("smooth", 1000 * norm(sub(scale(step, smooth / dg), a)))
            put("ticks", 1000 * norm(sub(scale(step, ticks / dg), a)))
            if f in lat_ema: put("dispref", 1000 * norm(sub(scale(step, max(0, int(r["slot_ns"]) * 1e-9 - lat_ema[f] - g) / dg), a)))
            if walk:
                dgn = F(nx, "game") - g; dd = (int(nx["display_ns"]) - int(r["display_ns"])) * 1e-9
                speeds.append((norm(a), dgn, dd, int(nx["ticks"])))
                tickrows.append((f, int(r["ticks"]), round(1000 * norm(mul(O(r), inv(O(pv)))[1]), 2), round((g - F(pv, "game")) * 120, 3), round(1000 * (gl - g), 3)))
    # the drawn rig in the play space (local): does the hand / elbow move smoothly?
    for s in (0, 1):
        if not (int(r[f"hb{s}"]) & 1) or not pv or not (int(pv[f"hb{s}"]) & 1) or not (int(nx[f"hb{s}"]) & 1): continue
        d0 = [F(pv, f"drawn{s}_{i}") for i in range(3)]; d1 = [F(r, f"drawn{s}_{i}") for i in range(3)]; d2 = [F(nx, f"drawn{s}_{i}") for i in range(3)]
        hand["drawn_repeat"][k].append(1000 * norm(sub(sub(d2, d1), sub(d1, d0))))   # repeat the last local step
        if int(r[f"hb{s}"]) & 2:
            c0 = [F(r, f"ctrl{s}_{i}") for i in range(3)]; c1 = [F(r, f"ctrlt{s}_{i}") for i in range(3)]
            hand["drawn_ctrl"][k].append(1000 * norm(sub(sub(d2, d1), sub(c1, c0))))   # the controller's step
        hand["drawn_jitter"][k].append(1000 * norm(sub(d2, d1)))
        if int(r[f"eb{s}"]) and int(pv[f"eb{s}"]) and int(nx[f"eb{s}"]):
            e0 = [F(pv, f"elbow{s}_{i}") for i in range(3)]; e1 = [F(r, f"elbow{s}_{i}") for i in range(3)]; e2 = [F(nx, f"elbow{s}_{i}") for i in range(3)]
            hand["elbow_repeat"][k].append(1000 * norm(sub(sub(e2, e1), sub(e1, e0))))
            hand["elbow_jitter"][k].append(1000 * norm(sub(e2, e1)))

def summ(v):
    v = [x for x in v if x == x]
    if not v: return "   -"
    v.sort(); p = lambda q: v[min(len(v) - 1, int(q * len(v)))]
    return f"n={len(v):5d} mean {st.mean(v):7.2f}  p50 {p(.5):7.2f}  p90 {p(.9):7.2f}  max {v[-1]:7.2f}"
print(f"{len(rows)} rows, {n_pairs} frame pairs at their target slot")
print("LOCOMOTION: error of the predicted play-space step vs the next real frame (mm)")
for k in ("zero", "steps", "clock", "smooth", "ticks", "dispref"):
    for ph in ("walk", "walk_regular", "still"):
        print(f"  {k:7s} {ph:5s} {summ(res[k][ph])}")
if speeds:
    sp_game = [a / dg for a, dg, dd, n in speeds if dg > 0]; sp_disp = [a / dd for a, dg, dd, n in speeds if dd > 0]
    cv = lambda v: st.pstdev(v) / st.mean(v) if len(v) > 1 and st.mean(v) > 0 else float("nan")
    print(f"WALK SPEED per game second: mean {st.mean(sp_game):.3f} m/s  cv {cv(sp_game):.3f}   per display second: mean {st.mean(sp_disp):.3f} cv {cv(sp_disp):.3f}")
    hist = {}
    for a, dg, dd, n in speeds: hist[n] = hist.get(n, 0) + 1
    print("next frame's ticks while walking:", dict(sorted(hist.items())))
    if "--rows" in sys.argv:
        print("frame ticks step_mm dgame_ticks pending_ms"); [print(*t) for t in tickrows[:80]]
print("DRAWN RIG (local, play space): error of repeating the last local step (mm), and the controller's step")
for k in hand:
    for ph in ("walk", "still"):
        print(f"  {k:13s} {ph:5s} {summ(hand[k][ph])}")

# 2026-11-29: what does the game clock read at the Present that generates (columns now_*)? Ahead = it already holds the NEXT frame's
# game time (the main thread ran AdvanceFrame N+1 before the render thread presented N).
if rows and "now_game" in rows[0]:
    same = ahead = other = 0; root_ahead = root_same = 0; nroot = 0
    for r in rows:
        f = int(r["frame"]); nx = byframe.get(f + 1)
        if not nx or not int(r["now_ok"]) or not int(r["clock_ok"]) or not int(nx["clock_ok"]): continue
        g, gn, gnext = F(r, "game"), F(r, "now_game"), F(nx, "game")
        if gnext - g < .5 / 120: continue   # the next frame has no new tick: cannot tell
        if abs(gn - g) < 1e-6: same += 1
        elif abs(gn - gnext) < 1e-6: ahead += 1
        else: other += 1
        if int(r.get("root_ok", 0)) and int(nx.get("root_ok", 0)):
            # the root read at this Present vs the next Present's: did it already move by the next frame's step?
            rn = [F(r, f"root{i}") for i in range(3)]; rnn = [F(nx, f"root{i}") for i in range(3)]
            step_next = norm(mul(O(nx), inv(O(r)))[1])
            if step_next > .005:
                nroot += 1
                if norm(sub(rnn, rn)) < .2 * step_next: root_ahead += 1   # the next Present's root did not move: this one was already there
                else: root_same += 1
    print(f"GAME CLOCK AT THE GENERATING PRESENT: = this frame's {same}, = the NEXT frame's {ahead}, other {other}")
    print(f"PLAYER ROOT AT THE GENERATING PRESENT (walking pairs {nroot}): already at the next frame {root_ahead}, moves after {root_same}")
