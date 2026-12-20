# Post-1739 item-interaction freezes and the holster icon

Analysis of the v1783 artifact session (2026-12-18 21:49–21:51), requested after users reported
freezes on item interaction and a holster icon in the middle of the view on releases after
v1739. This note records the evidence, the culprits, and a fix plan. Appendices with the full
evidence tables are in `artifacts/upload-20261218-215127/analysis/` (git-ignored, same workspace):
`stalls.md`, `holster.md`, `archaeology.md`.

**Status:** log analysis and source archaeology for the original report. **Follow-ups (2026-12-19):**
both fixes are now implemented in the working tree and combined in
`build/d2vr_render_probe_v1784_candidate.dll`:
- holster mod-only gun icon: [`HOLSTER-ICON-FIX-2026-12-19.md`](HOLSTER-ICON-FIX-2026-12-19.md);
  the real game icons were then used to reproduce the pre-fix failure and validate the fix:
  [`HOLSTER-ICON-REPRO-2026-12-19.md`](HOLSTER-ICON-REPRO-2026-12-19.md); v1785 then tightened
  the inside-hint bounds after the tester's yellow-after-20-min report:
  [`HOLSTER-ICON-YELLOW-2026-12-19.md`](HOLSTER-ICON-YELLOW-2026-12-19.md);
- menu-chain freeze: [`MENU-CHAIN-FREEZE-FIX-2026-12-19.md`](MENU-CHAIN-FREEZE-FIX-2026-12-19.md).
Lab checks and real-`GameXr` + simulated-OpenXR game sims
(`tests/holster_icon_xr_check.cpp`, `tests/menu_chain_xr_check.cpp`) pass for both; neither is
headset-validated. The §5.1 plan is kept below as the design basis.

---

## 0. Bottom line

1. **Freeze culprit — confirmed: `2a02f9c` (v1693), shipped in v1739.** It added dormant
   menu-only swapchains (`settings panel`, `controls card`, `menu panel surface`) that sleep 3 s
   after their last use. The power wheel sets game logic mask 256 → `gameplay=false` →
   `menus_idle=false` in `prepare_overlays()`, so **every wheel interaction wakes and recreates
   the three chains**, even though the wheel never draws them. Exactly 3.0 s after the wake, the
   next gameplay frame tears them down: `drain_gpu_for_surface()` + `destroy_overlay_chain()`.
   The first drain is fast (~0.5–5 ms), the first two destroys are followed by **~390 ms stalls**
   each, and the last destroy is cheap (≤~0.5 ms), giving a **~790 ms freeze** (two chains:
   ~398 ms). All six ~790 ms `present()` stalls in this session align to the millisecond with the
   `Destroy idle settings/controls/menu` log triplets; the two ~398 ms stalls are two-chain
   teardowns. Because the timer starts at *wake*, the freeze can land **immediately on wheel
   close** when the wheel is held past the 3 s mark (cycle at present 4338).
2. **Why it appeared after v1739:** the sleep/wake code is textually unchanged from v1739 through
   v1782/v1783. v1693's rationale was to free swapchains for four generated-frame pools under
   SteamVR's ~16–18-chain limit; v1694 replaced those pools with own-device textures but left the
   sleep unconditional. **This native-stereo session had no pools** (`spacewarp` off, own-device
   stores on, 13 live chains, no `LIMIT_REACHED`), so the teardown bought nothing. Caveat: `2a02f9c`
   is already in v1739 (`b7566b9`), so if "after 1739" means v1780+, the code predicts v1739 had
   the same stall; a v1739 binary A/B is needed to settle the exact first-bad release.
3. **Holster icon — not a post-1739 code regression, and not proven in this session.** `holster_hint`,
   `holster_rig`, `slot_icon`, `full_body_driver` and the pose/view mapping code did not change in
   v1669..v1783. In this session exactly 5 hint layers were drawn (5 hint-present frames: 4
   standing + 1 walking), 0 were rejected by the v1783 guard, and the closest was **722.1 mm**
   from the eye — which matches the native rig's eye→hip distance (~728 mm) to ~5 mm. A correctly
   placed hip hint is outside the ~92° vertical FOV at normal head pitch; it enters view only in
   the one deep look-down window (1.2 s, left hand at the left hip), where it projects to the
   lower-left/lower-right, not centre. Most likely the user saw that hip hint while looking down
   (~50–60%); a real 360 mm root-correction bug found in the hint path could also put a hint at a
   wrong centre that still passes the distance-only guard (~25–35%). Per-frame hint vector/NDC
   logging plus a debug marker is needed for the next occurrence.
4. **`there was done a lto` — red herring.** No LTO/LTCG/`/GL`/`-flto`/thinlto appears in the build
   scripts, release metadata, logs, or the v1783 object/PDB. MSVC releases use `/O2` +
   `/OPT:REF /OPT:ICF`; v1783 was **clang-cl 23.1.3 + xwin + lld-link** with `-O3` and ordinary
   CodeView COFF objects (no bitcode/LTO sections). The real v1783 difference is clang-cl/LLVM/LLD
   vs MSVC, plus clang-compatibility source edits. LTO cannot create a 3.0 s timer, ~390 ms
   drain-after-destroy blocks, or a 0.72 m hint placement.

