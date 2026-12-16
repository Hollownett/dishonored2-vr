#pragma once
// One mod, several games. The Dishonored 2 build compiles src/ as is. Another game is a port target of tools/doto
// (tools/doto/targets/<name>.json): the generator writes a translated copy of src/ whose forced include
// src/game_target.hpp defines D2VR_GAME_<NAME> before anything else. Shared code asks these traits instead of testing
// for a game, so a new target adds one profile block here (and its reviewed rules in its targets folder).
// Per-game DATA (an avatar's mesh pins, resource names) stays next to the code that uses it, under the game's define.
#include <array>
#include <cstddef>
#include <cstdint>

namespace d2vr::game_traits {
#if defined(D2VR_GAME_DOTO)
inline constexpr const char* name = "Dishonored: Death of the Outsider";
inline constexpr const char* exe = "Dishonored_DO.exe";
// v1777: DOTO's G-vs-E headset test (2026-12-16 16:18-16:25) showed E much smoother than G: E 46.1 real fps,
// 0.4 % repeats, 88.3 new images/s; G 68.0 real fps but 22.7 % repeats (43 generated, fence guard skipped 5,219).
// E is the default for DOTO too; G stays selectable in the VR menu / build/frame-delivery.
inline constexpr bool default_free_run_delivery = false;
// v1771: D2's frame-sync ID3D11DeviceContext::Flush skip has no DOTO twin. The port's aligned match at
// 0x36014d is inside DOTO's Present-path twin 0x360100 and calls [context+0x120], not Flush
// ([context+0x378]); DOTO's only Flush calls are in unrelated cleanup paths. Marking it unsupported keeps
// the D2-reviewed patch and its original bytes from being applied to the wrong instruction.
inline constexpr bool frame_flush_skip_supported = false;
// Present intervals between a view's Setup and the Present that shows its image. Death of the Outsider runs a view's
// Setup and its Begin inside one Present interval (live trace 2026-11-22: setup N / begin N on one thread).
inline constexpr std::uint64_t render_pipeline_depth = 0;
// An install-time consumer whose engine code changed in this build is skipped (the game keeps its own behaviour for it)
// instead of refusing the whole session: Block / Slash-rate / Choke-scope / Choke-offer, the door owner.
inline constexpr bool optional_native_consumers = true;
// The player avatar: Billie Lurk (six textured body surfaces) instead of Corvo/Emily (one hidden proxy surface).
inline constexpr bool billie_avatar = true;
// The note-hand art ids the player's arms can be (note_hand_mesh.hpp identities; launcher/NoteHandMesh.cs writes note_hand_billie_{left,right}.bin
// into this game's home): Billie (2) only. Her void right arm (player_rightarm_void_billie.md6) has no art: bind() refuses it, the note stays a quad.
inline constexpr unsigned note_hand_first_character = 2, note_hand_character_end = 3;
// The standalone world model the mod spawns for a dropped/thrown/second-hand blade (no physics, no audio): DOTO has no
// dunwall/midnightassets; its bank mission's cinematic knife is Billie's blade as a plain entity (resource index 2026-11-22).
inline constexpr const char* sword_copy_def = "models/campaign/dlc01/bank/midnight_props/knife_midnight.def";
// Where arkCpntWeaponThrowable::Throw keeps the launch point, in floats from the velocity the mod's setter hook receives
// (native_grenade_throw.hpp). DOTO 0x691320: velocity [rsp+0x78] (z at [rbp-0x80], rbp = rsp+0x100), launch r8 = [rsp+0x68] = 4 floats BEFORE it.
inline constexpr int grenade_spawn_float_delta = -4;
inline constexpr bool has_foresight = true;
inline constexpr const char* wrist_energy_meter = "_masterHUD._artefactMeter";   // 2026-11-27: DOTO hud.iggy hides _manaMeter at setup; Billie's charges live here   // 2026-11-27: Billie's Foresight (the prompt glyphs A/B/X/RT change meaning in its spirit)
inline constexpr bool has_heart = false;   // 2026-11-26: DOTO has no Heart (native_gadget_drop.hpp): the body holsters' Heart pocket is off
// The slash perform entry's stolen prologue (native_slash_scene_rate.hpp): DOTO 0x8d7ed0 = mov rax,rsp (3); push rsi (1);
// sub rsp,0x90 (7) = 11 bytes, so MinHook copies 11. Its unwind info: prolog 11, 3 slots: UWOP_ALLOC_LARGE 0x90/8 at 11,
// UWOP_PUSH_NONVOL rsi at 4.
// The player blade, grip to tip along its length axis: ply_billie_knife01.md6 bounds x -0.209..0.62 (resource decl, 2026-11-22).
inline constexpr double player_blade_length = 0.62;
// The blade copy (sword_copy_def) is declared hidden (flags { hide = true }): a spawned copy must be shown explicitly.
inline constexpr bool sword_copy_spawns_hidden = true;
inline constexpr std::size_t slash_perform_steal = 11;
inline constexpr std::array<unsigned char,10> slash_perform_unwind{1,11,3,0, 11,0x01, 0x12,0x00, 4,0x60};
// The player's ranged weapon is Billie's Voltaic Gun (arkCpntWeaponGaussGun), mounted on her left forearm: the hand-fired copy kind
// "crossbow" of NativeRangedFire / NativeWeaponHands is that gun, and the "pistol" kind has no player weapon (tools/doto/reviews/combat-port.md
// sections 0-2). Its RTTI vtables (component, declaration) are this build's own values: offsets.json keeps them unchanged.
inline constexpr bool ranged_player_weapon_is_voltaic = true;
// A native weapon is drawn from whichever arm joint the game binds it to (the Voltaic Gun's tags move it between arm joints;
// user, DOTO headset v145734: the gun moved with the hand and the hand stuck in a fist whenever its tag was not the helper2 one).
inline constexpr bool bind_any_arm_joint = true;
inline constexpr std::uintptr_t voltaic_comp_vtable = 0x1c45768, voltaic_decl_vtable = 0x1c45618;
// Billie's own power components (read-only observer, native_power_observer.hpp) and the player-state ids it records (R2/R4 research;
// DOTO ids >= 74 are +1 vs D2). 0xffffffff = no such state in this game.
inline constexpr std::uintptr_t power_swapper_vtable = 0x1c44a18, power_theeye_vtable = 0x1c451a8, power_mimic_vtable = 0x1c44518;
// 2026-11-27: the player controller's list of states that can be entered now (game +0x1f7618 -> +0x13a8 int ids, +0x13b0 count; the HUD's
// "Despawn marker" prompt reads it at 0x4adfe0) and DespawnSwapper's id (101, entered only by ACTION_INTERACT, controller statesMapping[39])
// 2026-11-27: arkCpntWeaponGaussGun's loaded-ammo entity (vslot 0x100 = 0x3c1980 keeps it here) and its current ammo entry (0x68f4a0 writes it)
inline constexpr std::uintptr_t voltaic_loaded_ammo = 0x180, voltaic_ammo_entry = 0xa0;
inline constexpr std::uintptr_t available_states_owner = 0x1f7618;inline constexpr std::uint32_t state_despawn_swapper = 101;
inline constexpr std::uintptr_t hook_mine_equipment_vtable = 0x1c43928;   // arkCpntHookMineEquipment (R4 P2, RTTI)
// The Hook Mine's lethal/non-lethal mode (R7, docs/doto-research/2026-11-25-R7-hook-mine-lethal.md): the mine weapon entity's arkCpntWeaponStates
// (vtable below, found in the entity's component list at +0x270) m_currentStateIndex +0x20: 0 "non_lethal" (start), 1 "lethal"; +0x24 the pending
// index (-1 except while a switch runs). 0 = no such setting in this game.
inline constexpr std::uintptr_t weapon_states_vtable = 0x1c45e18, entity_components_offset = 0x270, weapon_state_current = 0x20, weapon_state_pending = 0x24;
inline constexpr bool gadget_mode_switch = true;   // a held Hook Mine has lethal/non-lethal modes: the use button held switches them (GadgetGrip mode hold)
inline constexpr std::uintptr_t slash_state_vtable = 0x1d0b978;   // arkPlayerStateSlash (R6 void strike; pool id 39)
// The Void Strike attribute (ARK_ATTRIBUTE_VOID_STRIKE), as the slash start 0x8d56b6 reads it: the player state machine's attributes object
// (+0x388 in DOTO), int +0x124 the attribute's index (-1 none), entries of 0x28 bytes at +0x48, float +0x24 the value (> 0 = owned). Test only.
inline constexpr std::uintptr_t void_strike_attr_index = 0x124, attribute_entries = 0x48, attribute_stride = 0x28, attribute_value = 0x24;
inline constexpr std::uint32_t state_choke = 41, state_use_power = 63, state_change_weapon = 74, state_swapper = 93, state_cancel_void_strike = 94,
    state_mimicking = 96, state_use_mimic = 102, state_possession = 0xffffffffu;
// v145741 (live, lab9: the inventory's GaussGun record 0x40138 -> its component's +0x10 owner): the Voltaic Gun's entity is a plain
// idEntity (vtable 0x1d0dd88), not the weapon entity class the crossbow uses; owner +0xb4 is the player, id +0xb0 matches.
inline constexpr std::uintptr_t voltaic_entity_vtable = 0x1d0dd88;
// v145744: idEntity spawn id and its flags byte (bit 0 hidden, bit 1 not presented), for new code that must not depend on a port rule
inline constexpr std::uintptr_t entity_id_offset = 0xb0, entity_flags_offset = 0xd8;
inline constexpr std::uintptr_t entity_model_offset = 0xf8;   // v145773: the entity's render model (offsets.json entity map 0xf0 -> 0xf8)
inline constexpr std::uintptr_t entity_bind_list = 0xb8;      // v145814: the entity's bind children (idList: data, packed count +8; idEntity ctor +0xb0 -> +0xb8)
inline constexpr std::uintptr_t entity_bind_offset = 0x368;   // v145747: the entity's arkCpntReferenceFrame (D2 +0x358; combat-port.md 8.2)
// v1522: the Hook Mine component's ghost handle (Placeable update 0x49f5db), the throwable's stuck bit (stick 0x515bcd: comp+0x43c |= 0x40)
inline constexpr std::uintptr_t mine_ghost_handle = 0x178, mine_stuck_offset = 0x43c; inline constexpr unsigned mine_stuck_bit = 0x40;
// v145824 (static RE, D2 0x451430 = DOTO 0x49f030, both decl = comp+8): range = [decl+0x2b0] + scale*[decl+0x2b4], cone = scale*[decl+0x2b8]
// (D2 +0x230/+0x234/+0x238: the decl grew by 0x80). Not read live yet: values outside 1-50 m / 2-180 deg keep the feet rule (native_gadget_drop.hpp).
inline constexpr std::uintptr_t placeable_reach_decl = 0x2b0;
// v145824: the entity's spawn name (char*; idEntity ctor 0x8e2390 builds its idStr at +0x28, D2 0x874c50 at +0x20). Static RE, not read live yet.
inline constexpr std::uintptr_t entity_spawn_name = 0x28;
// v145832 (Fable 5.2 design): the Placeable's sensor acquisition (update 0x49f480 calls it first; the Hook Mine's slot-0x190 override 0x3b1b80 wraps it)
inline constexpr std::uintptr_t placeable_acquire_rva = 0x49ec20;
// Hand-driven valves (native_crank_hold.hpp; research: crank-re.md). arkPlayerStateCrank: pool id, vtable, the cached crankable pointer (its id u32 is 8 bytes before);
// arkStateCrankable_Up: vtable, update RVA (vtable slot 3); crankable: midnight handle, isReverse byte, position float; the midnight manager = [game+0x39a5290]+mgr offset,
// IsPaused / Pause RVAs; PlayMidnight(crankable, reverse) RVA (0 = the game resumes the timeline itself in the Up update); entity hub / axis-row offsets.
inline constexpr std::uintptr_t crank_hook_update_rva = 0x4eb590, crank_up_vtable = 0x1c6df68, crank_state_vtable = 0x1cbe908, crank_state_cache = 0xe8,
    crank_off_handle = 0x11c, crank_off_reverse = 0x111, crank_off_pos = 0x100, crank_midnight_mgr = 0x1f5a68, crank_is_paused_rva = 0x83c5a0, crank_pause_rva = 0x83d5a0,
    crank_play_midnight_rva = 0x4eacc0, crank_resume_rva = 0, entity_hub_offset = 0x310, entity_axis_offset = 0x31c; inline constexpr unsigned crank_state_id = 86;
// Live grab of a living guard (native_live_pose.hpp; physical-play-notes/live-grab-design.md): 0 = not mapped in this game, the feature stays off.
// DOTO: apply 0x58b5e0 / AddJointMod_Full 0x58fa60 (unique byte-signature matches of D2 0x53bcd0 / 0x53fbe0; bodies identical to D2 apart from model +0x1fd8 and entity hub +0x310),
// arkCpntAnimEvolved vtable 0x1c8ff18 (RTTI COL; D2's same method gives 0x1b80408). Comp field offsets (+0x10/+0x1c/+0x28/+0x30/+0x198/+0x1b8/+0x1e0) are identical in both.
inline constexpr std::uintptr_t live_pose_apply_rva = 0x58b5e0, live_pose_adder_rva = 0x58fa60, live_pose_comp_vtable = 0x1c8ff18;
// v145835 (Fable 5.2): idEntity SetModel by name, vtable 0x1d0dd88 slot +0x68 (the game's FindModel(name,1,1) at game vtable +0x98, then the
// swap 0x8e9620(ent, model, 1, 1)): the belt stand-in's model and the blade copy's.
inline constexpr std::uintptr_t entity_set_model_by_name = 0x8e90b0;
// The blade copy def shows the Twin-bladed Knife whatever Billie holds (user: "the thrown sword shows a void blade; it should be the steel blade
// of the current player sword"): a copy takes the model the player's own sword def names (held_copy::player_weapon_model).
inline constexpr bool sword_copy_takes_player_model = true;
// v145745: the Gauss charge (static RE, release 0x8d0bc0 / fire 0x3c1d70 / rebuild 0x68cf80): overcharged byte (charged = voltaic_configure_from),
// the component flags byte and its charged-mode bit (the charge upgrade owned for the ammo in use)
inline constexpr std::uintptr_t voltaic_shot_overcharged = 0xe1, voltaic_charge_flags = 0xc8; inline constexpr unsigned voltaic_charge_bit = 4;
// v1549 (static RE, Gauss vslot 0x100 = 0x3c1980, 0x3c2970, projectile getter vslot 0x170 = 0x3c1d20): one ammo, the weapon decl's +0x2e0 item,
// has variants: when it is selected and the component's int list +0x250 (count +0x258) is not empty, comp+0x260 is set and the shot's projectile
// def is the variant table decl+0x2f0 {model def, projectile def}[list[0]].projectile (its loaded bolt shows .model, decl+0x2e8 without a variant).
// A copy shot that swaps comp+0xa0 to that ammo must set comp+0x260 too, or it fires the entry's plain projectile.
inline constexpr std::uintptr_t voltaic_special_item = 0x2e0, voltaic_variant_list = 0x250, voltaic_variant_on = 0x260, voltaic_variant_table = 0x2f0;
inline constexpr bool displaced_sword_stows = true;   // v145747: a wheel item that takes the sword's arm puts the sword away at once
// The second gun the other forearm shows in dual wield: the gun's own entity def, spawned by name (no owner: its components never start).
inline constexpr const char* voltaic_copy_def = "models/weapons/dlc01/player/billie/gaussgun01/ply_billie_gaussgun01.def";
// The Gauss fire (combat-port.md section 2): before its create it copies byte comp+0xe0 into the create/sound configure byte comp+0xb0;
// the ammo attribute index at comp+0x178 marks the projectile (info +0x18d |= 4) when the projectile entity's decl (+0x2f8) is the weapon
// decl's +0x310; info +0x1a0 = decl +0x308 when the shot's projectile def is decl +0x300. Speed is the constant 1.
inline constexpr std::uintptr_t voltaic_configure = 0xb0, voltaic_configure_from = 0xe0, voltaic_mark_attribute = 0x178,
    voltaic_entity_decl = 0x2f8, voltaic_mark_decl = 0x310, voltaic_info_def = 0x300, voltaic_info_value = 0x308, voltaic_info_field = 0x1a0;
#else
inline constexpr const char* name = "Dishonored 2";
inline constexpr const char* exe = "Dishonored2.exe";
// v1777: both games default to E + Auto (the per-game trait remains for future overrides).
inline constexpr bool default_free_run_delivery = false;
inline constexpr bool frame_flush_skip_supported = true;   // D2 0x3591fc in the Present-path function 0x3591b0
inline constexpr std::uint64_t render_pipeline_depth = 1;   // Setup N is consumed by Begin N+1
inline constexpr bool optional_native_consumers = false;    // every verified consumer is required
inline constexpr bool billie_avatar = false;
inline constexpr unsigned note_hand_first_character = 0, note_hand_character_end = 2;   // Corvo (0), Emily (1)
inline constexpr const char* sword_copy_def = "models/campaign/dunwall/midnightassets/sword_player_midnight.def";
// D2 0x6332d0: velocity [rsp+0x50], launch point [rsp+0x70] = 8 floats past it.
inline constexpr int grenade_spawn_float_delta = 8;
inline constexpr bool has_foresight = false;
inline constexpr const char* wrist_energy_meter = "_masterHUD._manaMeter";
inline constexpr bool has_heart = true;    // the Heart (heart.inventoryitem): the body holsters' chest pocket (holster_rig.hpp)
// D2 0x86cbf0: mov rax,rsp (3); push rsi (1); sub rsp,0x60 (4) = 8 bytes; UWOP_ALLOC_SMALL 0x60 at 8, UWOP_PUSH_NONVOL rsi at 4.
inline constexpr double player_blade_length = 0.65;   // Corvo/Emily's sword (its bbox)
inline constexpr bool sword_copy_spawns_hidden = false;
inline constexpr std::size_t slash_perform_steal = 8;
inline constexpr std::array<unsigned char,8> slash_perform_unwind{1,8,2,0,8,0xb2,4,0x60};
inline constexpr bool ranged_player_weapon_is_voltaic = false;   // the pistol and the crossbow (arkCpntWeaponGun / arkCpntWeaponCrossbow)
inline constexpr bool bind_any_arm_joint = false;   // D2: hand attachment 59 (and a forearm helper) only, as since v1319
inline constexpr std::uintptr_t voltaic_comp_vtable = 0, voltaic_decl_vtable = 0;
inline constexpr std::uintptr_t power_swapper_vtable = 0, power_theeye_vtable = 0, power_mimic_vtable = 0;
inline constexpr std::uintptr_t voltaic_loaded_ammo = 0, voltaic_ammo_entry = 0;
inline constexpr std::uintptr_t available_states_owner = 0;inline constexpr std::uint32_t state_despawn_swapper = 0xffffffffu;
inline constexpr std::uintptr_t hook_mine_equipment_vtable = 0;
inline constexpr std::uintptr_t weapon_states_vtable = 0, entity_components_offset = 0, weapon_state_current = 0, weapon_state_pending = 0;
inline constexpr bool gadget_mode_switch = false;  // D2's stun mine / spring razor have no modes
inline constexpr std::uintptr_t slash_state_vtable = 0;
inline constexpr std::uintptr_t void_strike_attr_index = 0, attribute_entries = 0, attribute_stride = 0, attribute_value = 0;
inline constexpr std::uint32_t state_choke = 41, state_use_power = 63, state_change_weapon = 0xffffffffu, state_swapper = 0xffffffffu,
    state_cancel_void_strike = 0xffffffffu, state_mimicking = 0xffffffffu, state_use_mimic = 0xffffffffu, state_possession = 26;
inline constexpr std::uintptr_t voltaic_entity_vtable = 0;
inline constexpr std::uintptr_t entity_id_offset = 0xa8, entity_flags_offset = 0xd0;
inline constexpr std::uintptr_t entity_model_offset = 0xf0;
inline constexpr std::uintptr_t entity_bind_list = 0xb0;
inline constexpr std::uintptr_t entity_bind_offset = 0x358;
// v1522: the Placeable's ghost handle (0x451a07), the throwable's stuck bit (stick 0x4c6e51: comp+0x438 |= 0x80)
inline constexpr std::uintptr_t mine_ghost_handle = 0x1a0, mine_stuck_offset = 0x438; inline constexpr unsigned mine_stuck_bit = 0x80;
// v1523: the Placeable's check 0x451430 (decl = comp+8): |hit-eye| <= decl+0x230 + decl+0x234, angle(eye->hit, view forward) <= decl+0x238 degrees
inline constexpr std::uintptr_t placeable_reach_decl = 0x230;
// v1524: the entity's spawn name (char*, tools/entities.py E_NAME; the idStr the idEntity ctor 0x874c50 builds at +0x20)
inline constexpr std::uintptr_t entity_spawn_name = 0x20;
// v1528 (Fable 5.2 design): the Placeable's sensor acquisition (update 0x4518b0 calls it first; true skips the range/cone check 0x451430)
inline constexpr std::uintptr_t placeable_acquire_rva = 0x451040;
// Hand-driven valves (native_crank_hold.hpp; research: crank-re.md). arkPlayerStateCrank: pool id, vtable, the cached crankable pointer (its id u32 is 8 bytes before);
// arkStateCrankable_Up: vtable, update RVA (vtable slot 3); crankable: midnight handle, isReverse byte, position float; the midnight manager = [game+0x39a5290]+mgr offset,
// IsPaused / Pause RVAs; PlayMidnight(crankable, reverse) RVA (0 = the game resumes the timeline itself in the Up update); entity hub / axis-row offsets.
inline constexpr std::uintptr_t crank_hook_update_rva = 0x49d150, crank_up_vtable = 0x1b5e258, crank_state_vtable = 0x1c3c9c8, crank_state_cache = 0xd8,
    crank_off_handle = 0xfc, crank_off_reverse = 0xf1, crank_off_pos = 0xe0, crank_midnight_mgr = 0x1f5338, crank_is_paused_rva = 0x7d6280, crank_pause_rva = 0x7d71f0,
    crank_play_midnight_rva = 0, crank_resume_rva = 0x7d8950, entity_hub_offset = 0x300, entity_axis_offset = 0x30c; inline constexpr unsigned crank_state_id = 85;
// Live grab of a living guard (native_live_pose.hpp; live-grab-design.md): the anim component's apply 0x53bcd0(comp, askerMask), AddJointMod_Full 0x53fbe0, arkCpntAnimEvolved vtable.
inline constexpr std::uintptr_t live_pose_apply_rva = 0x53bcd0, live_pose_adder_rva = 0x53fbe0, live_pose_comp_vtable = 0x1b80408;
// v1530 (Fable 5.2): idEntity SetModel by name, vtable 0x1c87d58 slot +0x68 (FindModel at [0x39a5290] vtable +0x98, then 0x87bcb0(ent, model, 1))
inline constexpr std::uintptr_t entity_set_model_by_name = 0x87b720;
inline constexpr bool sword_copy_takes_player_model = false;   // the copy def shows sword_player.md6, the player's own sword
inline constexpr std::uintptr_t voltaic_shot_overcharged = 0, voltaic_charge_flags = 0; inline constexpr unsigned voltaic_charge_bit = 0;
inline constexpr std::uintptr_t voltaic_special_item = 0, voltaic_variant_list = 0, voltaic_variant_on = 0, voltaic_variant_table = 0;
inline constexpr bool displaced_sword_stows = false;
inline constexpr const char* voltaic_copy_def = nullptr;
inline constexpr std::uintptr_t voltaic_configure = 0, voltaic_configure_from = 0, voltaic_mark_attribute = 0,
    voltaic_entity_decl = 0, voltaic_mark_decl = 0, voltaic_info_def = 0, voltaic_info_value = 0, voltaic_info_field = 0;
#endif
} // namespace d2vr::game_traits
