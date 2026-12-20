# Menu-chain freeze: implementation and lab report (v1784 candidate, 2026-12-19)

This implements the freeze fix planned in
[`POST-1739-ITEM-FREEZE-AND-HOLSTER-ICON-2026-12-19.md`](POST-1739-ITEM-FREEZE-AND-HOLSTER-ICON-2026-12-19.md)
(§2, §5.1). The user asked to build the menu freeze fix as well; the holster gun-icon fix is in
[`HOLSTER-ICON-FIX-2026-12-19.md`](HOLSTER-ICON-FIX-2026-12-19.md). Both are in the combined
candidate `build/d2vr_render_probe_v1784_candidate.dll`.

**No headset or game session was run.** The results below are code, host checks and a replay
simulation of the logged wheel sequence.

## 1. Root cause (established by the v1783 session)

1. `2a02f9c` (v1693, shipped in v1739) added a 3 s timer that destroys the three menu-only chains
   (`settings panel`, `controls card`, `menu panel surface`) when unused, then recreates them when a
   menu shows.
2. `present()` passes `menus_idle = gameplay && world_scene && !settings_.open() &&
   !settings_.gameplay_panel_open() && !guide_open_`. During the power wheel `gameplay=false`
   (logic mask 256), so `menus_idle=false`; `sleep_menu_chains_` woke **all three** asleep chains and
   `prepare_overlays()` immediately recreated them, although the wheel never acquires them.
3. `d.woke` (not `used`) armed the timer. The first gameplay frame at `woke + 3000 ms` called
   `drain_gpu_for_surface()` + `destroy_overlay_chain()` for each chain. All 8 cycles in the
   session produced a one-frame 785–792 ms `present()` block; roughly **390 ms per non-final chain**
   sits after the preceding destroy, consistent with a drain-after-destroy stall.
4. The timer was obsolete in this session: `gen_stores_on_()` was true (`own-device` stores, no
   generated-frame pools), `slot_gen_chains` absent, 13 live chains, no create refusal. It only
   has a rationale under real swapchain pressure.
5. Secondary defect: `sleep_menu_chains_` cleared `*d.chain` and set `d.asleep=true` **outside**
   its `try/catch`; a drain/destroy throw still marked the chain asleep and leaked the runtime
   handle.

## 2. Implemented fix

### 2.1 No pre-emptive timer by default

- `src/menu_chain_policy.hpp` (new, pure, testable): `needed()` decides a menu surface from the
  frame's actual state (settings open, gameplay panel, guide, `!world_scene`, legacy hold-Y);
  `timer_sleep_due()` is the old 3 s rule, used only when the knob is on; `wake_on_frame()` gives
  old wake-all behavior for timer mode and need-based wake for the default; `give_way_allowed()`
  defines the on-demand retirement rule.
- `src/game_xr.hpp`: `inline static bool menu_chain_sleep=false;` (default off).
- `src/dxgi_probe.cpp`: `build/menu-sleep` sets `menu_chain_sleep=true` — the A/B knob that restores
  the v1693 timer.
- `sleep_menu_chains_()` now:
  - skips all pre-emptive destruction unless `menu_chain_sleep` is on;
  - wakes a chain retired on demand only when its own surface is needed (not on every wheel open);
  - in timer mode retains the old timer and wake-all behavior for A/B;
  - updates `*d.chain`, `d.asleep` and `dormant_sleeps_` only **after** a successful destroy;
    failures increment `dormant_sleep_failures_` and leave the handle live for retry.

Default session flow: the three menu chains are created once at session start and stay live.
A wheel open/close performs **zero creates and zero destroys** for them; no 3 s fuse is armed.

### 2.2 On-demand give-way on a real swapchain-limit refusal

- `create_overlay_chain()` on `XR_ERROR_LIMIT_REACHED` calls `give_way_idle_menu_chain_()` once and
  retries the create once. Give-way runs only on the **Present/owner thread** (the menu-chain owner;
  the thread id is recorded at construction and in `present()`), so the presenter/reserved-slot thread cannot race
  `dormant_`, and never while a frame is open (`frame_open_`; SteamVR forbids create/destroy between
  Begin and End). A create refused on another thread or inside a frame keeps its existing fallback.
