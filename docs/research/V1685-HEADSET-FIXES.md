# v1685: fixes for the v1684 headset session (2026-12-08)

The user played v1684 on SteamVR (Steam Link, 120 Hz) on two heavy levels. They reported smoothness close to the Virtual Desktop path, plus three problems:

1. A crash when choking a city guard in Karnaca's square.
2. The power/weapon wheel flashes (its blue slow-motion tint) and closes at once.
3. Some frames are "delivered off place": a normal frame, then a frame with the world offset, so the image doubles.

Evidence comes from that session's artifacts: `xr-live-status.json`, `native-exception-context*.txt` and `-fatal.dmp`, and `controller-trace.csv`. Archived sessions of older builds were used for comparison.

## 1. The double image: late real frames shown with the wrong time

**Cause.**
- Reserved-slot pacing books each real frame for a display slot.
- Stage 6 (`slot_replace_`) moves the frame's projection views along the walk and turn lines to that booked slot.
- If the game's GPU finishes late, the frame thread shows the frame one or more slots after its booking. In the session, 1,743 of 6,127 real frames were late (28 %).
- Nothing moved the frame on to the slot it actually showed at. Generated frames are placed at their own slot, with `lead + line.off`.
- So a late real frame between two correctly placed generated frames shows the world where it was a period or more earlier. The world steps back, then forward, and the eye fuses this into a double image.

**Fix.**
- `slot_replace_` now records, per eye:
  - the play transform O;
  - the frame step;
  - the walk and turn spans and offsets;
  - the original view pose.
- The record travels with the pending frame.
- When the frame thread shows a real frame at `d > reserved + T/2`, it recomputes each projection view as `O⁻¹ L(lead)⁻¹ O · original`, with `lead = d − reserved`. L is built the same way as the generated-frame path builds it (`sw_turn_split` of `step.power_at(share(off+lead, span))`).
- This is pose data only, with no GPU work.
- Status: `slots.late_moved`.

**Lab.**
- `LAB_LATE_EVERY=N` with `LAB_LATE_PERIODS=p` makes every Nth real frame finish p periods after its forecast.
- The lab now observes real frames when they are shown, at the display time they are shown for. Before, it observed them at the booked time, which hid the bug.
- A/B at 120 Hz, 16 ms frames, every 11th frame 3.5 periods late:

  | Correction | Turn error p99 | Place error p99 |
  |---|---|---|
  | Off | 2.8–3.0° | 47–50 mm |
  | On | 0.10° | 9 mm |

- `LAB_NO_LATE_MOVE` turns the correction off for A/B runs.

**Holes after a late frame (review finding).** A hole repeats the last real frame. Without a re-place it repeated the reserved-slot poses, so the world stepped back again. A repeated real frame is now re-placed for the slot it repeats into (`lead = d − its slot`; status `slots.hole_moved`). A generated frame that becomes the repeat clears the stored record, so a stale correction is never applied to it.

**Not changed.**
- The walk and turn lines are still fitted to booked times. That slope bias is small next to the lead error.
- The views' positions change with the walk. Compositors without a depth layer reproject rotation only, so the walk part of a late frame is corrected only by this re-place (no other path covers it). The headset run has to confirm walking no longer doubles.

## 2. The wheel closes: the game sees its button released

**Evidence.**
- The game saw the wheel's held LB on 24 of 197 frames where the mod asked for it (`lb_published` / `lb_inputs`). In v1657 the figure was 1768 of 1768, and in v1659 477 of 477.
- The wheel rejection reason was 2 every time: the game committed while the mod's lease was open.
- The slot-mode leave held the Present at most 20 ms (`leave_us_max`), so the 250 ms stale-pad rule is excluded.

**Mechanism.**
- One Present without controller input is enough. `sample_input` resets input and returns early when continuity, views or should-render are not usable, or the action set is inactive.
- One such Present cancels `XWheelOwner` (it re-arms only on release).
- PadComposer then masks the held buttons as a "fresh activation".
- Neither recovers while the button stays held.
- The lab's slot-mode transitions never drop input (`input_skips` stays 0 in `LAB_MENU` rows). The trigger is therefore specific to the SteamVR runtime and not yet identified.

