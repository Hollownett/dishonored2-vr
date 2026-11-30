# VR v1570: Death of the Outsider in VR (preview), a new Spacewarp, solid arms and body holsters (release, 2026-11-30)

Dishonored 2 **v1570** and Death of the Outsider **v145875**. Everything below is new since v1457, the last release.

## Death of the Outsider in VR (new, preview)

The launcher now installs and starts Death of the Outsider as well as Dishonored 2.

- **Billie's powers:**
  - **Displace** aims along your hand.
  - **Foresight** keeps your head tracking while you scout, with a short fade when you snap back.
  - **Semblance** works from a choke.
  - **Void Strike** charges with the sword.
- **Voltaic Gun on your forearms:**
  - The gun is drawn on the forearm and stays there while firing. The right one is an exact mirror of the left.
  - Each hand fires its own gun with its own bolt type, chosen on that hand's wheel.
  - Hold the trigger for a charged shot.
  - Both guns stay on your forearms, and their bolts lie in the rail along the barrel, also while that hand holds the sword or an item.
  - A hand holding the sword never fires its forearm gun.
- **Hook Mine:** hold the trigger for 0.3 s to switch it between lethal and non-lethal. A mine you throw by hand sticks where it lands.

## Spacewarp: rebuilt (both games)

- **No more trembling.** The image no longer shakes when you stand still, walk or turn.
- **A new frame generator, on by default.**
  - Your hands, arms and held weapons move as whole pieces.
  - The place a hand uncovers is filled with what is behind it, never smeared hand colour.
  - The sword, the belt and your hands at your body show far fewer tears and trails.
  - Weapons on your hip and items on your belt move with your body: no more ghosting while you walk.
  - It costs about 15 % less GPU time than before.
  - An empty file `no-spacewarp-v2` in the mod's `build` folder brings the old generator back.

## Solid arms and body holsters (both games)

- **Solid arms.** Your elbow bends around walls and door frames instead of passing through them.
  - A hand or weapon cannot pass through your other forearm.
  - An empty hand rests on a surface instead of stopping 4 cm short of it.
- **Holsters on your body.**
  - The belt is at your hips and the shoulder holster is over your shoulder, where the body is drawn.
  - The holstered gun stays on your hip while you move.
- **Belt and inventory.**
  - Grenades and mines go back into the inventory when you let go of them slowly at your belt. Squeeze there and pull to take them again.
  - The Heart goes back at your left chest.
  - The slot icons show the game's own art.
- **Recoil.** Guns kick in your hand when they fire.

## Hands and fingers (both games)

- Fingers stop at surfaces and do not sink into them.
- A palm lies flat on a wall, and the thumb stays on top of an edge.
- Fingers close quickly and smoothly.

## Controls (both games)

- **Cancel a power with the grip.** While you aim a held power with the trigger, the grip cancels it instead of casting it (issue #6).
- **Bodies and pockets on the trigger (Dishonored 2).** Picking up a body with a held trigger and pickpocketing no longer miss presses while a gun is drawn in your other hand.
- **Possession (Dishonored 2).** The stick moves your host where you look.

## Also new

- **AFW in performance mode**, VR Stereo Hub's open-source warp, added by Indurhra (PR #7). Thank you.
- **DLSS** always starts with output regions, so it no longer falls back to FSR 3.
- **Loading a save during play** no longer crashes the Linux builds.
- **Second gun after taking a mine.** No second gun appears on the right forearm any more.

## Before you start

- **First launch: start the game once without VR.** In its video options set Display mode to **Windowed** and Resolution to **1280x720 or 1920x1080**, then launch VR.
- **Performance guide updated:** [docs/PERFORMANCE.md](PERFORMANCE.md).

## Known issues

- **Death of the Outsider is a preview.** Not every mission and side quest has been played through in VR yet.
- **Spacewarp is on (Auto) by default.**
  - It can show visual artifacts, most of all with fast hand motion right at your body.
  - On SteamVR it can cause short freezes now and then. If it does, set Spacewarp to Off.
  - When VR starts, you may see a flat screen or two black screens for a few seconds. Wait: VR starts by itself.
  - Turn off other frame generation: Virtual Desktop's Synchronous Spacewarp, Meta's ASW, SteamVR's Motion Smoothing.
- **Grip and trigger:** sometimes the game ignores the first grip press. Press again.
- **Voltaic Gun (Death of the Outsider):** the gun or its bolt can sometimes be drawn in the wrong place, or show the wrong bolt type.
- Glass objects can look doubled while you move with Spacewarp on.
- Sometimes the weapon wheel selects a different weapon than the one you pointed at.
