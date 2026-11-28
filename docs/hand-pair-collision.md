# Hand-pair collision: fingers on the other hand, weapon against weapon (2026-11-28, v1590 / v145890 side build)

The request, through the coordinator: fingers must not pass through each other or through the other hand (clasped hands, one hand on the other
hand's weapon), and two held weapons must not pass through each other (dual wield; DOTO's Voltaic Gun on a forearm next to an item in the
other hand), the sword clashing on the other weapon. The user's reference was "the Cyberpunk VR mod".

## The reference: CyberpunkVRPort

[dariulone/cyberpunk-vr-port](https://github.com/dariulone/cyberpunk-vr-port) (MIT; RED4ext plugin for Cyberpunk 2077 2.x). It is the one
Cyberpunk VR mod with tracked physical hands; Luke Ross's R.E.A.L. mod has no motion-controlled hands. Only its method was read, no code
was copied. Files read: `include/Natives/PhysHands.hpp`, `src/Natives/PhysHands.cpp`, `docs/hand-interaction-20261105.md`.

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
