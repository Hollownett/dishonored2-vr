# Hand-pair collision: fingers on the other hand, weapon against weapon (2026-11-28, v1590 / v145890 side build)

The request, through the coordinator: fingers must not pass through each other or through the other hand (clasped hands, one hand on the other
hand's weapon), and two held weapons must not pass through each other (dual wield; DOTO's Voltaic Gun on a forearm next to an item in the
other hand), the sword clashing on the other weapon. The user asked for the way tracked physical hands behave in other VR games.

## The reference design

A public physical-hands VR port was studied for its method only; no code was copied.

- **Shapes.** Each hand is its own PhysX rigid body: a palm box, one capsule per finger segment (radius and skin offset per bone), a forearm
  capsule from the solved elbow and wrist, and the held gun as up to 14 boxes fitted from the weapon mesh's vertices (`tools/emit_weapon_shapes.py`,
  about 3 boxes per weapon family; the game's own firearms have no usable colliders).
- **Which pose yields.** The tracked controller is the target; the body is steered toward it by force, and the hand is DRAWN where the body is.
  The fingers are solved separately, on a worker thread, by geometry queries against a near list of shapes (`SolveFingers`).
- **Hand against hand.** Each hand's palm and finger shapes get a filter bit of their own; while "the hands meet" is on, each hand's mask holds
  the other's bit, and the other hand's palm box and finger capsules (`OtherHandShapes`) are appended to this hand's finger near list, so the
  fingers bend on the other hand as on a wall. It turns on only once the hands are apart (no penetration, more than 12 cm, or palm centres
  26 cm apart), never while a thing is held or a script places a hand (reload, two-hand support grip).
- **Gun against the other hand.** The gun's boxes meet only the other hand (not the world: a gun stopped by a wall turned the aim), and are
  re-enabled only when the other hand is out of them (`OtherInGun`, shapes grown by 1 cm): enabling them inside the hand throws it out.
- **Weapon against weapon.** Not done there: the gun boxes carry a group bit but mask nothing, so two guns never meet. Melee is a PhysX
  joint between the blade and an NPC, with real-hit haptics; there is no blade-on-weapon clash.

## What this mod already had

- `hand_weapon_contact.hpp` (2026-11-06, v1065): each hand a 4.5 cm sphere at the grip, its weapon a capsule (sword blade, gun barrel), the
  forearm a capsule; the deepest cross pair is pushed apart (the slower side moves more, at most 5 cm), a pulse on contact, a stronger one on a
  blade-on-blade clash. Applied to `hands.grips` before the arm IK, so the drawn arm and the draw-time placed weapon follow.
- `finger_ik.hpp` `ThumbBody`: the thumb kept out of its own palm and long fingers (v697) - the self-collision that matters in a hand.
- Fingers stop on world shapes through `finger_contact` (shapes: held thing, probe slabs, the palm stop).

Gaps found: a dual-wield sword COPY (`Held::guard_sword`) was never a weapon there (only `sword_arm_now()` was); a gun copy's barrel came only
from the world sweep's frame; DOTO's worn Voltaic was a plain forearm; a sword on a gun was never a clash (v1065 rule); the fingers never saw
the other hand or its weapon.

## Design

The rendered hand yields, as in the reference: the tracked controller stays the target, contact is resolved on the solved pose before it is drawn.

1. **Fingers on the other hand** (`hand_pair_collision.hpp`, `add_other_hand_shapes`). For each tracked hand whose fingers are ours, the other
   hand becomes contact shapes for `finger_contact`, beside the world's: its palm box (`ThumbBody`'s box: 3 cm under the skin, knuckle span,
   thumb root to knuckles), its 15 phalanges as capsules at their drawn turns (`finger_turn_last`, the previous drawn pose: same geometry as
   the rig), and its held weapon's capsule. Only parts within 14 cm, nearest first, into the free slots (`max_contact_shapes` 8: world probes
   keep priority). A weapon fist or a game-animated hand gives its palm (and weapon) only. `finger_contact`'s entry rule (a finger already
   inside a shape is not blocked until it has left it) is the reference's "only once apart": nothing pops. The drawn-pose put-out (G1) treats
   these shapes as it treats probe shapes.
