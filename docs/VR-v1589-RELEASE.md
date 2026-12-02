# VR v1589: adaptive Spacewarp, much smoother SteamVR, refresh-rate switching (release, 2026-12-02)

Dishonored 2 **v1589** and Death of the Outsider **v145892**. Everything below is new since v1575, the last release.

## Adaptive Spacewarp (Virtual Desktop and SteamVR)

- **Spacewarp Auto (the default) now adapts to the game's frame rate** instead of locking the game to half the headset rate.
  - When the game is fast enough, it runs at its own rate and generated frames only fill the slots it misses.
  - Every frame, real or generated, is placed at the moment it is actually shown, so turning and walking stay even.
  - Works at any headset refresh rate: 90 Hz is no longer needed.
- **Spacewarp Always (half rate)** in the launcher keeps the fixed half rate as before (45 fps at 90 Hz, a generated frame in every other slot).

## Much smoother SteamVR

- **On SteamVR, every frame is now handed to SteamVR from one dedicated thread**, real and generated alike.
  - Before, the generated frame was sent from the game's own render thread, which SteamVR could block for several milliseconds at a time: freezes and stutter.
  - Now the game never waits for SteamVR because of a generated frame, and each real frame lands at the start of its own refresh.
- An empty file `no-xr-frame-thread` in the mod's `build` folder brings back the old way.
- **SteamVR needs graphics headroom:** SteamVR, Steam Link's video encoding and the game share one graphics card. If you see stutter on SteamVR, set SteamVR's resolution to its recommended value (SteamVR > Settings > Video) rather than a higher supersampling.

## Changing the refresh rate while you play (both runtimes)

- **Switching the headset between 72, 90 and 120 Hz during play is now followed.**
  - Before, after playing at 120 Hz once, the mod kept timing everything for 120 Hz until you restarted the game: choppy motion at 90 or 72 Hz.
- **Menus no longer leave the frame rate low.** Opening the journal or upgrade screen on SteamVR could make the mod mistake SteamVR's slowdown for a new refresh rate and stay at about 15 frames per second after closing it.

## Fixes

- **Stick turning far from the middle of a map no longer shakes the view** with Spacewarp on (half rate). The step was scaled around the map's origin, so the farther you were from it, the more it shook.
- **Fewer thin white lines in generated frames** around your arms, sleeves and a held sword or object.

## Before you start

- **First launch: start the game once without VR.** In its video options set Display mode to **Windowed** and Resolution to **1280x720 or 1920x1080**, then launch VR.
- **Pimax and other SteamVR headsets: start SteamVR first,** then launch from the launcher. The launcher does not start SteamVR by itself.
- **Performance guide:** [docs/PERFORMANCE.md](PERFORMANCE.md).

## Known issues

- **Death of the Outsider is a preview.** Not every mission and side quest has been played through in VR yet.
- **A thin line can still show** in generated frames where a held sword comes close to your other hand, and in Death of the Outsider around the arms.
- **SteamVR is smoother than before but not yet as smooth as Virtual Desktop,** most of all with a high SteamVR resolution.
- **Spacewarp:**
  - Game animations, such as guards walking or talking, can look less smooth than your head, hands and turning when the game runs below the headset rate.
  - It can show visual artifacts, most of all with fast hand motion right at your body.
  - Turn off other frame generation: Virtual Desktop's Synchronous Spacewarp, Meta's ASW, SteamVR's Motion Smoothing (the launcher turns SteamVR's off for you while SteamVR is closed).
- **Quitting on Virtual Desktop** can freeze the picture for about 4 seconds before the game closes. This is the Virtual Desktop runtime shutting down and is harmless.
- **Grip and trigger:** sometimes the game ignores the first grip press. Press again.
- **Voltaic Gun (Death of the Outsider):** the gun or its bolt can sometimes be drawn in the wrong place, or show the wrong bolt type. After moving the sword between your hands and dropping it, the gun can start jumping between two places.
- **Dual wield (Dishonored 2):** while you slide, the copied weapon in your other hand is not drawn in that hand.
- Glass objects can look doubled while you move with Spacewarp on.
- Sometimes the weapon wheel selects a different weapon than the one you pointed at.
