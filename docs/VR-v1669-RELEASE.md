# VR v1669: physical hands and weapons, NPC grab, steadier frame pacing (release, 2026-12-07)

Dishonored 2 **v1669** and Death of the Outsider **v145964**. Everything below is new since v1598, the last release.

## Physical hands

- **Hands are solid.** Palms, fingers and forearms collide with each other and with held weapons instead of passing through.
- **Steady arms.** A hand holding a weapon gives only a little when something pushes it; past its strength it holds still instead of sinking in or jumping.
- **No lag.** Hands follow your controllers exactly in free air and only stop where they touch something.
- **Softer fingers.** Fingers bend a little around objects and keep their shape; the trigger finger follows how far you press the trigger.

## Weapons

- **Real weapon shapes.** Every weapon and attached upgrade, in both games, collides with its own mesh shape.
- **Weapons block each other.** Sword against gun, gun against gun, dual-wield copies and a sword in the left hand all stop at the surface, including fast swings.
- **Weapons push props** by their real shape.

## NPCs

- **Grab an NPC's hand, arm, chest or leg with grip.** He stays standing and his arm, head or chest follows your hand.
- **Pull hard to topple him.** A long, firm drag or a very hard yank puts him into ragdoll; walking, turning or waving with his hand held does not.
- **Talk is on Y.** Grip chokes only when the game offers a choke or your hand is at the neck, so trying to talk no longer starts a choke.

## Frame pacing and Spacewarp

- **Steadier frame pacing on every runtime and refresh rate.** The real frame rate follows what the game can hold, for example 45 fps at 90 Hz, 40 or 30 fps at 120 Hz, with Spacewarp filling the frames in between at an even rhythm.
- **SteamVR:** fixed generated frames arriving late at 120 Hz, and a slow return to full speed after a short heavy moment.
- **Cleaner Spacewarp** around fingers, hands over your body and glass.
- **No more freeze** the first time Spacewarp starts.
- **DLSS Quality uses NVIDIA's newer Transformer model.** New launcher setting Settings > DLSS model (Transformer or the faster CNN).

## Death of the Outsider

- **NPC grab works.**
- **Grenades follow your real throw** and leave your hand when you let go.
- **The Voltaic Gun no longer flickers** after loading a checkpoint.

## Launcher

- **New layout:** Settings for the main options, a new **Features** tab with sub-tabs, and a new **Logs** tab (what is recorded, disk use, open, zip and delete logs).
- Shorter help texts that always fit.
- **Contact vibration is softer**, and all vibration is a little weaker.

## Before you start

- **First launch: start the game once without VR.** In its video options set Display mode to **Windowed** and Resolution to **1280x720 or 1920x1080**, then launch VR.
- **Pimax and other SteamVR headsets: start SteamVR first,** then launch from the launcher.
- **With Spacewarp on, on SteamVR, Meta and other runtimes (everything except Virtual Desktop): aim for a stable half refresh rate.** Set the mod's resolution and the game's graphics settings so the game holds half the headset rate steadily: **45 fps at 90 Hz, 36 fps at 72 Hz, 60 fps at 120 Hz.** Spacewarp then fills every other frame at an even rhythm.
- **Virtual Desktop (VDXR)** runs frames on its own thread, so Spacewarp there can follow a variable frame rate.
- **Performance guide:** [docs/PERFORMANCE.md](https://github.com/Hollownett/dishonored2-vr/blob/main/docs/PERFORMANCE.md).

## Known issues

- **Death of the Outsider is a preview.** Not every mission has been played through in VR yet.
- **NPC legs** can be held but don't follow your hand.
- **Virtual Desktop** keeps its own pacing and does not drop below half rate when the game is slow.
- **Very fast swings** can still let a hand sink into a weapon for a moment before it is pushed out.
- **Spacewarp** can still show artifacts with fast hand motion close to your body. Turn off other frame generation (Virtual Desktop SSW, Meta ASW); the launcher turns SteamVR Motion Smoothing off for you.
- **Grip and trigger:** sometimes the game ignores the first grip press. Press again.
