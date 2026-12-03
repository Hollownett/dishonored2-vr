# VR v1598: cleaner Spacewarp around hands, weapons and glass, no lens dirt (release, 2026-12-03)

Dishonored 2 **v1598** and Death of the Outsider **v145900**. Everything below is new since v1589, the last release.

## Spacewarp: cleaner hands, weapons and glass

- **Thin lines in generated frames are fixed** where a held weapon comes close to your other hand, your sleeve or a weapon in your other hand, in both games.
  - Each held weapon now moves with the hand that actually holds it, even where two weapons cross.
  - Arms and fingers are told apart properly, so a sword pointed into your other sleeve, or two hands touching, no longer tear a gap that shows the background.
- **Glass objects no longer look doubled.**
  - Bottles, glasses and glass in your hand now move at their own depth.
  - Windows and display cases keep the depth of what is behind them, so the room seen through a window stays steady while you walk.

## No more lens dirt

- **The floating specks and scratches in front of your eyes are gone.** The game paints a lens-dirt photo over bright light (meant for a flat screen camera look); in VR it looked like a layer of particles floating in front of you.
- An empty file `lens-dirt` in the mod's `build` folder brings back the game's look.

## Fixes

- **Voltaic Gun (Death of the Outsider):** after moving the sword between your hands and dropping it, the gun no longer jumps between two places.

## Before you start

- **First launch: start the game once without VR.** In its video options set Display mode to **Windowed** and Resolution to **1280x720 or 1920x1080**, then launch VR.
- **Pimax and other SteamVR headsets: start SteamVR first,** then launch from the launcher. The launcher does not start SteamVR by itself.
- **Performance guide:** [docs/PERFORMANCE.md](PERFORMANCE.md).

## Known issues

- **Death of the Outsider is a preview.** Not every mission and side quest has been played through in VR yet.
- **A thin line can still show** in generated frames where your bare hands touch each other.
- **Bottles and glasses can still show slight ghosting** while you walk with Spacewarp on.
- **SteamVR is smoother than before but not yet as smooth as Virtual Desktop,** most of all with a high SteamVR resolution.
- **Spacewarp:**
  - Game animations, such as guards walking or talking, can look less smooth than your head, hands and turning when the game runs below the headset rate.
  - It can show visual artifacts, most of all with fast hand motion right at your body.
  - Turn off other frame generation: Virtual Desktop's Synchronous Spacewarp, Meta's ASW, SteamVR's Motion Smoothing (the launcher turns SteamVR's off for you while SteamVR is closed).
- **Quitting on Virtual Desktop** can freeze the picture for about 4 seconds before the game closes. This is the Virtual Desktop runtime shutting down and is harmless.
- **Grip and trigger:** sometimes the game ignores the first grip press. Press again.
- **Voltaic Gun (Death of the Outsider):** the gun or its bolt can sometimes be drawn in the wrong place, or show the wrong bolt type.
- **Dual wield (Dishonored 2):** while you slide, the copied weapon in your other hand is not drawn in that hand.
- Sometimes the weapon wheel selects a different weapon than the one you pointed at.
