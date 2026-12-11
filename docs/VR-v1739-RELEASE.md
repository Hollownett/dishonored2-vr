# VR v1739: smooth SteamVR frame generation (release, 2026-12-11)

Dishonored 2 **v1739** and Death of the Outsider **v145964**. Everything below is new since v1669, the last release.

## SteamVR frame generation

- **As smooth as Virtual Desktop.** Real and generated frames alternate on a steady rhythm, for example 45 real and 45 generated at 90 Hz.
- **A smoother hand-off to SteamVR.** The game now passes each finished frame to SteamVR itself, with no hand-over to a second thread. In testing this was the smoothest way to deliver frames, so it is on by default. Virtual Desktop is not affected.
- **New VR Settings row: SteamVR cadence, Auto / 2 / 3.** It sets how often a real frame is shown: every 2nd or every 3rd refresh.
- **Auto starts at every 2nd refresh.** It moves to every 3rd only when about 15 % of real frames miss their refresh over roughly 10 seconds, so short heavy moments change nothing.
- **If the game can hold your headset's full refresh rate,** it shows a real frame every refresh and generation turns itself off.
- **No more wrong or flat frames.**
- **Generation off runs the game uncapped.**
- **Cheaper generated frames.**

## How to set it up for the smoothest play

- **Keep the defaults:** in VR Settings, Frame delivery **E** and SteamVR cadence **Auto**. If you changed them while experimenting, set them back.
- **Make the game fit the rhythm.** At 90 Hz each real frame must be ready within 22 ms (45 fps). Virtual Desktop forgives a frame that is a little late; SteamVR shows a repeat instead, which feels like a stutter.
- **Use FSR/DLSS at about 80 %,** or lower the render resolution or game graphics settings, if you see stutters in heavier levels. In testing this alone took SteamVR from uneven to as smooth as Virtual Desktop.
- **Keep the mod resolution at 1.0.** At 1.1 the game plus generation no longer fits at 90 Hz.
- **90 Hz is the safest refresh rate.** 120 Hz gives 60 real plus 60 generated, but only if your PC can render a frame in about 16 ms (60 fps).
- **Leave SteamVR Motion Smoothing off for the game.** The launcher switches it off for you.
- **If a level still stutters,** set SteamVR cadence to 3 for that level. You get 30 real frames with two generated frames between each, which is steadier than a 45 that keeps missing.
- **Death of the Outsider** has the same steady rhythm and Auto, and runs well with the same settings.

## Known spacewarp framegen limits

- On SteamVR at 90 Hz the real rate is capped at 45 fps, even if the game could do more. Virtual Desktop has no such cap.
- Entering a heavy area can give a few seconds of uneven rhythm before Auto settles.
