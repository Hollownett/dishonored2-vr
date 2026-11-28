# R10: why the engine refuses some mine placements, and how DOTO's Hook Mine launches (static RE)

Read-only static reverse engineering. D2 = `Dishonored2.exe`, DOTO = `Dishonored_DO.exe`, RVAs image-relative. Method: capstone linear disassembly,
E8/E9 xref scans and RTTI/vtable walks (scratch scripts live in the session scratchpad, not in the repo). PROVEN = read in disassembly.
UNVERIFIED = inferred or needs a live read. No game process, save or config was touched.

## Summary (read this first)
1. **D2 stun mine / spring razor: the engine does NOT check slope, normal direction, minimum distance, or ThrowHit.** Pressing use is gated by
   `Placeable::CanUse` (vslot +0x110 = `0x450bf0`) = `ammo > 0 && m_canFire (this+0x198)`. `m_canFire` is 1 iff the Placement sensor result is
   *valid* (sensor byte `+0x60`), or (sensor invalid) the stored previous result still passes a tight distance/angle revalidation measured from the
   REAL head eye and head forward. The sensor result is valid only when: a hit exists, the hit entity passes a class/flag filter (or the hit is static
   world), and an octagonal-prism clearance sweep (radius/height from the equipment decl, axis along the hit normal) from `P + 0.01*N` toward the REAL
   eye start is free. No wall/floor distinction exists in the code I read.
2. **ThrowHit is irrelevant to mines.** The Placeable fetches only sensor id `0x23` (Placement; the single caller of that id is `0x45106b`). ThrowHit
   belongs to the throwable family (`arkCpntWeaponThrowable` enables/disables sensor id `0x22` at `0x620260/0x6202a5`; that 0x22 is ThrowHit is not proven).
3. **The mod's override moves only the ray ISSUE.** The result is processed in a later job (`0x3c1760`, DOTO `0x400360`) that re-reads the ray start
   from the shared camera object (`[s+0x40]+0xd8`) and the direction/length from `[s+0x48]+0x2c`/`[s+0x58]`. After the mod restores those fields, the
   processor uses the real eye for the clearance sweep and for a second static-world ray. So the clearance sweep runs from P toward the player's real head.
4. **DOTO Hook Mine: Placement (id 0x23) selects PLACE vs THROW; the throw itself is camera-forward based, not P based.** If the Placeable CanUse
   holds (ammo and valid placement) the weapon takes the base placement path; otherwise it THROWS: `velocity = normalize(aimPoint - muzzle)` rotated by a
   loft angle, times a decl speed, with `aimPoint = eye + cameraForward * |RangedTarget-sensor hit - eye|`. Overriding Placement does not move the throw
   direction. There is no ballistic solve to a target; the projectile is a rigid body under gravity.

## 1. D2 placement acceptance (Q1)

### 1.1 Objects and offsets (D2)
- Placement sensor `arkCpntPlayerSensorPlacement` (vtable `0x1b41688`): `+0x38` enable, `+0x40` camera/view object (ray start = `+0xd8` via `0x417820`),
  `+0x48` decl-like (direction at `+0x2c..0x34`), `+0x50` clearance shape pointer, `+0x58` ray length, `+0x5c` async query id (-1 none), `+0x60` VALID
  byte, `+0x64` hit pos (3f), `+0x70` hit normal (3f), `+0x7c` hit body id, `+0x88` static-hit handle (16 bytes). Slot 3 `0x3c1630` init, slot 4 `0x3c1690`
  release (frees shape), SetEnabled `0x3c16c0` (disabling clears `+0x60` and cancels the query), shape setter `0x3c1720`.
- Issue: `0x3c1e40` (`0x95130`, mask 0x800, query id to `+0x5c`). **Result processor: `0x3c1760`** (prologue `48 8b c4 55 53 56 57 41 54 41 55 41 56 41 57`;
  it sets `+0x60` at `0x3c1dab`).
- Placeable `arkCpntWeaponPlaceable` (vtable `0x1b54538`; bases WeaponRanged, Equipment): `+0x158` octagon-prism shape (built by `0x451600` through
  `0x1400efc60(radius = decl+0x228, height = decl+0x22c)` and passed to the sensor by `0x451660`..`0x3c1720`), `+0x168` `m_placementResult` (pos 3f, normal
  3f at +0x0c, body id +0x18, 16-byte local handle +0x20), `+0x180` ghost entity id, `+0x198` **m_canFire**, `+0x1a0` ghost comp ptr, `+0x1b0` double lastReadyTime.
  Reflection names present in the exe: `m_placementResult`, `m_canFire`, `m_throwableJustSpawned`, `m_lastReadyTime`, `m_obstructionCheckShape`,
  `m_distanceTolerance`, `m_readyTimer`.
