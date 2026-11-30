# VR v1575: smooth turning with Spacewarp, smooth slow motion, AFW performance mode, easier chokes and chain climbing (release, 2026-11-30)

Dishonored 2 **v1575** and Death of the Outsider **v145880**. Everything below is new since v1570, the last release.

## Smooth turning with Spacewarp (both games)

- **Stick turning is now smooth with Spacewarp on.**
  - Before, turning often dropped to half the frame rate, most of all away from the middle of a map.
  - Turning is now even at any headset refresh rate.
- An empty file `turn-game-time` in the mod's `build` folder brings back the old turning.

## Smooth slow motion (both games)

- **Executions in the kill cam, the power wheel and other slow-motion moments are no longer a slideshow.**
  - The world now moves every frame in slow motion, as it already did with Bend Time.
  - Slow motion lasts exactly as long as before.
- An empty file `slow-motion-ticks` in the mod's `build` folder brings back the old stepped slow motion.

## Chokes (both games)

- **Either free hand can choke.** Before, only one hand listened to the grip (your main hand, or the other hand while the main hand held the sword).
- **Close your hand while you reach.** A grip you close on the way to the neck now starts the choke as soon as the game shows the prompt. You no longer have to let go and squeeze again.
- A partial squeeze, about a third of the way, is enough.
- A hand that holds the sword or a gun still never chokes, so stabs from behind stay stabs.

## Performance mode now uses AFW (both games)

- **Performance mode is an alternative to the default Spacewarp.**
  - The game draws one eye per frame and **AFW**, VR Stereo Hub's open-source warp (added by Indurhra), rebuilds the other.
  - Arms and hands stay steady in motion; the image is slightly softer.
  - Try it if Spacewarp shows artifacts you notice or causes freezes on SteamVR.
- **The launcher's Performance mode row is now Off / On (AFW).** The older built-in warp is gone from the launcher; if you had it selected, you now get AFW.
- Spacewarp stays on by default. Performance mode and Spacewarp never run together: turning one on turns the other off.

## Climbing chains and ladders (both games)

- **Stick forward climbs, stick back goes down,** wherever you look. Before, the game mixed in your head's tilt, so you had to wiggle the stick up and down to climb a chain (for example in the Dishonored 2 tutorial).

## Before you start

- **First launch: start the game once without VR.** In its video options set Display mode to **Windowed** and Resolution to **1280x720 or 1920x1080**, then launch VR.
- **Pimax and other SteamVR headsets: start SteamVR first,** then launch from the launcher. The launcher does not start SteamVR by itself.
- **Performance guide:** [docs/PERFORMANCE.md](PERFORMANCE.md).

## Known issues

- **Death of the Outsider is a preview.** Not every mission and side quest has been played through in VR yet.
- **Spacewarp is on (Auto) by default.**
  - Game animations, such as guards walking or talking, can look less smooth than your head, hands and turning: the game itself still runs at half the headset rate with Spacewarp.
  - It can show visual artifacts, most of all with fast hand motion right at your body.
  - On SteamVR it can cause short freezes now and then. If it does, set Spacewarp to Off, or try Performance mode (AFW) instead.
  - When VR starts, you may see a flat screen or two black screens for a few seconds. Wait: VR starts by itself.
  - Turn off other frame generation: Virtual Desktop's Synchronous Spacewarp, Meta's ASW, SteamVR's Motion Smoothing.
- **A crash was reported in the Dishonored 2 tutorial** after the chain climb. If it happens to you, turn on **Save diagnostic logs** in the launcher, play to the crash and send the log zip.
- **Grip and trigger:** sometimes the game ignores the first grip press. Press again.
- **Voltaic Gun (Death of the Outsider):** the gun or its bolt can sometimes be drawn in the wrong place, or show the wrong bolt type.
- Glass objects can look doubled while you move with Spacewarp on.
- Sometimes the weapon wheel selects a different weapon than the one you pointed at.
