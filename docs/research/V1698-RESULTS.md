# v1698 overnight results (2026-12-09)

Plan: V1698-OVERNIGHT-PLAN.md. This file holds what was measured and decided, phase by phase.

## Phase 1: SteamVR's own record (gate: PASSED, skipped frames are the main fault)

Source: artifacts/claude/steamvr-logs-2026-12-09 (Steam Link vrlink_aftm CSV, vrlink_pa JSON). Times in microseconds.

**The deadline rule.** P(frame skipped | submit delay = App Submit - WGP Release), v1697 session (8290 rows, 120 Hz, period 8.33 ms):

| delay | 0-7 ms | 7-8 ms | 8-9 ms | 9-12 ms | >= 12 ms |
|---|---|---|---|---|---|
| skipped | 1 of ~5900 | 9 of 488 (2 %) | 381 of 484 (79 %) | 100 % | 100 % |

A submit later than about one refresh period after SteamVR opens the frame (xrWaitFrame returns) is shown a refresh late, and
the next frame's display time jumps two periods. Same threshold in the v1694 session (22-10-19 CSV).

| fault | v1697 rate | cause |
|---|---|---|
| skipped refresh (flag bit 6 = 0x40, with bit 16 in 95 %) | 252 per 1000 frames in play (86 per 1000 over the whole session, menus included) | submit > 1 period after open; JSON: 96 % of DegateSkipped are AppSlow |
| bits 4+5 (0x30) | 15 per 1000 | very late submit (median 32 ms), 3.5x more often right after a skip |
| bit 22 (0x400000) | 202 per 1000 | no fault association (skip rate below base) |
| NotReceived / NotDisplayed (JSON) | 20 / 3.8 per 1000 | network/decoder side; not in the CSV |

Submit delay, v1697: p50 4.2 ms, p90 10.9, p99 30. Before a skip: p50 10.5 ms. Prediction lead (display - open): 55.6 ms.

**No pinned-pacer baseline exists**: Steam's logs keep only the last 10 sessions (2026-12-08 17:42 onward, v1688-v1697);
nothing older survives anywhere on the PC. The v1692 session where option D (pinned) was tried has no per-frame CSV.
Phase 3 is judged against v1697 itself and the absolute gate.

## Phase 2: the lab tells SteamVR's truth (gate: PASSED with one stand-in knob)

tests/spacewarp_variable_xr_check.cpp:
- `LAB_SUBMIT_RULE=x`: an End returning more than x periods after its xrWaitFrame returned is shown a refresh late and the
  next display time jumps (the Phase 1 rule; x = 1.0). The End's return is taken as SteamVR's "App Submit".
- `steamvr-metric:` line per `slots` cell: submit delay p50/p90/p99/p99.5/max and skipped refreshes per 1000 Ends (SteamVR's
  own definition: display step >= 1.5 periods).
- `LAB_PRE_END_MS=m`: exponential delay (mean m) before the End: a stand-in for time the lab does not produce by itself.
- `LAB_LEGACY_SEND=1`: the v1697 send thread (for A/B in one binary).

Calibration (v1697 code, `slots 120 33`, LAB_STEAM_COST=1 LAB_STEAM_END_MS=3 LAB_SUBMIT_RULE=1.0):

| LAB_PRE_END_MS | real fps | submit p50/p90/p99 ms | skipped per 1000 |
|---|---|---|---|
| 0 | 28.5 | 3.1 / 3.7 / 34.9 | 18 |
| 2 | 28.3 | 4.8 / 8.5 / 29.7 | 107 |
| 3 | 27.3 | 5.8 / 11.3 / 34.3 | 230 |
| headset v1697 | ~30 | 4.2 / 10.9 / 30 | 252 (play window) |

What the stand-in stands for, from the headset v1697 status (xr-live-status.json, read only): mod work between Begin and
End is 52 us mean, SteamVR's End call 3.5 ms mean for a real frame (53 % over half a refresh), 2.4 ms generated, 1.6 ms
repeat; in late slots the in-slot wait reached 4.75 ms and the spacing sleep 2.77 ms (late_end_stage_us). The lab's own
game finishes its frames on forecast, so v1697's in-slot wait and spacing sleep never get long there by themselves.

