# VR v1781 test candidate: interaction-path cleanup

This is a test-candidate note, not a published release announcement.

## What changed

- **Reuse prop hulls by geometry.** Havok gives every instance its own shape
  pointer. The prop-grip cache was keyed by that pointer, so every new bottle,
  plate, rail or door handle ran the convex-hull and grip-slab build again.
  A second cache keyed by hull key and convex-radius bits now reuses the built
  shape across instances. The first unique geometry still builds once.
- **Stop the default-on diagnostic writers.** `prop-hulls.jsonl` and
  `afw.log` were written even with diagnostics off. Both are now written only
  when diagnostic logging is enabled. The supplied bundle's prop-hull file had
  4,422 rows for only 392 distinct hulls (91% duplicate rows); its AFW log had
  23,026 lines, flushed one line at a time.

## Scope

- The log bundle that prompted this work was captured with **AFW as the active
  renderer**, not the v1780 default SteamVR Spacewarp. In AFW, wheel, readable
  and authored-view interactions intentionally leave single-eye alternation
  and render paired frames. That mode switch can cost frame time independently
  of the fixes here.
- No headset or live-game test was run for v1781. The prop-hull check passes,
  the DLL builds, and the full suite still hits pre-existing unrelated compiler
  failures. See `reports/2026-12-18-v1781-interaction-hitches/report.md` in
  the main checkout for measurements and the retest matrix.
