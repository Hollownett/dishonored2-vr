# VR UI freeze during the Black Market (2026-12-15 13:14–13:19)

The user reported the Black Market world UI freezing in VR after a purchase and then
unlocking itself. The D2 v1772 session (PID 17568, 13:08–13:20) shows the game itself was
alive throughout:

- `logic_mask` stayed 1024 (the world UI), `gameplay` false.
- The XR presenter kept publishing real frames (about 66 fps while the shop was open).
- `xr-frame-timing.csv` kept advancing; there were no exception records or mod failure
  counters.
- The world UI texture captured while it was "frozen" was the Black Market item list
  (`artifacts/ui-dump/wheel-*.rgba`), not a blank frame.
- The game returned to gameplay at 13:19:38.

The matching VR runtime logs show a **Virtual Desktop / VRLink stream failure**, not a
game or mod hang:

- `C:\Program Files (x86)\Steam\logs\vrcompositor.txt`: `WaitForAcquire timed out` warnings
  from 13:14:39.890 through the freeze window.
- `C:\Program Files (x86)\Steam\logs\driver_vrlink.txt`: `HandleUnrecoverableError(8)` through
  `(18)` at 13:14:41–13:14:45, with `StreamReset`, `ClientResetRequest`, `PingSpike`,
  `ClientRxLoss`, `HostRxLoss`, `NetworkSlow` and `DecodeSlow` attribution.
- `C:\Program Files (x86)\Steam\logs\xrclient_Dishonored2.txt`: the XR session went
  FOCUSED -> VISIBLE -> FOCUSED at 13:14:41.
- The input paths were re-checked at 13:19:37 and the game resumed gameplay immediately
  afterward.

The headset therefore lost its streamed image/input for about five minutes; the game and
the mod continued running behind it. This is not caused by the sampler cache (100 % hit
rate in the same session, 211,044,231 hits / 175 misses) or by a mod hook. If it recurs,
check the Virtual Desktop link/bitrate and the SteamVR `driver_vrlink`/`vrcompositor` logs
at the exact timestamp.

The latest SteamVR summary after recovery (`vrlink_pa_2026-12-15-13-20-45.json`) was
5.00 % bad outcomes and 1.70 % AppSlow over 32,313 frames.

No mod code change was made for this event. The DOTO test build remains DOTO v145968
(source commit `de3ee23`, the same shared source as D2 v1772); the D2-only frame-sync
Flush skip remains not applicable in DOTO.