- Equipment decl floats used by the code (decl = `[this+8]`): `+0x228` shape radius R, `+0x22c` shape height H, `+0x230` D0, `+0x234` D1, `+0x238` A,
  `+0x23c` ready time in s. The NAMES of 0x230..0x23c are UNVERIFIED and the packed decl values were not read.

### 1.2 Consumers and the gate (PROVEN unless stated)
- Per-frame Placeable update `0x4518b0` (registered by vslot 15 `0x450f70`):
  1. `0x451040(this, &this+0x168, &dist)`: sensor id 0x23 from `[this+0x40]` (`0x777b90`). Returns false if sensor `+0x60 == 0`; else copies hit pos/normal/body/handle
     into `+0x168` (body-local) and stores `|eye - hit|` to `*dist` (not compared with anything here).
  2. Sensor valid: `[this+0x198] = 1`.
  3. Sensor invalid: `0x451430(this, +0x168, ..., t = 0.1)` -> stored to `[this+0x198]`; then `0x451430(..., t = 1.0)` -> ghost-valid; if that fails the stored
     result is reset by `0x450c20`.
  4. Dwell: valid continuously for more than decl `+0x23c` seconds (time at `+0x1b0`) sets player flag `0x3d` on the owner (`0x1408022e0`), otherwise clears it
     (`0x802a20`). Whether flag 0x3d gates use is UNVERIFIED.
- `0x451430` (stored result converted to world by `0x450c80`): `dist = |hitWorld - eye|`, eye = `[this+0x48]+0xd8`; `angle = acos(dot(normalize(hit - eye),
  [this+0x48]+0xfc)) * 57.2958` (the vector at +0xfc is taken to be the view forward, UNVERIFIED); accepted iff `dist <= D0 + t*D1` AND `angle <= t*A`.
  Only runs when the sensor result is invalid.
- Use gate: PlaceWeapon player state (`arkPlayerStatePlaceWeapon` vtable `0x1c7c098`) CanEnter slot 6 `0x842060` fetches the equipped weapon component and calls
  vslot `+0x110`; for the Placeable that is **`0x450bf0` = `0x638290 (ammo [+0xa0] > 0) && [this+0x198]`**. Then `0x854890` checks generic player-flag prerequisites
  (state decl `+0x65`, details UNVERIFIED).
- The spawn after the ~300 ms animation was not located (base ranged-weapon code; `m_throwableJustSpawned`). It most likely reads `+0x168` at that moment: UNVERIFIED.

### 1.3 Every acceptance check in the sensor result processor `0x3c1760` (PROVEN)
Ray start `r14 = [s+0x40]+0xd8`, direction `[s+0x48]+0x2c`, length `[s+0x58]` are read here AGAIN (not the values the issue call used).
1. Async result fetch `0x93000(world, &s+0x5c, &t, &hitpos, &normal, &body)` (t starts at FLT_MAX); body id validated against the body table.
2. Static-world ray `0x1406c6760` from the REAL eye along the REAL direction. If `t_async > t_static` the static hit replaces the body hit (normal replaced by
   constants, body = none). With the mod's short issue ray `t_async` is small, so it normally does not replace (units of the two t values UNVERIFIED).
3. A hit must exist: valid body id OR non-null static handle.
4. Entity filter (`0x3c1a22`): hit entity class id in range 1 `[*0x39d1ad0, *0x39d1ad4]` (runtime globals) -> INVALID; in range 2 `[*0x39d46b0, *0x39d46b4]` -> entity byte
   `+0x360` must be non-zero; otherwise a component looked up by the name at `0x39c5a30` must have `[comp+8]+0xa0 != 0` if it exists. Which classes the ranges are is UNVERIFIED.
5. If `[s+0x50]` (the prism) exists: pos = hit + normal*0.01 (const `0x1ab3810`), segment from pos to the REAL eye start, frame from the normal, tolerance 0.001, convex
   sweep `0x140c89bc0` (mask `0x1ffff`, hit collector). ANY hit makes the placement INVALID. A null shape skips this check.
6. Valid: writes `+0x60 = 1`, `+0x64` pos, `+0x70` normal, `+0x7c` body, `+0x88` handle.