---

## 1. Session and clock calibration

- **Build:** D2 v1783 test candidate (uncommitted tree on `7f283bf`, DLL `6a546b2f…`, 32.6 MB,
  clang-cl + xwin; DOTO not rebuilt). Diagnostics were **on**.
- **Mode:** native stereo, `spacewarp.enabled=false`, `own_device.on=true`, `pacer.k=1`, 72 Hz,
  RTX 4070 SUPER, SteamVR/OpenXR `pico`, resolution 0.8, temporal AA mode 7. `frame_flush_skip`
  not installed.
- **Window:** 21:49:37–21:51:05, 5416 presents. The user opened/closed the power wheel 8 times
  (`wheel_logic_seq` = 8 × `[2, 256, -1]`, `wheel_frames=814`) and the session ended in a menu.
- **Two clocks:** `GetTickCount64` logs (`xr-recoveries.log`, `xr-lifecycle.csv`,
  `controller-trace.csv`, `dual-wield-events.jsonl`, `dxgi-camera-probe.csv`) are quantised
  (~15.6 ms) and run ~18,948–18,957 ms behind the steady clock used by `xr-frame-timing.csv` /
  `present-boundaries.csv`. Using the `empty-frame` lines (which carry UTC + steady bounds) pins
  `steady_ms ≈ wall_ms_of_day + 3,199,616,996.2 ms` (±0.7 ms). The sleep timer itself is
  `GetTickCount64` arithmetic, so destroy ticks are exactly wake tick + 3000.
- `destroy_overlay_chain()` logs **before** `xrDestroySwapchain`; a `Destroy idle` line marks the
  start of that chain's destroy, not its completion.

---

## 2. Freeze: evidence and root cause

### 2.1 All teardown events in the session

`frame_hardening`: **39 chain creates, 26 chain destroys**. `xr-recoveries.log` shows 8 create
cycles and 8 sleep cycles (plus one fast menu-band-only sleep). Every ~790 ms stall is the three
`Destroy idle` lines; every ~398 ms stall is the first two.

| # | present | stall (ms) | destroy lines (steady ms from stall start) | wake / trigger | close → freeze |
|---|---|---:|---|---|---:|
| A | 2600 | **398.5** | settings +2.1, controls +397.1 | chains never slept: `woke=used=0`; first gameplay frame | menu → gameplay |
| B | 2710 | 2.95 (fast) | menu band only | 3 s idle after last menu acquire; delayed by an 870 ms engine gap | n/a |
| C | 2742 | **397.9** | settings +3.2, controls +396.2 | wheel #1 wake (present 2603, steady 3274636368.2) | ~2.85 s |
| D | 3303 | **787.0** | settings +2.2, controls +391.2, menu +785.2 | wheel #2 wake (3088, 3274644705.3) | ~1.30 s |
| E | 3621 | **786.0** | settings +1.7, controls +391.7, menu +784.7 | wheel #3 wake (3406, 3274649913.0) | ~0.72 s |
| F | 3912 | **789.7** | settings +1.7, controls +394.7, menu +787.7 | wheel #4 wake (3696, 3274654747.2) | ~0.28 s |
| G | 4338 | **790.0** | settings +1.4, controls +396.4, menu +788.4 | wheel #5 wake (4062, 3274660643.6); 3 s deadline fell while wheel #6 was open; deferred to first gameplay frame (wheel #6 close) | **~0–10 ms** |
| H | 4702 | **790.7** | settings +4.4, controls +396.4, menu +789.4 | wheel #7 wake (4487, 3274667371.9) | ~1.30 s |
| I | 4951 | **791.8** | settings +5.0, controls +395.0, menu +790.0 | wheel #8 wake (4737, 3274671627.9) | ~1.67 s |

Cross-checks:

- `Create settings panel` / `Create controls card` / `Create menu panel surface` ticks equal the
  `wheel_ring` ticks for wheels 1–5, 7, 8 (e.g. 3274617421, 3274625750, 3274630968, 3274635796,
  3274641687, 3274648421, 3274652671). Wheel #6 had no creates because the chains were still
  awake from wheel #5.
- Every three-chain stall's `start→first log` is +1.4…+5.0 ms; inter-log gaps are **389–395 ms**;
  the last log is **1.2–1.9 ms** before frame end, matching the fixed post-preparation cost.
- `other = duration − (wait+begin+locate+transfer+submit)` equals the stall (785–790 ms), so all
  of it is inside `present()` **before `xrWaitFrame`**, i.e. `prepare_overlays()`. `wait` is
  ~0.02 ms; the predicted display time jumps 786–791 ms (56–57 periods).
- `held-burst-weapon-1.json` independently records a `dt_ms=812` gap across the present-3912 stall.
- The prior frame is normal, the stalled frame is a clean single-frame block, and the following
  frame returns to ~1–2 ms (several report `display_period=27.778 ms` afterwards).

### 2.2 Why the wheel arms the 3 s fuse

- `present()` calls `prepare_overlays(gameplay && world_scene && !settings_.open() &&
  !settings_.gameplay_panel_open() && !guide_open_)` (`src/game_xr.hpp:7608`).
