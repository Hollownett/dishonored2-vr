# Hip holster hint icon artifact and wheel-close hitch (report 2026-12-18)

> **Follow-up 2026-12-19 — new v1783 session analyzed.** The freezes are now proven to be
> `sleep_menu_chains_` tearing down dormant menu swapchains inside `present()` (commit `2a02f9c`,
> shipped in v1739): the power wheel wakes all three chains, and 3 s later the destroy stalls
> ~390 ms per chain (~790 ms total). The icon report is not proven by the new session's scalars
> (5 hint layers, 0 rejected, closest 722 mm = hip distance), and a real root-follow/guard wiring
> bug was found (the 360 mm solve→upload root step is invisible to `hint_root`). See
> `docs/research/POST-1739-ITEM-FREEZE-AND-HOLSTER-ICON-2026-12-19.md` for evidence and fix plan.

User report: one large light bitmap-like artifact appears for one frame during gameplay.
The user later identified it as the **hip weapon placement icon** — the holster hint
quad drawn by the mod, not the game's fog, a Spacewarp/AFW generated frame or a
runtime-synthesized frame. The same session also stops briefly after a weapon/power
selection closes the power wheel. Both were reported with native stereo (no frame
generation, no AFW), on recent builds, while other users run it without them.

## 1. Holster hint icon covering the view for one frame

The icon path:

1. `holster_frame_update` (controls thread) calls `holster_hint::pick` for each hand.
   The place centre comes from `HolsterRig::centre` on the full-body pelvis/chest, or
   the head-relative fallback when the body solve is stale. The hint is stored in
   world metres.
2. The Setup stashes the per-hand hints with the Setup's XR mapping inputs
   (`head_origin`, `hands.head_anchor`, `hand_centre`). At the render's eye-0 begin,
   `publish_hints` rebuilds the hip/pouch centre on the **drawn** pelvis, optionally
   applies the one-tick body-root step (`hint_root_follow`), maps the point to XR with
   `world_to_xr_controller`, and calls `GameXr::holster_hints`.
3. `GameXr::holster_layer` draws the 128 px slot icon (`slot_icon.hpp`) as a **7 cm**
   (8 cm inside) head-facing quad at that XR point. The quad is a separate OpenXR
   layer, so a wrong centre of only a few centimetres makes the icon enormous.

A hint belongs at the hip/pouch/chest, tens of centimetres from the eye. The
screen-covering icon therefore means the hint centre was in the near field for that
frame. The code now protects that path in three places:

- `holster_hint::hint_in_view_range` requires the centre to be 0.20–2.0 m from the
  head centre. `holster_layer` drops a hint outside that band instead of drawing the
  icon at the face. Status prints `holster_hint_rejected` and
  `holster_hint_closest_mm`.
- Hints remember the pose/reference epoch of the mapping that produced them. A hint
  mapped before a recenter or calibration epoch is not drawn after it
  (`holster_hint_pose_epoch_`, `holster_hint_reference_epoch_`).
- The one-tick body-root shift used to place hip hints is limited to 0.25 m per frame
  (a sprint is well under 0.08 m at 72 Hz). A larger value is discarded and counted as
  `hint_root_rejected`; before, any step under 1 m was accepted, so a bad/teleported
  body frame could move the hip hint by a large fraction of the hip-to-eye distance.

These are display/placement guards: they stop the giant icon and expose whether the
bad centre is really what the user sees. The underlying wrong pelvis/root frame is not
identified without the next status capture. `holster_hint_rejected` returning to 0
while the artifact still appears would mean the icon is not being drawn at a near-field
centre (then the next step is a frame capture of the quad layer itself).

## 2. Wheel-close hitch

Two mod-side candidates were changed:

- `NativeEyeArt` (prompt, objective markers, reticle) and `NoteEyeArt` (note and the
  dual-wield hand-wheel ring) were lazily constructed on first gameplay use. The menu
  warm thread did not cover them, so the hand-wheel ring's first draw (wheel open) or
  the first prompt after the selection compiled shaders on the render thread. Both now
  expose a device-free `warm_cache()` over their existing shader source, called from
  the menu warm thread.
- `XrOwnDevice::gpu_priority` (+7, v1690) puts the mod's copies and the runtime's End
  work ahead of the game's GPU work. It remains on for Spacewarp/performance frame
  generation, but native stereo no longer sets it: the game's full-rate frames are not
  preempted. `build/own-gpu-priority` forces it on; `build/no-own-gpu-priority` forces
  it off. If the hitch is a late frame that SteamVR Motion Smoothing synthesizes, this
  also removes one source of missed refreshes; the runtime's own Motion Smoothing
  should be checked separately.

The earlier speculative default change to the per-eye fog history
(`CrossEyeHistory`) was **reverted** after the user identified the artifact as the
holster icon; none of the hook/flag defaults changed.

## Verification

- `tests/holster_hint_check.cpp` (new near/far band cases) passes in the Linux harness.
- `tests/presenter_hitch_check.py` passes and pins the hint guard wiring, the UI-art
  warm entries and the native-stereo GPU-priority condition. It is registered in
  `tools/build-msvc.cmd`.
