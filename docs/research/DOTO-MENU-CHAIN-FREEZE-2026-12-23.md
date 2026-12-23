# DOTO v145977: porting the weapon wheel freeze fix

After the v1791 request, the tester reported the **same weapon-wheel/weapon-switching freezes in
DOTO v145976**. DOTO was still the v145976 release build, ported from the D2 v1782 line
(`3d1c3a1`, base `95a23ae`).

## Why DOTO v145976 had the bug

- The v145976 manifest names `source_commit 3d1c3a1` (D2 v1782), which contains the v1693
  `sleep_menu_chains_` code with the **3 s idle timer**.
- The v145976 DLL contains `Destroy idle `, `menu panel surface`, `controls card` and
  `settings panel`, and none of the v1784 fix markers (`menu_chains`, `menu-sleep`, give-way).
- DOTO uses the same `GameXr` menu chains (settings panel, controls card, menu panel surface) as
  D2, so the post-1739 wheel/menu-cycle freeze applies there too.

## Port and build

1. The D2 install was on the Windows SSD, mounted at
   `/run/media/hollownet/WINDOWS/Program Files (x86)/Steam/steamapps/common/Dishonored2`.
   `Dishonored2.exe` matches the pinned SHA-256
   `b671f8249422862bf557d00aab2f4bb671ed4515cc10ad8a8a9decad84516180`; DOTO's
   `Dishonored_DO.exe` matches `be73d979…`.
2. D2/DOTO `d2.idx`, `doto.idx`, `map.pickle` and `align.pickle` (same pinned builds) were
   restored into `artifacts/doto-lab/` from the old DOTO worktree.
3. `D2VR_EXE_DISHONORED2_EXE=<D2 exe>` + `python3 tools/linux/build_doto.py 145977` regenerated
   `build/doto-src/` from current `src/` at `01d760f` (D2 v1790) and compiled with
   clang-cl 23.1.3 + xwin + lld-link. The generated tree's `third_party/{minhook,openxr,fidelityfx,imgui}`
   are symlinks to the repo's `third_party/` (the build script expects them under `doto-src`).
4. `tools/doto/make_candidate.py` gained a `--build-host` override so the Linux port build is
   recorded accurately; the DOTO candidate is
   `artifacts/doto/repair-v145977-test-candidate.json`
   (`d2vr_render_probe_arm_v145977.dll`, 32,726,528 bytes,
   sha256 `fbf619aba813368cff57b03abfe2475808f93e35f90f2ade7110c37d5f49f932`).

## What the DOTO port contains

Current D2 v1783–v1790 source, including:

- v1784+ **menu-chain freeze fix**: menu chains stay live; on-demand give-way + retry on
  `XR_ERROR_LIMIT_REACHED`; `build/menu-sleep` restores the old 3 s timer for A/B; `menu_chains`
  status.
- Holster hint guards/content validation and the v1787–v1789 changes: unified hip/pouch guard
  (0.32/0.28 m approach, 0.17/0.15 m inside, 0.35 m min drop) and Heart-style `Settle` for the
  empty-hand loaded-hip hint.
- Earlier v1783 changes in the current source line (hip hint near field, UI shader warming, GPU
  priority limits, etc.).

The DOTO port report has 1,587 translated addresses and 8 poisoned addresses (6 pre-existing
unmatched native trace/power functions + `crank_hook_update_rva`); the menu-chain and holster
code translated without poison. DOTO/D2 FNV pins: 19/19 match. DOTO render-pass callbacks:
0 mismatches.

## Validation

- D2 targeted checks at v1790: **14 passed / 0 failed** (`holster_icon_xr_check`,
  `menu_chain_xr_check`, `menu_chain_policy_check`, `menu_chain_sleep_check`,
  `presenter_hitch_check`, `launcher_features_source_check`, `holster_rig_check`,
  `holster_hint_check`).
- DOTO build: `dll_exit=0`; only unrelated unused-function warnings outside the harness allowlist.
- DOTO DLL markers: `menu_chains`, `build/menu-sleep`, `swapchain give-way: retired `,
  `holster_hint_trace`.
- **Not done:** DOTO game was not launched or simulated, and there is no headset test. The menu
  chain code is shared with D2 and is covered by the D2 GameXr sim; the port adds translation and
  build checks.

## Release packaging

- D2 v1791 DLL is the v1790 build renamed and byte-identical
  (`d2vr_render_probe_arm_v1791.dll`, sha256 `b22a82147015cc6f2faa5936769da431946e1b257972f8db89f66431eea64f88`).
- DOTO v145977 is the updated build above.
- Launcher v1791 embeds both; holster hint icons remain shown by default (Comfort → Hide holster
  hint icons).
