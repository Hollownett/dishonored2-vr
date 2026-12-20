# VR v1784 test release: menu-chain freeze and holster gun-icon fixes

> **Superseded by v1785:** a tester saw a yellow (gold inside) holster icon obstruction return
> after ~20 minutes. The residual guard gap was reproduced in the GameXr sim and tightened in the
> v1785 candidate; see [`VR-v1785-RELEASE.md`](VR-v1785-RELEASE.md) and
> [`research/HOLSTER-ICON-YELLOW-2026-12-19.md`](research/HOLSTER-ICON-YELLOW-2026-12-19.md).
> This v1784 note is kept for history.

Dishonored 2 **v1784** test candidate (D2 only) · Death of the Outsider **v145976** unchanged ·
launcher **v1784**

This is a pre-release test candidate built from the dirty `7f283bf` tree plus the v1783 guard
changes and the two v1784 fixes. **It is not headset-tested and not a Windows MSVC build.**

## Archive contents

- `DishonoredVRLauncher.exe` — launcher v1784; embeds the D2 v1784 candidate and the unchanged
  DOTO v145976 build (logs: `Embedding d2vr_render_probe_arm_v1784.dll from
  repair-v1784-test-candidate.json`, `Embedding d2vr_render_probe_arm_v145976.dll from
  repair-v145976-test-candidate.json`).
- `d2vr-v1784-dll.zip` — D2 v1784 DLL, manifest, notices and this release note.
- `d2vr-doto-v145976-dll.zip` — unchanged DOTO v145976 release build (copied from the prior release).
- `VR-v1784-RELEASE.md` — these test notes.
- `release.json`, `SHA256SUMS.txt` — metadata and hashes.

This test archive is launcher-focused and intentionally minimal: no Linux package is included.

## Fix 1 — menu-chain freeze (post-1739 item-interaction freeze)

**Cause:** the v1693 3 s timer slept the three menu-only swapchains (`settings panel`, `controls
card`, `menu panel surface`). A power-wheel open sets `gameplay=false` → `menus_idle=false`, which
woke and recreated all three chains even though the wheel never acquired them; the first gameplay
frame 3 s later destroyed them. All 8 cycles in the v1783 session stalled `present()` for
785–792 ms (drain-after-destroy), and the timer was obsolete with own-device stores.

**Fix:**

- The pre-emptive timer is **off by default**; menu chains stay live, so wheel open/close does no
  menu-chain creates or destroys and arms no 3 s fuse.
- On a real `XR_ERROR_LIMIT_REACHED`, `create_overlay_chain` retires **one** idle menu-only chain
  (not needed this frame, not in flight, not acquired in the last 500 ms, never the target) and
  retries once. It runs only on the Present/owner thread and never inside an open frame; a
  never-acquired chain skips the GPU drain. If the retry fails, the existing generated-pool
  give-way applies.
- A retired chain wakes/recreates only when its own surface is needed.
- `sleep_menu_chains_` now updates handle/asleep/count only after a successful destroy.
- `build/menu-sleep` restores the old timer for A/B (do not enable for normal play).
- Always-on status `menu_chains`: `timer_sleep`, `sleeps`, `sleep_failures`, `give_ways`,
  `give_way_failures`, `give_way_retry_failures`, timings, `asleep`, `used_age_ms`, live chain
  counts, `gen_stores`, pools. Give-aways log `swapchain give-way: retired …`.

**Checks:** `tests/menu_chain_xr_check.cpp` runs real `GameXr` + simulated OpenXR:

- default, wheel held >3 s + 7 quick cycles: `creates=0 destroys=0`, `timer_sleep=0 sleeps=0
  give_ways=0 asleep=[0,0,0]`;
- `build/menu-sleep` A/B: first gameplay destroys 3; wheel wakes/recreates 3; 3.1 s later first
  gameplay destroys 3 again (`sleeps=6 destroys=6`) — old freeze cycle reproduced;
- live swapchain limit: world-UI create retires settings and succeeds; opening VR Settings wakes
  settings, retires controls, retries and draws the settings layer (`give_ways=2`,
  `settings_world_layers=1`, live count unchanged, no chain ops inside a frame).

The actual ~790 ms stall duration is from the session logs; the simulator's destroy is cheap and
does not model runtime drain latency. The sim proves the chain churn that caused it is gone.

## Fix 2 — holster mod-only gun icon

**Cause:** the hip gun icon is mod-only (`slot_icon.hpp` → `holster_layer`). The v1739 layer had no
range, epoch, hand/place or content guards at all, so a near-eye mapping drew the 7–8 cm quad huge
and opaque in front of the view (the user's v1739 screenshot artifact is ~50–55° wide; a near-eye
0.083 m hint reproduces that at 51.7°). v1783 added only a 0.20–2.0 m guard, so an eye-level hint at
0.72 m still passed; hints mixed the solve-frame pelvis (Setup/controls) with the drawn upload
pelvis (publish), and the old root-follow pair compared two readings of the same uploaded root
(always 0), missing a real 359.999 mm solve→upload step on one walking hint frame. Bad/mis-extracted
slot art also had no content guard.

**Fix:**

- Hints are placed on the **drawn** pelvis/chest in controls, Setup and `publish_hints`; the real
  solve→upload root step is exposed and used for the fallback guard.
- `publish_hints` clears the hint when the Setup mapping is older than 120 ms, Setup vs drawn
  pelvis disagrees by >150 mm, or the live root moved >150 mm since Setup.
