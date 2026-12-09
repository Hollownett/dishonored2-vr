#!/usr/bin/env python3
"""Summarise SteamVR / Steam Link frame delivery from a headset session.

Reads vrlink_pa_<stamp>.json (per-session outcome counts) and
vrlink_aftm_<stamp>.csv (per-frame timing, microseconds) from a logs folder.

  python steamvr_session_report.py [--dir DIR] [--last N] [--session STAMP]
  python steamvr_session_report.py --csv FILE
"""
import argparse
import csv
import glob
import json
import math
import os
import re
import statistics
from datetime import datetime, timedelta

DEFAULT_DIR = r"C:\Program Files (x86)\Steam\logs"
STAMP_RE = re.compile(r"_(\d{4}-\d{2}-\d{2}-\d{2}-\d{2}-\d{2})\.(json|csv)$")
OUTCOMES = ["DegateSkipped", "DisplayedLate", "Mispredicted", "NotDisplayed", "NotReceived"]
WINDOW = timedelta(minutes=10)
MIN_ROWS = 50
SKIP_FACTOR = 1.5
NBINS = 13  # 0-1, 1-2, ..., 11-12, >=12 ms


def stamp_time(path):
    m = STAMP_RE.search(os.path.basename(path))
    return datetime.strptime(m.group(1), "%Y-%m-%d-%H-%M-%S") if m else None


def stamp_str(dt):
    return dt.strftime("%Y-%m-%d-%H-%M-%S")


def load_sessions(folder):
    out = []
    for p in glob.glob(os.path.join(folder, "vrlink_pa_*.json")):
        dt = stamp_time(p)
        if dt:
            out.append((dt, p))
    return sorted(out)


def load_csv(path):
    """Return (raw data row count, kept rows as (wgp, submit, predicted)) for App Submit > 0."""
    with open(path, newline="", encoding="utf-8", errors="replace") as f:
        rows = list(csv.DictReader(f))
    kept = []
    for r in rows:
        try:
            wgp = int(float(r["WGP Release"]))
            sub = int(float(r["App Submit"]))
            pred = int(float(r["Predicted Display"]))
        except (KeyError, TypeError, ValueError):
            continue
        if sub > 0:
            kept.append((wgp, sub, pred))
    return len(rows), kept


def pct(sorted_vals, p):
    """Linear-interpolated percentile of an already sorted list."""
    if not sorted_vals:
        return float("nan")
    pos = p / 100.0 * (len(sorted_vals) - 1)
    lo, hi = math.floor(pos), math.ceil(pos)
    return sorted_vals[lo] + (sorted_vals[hi] - sorted_vals[lo]) * (pos - lo)


def analyse(kept_lists):
    """kept_lists: list of per-file kept row lists. Returns stats dict or None."""
    total = sum(len(k) for k in kept_lists)
    if total == 0:
        return None
    diffs = []
    for k in kept_lists:
        diffs += [b[2] - a[2] for a, b in zip(k, k[1:]) if b[2] - a[2] > 0]
    period = statistics.median(diffs) if diffs else float("nan")
    delays = []
    bins = [[0, 0] for _ in range(NBINS)]  # [skips, pairs]
    skips = 0
    for k in kept_lists:
        delays += [(s - w) / 1000.0 for w, s, _ in k]
        for a, b in zip(k, k[1:]):
            skip = (b[2] - a[2]) >= SKIP_FACTOR * period
            d = (a[1] - a[0]) / 1000.0
            idx = min(max(int(math.floor(d)), 0), NBINS - 1)
            bins[idx][1] += 1
            if skip:
                bins[idx][0] += 1
                skips += 1
    sd = sorted(delays)
    return {
        "rows": total,
        "period": period,
        "diffs": len(diffs),
        "p50": pct(sd, 50), "p90": pct(sd, 90), "p99": pct(sd, 99),
        "p995": pct(sd, 99.5), "max": sd[-1],
        "late_pct": 100.0 * sum(d > 3 for d in delays) / len(delays),
        "skips": skips,
        "skip_per_k": 1000.0 * skips / total,
        "bins": bins,
    }


def bin_label(i):
    return f"{i}ms" if i < NBINS - 1 else f">={NBINS - 1}ms"


