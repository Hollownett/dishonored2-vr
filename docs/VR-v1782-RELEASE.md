# VR v1782: valves turn on held grip again

Dishonored 2 **v1782** · Death of the Outsider **v145976** · launcher **v1782**

Changes since the public **v1780** release:

- **Valves are hold-to-turn again.** Hold grip on a valve and the mod keeps the game's Use action held for the whole turn. The game turns the wheel at its native speed for the full travel. The experimental hand-motion gate in v1780 could pause the wheel part-way when the hand was still or slow; it is no longer installed in either game. As in the native game, a wheel that does not lock on release runs back down if you let go before it finishes.
- **Less repeated work when pointing at props.** Convex hulls are reused across instances of the same bottle, plate, rail or door handle instead of being rebuilt for every new Havok shape pointer. The first instance of each unique shape still builds once.
- **The default-on diagnostic writers are off.** `prop-hulls.jsonl` and `afw.log` are now written only when diagnostic logging is enabled. This keeps the duplicate hull dumps and the multi-megabyte AFW log out of normal play. In the captured v1780 bundle, 4,422 hull rows represented only 392 distinct shapes, and the AFW log was 5.9 MB.
- **DOTO v145976 includes the same changes** as D2 v1782.
- **Launcher v1782 installs both updated mods.** Locomotion, turning, frame generation and the v1780 renderer and settings defaults are unchanged.

The held-grip valve fix was retested and confirmed working by the user.

## Known issues

- Some short hitches can still occur during level loading or the first use of a new asset. They are separate from these changes.
- Enabling diagnostic logging can still produce severe hitches, including around weapon selection. Keep it off for play.

## Verification note

The prop-hull work was measured with an offline replay: one build per unique shape instead of rebuilding for every logged instance. It reduces repeated CPU and disk work during play, but was not measured as a per-interaction frame-time reduction in a headset.
