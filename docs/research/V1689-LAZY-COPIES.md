# v1689: lazy own-device copies (missed refreshes after generated frames), choke crash findings (2026-12-08)

## Headset v1688 (SteamVR, Steam Link, 120 Hz): what the logs show
- slot-trace (last segment, 1491 Ends): 143 display steps of 2 periods (9.6 %). 125 of them follow an End that showed a
  **generated** frame (23 % of generated-frame Ends), 15 follow a real frame (2 %).
- Lead (display time - End completion) of generated-frame Ends is bimodal: 51-54 ms (fine) and 45-46 ms (one period
  later; 75-85 % of those miss). Steam Link vrlink_pa: DegateSkipped/AppSlow 117 per 1000 frames (pinned v1669: 74-95).
- Steam Link also reports DecodeSlow on 36 % of frames at 120 Hz (headset decoder; not the mod).

## Cause
`XrOwnDevice::copy()` queued `Wait(game fence)` + copy on the own device's single queue at every release. The game's GPU
runs ~13 ms behind its CPU, so that wait sat in the queue for most of a frame, and anything the runtime queued on the
own device afterwards (SteamVR's xrEndFrame submit) waited behind it. Generated-frame Ends happen mid-game-frame, so they
hit it. GPU check (tests/xr_own_device_check.cpp, RX 9070 XT): an own-device signal right after a release behind a busy
game frame completes after 85 ms eager, 0.01 ms lazy.

Reference: PimaxXR (mbucchia/Pimax-OpenXR, same author as VDXR) keeps xrEndFrame short and lets a time-critical
submission thread own the blocking calls; nothing it submits waits behind the app's unfinished GPU work. Virtual
Desktop's SSW runs on the headset (motion engine on the last two frames); Steam Link has no equivalent, so the mod's
frame thread must never be late.

## Fix (v1689)
In slot mode the copy is queued only once the game's fence has passed: a pumper thread (THREAD_PRIORITY_HIGHEST)
waits on the fence event and queues copies in order; fence values stay fixed at release, so "finished" checks are
unchanged. Leaving slot mode drains the rest the old way. Knob `build/slot-eager-copies` = v1688 behaviour.
Status: `slots.end_by_kind` = [[Ends, mean End call us, calls over T/2] for real, generated, repeat];
`own_device.lazy_copies`. Success on the headset: generated "over T/2" near 0, skipped_refreshes near 0.

## Choke crash (not fixed)
v1688 crash: rva 0xcf551a in 0xcf4eb0 (composite collision cache child walk), NULL key list on the reuse path of
0xce6540 (0xce7183). The cache stream is out of step: parent cache of body 0x0100048c (dynamic compound, 22 instances,
maybe the guard) vs 0x0100001f (static compound, 2 instances) lacks its children. Neither is a mod hand body (ours are
spheres 0x255f/0x2560); destroyBodies' last argument only selects island bookkeeping. v1684/v1685 crashes are the same
class (collision-step input changed between count and use). Mod grab log shows no mod write to the guard. Decisive test:
chokes with `build/no-hand-body`; then a live read of the guard body's filter/shape/flags across choke entry.

## Headset v1689 (2026-12-08 19:15) and v1690
User: smoother overall, choke did not crash (hand bodies were ON), but image and hands tremble, some bad frames.
- Skipped refreshes 9.6 % -> 5.3 %. End call by kind (status end_by_kind): real 3.3 ms mean, 36 % over T/2; generated 3.9 ms,
  28 % over T/2; a repeat (no new image) 0.7 ms. SteamVR does GPU work per NEW image inside xrEndFrame, which waits behind the game
  on the GPU. Probe (RX 9070 XT): a small own-device copy behind game work p50 2 ms, p90 8.5 ms at any priority; +7 cuts the worst
  case 37 -> 10 ms. Absolute priorities are refused without privilege.
- Prediction horizon (display time - locate, xr-frame-timing): p50 118 ms (v1657 flow 120, v1659 pinned 87). Frames finish only
  ~1-6 ms before their slot, so most of it is inherent (Steam Link ~50 ms + two engine frames + GPU lag 15 ms + guard). Steam Link's
  reprojection corrects head rotation only: head-position and controller prediction noise reach the image (suspect for the shake).
- Holes 9.6 %: 293 game stalls (no Present for > 1.5 slots), 198 reserved frames late.
- v1690: in-headset A/B of the delivery (hold both stick clicks 1 s; pulses = variant + 1): 0 as configured, 1 layer pose = render
  pose (no stage 6 / late / hole moves), 2 = 1 + no generated frames, 3 the pinned pacer. Also `d2vr slots variant N` in
  vr-command.txt. Status slots.delivery_ab and slots.pred_drift {head_mm, head_deg, hand_mm, gap_ms, horizon_ms: [p50,p90]} =
  how far the runtime's prediction for one display time moves in one frame. Own device GPU priority +7 (no-own-gpu-priority).
- Open research: a D3D12 session with a high-priority queue (SteamVR's End work on a queue we choose) via tmp tool endcost.cpp;
  needs the headset connected (SteamVR said XR_ERROR_FORM_FACTOR_UNAVAILABLE when idle).
