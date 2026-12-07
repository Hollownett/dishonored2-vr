"""Renders build/weapon_hand_block_lab.csv (tests/weapon_hand_block_lab.cpp): per weapon/side/sweep, the tracked path (red) and the drawn
hand path (blue) in the weapon's frame over the weapon's measured cross-sections. Usage: python tools/render_weapon_hand_lab.py [outdir]"""
import csv, re, sys, os
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
out = sys.argv[1] if len(sys.argv) > 1 else "build/weapon_hand_lab_png"
os.makedirs(out, exist_ok=True)
src = open("src/weapon_profile_data.hpp", encoding="utf-8").read()
prof = {}
for m in re.finditer(r"Station (\w+)\[\]=\{(.*?)\};", src, re.S):
    prof[m.group(1)] = [tuple(float(x) for x in re.findall(r"-?\d+\.?\d*(?:e-?\d+)?", row)[:5]) for row in re.findall(r"\{([^}]*)\}", m.group(2))]
rows = list(csv.reader(open("build/weapon_hand_block_lab.csv", encoding="utf-8")))
M = {int(r[1]): r for r in rows if r[0] == "M"}
R = {}
for r in rows:
    if r[0] == "R": R.setdefault(int(r[1]), []).append(r)
picks = [(w, L, sc) for w in ("sword", "pistol", "crossbow") for L in ("0", "1") for sc in ("flat fast", "edge slow", "press+stroke")]
fig, axes = plt.subplots(3, 6, figsize=(24, 11))
for ax, (w, L, sc) in zip(axes.flat, [(w, L, sc) for w in ("sword", "pistol", "crossbow") for sc in ("flat fast", "edge slow", "press+stroke") for L in ("0", "1")]):
    tid = next(k for k, r in M.items() if r[2] == w and r[3] == L and r[4] == "1" and r[5] == sc)
    side_axis = 2 if sc == "edge slow" else 1   # edge: x-z side view, otherwise x-y top view
    st = prof[w]; xs = [s[0] for s in st]
    cy = [s[side_axis] for s in st]; hh = [s[3] if side_axis == 1 else s[4] for s in st]
    ax.fill_between(xs, [c - h for c, h in zip(cy, hh)], [c + h for c, h in zip(cy, hh)], color="#999", alpha=.7, label="weapon")
    d = R[tid]; tx = [float(r[3]) for r in d]; ty = [float(r[2 + side_axis + 1]) for r in d]
    dx = [float(r[6]) for r in d]; dy = [float(r[6 + side_axis]) for r in d]
    ax.plot(tx, ty, "r-", lw=1, label="tracked"); ax.plot(dx, dy, "b-", lw=1, label="drawn")
    m = M[tid]; ax.set_title(f"{w} {'L' if L=='1' else 'R'} {sc}: pen {m[6]} mm fore {m[7]} jump {m[8]}", fontsize=9)
    ax.set_aspect("equal"); ax.set_xlim(-.2, .5); ax.set_ylim(-.35, .35)
axes.flat[0].legend(fontsize=7)
fig.suptitle("weapon_hand_block_lab: red = tracked palm, blue = drawn palm, grey = weapon section (weapon frame)")
fig.savefig(os.path.join(out, "weapon_hand_lab.png"), dpi=70)
print("wrote", os.path.join(out, "weapon_hand_lab.png"))