- `gameplay` is `game_logic_mask()==2 && !unpaired_flat` (`src/dxgi_probe.cpp:17402, 18384`).
  During the power wheel logic mask = 256 → `gameplay=false` → `menus_idle=false`, even though
  `world_scene=true` (`world_ui_kind_ != 0`). All asleep chains wake (`d.woke=now`) and
  `prepare_overlays` immediately recreates all three.
- The wheel does not acquire any of the three chains, and neither does gameplay: settings and
  controls `d.used=0` all session; the menu band's `d.used` is its last menu-frame acquire (frame
  2599), always older than `woke`. So `max(used,woke)` is the **wake** time.
- `sleep_menu_chains_` (`src/game_xr.hpp:1828-1843`) sleeps when
  `now − max(used,woke) ≥ 3000`. Thus the destroy always fires at **wake + 3000 ms** on the first
  `menus_idle` frame; if that deadline falls while a wheel is open, it fires on the first gameplay
  frame after close (present 4338).
- The wake is a pure logic-mask side effect: no menu layer or settings panel was actually open
  during any of the wheel cycles (`overlay_by_kind.settings=[0,0]`, `.hint=[0,0]`, `hint_layers=0`).

### 2.3 Which call blocks for ~390 ms

Evidence rules out a constant `xrDestroySwapchain` cost:

- The **first** drain (before any destroy) is ~0.5–4.5 ms.
- Every frame's **last** destroy is cheap (0–0.5 ms) for every chain type: settings+controls
  teardowns end with controls; three-chain teardowns end with menu; a lone menu-band teardown
  (present 2710) totals 2.95 ms.
- Therefore the 389–395 ms sits between one chain's destroy log and the next chain's destroy log,
  i.e. in `D_i` (the next `drain_gpu_for_surface`, which issues `End(query); Flush()` on the game
  context and polls `GetData` up to 1 s) *after* a destroy, or in a runtime-internal wait that is
  only paid by non-final destroys. The leading, parsimonious reading is a **drain-after-destroy
  stall** (runtime/driver cleanup from the preceding `xrDestroySwapchain` completing through the
  next query/flush); a non-final `xrDestroySwapchain` wait cannot be excluded by timestamps alone.
- The ~390 ms is close to 28 × 13.889 ms (72 Hz) or 14 × 27.778 ms, but no causal link is known.
- The instrumentation in §5.1 splits the calls directly.

### 2.4 Dormant sleep is obsolete in this session