**Fix (general, in the shared input path).**
- `sample_input` wraps the raw sampler. The kept copy is the raw sample, taken right after a good one, before the Present post-processes `controller_input` (review finding). The pose tick is carried with the poses.
- When a Present has no active input but the session is focused and controls are enabled, the last good input (buttons, sticks, grips, aims, velocities, active and tracked masks) is kept for up to 100 ms.
- A real focus loss or disabled controls still clear input at once. Virtual Desktop crashed when we synced out of focus.
- Status: `input_skips` = [disabled, not focused, views invalid, should_render false, continuity other, of those in slot mode, Presents without active input, carried]. The next headset run names the trigger.

**Second candidate (review finding).** A grip first read as held while `gameplay` is false becomes a 120 ms LB tap in PadComposer, which matches "opens, then closes at once". The input carry does not cover it. Status `pad_diag` = [held grip blocked by fresh activation, held grip blocked by leaving a menu, grip down as a menu tap, grip down held] tells the two apart in the next run.

## 3. The crash: an unfilled record in a physics job

**Evidence (minidump and disassembly, Steam exe).**
- The fault is `mov rcx,[rdx+8]` at Dishonored2.exe+0xd21993 with rdx = 0. It is inside job 0xd21570, reached through the hooked hknp step.
- The job walks the 16-byte records `{key, item*}` at its +0x30 and the groups `{start,count}` at its +0x40.
- These records are built by the previous job, 0xd20d30 (`this`, ctx). Its build pass (phase dword `this+0x20` = 0, set to 1 at 0xd212da) counting-sorts items into `[this+0x28]+0x50` (count +0x58) and the groups into +0x60/+0x68.
- The consumer is the same object through its +0x20 interface.
- The dump holds 471 counted records. Record 0 is `{0,0}`: an item was counted but never filled.
- The engine itself skips an item whose +8 is null (0xd21997 `test rcx,rcx; je`).
- The pacing work never touched physics. This is a latent game or physics-state bug that the choke exposed after mod grabs and yanks.

**Fix.**
- `PhysicsRecordGuard` (src/physics_record_guard.hpp) hooks 0xd20d30.
- It is pinned by four byte sequences: the prologue, the phase store, the fill code and the consume code.
- After a build pass, in every group (`+0x60/+0x68`, bounded by the capacity `+0x5c & 0x3fffffff`, not `+0x58`), a record is invalid when its item is null or no longer carries the record's key (`[item] != key`). The array is never cleared, so an unfilled slot usually holds last step's stale record.
- An invalid record points at a static zeroed item, which the engine's own tests skip (+8 at 0xd21997, +0x2c, +0x6c), and takes the key of a valid record of its group. The consumer takes the group's bucket from the first record after sorting by key (0xd21834), so a key of 0 would send the whole group to bucket 0.
- Counts, groups and sizes are unchanged. No compaction is done.
- Status: `physics_records` = [installed, builds, patched].
- Unit check: `tests/physics_record_guard_check.cpp`.

**Open.**
- Why the counted item was not filled. Likely the item list changed between the count pass and the fill pass.
- Whether other readers of these records read item fields beyond +8. A zeroed item reads as nulls and zeros.

## Not addressed here

- Flat cutscenes: no in-engine cutscene played in this session (3 Bink videos only), so `cutscene.last_fallback` has no data yet.

## Review

Fable 5.2 reviewed the design and code on 2026-12-08 and verified the formulas and ABI by disassembly. Its findings and what was done:

- Hole after a late frame stepped the world back: fixed (repeat re-place).
- Lab observed the applied lead even when no move happened: fixed.
- Input carry replayed post-processed fields and lost the pose tick: fixed (raw snapshot, tick carried).
- PadComposer tap as a second wheel cause: diagnostics added (`pad_diag`).
- Guard: wrong bound, key 0 rerouting the group, stale non-null items: all fixed.
- Not done: logging the bucket-table sum against `+0x58` (the likely root cause of the unfilled record). The guard counts patches (`physics_records`), which shows whether it fires.