- The `note_eye_art_check` and `native_eye_art_contract_check` executables build with
  the modified headers; their WARP runs fail on this Linux/Wine host as before.
- The full DLL step is still blocked on this checkout by the pre-existing missing
  generated `weapon_profile_data.hpp` and existing clang-cl diagnostics in
  `game_xr.hpp`/`crash_observer.hpp`.
- No headset test has been run for these changes.

## Retest

Run with diagnostic logging off:

1. Holster a gun / stand with the hand near the hip and watch the hint icon. In
   `xr-live-status.json` check `holster_hint_rejected`, `holster_hint_closest_mm`,
   `hint_root_rejected`, `hint_root`, and `holster_hint_layers`.
   - `holster_hint_rejected` > 0 with `holster_hint_closest_mm` below 200 confirms a
     near-field hint centre.
   - `hint_root_rejected` > 0 points at the body-root step.
   - Both counters staying 0 while the giant icon appears means the guard is not the
     whole story; capture the submitted holster quad (pose and size) next.
2. Native stereo with a fresh shader cache: wheel open/close and the first prompt
   after a selection should no longer compile on the render thread.
3. Native stereo + `build/own-gpu-priority`: compare the wheel-close pause and
   SteamVR reprojection; if the pause persists only without the priority, the
   presenter/End-wait trade-off needs a separate fix.
4. If the wheel-close pause remains, the remaining unmeasured candidates are the
   native weapon-copy entity spawn (`_midnight` copy pool) and the extra restore equip
   of the other arm; a `xr-frame-timing.csv` capture around the selection plus the
   status `dual_wield`/`native_weapon` counters would identify which one is in it.

## Test build v1783 (2026-12-18)

Delivered a **Dishonored 2 v1783** test candidate from source `7f283bf` plus the uncommitted
changes above. The latest **DOTO release build v145976** is included unchanged from the
v1782 GitHub release, so both launchers offer the DOTO release alongside the D2 test build.
Only the D2 game is installed on the build host, so the D2 DLL uses generated D2 weapon data
and compile-only DOTO profile stubs that D2 never selects; DOTO itself is the release DLL.

Artifacts (hashes are SHA-256):

- `build/d2vr_render_probe_arm_v1783.dll` (`6a546b2f426d81afbed4b9231dce37219e3c46c017eba5a482f14e30d3e505f5`)
- `artifacts/repair-v1783-test-candidate.json`
- `artifacts/DishonoredVRLauncher-v1783.exe` (`a32b6a51f60a29eb589b0a6405ac7fd60f395a0794537fff7fca5804e4d52ec9`) — D2 v1783 and DOTO v145976 candidates and the Windows proxy embedded
- `artifacts/d2vr-linux-v1783.tar.gz` (`7aa6d8b86aab751db19a9c7709b202355faec1fdcaf62105571e311494e9b4e6`) — Linux CLI, built Linux proxy, D2 v1783 DLL zip and DOTO v145976 release zip
- `artifacts/d2vr-v1783-dll.zip` (`c6824e801e652365438f9c2c3164365df2b425ca0bc175d336fcb1c95e3a91e7`) — release-layout D2 zip with release notes, default features, DLSS license and notices
- `artifacts/d2vr-doto-v145976-dll.zip` (`cce846a09003b36b92871107a7d16069f1329294f79a4a9f9824de1c275abbdb`) — unchanged from the v1782 release
- `artifacts/d2vr-v1783-release.zip` (`4b8163daa8b24c44186e5823d6c65094d91adbce8fff37a1018777f8bc970813`) — Windows release-style archive with the launcher, both game zips, `VR-v1783-RELEASE.md`, `release.json` and `SHA256SUMS.txt`
- `docs/VR-v1783-RELEASE.md` — v1783 release notes in the normal release-note style

Verification:

- `holster_rig_check`, `holster_hint_check` (new near-field cases), `slot_icon_check` and
  `presenter_hitch_check` pass on the Linux harness.
- The Linux launcher/proxy unit suite passes all 259 tests. Two default-feature knobs missing
  from the test fixture (`note-tablet`, `spacewarp`) were added to the fixture.
- The full D2 candidate DLL compiled and linked with clang-cl/xwin. The successful candidate
  build required clang-cl compatibility changes: nested static members moved out of their
  classes, a nested `CrashObserver::Range` static defined after the class, and clang-only
  warning suppressions on the build command line.
- The Windows launcher built with the .NET 8 WindowsDesktop SDK; headless Wine
  `--check-package` runs passed for both D2 (installed `d2vr_render_probe_arm_v1783.dll`,
  proxy and default `note-tablet`) and DOTO (installed the unchanged v145976 release DLL).
  The guide-parser check now accounts for the 30 bullets in the current
  `docs/VR-CONTROLS.md` (the launcher code had still expected the old 26).
- No headset or simulated-gameplay run has been performed. The icon guard and the wheel-close
  hitch fix are not confirmed in gameplay.