def print_stats(title, lines, st):
    print(title)
    for l in lines:
        print("  " + l)
    if st is None:
        print("  no usable rows")
        return
    print(f"  rows: {st['rows']}")
    print(f"  refresh period: {st['period'] / 1000:.3f} ms (median of {st['diffs']} diffs)")
    print(f"  submit delay ms: p50 {st['p50']:.3f}  p90 {st['p90']:.3f}  "
          f"p99 {st['p99']:.3f}  p99.5 {st['p995']:.3f}  max {st['max']:.3f}")
    print(f"  rows with delay > 3 ms: {st['late_pct']:.1f}%")
    print(f"  skipped refresh: {st['skips']} ({st['skip_per_k']:.1f} per 1000 rows)")
    print("  P(skip | delay bin): " + "  ".join(
        f"{bin_label(i)}: {s}/{n}" for i, (s, n) in enumerate(st["bins"]) if n))


def csv_stats(paths):
    kept_lists, lines = [], []
    for p in paths:
        raw, kept = load_csv(p)
        name = os.path.basename(p)
        if raw < MIN_ROWS:
            lines.append(f"ignored {name}: {raw} rows (< {MIN_ROWS})")
            continue
        lines.append(f"used {name}: {raw} raw rows, {len(kept)} with App Submit > 0")
        kept_lists.append(kept)
    return analyse(kept_lists), lines


def verdict(st):
    if st is None:
        return "GATE: no data"
    p995 = st["p995"]  # ms
    k = st["skip_per_k"]
    return (f"GATE submit p99.5 < 3 ms: {'PASS' if p995 < 3 else 'FAIL'} ({p995:.2f} ms); "
            f"skipped < 5 per 1000: {'PASS' if k < 5 else 'FAIL'} ({k:.1f})")


def session_row(dt, path):
    with open(path, encoding="utf-8", errors="replace") as f:
        d = json.load(f)
    frames = d.get("frames") or 0
    outc = d.get("outcomes", {})
    app_slow = sum(c.get("AppSlow", 0) for c in d.get("cause_by_outcome", {}).values())

    def per_k(n):
        return f"{1000.0 * n / frames:8.1f}" if frames else "     n/a"

    cells = [per_k(outc.get(o, 0)) for o in OUTCOMES] + [per_k(app_slow)]
    return (f"{dt.strftime('%Y-%m-%d %H:%M:%S'):<19} {frames:>8} " + " ".join(cells))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--dir", default=DEFAULT_DIR, help="logs folder")
    ap.add_argument("--last", type=int, default=6, help="session table rows (default 6)")
    ap.add_argument("--session", help="session stamp YYYY-MM-DD-HH-MM-SS (default newest)")
    ap.add_argument("--csv", help="analyse just this aftm CSV")
    args = ap.parse_args()

    if args.csv:
        st, lines = csv_stats([args.csv])
        print_stats(f"CSV {os.path.basename(args.csv)}", lines, st)
        print(verdict(st))
        return

    sessions = load_sessions(args.dir)
    if not sessions:
        print(f"no vrlink_pa_*.json in {args.dir}")
        return

    print("Session table (per 1000 frames; newest last)")
    print(f"{'end time':<19} {'frames':>8} {'Degate':>8} {'Late':>8} {'Mispred':>8} "
          f"{'NotDisp':>8} {'NotRecv':>8} {'AppSlow':>8}")
    for dt, p in sessions[-args.last:]:
        print(session_row(dt, p))

    idx = len(sessions) - 1
    if args.session:
        target = [i for i, (dt, _) in enumerate(sessions) if stamp_str(dt) == args.session]
        if not target:
            print(f"session {args.session} not found")
            return
        idx = target[0]
    end, _ = sessions[idx]
    lo = end - WINDOW
    if idx > 0:
        lo = max(lo, sessions[idx - 1][0])
    csvs = []
    for p in glob.glob(os.path.join(args.dir, "vrlink_aftm_*.csv")):
        dt = stamp_time(p)
        if dt and lo < dt <= end:
            csvs.append((dt, p))
    paths = [p for _, p in sorted(csvs)]

    print()
    st, lines = csv_stats(paths)
    print_stats(f"Session ending {stamp_str(end)} ({len(paths)} aftm file(s) in window)", lines, st)
    print()
    print(verdict(st))


if __name__ == "__main__":
    main()
