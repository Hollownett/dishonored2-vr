# Performance guide

This guide covers Dishonored 2 and Death of the Outsider: both games use the same settings.

Your headset shows a new image every refresh: 90 times a second at 90 Hz. A frame the game cannot finish in time would wait for
the next refresh. Spacewarp, on by default, fills that slot with a generated frame, so the headset still gets an image every
refresh. Below it are the settings that make each frame cheaper.

The mod's settings are on the launcher's **Settings** page and in game under pause menu > **VR Settings**. Performance mode is
in the launcher only and applies after Stop, then Launch VR.

## Before your first VR session

Start the game once without VR (flat), and in its video options set **Display mode: Windowed** and **Resolution: 1280x720 or
1920x1080**. A large or fullscreen desktop resolution costs GPU time while you play in VR and can make the first VR start slow.

## No frame-rate target needed (Spacewarp on)

With Spacewarp on, the game runs as fast as it can on every runtime; there is no rate to aim for.

- **SteamVR, Meta Link and other runtimes:** each real frame is shown in a refresh reserved for it when the game starts it,
  so it is never held back to an even half or third rate. Generated frames fill only the refreshes between two real frames,
  and each real frame is turned to the moment it is actually shown. Any frame the game finishes is shown: more real frames
  always look better. (The test switch `no-slot-pacing` in the mod's `build` folder brings back the old even half or third rate.)
- **Virtual Desktop (VDXR)** runs frames on its own thread and follows a variable frame rate the same way: the game simply
  runs as fast as it can.

Lowering the settings below still helps: every real frame is one less generated frame.

## Quick list

Work down this list, one change at a time, until the motion looks smooth to you.

1. **Spacewarp: Auto** (the default). It works at any headset refresh rate (72, 90 or 120 Hz): the game runs as fast as it
   can, and generated frames fill only the refreshes it misses. 120 Hz is a good choice too (see the example below).
2. **Resolution: 1.00x.** This is the biggest lever on the graphics card.
3. **Anti-aliasing: DLSS Quality** (NVIDIA RTX), **FSR 4 Quality** (AMD Radeon, where it can run) **or FSR 3 Quality**. These
   render fewer pixels and upscale them.
4. **Game, Shadow Quality: Low.** Shadows were about half of the game's GPU work in one heavy scene.
5. **Monitor view: Off.**
6. **SteamVR: set SteamVR's resolution to its recommended value** (SteamVR > Settings > Video) rather than a higher
   supersampling. SteamVR, Steam Link's video encoding and the game share one graphics card.
7. **Still not smooth?** Try **Spacewarp: Always (half rate)** with the headset at 90 Hz, or lower the settings above further.
   Without Spacewarp, try **Performance mode** instead; the two cannot run together.

## Example: about 100 fps on an RX 9070 XT

The author's own test in Karnaca's square, Dishonored 2, with the headset at 120 Hz. Virtual Desktop's performance overlay
showed about **100 fps**. That counts every frame the headset receives, real and generated together.

- Spacewarp: Auto
- Anti-aliasing: FSR 4 (80%)
- Virtual Desktop: Ultra quality preset, VDXR runtime
- Game graphics preset: Very High

## What each setting does

### Spacewarp (Off / Auto / Always)

The mod draws extra frames between the game's real ones. It moves each part of the last real image by its own motion:
- the world by your head's motion and the frame's depth;
- moving characters and objects by the game's own motion vectors;
- your hands, arms and held weapons as whole pieces, each with the hand that holds it, by your controllers;
- your body and legs, and what hangs on them, by the body the game draws;
- glass by its own depth: bottles, drinking glasses and glass in your hand move as objects, while windows and display cases
  keep the depth of what is behind them.
The place a hand or weapon uncovers is filled with what is behind it. The HUD, crosshair, prompts and markers are drawn again
at the right place. It costs about 1.8 ms of GPU time per eye on an RX 9070 XT.

- **Auto** (default): adaptive Spacewarp. The game runs at its own rate, and a generated frame fills only a refresh it misses.
  Every frame, real or generated, is placed at the moment it is actually shown, so turning and walking stay even. It works at
  any refresh rate, and follows you when you switch the headset between 72, 90 and 120 Hz during play.
- **Always (half rate)**: the game runs at half the headset rate and every second frame is generated (45 real frames at 90 Hz).
  Use it when your processor cannot keep the game steady, or if you prefer a fixed rate. Set the headset to 90 Hz for it:
  60 real frames at 120 Hz is a lot to ask, and 72 Hz leaves longer gaps to fill.
- **Off**: no generated frames. A late frame waits for the next refresh, and the headset's own reprojection, if it has one, fills
  the gap.

Things to know:

- **It needs an FSR or DLSS anti-aliasing mode.** That is the default on every GPU; while Spacewarp is on, the anti-aliasing list
  offers only those.
- **Only one frame generation at a time.** With Spacewarp on, switch off the others:
  - Virtual Desktop: Synchronous Spacewarp > Disabled (headset app > Settings > Streaming).
  - Meta Link: Asynchronous Spacewarp off (Oculus Debug Tool).
  - NVIDIA Smooth Motion and Lossless Scaling: off for the game.
  - SteamVR's Motion Smoothing is switched off for Dishonored 2 by the launcher, but only while SteamVR is closed: close SteamVR
    before Launch VR. The launcher puts it back when you turn Spacewarp off.
- **The first seconds.** When VR starts with Spacewarp on, the headset can show a flat screen or two black screens for a few
  seconds. Wait: VR starts by itself.
- **Runtimes:** smoothest with Virtual Desktop's own runtime (VDXR). On SteamVR every frame, real or generated, goes to SteamVR
  from one dedicated thread, so the game never waits for SteamVR and frames land at the start of their refresh. SteamVR is
  smoother than before but not yet as smooth as Virtual Desktop, most of all with a high SteamVR resolution. An empty file
  `no-xr-frame-thread` in the mod's `build` folder brings back the old SteamVR path. Meta Link works.
- **What it cannot fix yet:** bottles and drinking glasses can show slight ghosting while you walk; a thin line can show where your
  bare hands touch each other; very fast hand motion right at your body can show small artifacts. Game animations, such as
  guards walking or talking, can look less smooth than your head, hands and turning when the game runs below the headset rate.
- **Glass switches** (files in the mod's `build` folder): `spacewarp-glass` containing `held` limits the glass handling to glass
  in your hand, `off` turns it off. `spacewarp-glass-pane` containing a number sets how flat a glass must be to count as a
  window (default 36; 0 treats all glass as objects).

### Performance mode (Off / On AFW)

An alternative to Spacewarp. The game draws one eye per frame, alternating, and the other eye is rebuilt with **AFW**
(alternate frame warping), the open-source warp, added by the upstream port. It rebuilds that eye from the fresh eye and its
own last image, so arms and hands stay steady in motion; the image is slightly softer. Since v1575 it is the launcher's only
performance mode: the mod's older built-in warp is no longer offered, and a saved built-in setting opens as AFW.

- It saved about a third of the frame time in one headset test.
- Moving hands and objects can shimmer or show doubled in one eye.
- In this mode Off and SMAA anti-aliasing run as FSR 3, so they no longer save frame time.
- It does not run together with Spacewarp: turning one on turns the other off.

### Resolution (0.50x to 2.00x)

The render scale of each eye, per side. 1.50x is 2.25 times the pixels and 2.00x is 4 times; 0.75x is a little over half.
Your headset app (Virtual Desktop's quality preset, SteamVR's render resolution) has its own resolution setting, and the two
multiply, so raise only one of them.

### Anti-aliasing

Smooths jagged edges. The temporal modes (FSR, DLSS) also clean up shimmer over several frames, and their quality modes render
fewer pixels and upscale them. On first start the default follows your GPU: DLSS Quality on NVIDIA RTX, FSR 4 native on an AMD
Radeon that can run it (the mod checks), otherwise FSR 3 native.

| Mode | What it does | GPU cost | With Spacewarp |
|---|---|---|---|
| DLSS - quality (RTX) | NVIDIA's upscaler from about half the pixels | low | yes |
| DLAA (RTX) | DLSS at full resolution: the sharpest DLSS | high | yes |
| FSR 3 - balanced (67%) | AMD's upscaler from 67% of the width and height | low | yes |
| FSR 3 - quality (77%) | the same from 77% | medium | yes |
| FSR 3 - native | full resolution, no upscaling | high | yes |
| FSR 4 - quality / native | AMD's newer FSR, on Radeon cards that can run it | medium / high | yes |
| SMAA - edge anti-aliasing | edges only, no temporal pass: no ghosting, more shimmer | very low | no |
| Off | nothing: the fastest, edges shimmer | none | no |
| Game TAA | the game's own: moving things leave ghost trails in VR, not recommended | low | no |
| SSAA 125% | renders 25% more per side (about 1.6 times the pixels): very clean edges | very high | no |
| SSAA 200% + SMAA | renders twice per side (4 times the pixels): maximum clarity | extreme | no |

Choose SSAA in the launcher before you start: changing it mid-session rebuilds every VR surface, and Virtual Desktop can fault.

### Sharpening (Off / Low / Medium / High / Max)

Contrast-adaptive sharpening after upscaling. It costs little and helps most with the quality and balanced modes. Too high
makes edges grainy.

### Monitor view (Right eye / Left eye / Both eyes / Off)

What the desktop window shows while you play. Off is the fastest: the mirror costs GPU time and does not change the headset image.

### The headset's refresh rate

With Spacewarp Auto, any refresh rate works, including 120 Hz, and you can switch it during play. With Spacewarp Always, 90 Hz is the best fit.
Without Spacewarp, 72 Hz is the easiest to hold, and 90 Hz is smoother but leaves less time for each frame. Set it in your
headset app:
- Virtual Desktop: Settings > Streaming > Frame rate.
- Meta Link: Meta Quest Link app > Devices > Graphics Preferences > Refresh rate.
- SteamVR: Settings > Video > Refresh rate.

### Streaming: Steam Link and Virtual Desktop

Streaming to a Quest adds its own limits on top of the game's frame rate.
- **Steam Link:** a Quest 2 can decode frames more slowly than 90 Hz allows, and Wi-Fi drops pause the stream. If it stutters,
  set Steam Link's Target Bandwidth to a fixed value (about 150 Mbit/s) instead of automatic. Keep SteamVR's resolution at its
  recommended value: the encoder needs graphics card time too.
- **Virtual Desktop** copes best. Its runtime (VDXR) is also the smoothest for Spacewarp.

### Save diagnostic logs (Features page)

Keep it off unless you are recording a bug. It costs frame time and causes hitches.

## Why the game's frame rate is below the headset's

With Spacewarp Auto that is expected: the game runs as fast as it can, and the headset still gets a frame every refresh, real or
generated. With Spacewarp Always the game runs at exactly half the refresh rate by design. Without Spacewarp, a late frame
waits for the next refresh, so the headset shows half the refresh rate: 36 fps at 72 Hz, 45 fps at 90 Hz. The game is usually
only slightly too slow, not twice too slow, so lowering one setting can bring back the full 72 or 90 fps.

## If lowering Resolution changes nothing

The processor is the limit, and graphics settings will not help. Use Spacewarp (Auto, or Always if the game's rate jumps a
lot). Without Spacewarp, drop from 90 Hz to 72 Hz or turn on Performance mode.

## Game options that do nothing in VR

Screen Resolution, V-Sync, Field of Vision, Adaptive Resolution, Anti-aliasing, Depth of Field and Lens Flare. The mod sets or
replaces them. Use the mod's Resolution and Anti-aliasing instead.

## DLSS

DLSS needs your own `nvngx_dlss.dll` from another game. The launcher looks for one in your Steam games; if it finds none, point it
to one with **DLSS file**.

**DLSS model** (launcher Settings, under Anti-aliasing): **Transformer** (default) is NVIDIA's newer model, the sharpest in the
distance. **CNN** is the older one: about 0.8 ms per eye faster, softer, with more shimmer far away. It applies to DLAA and DLSS
Quality.
