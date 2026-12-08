# v1688: missed refreshes (the offset frames) and the closing wheel (2026-12-08)

The user played v1687 on SteamVR (Steam Link, 120 Hz) and reported:
- frames still "delivered off place": a double image when moving;
- the power/weapon wheel still opening for a moment, then closing.

Evidence comes from `slot-trace.csv` and that session's `xr-live-status.json`. The trace file is appended across sessions: it holds 8 segments (22,543 frame-thread Ends) over about 5.4 h, and the v1687 session is the last one (4,459 Ends, 26.0 % misses). Every segment shows the same pattern (18-33 % misses, median End gap 10.1-10.6 ms).

## 1. Offset frames: the frame loop was slower than the display

**What the trace shows.**
- In 24.7 % of consecutive Ends, the runtime's display time stepped by 2 refreshes instead of 1. About one refresh in five got no new frame. The late frame was presumably shown a refresh after the time it was placed for (inferred from the display-time step, not measured).
- SteamVR has a sharp deadline. An End completing 50 ms or more before its display time is shown on time 100 % of the time. One completing under about 47 ms before misses 85-99 % of the time. On Steam Link the display time includes about 47 ms of stream latency.
- The lead (display time minus End completion) falls by about 2 ms per End until one misses. The miss resets the phase, and the cycle repeats: a sawtooth with 3-4 hits per miss.

**Cause.**
- The slot loop keeps two Ends at least 3/4 of a period apart. It measured this from the previous End's *completion*.
- The End step costs 3.6 ms on average (status `end_us`: the overlay release, `xrBeginFrame` and `xrEndFrame` together; the new `end_split_us` separates the call itself). So End completions were at least 6.25 + 3.6 ≈ 9.9 ms apart, longer than the 8.33 ms refresh.
- The loop therefore ran at about 100 Hz against a 120 Hz display, and drifted through the deadline every 3-4 frames.
- The lab never saw it: its End cost was 1-2 ms, under the 2.1 ms (0.25 T) at which this rule breaks.
- The mod's own counters missed it too. A skipped refresh is not a loop iteration, so it counted as neither a hole nor a late frame.

**Fix.**
- The spacing is measured from the `xrEndFrame` call (`sl_end_call_`), with a 0.2 ms margin for the call's own jitter. End starts are then one period apart whatever the End costs.
- After an End longer than about 6 ms, the next End also waits until T/4 after its completion, so two Ends never complete in one compositor frame (status `close_ends` counts completions under T/2 apart).
- Status `slots.skipped_refreshes` counts display steps of 2-3 periods, so the next session shows the miss rate directly.

**Lab.** `tests/spacewarp_variable_xr_check.cpp`, `slots 120 12`:
- **New knobs:**
  - `LAB_STEAM_END_MS` sets the mean End cost (headset: 3.6 ms).
  - `LAB_DEADLINE=f` makes an End completing more than f periods after its slot opened show a refresh later, and the next wait skip that refresh. The truth check measures that frame at the time it is actually shown.
  - `LAB_OLD_SPACING` restores the old rule for A/B runs.
- **Old rule** (End 3.6 ms, deadline 0.9 T): 353 of 1,428 Ends missed (headset: 24.7 %). The existing checks fail: real fps 67 against 76, and 89 % shown in the reserved slot.
- **New rule:** 58 of 1,710 missed, which are the modelled 2 % SteamVR stalls of 10-60 ms. The fps and reserved-slot checks pass. 732 real frames were shown instead of 514.
- **Full `slots` set:** passes, as do the menu, throttle and late rows.

**Also added to the truth lab.**
- **Both eyes:** a frame whose eyes disagree by more than 1° is counted. None was found, including after generation failures; the pool path drops a half-drawn frame.
- **A moving head** (`LAB_HEAD=deg`, a 0.7 Hz yaw). The lab's stand-in game now draws with the head's orientation. Before, it drew without it, which made every frame look wrong with a moving head. With the head moving, frame placement stays correct.

**Tried and removed: a learned deadline.**
- The design: learn the runtime's deadline lead from its skipped display times, stop waiting for frames in time for the End to make it, and place an End expected to miss for the next refresh.
- On the headset trace it learned the deadline in 3 s (49.6 ms with margin).
- In the lab, after the spacing fix it changed nothing measurable: 54-58 misses either way, and frame-to-frame jump p99 1.3-2.1° without it against 2.2-2.7° with it. The misses left are unpredictable End stalls. Removed.

## 2. The wheel: a held LB blocked by "leaving a menu"

**Evidence (v1687 status).**
- `pad_diag` [0,6,0,6]: six wheel opens, each a grip-held LB begun in gameplay ([3]), each later blocked by "leaving a menu" ([1]).
- `lb_published` 24 of `wheel_frames` 188, and `wheel_reject_why[2]` 6.

**Cause.**
- X/A opens the wheel by holding a synthetic LB (`input.left_grip=1`).
- The game's logic leaves gameplay while the wheel opens (wheel logic 256). PadComposer treated the return to gameplay (`gameplay && !previous_gameplay_`) as leaving a menu and blocked every held input until release, the wheel's own LB included.
- The game saw LB released and closed the wheel.

**Fix.**
- Leaving a menu no longer blocks a shoulder hold that began in gameplay and has been held since (`shoulder_held_ && !shoulder_tap_`). It was never a menu press leaking into gameplay.
- A grip squeezed inside a menu (a tap) is still blocked until release. A fresh activation still blocks everything.
- Check: `tests/controller_input_check.cpp`, in which the wheel's LB holds through gameplay→menu→gameplay→menu, and a menu-begun grip stays blocked.

**Diagnostics.** Status `pad_stale_releases` counts the bridge's 250 ms stale-pad neutralisations. `wheel_logic_seq` lists the logic values seen while X/A holds the wheel (-1 = released). The next session confirms the flicker.

## Review

Fable 5.2 reviewed the design and the diff on 2026-12-08 against the trace and the code.
- **Spacing: correct.** `sl_end_call_` is stamped right before `xrEndFrame`, and other callers fall back to the completion time. Three changes, all done:
  - The End cost is split in status (`end_split_us`): if most of it comes before the call, the sawtooth survives.
  - A floor of T/4 after the last completion.
  - A duplicate reset at slot entry removed.
- **PadComposer: correct, no leak.** Physical grips are zeroed upstream in gameplay, so only the wheel's LB and the block/choke grips can be exempt. Watch item: an X/A wheel hold that starts while logic is not gameplay is still a 120 ms tap (`pad_diag[2]`, 0 this session).
- **Diagnosis: holds, with corrections taken into this note.**
  - The trace holds several sessions.
  - The miss rate per refresh is about 1 in 5.
  - 22 % of misses are back-to-back, and 15 % have a lead under 40 ms: sustained stalls that the spacing does not remove.
  - The headset's End cost is bimodal (about 0.6 and about 4 ms, plus about 4 % at 16-17 ms). The lab's is uniform.