## Phase 3: the send thread

Built (src/game_xr.hpp, menu Frame delivery A = new, B = v1697; knob build/slot-legacy-send = v1697 everywhere):
1. **No in-slot wait**: what is finished when xrWaitFrame returns is shown; a later frame goes to a later slot.
2. **No spacing sleep**: SteamVR's xrWaitFrame paces the thread.
3. **No fresh repeats** (v1697's copy in front of the End; no measured effect on the headset).
4. **Staged store**: a generated frame stored in the mod's texture is copied into SteamVR's image before the slot's
   xrWaitFrame, not between the wait and the End. A frame finished too late for that is copied in the slot as before
   (counted as a miss), so gen_out_ always ends on the image shown. Not covered by the lab (no own-device stores there).
5. **Status** slots.submit: submit delay histogram (p50/p99/p99.5/max, over 3 ms), skips per 1000, mean stage times
   [wait return -> lock, lock -> Begin, Begin -> End call, End call -> return], staged [n, used, miss].

Tried and NOT taken: reservations aimed at the slot opening (grid cutoff 0) instead of the middle. Lab 72 Hz truth
marker: real and generated frames 8 deg off for seconds at a time during turns (gross 423-520 of 710 frames vs 72-82
for v1697; reproduced 3x; bisect: the grid alone causes it, the wait and the sleep do not), and real fps -4 %. The same
8 deg signature appears in v1697 for 0.5 s at slot-mode entry. Cause not found tonight.

### Correction found in review: the in-slot wait is bounded, not removed

Game sim (simulated runtime, own device, slot-walk-turn script, 90 Hz, 1600x1728; saves backed up and restored identical):

| build | real frames shown a slot late | holes | skipped refreshes | staged [n, used, miss] |
|---|---|---|---|---|
| v1697 (control) | 0.06 % | 2.50 % | - | - |
| v1698, no in-slot wait at all | **12.1 %** | 2.50 % | 0 | [4, 4, 2] |
| v1698, wait bounded by the learned End cost (final) | 0.11 % | 2.31 % | 0 | [0, 0, 0] |

A game faster than the display finishes frames just after their slot opens; with no wait they went a slot late, shown as
drawn: an old image, the very fault being chased. Final rule (general, nothing tuned to SteamVR): wait in the slot for a
frame reserved there only while `opening + T - p90(End call cost, last 64) - T/8` has not passed (and never past the old
mid-slot cutoff). The End cost is learned per runtime: a cheap End leaves most of the slot, SteamVR's ~3.5-6 ms leaves
1-3 ms. The spacing sleep stays removed. The submit delay is measured as SteamVR counts it: End return minus the
slot's (learned) opening, so a thread that reached its wait late counts too (the lab rule was corrected the same way).

Lab, final code vs v1697 (LAB_STEAM_COST=1 LAB_STEAM_END_MS=3 LAB_SUBMIT_RULE=1.0; same binary, LAB_LEGACY_SEND=1 = v1697):

| row | v1697 skipped/1000 | v1698 skipped/1000 | v1697 real fps | v1698 real fps | turn p99 deg v1697 / v1698 |
|---|---|---|---|---|---|
| 120 Hz 33 ms, pre-End 3 | 235 | 205 | 27.5 | 27.1 | 4.59 / 3.98 |
| 90 Hz 16 ms, pre-End 3 | 102 | 92 | 50.6 | 49.9 | 2.46 / 2.03 |
| 120 Hz 12 ms (truth) | 19 | 20 | 74.0 | 74.2 | 3.59 / 2.90 |
| 72 Hz 22 ms (truth) | 10 | 10 | 43.9 | 43.7 | 0.75 / 1.73 (az p99 0.87 / 0.74; gross 75 / 109) |

**Phase 3 gate: NOT MET in the lab** (skipped < 5 per 1000 and submit p99.5 < 3 ms). In the lab the remaining skips come
from SteamVR's own End cost and its 2 % End stalls (modelled from headset data), which no send-thread change removes;
v1698 is 5-15 % better there, never worse on real fps by more than 1.5 %. The lab cannot say how much of the headset's
10 ms late submit is the mod's wait/sleep (removed or bounded now) and how much is SteamVR's End: the headset status
`slots.submit.stages_us` = [came late to the wait, wait return -> Begin, Begin -> End call, End call] answers it in the
next session. Per the plan, nothing else was stacked on top.

Other runtimes: not tested (SteamVR lab model and the simulated runtime only). Virtual Desktop path untouched (slot mode
is never taken there). Phase 2b (SteamVR null driver, no headset): attempted, BLOCKED. Running the game on SteamVR without touching the
machine-wide OpenXR runtime (Virtual Desktop's) needs (1) the null driver forced in Steam\config\steamvr.vrsettings,
(2) a steam_appid.txt in the game folder so the game can start directly and inherit XR_RUNTIME_JSON, and (3) a
real-runtime variant of tools/vr_selftest.py (it always passes --simulated-vr). Step (1) was refused by this session's
permission guard; steamvr.vrsettings is unchanged (sha256 e5a7d036... = the backup in the job folder). Reader: no tool
needed, `vrcmd --stats/--statsLoop` (SteamVRin\win64, i.e. SteamVR\bin\win64) prints the compositor's cumulative frame stats. To run it, the
user would allow the settings edit (backup + restore) or start SteamVR with the null driver themselves. Note the null
driver has no Steam Link encoder, whose deadline is where the measured skips happen, so it would test SteamVR's
compositor pacing only.

## Model split as run

| work | model | result |
|---|---|---|
| Problem Flags, per-session tables | Haiku | done (tmp phase1.md); verified by hand: P(skip given delay) |
| pinned (option D) baseline search | Haiku | none exists (Steam keeps 10 sessions) |
| lab rule + metric | Sonnet | done, calibrated in 7 attempts; Opus corrected the timing origin (slot opening, not the wait's return) |
| S1 send at open, S2 staged store | Sonnet | both built first time, reviewed; Opus changed the staged miss to copy in the slot (no empty frame) |
| bounded in-slot wait (sim regression fix) | Opus | written directly: a 5-line review correction, not a failed Sonnet gate |
| morning log script | Haiku | tools/steamvr_session_report.py, checked against the hand numbers |
| lab runs, builds, packaging, sims | Opus (main) | one timing lab at a time; 3 game sims, one each, no loop |

No Sonnet change failed its gate twice, so the hand-over rule was never triggered.

### The gate split by who causes the skip (lab, LAB_STEAM_NO_STALLS=1: SteamVR's End cost kept, its random 2 % 10-60 ms stalls off)

| row | v1697 skipped/1000 | v1698 skipped/1000 | submit p99.5 ms v1697 / v1698 (opening -> End return, SteamVR End ~3 ms inside) |
|---|---|---|---|
| 72 Hz 22 ms | 0 | 0 | 8.6 / 8.2 (deadline 13.9) |
| 90 Hz 16 ms | 0 | 0 | 7.7 / 7.8 (deadline 11.1) |
| 120 Hz 33 ms | 0 | 0 | 6.7 / 6.8 (deadline 8.3) |
| 120 Hz 12 ms | 0 | 0 | 6.1 / 6.5 (deadline 8.3) |

So in the lab every remaining skip is one of SteamVR's own End stalls; the mod-caused part meets the < 5 per 1000 gate in
both builds. The "p99.5 < 3 ms" part of the gate is not reachable as SteamVR counts the submit (its own End, ~3 ms, is
inside it); the mod's own share (opening -> End call) is the status's stages_us[0..2]. The lab's game finishes frames on
forecast, so it cannot reproduce the headset's late frames (the 25 % in v1697); whether v1698 removes them is for the
headset to show (tools/steamvr_session_report.py + slots.submit.stages_us).

## v1699 (2026-12-09 morning, lab only): the 8 deg offset found and fixed

Cause, found with the lab (72 Hz truth marker, SteamVR End cost + its 2 % 10-60 ms stalls): a stall makes a frame finish
10-60 ms after its forecast; that miss went into the reservation guard's ring, its 97th percentile jumped to the cap (a
full period), and every following frame was reserved a slot too far out until the samples aged away: real and generated
frames ~8 deg off while turning, for seconds at a time. Evidence: guard_ms 13.89 (= T, pinned) at cutoff 0 vs 8.65 at 50;
with stalls off the windows vanish (gross 16 / 0); with guard pct 50 they drop to 27 / 3. The shipped mid-slot grid had
it too (gross 75-79 of 710 at 72 Hz in v1697 and v1698), and so does the v1697 mode-entry blip.

Fix (src/slot_schedule.hpp Forecast::note_miss): a miss larger than one period is a stall that no guard (capped at one
period) can cover; it is counted (status slots.submit.stall_misses), not learned. Unit check added (slot_schedule_check).

| row (stalls on) | before: gross / turn p99 / real fps | v1699: gross / turn p99 / real fps |
|---|---|---|
| 72 Hz 22 ms | 75-79 / 0.75-0.94 deg / 43.0-43.9 | 6-7 / 0.52-0.59 deg / 44.0-44.2 |
| 90 Hz 16 ms | 2 / 1.54-2.02 deg / 57.7-58.5 | 1-2 / 1.31-1.32 deg / 59.6-59.7 |
| 120 Hz 12 ms | 5 / 2.90-3.59 deg / 74.0-74.2 | 2 / - / 75.3 |

Holes and late frames unchanged (72 Hz 2.4-2.5 % / 1.0-1.1 %, 90 Hz 4.0 % / 1.7 %). Reservations at the slot opening
(cutoff 0) re-tested with the fix: still worse (72 Hz gross 53, real fps -2 to -8 %, no fewer skips): stays dropped.

### Lab truth scoring fixed: "gross" at slow frame rates was the game's own turn latency

At 28+ ms game frames every frame scored gross (120 Hz 33 ms: 1205 of 1205) in every build, SteamVR model on or off. The
truth check counted a frame gross when its marker was > 7 deg from where it truly is; the lab game's yaw is sampled
~2.5 of its frames before display (stick-turn latency the mod by design does not remove: it re-places only frames later
than usual), and that alone grows with frame time: absolute median 2.9 deg (120 Hz 12 ms), 5.4 (72/22), 6.8 (90/28),
8.1 (120/33). Gross is now scored against the run's usual lag; the absolute lag is reported as "abs med".

| cell (SteamVR model, stalls on) | v1697 abs med / gross / az p99 / real fps | v1699 abs med / gross / az p99 / real fps |
|---|---|---|
| 72 Hz 22 ms | -5.67 / 0 / 1.40 / 44.1 | -5.62 / 0 / 1.59 / 44.1 |
| 90 Hz 16 ms | -4.04 / 1 / 1.33 / 60.0 | -4.19 / 0 / 1.41 / 59.4 |
| 90 Hz 28 ms (3 repeats each) | 0 / 1.28-1.32 / 34.2-34.5, 18 skips/1000 | 0 / 1.29-1.32 / 34.2-34.5, 16 skips/1000 |
| 120 Hz 12 ms | -3.21 / 0 / 1.54 / 75.8 | -3.23 / 0 / 1.77 / 75.1 |
| 120 Hz 33 ms | -8.39 / 0 / 1.04 / 28.9 | -8.54 / 0 / 0.97 / 28.9 |

Send at open adds no latency the eye can see (+0.05 to +0.15 deg = about 1 ms of turn). Placement equal.

## v1700: SteamVR's 3/4-period End spacing restored (v1698 and v1699 broke it)

v1698 dropped the whole spacing sleep. The lab's protocol check (SteamVR rule, from v1453 breaking the session and the
2026-11-21 headset session with 5,186 refused views: never two End calls within 3/4 period) failed in every cell: 43-70
pairs per 10 s run, v1697 4. Cause: the bounded in-slot wait can make an End late in its slot, and the next slot's End
then goes out at the next opening. Missed earlier because the runs were read through field filters that dropped FAIL
lines. v1700 keeps the 3/4-period minimum from the last End call in send-at-open mode (v1697's extra T/4 after the last
completion stays v1697-only); the counted-run check passes in every cell. The "every End within 0.9 T of its opening"
check fails at random in both builds (repeats flip it), pre-existing.

| cell (stalls on) | v1697 skips/1000 / real fps / az p99 | v1700 skips/1000 / real fps / az p99 |
|---|---|---|
| 72 Hz 22 ms | 13 / 44.2 / 1.52 | 11 / 44.0 / 1.52 |
| 90 Hz 16 ms | 20 / 59.7 / 1.38 | 17 / 59.6 / 1.41 |
| 120 Hz 12 ms | 23 / 75.9 / 1.45 | 19 / 75.5 / 1.74 |
| 120 Hz 33 ms, 3 ms pre-End | 238 / 27.0 / 3.24 | 207 / 27.0 / 1.44 |

Status adds slots.end_by_overlays: per kind (real, generated, repeat) [Ends with no overlay image released, their mean
End us, Ends with one or more, their mean]: does SteamVR's End cost follow the images released (headset v1697: real 3.5,
generated 2.4, repeat 1.6 ms)? For the next headset session.

