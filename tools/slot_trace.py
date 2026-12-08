"""Classify reserved-slot pacing holes from slot-trace.csv (written with the diagnostics switch).

usage: python tools/slot_trace.py RUN_DIR_OR_CSV
Rows: R,start,reach,slot,interval,unreserved | F,slot,start,done,blocked | S,display,now,shown_or_pending,posted,outcome
Outcome: 0 real on time, 1 real late, 2 generated, 3 hole, 4 hole whose reserved frame was not ready (missed).
"""
import bisect, collections, os, sys


def load(path):
    if os.path.isdir(path):
        path = os.path.join(path, "slot-trace.csv")
    R, F, S = [], [], []
    for line in open(path, encoding="utf-8", errors="replace"):
        p = line.strip().split(",")
        if len(p) != 6:
            continue
        k, v = p[0], [float(x) for x in p[1:]]
        (R if k == "R" else F if k == "F" else S if k == "S" else []).append(v)
    return R, F, S


def classify(R, S):
    T = sorted(b[0] - a[0] for a, b in zip(S, S[1:]))[len(S) // 2] if len(S) > 2 else 11.111
    starts = sorted(r[0] for r in R)
    slots = sorted(r[2] for r in R)
    out = collections.Counter()
    examples = collections.defaultdict(list)
    for s in S:
        d, now, oc = s[0], s[1], int(s[4])   # d: OpenXR display time; now: CPU clock, as the Present starts (R)
        if oc < 3:
            continue
        if oc == 4:
            why = "missed (reserved frame late)"
        else:
            i = bisect.bisect_left(starts, now)   # the last Presents before the slot was decided
            gap = starts[i - 1] - starts[i - 2] if i >= 2 else 0
            nxt = starts[i] - starts[i - 1] if 0 < i < len(starts) else 0
            j = bisect.bisect_left(slots, d - T / 2)
            reserved_here = j < len(slots) and slots[j] <= d + T / 2
            if max(gap, nxt) > 1.5 * T:
                why = "game stall (no Present for > 1.5 slots)"
            elif reserved_here:
                why = "reserved here, shown elsewhere"
            else:
                why = "no reservation (stepped over)"
        out[why] += 1
        if len(examples[why]) < 5:
            examples[why].append(round(d - S[0][0], 1))
    return T, out, examples


def demo():
    T = 10.0
    S = [[i * T, i * T, 0, 0, 0] for i in range(10)]
    S[3][4] = 4; S[5][4] = 3; S[7][4] = 3
    R = [[i * T - 15, 0, i * T, 9, 0] for i in range(10) if i not in (5, 7)]
    R = [r for r in R if not (50 < r[0] + 15 <= 70 and r[0] > 20)] + [[48 - 15 + 40, 0, 80, 9, 0]]
    R.sort()
    _, out, _ = classify(R, S)
    assert out["missed (reserved frame late)"] == 1, out
    assert sum(out.values()) == 3, out
    print("demo ok", dict(out))


if __name__ == "__main__":
    if len(sys.argv) < 2:
        demo()
        sys.exit(0)
    R, F, S = load(sys.argv[1])
    T, out, ex = classify(R, S)
    holes = sum(out.values())
    print(f"slots {len(S)}  period {T:.2f} ms  reservations {len(R)}  holes {holes} ({100 * holes / max(1, len(S)):.2f} %)")
    for why, n in out.most_common():
        print(f"  {n:5d}  {why}   e.g. at {ex[why]} ms")