- v1693 introduced it for four generated-frame **swapchain pools** under SteamVR's ~16–18-chain
  limit (the wheel's world-UI surface was refused `-10 LIMIT_REACHED`). v1694 moved generated
  frames to own-device shared textures; `gen_stores_on_()` now gates the pool-room bookkeeping
  (`!gen_stores_on_()` at `game_xr.hpp:1834, 1836, 7044`) **but the sleep itself stayed
  unconditional**.
- Here: `spacewarp` off, `own_device.on=true`, `slot_gen_chains` absent → `gen_stores_on_()==true`;
  no "Create spacewarp pool" events; **13 mirrored own-device chains** live at session end
  (2 eye + pointer + 2 holster + dot + vignette + blank + world_ui + hud_window + 3 menu), well
  under the limit; no create refusal anywhere. Removing the sleep would leave ~10–12 chains.
- The feature only has a rationale when actual pool/extra chains are needed (Spacewarp fallback,
  `build/slot-gen-chains`, performance-mode paths, or a runtime with a lower limit), or as
  on-demand give-way if a create ever returns `-10`.

### 2.5 Other early stalls and confounds (not the wheel freeze)

- **Present 2600:** 592.7 ms engine gap + 19.7 ms pre-XR + **398.5 ms two-chain sleep** + 55.4 ms
  post-XR; empty frames 2600/2601 had no eye sources (black quad). First gameplay frame.
- **Present 2710:** 869.8 ms engine gap, then a 2.95 ms frame whose only sleep destroy (menu band)
  was fast. Engine gap is the game/level transition, not the teardown.
- **Present 2742:** the wheel-#1 two-chain sleep (397.9 ms).
- **Present 2791 (106.5 ms):** diagnostics-only — first gameplay transfer-capture readback
  (`xr-transfer-left.json` `present=2791`, `transfer_cpu_ns=102.5 ms`). Present 20 (110.6 ms) and
  present 1 (48.9 ms) are startup/menu capture equivalents.
- **Presents 2708/2709** (164.5 ms pre-XR / 27.7 ms post-XR): DXGI capture readbacks next to the
  870 ms gap. Menu→gameplay loading gaps (1216 ms before 2541, 830–900 ms before 2710, ~613 ms
  before 2600) are engine/load time.
- Diagnostics on is a real confound for *small* hitches: full status build p95/max ~4.4/62.8 ms,
  plus capture readbacks; v1780/v1782 release notes already warn diagnostics can produce severe
  hitches around weapon selection. The 790 ms teardown stalls exist with diagnostics off too
  (the teardown code runs regardless); retest with diagnostics off.

### 2.6 Post-1739 commits audited (freeze)

No post-1739 commit touches the sleep/teardown path or adds a comparable 3 s timer. Ranked
suspects beyond the confirmed root cause:

| Suspect | Why weak / what it can do |
|---|---|
| `2a02f9c` (v1693, in v1739) dormant menu-chain sleep | **Strongest and only path matching every stall.** Unchanged v1739→v1782. |
| v1783 clang-cl/LLD build + uncommitted guards | Only if a symptom is v1783-specific. Cannot explain v1780/v1782 (MSVC) reports. |
| `a48259e` (v1780 shader-cache port) | First-use/update compile hitch, not a 3 s teardown; per-session caches. |
| `00ba307` (v1773 status slicing) | Diagnostics-on observation overhead (~118 KB split over 6 frames); confounds status/time snapshots, not a 790 ms freeze. |
| `95a23ae` (v1781 prop hulls) / `3d1c3a1` (v1782 valves) | Item/valve interaction code only; no XR chain or hint path. |
| v1741 free-run / own-queue / GPU-fence commits | Gated to Spacewarp/free-run; inactive in this native-stereo session (`pacer.k=1`, no `spacewarp_brief`). |
| `d4713b6`/`0906d93`/`6c505ed` frame-flush skip | Default off from v1779/v1780; `frame_flush_skip.installed=false` here. |
| Launcher defaults (`f00225c`, `125ef7d`) | Cvar/user-settings effects only; unrelated to chain teardown. |

**Release-boundary caveat:** `2a02f9c` is an ancestor of v1739 (`b7566b9`). If users first
reported after installing v1739, that fits v1739 being the first release containing it. If
"after 1739" means v1780+, the code predicts v1739 would stall the same way; we do not have the
v1739 binary on disk to A/B. Run the same wheel→wait sequence on v1739 if available.

---

## 3. Holster icon in the middle of view

### 3.1 What the session shows

`xr-live-status.json` (final snapshot; diagnostics on; status is sliced over up to 6 frames):

| Field | Value | Meaning |
|---|---:|---|
| `holster_hint_layers` | **5** | 5 quad layers submitted |
| `holster_hint_rejected` | **0** | none failed the new 0.20–2.0 m guard |
| `holster_hint_closest_mm` | **722.122** | minimum eye→hint distance over the 5 |
| `hint_vs_drawn_mm` | `standing [4, ~0, ~0]`, `walking [1, 359.999, 359.999]` | exactly 5 hint frames: 4 standing, 1 walking |
| `redrawn` / `one_tick` / `setup_fallbacks` | 2528 / 2528 / 0 | drawn pelvis available and used on all frames |
| `hint_root` / `hint_root_rejected` | `[2521, 0]` / 0 | accepted root shifts all 0 mm; cap never fired |
| `root_gap_mm` | standing/walking 0 mm (n=1921/607) | measures the wrong root pair (see §3.3) |
| `hint_chest_rebuilt` | 0 | no Heart-pocket rebuild |
| `pose_epoch` / `reference_epoch` / `reference_events` | 1 / 1 / 0 | epoch guards never fired |
| `holsters.enters` / `draws` / `stows` | 2 / 0 / 0 | brief passive approaches; no completed draw/stow |

So there were **5 hint-present frames with one hint each, all drawn, none rejected**. The closest
was 722 mm; `hint_chest_rebuilt=0` and 722 mm > chest/pouch distances mean these were hip (or
possibly pouch) hints, not the Heart pocket. The earlier "huge icon at the eye" case
(<0.20 m) did not occur in this session.

### 3.2 722 mm is the right hip distance — and a hip hint is normally out of view

From `tests/player_rig_fixture.hpp` (bind pose): camera/eye z = 1.700 m, pelvis
`center_root_jnt` z = 1.055 m; hip place = pelvis + 0.21 m side − 0.05 m up → **~0.728 m** from
the eye. Pouch ≈ 0.657 m, Heart pocket ≈ 0.421 m, shoulder ≈ 0.248 m, head-fallback hip
√(0.20²+0.62²) = 0.652 m. Observed 722.1 mm matches a hip to ~5 mm (body lean/offset accounts for
the rest). A wrong 0.72 m point straight ahead at eye height has the same *scalar* distance, so
distance alone does not prove direction.

The submitted OpenXR FOV is ~92°×92° (`xr-transfer-left.json`: ±0.786/0.819 rad). A hip is ~73°
below horizontal; at the session's normal head pitch (−10°…−25°, median −16.9°) it is off-screen
below. The only deep look-down is GetTick **3274624359–5625** (~1.27 s; pitch down to −53°,
player stationary, left hand at the left hip). During that window a correct hip hint projects to
the lower-left/lower-right (NDC ≈ (−0.41, −0.69) / (+0.32, −0.72)), not exact centre; at 0.722 m
the 7–8 cm quad subtends ~5.8–6.4° (~130–150 px in the 2198-px eye image).

Timing inference (not timestamped in logs): the 4 standing hint frames fit that stationary
look-down; the 1 walking frame fits a later moving hip approach (2.0–2.4 m/s windows, or a
catch-up after a stall). `holsters.enters=2` is consistent with two brief approaches.

### 3.3 A real bug found in v1783's root guard (not proven to cause this report)

- `hint_root_follow` computes `step = anchor_root − hip_drawn_root`. `hip_drawn_root` is the
  **uploaded model root**; `anchor_root` is read from the body model at Setup, which is the same
  root. The step is therefore **always 0**: `hint_root=[2521, 0]`, `hint_root_rejected=0`.
- But `hint_pel` is built from `diag_.pelvis`, which sits at the **solved root**
  (`root_solved`), while the drawn pelvis sits at the **upload root** (`root_last`). The real
  error is `root_last − root_solved`. On the one walking hint frame that delta was **359.999 mm** —
  exactly the `hint_vs_drawn_mm.walking` outlier. The v1783 0.25 m cap never sees this pair.
- In this session `publish_hints` rebuilt the hip/pouch hint on the drawn pelvis
  (`drawn_tick=upload_pelvis_in(s.root)`, `one_tick=2528`, `setup_fallbacks=0`), so the
  **submitted** hint was corrected. Residual risk: if the stash/draw path is unavailable or the
  Setup fallback is drawn, the hint can be up to that 360 mm off; the root diagnostic and guard
  are misleading; `root_gap_mm`/`root_gap_m` also compare non-problem pairs.
- The epoch guard was never exercised (`pose_epoch=reference_epoch=1`, `reference_events=0`).
- Silent drop paths in `holster_layer` (stale >150 ms, missing chain/icon, invalid views, epoch,
  non-gameplay, layer cap) have no counters, so 5/5 accounting is strong but not airtight.
- A hint can remain drawable up to 150 ms after the controls thread set it; `publish_hints` does
  not re-check hand-to-place distance at draw. This could show an icon after a fast withdrawal or
  root step.

### 3.4 Alternative paths checked

- Other mod XR overlay paths were absent as layers: `world_ui`, wrist, settings, dot, object cue,
  menu pointer all 0. Only `hud_window_layers=1471` and the vignette exist besides the 5 hints.
  `slot_icon` is consumed only by `holster_layer`; `holster_chain_` (hint quad) is never dormant.
- Native in-eye UI **is** present in the RGBA captures: white world-anchored object-focus brackets
  “⟨·⟩”, a white crosshair ring, and 5 native tutorial-message shows (“Rune or Bonecharm nearby.
  Equip the Heart.”, 526×29). None is a holster/weapon icon.
- Eye-image captures (`dxgi-left/right/stereo`, `held-burst-*`, `xr-final-*`) cannot contain the
  holster hint because it is a separate XR quad layer; they show no large/mid-view icon. They
  cannot rule the quad in or out.
- Git history: no post-1739 (indeed no v1669..v1783) commit touches hint placement, slot icons,
  pelvis/root mapping, `world_to_xr_controller`, `prepare_head_view`, or `xrLocateViews`; only the
  uncommitted v1783 guards/counters are new. The only post-1739 change touching eye-art files is
  `a48259e`'s compile-path change (same shader source/entry/profile/flags, checksummed key).

### 3.5 Ranked culprits (proven vs hypothesis)

1. **Correct hip hint noticed during the look-down (~50–60%).** 722 mm matches the rig hip; guard,
   epochs and mapping checks were clean; the only stationary hip/look-down window matches the 4
   standing samples. The user was looking down at the hip, so a hip hint appears in view (lower
   third), which can be described as "in the middle of the view". If the user saw it at exact
   centre while looking at the horizon (pitch −10…−25°), this hypothesis is wrong.
2. **Wrong-centre hint at ≥722 mm passing the distance-only guard (~25–35%).** Enabled by the
   root-follow/fallback bug (§3.3), untested epoch guard, unproven Setup→draw root/mapping
   consistency, and the 150 ms tail; a 0.72 m eye-level point or a 360 mm-off hip hint would look
   like an icon in the middle. Not provable from this snapshot; the walking hint frame proves a
   360 mm stale Setup placement existed, though the drawn hint was rebuilt.
3. **Native in-eye glyph/marker misidentified (~5–10%).** Present in captures, but not a holster
   icon and not new.
4. **Design/UX annoyance (~5–10%).** The hint is designed to show when the hand is near the hip;
   seeing it while looking down at the hip is expected. Only the earlier near-field huge icon was
   a clear bug, and that did not occur here.

**What is needed to assign one:** per-frame hint centre/direction/NDC logging and a debug marker,
plus a fixed root pair. See §5.2.

---

## 4. The LTO note

- **No LTO in the repo or this build.** Searches of source, scripts, docs, logs, release metadata,
  objects and binaries for `LTO`, `LTCG`, `/GL`, `-flto`, `thinlto`, `whole-program` found no
  compiler/linker LTO flag. MSVC releases (`tools/build-msvc.cmd:1369`,
  `tools/build-dll-fast.cmd`) use `/O2 /MD /LD /Zi` and `/link /DEBUG /OPT:REF /OPT:ICF` — no
  `/GL`/`/LTCG`. v1783 (`tools/linux/run_build_cmd.py`) uses clang-cl 23.1.3 + xwin + lld-link; the
  embedded cc1 line is `-O3 -gcodeview … -ffp-contract=off …` with no `-flto`; `dxgi_probe.obj` is
  ordinary COFF with CodeView sections and no bitcode/LTO sections; the PDB lists ordinary `.obj`
  modules.
- **What is real:** v1783 is a clang-cl/LLVM/LLD test build (32.63 MB vs 20.68 MB MSVC v1782),
  from a dirty tree, with clang-compatibility changes (nested statics moved out of class in eight
  headers) and extra warning suppressions. v1739/v1780/v1782 were Windows MSVC 2022. The note
  most likely conflates LLVM/LLD/clang-cl with LTO.
- **Verdict:** LTO cannot explain a 3.0 s dormant-chain timer, ~390 ms drain-after-destroy blocks,
  or a 0.72 m hint placement. If a genuine LTO build was made outside this repo, request its exact
  build command/metadata; do not chase it before fixing the dormant teardown. If any symptom is
  v1783-only, rebuild the same source with MSVC to isolate clang-cl/LLD and the uncommitted edits.

---

## 5. Fix plan

### 5.1 Freeze fix (P0)

**Recommended order: 1 → 2 → (3 if instrumentation shows a need).**

1. **Stop pre-emptive menu-chain sleep unless swapchain room is actually needed.**
   - Gate `sleep_menu_chains_` on real pressure, e.g. enable it only when an own-device store is
     unavailable and generated-frame swapchain pools are in use (`!gen_stores_on_()` with Spacewarp
     pools or `build/slot-gen-chains`), or only destroy on an actual `XR_ERROR_LIMIT_REACHED`
     create refusal. In this session `gen_stores_on_()==true` → no sleep, no create/destroy churn,
     all 8 stall cycles gone.
   - Add a `build/menu-sleep` (or `build/no-menu-chain-sleep`) A/B knob; default off for native
     stereo / stores. Keep the old behavior reachable for Spacewarp pool fallback if needed.
   - Fix `sleep_menu_chains_` exception handling: only clear `*d.chain`, mark `asleep`, and count
     after a successful destroy (today a drain/destroy throw still marks the chain asleep/clears
     the handle).
   - Keep the 3 menu chains alive for the session: this session had 13 live chains, no
     `LIMIT_REACHED`; without the 3 menu chains ~10–12. Audit headroom on SteamVR with wrist HUD
     and Spacewarp enabled; if tight, use on-demand give-way (item 2), not a timer.
2. **Correct `menus_idle`, lazy-create only what is drawn, and add on-demand give-way.**
   - `menus_idle` should mean "no menu-only surface is being drawn", not `gameplay == logic 2`.
     During the wheel, `world_scene=true` and settings/guide/menu band are not shown. Derive from
     actual need: menu band when `!world_scene`; settings when `settings_.open()` /
     `settings_.gameplay_panel_open()`; controls card when `guide_open_`; or create a dormant chain
     only when that surface is about to be drawn.
   - Do not arm a sleep fuse on a wake that used nothing: if a timer is kept, drive it from
     `d.used` (last acquire) and refresh/clear appropriately; never use a stale `d.woke` from a
     wheel wake.
   - In `create_overlay_chain`'s `XR_ERROR_LIMIT_REACHED` handler, destroy one idle menu-only chain
     (drain + destroy) and retry once before giving up/limiting pools. This preserves the v1693
     goal for low-limit runtimes without a timer.
3. **If timer-driven sleep must remain for pool modes, target the 390 ms directly.**
   - Track whether a chain was acquired/submitted since wake (`d.used >= d.woke` or a `dirty` flag).
     In this session the sleepers were never acquired after wake, so skipping
     `drain_gpu_for_surface()` for never-acquired chains would make teardown ~1–3 ms. Keep the drain
     for chains that were actually used (wrist, resized, pools).
   - Optionally drain once before the loop instead of per chain; prove with instrumentation first.
   - Do **not** move destruction to a background thread: SteamVR forbids create/destroy inside
     `xrBeginFrame..xrEndFrame`; own-device lazy copies/shared textures are sensitive.
4. **Instrumentation and status (always-on, lightweight).**
   - Per-chain ledger (diagnostics on): `menus_idle` inputs (`gameplay_param`, `logic_mask`,
     `wheel_open`, `world_scene`, `settings_open`, `guide_open`), `d.used`/`d.woke` ages,
     `in_flight`, drain `End+Flush` vs `GetData` poll time/iterations, `own_.forget` time,
     `xrDestroySwapchain` time, result, frame totals, and every asleep/wake transition.
   - Status JSON (even diagnostics off): `menu_sleeps`, `dormant_asleep[]`, `drain_us[]`,
     `destroy_us[]`, `chain_live_count`, `create_refusals`, `gen_stores_on`, `slot_gen_chains`,
     `own_device`, `pool_trims/pools`, and a `slow_present` count/max/last-reason (e.g. >100 ms)
     so release runs can report freezes without full diagnostics.
   - The current `menu_sleeps`/`pl` only live in `slot_json_` and were absent from this session's
     status; move/expose them unconditionally.
5. **Tests.**
   - Extend `tests/presenter_hitch_check.py` or add `tests/menu_chain_sleep_check.py`: native
     stereo default never destroys menu chains; wheel open/close creates/destroys 0 chains;
     settings/guide/pause-menu/cutscene still create/use their chains; `build/menu-sleep` restores
     old behavior; on-demand `LIMIT_REACHED` give-way retries and never leaves a partial chain.
   - Add a mock-XR / Linux lab with a swapchain limit and a registered destroy cost. The existing
     `LAB_MENU` interval is 0.4 s menu / 1.6 s gameplay (<3 s), so it never reaches the dormant
     timer; extend it past 3 s with a 72 Hz wheel→gameplay sequence and assert zero destroys.
   - Headset A/B protocol in §6.

### 5.2 Holster icon fix (P0 diagnostics, P1 guards)

Do not remove or hide the hint feature before confirming whether the user finds a correct hip
hint during look-down acceptable; it was requested. First capture the next occurrence.

1. **Add per-frame hint tracing and drop counters in a diagnostic build.**
   - One compact row per frame with a hint (or per draw/reject) to a capped CSV/JSONL:
     frame/tick; hand; place/icon/inside/strength; hint world centre; hand world; drawn and Setup
     pelvis; solve/upload/live roots and `step_old` vs `step_real`; mapping `origin/anchor/hand_centre`;
     XR hint and head; distance; world-up drop (`head.y−hint.y`); azimuth/elevation and NDC in
     each eye; source (`drawn_tick`/`drawn_live`/`setup_pel`); mapping/stash age; epochs/frame;
     reject/drop reason.
   - Count every silent `holster_layer` return: stale >150 ms, no chain, no icons, invalid views,
     epoch mismatch, non-gameplay, layer cap; keep `closest_mm` plus `max_mm`/`mean_mm` and
     `closest_ndc_radius`/angle-from-gaze in status.
   - Log `holsters.enters`/leave and `holster_frame_update` no-hint reasons at transitions so the
     5 hint frames can be placed in time.
   - Fix the root diagnostics: report both the old step and the real `root_last − root_solved`
     (or solve→upload) step, with rejected counts/max; remove the misleading zero `root_gap`.
   - Add a `build/holster-hint-debug` marker: project the submitted quad centre (and ideally
     composite the slot icon at 7 cm scale) into the eye image, plus a marker at the drawn hip, and
     trigger `xr-final` captures when a hint is drawn/low-angle so one bad frame is conclusive.
   - For tests, use a diagnostic run or `build/frame-timing`; status slicing can otherwise mix
     counters from six frames.
2. **Fix the root handling so the v1783 guard protects the real error.**
   - In Setup, derive `hint_pel` from the drawn pelvis or apply the real solve-root→upload-root
     carry (`live_root_at_setup − root_solved`), not `anchor_root − hip_drawn_root` (= 0). Apply
     the 0.25 m cap and `hint_root_rejected` to that real step.
   - Prefer one pelvis source for both draw and Setup fallback (`upload_pelvis_in(live)`); if a
     consistent fallback cannot be produced, drop the hint rather than drawing a 360 mm-off Setup
     placement.
   - Log both root steps; reject when the real root delta exceeds e.g. 0.10–0.15 m (or require
     stable frames after a step).
3. **Add a place-aware direction/body-consistency guard (beyond distance).**
   - At draw, require for hip/pouch: world-up drop `head.y − hint.y ≥ ~0.40 m` (expected ~0.70),
     lateral/forward near the configured offset (±0.30 m); for chest pocket: drop 0.10–0.55 m.
   - Reject points within ~0.30 m of the eye→gaze ray at distance <0.9 m (a 0.72 m eye-level point
     is exactly that). Better: compute expected XR from the current drawn pelvis/place and require
     `|hint − expected| < 0.15 m`; drop and log otherwise.
   - Keep the existing 0.20–2.0 m band as a second line.
   - Extend `tests/holster_hint_check.cpp` with: desired hip accepted; 0.72 m eye-level-forward
     rejected; below-eye lateral outlier rejected; head fallback accepted; 360 mm root-step
     rejected.
4. **Enforce Setup→draw frame/mapping consistency and freshness.**
   - Store frame/present, mapping epoch/revision and Setup root/anchor in the stash; at publish
     require the stash to be ≤1–2 frames old and the drawn/live root to match within ~0.10 m; drop
     on mismatch.
   - Remap at draw using the current frame's mapping where possible, or require the mapping inputs
     to match the current frame.
   - Re-check hand-to-drawn-place distance at draw (approach radius + small hysteresis); drop the
     150 ms tail if the hand has left.
   - Suppress hints during/just after wheel open, menu/pause, recenter/reference-epoch change,
     load/death, and any frame with a real root step >0.10–0.25 m; require 2–3 stable frames or a
     short fade-in after such events.
5. **UX (after correctness).**
   - If the only issue is a correct hip hint becoming visible while looking down, confirm with the
     user whether they saw it at exact centre (bug) or lower-left/lower-right while looking down
     (expected); consider a settings toggle or hiding when far outside the view. Keep the
     7–8 cm quad; do not remove the hint without agreement.
   - Use `build/no-holster-hint` as the definitive A/B: if the artifact disappears, it is the hint
     path; if it persists, instrument the other icon paths (native HUD child/message/object art,
     HUD window, wheel ring, glyphs).

### 5.3 Build / LTO (P2)

- Do not chase LTO; no evidence it was used. Record build provenance in release metadata if an
  external LTO build is ever made, and A/B it separately.
- Rebuild the next candidate with **Windows MSVC** (`tools/build-dll-fast.cmd` / full
  `build-msvc.cmd`) to eliminate the v1783 clang-cl/LLD confound; if the issue is v1783-only,
  diff clean `7f283bf` vs the uncommitted guards/static moves.
- Keep diagnostics off for gameplay retests; use a lightweight `slow_present` status counter and
  one diagnostic/frame-timing run for proof.

---

## 6. Retest / acceptance matrix

### Freeze

| Test | Build/setting | Pass condition |
|---|---|---|
| Wheel open/close 8–10× (hold some >3 s; close at the 3 s mark once) | native stereo, diagnostics off, default fix | No freeze; `slow_present` 0; no `Destroy idle` in `xr-recoveries.log`; no chain creates/destroys during gameplay; `xr-frame-timing` (one diagnostic run) shows no >100 ms `present()` stall |
| Same with `build/menu-sleep` (old behavior) | A/B | Same 3 s stalls reproduce; ledger shows drain vs destroy split |
| Pause menu, VR settings, guide, cutscene/theater, notes | default fix | Surfaces appear normally; no creation refusal; chains stay live; no gameplay stall on close |
| Spacewarp E + Auto (SteamVR), own-device stores; and `build/slot-gen-chains` fallback | default fix / on-demand give-way | No `XR_ERROR_LIMIT_REACHED`; on-demand path handles low-limit runtime; no gameplay teardown |
| v1739 binary, same wheel sequence (if obtainable) | v1739 release | Settles "first bad release": code predicts the same stall |
| MSVC build of v1783 source | MSVC | Same stall/icon on MSVC → toolchain not causal |

### Holster icon

| Test | Pass condition |
|---|---|
| `build/no-holster-hint` vs normal | If artifact disappears, it is the hint quad; if it remains, audit other icon paths |
| Hint trace + `build/holster-hint-debug` on: standing hip approach, deep look-down at hip, sprinting/walking hip approach, post-stall / post-Blink approach | Every drawn hint within 0.15 m of the drawn hip/place; no gaze-ray/centre hit; any bad frame shows exact XR centre, NDC, roots, mapping; 0.72 m eye-level and 360 mm root-step cases rejected |
| `build/legacy-hint-root` / `legacy-hint-place` / `legacy-hint-live` A/B | Isolates root follow vs draw placement vs live frame if the trace shows a root/stage error |
| Native HUD/message/wheel/glyph captures | Confirm no holster-like icon outside the hint quad if the hint trace is clean |

---

## 7. Open questions / caveats

- **Hint direction cannot be proven from the final status:** only min distance and Setup-vs-drawn
  pelvis gaps were kept; the 5 hint frames are not timestamped. Need per-frame trace/debug marker.
- **v1739 binary is not on disk** (metadata/hashes only), so the exact first-bad-release boundary
  is not directly testable; the code is already in v1739.
- **Drain vs runtime cleanup for the 390 ms** is not fully separated by logs; instrumentation
  needed. Both are removed by not destroying during gameplay.
- **Status slicing** (`00ba307`) means snapshot fields can come from up to 6 frames; diagnostics
  on adds capture/status overhead. Retest with diagnostics off.
- **v1783 is a dirty clang-cl build**, not headset-tested at packaging; this is a single session.
- **LTO:** no evidence in repo; if an external LTO build exists, need its build command and an
  MSVC/LTO A/B.

---

## 8. Key source references

- `src/game_xr.hpp`: `destroy_overlay_chain` ~1242; `sleep_menu_chains_` ~1828; `prepare_overlays`
  ~1845; `present()` `prepare_overlays(...)` call ~7608; `drain_gpu_for_surface` ~1511;
  `holster_layer` ~1445; `holster_hints`/counters ~3566; `holster_layer` draw call ~8527.
- `src/dxgi_probe.cpp`: `gameplay`/`present` call ~17402, 18384; `publish_hints` ~7684; Setup hint
  stash/root follow ~12770–12828; status serialization ~18868.
- `src/holster_hint.hpp`, `src/holster_rig.hpp`, `src/full_body_driver.hpp`, `src/grab_beam.hpp`.
- `src/xr_own_device.hpp`; `src/xr_frame_hardening.hpp`; `src/simulated_xr.hpp`.
- `tests/holster_hint_check.cpp`, `tests/holster_rig_check.cpp`, `tests/slot_icon_check.cpp`,
  `tests/presenter_hitch_check.py`, `tests/xr_frame_hardening_check.cpp`,
  `tests/spacewarp_variable_xr_check.cpp`, `tests/player_rig_fixture.hpp`.
- `artifacts/repair-v1739-test-candidate.json`, `repair-v1783-test-candidate.json`,
  `artifacts/upload-20261218-215127/` (session logs + `analysis/{stalls,holster,archaeology}.md`).
