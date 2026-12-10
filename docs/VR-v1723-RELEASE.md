# VR v1723: smooth SteamVR frame generation (release, 2026-12-10)

Dishonored 2 **v1723** and Death of the Outsider **v145964**. Everything below is new since v1669, the last release. The SteamVR frame generation changes are in Dishonored 2 only for now; Death of the Outsider keeps its v1669 behaviour.

## SteamVR frame generation

- **As smooth as Virtual Desktop.** Real and generated frames now alternate on a steady rhythm, for example 45 real and 45 generated at 90 Hz.
- **Frame delivery E is the default.**
- **New VR Settings row: SteamVR cadence, Auto / 2 / 3.** It sets how often a real frame is shown: every 2nd or every 3rd refresh.
- **Auto starts at every 2nd refresh.** It moves to every 3rd only when about 15 % of real frames miss their refresh over roughly 10 seconds, so short heavy moments change nothing.
- **At 120 Hz** a game that cannot hold 60 real fps now settles on every 3rd refresh instead of stuttering between 2 and 3.
- **If the game can hold your headset's full refresh rate,** it shows a real frame every refresh and generation turns itself off.
- **No more wrong or flat frames.**
- **Generation off runs the game uncapped.**
- **Cheaper generated frames.**

## Recommended settings

- Mod resolution 1.0. At 1.1 the game plus generation no longer fits two refreshes at 90 Hz.
- Frame delivery E, SteamVR cadence Auto.

## Known limits

- At 90 Hz the real rate is capped at 45 fps. Use 120 Hz for 60 real plus 60 generated, if your PC can hold it.
- Entering a heavy area can give a few seconds of uneven rhythm before Auto settles.
- Steam Link's own pipeline adds some latency. This is outside the mod.
