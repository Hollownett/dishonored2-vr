# VR v1782 / DOTO v145976: hold grip and the valve turns

A valve wheel is the game's native held-Use interaction again:

- Hold the grip while the valve is the target and the mod keeps the game's Use held.
- The game's own crankable update turns the wheel at its authored rate for the full travel.
- The hand-motion gate added in v1669 is gone from the runtime. It paused the crankable update
  when the hand was still or slow, so a valve could stop part-way and a quick re-grip lost progress.

This applies to Dishonored 2 and Death of the Outsider alike (shared source and DOTO port).
Locomotion, turning and other controls are unchanged.

The last D2 v1780 and DOTO v145975 sessions in the live artifacts showed the regression:
crank frames had more idle/fallback frames than earned runs, and DOTO paused the game's
crankable update 246 times while the player kept trying to turn the valve. See
`reports/2026-12-18-v1782-valve-hold/report.md` in the workspace.