Do not use the v1698 or v1699 packages; v1700 replaces them.

## Headset v1700 session (2026-12-09 08:55-09:01, ~6 min, 120 Hz then 90 Hz from 4:15)

User: "much better, no bad frames, smooth", last minute felt low. Sources: Steam\logs vrlink_pa/aftm, artifacts
xr-frame-timing.csv (every real frame), xr-live-status.json, slot-trace.csv (covers this session to 0:56).

- Reserved slots ran 0:45-0:56 only (1008 slots). At 0:54-0:56 the game ran faster than the refresh (frames every 7.5-11
  ms on 120 Hz, after a load): frames reserved 60-70 ms ahead, guessed slots counted missed (76 in 3 s), and the
  one-way net "over 20 % of slots missed for 3 s" turned slots off for the session. The rest ran on the pinned pacer
  (pinned-k3); variable spacewarp asked but never on. The smooth play was the pinned pacer.
- Last minute: 5:20-5:52 at 90 Hz real fps 30-32 (frames 33 ms) vs 42-46 before (22 ms); game work unchanged (engine
  ~12 ms), the pinned pacer moved k 2 -> 3 (wait per frame 0 -> 10.4 ms); 22 ms is at the 2-refresh edge (22.2 ms).
- Totals: 17,669 real frames (11,431 gameplay), generated 9,566 (9,379 shown, 187 late), repeats 7,920.
- SteamVR per 1000 frames vs the v1697 sessions: AppSlow 49 (97), Degate 41 (86-88). The one aftm window (35 s,
  ~2:00): 18.5 skipped refreshes per 1000, all on submits > 8 ms.