- A chain is eligible only if it is a menu-only chain that:
  - is not the chain being created;
  - is not in flight (queued/repeated/generated frame still names it);
  - is not asleep and has a valid handle;
  - is not needed by the current frame (`needed()` — so an open settings panel, guide, pause menu
    band, or legacy hold-Y settings chain is never taken);
  - was not acquired in the last 500 ms.
- Retirement is logged (`swapchain give-way: retired <chain> for <create>`), timed
  (`menu_give_way_ms_max_`), drained and destroyed outside a frame. If the retry still fails,
  `menu_give_way_retry_failures_` increments and the existing generated-pool give-way still applies.
- A chain that was never acquired (`used==0`) skips the GPU drain before destroy: no image of ours
  is in flight on it. A chain used by an earlier menu still drains; timer mode keeps the old drain
  for A/B.
- A retired chain wakes and is recreated by `prepare_overlays()` when its surface is next needed.

This preserves the v1693 goal for low-limit runtimes/pool modes without a periodic timer.

### 2.3 Always-on status ledger

`GameXr::menu_chains_json_()` is serialized as `menu_chains` in `xr-live-status.json`:

```json
{"timer_sleep":0,"build_knob":"build/menu-sleep","sleeps":0,"sleep_failures":0,"sleep_ms_max":0,
 "give_ways":0,"give_way_failures":0,"give_way_retry_failures":0,"give_way_ms_max":0,
 "asleep":[0,0,0],"used_age_ms":[-1,-1,-1],"overlay_chains":11,"eye_chains":2,"total_chains":13,
 "gen_stores":1,"pools":0,"pool_cap":4,"pool_trims":0}
```

(The old `menu_sleeps` only appeared inside `slot_json_`.) `frame_hardening.chain_creates` /
`chain_destroys` remain; a give-way also emits an `xr-recoveries.log` line.

## 3. Lab results

| Check | Result |
|---|---|
| `tests/menu_chain_policy_check.cpp` (pure policy + 8-wheel replay) | **pass** |
| `tests/menu_chain_sleep_check.py` (wiring pins: default timer off, `build/menu-sleep`, sleep-after-destroy ordering, retry-once give-way, need-based wake, status fields) | **pass** |
| `tests/menu_chain_xr_check.cpp` — **real GameXr + simulated OpenXR runtime** (default wheel >3 s + 7 cycles; `build/menu-sleep` A/B; on-demand give-way at a live swapchain limit; settings wake/layer) | **pass** (harness, clang-cl `/W4 /WX`, wine) |
| `tests/presenter_hitch_check.py` | **pass** |
| `tests/holster_hint_check.cpp`, `tests/holster_rig_check.cpp` | **pass** |
| `tests/slot_icon_check.cpp` | **pass** (clang-cl/wine) |
| Full `src/dxgi_probe.cpp` compile (clang-cl 23.1.3, xwin/lld, `/W0`) + link | **success** |

Combined candidate with the holster fix:
`build/d2vr_render_probe_v1784_candidate.dll`
(sha256 `9939c1e46261d6d59eb2b859b7141adbfa2a9799eb460ebf698b7064795992f4`), built
clang-cl `/W0` + lld-link on Linux; it contains `menu_chains` and `swapchain give-way` strings.
Windows MSVC release build remains required before shipping.

### Replay simulation (same wheel sequence as the session)

Model: 13 live chains (2 eye + 8 overlays + 3 menu), limit 16; 8 repetitions of
gameplay 1 s → wheel open 1 s (`menus_idle=false`) → close/gameplay 1 s + 3 s:

| Policy | Creates | Destroys | Live at end |
|---|---:|---:|---:|
| v1784 default (no timer) | **0** | **0** | 13 |
| `build/menu-sleep` (old timer) | 21 | 24 | 10 (3 asleep) |

The old timer produces the create/destroy churn that matched the session's 8 create/sleep cycles
and 8 stall frames.

### Game simulation (`tests/menu_chain_xr_check.cpp`)

Drives the real `GameXr::present` against the simulated OpenXR runtime (no headset, 64×64 eye/source
textures, WARP), using a live-swapchain limit added to `src/simulated_xr.hpp`
(`control.live_chain_limit` / `chain_limit_refusals`). Results from the harness run:

- **Default:** wheel held >3 s, then close + gameplay, then 7 quick open/close cycles:
  `cycle creates=0 destroys=0`; `menu_chains` shows `timer_sleep=0, sleeps=0, give_ways=0,
  asleep=[0,0,0]`; `chain_ops_in_frame=0`; protocol errors 0. (The world-UI chain was warmed before
  the baseline; it is not a menu chain.)
- **`build/menu-sleep` A/B:** first gameplay frame destroys all three (`sleeps=3, asleep=[1,1,1]`);
  a wheel open wakes/recreates all three (`asleep=[0,0,0]`); after 3.1 s with the wheel open the
  first gameplay frame destroys them again (`sleeps=6, destroys=6, asleep=[1,1,1]`) — the old freeze
  cycle reproduced exactly.
- **On-demand give-way at a live limit:** with `live_chain_limit = current live chains`, creating the
  world-UI chain is refused, retires settings (idle/not needed), retries successfully:
  `give_ways=1, give_way_failures=0, give_way_retry_failures=0, asleep=[1,0,0]`, live count
  unchanged. Opening VR Settings wakes settings, hits the limit again, retires controls, retries
  and draws the settings panel: `give_ways=2, asleep=[0,1,0]`, `settings_world_layers=1`, live count
  unchanged, `chain_ops_in_frame=0`.
- The simulator runs with `gen_stores=0, pools=4` (it does not model own-device stores); the menu
  policy path is identical, and the session's own-device state is covered by the policy replay and
  the code path (`timer_sleep=0` regardless of `gen_stores`).

### Caveats

- The repository-wide `run_build_cmd.py` still has pre-existing dirty-tree clang failures unrelated
  to this change. `xr_frame_hardening_check` also has a pre-existing stale pin
  (`xrEndFrame(session_,&end);XR_FAILED` is not in the baseline/current source) — not caused by
  this change.
- No headset run; the on-demand give-way path was exercised by policy tests, not under a real
  `XR_ERROR_LIMIT_REACHED`.
- Default keeps three extra menu chains live (13 total in the session; the prior session ran
  under the limit and had no refusals). On a lower-limit runtime, give-way retires idle menu
  chains on demand; if that is still insufficient, generated-frame pools give way as before.
- `build/menu-sleep` intentionally restores the old freeze for A/B and should not ship enabled.
- The menu band/tutorial/settings surface creation still happens eagerly at session start; only
  destruction/wake policy changed.

## 4. Retest matrix (headset)

| Test | Pass condition |
|---|---|
| Default, native stereo, diagnostics off: wheel open/close 8–10× (some open >3 s; close at the 3 s mark once) | No freeze; `menu_chains.timer_sleep=0`, `sleeps=0`, `give_ways=0`; `frame_hardening.chain_creates/destroys` show no menu-chain churn during gameplay/wheel; no `Destroy idle` lines in `xr-recoveries.log`; `xr-frame-timing` (one diagnostic run) has no >100 ms `present()` near wheel close |
| `build/menu-sleep` A/B on the same sequence | `menu_chains.timer_sleep=1`; `sleeps`/`Destroy idle` at wake+3 s reproduce; the old ~790 ms stall returns (confirms A/B and that default disabled it) |
| Pause menu, VR settings, guide/controls page, cutscene/theater, notes | All surfaces appear; chains are present; no create refusal or missing panel; `give_way_retry_failures=0` |
| Low-limit / pool modes: Spacewarp E + Auto with SteamVR own-device stores; `build/slot-gen-chains`; any runtime with a low swapchain limit | No `XR_ERROR_LIMIT_REACHED` loop; if a give-way happened, `menu_chains.give_ways` > 0 with one `swapchain give-way` line; the surface returns next time it is needed; retry failures 0 |
| Windows MSVC release build | Builds and behaves the same; this candidate is clang-cl only |

## 5. Files changed

- `src/menu_chain_policy.hpp` (new)
- `src/game_xr.hpp` — build knob, `DormantChain::kind`, need-based wake, default timer off, no-sleep
  default, on-demand give-way, `menu_chains_json_()`, `world_scene_live_`
- `src/dxgi_probe.cpp` — `build/menu-sleep` initialization, `menu_chains` status field
- `tests/menu_chain_policy_check.cpp` (new) and `tests/menu_chain_sleep_check.py` (new)
- `tools/build-msvc.cmd` — runs both new checks
- `artifacts/...` and prior research docs unchanged in meaning; see `docs/VR-v1783-RELEASE.md` update