- `holster_layer` draws only when the hand for that place is tracked and the hint passes
  `hint_near_hand` and `hint_in_body_zone` (hip/pouch below the eyes, Heart chest band), in addition
  to range/epoch/staleness checks. Every rejection is counted and traced in
  `holster_hint_trace` (`drawn`, `dist_mm`, `drop_mm`, `horiz_mm`, `hand_mm`, `why`).
- Slot art is validated against the real game-art extraction: expected sizes and transparent
  backgrounds (`slot_plate` 132², `slot_ring` 136², `slot_heart` 80×100, `slot_gadget` 114²,
  `slot_gun_blueprint` 256²), blueprint mask/bbox sanity, and opaque-corner rejection. Invalid art
  shows no icon at that place instead of foreign/opaque content (`slot_art_rejected`,
  `slot_compose_rejected`).
- `build/legacy-holster` restores the **pre-v1739 unguarded** layer (no range/epoch/hand/zone/content
  guards) for A/B reproduction only.

**Reproduction with the mod's real icons** (extracted read-only from the installed game into
`artifacts/game-art`): `tests/holster_icon_xr_check.cpp` (real `GameXr` + simulated OpenXR):

- **Legacy:** a near-eye hint at `(0, 1.63, -0.08)` = **0.083 m from the head** is drawn as a
  **51.7° / ~5×-magnified opaque quad** (128 px real icon), and a **0.26 m** close front hint is
  drawn too; the 0.72 m eye-level front hint is drawn at `(0, 1.58, -0.72)` for one frame, then
  corrected to the hip `(0.20, 1.00, -0.25)`; a stale hip hint after the head drops to 1.05 m is
  drawn near eye level; bad real art (real full-screen `key_art` as Heart, opaque 256² key-art crop
  as gun blueprint) is composed and drawn (`slot_art_rejected=0`, foreign icon content).
- **Fixed:** the 0.083 m near-eye hint is rejected by the near-field guard (`why:"range"`, min
  0.20 m); the 0.26 m close front hint is rejected by `hint_near_hand` (`why:"hand"`); the 0.72 m
  front hint is rejected (`why:"hand"`, hand 772.9 mm away); the stale hint is rejected
  (`why:"zone"`); bad real art is rejected (`slot_art_rejected=2`, `why:"missing"`, no foreign
  content); the correct hip hint with the real icon is drawn normally.

The exact 359.999 mm body-root frame from the v1783 logs is not re-simulated by a body solver; the
near-eye/close/front/stale/bad-content failures were reproduced via `build/legacy-holster`, and the
drawn-pelvis fix is source/session validated. The v1739 screenshot itself cannot prove which
overlay produced the blob (a reprojection/spacewarp ghost is not excluded); `build/no-holster-hint`
is the on-install A/B for that.

## Verification run

Targeted Linux harness (`tools/linux/run_build_cmd.py`, clang-cl + wine): **13 passed / 0 failed**:

- `holster_icon_xr_check` (real game-art icons + legacy A/B reproduction),
- `menu_chain_xr_check` (wheel, old timer A/B, live-limit give-way),
- `holster_hint_check`, `holster_rig_check`, `slot_icon_check`, `slot_icon_lab` (real icons 6/6;
  bad real art fixed 2/6 vs legacy 6/6),
- `menu_chain_policy_check`, `menu_chain_sleep_check`, `presenter_hitch_check`.

The full repository-wide Linux harness still has pre-existing dirty-tree clang failures unrelated to
these fixes, so `full_required_build_passed` is **false**. A Windows MSVC build and a headset run
remain required before release.

## Suggested headset test

1. Run the launcher; confirm the game-art import and the v1784 candidate are used.
2. **Freeze:** with diagnostics off, open/close the power wheel 8–10× (some >3 s; close once at the
   3 s mark). Expect no freeze, `menu_chains.timer_sleep=0`, `sleeps=0`, `give_ways=0`, no
   `Destroy idle` lines, and no menu-chain churn in `frame_hardening.chain_creates/destroys`.
   Optionally A/B with `build/menu-sleep` (reproduces the old timer; do not ship enabled).
3. **Holster icon:** approach the hip with a gun or empty hand while looking away, walking,
   crouching/standing, after a hitch and after a Blink. Expect no gun icon in front; a correct hip
   icon may appear at the drawn hip. Also watch for any very-close/opaque icon frame (the v1739
   near-eye class): `holster_hint_trace` should show `why:"range"` for <0.20 m or `"hand"`/`"zone"`
   for a misplaced close hint, with no layer drawn. Check `holster_hint_trace` (`drawn:1`,
   `why:"ok"`, small `hand_mm`) and `slot_art_rejected` (0 with valid game art).
   `build/legacy-holster` reproduces the pre-v1739 near-eye/close/front/stale/bad-content cases
   on-headset for A/B; on an old v1739 install, `build/no-holster-hint` is the equivalent hint-off
   A/B.
4. Also check pause menu, VR settings, guide/controls, cutscene and notes still appear, and
   Spacewarp/`build/slot-gen-chains`/low-limit runtimes do not loop on `XR_ERROR_LIMIT_REACHED`.

Research notes in the repository: `docs/research/MENU-CHAIN-FREEZE-FIX-2026-12-19.md`,
`docs/research/HOLSTER-ICON-FIX-2026-12-19.md`,
`docs/research/HOLSTER-ICON-REPRO-2026-12-19.md`,
`docs/research/POST-1739-ITEM-FREEZE-AND-HOLSTER-ICON-2026-12-19.md`.