- End cost by overlay release (end_by_overlays): real frame End 2.5 ms without a new HUD image, 6.1 ms with one.

## v1701: the slot safety net leaves instead of ending the session

A missed-slot trip leaves slots for 5 s (off for good on the 3rd trip); a game outrunning the refresh (forecast
interval < 1.25 T) for 2 s leaves for 5 s without a trip. Status slots.cool_leaves [trips, fast]. Lab LAB_FAST_AT
(game at 4 ms for 3 s): leaves 2 s in, back 5 s later, never off. Normal cells unchanged (skips 13/17/20/18 per 1000).
Note: the pinned path itself shows 102-184 Ends within 3/4 period per lab cad run (its cells do not check it) and
played fine on the headset, so the lab's close-End count is not by itself session-breaking; v1700's spacing kept.

## v1702: HUD overlay images released before generated/repeat Ends (fix 2)

Headset v1700 end_by_overlays: a real frame's End 2.5 ms without a newly released overlay image, 6.1 ms with one
(generated Ends +0.5 ms with one). In send-at-open mode, before a real-frame End only overlay images held 2 periods or
longer are released; the rest go out before the next generated or repeat End. Status slots.ov_deferred counts real
Ends with an overlay still held. Implemented by a Sonnet helper from a written spec (model split), reviewed by Opus.
The lab has no overlay layer: no effect there (skips 13/17/19/17 per 1000, fps unchanged); the headset decides
(compare end_by_overlays and end_by_kind with v1700).