2. **Self.** Measured on the real rig (lab 5): two adjacent long fingers at any curls stay within 2 mm skin to skin - no guard needed beyond
   `ThumbBody`.
3. **Weapon against weapon** (`hand_weapon_contact.hpp`). Every held weapon is the line the world sweep builds (`WeaponLine`, recorded in the
   grip frame where the sweep computes it, posed on the grip the contact sees): sword, sword copies, guns, gun copies, crossbow alike. DOTO's
   worn Voltaic: the forearm capsule grows to the gun's body (5.5 cm, not measured) and counts as a weapon. A clash is now a blade meeting ANY
   weapon (sword on pistol, crossbow, Voltaic) above 1.5 m/s; the response stays the v1065 push-apart (slower side yields) with the strong pulse.

Not done (ceilings): weapon shapes are one capsule per weapon, not the mesh-fitted boxes of the reference (the per-weapon `gun_shape` table is
the measured source here); the 4.5 cm grip spheres still keep palms ~9 cm apart, so a palm-to-palm clasp stops at the spheres and the fingers
only meet in wraps, interlaces and a hand on the other's weapon; only the deepest pair is resolved per frame; no clash sound.

## Knobs (`%LOCALAPPDATA%\DishonoredVR\build`)

- `no-finger-self-collision`: the fingers ignore the other hand and its weapon.
- `no-weapon-pair-collision`: two weapons (and a weapon and a worn Voltaic) pass through each other; hands and forearms still stop them.
  (Not `no-weapon-collision`: that knob already exists and turns off the world blade/gun sweep.)
- unchanged: `no-hand-weapon-contact` (the whole hand/weapon contact), `no-forearm-contact`.

## Checks

`tests/hand_pair_collision_check.cpp` (real rig): capsule and palm-box shapes, selection, a closing fist stops on the other palm (-2.0 mm, vs
-12.2 mm through it without), adjacent-finger self gap, weapon line round trip, sword-on-pistol clash, knob, worn Voltaic.
`tests/hand_weapon_contact_check.cpp`: the v1065 "sword on gun is never a clash" line now expects a clash.

## Headset test owed

Clasped hands / interlaced fingers / a hand wrapped round the other wrist (no finger through the other hand, no flicker); the free hand on the
pistol or crossbow in the other hand (fingers lie on the barrel); dual wield: sword on pistol, two pistols, crossbow + sword crossed (stop, the
clash pulse on a fast sword hit, no jitter while resting crossed); DOTO: sword or mine hand across the Voltaic forearm.

## 2026-12-05 (v1603): solid hands

User, headset: "I just can pass through my hand ... hand should have a full physical model, fingers plus palms plus forearms ... arm should not go
through it." Causes in the v1065 model: one 4.5 cm sphere per hand (the palm and extended fingers were no positional collider), forearm against
forearm skipped, correction capped at 5 cm, the normal recomputed from the current closest points (once the centres crossed the hand was pushed
out the far side), only the deepest pair resolved.

`HandWeaponContact::update_solid` (src/hand_weapon_contact.hpp) replaces `update` when the knob is on:
- Shapes per side: 2 palm capsules (v1603: along the ThumbBody box at x = +-half/2, r >= 1.5 cm; v1603 had edge lines and a hole between them) + 15 phalanges at last frame's drawn
  turns (r = thickness - 5 mm; the curl solver takes the first contact) via `rig::solid_hand_capsules`; a weapon fist: palm only; weapon capsule
  and forearm capsule as before. Forearm against forearm is now a pair.
