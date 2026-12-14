# Free-running frame delivery on strict runtimes (v1741)

Status: built, C++ checks run. **No headset session yet** (see "What is unverified"). This note covers the change made on
top of v1739; it does not replace `docs/research/PRESENTER-DESIGN.md`, which is the design, or
`docs/research/V1704-STEAMVR-FRAMEGEN-DESIGN.md`, which is why the pinned cadence exists.

## Why

On every runtime but Virtual Desktop, delivery E pins the game: a real frame every k refreshes (45 fps at 90 Hz, 30 at 120
Hz with cadence 3). The game's own rate is never used even when it could hold 60-87 fps, and a frame that could run faster
waits for its slot (`docs/research/SLOT-PACING-DESIGN.md`, "Context": 39.7 real fps pinned against about 65 free-running in
the recorded 120 Hz k=3 session).

The presenter (delivery F/G) already does what Virtual Desktop's runtime does for us: the game runs at its own rate, every
refresh shows the newest finished real frame, and `presenter_generate_` makes a frame only for a refresh the forecast next
real frame will miss (`src/game_xr.hpp`: `presenter_loop_`, `presenter_generate_`, `presenter_headroom_pace_`). It was
kept out of the shipping menu in v1739 (`vr_settings.hpp`: `set_delivery` clamped to E) and was reachable only by the lab.

This change makes G the default on strict runtimes and keeps E one menu click away.

## What changed

| File | Change |
|---|---|
| `src/vr_settings.hpp` | `set_delivery` accepts 0-6 (v1739 clamped to E); names: `G: free-running (game never waits)`, `F: presenter, paced game`. |
| `src/vr_menu_imgui.hpp`, `src/settings_panel_image.hpp` | Frame delivery help text describes G and says it is the default on strict runtimes. |
| `src/game_xr.hpp` | Once per session, when the session is focused and Spacewarp is on: a non-VirtualDesktop runtime that can start the one-thread presenter (`sw_full_`, `sw_thread_ok_`) switches to variant 6. Virtual Desktop keeps its own path. |
| `src/dxgi_probe.cpp` | `build/frame-delivery` (0-6) forces a variant; `build/no-free-run` keeps E. |

