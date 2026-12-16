# Frame-sync Flush skip prototype (v1768)

## What it changes

The engine's Present path (`exe+0x3591B0`, called from `exe+0x361C63`) contains a conditional
`ID3D11DeviceContext::Flush` call at `exe+0x3591FC`. The 16 bytes there are:

```text
mov rcx, [rip+0x2F7BCF5]   ; the context pointer at exe+0x32D4EF8
mov rdx, [rcx]
call [rdx+0x378]           ; ID3D11DeviceContext vtable +0x378 = Flush
```

`src/frame_flush_skip.hpp` replaces those 16 bytes (only after verifying them against the shipped game
executable) with `mov rax, detour; call rax; nop; nop; nop; nop`.

- **Only when explicitly opted in (`build/frame-flush-skip`)** while the XR session is live, the detour returns without calling the Flush. **v1779: off by default; without the opt-in file the call site is not patched at all.**
- Otherwise it calls the same Flush through the same vtable slot, so the game runs its normal path.
- It is an engine-code patch, not a graphics-driver or GPU-vendor path.

The patch is installed from the mod's first DXGI Present after `StartProbe`, i.e. on the game's own
Present thread after the engine's Flush for that frame has already run. It is not installed while code at
that site is executing, and no other thread is suspended.

## Controls and status

- Default: **off** since v1779 (the engine call site is left untouched).
- Opt-in: `%LOCALAPPDATA%\DishonoredVR\build\frame-flush-skip` (required to install the patch; live re-read about once a second).
- Hard off: `%LOCALAPPDATA%\DishonoredVR\build\no-frame-flush-skip` (wins if both files exist).
- Live A/B: `vr-command` `flushskip on|off`.
- Status: `feedback_status_json()` adds
  `frame_flush_skip {installed, enabled, live, calls, skipped, state}` to the live status and the flat
  status.

## Verification

- `tests/frame_flush_skip_check.cpp` checks the 16-byte replacement, the vtable slot and the
  enabled/live decision. It also installs the patch over the real 16-byte site in a fake image and
  executes that site with the engine's stack shape, with the skip on and off. It passes.
- The DLL linked as `build/d2vr_render_probe_arm_v1768.dll` on MSVC 2022. The repository's full `/WX`
  check build still has pre-existing warnings in this worktree.
- Not run in the game or the headset yet. No claim is made about the frame-time gain, which depends on
  whether the driver's Flush waits on the game's queued work.

## A/B protocol

Use the same save and spot, with `build/diagnostics` on if possible:

1. Run 60 s with the feature off (`flushskip off` or the file).
2. Switch on in place and run another 60 s.

Compare the engine CPU gap (`xr-frame-timing.csv`), the mod main-thread stages, the presenter real/held
rate and the frame interval with the existing analysis tools. The skipped/calls counters must rise when
the feature is on.

## v1779 result — default turned off after the 2026-12-16 headset tests

- **19:21–19:38 D2 v1778 on VDXR** with the default skip on: 47,172 of 47,172 Flush calls were
  skipped; the user reported moving-object ghosting in Virtual Desktop (one frame with the object in
  the wrong place, corrected by the next real frame). The frame is already generated about as often
  as real in that run (48.6 real fps; 35,324 generated, 4,930 late).
- **19:55–20:04, with `build/no-frame-flush-skip`:** the status showed the skip disabled and
  `skipped=0`; the user reported the ghosting **reduced a lot** and performance seemed better.
  **This second run was SteamVR, not VDXR** (`XR_VALVE` extensions, `steamvr cadence` events,
  one-thread submit), and it tested several delivery variants (G first, then E from 67 s, cadence
  changes, one-thread submit tripped to the frame thread at 108 s). It is therefore a mixed-session
  observation, not a clean VD A/B.
- Its E-only portion (142.2 s active after the switch to E, 46.85 real fps, p95/p99 25.33/35.64 ms,
  engine gap 9.08/13.45 ms) is consistent with the user's impression against the earlier v1776 E
  SteamVR session (44.64 fps, p95/p99 29.33/37.38 ms, engine gap 10.90/19.35 ms), but the scene and
  cadence were not controlled. The G portion was 68.97 fps, p95/p99 21.95/28.17 ms.
- **Decision (v1779):** the frame-sync Flush skip is **opt-in only** (`build/frame-flush-skip`) and
  defaults off. Public v1739 never contained this patch; it was added on 15 Dec (v1768) and should
  not have become a silent default before a headset visual check. `tests/frame_flush_skip_default_check.py`
  guards the default. A VDXR retest with the new default is still pending.
- **Logging overhead (same evening):** the 19:21–20:04 test home still had `diagnostics` and
  `spacewarp-trace` enabled (since 15 Dec), so those timing and trace numbers were recorded with
  logging on. After the user turned logging off, the v1779 run at 20:21–20:29 (SteamVR/OpenXR) left
  no frame-timing CSV or perf fields (`xr-live-status.json` has only the 19 basic keys), and the user
  reported FPS was even better again. The launcher defaults for `diagnostics`, `frame-timing`,
  `spacewarp-trace`, `native-temporal-census` and `diagnostic-capture` are all **off**; keep them off
  for play and enable them only for bug reports. Logging-off performance cannot be quantified from
  the mod's own files by design.
