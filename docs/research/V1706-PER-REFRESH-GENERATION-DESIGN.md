# Per-refresh generation on SteamVR: design (2026-12-09)

## Why the current options fail (v1705 headset session, 12:44-12:47, 90 then 120 Hz)

- D (pinned): the mod made the game wait 10.4 ms a frame at 90 Hz and held it at 30 fps, when the same room ran at
  about 22 ms (45 fps) without that wait. At the session's end it was pinned at k=6 at 120 Hz.
- A/B (reserved slots): the game was not throttled (wait about 0 ms), but its fps swung between 11 and 51 per 10 s window.
  - Locate to display took 100-250 ms.
  - 29 % of refreshes were holes, 15 % of real frames were late, and 869 of 4055 generated frames were dropped.
  - GPU lag was 48.7 ms.
- Cause: at each real Present, up to 11 generated passes of about 3.5 ms each (estimated) are queued at once on the
  game's own GPU queue. That burst of up to about 38 ms sits ahead of the next game frame, which stretches it, so the
  next plan is longer. Total pass count per second is refresh minus fps either way. The burst and the waste are the
  problem, not the total.
- The lab missed this because a generated pass costs nothing there.

## Target behaviour

1. The game is never held back by the mod (no pinned pacer, no half rate) when frame generation is on.
2. Every refresh shows either a real frame placed for its actual display time or one generated frame made for that
   refresh from the newest finished real frame and the freshest pose. Nothing is planned ahead in batches.
3. Generation never queues ahead of the game's own frame on the game's GPU queue.

## Design

- Snapshot at the real Present. Copy what a pass needs into one snapshot set, a ring of 3:
  - GPU: colour, depth per eye, rig mask, motion if used, glass and held side, with the previous set as history.
  - CPU: the rendered cameras and views, display times, `sw_play_`/`sw_hand_off_`/`sw_prev_`, hand histories,
    jitter, and the turn and walk lines.
  - Every `X_frame_==alternate_frame` guard becomes `snap.frame`.
- Passes run on the mod's own D3D11 device. The inputs are shared stores, using the `make_store` pattern, ordered by
  the game's fence. The passes are already device-agnostic (`SpacewarpPass`/`SpacewarpV2` take a device and SRVs).
- The frame thread generates one slot ahead. While it sends slot N it starts the pass for slot N+1 from the newest
  snapshot and the pose predicted for N+1. A pass not finished by its send time means repeat the last image (counted).
  This is needed because own-device work behind a busy game queue waits p50 2 ms and p90 8.5 ms even at +7 priority
  (V1689-LAZY-COPIES.md). An unprivileged DLL cannot get a runtime compositor's realtime GPU priority, and D3D12 does
  not change that.
- Real frames: one that lands on time is sent as is, and its re-placement is skipped when the pose has barely moved.
  A late one is treated like a generated slot.
- Batch planning (`slot_generate_`, `kMaxGen` plans) is deleted at the end.

## Costs and risks

- GPU load: refresh minus fps passes a second at about 3.5 ms each, estimated. That is about 30 % of the GPU at
  120 Hz with a 30 fps game. Stage 0 measures the real figure.
- Possible problem: R32 depth may not share as a legacy handle. Probe it, and fall back to an NT handle or another format.
- Cross-thread snapshot ownership.
- Late hand re-placement on SteamVR is unverified.

## Stages, each with a lab gate before the headset

0. Measure:
   - A GPU-timestamp span around the pass in the status file.
   - A lab GPU contention model: one GPU with a game queue and an own queue. Game frames are non-preemptible chunks,
     and the own queue is served at chunk boundaries. A pass costs `LAB_GEN_MS`. Trace replay is CPU+GPU work, so
     stolen GPU time stretches game frames.
   - Gate: batched v1705 must reproduce the headset collapse (GPU lag near 49 ms, fps swinging, drops) before the
     model is trusted.
1. Snapshot refactor, still on the game device at Present. Gate: lab metrics unchanged.
2. Device move, with passes on the own device and still batch-planned. Gate: lab with `LAB_OWN_DEVICE=1` unchanged,
   and the game no longer slowed by the contention model.
3. Per-refresh generation, one slot ahead. Gate: frozen share, jump p99 and real fps against v1705 and D under the
   contention model.
4. Headset A/B against D. Then delete batch planning and the pinned pacer.

## Stage 0 result: lab contention model (LAB_GEN_MS, opt-in)

Each queued pass adds LAB_GEN_MS of GPU time ahead of the next real frame. The game is modelled with a fixed 22 ms of
work and LAB_GPU_TAIL 12 or 18 ms, 1 run each:

| | real fps unset / 3.5 ms | gpu_lag unset / 3.5 ms |
|---|---|---|
| 90 Hz, tail 12 | 43.2 / 37.8 | 2.3 / 3.7 |
| 120 Hz, tail 12 | 38.7 / 35.8 | 5.4 / 4.1 |
| 120 Hz, tail 18 | 39.0 / 35.4 | 4.1 / 4.9 |

- A pass cost removes 7-12 % of real fps.
- The model does not reproduce the headset collapse: GPU lag stays under 5 ms against the headset's 49 ms, and fps
  does not swing. The lab's one-frame-in-flight gate bounds it.
- The batched-generation hypothesis is therefore not confirmed. The headset swings (11-51 fps) may have another cause:
  the GPU queue depth, the room, or the own-device copies.
- The design's stage order stands, but stage 0 now needs the real figure from the headset: a GPU timestamp span around
  the generated passes and the game's own GPU frame time in the status file.
