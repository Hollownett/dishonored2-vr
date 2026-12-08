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
- v1690: in-headset A/B of the delivery (v1691: VR menu row "Frame delivery", A-D): 0 as configured, 1 layer pose = render
  pose (no stage 6 / late / hole moves), 2 = 1 + no generated frames, 3 the pinned pacer. Also `d2vr slots variant N` in
  vr-command.txt. Status slots.delivery_ab and slots.pred_drift {head_mm, head_deg, hand_mm, gap_ms, horizon_ms: [p50,p90]} =
  how far the runtime's prediction for one display time moves in one frame. Own device GPU priority +7 (no-own-gpu-priority).
- Open research: a D3D12 session with a high-priority queue (SteamVR's End work on a queue we choose) via tmp tool endcost.cpp;
  needs the headset connected (SteamVR said XR_ERROR_FORM_FACTOR_UNAVAILABLE when idle).

## Headset v1691 (2026-12-08 20:35, SteamVR / Steam Link 120 Hz) and v1692
User: A, B, C bad frames / misalignment while walking; "D" no bad frames but hands and world shake; weapon wheel broken.
- The A/B was broken: dxgi_probe copied slot_pacing and slot_replace from the knobs every Present, so B never turned re-place off and
  D never turned slot pacing off. Effective: A = B (generated frames on, re-place on), C = D (no generated frames, re-place on).
- Gaps between real frames (slot-trace): generation on R?R single gaps were mostly unfilled overall, but those holes sit in whole
  seconds with zero generated frames = the VR menu open (sw_keep_ off) while switching; in gameplay seconds holes were 1-10 %.
  Without generated frames ~46 % of gaps were a repeated frame (game ~70 fps on a 120 Hz grid) = the shake.
- Prediction drift per frame (slots.pred_drift): head 0.06 mm / 0.00 deg, hands 0.35 mm p50 -> prediction noise is not the shake.
- Wheel: "Create world UI surface: -10" (XR_ERROR_LIMIT_REACHED) every frame: the 4 generated-frame pools held the swapchains.
- v1692: default delivery = frames exactly as drawn (layer pose = render pose; no stage 6 re-place, no late / hole moves), as the
  Virtual Desktop path delivers; build/slot-replace restores v1689. Menu row Frame delivery now holds (set_slot_knobs applies the
  variant on top of the knobs): A as drawn, B v1689 pose moves, C no generated frames, D pinned pacer. Status delivery_ab
  {variant, replace, gen, pacing}, pool_yields, pools. A refused optional surface lowers the pool cap; the last idle pool is freed.
- Lab truth (world marker, smooth turn): re-place ON jump p99 0.1 deg, OFF 0.7-1.0 deg. The lab has no game clock ticks, no hands,
  no SteamVR reprojection; the headset decides.
- Not done: generation on demand at the refresh deadline (VD's headset SSW model). generate_spacewarp_ reads the game's live depth
  and camera records (overwritten during the next frame), so it needs a full input snapshot first. Worth it only if gameplay holes stay.

## Headset v1692 (2026-12-08 21:00) and v1693
User: A (as drawn) "movement quite smooth" but bad frames still; B and C bad movement / shaking hands; C and D no weapon wheel;
D very low frame rate; crash dropping a grenade.
- A's gameplay seconds with 4 pools: holes 5.1 %, missed reservations 1.3 %, late 0.9 %, SteamVR-skipped refreshes 1.9 %.
  After the wheel's surface took pools (392 yields, 2 pools left, 1803 pool skips): holes 14 %.
- Gap shapes (4 pools): '-' 31 %, 'G' 27 %, 'GG' 21 %, 'H' 11 %, 'HGG' 3 %: the nearest planned frame, drawn LAST (far slots
  first), finished after its slot while the farther ones were shown.
- Crash: same site as the v1688 choke (0xcf551a). Helper analysis: the parent collision cache of the composite pair
  0x01001a6c / 0x010007de lists 5 child caches; 3 end its stream block, the continuation block is gone (next NULL, count 0); with
  the stored query count non-zero the caller passes no key list -> NULL read. Neither body is a mod body; no ungated mod write found.
- v1693: menu-only surfaces (settings panel, controls card, pause-menu band) sleep after 3 s unused in plain gameplay and are made
  again between frames when a menu shows; pool give-way and regrowth run in prepare_overlays (also while not generating);
  nearest generated frame drawn first, its history keep deferred until the far passes ran (lab truth identical to far-first;
  build/slot-far-first = before); slot-trace "G" rows (slot, posted, done, display, m*10+shown); the fatal dump carries the
  physics world, body pool, motions and each body's owner (0x200 bytes) so the next crash names the pair.
- Lab note: compiling during a timing run produced a fake 10 deg / 55 gross row; never compile while the lab runs. 120 Hz / 29.6 ms
  rows report gross misses with re-place on and off (marker out of view; lab limit).

## Headset v1693 (2026-12-08 21:42) and v1694
User: "amount of frame artifacts same as before".
- Gameplay: holes 4.1 % at both 3 and 4 pools, so the wheel's pool give-way was not the cause.
- Hole shapes: 'GGH' 3.6 %, 'GH' 1.4 %, 'GGGH' 0.6 %. The next real frame was reserved 4 slots on, yet only 2 frames were generated.
- Cause: a pass's plan size plus the generated frames still in flight never exceeded 3 (pools - 1).
  - Every plan was cut by busy pools.
  - Each generated frame was posted ~77 ms before its slot (SteamVR on Steam Link predicts ~50 ms ahead; End ~50 ms before display).
  - It held its pool swapchain from its pass until the End after its slot.
- v1694: generated frames are drawn into 8 shared textures (XrOwnDevice::make_store), which are not swapchains and have no runtime limit.
  - The frame thread copies a frame into one raw double-wide chain (gen_out_) as it sends it: acquire, copy, release, End.
  - A store is free once that copy's fence passes or its frame is dropped.
  - build/slot-gen-chains = the pool chains.
  - Status: gen_stores, store_copies, gen_out_fail.

## Headset v1694 (2026-12-08 22:10) and v1695
User: fewer bad frames, but they still appear at a fairly even period.
- The stores worked: pool_skips 0, gen_out_fail 0, and holes rare in play.
- A detour: a cadence lock (real frames every k-th slot) was built and dropped. Its premise, "the VD path runs at half rate", came from a broken lab row. Release notes v1589/v1669 say VD runs the game at its own rate. Patch kept outside the repo.
- The real difference from VD: on VDXR every real frame goes through `retarget_real_` before its End.
  - The generation pass redraws it for its display time: the world along the walk/turn lines, the hands by their own step.
  - SteamVR slot mode instead showed real frames as drawn (A: beat against the game's 1/120 s clock) or moved the whole layer pose (old B: hands shook).
- v1695: in slot mode the retarget pass draws into the held eye image (`sw_retarget_into_`). `XrOwnDevice::recopy` then copies that mirror into the same runtime image again; copies run in order and `last_copy_value` covers it.
  - The generated frames use the same lines (`variable`).
  - Knob build/slot-no-retarget; the menu's Frame delivery B = as drawn.
- Marker lab, LAB_TRUTH, frame-to-frame jump p99:

  | Case | As drawn | v1695 |
  |---|---|---|
  | 120 Hz / 13.6 ms | 0.72° | 0.12° |
  | 120 Hz / 16.6 ms | 0.22° | 0.10° |
  | 90 Hz / 13.6 ms | 1.44° | 0.56° |

  Real fps unchanged; the slots suite passes.

## Headset v1695 (23:03) and v1696
User: A is smooth, but strange frames with bad alignment to the view appear whatever they do, moving or standing.
- 80 s of play in A: 5.1 % holes (repeats), 2.3 % missed reservations, 1.1 % late real frames. About 8 % of refreshes (10/s at 120 Hz) show an old image.
- Hole shapes: 'GGGH' 6.9 % of gaps (kMaxGen 3 when the game dips to ~25-30 fps); 'H' 1.9 %.
- Missed reservations: real frames done 0-14 ms after their slot (mostly 0-6). guard_ms sat at its 1 ms floor (p95 of misses).
- v1696:
  - kMaxGen 5 (extra arrays 6); the stores make room for them.
  - Guard percentile 97 (99 was tried; a GPU-bound lab cell lost fps at every guard, within noise).

## Headset v1696 (2026-12-08 ~23:2x) and v1697
User:
- Still the same bad frames: "a view from a different angle flashes"; both eyes, very big, several per second or about one per second.
- Option D (pinned) never shows them.
- Virtual Desktop (VDXR) is perfect.
- SteamVR crashed during an execution: 0xd1befd, three hknp workers at once, the same site as v1685.

Findings:
- v1696 halved plain repeats (9.7 -> 5.1/s), but the user saw no change: plain repeats are not the flash.
- The marker lab never reproduced it:
  - with late frames only, it was clean;
  - with SteamVR's End-stall model, pinned D was the WORST, the opposite of the headset, so that stall model is not evidence.
- Every truth lab assumes OpenXR's "the last released image is shown" (keep_last_released). That has never been verified on SteamVR.
- Slot mode is the only mode that submits a layer naming the eye chains while the next real frame's images are acquired and held:
  - holes and missed slots after a real frame, 2.5-6/s in the v1695/v1696 traces;
  - pinned D never holds an image across an End.
  If SteamVR shows the latest acquired image there, the flash is a newer or not-yet-copied image with an older pose.
- v1697 removes the case without needing to know:
  - after a real frame's End, the frame thread snapshots its eye mirrors into rep_store_ (XrOwnDevice::copy_region);
  - a repeat of it is copied into gen_out_ and released before its End (send_store_).
  - Status slots.fresh_repeats [sent, failed, snapshots]; build/slot-old-repeats; menu Frame delivery B = v1696.
  - Lab: LAB_SHOW_ACQUIRED shows the last acquired image (the lab's miss rate is too low to show the case).
- Crash dump v1696 = 0 bytes.
  - No FATAL line and no detach: the process died while the bigger v1693 dump was being written.
  - Now the small dump goes first and physics memory into <name>-physics.dmp; ranges are checked for readability.
  - crash_observer_check covers an unreadable range.
