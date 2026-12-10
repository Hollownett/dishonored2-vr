# Dishonored VR v1721 — SteamVR frame delivery (pre-release candidate)

Status: candidate. It was headset-tested on SteamVR over Steam Link at 90 Hz in E + Auto (as v1720), and the user rated it as smooth as the Virtual Desktop path. Death of the Outsider and the Virtual Desktop path have not been re-tested yet.

## What changed for players

- **SteamVR frame generation is now as smooth as on Virtual Desktop.** A real frame and a generated frame alternate on a steady rhythm. At 90 Hz the game shows 45 real frames and 45 generated, about 1 % repeats, and the frame-time spread is under 2.5 ms.
- **The default is Frame delivery E.** The game thread submits its own real frames to SteamVR, and the mod's frame thread only waits for the display and sends generated frames.
- **SteamVR cadence: Auto / 2 / 3** is a new row in VR Settings, under Frame delivery.
  - Auto starts at a real frame every 2nd refresh, at any refresh rate.
  - It moves to every 3rd refresh only after about 10 s in which more than half the real frames miss their refresh. Short heavy moments stay at 2.
  - When the game holds the headset's native rate, it switches to every refresh: 90 real fps, with no generation.
- **No more wrong or "flat" frames in option A.** Real and generated frames now share one swapchain, so a submit no longer switches swapchain sets (v1713).
- **Generation off (C) does not cap the game.** It runs as fast as it can.
- **Cheaper generated frames.** The extra GPU flushes are removed, and hole filling only runs where there are holes (v1714).

## Recommended settings

- Mod resolution 1.0, which is SteamVR's recommended size. At 1.1 the game plus generation no longer fits two refreshes at 90 Hz, and the rhythm drops to every 3rd refresh (30 real fps).
- Frame delivery E, SteamVR cadence Auto.

## Known limits

- **The fixed rhythm can't show 60-70 real fps at 90 Hz.** A game that could run 60-70 fps shows 45 real frames. Use 120 Hz for 60 real plus 60 generated, if the game fits.
- **Entering a sustained 25-40 ms area** gives up to about 10 s of uneven 2/3 steps before Auto moves to every 3rd refresh.
- **120 Hz, GPU-bound:** some generated frames can arrive late, and Auto stays at 2. If that judders, set the cadence to 3.
- **Steam Link's own pipeline** (encode, network, decode, headset buffer) adds about 60-75 ms from submit to photons. This is outside the mod.
- **The SteamVR presentation meter** (a read-only OpenVR background client in the status file) is new and not yet verified on SteamVR. It switches itself off on any error.

## Diagnostics knobs (off unless noted)

| knob | effect | default |
|---|---|---|
| `build/steamvr-frame-meter` | presentation meter | on |
| `build/steamvr-stale-renew` | re-wait a stale cycle before End | off |
| `build/steamvr-vsync-grid` | End a fixed lead before vsync | off |
| `build/steamvr-late-gen-skip` | skip a generated End that would miss its refresh | off |
| `build/steamvr-pin-k` | fixed cadence 2 or 3 | off |
| `build/pin-auto-v1` | old Auto rule | off |
| `build/steamvr-no-pin-k1` | never pick every refresh | off |
| `build/steamvr-game-thread-end` | delivery E outside the menu | off |