NOT present in the code I read: dot(normal, up) or any slope limit, any minimum distance, any hit-height test, any ThrowHit read, any wall-vs-floor test. The only
distance limit is the ray length `[s+0x58]`; D0/D1/A apply only to the invalid-sensor fallback.

### 1.4 What would refuse a near wall but accept a far wall and floors (all UNVERIFIED; ranked)
1. **Clearance sweep (step 5).** The prism axis is the hit normal. On a floor it stands up, sweeping toward the head is unobstructed. On a wall it lies out from the wall and
   its radius R extends vertically and sideways: a wall point lower than about R above the floor, or within about R of a corner/ceiling/prop, sweeps into other geometry
   and is refused. A ballistic landing point is often low on the wall; a far wall point at hand height can pass. The segment goes toward the REAL head, so a near wall puts
   the swept volume close to stairs, railings and props near the player.
2. **Timing.** The query issued with the override is processed in a later job; use needs `m_canFire` already 1 at the press edge (the edge is consumed if CanUse is false at
   that frame). If the override lapses before the animation event the stored result can fall to the head-ray result (item 3).
3. **Fallback numbers.** When the sensor is invalid on a frame, the tight check (t = 0.1) uses eye-to-P distance and head-forward angle. A near off-axis point has a larger
   angle than the same lateral offset at 2.75 m, so near points fail while far ones pass. Matches the data only if the sensor result was invalid at the press frame.
4. Class filter (step 4) if the near wall is a dynamic prop/NPC mesh rather than static world.

## 2. DOTO Hook Mine (Q2)

### 2.1 Class layout (PROVEN via RTTI)
`arkCpntHookMineEquipment` (vtable `0x1c43928`) : `arkCpntWeaponPlaceableAfar` (`0x1c45a88`) : `arkCpntWeaponPlaceable` (`0x1c64298`) : WeaponRanged : Equipment.
Projectile `arkCpntHookMineThrowable` (`0x1c43cb8`) : RigidBodyThrowable; behaviour `arkCpntHookMine` (`0x1c43548`).
D2->DOTO function map (tools/doto Translator): issue `0x3c1e40 -> 0x400990` (identical), result processor `0x3c1760 -> 0x400360` (284/377 insn aligned), Placeable update
`0x4518b0 -> 0x49f480` (result struct now at `this+0x198`, +0x30 shift), `0x451040 -> 0x49ec20`, `0x451430 -> 0x49f030`, `0x450c80 -> 0x49e860`, CanUse `0x450bf0 -> 0x49e7d0`,
state CanEnter `0x842060 -> 0x8aad10`.

### 2.2 Which sensor, and what Afar does with it
- Afar CanUse (vslot +0x110) = `0x3c2e80`, a plain `jmp 0x68d070` = base weapon "ammo > 0" only. So entering `PLAYER_STATE_PLACE_WEAPON_AFAR` is gated by ammo, not by
  placement validity (PROVEN by vtable and jmp).
- Placement sensor id 0x23 is read by `0x49ec20` (same function as D2 `0x451040`). HookMineEquipment vslot `0x190` = `0x3b1b80` wraps it for the Placeable update
  (called from `0x49f4c7`): ghost/preview.
- **Place-vs-throw selector `0x3c3070` (Afar vslot 0x128, "get projectile def")**: calls the Placeable CanUse `0x49e7d0`; if it returns 1 (ammo AND valid placement) it
  takes the base path `0x690dc0` and clears `[this+0x1dc]` bits. Otherwise it sets bit0 and uses a THROW prop block of the equipment decl: `+0x308` ("low throw")
  when `0x687f90` says so, else `+0x2d8` ("high throw"). `0x687f90(cam, sensor, decl+0x338 m_lowThrowRequiredCameraPitch, decl+0x33c
  m_lowThrowMaxHeightBelowPlayerAtAimedPos)` (names from the exe reflection; the comparison directions are UNVERIFIED).
- Spawn: HookMineEquipment vslot 0x180 = `0x3b1c80` calls Afar `0x3c2f70`; with bit0 set that calls **`0x691320(this, xmm1 = props+0x1c, xmm2 = props+0x18, r9 = props+0x20)`**
  and stores the returned entity id at `this+0x1d8`; `0x3b1c80` then sets the projectile `arkCpntHookMine +0x538 bit1` = IsLethal (see R7). With bit0 clear it takes `0x49ef40`
  and the entity handle at `this+0x178` (the place path; the ghost entity becoming the placed mine is UNVERIFIED).