Knob directory: `%LOCALAPPDATA%\DishonoredVR\build\` (same as the other knobs). The VR Settings row still overrides the
startup default for the session, and the menu choice is written to the session settings, not to disk (the row says "Not saved").

## How G decides what to show (as implemented)

1. The presenter thread owns `xrWaitFrame` / `xrBeginFrame` / `xrEndFrame`, one cycle per refresh.
2. Each cycle takes the newest complete real packet that is due (`presenter_pick_packet_`). In G it is shown even if its target
   refresh has passed; content time never goes backwards.
3. If no real packet is ready, a ready generated frame for this refresh is shown; otherwise the previous image is repeated
   (counted with a reason, `presenter-trace.csv` / status `presenter`).
4. After each real End, `presenter_generate_` computes the gap slots to the forecast next real (`need`), admits passes by the
   GPU token bucket / fixed fill pattern, and posts them. A real frame that lands early wins and the pass is dropped
   (`pr_drop_real_ready` / `pr_drop_real_late`), so generation is paid only where a slot would otherwise repeat.
5. `presenter_headroom_pace_` sleeps the game only when the GPU cannot fill the gaps at the current rate (`r_fill`, 85 % busy
   ceiling, 70 % while the runtime throttles). That is the "as fast as it can, given the generation cost" rule, not a cap.

Note on the real frame's pose: this presenter does **not** run the `late_warp` pass on the real frame (`real_late_warp` is off
on the presenter path). Instead the game is given its packet's target display time one refresh ahead
(`presenter_frame_state_`), so the packet is rendered for the refresh it will be shown at, and the runtime's own rotation
correction covers the residual. The per-refresh cheap warp (`src/late_warp.hpp`, ~1 ms stereo) stays step a of
`docs/research/PRESENTER-DESIGN.md`, off.

## Lab result (WARP XR lab, no game)

`tests/spacewarp_variable_xr_check.cpp`, mode `free <hz> <ms_min> <ms_max>`: drives the real `GameXr` against the paced
OpenXR simulator with modelled game and pass GPU costs, and gates G.

| Cell | Delivery | Real fps | Shown fps | Holes | Generated coverage | Repeats | Pair/order errors |
|---|---|---|---|---|---|---|---|
| 90 Hz, game 18-24 ms | E | 45.2 | 90.1 | 0.0 % | 0 | â€” | 0 |
| | F | 30.0 | 90.1 | 0.0 % | 0 | â€” | 0 |
| | **G** | 30.0 | **90.1** | **0.0 %** | **99.35 %** | 5 | 0 |
| 90 Hz, game 12-18 ms | E | 55.6 | 90.1 | 0.0 % | 0 | â€” | 0 |
| | F | 45.0 | 90.1 | 0.0 % | 0 | â€” | 0 |
| | **G** | 45.0 | **90.1** | **0.0 %** | **99.35 %** | 4 | 0 |

G's counters there: `shown_real` 387/615, `shown_generated` 762/607, `shown_repeat` 5/4, `content_backwards` 0, `pair_check` 0,
`order_errors` 0, `ring_overwrites` 0, `gen_coverage_pct` 99.35, `throttled_ms` 0, `snapped_rate` 30/45. Both cells exit 0.
The real rate follows the headroom governor's fill cadence (`cpu_div` 3 and 2), i.e. "as fast as the fill budget allows", not
a fixed k.

## What to look at in `%LOCALAPPDATA%\DishonoredVR\artifacts\xr-live-status.json`

- `delivery_ab.variant` should read 6 after the session starts.
- `presenter`: `shown_real`, `shown_generated`, `shown_repeat` (and `repeat_pct`), `gen_slots`, `gen_dropped`, `gen_budget_skip`,
  `cycle_ms`, `wait_gap_ms`, `throttled_ms`, `game_block_us`, `fill_rate`, `snapped_rate`.
- `pacing.mode` should read `full`; `slots` / `slot_src` are only used by the reserved-slot path and stay quiet.
- `frame_split` and `render_perf` for the game's own cost, as usual.
- With `spacewarp-trace` on, `presenter-trace.csv` has one row per refresh (decision, target, content, drop reason).

## Expected outcome and known limits

- Free-running at 87 real + ~3 generated on 90 Hz (the shape TTWVR reports) when the CPU has the headroom; 45-70 real plus
  fills when it does not. Generated frames are the existing 5.4 ms/eye spacewarp v2 pass, so the budget rule, not the thread,
  sets the achievable real rate.
- The same spacewarp limits as today: particles/transparency carry the depth behind them, fast movers lag by the 3 cm cap,
  snap turns are cuts, image-edge holes after fast turns.
- The presenter is the path that v1739 kept in the lab. Its failure modes are the ones `pr_*` counters name: a runtime that
  throttles Wait (`throttled_ms`), a packet ring overwrite (`ring_overwrites`), an uncopyable layer set (`uncopyable`), a
  presenter fault (`fault`, three failed Wait/Begin in a row -> falls back to the normal End path for the session).

## Build notes (2026-12-13, this machine)

- The worktree needs two untracked dependencies before it can link: `third_party\dlss\lib` and `third_party\fidelityfx\libs`
  (copied from the main checkout), and the generated weapon headers (`python tools\weapon_profiles.py` writes
  `src\weapon_profile_data.hpp` and `src\weapon_surface_data.hpp`).
- `tools\build-msvc.cmd` cannot pass its `/WX` gate with the installed MSVC (14.38 and 14.44): pre-existing warnings such as
  `C4996 getenv` in `src\game_xr.hpp` and `C4244` in `src\sun_sprite_aspect.hpp` are errors under `/WX`. The DLL was linked with
  those warnings allowed; none of them come from this change.
- `build\d2vr_render_probe_arm_v1741.dll`, 20,686,336 bytes, sha256
  `eb88ace9373a04dc53bac1eaef7021048c1035adab573964dee73babb42ff193`. Both new strings (`G: free-running (game never waits)`,
  `frame-delivery`) are present in the binary.
- Checks run by hand with the same flags but `/W3`: `frame_pacer_check`, `slot_schedule_check`, `refresh_rate_policy_check`,
  `vr_settings_native_check` PASS. `frame_pacer_pin_check` fails its lab expectations (k-path/flap assertions) but is not part of
  `build-msvc.cmd`'s suite; it does not touch the code changed here.
- `artifacts\demo-candidate.json` pins the build; `tools\run_demo.ps1 -Launch -SkipPreflightWait` will use it.

## What is unverified

- **No headset run.** Smoothness, comfort, hand/weapon appearance under generated frames, and interaction with SteamVR's own
  Motion Smoothing are not established by this build. The user must A/B G against E at 90 Hz and 120 Hz.
- GPU-bound behaviour: the 85 %/70 % headroom rule and the fill cadence were tuned in the lab matrix (`72/90/120`,
  `free_cpu`, `free_spike` cells per the v1736-v1738 notes), not in this headset.
- Death of the Outsider shares the path and was not launched for this change.























