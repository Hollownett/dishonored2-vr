# DOTO v145971 G-vs-E headset test: E is the default; v1777 reverts DOTO's G default

Session: 2026-12-16 16:18:48–16:25:09, SteamVR (XR_VALVE / `steamvr meter on`), DOTO v145971
(v1776 source), 2268×2432, FSR 4 Native 100 %, shadow slicing on (engine defaults 1/1).

The user tested G and E in one session. Delivery log:

- default **G** (variant 6) at 16:18:50.8, active gameplay 16:19:39–16:21:09.5 (~90.1 s active);
- **E** (variant 4) at 16:21:09.9, then D/C toggles 16:21:48.8–16:22:03.3, then **E** again
  from 16:22:03.3 to exit 16:25:10. E1 = 38.7 s active, E2 = 181.6 s active (E total 220.2 s).

## Results

| DOTO active gameplay | G free-run | E + Auto |
|---|---:|---:|
| Active gameplay | 90.1 s | 220.2 s |
| Real fps | 68.05 | 46.09 |
| Real interval p50 / p95 / p99 | 13.91 / 19.20 / 24.00 ms | 22.13 / 24.99 / 32.26 ms |
| Real interval p99.9 / max | 77.8 / 811.5 ms | 40.0 / 1,032.7 ms |
| Steps: mean / step 2 / step 3 | 1.24 / 972 / 523 | 1.91 / 9,117 / 25 |
| Presented real / generated / repeat | 5,387 / **43** / **1,593** | 10,156 / **9,288** / **71** |
| Real : generated : repeat | 76.7 : 0.6 : **22.7 %** | 52.0 : 47.6 : **0.4 %** |
| New images / active second | **68.5** | **88.3** |
| Generated /s | 0.48 | 42.18 |
| Repeats /s | 17.68 | 0.32 |
| Engine gap mean / p95 | 8.58 / 13.16 ms | 10.02 / 14.19 ms |
| Presenter/pin state | `real_fps` 69.03, `refresh_fps` 80.65; `gen_fence_skip` **5,219**; `ring_overwrites` **670**; `empty` **333** | `k=2`, `pin.changes=0`, `pin.misses=102`; `work_ms` [9.05, 10.37]; `cost_ms` [17.83, 19.74] |
| E-path generated counters | — | scheduled 9,593 / submitted 9,288 / late 299 / unusable 91 / failures 0 |

E's two stretches were consistent: E1 46.56 fps, p95 24.96 ms, engine gap 9.23 ms; E2 46.00 fps,
p95 25.00 ms, engine gap 10.19 ms. `one_thread` pacing = `pinned-k2`; `pacer.k=2`; Auto never changed.

G's 68 real fps look faster, but 22.7 % of presented frames were repeats (1,593), it generated only 43
frames (fence guard skipped 5,219), and 670 real packets were overwritten before display. Its new-image
rate was ~68.5/s vs E's 88.3/s. This matches the user's report: **G stutters a lot and is unstable; E
is much smoother.** The earlier v145970 G run (75.3 fps, 16.2 % repeats) was a different session/scene;
this test does not reproduce that advantage.

## D2 v1776 vs DOTO v145971 (both E)

| E active gameplay | D2 v1776 E | DOTO v145971 E |
|---|---:|---:|
| Active seconds | 351.6 | 220.2 |
| Real fps | 44.64 | 46.09 |
| Real interval p50 / p95 / p99 | 22.24 / 29.33 / 37.38 ms | 22.13 / 24.99 / 32.26 ms |
| Intervals >22.2 / >33.3 ms | 50.5 / 2.8 % | 47.3 / 0.9 % |
| Generated / repeats | 14,319 / 526 | 9,288 / 71 |
| Repeat share | 1.7 % | 0.36 % |
| New images / active second | 85.37 | 88.27 |
| Engine gap mean / p95 | 10.90 / 19.35 ms | 10.02 / 14.19 ms |
| Pin work p50 / p95 | 17.60 / 23.13 ms | 9.05 / 10.37 ms |
| Pin misses / changes | 504 / 0 | 102 / 0 |

DOTO E is slightly faster and has a much shorter tail; both E modes now sustain about 45 real fps and
~88 new images/s. D2's game-side engine gap is still ~0.9 ms higher at the mean and ~5 ms higher at p95.
Both use the same source; the remaining difference is game/level/scene, not the mod's own hook stages
(~0.85 ms in D2, <1 ms in DOTO).

## G is weak on both games

| G active gameplay | D2 v1776 G | DOTO v145971 G |
|---|---:|---:|
| Real fps | 68.64 | 68.05 |
| p95 / p99 | 20.31 / 27.25 ms | 19.20 / 24.00 ms |
| Real / generated / repeat | 6,546 / 77 / 1,983 | 5,387 / 43 / 1,593 |
| Repeat share | 23.0 % | 22.7 % |
| New images / active second | ~69.5 | 68.5 |
| `gen_fence_skip` / ring overwrites / empty | 5,226 / 413 / 331 | 5,219 / 670 / 333 |

G behaves almost identically on both games in these sessions. It is the common weak path for this
guard/generation setup. DOTO keeping G as default is no longer supported by the data.

## Decision for v1777

**Default E + Auto for both D2 and DOTO.** G remains selectable through the VR menu or
`build/frame-delivery 6`.

- `game_traits::default_free_run_delivery = false` for DOTO as well as D2 (trait retained for future
  per-game overrides). The default block therefore selects E on strict runtimes; VD keeps its own E path.
- Help text returns to `E (default): ...`; `delivery_name(4)` again says `(default)`.
- D2 v1777 (help-text-only over v1776; same E k2 cap) and DOTO v145972 (E default) are built and
  packaged; D2 v1776 and DOTO v145971 remain the tested builds for this report.