### 2.3 The launch (structure PROVEN, constants UNVERIFIED)
`0x691320` (WeaponRanged projectile spawn):
1. `aimPoint = 0x68e800`: `eye = 0x86d8e0([this+0x48])`; sensor id 9 (`0x1407db6d0(this+0x40, 9)`, the ranged-target sensor, name UNVERIFIED) gives `hit = 0x402980(sensor9, out, decl+0x1f8)`
   (its hit point if byte `+0x84` is set, else `eye + sensorDir([s+0x48]+0x2c) * decl+0x1f8`); `d = |hit - eye|`; **`aimPoint = eye + cameraForward * d`** with
   `cameraForward = [cam+0x252b8 .. +0x252c0]` (a vector stored in the camera object).
2. `muzzle = 0x68db40(this, out, cam+0x252b8, aimPoint)` (muzzle tag with sight-check fallbacks; details UNVERIFIED).
3. `dir = normalize(aimPoint - muzzle)` rotated by loft angle `theta = props+0x18` (radians, wrapped to 2 pi); `velocity = dir * props+0x1c` (speed). Spawn call `0x14068e970`.
4. Afterwards gravity acts (rigid body); THROWN -> STUCK_PENDING -> STUCK_READY come from `arkCpntHookMine` contact logic (not decoded here).
No ballistic solve to the target exists: hitting a wall needs `aimPoint - muzzle` to point at it, with gravity drop uncompensated.

### 2.4 What refuses a Hook Mine target
- Ammo 0 and generic state prerequisites only (CanEnter). No placement validity is needed to throw.
- Placement valid -> PLACE branch; invalid -> thrown along the camera-forward aim, which misses P when the head points elsewhere (explains a "refused" count that does not drop only
  if the throw never spawned; the spawn path itself has no target check).
- After the throw the per-entity flags `flags.m_hookMineCanStickOnto` / `m_canBeGrabbedByHookMine` decide STUCK vs bounce (strings in the exe; not decoded).

## 3. Recommended override (Q3)
**D2 mine / razor and the DOTO place branch (Placement sensor):**
1. Keep origin = `P + k*N`, dir = `-N`; use k = 0.15..0.25 m. Hold the override from 2 frames before the press until the inventory count drops (minimum ~0.5 s), not a 60 ms pulse.
2. Apply the same field swap (`[s+0x40]+0xd8`, `[s+0x48]+0x2c`, `[s+0x58]`) around the RESULT PROCESSOR (`0x3c1760`, DOTO `0x400360`) as well as the issue call, so the clearance
   sweep runs from `P + 0.01*N` toward `P + k*N` (not to the head) and the static-world ray cannot replace the hit.
3. Choose P so the prism fits: read decl `+0x228/+0x22c` live from `[equipment+8]`, and require with the mod's own cast that an R x H prism on the surface (axis N) and the segment
   P -> real eye are free; otherwise move P along the surface away from floors/corners. Avoid wall points lower than R + 0.1 m above the floor.
4. Press only after sensor `+0x60 == 1` and Placeable `+0x198 == 1` (read live; DOTO sensor offsets identical, Placeable fields +0x30): a button edge with CanUse false is consumed.
5. Leave ThrowHit alone for mines (no consumer).
**DOTO Hook Mine throw branch (Placement invalid):** to land at P with the engine's own launch, override the aim inputs `0x68e800` reads (camera forward `[cam+0x252b8..0x252c0]`
and the sensor-9 hit/direction) so `aimPoint - muzzle` points at the gravity-compensated aim, computed by the mod from props speed `+0x1c` and loft `+0x18` (decl `+0x2d8/+0x308`).
**Cannot be done through these hooks:** placing on classes caught by the entity filter (step 4) or on points whose prism sweep is blocked; placing beyond the sensor's own
ray length; making ThrowHit affect a mine; gravity compensation for the Hook Mine throw (the engine adds none).

## Open items (a read-only live read settles them, allowed by AGENTS.md)
- Live decl values `+0x228..+0x23c` for stun mine / razor / hook mine; sensor `+0x58`; per frame while pressing at a refused wall: sensor `+0x60` and Placeable `+0x198`
  (this decides which of 1.4 candidates 1-3 is real).
- Runtime class-id ranges at `0x39d1ad0/4`, `0x39d46b0/4` (D2).
- The spawn site of the placed D2 mine, and whether it re-reads `+0x168` at the animation event.
