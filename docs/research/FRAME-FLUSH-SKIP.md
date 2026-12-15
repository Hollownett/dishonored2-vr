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

- **While the XR session is live** and the feature is enabled, the detour returns without calling the Flush.
- Otherwise it calls the same Flush through the same vtable slot, so the game runs its normal path.
- It is an engine-code patch, not a graphics-driver or GPU-vendor path.

The patch is installed from the mod's first DXGI Present after `StartProbe`, i.e. on the game's own
Present thread after the engine's Flush for that frame has already run. It is not installed while code at
that site is executing, and no other thread is suspended.

## Controls and status

- Default: enabled while XR is live.
- Off switch: `%LOCALAPPDATA%\DishonoredVR\build\no-frame-flush-skip` (re-read about once a second).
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
