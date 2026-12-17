# VR v1780: smoother SteamVR Spacewarp and fewer shader hitches

Dishonored 2 **v1780** · Death of the Outsider **v145975** · launcher **v1780**

Changes since the public **v1739** release:

- **Spacewarp feels smoother on SteamVR** — fewer repeated frames in heavy scenes. The default — a steady real frame every other refresh with a generated frame between — stays the default for both games on SteamVR.
- **Less first-use shader hitching.** The remaining mod shaders that were compiled during play now use the disk shader cache. This removes the long compile pauses seen when a new weapon, ability or UI element first appeared. The first launch after an update still fills the cache, so it may be briefly less smooth; later launches benefit from it.
- **Virtual Desktop is free-running:** the game runs at its own frame rate and the mod generates frames only for refreshes that need them. This is the mod's own Spacewarp — not Virtual Desktop's Synchronous Spacewarp (SSW), and separate from the experimental free-running choices in VR Settings. Keep VD's SSW disabled.
- **New experimental free-running frame-delivery options** are available in VR Settings. They are not recommended: they stuttered on both games in testing.
- **Launcher now enables sun-shadow time slicing by default** for both games. An old config that turned it off is backed up and replaced; custom configs with other cvars are untouched.
- **Launcher applies the Settings page when Launch is pressed** — unsaved Spacewarp or Performance-mode changes can no longer contradict what the page shows.
- **Reduced frame overhead** from faster FSR/DLSS sampler handling and spreading the full status update across six frames instead of one.
- **DOTO v145975 gets the same changes** as D2 v1780 (frame generation, sampler cache, status, shader cache).

## Known issues

- Some short hitches can still occur during level loading or the first use of a new asset. They are separate from the shader-cache fix.
- Enabling diagnostic logging can produce severe hitches, including around weapon selection. Keep it off for play.