- Anti-tunnel: every pair latches its separating normal when it starts overlapping and measures depth along it while the current normal
  points the other way (centres crossed); the latch slews to the true normal at <= 4 rad/s only while the centres are on the entry side;
  released when the pair clears by 5 mm along it.
- Every overlapping pair is summed in one Gauss-Seidel pass in a FIXED order (v1603; v1603 took the 4 deepest, whose changing order made the sum jump), each measured with the offsets of the earlier ones. Finger vs finger is skipped (the curl solver owns it).
- Who yields (frozen at entry, speeds low-passed at 100 ms): an armed / holding / carrying / authored hand never (the bare hand takes all);
  forearm pair: the hand/weapon side; forearm vs forearm 50/50; else the old speed split.
- Cap 5 -> 12 cm, a hard clamp (v1603; v1603 eased past it and was unbounded). Rise along the current correction at once, a fall or turn rate limited (0.4 m/s, 1.5 m/s), 1 mm backlash on falls/turns.
  frame (release). Uncorrected poses are still fed. Per-pair bounding-sphere reject: nothing is solved beyond contact range.
- dxgi_probe.cpp (hand contact block): solid capsules from `finger_geometry` + `drawn_palm_frame` + `finger_turn_last`; skipped for authored
  hands (choke, takedown, cutscene: sphere, heavy) and busy hands. Pages of a held note turn by input (`note_input`), not by finger touch, so nothing to keep there.
- Knob: `build/no-hand-pair-solid` restores the v1065 sphere model (the old `update` is untouched). Status: `hand_weapon.solid`
  {enabled, frames, corr_mm[left,right] now, corr_max_mm[left,right]}; `forearm_contact` and `hand_weapon.contacts` keep their meaning.

Ceilings left: palm is two capsules, not a mesh; no speed-aware tunnelling guard for a hand that crosses > 12 cm in one frame; heavy hands
still collide with their weapon capsule as before; no collision with the body torso; a support grip on a gun is pushed like before (no
per-pair entry rule in the position contact); tau-30 ms one-pole not used (a 3 mm/frame release slew instead, quieter at rest).

### v1603 review fixes (Fable 5.2 review, 2026-12-05)

1. Only palm and forearm pairs latch a normal; finger pairs and weapon slots use the current normal. A latched pair follows the current normal at
   once while the axes are >= rs/2 apart; between rs/4 and rs/2 the latch blends towards it by the same fade `eval` uses (0 below rs/4, 1 from
   rs/2; the 4 rad/s slew is gone), and `eval` fades the crossed depth in by clamp(dot(cur,pn),0,1). A grazing pass no longer pops: the step is
   bounded by the 1.5 m/s turn-rate limit (lab: b = 0.3/0.4/0.6 rs at 0.2/1/3 m/s, 0 residual). The entry flip needs the
   pair to have been seen, not engaged, on the previous frame (`seen_`).
2. Hard 12 cm clamp; a latched pair lets go once the hands are more than the cap past crossing.
3. dxgi_probe.cpp takes last frame's correction back out of the latched (drawn) forearm joints (`hwc_prev_corr`), so forearm pairs see uncorrected poses.
4. Stale state: a changed side signature (solid_n, weapon, forearm, authored) clears the engaged pairs; heavy is re-read every frame; a gap in the
   stream (hdt not in (0, .25 s)) or a skipped block resets the contact.
5. Palm capsules along the palm (no hole).
6. Backlash (1 mm) instead of a 2.5 mm hold band; a push into the contact follows exactly.
7. Direction changes are rate limited (1.5 m/s); only the component along the current correction rises at once.
8. Finger-pair contributions rise through a one-pole (tau 30 ms); palm, forearm and legacy pairs are immediate.
9. The fall is a rate (0.4 m/s), not a step per frame.
10. v1065 rule (deepest pair, speed split, 5 cm, no latch) for weapon slots, a Voltaic forearm, an authored (`legacy`) side and a heavy hand against a
    bare forearm; forearm vs forearm is skipped when both hands are heavy.
11. Docs.
