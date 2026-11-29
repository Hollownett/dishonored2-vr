"""tools/spacewarp_body_script.py <name> <doto|d2> <variants> (writes to $SCRIPT_DIR or the current directory; scored with the
session tools ab_score / tools/spacewarp_truth_score.py): gen_body_truth.py with the player standing and a neck-like head (v1545, 2026-11-29):
every test save starts sneaking (crouched: the avatar's hip ~28 cm above the standing hip in the play space, so the hip release dropped the
gun; the shoulders pulled back) - one right-stick flick down first toggles the native crouch off; looking down moves the eye as a neck does
(head_offset 0, -0.15, -0.07 at pitch -65: the solver's neck carries half the head's pitch, and a fixed eye put the shoulders 26 cm behind it
with both arms at the reach clamp). Original: truth A/B for the PLAYER'S OWN BODY and HOLSTERED ITEMS (user, 2026-11-29: "make sure that player
avatar and holstered items also render stable and without artefacts while moving and standing"). D2: the pistol is equipped, carried to the left
hip with the grip held and let go (holstered: scripts/d2-d-hip-kept.json's gesture). Then, looking down (head pitch -65: belt, holster, legs, feet
in view), per variant: still; the right hand sweeping beside the right hip; walking forward and back; stick turning right and left. Captures are
mid-motion (continuous motions; a retried capture stays in it). Writes scripts/<name>.json + .groups."""
import json, math, os, sys
D = os.environ.get("SCRIPT_DIR", os.getcwd())   # where <name>.json and <name>.groups go
REST_L, REST_R = [-0.2, 1.3, -0.4], [0.2, 1.3, -0.4]
HIP_L = [-0.21, 0.92, 0.08]                       # d2-d-hip-kept: the left hip holster
NEAR_HIP_R, OUT_R = [0.24, 0.98, -0.05], [0.30, 1.12, -0.30]   # the right hand beside the right hip / out in front of it
WALK = 0.6   # v1546: standing walks at a sneak-like pace (full stick ran into an obstacle at the test spot: 37 degree side steps)
NECK = {-65: [0.0, -0.15, -0.07]}                 # the eye's move when the head pitches about the solver's neck (half the pitch at the neck)
def pose(p): return list(p) + [0.0, 0, 0, 1.0]
def lerp(a, b, t): return [a[i] + (b[i] - a[i]) * t for i in range(3)]
name, kind = sys.argv[1], sys.argv[2]; variants = sys.argv[3].split(",")
segs, t, caps, groups = [], 0, 0, {}
def seg(ms, left=REST_L, right=REST_R, inp=None, console=None, pitch=-65):
    global t
    s = {"start_ms": t, "end_ms": t + ms, "head_pitch_degrees": pitch, "head_offset": NECK.get(pitch, [0.0, 0.0, 0.0]), "input": dict({"move_x": 0.0}, **(inp or {})), "left_hand_pose": pose(left), "right_hand_pose": pose(right)}
    if console: s["console"] = console
    segs.append(s); t += ms
def capture(group, per=2):
    global caps
    groups.setdefault(group, []).extend(range(caps, caps + per)); caps += per
    return f"d2vr spacewarp capture {per} at {caps - per}"
seg(300, inp={"turn_y": -1.0}, pitch=0)           # stand up: the save starts sneaking; a flick down toggles the native crouch
seg(1200, pitch=0)
if kind == "d2":   # holster the pistol at the left hip, looking level. A segment's pose is where it STARTS; the hand glides to the next one's.
    seg(1800, console="d2vr equip pistol", pitch=0)
    seg(1000, inp={"left_grip": 1.0}, pitch=0)    # at rest, holding
    seg(1000, inp={"left_grip": 1.0}, pitch=0)    # rest -> hip over 1 s, holding (the next segment starts at the hip)
    seg(600, left=HIP_L, inp={"left_grip": 1.0}, pitch=0)   # still at the hip, holding
    seg(2000, left=HIP_L, pitch=0)                # let go there, still: holstered (d2-d-hip-kept: event hip_kept)
    seg(800, left=HIP_L, pitch=0)                 # hip -> rest
else:
    seg(1500, console="d2vr wheel left voltaic", pitch=0)
seg(1500)                                          # look down and settle
for v in variants:
    seg(150, console="d2vr spacewarp variant base"); seg(150, console=f"d2vr spacewarp alt {v[4:]}" if v.startswith("alt=") else None); seg(600)
    v = "alt-" + v[4:].replace(".", "-") if v.startswith("alt=") else v
    seg(200); seg(200, console=capture(f"{v}_still")); seg(300)
    for k in range(36):                            # the right hand sweeps between beside the hip and out in front (600 ms half cycles)
        u = .5 - .5 * math.cos(math.pi * (k * 50) / 600)
        seg(50, right=lerp(NEAR_HIP_R, OUT_R, u), console=capture(f"{v}_hip_sweep") if k in (6, 18, 30) else None)
    seg(300)
    # backward first, then forward back to the start (v1546: the D2 test spot has an obstacle ~1.2 m ahead: walking at it first measured
    # the wall slide and the hand held at the wall, not walking)
    seg(300, inp={"move_y": -WALK})
    for k in range(10): seg(50, inp={"move_y": -WALK}, console=capture(f"{v}_walk") if k in (2, 7) else None)
    seg(300, inp={"move_y": WALK})
    for k in range(10): seg(50, inp={"move_y": WALK}, console=capture(f"{v}_walk") if k == 7 else None)
    seg(300)
    seg(200, inp={"turn_x": 0.6})
    for k in range(12): seg(50, inp={"turn_x": 0.6}, console=capture(f"{v}_turn") if k == 6 else None)
    seg(200, inp={"turn_x": -0.6})
    for k in range(12): seg(50, inp={"turn_x": -0.6}, console=capture(f"{v}_turn") if k == 6 else None)
    seg(600)
seg(1500)
json.dump({"segments": segs}, open(os.path.join(D, name + ".json"), "w"))
with open(os.path.join(D, name + ".groups"), "w") as f:
    for g, idx in groups.items(): f.write(g + " " + ",".join("%02d" % i for i in idx) + "\n")
print(name, segs[-1]["end_ms"] / 1000, "s,", caps, "captures,", len(groups), "groups")
