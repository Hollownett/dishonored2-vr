#pragma once
// v1163 performance mode: the player-rig mask per eye, from the rig draws themselves (replaces v1162's stencil bit: the sim census found
// the engine's depth-stencil states read 0xEF and write 0xBF of the stencil, refs OR 0xFF: no free bit).
//
// The link from a draw to the rig (v1162, sim-proven: 6 buffers, 12 rig draws per Present): a skinned rig model (both arms, the full-body
// avatar) owns two GPU skin-palette buffers (render model +0x2008 / +0x2040), and its draws bind one of them at VS t0..t2. Exact in any
// mode. Not covered (by decision): held weapons and props (the mover rules take them), NPC models the hands hold.
//
// The mask: right after each rig draw that writes the scene depth in a pass of the alternate one-view, the SAME draw is replayed with this
// file's pixel shader (SV_Position.z; v1179: and the own-motion flag) into a rig target (R32G32_FLOAT, the scene depth's size), the engine's depth view bound for the test
// with depth EQUAL, no depth write, no stencil, no blending: the rig depth where the rig won the depth test then. The engine's targets, depth
// state, blend state and pixel shader are restored; nothing of the engine's is written. Visibility is resolved at the copy (FsrTaa):
// Eye::rig = 255 where scene depth > 0 and |rig depth - scene depth| <= eps, so anything drawn over the rig later, in any order, wins.
// The rig target is cleared after each copy. The PS reads only SV_Position: system-value position links with any vertex shader that writes
// it, whatever its other outputs (checked on WARP with SV_Position not the first output, tests/rig_mask_check.cpp).
// Knob build/no-stale-eye-rig (dxgi_probe): inert (no detection, no replay, no mask).
//
// v1286 replay without render-target switches (sim v1285: 13 placed weapon draws a render cost 17.6 vs 8.6 ms frames, the mod's CPU ~1 ms:
// the four OM target switches of every replayed draw, not its three extra draws). The engine's RTVs and DSV stay bound; ONE
// OMSetRenderTargetsAndUnorderedAccessViews (KEEP targets, past the hooks) adds two pixel-shader UAVs at u6/u7 and one removes them again:
//  - mask (u7): the rig mask texture itself (R32G32_FLOAT, now also a UAV), written by an [earlydepthstencil] PS with the same value the
//    v1285 PS wrote (float2(z, 0 / 1 own / 2 held)), depth EQUAL against the engine's DSV as before, colour writes off (write mask 0 on all
//    targets, so the engine's RTVs get nothing);
//  - slices (u6): one R32_UINT texture array (2 slices, the hypothesis eye h), InterlockedMax of key = asuint(z) << 1 | (rig 1, held 0),
//    depth test and write off. Reverse-Z positive float bits are monotonic as uint and their sign bit is free, so the shift keeps the depth
//    exact and the max is "nearest wins" in any draw order (replaces the slices' own D32 GREATER; an exact depth tie now prefers rig).
//  take_target converts slice `slice` into the caller's R32G32_FLOAT (x depth, y 255 / 253, 0 0 none: what the consumers read, unchanged)
//  in one compute pass over the render rectangle that also zeroes both slices (where the v1285 copy and clears were); the mask is still
//  cleared by FsrTaa's ClearRenderTargetView after its copy. A draw whose engine set leaves no room (> 6 RTVs) or that has engine PS UAVs
//  bound gets the same three draws with the engine's RTVs unbound (2 OM switches, counted per reason) and its exact set (UAVs too) restored.
//  A device without FL 11.0 typed UAVs / R32_UINT atomics, or whose UAV shaders cannot be made, replays the v1285 way (counted per draw).
//  Knob build/legacy-rig-replay: the v1285 path everywhere (replay_legacy, the RTV/D32 slices and the copy), for A/B.
// v1288: the mask is an R32_UINT key texture as well (InterlockedMax(asuint(z) << 2 | 0 rig / 1 own / 2 held), no float2 store: the
//  stores of two replayed draws are not ordered), decoded and zeroed by the copy shader (u2). See uav_ready.
#include "shader_cache.hpp"
#include <d3d11.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <vector>
#include <mutex>
#include <sstream>
#include <string>

namespace d2vr {
// The copy/compare: t0 scene depth (float view), t1 rig target (x rig depth, y 1 = that draw had this eye's own previous palette and rows);
// u0 Eye::rig (R8_UINT): 255 a visible rig pixel whose engine MV is this eye's own motion (v1179), 254 a visible rig pixel without (the
// engine's vectors), 253 (v1183) a visible held weapon / held prop pixel (rigid, attached to a hand, no own motion), 0 not rig (consumers
// that test > 0 see all three as rig); u1 counters: [0] mask pixels, [1] near misses (rig depth present,
// eps < |difference| <= 64 eps: an eps too tight shows here), [2] own-motion pixels, [3] (v1207) rig pixels whose engine motion vector (t2, the
// TAA's MV input, UV of the render rectangle; unbound reads 0) is not finite or longer than 256 px. k.xy eps = x + y * depth, k.zw the render rectangle.
// v1209: the bound is a quarter of the render width (no hand or body point crosses a quarter of the eye's view between two renders of that eye:
// 5 m/s at 0.3 m is ~340 px of 1922; the measured wild vectors are 40,000+ px). Such a pixel is marked 252 (rig, no own motion) and
// RigMask::guard rewrites its motion vector to zero before the motion pass and the upscaler read it.
// v1213: the bound is the render width (v1212 swing 5331/5332: an exact pair, the right arm moved 0.15-0.23 m and up to 50 deg in two engine
// frames, 124k rig pixels past a quarter width were TRUE motion the guard zeroed). Past a whole render width a vector leaves the view: TAA
// cannot use it, and the start-up/vanish garbage (40,000 px) stays caught.
// v1288: u2 = the UAV replay's mask keys (R32_UINT: asuint(rig depth) << 2 | 0 rig / 1 own / 2 held, InterlockedMax), read in place of t1
// and zeroed here for the next render (the v1285 replay leaves u2 unbound: reads 0, t1 as before).
// 2026-12-03 (user: a sword crossing the other hand's weapon tears, a thin background line): the key carries three class bits,
// (asuint(z) >> 1) << 3 | class (the lowest mantissa bit of the depth is dropped: <= 1 ulp, inside eps), class 4/5 = a held draw whose hand
// the placement knows (RigMask::mark_held_side 0/1). u5 (R8_UINT, optional) = that hand + 1 for a held texel, 0 unknown: spacewarp v2 takes
// it over its geometric guess (the nearer palm-to-tip segment). The glass keys (u3) keep asuint(z) << 2 | class.
inline constexpr char rig_mask_copy_source[]=
    "Texture2D<float> z:register(t0);Texture2D<float2> r:register(t1);Texture2D<float2> mv:register(t2);RWTexture2D<uint> o:register(u0);RWByteAddressBuffer n:register(u1);"
    "RWTexture2D<uint> rk:register(u2);RWTexture2D<uint> gk:register(u3);RWTexture2D<float> go:register(u4);RWTexture2D<uint> so:register(u5);cbuffer C:register(b0){float4 k;};groupshared uint g[6];"
    "[numthreads(8,8,1)] void main(uint3 i:SV_DispatchThreadID,uint t:SV_GroupIndex){"
    "if(t<6) g[t]=0;GroupMemoryBarrierWithGroupSync();"
    "const bool inside=all(float2(i.xy)<k.zw);const float d=z.Load(int3(i.xy,0));const uint kq=rk[i.xy];rk[i.xy]=0;"
    "const uint kc=kq&7u;const float2 rq=kq?float2(asfloat((kq>>3)<<1),float(kc)):r.Load(int3(i.xy,0));const float q=rq.x;"
    "const float e=k.x+k.y*d,a=abs(q-d);const bool rig=inside && d>0 && q>0 && a<=e,held=rig && rq.y>1.5,own=rig && !held && rq.y>0.5;"
    "o[i.xy]=held?(rq.y>2.5 && rq.y<3.5?251:253):own?255:rig?254:0;so[i.xy]=held && kq && kc>=4u?kc-3u:0;"
    "\n#ifdef D2VR_KEY_DEBUG\nif(!rig && inside && d>0 && q>0) o[i.xy]=d>q?249:248;\n#endif\n"
    "if(rig) InterlockedAdd(g[0],1);else if(inside && d>0 && q>0 && a<=64*e) InterlockedAdd(g[1],1);"
    "if(own) InterlockedAdd(g[2],1);"
    "const float2 m=mv.Load(int3(i.xy,0))*k.zw;const float b=k.z;const bool wild=rig && !held && !(dot(m,m)<=b*b);if(wild) {o[i.xy]=252;InterlockedAdd(g[3],1);}"
    "const uint gq=gk[i.xy];gk[i.xy]=0;const float gz=asfloat(gq>>2);const bool glass=inside && gq && gz>d+e,gheld=glass && (gq&3u)==2u;go[i.xy]=glass?gz:0;"
    "if(gheld && !rig) o[i.xy]=253;if(glass) InterlockedAdd(g[4],1);if(gheld) InterlockedAdd(g[5],1);"
    "GroupMemoryBarrierWithGroupSync();if(t<6 && g[t]) n.InterlockedAdd(t*4,g[t]);}";
// eps for a depth view format: D24 one step is 2^-24 (the replay's float z vs the stored 24-bit value: half a step + rounding); float: 4 ulp.
inline void rig_mask_eps(DXGI_FORMAT depth_srv,float& absolute,float& relative) noexcept {
    if(depth_srv==DXGI_FORMAT_R24_UNORM_X8_TYPELESS || depth_srv==DXGI_FORMAT_D24_UNORM_S8_UINT) {absolute=3.f/16777215.f;relative=0;}   // v1598: 3 (the key drops one low depth bit for the hand side: up to ~2 steps)
    else if(depth_srv==DXGI_FORMAT_R16_UNORM || depth_srv==DXGI_FORMAT_D16_UNORM) {absolute=2.f/65535.f;relative=0;}
    else {absolute=1e-9f;relative=4.f/8388608.f;}
}

// v1166: rig motion vectors in alternate mode. The skinned depth-prepass VS (arkdefault/vertex TransformVertex, USESKINNING) skins the
// previous position with ro_previousframeskinningmatrices = VS t0 and the current with ro_matrices = VS t1 (v663 draw census: t0 = the
// model's previous wrapper, t1 its current; the colour pass binds the current at t2), then multiplies with cb_previousmvpmatrix rows.
// The engine ping-pongs the two wrappers every engine frame (0x25dfd0: previous index = current, current ^= 1 while dirty; 0x25f930
// maps the new current with WRITE_DISCARD (0x2d3c60 -> context vtable +0x70) and writes the CPU palette into it; 0x25da80 hands out the
// current as "previous" while +0x1fb0 has 4/0x10/0x20), so the previous palette is the last ENGINE frame's: in alternate mode the other
// eye's render one tick ago. Its rows are the other eye's too (raw).
// v1179: the eye's own previous palette comes from GPU order, not from labels. At each render's GPU skin copy of a rig model (0x25f930, once
// per engine frame, on the context the engine uploads on, ahead of that render's draws) three mod buffers rotate: P <- B, B <- A, A <- the
// new current palette. With one render per engine frame and the eyes alternating, P then holds the palette of the render two engine frames
// back = this eye's previous render, whatever eye/frame a draw's classification says. Valid after three consecutive engine frames
// (rig_ring_valid); a skipped frame (no skin copy) restarts the run. The v1166-v1170 per-eye slots keyed by the draw's classified frame,
// and the per-frame validity tally, are gone: validity is per draw (own pair or not) and reaches the motion pass per pixel through the mask.
inline constexpr unsigned rig_ring_run_needed=3;
// v1185 (sim v1183: two renders whose whole rig read 40,000 px p50 with own pairs): a draw takes the ring only when its rotation for the
// engine frame the draw belongs to is already recorded (RigMask::frame_fn at the draw == the ring's last rotation) and the run has lasted
// rig_ring_proven frames; otherwise zero motion (254). Counted: ring_late, ring_young.
inline constexpr unsigned rig_ring_proven=8;
// v1206: the tagged palette ring (RigMask::Ring): a slot is rewritten rig_ring_slots engine frames after its render, so a draw that reads this
// eye's previous render (2 back) stays valid while its command list waits behind up to 5 later skin copies
inline constexpr unsigned rig_ring_slots=8;
// Pure: the run length after a rotation at engine frame `frame` (last = the frame of the previous rotation, ~0u none).
inline unsigned rig_ring_run(std::uint32_t last,unsigned run,std::uint32_t frame) noexcept {
    if(last==frame) return run;                       // same engine frame: already rotated (a second call does nothing)
    return last!=~0u && frame==last+1u?(run<255u?run+1u:run):1u;
}
inline bool rig_ring_valid(unsigned run) noexcept {return run>=rig_ring_run_needed;}

class RigMask {
public:
    static constexpr unsigned buffer_slots=6;
    inline static std::atomic<bool> enabled{};          // dxgi_probe, each Present: alternate-eye on and build/no-stale-eye-rig absent
    inline static std::atomic<std::uintptr_t> view{};    // the alternate one-view whose passes are replayed (0: a paired frame)
    // v1555 paired (true) stereo spacewarp mask (dxgi_probe: build/spacewarp-rig-mask or truth alt bit 2048, default off): with view 0 the draws of
    // either eye's view (paired_view[e], the eye's Setup) are replayed like the one-view's; the copy then marks class 1 (255) for the avatar
    // BODY's draws (no own motion in paired mode), so in paired mode 255 means "body", 254 arm, 253/251 held
    inline static std::atomic<bool> paired{};
    inline static std::array<std::atomic<std::uintptr_t>,2> paired_view{};
    // FsrTaa's copy (paired): this eye replayed rig/held draws since its last copy or the one before (the CPU counts may land a render late)
    static bool eye_had_rig(unsigned e) noexcept {
        e&=1u;const auto n=eye_replays_[e].exchange(0,std::memory_order_relaxed);
        return n || eye_replays_last_[e].exchange(n,std::memory_order_relaxed);
    }
    static bool body_published() noexcept {return buffers_[4].load(std::memory_order_relaxed) || buffers_[5].load(std::memory_order_relaxed);} // the avatar body's two wrappers
    // v1171: rig motion vectors (own previous palette + rows, v1166-v1169) are opt-in: dxgi_probe sets this from build/stale-eye-rig-motion.
    // Off: rig draws keep the engine's previous rows and palette (v1165), no copies, no substitution, rig pixels zeroed by the mask.
    inline static std::atomic<bool> motion{false};
    using FrameFn=std::uint32_t(*)() noexcept;inline static std::atomic<FrameFn> frame_fn{}; // v1185: the engine frame counter (dxgi_probe)
    struct DrawArgs {unsigned kind{};UINT count{},instances{1},start{};INT base{};UINT first{};}; // 0 DrawIndexed 1 ..Instanced 2 Draw 3 DrawInstanced
    using DrawFn=void(*)(ID3D11DeviceContext*,const DrawArgs&) noexcept;               // the engine's draw, past every hook
    using TargetsFn=void(*)(ID3D11DeviceContext*,UINT,ID3D11RenderTargetView* const*,ID3D11DepthStencilView*) noexcept; // OMSetRenderTargets, past the hooks
    // v1286: OMSetRenderTargetsAndUnorderedAccessViews, past the hooks (null: the context's own method, for the WARP checks)
    using TargetsUavFn=void(*)(ID3D11DeviceContext*,UINT,ID3D11RenderTargetView* const*,ID3D11DepthStencilView*,UINT,UINT,ID3D11UnorderedAccessView* const*,const UINT*) noexcept;
    inline static std::atomic<bool> legacy_replay{false}; // v1286: dxgi_probe at start-up, build/legacy-rig-replay (the v1285 RTV replay)
    // v1327 diagnostics (build/rig-key-debug): the copy marks a pixel whose mask key is present but differs from the scene depth 249 (scene
    // nearer) / 248 (scene farther), so the dumps tell a key overwritten later from a replay whose EQUAL test failed (no key: 0)
    inline static std::atomic<bool> key_debug{false};
    // v1327 (user, v1325 performance mode: the whole crossbow doubles, only with sleep / incendiary / howling bolts; sims v1327: 4658 of 6636 mask
    // target re-creations dropped keys not yet taken, 6415 replays): the mask target is ONE texture set keyed by the depth it was made for, and
    // held draws were replayed on three depths - the scene depth, another full-size depth and a half-size one. Each switch re-made the target,
    // so every key replayed before it in that render was lost: the parts drawn first (a special bolt's mechanism and ring pieces) had no mask,
    // went through the warp as scenery and were left behind while the hand moved. FsrTaa now names the scene depth it takes (scene_depth); a
    // one-view draw on any other depth is not replayed (status other_depth), so the target is only re-made on a resolution change.
    // Status recreated, lost [events, replays], take_miss (a take found the target made for another depth).
    static void scene_depth(ID3D11Resource* depth) noexcept {scene_depth_.store(depth,std::memory_order_relaxed);}
    inline static std::atomic<std::uint64_t> recreated_{},since_take_{},lost_events_{},lost_replays_{},take_miss_{},other_depth_{};
    static void publish(const std::array<std::uintptr_t,buffer_slots>& buffers) noexcept {
        unsigned n=0;
        for(unsigned i=0;i<buffer_slots;++i) {buffers_[i].store(buffers[i],std::memory_order_relaxed);n+=buffers[i]!=0;}
        published_buffers_.store(n,std::memory_order_relaxed);
    }
    static void present() noexcept { // Present thread
        rig_draws_last_.store(rig_draws_frame_.exchange(0,std::memory_order_relaxed),std::memory_order_relaxed);
        replays_last_.store(replays_frame_.exchange(0,std::memory_order_relaxed),std::memory_order_relaxed);
    }
    static bool draw_is_rig() noexcept {return tl_rig_;} // the draw now in a Scope binds a rig skin buffer (ObjectMotion)
    // v1183, ObjectMotion: this depth-writing one-view draw is a held weapon / held prop (its model frame is a held thing's): replayed into
    // the rig target with the held flag (mask 253). Not for rig draws (they keep their own class).
    // v1295 (sim v1291 dumps: a held crossbow's bolt and lower mechanism, 13-17k render px a render, were placed with the body - rigid with it
    // to 0.3-0.7 mm between the kept and the fresh render - but absent from both eyes' masks AND from the rig target, so the warp moved the
    // body as held (253, hand layer, target) and those parts as scenery (own vectors, the fresh eye's near-mover splat): torn, speckled parts).
    // A held draw of the one-view render is replayed wherever its pass was recorded: a depth-writing draw outside the passes the pass map names
    // for the one-view (tl_unmapped_c_) joins when the depth it writes is the scene depth this mask is made for. Outcome per mark (status
    // held_marks): [0] replayed (one-view pass), [1] replayed (other pass, v1295), [2] no depth write, [3] another depth target, [4] a rig draw,
    // [5] no one-view scope (no mask this frame / a nested draw).
    // v1567 (user, headset v1566 spacewarp v2: "hand bubbles tear the body and the mines / grenades / pistol on the belt"): an item the body
    // carries (a belt or holster item placed on the body side) was marked held (253) and v2 moved it with the nearest hand. In paired mode it
    // is the body's (255) now: it moves with the body. Status body_items.
    // v1569 (user, D2 headset: "the weapon on the hip ghosts while walking - only with spacewarp, old and new, not in native stereo"; belt
    // mines fine): as 255 the body rule gave a holster hanging along the thigh the leg's step. In paired mode a body-carried item is its own
    // class, 251 (spacewarp v2 layer ITEM: the torso rule, no legs); the RT fallback replay keeps it 255.
    static void mark_body_item() noexcept {
        if(tl_glass_) {tl_glass_=false;glass_body_items_.fetch_add(1,std::memory_order_relaxed);return;}   // a glass item on the body: no layer (as before)
        mark_held();if(tl_held_) {tl_held_body_=true;tl_side_=-1;body_items_.fetch_add(1,std::memory_order_relaxed);}}
    // 2026-12-03: a held draw whose hand (0/1, weapon_draw::Result::side) the placement knows: the mask key's class 4/5 (paired mode), the
    // copy's u5. A draw already held only gains its side; a body item has none.
    static void mark_held_side(int side) noexcept {
        if(!tl_held_) mark_held();
        if(tl_held_ && !tl_held_body_ && (side==0 || side==1)) {tl_side_=side;held_sided_.fetch_add(1,std::memory_order_relaxed);}}
    static int draw_held_side() noexcept {return tl_side_;}
    inline static thread_local int tl_side_{-1};inline static std::atomic<std::uint64_t> held_sided_{};
    inline static std::atomic<std::uint64_t> body_items_{};inline static thread_local bool tl_held_body_{};
    // 2026-12-03 glass layer (user: "glass objects look doubled while you move with Spacewarp on"): a translucent draw writes no depth, so
    // spacewarp moved its pixels with the depth of the opaque surface behind it, and a held glass never reached the mask (mark_held outcome 2).
    // In the paired (true stereo) mask, a draw of the engine's ALPHA_LIT (38) or DEPTHALPHA_LIT (33) pass on the scene depth that writes no
    // depth is replayed (replay_glass: the fast UAV path only) into an R32_UINT key texture: InterlockedMax(asuint(z) << 2 | 2 held / 0),
    // depth GREATER_EQUAL against the engine's depth (reverse-Z: in front of the opaque), no depth write, no slices. World glass only when
    // ObjectMotion read the draw's model rows (glass_rows: no particles). FsrTaa's copy (u3 keys -> u4 R32_FLOAT, 0 none; keys zeroed) keeps a
    // key in front of the final depth and marks a held glass 253 where the mask is 0; spacewarp v2 takes it as SpacewarpV2Inputs::glass.
    // Knob build/spacewarp-glass (dxgi_probe -> glass_knob): off (nothing replays: the old behaviour), held (only held glass), all (default).
    // glass_lens (dxgi_probe, a lens / spyglass view this frame): all behaves as held. Not in the one-view (alternate-eye) mask.
    inline static std::atomic<int> glass_mode{2};inline static std::atomic<bool> glass_lens{};
    // 2026-12-03 (user, headset v1596: glass "got better", but while walking what is seen through it moved a lot; standing and turning: fine):
    // one depth per pixel cannot carry both a pane and the room behind it. A see-through PANE (a window, a display case: a flat draw of at most
    // this many indices/vertices; a quad 6, a box 36) keeps the depth behind it, a glass OBJECT (a bottle, a glass: hundreds) its own.
    // Held glass always. Knob build/spacewarp-glass-pane (a number; 0: every world glass is an object).
    inline static std::atomic<unsigned> glass_pane_max{36};
    static constexpr bool glass_is_pane(unsigned count,bool held,unsigned pane_max) noexcept {return !held && count<=pane_max;}
    static void glass_knob(const std::string& text) noexcept {glass_mode.store(text.rfind("off",0)==0?0:text.rfind("held",0)==0?1:2,std::memory_order_relaxed);}
    static void glass_rows() noexcept {tl_glass_rows_=true;}
    static bool glass_candidate() noexcept {return tl_glass_;}   // v1593 review: ObjectMotion gathers rows for it even without weapon placement   // ObjectMotion: this draw has model rows (a mesh, not a particle batch)
    static bool eye_had_glass(unsigned e) noexcept {   // FsrTaa's copy: as eye_had_rig
        e&=1u;const auto n=eye_glass_[e].exchange(0,std::memory_order_relaxed);
        return n || eye_glass_last_[e].exchange(n,std::memory_order_relaxed);
    }
    inline static std::array<std::atomic<std::uint64_t>,2> glass_seen_{},glass_replays_{},eye_glass_{},eye_glass_last_{};   // [0] pass 33, [1] pass 38; per eye
    inline static std::array<std::atomic<std::uint64_t>,3> glass_skips_{};   // legacy replay / no UAV kit, no target, no room (engine PS UAVs or > 6 RTVs)
    inline static std::atomic<std::uint64_t> glass_held_{},glass_body_items_{},glass_panes_{};
    inline static thread_local bool tl_glass_{},tl_glass_held_{},tl_glass_rows_{};
    static std::uint64_t glass_held_count() {return glass_held_.load();}   // 2026-12-05 (v1603): held-glass draws replayed, for the brief status
    static std::string glass_json() {
        const auto a=[](const std::atomic<std::uint64_t>& v) {return std::to_string(v.load());};
        return "{\"mode\":"+std::to_string(glass_mode.load())+",\"lens\":"+(glass_lens.load()?"true":"false")+",\"seen\":["+a(glass_seen_[0])+","+a(glass_seen_[1])+"],\"replays\":["+a(glass_replays_[0])+","+a(glass_replays_[1])+
               "],\"held\":"+a(glass_held_)+",\"panes\":"+a(glass_panes_)+",\"pane_max\":"+std::to_string(glass_pane_max.load())+",\"body_items\":"+a(glass_body_items_)+",\"skips\":["+a(glass_skips_[0])+","+a(glass_skips_[1])+","+a(glass_skips_[2])+"]}";
    }
    static void mark_held() noexcept {
        if(tl_rig_) {held_marks_[4].fetch_add(1,std::memory_order_relaxed);return;}
        if(tl_glass_) {tl_glass_held_=true;return;}   // a held glass: the glass layer's held class (was outcome 2)
        unsigned outcome=tl_depth_?0u:tl_scoped_?2u:5u;
        if(!tl_depth_ && tl_unmapped_c_) {outcome=unmapped_writes_scene_depth(tl_unmapped_c_);tl_depth_=outcome==1;}
        held_marks_[outcome].fetch_add(1,std::memory_order_relaxed);
        if(tl_depth_) {tl_held_=true;held_draws_.fetch_add(1,std::memory_order_relaxed);}
    }
    // v1190 rig target (rig_target.hpp, knob build/stale-eye-rig-target): each rig/held draw this mask replays is drawn once more, depth-only,
    // into the STALE eye's target camera: ObjectMotion binds the draw's per-instance constants with its rows retargeted (target_bind) and
    // restores them (target_restore). Target: R32G32_FLOAT at the scene depth's size (x = reverse-Z depth in the target camera, the engine's
    // depth convention; y = class 255 rig / 253 held; 0 0 = none), its own D32 depth (GREATER: the nearest replayed draw wins). FsrTaa copies it
    // out per render (take_target) and clears it.
    inline static std::atomic<bool> target_on{false};
    // v1199: the target is two slices, one per hypothesis "this draw belongs to a render of eye h" (h = 0, 1): slice h gets the draw's
    // rows retargeted with E of eye h's latest Setup (rig_target::Book::latest_of). For the render the draw really belongs to (eye f), eye f's
    // latest Setup IS that render (eye f's next Setup is two renders away), so slice f is exact whatever thread timing did; the take copies
    // slice f = the fresh eye of the render being taken (FsrTaa knows it from the render's receipt, in GPU order). No per-draw view needed.
    using TargetBind=bool (*)(ID3D11DeviceContext*,unsigned slice) noexcept;using TargetRestore=void (*)(ID3D11DeviceContext*) noexcept;
    inline static std::atomic<TargetBind> target_bind{};inline static std::atomic<TargetRestore> target_restore{};
    static bool target_wanted() noexcept {return target_on.load(std::memory_order_relaxed) && tl_depth_ && (tl_rig_ || tl_held_);}
    static bool draw_is_held() noexcept {return tl_held_;}
    static bool draw_depth() noexcept {return tl_depth_;}
    // v1307 (user: a summoned copy's crossbow parts ghost; sims: with two crossbows the engine draws both weapons' identical upgrade parts as ONE
    // instanced draw whose instance matrices come from its instance buffer, which ObjectMotion cannot read): a held mesh drawn instanced joins the
    // held class in the mask. It has no rows to retarget, so it stays out of the rig target and does not void it. Outcome counted in held_marks.
    static void mark_held_untargeted() noexcept {
        if(tl_rig_ || tl_held_) return;
        mark_held();
        if(tl_held_) {tl_no_target_=true;tl_target_[0]=tl_target_[1]=false;instanced_held_.fetch_add(1,std::memory_order_relaxed);}
    }
    static std::uint64_t instanced_held() noexcept {return instanced_held_.load(std::memory_order_relaxed);}
    // v1310 (user, v1309: the crossbow upgrades still ghost with two weapons; logs: the held parts' meshes are batched with WORLD instances of the
    // same mesh, e.g. the bolt mesh drawn with 2, 3, 7 and 10 instances): the mask replay of such a draw binds, at the VS slot of the engine's
    // direct-instancing buffer, a copy of it with every record that is not a held part zeroed (ObjectMotion::held_instance_view), so only the
    // held instances leave pixels. Thread-local for the draw in this Scope; the view is AddRef'd here and released with the Scope.
    static void swap_instances(UINT slot,ID3D11ShaderResourceView* v) noexcept {
        if(tl_swap_view_) tl_swap_view_->Release();
        tl_swap_view_=v;tl_swap_slot_=slot;if(v) {v->AddRef();instance_swaps_.fetch_add(1,std::memory_order_relaxed);}
    }
    static std::uint64_t instance_swaps() noexcept {return instance_swaps_.load(std::memory_order_relaxed);}
    // v1315: the instanced held mesh of this Scope HAS a rig target after all: per slice, a copy of its instance buffer whose held records are
    // retargeted (ObjectMotion::instance_target_views), bound at the swap slot for the slice draws. The part is class 253 like any held draw.
    static void target_instances(ID3D11ShaderResourceView* const (&views)[2]) noexcept {
        if(!tl_held_ || !tl_swap_view_ || !views[0] || !views[1]) return;
        for(unsigned k=0;k<2;++k) {if(tl_slice_view_[k]) tl_slice_view_[k]->Release();tl_slice_view_[k]=views[k];tl_slice_view_[k]->AddRef();}
        tl_no_target_=false;tl_target_[0]=tl_target_[1]=true;instanced_targeted_.fetch_add(1,std::memory_order_relaxed);
    }
    static std::uint64_t instanced_targeted() noexcept {return instanced_targeted_.load(std::memory_order_relaxed);}
    // v1317 (user v1316 headset: 19 % of renders lost the rig target to a "rig" draw it could not retarget, DrawIndexedInstanced of a 108-index
    // mesh, 1 instance; sim: a 174-index mesh with 7-10 instances): an instanced draw whose VS has no reflected layout was taken for a rig draw
    // because an arm palette was still bound in t0..t7 from the draw before it. Such a draw is not the rig: it leaves the rig class (no mask
    // replay, no target miss). build/legacy-instanced-rig: v1316.
    inline static std::atomic<bool> instanced_rig_check{true};
    static void not_rig() noexcept {if(tl_rig_) {tl_rig_=false;tl_prepass_=false;not_rig_.fetch_add(1,std::memory_order_relaxed);}}
    static std::uint64_t not_rig_count() noexcept {return not_rig_.load(std::memory_order_relaxed);}
    // v1316 diagnostics (user v1315 session: 20 % of renders lost the rig target to rig draws ObjectMotion could not retarget, its VS without a
    // reflected layout): which draws those are - kind (0 indexed, 1 indexed instanced, 2 draw, 3 instanced), index count, instances, held
    struct NoRetarget {std::atomic<std::uint64_t> key{},n{};};
    static std::array<NoRetarget,12> no_retarget_draws_;
    static void note_no_retarget(const DrawArgs& a) noexcept {
        const std::uint64_t key=(static_cast<std::uint64_t>(a.kind&3u)<<62)|(static_cast<std::uint64_t>(tl_held_?1:0)<<61)|(static_cast<std::uint64_t>(std::min<UINT>(a.instances,255u))<<32)|a.count;
        for(auto& e:no_retarget_draws_) {std::uint64_t k=e.key.load(std::memory_order_relaxed);
            if(k==key || (!k && e.key.compare_exchange_strong(k,key,std::memory_order_relaxed)) || k==key) {e.n.fetch_add(1,std::memory_order_relaxed);return;}}
    }
    static std::string no_retarget_json() {
        std::string o="[";bool first=true;
        for(const auto& e:no_retarget_draws_) {const std::uint64_t k=e.key.load();if(!k) continue;
            o+=std::string(first?"":",")+"["+std::to_string(k>>62)+","+std::to_string((k>>61)&1u)+","+std::to_string(k&0xffffffffu)+","+std::to_string((k>>32)&0xffu)+","+std::to_string(e.n.load())+"]";first=false;}
        return o+"]";
    }
private:
    struct SwapView {
        ID3D11DeviceContext* c{};ID3D11ShaderResourceView* engine{};bool on{};
        explicit SwapView(ID3D11DeviceContext* context) noexcept:c(context) {
            if(!c || !tl_swap_view_) return;
            c->VSGetShaderResources(tl_swap_slot_,1,&engine);c->VSSetShaderResources(tl_swap_slot_,1,&tl_swap_view_);on=true;
        }
        ~SwapView() {if(on) {c->VSSetShaderResources(tl_swap_slot_,1,&engine);if(engine) engine->Release();}}
    };
    // v1315: the slice draws of an instanced held mesh bind its retargeted records (the engine's view restored after the last slice);
    // any other draw binds ObjectMotion's retargeted rows (TargetBind)
    struct SliceSwap {
        ID3D11DeviceContext* c{};ID3D11ShaderResourceView* engine{};bool on{};
        explicit SliceSwap(ID3D11DeviceContext* context) noexcept:c(context) {if(c && tl_slice_view_[0] && tl_slice_view_[1]) {c->VSGetShaderResources(tl_swap_slot_,1,&engine);on=true;}}
        bool bind(unsigned k,TargetBind b,TargetRestore r) const noexcept {
            if(on) {c->VSSetShaderResources(tl_swap_slot_,1,&tl_slice_view_[k]);return true;}
            return b && r && b(c,k);
        }
        ~SliceSwap() {if(on) {c->VSSetShaderResources(tl_swap_slot_,1,&engine);if(engine) engine->Release();}}
    };
    static void clear_swap() noexcept {if(tl_swap_view_) {tl_swap_view_->Release();tl_swap_view_=nullptr;}for(auto*& v:tl_slice_view_) if(v) {v->Release();v=nullptr;}}
public:   // v1306 diagnostics: this one-view draw writes the scene depth the mask is made for
    static void mark_target(bool ok) noexcept {tl_target_[0]=tl_target_[1]=ok;} // false: no retarget for this render (counted at the replay)
    static void mark_target(bool ok0,bool ok1) noexcept {tl_target_[0]=ok0;tl_target_[1]=ok1;} // v1199: per slice (hypothesis eye)
    // FsrTaa's copy (immediate/job context of the render's TAA pass): the target of this scene depth copied into `out` (same size and format;
    // created by the caller from target_desc) and cleared; true when this render replayed rig draws and none missed its retarget.
    static bool target_desc(ID3D11Resource* depth,D3D11_TEXTURE2D_DESC& d) {
        std::lock_guard<std::mutex> lock(mutex_);
        if(target_.depth==depth && target_.keys) { // v1286: the v1285 shape (R32G32_FLOAT, 2 slices); the UAV flag asks for a UAV-capable copy
            target_.keys->GetDesc(&d);d.Format=DXGI_FORMAT_R32G32_FLOAT;d.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS;return depth!=nullptr;}
        if(!depth || target_.depth!=depth || !target_.trg) return false;
        target_.trg->GetDesc(&d);return true;
    }
    // v1191: only the render rectangle (w x h at the top left) is copied and cleared (was the whole target: 54 MB a render at 2496x2688)
    // v1199: `slice` = the fresh eye of the render whose target is taken (its rows were retargeted under that hypothesis); both slices are
    // cleared. Valid: no draw missed that slice's retarget, and draws were replayed this render or the previous one. The draw and miss
    // counters are CPU-side and a render's late draws can be recorded after the previous render's take (v1198: 907 of 5370 renders counted
    // 0 draws while their neighbours counted ~2 renders' worth; the GPU target itself was complete), so one render of slack is allowed.
    static bool take_target(ID3D11DeviceContext* c,ID3D11Resource* depth,ID3D11Texture2D* out,std::uint64_t& draws,UINT w=0,UINT h=0,unsigned slice=0) {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> trg;std::array<Microsoft::WRL::ComPtr<ID3D11RenderTargetView>,2> rtv;std::array<Microsoft::WRL::ComPtr<ID3D11DepthStencilView>,2> dsv;
        Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> keys,out_uav;Microsoft::WRL::ComPtr<ID3D11ComputeShader> convert;Microsoft::WRL::ComPtr<ID3D11Buffer> cb; // v1286
        {std::lock_guard<std::mutex> lock(mutex_);
         if(depth && target_.depth==depth && target_.keys) {trg=target_.keys;keys=target_.key_uav;convert=uav_.convert;cb=uav_.cb;if(out) out_uav=out_view(out);} // v1286
         else {if(!depth || target_.depth!=depth || !target_.trg) return false;trg=target_.trg;rtv=target_.trg_rtv;dsv=target_.trg_dsv;}}
        slice&=1u;
        draws=target_draws_frame_.exchange(0,std::memory_order_relaxed);const auto before=target_draws_last_.exchange(draws,std::memory_order_relaxed);
        const auto misses=target_misses_frame_[slice].exchange(0,std::memory_order_relaxed);target_misses_frame_[slice^1u].store(0,std::memory_order_relaxed);
        if(no_retarget_frame_.exchange(0,std::memory_order_relaxed) && misses) invalid_no_retarget_.fetch_add(1,std::memory_order_relaxed); // v1295
        D3D11_TEXTURE2D_DESC d{};trg->GetDesc(&d);
        const bool part=w && h && w<=d.Width && h<=d.Height && (w<d.Width || h<d.Height);
        const D3D11_BOX box{0,0,0,part?w:d.Width,part?h:d.Height,1};const D3D11_RECT rect{0,0,static_cast<LONG>(box.right),static_cast<LONG>(box.bottom)};
        if(keys) { // v1286: slice `slice` converted into `out` (the box only) and both slices zeroed, one compute pass
            const bool converted=convert_keys(c,keys.Get(),out_uav.Get(),convert.Get(),cb.Get(),box.right,box.bottom,slice) && (!out || out_uav);
            if(!converted) convert_failures_.fetch_add(1,std::memory_order_relaxed);
            const bool valid=converted && (draws>0 || before>0) && misses==0;(valid?target_valid_:target_invalid_).fetch_add(1,std::memory_order_relaxed);
            if(!draws) (before?target_lent_:target_empty_).fetch_add(1,std::memory_order_relaxed);
            return valid;
        }
        if(out) c->CopySubresourceRegion(out,0,0,0,0,trg.Get(),slice,&box); // subresource `slice` = array slice `slice` (one mip)
        const float zero[4]{};
        Microsoft::WRL::ComPtr<ID3D11DeviceContext1> c1;const bool view_clear=part && SUCCEEDED(c->QueryInterface(IID_PPV_ARGS(&c1)));
        for(unsigned k=0;k<2;++k) {
            if(view_clear) c1->ClearView(rtv[k].Get(),zero,&rect,1); // ClearView takes no depth views:
            else c->ClearRenderTargetView(rtv[k].Get(),zero);
            c->ClearDepthStencilView(dsv[k].Get(),D3D11_CLEAR_DEPTH,0.f,0); // a depth clear stays whole (a fast clear on current GPUs)
        }
        const bool valid=(draws>0 || before>0) && misses==0;(valid?target_valid_:target_invalid_).fetch_add(1,std::memory_order_relaxed);
        if(!draws) (before?target_lent_:target_empty_).fetch_add(1,std::memory_order_relaxed);
        return valid;
    }
    // v1166, ObjectMotion at a rig draw (alternate): binds at the previous-palette slot (t0 in the prepass) this eye's own previous palette
    // (v1179: the model's ring P, see rig_ring_valid) when `rows_own` (the draw gets the eye's own previous rows) and the ring is valid, else
    // the current palette (zero motion; the caller then uses the current rows too). True: the own pair is in place; the mask replay of this
    // draw then marks its pixels as own motion (255). Restored in after(). `eye`/`frame` are only diagnostics now (eye < 0: no view).
    // A draw whose palette bindings are not the prepass form cannot be paired (its pixels stay 254: the engine's vectors).
    // v1206: `frame` = the render whose palette is this eye's previous one (the draw's receipt: previous render's engine frame; ~0u unknown)
    // v1212: `rows` = hash of the previous rows the caller will bind (the chain's rows of render `frame`): the slot is taken only when its
    // capturing draw drew exactly those rows, so palette and rows come from ONE draw of that render (else zero motion, pair_rows_mismatch)
    // v1213: `now` = this render's frame: its slot (captured first, at this draw) and the previous one must both hold a VR pose or both not
    // (skin_vr at capture); a switch (VR arms becoming active at start-up, or ending) is a real discontinuity: zero motion, skin_switch
    static bool previous_palette(ID3D11DeviceContext* c,int eye,std::uint32_t frame,bool rows_own,std::uint64_t rows=0,std::uint32_t now=~0u) noexcept {
        tl_own_=false;
        if(!tl_rig_ || !c) return false;
        if(!tl_prepass_ || !tl_current_) {
            // v1168: no previous-palette slot to set. Only a draw that writes a colour target (the prepass's motion-vector target) can carry
            // motion; a depth-only draw (no render target bound) cannot.
            std::array<ID3D11RenderTargetView*,D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> rtvs{};c->OMGetRenderTargets(static_cast<UINT>(rtvs.size()),rtvs.data(),nullptr);
            UINT targets=0;for(auto* r:rtvs) if(r) {++targets;r->Release();}
            const unsigned p=tl_pattern_%625;
            if(targets) {unpaired_.fetch_add(1,std::memory_order_relaxed);unpaired_patterns_[p].fetch_add(1,std::memory_order_relaxed);
                unpaired_pass_.store(tl_pass_,std::memory_order_relaxed);unpaired_targets_.store(targets,std::memory_order_relaxed);}
            else {depth_only_.fetch_add(1,std::memory_order_relaxed);depth_only_patterns_[p].fetch_add(1,std::memory_order_relaxed);depth_only_pass_.store(tl_pass_,std::memory_order_relaxed);}
            return false;
        }
        ID3D11ShaderResourceView* bind=tl_current_;bool own=false;
        if(rows_own && eye>=0) {
            if(ID3D11ShaderResourceView* v=ring_view(c,tl_model_,frame,rows,now)) {bind=v;own=true;}
            else no_history_.fetch_add(1,std::memory_order_relaxed);
        }
        if(!tl_saved_set_) {c->VSGetShaderResources(tl_prev_slot_,1,&tl_saved_t0_);tl_saved_set_=true;tl_saved_slot_=tl_prev_slot_;}
        c->VSSetShaderResources(tl_prev_slot_,1,&bind);
        (own?own_pairs_:zero_pairs_).fetch_add(1,std::memory_order_relaxed);
        tl_own_=own;return own;
    }
    // v1179, the engine's GPU skin copy of rig model `model` (0x25f930 hook, after the engine's upload): `c` the context it uploaded on,
    // `current` the buffer now holding this render's palette, `frame` the engine frame counter. Rotates the ring once per engine frame.
    // v1208: the slot is written from the CPU palette the engine uploaded (`cpu`, `cpu_bytes` = the wrapper's size; `uploaded` = this call's
    // original upload ran), never copied from the engine's dynamic wrapper: which wrapper +0x1fb2 names at this call, and what a dynamic
    // buffer DISCARD-mapped in another command list holds on this context, are not provable (v1198-v1207: whole renders of 40,000 px rig
    // vectors with a tag-matched slot). A frame without an upload writes the last uploaded palette (the wrappers still hold it). Until the
    // model's first upload is seen nothing is tagged (zero motion). `other`: the second wrapper, only for the fingerprint check.
    // v1210 diagnostics: `commit` = the image skin rewrote the CPU palette right before this upload, `race` = the CPU palette read after the
    // engine's upload differs from the one read just before it (something wrote it meanwhile); counted (status slot_no_commit, slot_races).
    // v1212: `why` = the image skin's outcome for this upload (dxgi_probe image_skin_commit: 0 wrote, 1 not active, 2 busy, 3 model unreadable,
    // 4 no image pose for this Present), logged per engine frame (skin_log_) for the wild-render notes
    // v1213: `vr` = this upload draws a VR pose (image skin wrote, or the tick's tracked palette): kept per model for capture_drawn
    static void skin_copied(ID3D11DeviceContext* c,unsigned model,ID3D11Buffer* current,std::uint32_t frame,const void* cpu,UINT cpu_bytes,bool uploaded,ID3D11Buffer* other=nullptr,bool commit=true,bool race=false,unsigned why=7,bool vr=true) noexcept {
        if(!c || !current || model>=ring_.size() || !motion.load(std::memory_order_relaxed)) return;
        skin_vr_[model].store(vr,std::memory_order_relaxed);skin_held_[model].store(why==5,std::memory_order_relaxed); // v1214: 5 = the image skin drew the held image
        Ring& r=ring_[model];
        D3D11_BUFFER_DESC d{};current->GetDesc(&d);
        ID3D11Device* owner{};current->GetDevice(&owner);if(owner) owner->Release(); // identity only
        std::lock_guard<std::mutex> lock(mutex_); // 3 calls a render; reset() and ring_view() take it too
        if(probe_on.load(std::memory_order_relaxed)) { // v1212 skin log; v1216: only with the probe (build/rig-forensics)
            SkinFrame& s=skin_log_[frame%skin_log_.size()];
            if(s.frame!=frame) {s=SkinFrame{};s.frame=frame;s.turns=rig_turns_now.load(std::memory_order_relaxed);}
            ++s.calls[model];s.uploads[model]+=uploaded;s.commits[model]+=commit;s.why[model]|=static_cast<std::uint8_t>(1u<<(why&7u));
        }
        if(!r.ready.load(std::memory_order_relaxed) || r.bytes!=d.ByteWidth || r.device!=owner) {
            r.ready.store(false,std::memory_order_release);r.clear();
            d.Usage=D3D11_USAGE_DEFAULT;d.CPUAccessFlags=0;d.BindFlags=D3D11_BIND_SHADER_RESOURCE;
            bool ok=owner!=nullptr;for(auto& b:r.slot) ok=ok && SUCCEEDED(owner->CreateBuffer(&d,nullptr,&b));
            if(!ok) {r.clear();failures_.fetch_add(1,std::memory_order_relaxed);return;}
            r.bytes=d.ByteWidth;r.device=owner;r.ready.store(true,std::memory_order_release);
        }
        if(uploaded && cpu && cpu_bytes==r.bytes) {
            r.upload.assign(static_cast<const std::uint8_t*>(cpu),static_cast<const std::uint8_t*>(cpu)+cpu_bytes);uploads_.fetch_add(1,std::memory_order_relaxed);
            if(other && !(frame%32)) fingerprint(c,model,current,other);
        } else if(uploaded) layout_refused_.fetch_add(1,std::memory_order_relaxed);
        if(uploaded && race) races_.fetch_add(1,std::memory_order_relaxed);
        if(!commit) no_commit_.fetch_add(1,std::memory_order_relaxed);
        // v1211: no slot is written here any more. v1210's draw-time probe: on every wild render the slot held exactly the CPU palette this
        // hook captured (GPU == shadow, rows == intended), always from an upload the image skin had not committed: the upload this hook sees
        // under a frame number is not provably the palette that render drew. capture_drawn() writes the slot at the draw from what it binds.
    }
    // v1211: render `frame`'s slot of the draw's rig model = a copy of the current palette (t1) this rig draw binds, recorded on the draw's own
    // context right at the draw: by construction what that render's skinning read as its current palette, whichever upload (committed by the
    // image skin or not, either engine wrapper) put it there. Once per render and model (the first named rig draw). A later render whose
    // previous render left no slot gets zero motion (ring_late), never another palette.
    // v1212: `rows` = hash of the current rows this draw binds (its CPU shadow; the probe's cb_eq proves GPU b2 == that shadow), kept with the slot
    static void capture_drawn(ID3D11DeviceContext* c,std::uint32_t frame,std::uint64_t rows=0) noexcept {
        if(!c || !tl_rig_ || !tl_prepass_ || !tl_current_ || frame==~0u || tl_model_>=ring_.size()) return;
        Ring& r=ring_[tl_model_];const unsigned k=frame%rig_ring_slots;
        if(!r.ready.load(std::memory_order_acquire) || r.tag[k].load(std::memory_order_acquire)==frame) return;
        Microsoft::WRL::ComPtr<ID3D11Resource> res;tl_current_->GetResource(&res);Microsoft::WRL::ComPtr<ID3D11Buffer> cur;
        if(!res || FAILED(res.As(&cur))) return;
        D3D11_BUFFER_DESC d{};cur->GetDesc(&d);Microsoft::WRL::ComPtr<ID3D11Device> device;c->GetDevice(&device);
        std::lock_guard<std::mutex> lock(mutex_);
        if(!r.ready.load(std::memory_order_relaxed) || r.tag[k].load(std::memory_order_relaxed)==frame || !r.slot[k]) return;
        if(r.bytes!=d.ByteWidth || r.device!=device.Get()) {capture_refused_.fetch_add(1,std::memory_order_relaxed);return;}
        r.tag[k].store(~0u,std::memory_order_release);
        c->CopyResource(r.slot[k].Get(),cur.Get());r.rows[k]=rows;r.vr[k]=skin_vr_[tl_model_].load(std::memory_order_relaxed); // v1213
        r.src[k]=static_cast<std::uint8_t>((r.vr[k]?0u:1u)|(skin_held_[tl_model_].load(std::memory_order_relaxed)?2u:0u)); // v1214
        r.tag[k].store(frame,std::memory_order_release);r.last.store(frame,std::memory_order_relaxed);rotations_.fetch_add(1,std::memory_order_relaxed);
    }
    // v1208 diagnostic: every 32nd uploading frame, both engine wrappers are read back and compared with the CPU palette just uploaded (status
    // fingerprint: [checks, current wrapper == CPU, other wrapper == CPU, neither, first differing byte of current]). Proves which wrapper
    // +0x1fb2 names after an upload and whether the CPU palette is the GPU layout.
    static void fingerprint(ID3D11DeviceContext* c,unsigned model,ID3D11Buffer* current,ID3D11Buffer* other) noexcept { // under mutex_
        auto& r=ring_[model];auto& f=fingerprints_[model];if(f.pending || !r.device) return;
        D3D11_BUFFER_DESC d{};current->GetDesc(&d);D3D11_BUFFER_DESC od{};other->GetDesc(&od);if(od.ByteWidth!=d.ByteWidth) return;
        d.Usage=D3D11_USAGE_STAGING;d.BindFlags=0;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;d.MiscFlags=0;d.StructureByteStride=0;
        if((!f.cur && FAILED(r.device->CreateBuffer(&d,nullptr,&f.cur))) || (!f.oth && FAILED(r.device->CreateBuffer(&d,nullptr,&f.oth)))) return;
        c->CopyResource(f.cur.Get(),current);c->CopyResource(f.oth.Get(),other);f.cpu=r.upload;f.pending=true;
    }
    static void poll_fingerprints(ID3D11DeviceContext* immediate) noexcept { // Present thread (immediate context): never waits
        if(!immediate) return;
        std::lock_guard<std::mutex> lock(mutex_);
        for(auto& f:fingerprints_) if(f.pending && f.cur && f.oth) {
            D3D11_MAPPED_SUBRESOURCE a{},b{};
            if(FAILED(immediate->Map(f.cur.Get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&a)) || !a.pData) continue;
            if(FAILED(immediate->Map(f.oth.Get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&b)) || !b.pData) {immediate->Unmap(f.cur.Get(),0);continue;}
            const bool cur_eq=!std::memcmp(a.pData,f.cpu.data(),f.cpu.size()),oth_eq=!std::memcmp(b.pData,f.cpu.data(),f.cpu.size());
            fp_[0].fetch_add(1);fp_[cur_eq?1:oth_eq?2:3].fetch_add(1);
            if(!cur_eq) {std::size_t i=0;while(i<f.cpu.size() && static_cast<const std::uint8_t*>(a.pData)[i]==f.cpu[i]) ++i;fp_first_diff_.store(i);}
            immediate->Unmap(f.oth.Get(),0);immediate->Unmap(f.cur.Get(),0);f.pending=false;
        }
        poll_probes(immediate); // v1210
    }
    // dxgi_probe: the one-view mode (re)starts (the alternate view appears after paired frames or a mode change): every ring starts over.
    // v1207: the copy/compare counts per render (FsrTaa::poll_rig_pixels, keyed by the render's receipt display): [mask px, own px, wild-MV px]
    static void note_mask(std::uint64_t display,std::uint32_t rig,std::uint32_t own,std::uint32_t wild) noexcept {
        auto& m=mask_census_[display%mask_census_.size()];m.display.store(~0ull,std::memory_order_release);
        m.n[0].store(rig,std::memory_order_relaxed);m.n[1].store(own,std::memory_order_relaxed);m.n[2].store(wild,std::memory_order_relaxed);m.display.store(display,std::memory_order_release);
        if(wild) {wild_renders_.fetch_add(1,std::memory_order_relaxed);wild_px_.fetch_add(wild,std::memory_order_relaxed);
            const PairSrc& p=pair_src_[display%pair_src_.size()];const unsigned b=p.display.load(std::memory_order_acquire)==display?p.bits.load(std::memory_order_relaxed):0u;
            guard_cause_[b&1u?0:b&6u?1:2].fetch_add(1,std::memory_order_relaxed);} // v1214
    }
    static bool mask_counts(std::uint64_t display,std::uint32_t (&out)[3]) noexcept {
        const auto& m=mask_census_[display%mask_census_.size()];if(m.display.load(std::memory_order_acquire)!=display) return false;
        for(unsigned i=0;i<3;++i) out[i]=m.n[i].load(std::memory_order_relaxed);
        return m.display.load(std::memory_order_acquire)==display;
    }
    inline static std::atomic<std::uint64_t> wild_renders_{},wild_px_{},guard_draws_{},guard_failures_{};
    // v1209 same-render guard (immediate context, in FsrTaa's job right after the mask copy/compare): every mask pixel marked 252 gets motion
    // vector (0,0) in `mv` (the TAA's motion input) = the zero-motion pair (current rows + current palette give exactly 0 since v1178).
    // The touched pipeline state is saved and restored. False: not drawn (counted).
    static bool guard(ID3D11DeviceContext* c,ID3D11Resource* mv,ID3D11ShaderResourceView* mask,UINT w,UINT h) noexcept {
        if(!c || !mv || !mask || !w || !h) return false;
        std::lock_guard<std::mutex> lock(mutex_);
        Microsoft::WRL::ComPtr<ID3D11Device> dev;c->GetDevice(&dev);
        if(guard_.device!=dev.Get()) {guard_={};guard_.device=dev.Get();}
        if(!guard_.vs && !guard_.failed) {
            static const char vs[]="float4 main(uint i:SV_VertexID):SV_Position{const float2 u=float2((i<<1)&2,i&2);return float4(u*float2(2,-2)+float2(-1,1),0,1);}";
            static const char ps[]="Texture2D<uint> m:register(t0);float2 main(float4 p:SV_Position):SV_Target{if(m.Load(int3(p.xy,0))!=252) discard;return float2(0,0);}";
            Microsoft::WRL::ComPtr<ID3DBlob> a,b;D3D11_BLEND_DESC bd{};bd.RenderTarget[0].RenderTargetWriteMask=D3D11_COLOR_WRITE_ENABLE_RED|D3D11_COLOR_WRITE_ENABLE_GREEN;
            D3D11_DEPTH_STENCIL_DESC dd{};D3D11_RASTERIZER_DESC rd{};rd.FillMode=D3D11_FILL_SOLID;rd.CullMode=D3D11_CULL_NONE;
            guard_.failed=FAILED(::d2vr::shader_cache::d3d_compile(vs,sizeof vs-1,nullptr,nullptr,nullptr,"main","vs_5_0",0,0,&a,nullptr)) || FAILED(::d2vr::shader_cache::d3d_compile(ps,sizeof ps-1,nullptr,nullptr,nullptr,"main","ps_5_0",0,0,&b,nullptr)) ||
                FAILED(dev->CreateVertexShader(a->GetBufferPointer(),a->GetBufferSize(),nullptr,&guard_.vs)) || FAILED(dev->CreatePixelShader(b->GetBufferPointer(),b->GetBufferSize(),nullptr,&guard_.ps)) ||
                FAILED(dev->CreateBlendState(&bd,&guard_.blend)) || FAILED(dev->CreateDepthStencilState(&dd,&guard_.depth)) || FAILED(dev->CreateRasterizerState(&rd,&guard_.raster));
        }
        if(guard_.failed) {guard_failures_.fetch_add(1,std::memory_order_relaxed);return false;}
        if(guard_.rtv_of!=mv) {
            guard_.rtv.Reset();guard_.rtv_of=nullptr;Microsoft::WRL::ComPtr<ID3D11Texture2D> t;D3D11_TEXTURE2D_DESC td{};
            if(FAILED(mv->QueryInterface(IID_PPV_ARGS(&t)))) {guard_failures_.fetch_add(1);return false;}
            t->GetDesc(&td);D3D11_RENDER_TARGET_VIEW_DESC v{};v.ViewDimension=D3D11_RTV_DIMENSION_TEXTURE2D;
            v.Format=td.Format==DXGI_FORMAT_R16G16_TYPELESS?DXGI_FORMAT_R16G16_FLOAT:td.Format==DXGI_FORMAT_R32G32_TYPELESS?DXGI_FORMAT_R32G32_FLOAT:
                td.Format==DXGI_FORMAT_R16G16B16A16_TYPELESS?DXGI_FORMAT_R16G16B16A16_FLOAT:td.Format;
            if(!(td.BindFlags&D3D11_BIND_RENDER_TARGET) || td.SampleDesc.Count!=1 || FAILED(dev->CreateRenderTargetView(mv,&v,&guard_.rtv))) {guard_failures_.fetch_add(1);return false;}
            guard_.rtv_of=mv;
        }
        // save
        ID3D11RenderTargetView* rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};ID3D11DepthStencilView* dsv{};c->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,rtvs,&dsv);
        ID3D11BlendState* blend{};float factor[4]{};UINT sample{};c->OMGetBlendState(&blend,factor,&sample);ID3D11DepthStencilState* ds{};UINT ref{};c->OMGetDepthStencilState(&ds,&ref);
        ID3D11RasterizerState* rs{};c->RSGetState(&rs);UINT nvp=D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;D3D11_VIEWPORT vps[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};c->RSGetViewports(&nvp,vps);
        ID3D11VertexShader* vs{};c->VSGetShader(&vs,nullptr,nullptr);ID3D11PixelShader* ps{};c->PSGetShader(&ps,nullptr,nullptr);ID3D11ShaderResourceView* t0{};c->PSGetShaderResources(0,1,&t0);
        ID3D11InputLayout* il{};c->IAGetInputLayout(&il);D3D11_PRIMITIVE_TOPOLOGY topo{};c->IAGetPrimitiveTopology(&topo);
        // draw
        ID3D11RenderTargetView* out=guard_.rtv.Get();c->OMSetRenderTargets(1,&out,nullptr);c->OMSetBlendState(guard_.blend.Get(),nullptr,0xffffffff);c->OMSetDepthStencilState(guard_.depth.Get(),0);
        c->RSSetState(guard_.raster.Get());const D3D11_VIEWPORT vp{0,0,float(w),float(h),0,1};c->RSSetViewports(1,&vp);
        c->VSSetShader(guard_.vs.Get(),nullptr,0);c->PSSetShader(guard_.ps.Get(),nullptr,0);c->PSSetShaderResources(0,1,&mask);
        c->IASetInputLayout(nullptr);c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);c->Draw(3,0);
        // restore
        ID3D11ShaderResourceView* none{};c->PSSetShaderResources(0,1,&none);
        c->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,rtvs,dsv);c->OMSetBlendState(blend,factor,sample);c->OMSetDepthStencilState(ds,ref);c->RSSetState(rs);if(nvp) c->RSSetViewports(nvp,vps);
        c->VSSetShader(vs,nullptr,0);c->PSSetShader(ps,nullptr,0);c->PSSetShaderResources(0,1,&t0);c->IASetInputLayout(il);c->IASetPrimitiveTopology(topo);
        for(auto* x:rtvs) if(x) x->Release();
        for(IUnknown* x:{static_cast<IUnknown*>(dsv),static_cast<IUnknown*>(blend),static_cast<IUnknown*>(ds),static_cast<IUnknown*>(rs),static_cast<IUnknown*>(vs),static_cast<IUnknown*>(ps),static_cast<IUnknown*>(t0),static_cast<IUnknown*>(il)}) if(x) x->Release();
        guard_draws_.fetch_add(1,std::memory_order_relaxed);return true;
    }
    static void begin_epoch() noexcept {epoch_.fetch_add(1,std::memory_order_relaxed);for(auto& r:ring_) {r.run.store(0,std::memory_order_relaxed);r.last.store(~0u,std::memory_order_relaxed);for(auto& t:r.tag) t.store(~0u,std::memory_order_relaxed);}}
    // FsrTaa's copy: draws of the alternate view seen since the last call (0: no one-view render, the mask is not live), and the rig target
    // of this scene depth (empty: none yet / another depth).
    static std::uint64_t take_view_draws() noexcept {return view_draws_.exchange(0,std::memory_order_relaxed);}
    // v1288: `keys` = the UAV replay's mask keys (the copy shader's u2; its srv/rtv are then null: nothing to bind at t1, nothing to clear)
    static bool target(ID3D11Resource* depth,Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& srv,Microsoft::WRL::ComPtr<ID3D11RenderTargetView>& rtv,
                       Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView>* keys=nullptr,Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView>* glass=nullptr) {   // glass: the glass layer's keys (u3)
        std::lock_guard<std::mutex> lock(mutex_);
        if(!depth || target_.depth!=depth || !(target_.srv || (target_.mask_uav && keys))) {if(depth && target_.depth && target_.depth!=depth) take_miss_.fetch_add(1,std::memory_order_relaxed);return false;}
        since_take_.store(0,std::memory_order_relaxed);   // v1327: the keys replayed so far are taken
        srv=target_.srv;rtv=target_.rtv;if(keys) *keys=target_.mask_uav;if(glass) *glass=target_.glass_uav;return true;
    }
    static void reset() noexcept {std::lock_guard<std::mutex> lock(mutex_);
        for(auto& r:ring_) {r.ready.store(false);r.clear();r.device=nullptr;r.bytes=0;}
        target_={};scene_depth_.store(nullptr,std::memory_order_relaxed);ps_.Reset();ps_own_.Reset();ps_held_.Reset();equal_.Reset();blend_.Reset();device_=nullptr;made_=make_failed_=false;uav_={};uav_state_=0;}
    static std::string json() {
        std::ostringstream o;
        // v1168: t0..t3 per digit: 0 none, 1 this model's wrapper 0, 2 its wrapper 1, 3 another rig model's, 4 a non-rig resource
        const auto digits=[](const std::array<std::atomic<std::uint64_t>,625>& h) {std::string s;
            for(unsigned p=0;p<625;++p) if(const auto n=h[p].load()) s+=(s.empty()?"":" ")+std::to_string(p/125)+std::to_string(p/25%5)+std::to_string(p/5%5)+std::to_string(p%5)+':'+std::to_string(n);
            return s;};
        const std::string patterns=digits(unpaired_patterns_);
        o<<"{\"enabled\":"<<(enabled.load()?"true":"false")<<",\"rig_motion\":{\"own\":"<<own_pairs_.load()<<",\"zero\":"<<zero_pairs_.load()
         <<",\"unpaired\":"<<unpaired_.load()<<",\"unpaired_t0t1t2t3\":\""<<patterns<<"\",\"unpaired_pass\":"<<unpaired_pass_.load()<<",\"unpaired_targets\":"<<unpaired_targets_.load()
         <<",\"depth_only\":"<<depth_only_.load()<<",\"depth_only_t0t1t2t3\":\""<<digits(depth_only_patterns_)<<"\",\"depth_only_pass\":"<<depth_only_pass_.load()<<",\"epoch\":"<<epoch_.load()
         <<",\"foreign_t0\":{\"draws\":"<<foreign_t0_.load()<<",\"bytes\":"<<foreign_bytes_.load()<<",\"current_bytes\":"<<foreign_current_bytes_.load()
         <<",\"bind\":"<<foreign_bind_.load()<<",\"misc\":"<<foreign_misc_.load()<<",\"stride\":"<<foreign_stride_.load()<<",\"usage\":"<<foreign_usage_.load()
         <<",\"cpu\":"<<foreign_cpu_.load()<<",\"srv_format\":"<<foreign_format_.load()<<",\"srv_dimension\":"<<foreign_dimension_.load()<<",\"srv_elements\":"<<foreign_elements_.load()
         <<",\"distinct\":"<<foreign_distinct_.load()<<",\"draw_count\":"<<foreign_count_.load()<<",\"mod_ring\":"<<foreign_ours_.load()<<"}"
         <<",\"no_previous_slot\":"<<no_history_.load()<<",\"ring\":{\"rotations\":"<<rotations_.load()<<",\"restarts\":"<<ring_restarts_.load()
         <<",\"uploads\":"<<uploads_.load()<<",\"no_upload_yet\":"<<no_upload_.load()<<",\"layout_refused\":"<<layout_refused_.load()
         <<",\"fingerprint\":["<<fp_[0].load()<<','<<fp_[1].load()<<','<<fp_[2].load()<<','<<fp_[3].load()<<','<<static_cast<long long>(fp_first_diff_.load())<<']'
         <<",\"repeats\":"<<ring_repeats_.load()<<",\"late\":"<<ring_late_.load()<<",\"young\":"<<ring_young_.load()<<",\"run\":["<<ring_[0].run.load()<<','<<ring_[1].run.load()<<','<<ring_[2].run.load()<<"]}},\"buffers\":"<<published_buffers_.load()<<",\"rig_draws_last_present\":"<<rig_draws_last_.load()
         <<",\"held_draws\":"<<held_draws_.load()<<",\"body_items\":"<<body_items_.load()<<",\"held_sided\":"<<held_sided_.load()<<",\"held_marks\":["<<held_marks_[0].load()<<','<<held_marks_[1].load()<<','<<held_marks_[2].load()<<','<<held_marks_[3].load()<<','<<held_marks_[4].load()<<','<<held_marks_[5].load()<<']'<<",\"target\":{\"on\":"<<(target_on.load()?"true":"false")<<",\"draws\":"<<target_draws_.load()
         <<",\"misses\":"<<target_misses_.load()<<",\"slice_misses\":["<<target_slice_misses_[0].load()<<','<<target_slice_misses_[1].load()<<"],\"zero_draw_renders\":{\"lent\":"<<target_lent_.load()<<",\"empty\":"<<target_empty_.load()<<'}'<<",\"valid_renders\":"<<target_valid_.load()<<",\"invalid_renders\":"<<target_invalid_.load()<<",\"no_retarget\":["<<no_retarget_[0].load()<<','<<no_retarget_[1].load()<<"],\"invalid_by_no_retarget\":"<<invalid_no_retarget_.load()<<",\"no_retarget_draws\":"<<no_retarget_json()<<",\"instanced_not_rig\":"<<not_rig_.load()<<",\"draws_last_render\":"<<target_draws_last_.load()<<'}'<<",\"rig_draws\":"<<rig_draws_.load()<<",\"replays_last_present\":"<<replays_last_.load()<<",\"replays\":"<<replays_.load()
         <<",\"skipped\":{\"no_depth_view\":"<<no_dsv_.load()<<",\"msaa\":"<<msaa_.load()<<"},\"failures\":"<<failures_.load();
        o<<",\"paired\":{\"on\":"<<(paired.load()?"true":"false")<<",\"eye_replays\":["<<eye_replays_total_[0].load()<<','<<eye_replays_total_[1].load()<<"],\"body_published\":"<<(body_published()?"true":"false")<<'}'; // v1555
        o<<",\"recreated\":"<<recreated_.load()<<",\"lost\":["<<lost_events_.load()<<","<<lost_replays_.load()<<"],\"take_miss\":"<<take_miss_.load()<<",\"other_depth\":"<<other_depth_.load();   // v1327
        // v1286: the replay path (uav: engine targets kept, UAV writes; legacy: the v1285 target switches, knob or device), the draws each way
        // took, the per-draw fallbacks by reason, and the per-render slice conversions (one per take; failures = out had no UAV / no shader)
        o<<",\"replay_path\":\""<<(legacy_replay.load() || (uav_state_.load()>1)?"legacy":"uav")<<"\",\"uav_replays\":"<<uav_replays_.load()<<",\"replay_fallbacks\":{\"no_slot\":"<<fallbacks_[0].load()
         <<",\"engine_uavs\":"<<fallbacks_[1].load()<<",\"feature_level\":"<<fallbacks_[2].load()<<",\"create_failed\":"<<fallbacks_[3].load()<<"},\"conversions\":"<<conversions_.load()<<",\"convert_failures\":"<<convert_failures_.load();
        // v1210: nested draw hooks (inert inner scopes), slot metadata counts, the draw-time probe: tally [wild][pal_eq][cb_eq] and notes
        // v1211: slot_captures = slots written at the draw (capture_drawn), capture_refused = size/device mismatch; pal = slot == the t1 the eye's
        // previous render drew (prev_unknown: that render had no probe, counted as pal!)
        o<<",\"nested_scopes\":"<<nested_scopes_.load()<<",\"slot_races\":"<<races_.load()<<",\"slot_no_commit\":"<<no_commit_.load()
         <<",\"slot_captures\":"<<rotations_.load()<<",\"capture_refused\":"<<capture_refused_.load()<<",\"pair_rows_mismatch\":"<<pair_rows_mismatch_.load()<<",\"skin_switch\":"<<skin_switch_.load() // v1212, v1213
         <<",\"dumps\":["<<dumps_wild_<<','<<dumps_clean_<<']'
         <<",\"draw_probe\":{\"on\":"<<(probe_on.load()?"true":"false")<<",\"fields\":\"still: pal!cb!,pal!cb,pal cb!,pal cb; wild: same\",\"tally\":[";
        for(unsigned i=0;i<probe_tally_.size();++i) o<<(i?",":"")<<probe_tally_[i].load();
        o<<"],\"prev_unknown\":"<<probe_prev_unknown_.load()<<",\"dropped\":"<<probe_dropped_.load()<<",\"notes\":[";
        {std::lock_guard<std::mutex> lock(mutex_);for(unsigned i=0;i<probe_notes_n_;++i) o<<(i?",":"")<<probe_notes_[i];}
        o<<"]}}";
        return o.str();
    }
    // Around one game draw (job threads). Inert unless enabled and the thread's pass renders the alternate view. after() right after the
    // engine's draw, with every engine binding of that draw still in place.
    class Scope {
    public:
        // v1210: a draw hook entered from inside another draw hook on this thread (rig_draws - replays == foreign_t0 == mod_ring in v1209:
        // one d3d11 draw entry point calls another hooked one, and our own replays re-enter the hooks) is the SAME draw: the outer Scope owns
        // it, the inner one is inert and leaves every thread-local of the outer alone (it used to reset them, see the outer's bound slot at
        // t0 as "foreign", and re-run ObjectMotion on our replays). ObjectMotion::DrawScope asks nested_draw().
        Scope(ID3D11DeviceContext* c,std::uintptr_t pass_view,int pass=-1) noexcept {
            nested_=tl_scope_depth_++>0;
            if(nested_) {nested_scopes_.fetch_add(1,std::memory_order_relaxed);return;}
            tl_probe_display_=~0ull;
            tl_rig_=false;tl_own_=false;tl_held_=false;tl_held_body_=false;tl_side_=-1;tl_no_target_=false;clear_swap();tl_depth_=false;tl_target_[0]=tl_target_[1]=false;tl_pass_=pass;tl_unmapped_c_=nullptr;tl_scoped_=false;
            tl_eye_=-1;tl_body_=false;tl_glass_=tl_glass_held_=tl_glass_rows_=false;
            if(!c || !enabled.load(std::memory_order_relaxed)) return;
            const std::uintptr_t one_view=view.load(std::memory_order_relaxed);
            if(!one_view) {   // v1555: a paired frame; with the paired mask, the eye whose view this pass renders
                if(!paired.load(std::memory_order_relaxed)) return;
                for(unsigned e=0;e<2;++e) if(pass_view && paired_view[e].load(std::memory_order_relaxed)==pass_view) tl_eye_=static_cast<int>(e);
            }
            tl_scoped_=true;
            // v1295: a draw of another (or no) mapped pass during a one-view frame: nothing is queried here (no cost per draw); only a draw
            // ObjectMotion marks held is tested for a scene-depth write (mark_held) and then replayed like one of the one-view's passes
            if(one_view?pass_view!=one_view:tl_eye_<0) {tl_unmapped_c_=c;c_=c;return;}
            view_draws_.fetch_add(1,std::memory_order_relaxed);
            ID3D11DepthStencilState* bound{};UINT ref{};c->OMGetDepthStencilState(&bound,&ref);
            const int writes=writes_depth(bound);
            if(bound) bound->Release(); // the cache keeps its own reference
            if(writes<=0) {   // 2026-12-03: a translucent draw of the paired mask's eye view: a glass candidate (glass_mode)
                if(writes==0 && tl_eye_>=0 && (pass==33 || pass==38) && glass_mode.load(std::memory_order_relaxed)>0 && on_scene_depth(c)) {
                    tl_glass_=true;c_=c;glass_seen_[pass==33?0:1].fetch_add(1,std::memory_order_relaxed);}
                return;
            }
            if(!on_scene_depth(c)) {other_depth_.fetch_add(1,std::memory_order_relaxed);return;}   // v1327: another depth (never the target's)
            tl_rig_=is_rig(c);tl_depth_=true;c_=c; // v1183: every depth-writing one-view draw may be replayed (rig, or held when ObjectMotion marks it)
            if(tl_rig_) {rig_draws_.fetch_add(1,std::memory_order_relaxed);rig_draws_frame_.fetch_add(1,std::memory_order_relaxed);}
        }
        void after(const DrawArgs& args,DrawFn draw,TargetsFn targets,TargetsUavFn targets_uav=nullptr) noexcept { // v1286: + the UAV form
            if(nested_) return;
            if(tl_probe_display_!=~0ull && c_) {probe_capture(c_);tl_probe_display_=~0ull;} // v1210: what this draw read, in GPU order
            if(tl_foreign_t0_) foreign_count_.store(args.count,std::memory_order_relaxed); // v1169 diagnostic: the draw's index/vertex count
            restore_t0(); // v1166: the engine's previous palette again before the replay (it sees the engine's bindings)
            if(c_ && draw && targets && (tl_rig_ || tl_held_)) {
                const auto before=replays_.load(std::memory_order_relaxed);replay(c_,args,draw,targets,targets_uav);
                if(tl_eye_>=0 && replays_.load(std::memory_order_relaxed)!=before) {eye_replays_[tl_eye_].fetch_add(1,std::memory_order_relaxed);eye_replays_total_[tl_eye_].fetch_add(1,std::memory_order_relaxed);} // v1555
            } else if(c_ && draw && tl_glass_ && (tl_glass_held_ || (tl_glass_rows_ && glass_mode.load(std::memory_order_relaxed)==2 && !glass_lens.load(std::memory_order_relaxed)))) {
                if(glass_is_pane(args.count,tl_glass_held_,glass_pane_max.load(std::memory_order_relaxed))) glass_panes_.fetch_add(1,std::memory_order_relaxed);   // a pane: the depth behind it
                else replay_glass(c_,args,draw,targets_uav);
            }
            c_=nullptr;
        }
        ~Scope() {--tl_scope_depth_;if(nested_) return;tl_glass_=tl_glass_held_=tl_glass_rows_=false;tl_eye_=-1;tl_body_=false;restore_t0();tl_held_view_.Reset();tl_rig_=false;tl_held_=false;tl_held_body_=false;tl_side_=-1;tl_no_target_=false;clear_swap();tl_depth_=false;tl_target_[0]=tl_target_[1]=false;tl_prepass_=false;tl_unmapped_c_=nullptr;tl_scoped_=false;if(tl_current_) {tl_current_->Release();tl_current_=nullptr;}}
        void restore_t0() noexcept {
            if(!tl_saved_set_ || !c_) return;
            c_->VSSetShaderResources(tl_saved_slot_,1,&tl_saved_t0_);if(tl_saved_t0_) tl_saved_t0_->Release();
            tl_saved_t0_=nullptr;tl_saved_set_=false;
        }
        Scope(const Scope&)=delete;Scope& operator=(const Scope&)=delete;
    private:
        ID3D11DeviceContext* c_{};bool nested_{};
    };
    static bool nested_draw() noexcept {return tl_scope_depth_>1;} // inside a draw hook entered from another draw hook (v1210)
private:
    struct Target {ID3D11Resource* depth{};Microsoft::WRL::ComPtr<ID3D11Resource> hold;Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;UINT w{},h{};
        Microsoft::WRL::ComPtr<ID3D11Texture2D> trg;std::array<Microsoft::WRL::ComPtr<ID3D11RenderTargetView>,2> trg_rtv;std::array<Microsoft::WRL::ComPtr<ID3D11DepthStencilView>,2> trg_dsv; // v1190; v1199 two slices
        // v1286 UAV replay (instead of trg/trg_rtv/trg_dsv): the mask's UAV, the slices' keys (R32_UINT, 2 slices) and their UAV, and the UAVs
        // made on take_target's outputs (one per eye; a cached view holds its texture, so the address key cannot be reused meanwhile)
        Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> mask_uav,key_uav,glass_uav;Microsoft::WRL::ComPtr<ID3D11Texture2D> keys;   // glass_uav: the glass layer's keys (R32_UINT)
        std::array<std::pair<ID3D11Resource*,Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView>>,2> outs{};unsigned next_out{};};
    // v1286: per device, the UAV replay's shaders and states: mask PS by class (0 rig, 1 own, 2 held), slice PS [held][slice], the conversion
    struct UavKit {std::array<Microsoft::WRL::ComPtr<ID3D11PixelShader>,6> mask;std::array<Microsoft::WRL::ComPtr<ID3D11PixelShader>,2> glass_key;std::array<std::array<Microsoft::WRL::ComPtr<ID3D11PixelShader>,2>,2> slice;
        Microsoft::WRL::ComPtr<ID3D11ComputeShader> convert;Microsoft::WRL::ComPtr<ID3D11Buffer> cb;Microsoft::WRL::ComPtr<ID3D11DepthStencilState> off,glass;Microsoft::WRL::ComPtr<ID3D11BlendState> none;};
    inline static UavKit uav_{};inline static std::atomic<int> uav_state_{}; // 0 not tried for this device, 1 ready, 2 feature level/formats, 3 create failed
    static constexpr UINT uav_slot=6; // u6 keys, u7 mask: room for up to 6 engine RTVs
    inline static std::atomic<std::uint64_t> uav_replays_{},conversions_{},convert_failures_{};inline static std::array<std::atomic<std::uint64_t>,4> fallbacks_{}; // no slot, engine UAVs, feature level, create failed
    inline static thread_local bool tl_target_[2]{};
    inline static std::atomic<std::uint64_t> target_draws_{},target_draws_frame_{},target_draws_last_{},target_misses_{},target_valid_{},target_invalid_{},target_lent_{},target_empty_{};
    inline static std::array<std::atomic<std::uint64_t>,2> target_misses_frame_{},target_slice_misses_{};
    // v1295 (sim v1291: valid_renders 2019 / invalid 4960; replays - target draws = 9099 = RigMask rig draws 72014 - ObjectMotion's 62915 ~ foreign_t0
    // 9095): rig/held draws the mask replayed with no retarget at all ([0] rig, [1] held: ObjectMotion left the draw before target_dual), and the
    // renders whose target such a draw invalidated (the warp then runs without the target on that render)
    inline static std::array<std::atomic<std::uint64_t>,2> no_retarget_{};inline static std::atomic<std::uint64_t> no_retarget_frame_{},invalid_no_retarget_{};
    inline static Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_target_rig_,ps_target_held_;inline static Microsoft::WRL::ComPtr<ID3D11DepthStencilState> nearest_;
    struct Entry {std::atomic<ID3D11DepthStencilState*> key{};std::atomic<bool> used{};bool writes{};};
    static constexpr unsigned slots=1024;
    static std::array<Entry,slots> table_;inline static std::atomic<int> default_writes_{1}; // a null state is the default: depth written
    inline static std::mutex mutex_;static Target target_;
    inline static std::atomic<ID3D11Resource*> scene_depth_{};   // v1327: FsrTaa's selected scene depth (identity only; FsrTaa holds it); null: not chosen yet
    // v1327: the draw bound to `c` writes the scene depth FsrTaa takes (true before FsrTaa has chosen one: the v1326 behaviour)
    static bool on_scene_depth(ID3D11DeviceContext* c) noexcept {
        ID3D11Resource* const scene=scene_depth_.load(std::memory_order_relaxed);
        if(!scene) return true;
        ID3D11DepthStencilView* dsv{};c->OMGetRenderTargets(0,nullptr,&dsv);
        ID3D11Resource* depth{};if(dsv) {dsv->GetResource(&depth);dsv->Release();}
        if(depth) depth->Release();
        return depth==scene;
    }
    inline static Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_,ps_own_,ps_held_;inline static Microsoft::WRL::ComPtr<ID3D11DepthStencilState> equal_;
    inline static Microsoft::WRL::ComPtr<ID3D11BlendState> blend_;inline static bool made_{},make_failed_{};inline static ID3D11Device* device_{}; // identity: whose objects these are
    inline static std::array<std::atomic<std::uintptr_t>,buffer_slots> buffers_{};inline static std::atomic<unsigned> published_buffers_{};
    inline static std::atomic<std::uint64_t> rig_draws_{},rig_draws_frame_{},rig_draws_last_{},replays_{},replays_frame_{},replays_last_{},view_draws_{},
        no_dsv_{},msaa_{},failures_{};
    inline static thread_local bool tl_rig_{};
    // v1555 (paired mask): the eye of this draw's view (-1 none / not paired), the rig hit is the avatar body's buffers only; per-eye replays
    inline static thread_local int tl_eye_{-1};inline static thread_local bool tl_body_{};
    inline static std::array<std::atomic<std::uint64_t>,2> eye_replays_{},eye_replays_last_{},eye_replays_total_{};
    inline static thread_local bool tl_no_target_{};inline static std::atomic<std::uint64_t> instanced_held_{};   // v1307
    inline static thread_local ID3D11ShaderResourceView* tl_slice_view_[2]{};   // v1315
    inline static std::atomic<std::uint64_t> not_rig_{};   // v1317
    inline static thread_local ID3D11ShaderResourceView* tl_swap_view_{};inline static thread_local UINT tl_swap_slot_{};inline static std::atomic<std::uint64_t> instance_swaps_{},instanced_targeted_{};   // v1310
    // v1166: this draw's rig model (0, 1 arms, 2 body), its current palette view (t1, held), whether t0/t1 are that model's previous/current
    inline static thread_local unsigned tl_model_{};inline static thread_local ID3D11ShaderResourceView* tl_current_{};inline static thread_local bool tl_prepass_{};
    inline static thread_local ID3D11ShaderResourceView* tl_saved_t0_{};inline static thread_local bool tl_saved_set_{};
    // v1179: per rig model, the ring the GPU skin copy rotates (P bound at draws; A, B the last two renders' palettes) and P's view
    // v1206: rig_ring_slots palettes per model, slot frame%rig_ring_slots written once by that render's skin copy and tagged with its frame
    struct Ring {std::vector<std::uint8_t> upload;std::array<bool,rig_ring_slots> from_upload{}; // v1208: the last uploaded CPU palette
        std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>,rig_ring_slots> slot;std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>,rig_ring_slots> view;
        std::array<std::atomic<std::uint32_t>,rig_ring_slots> tag{};std::array<std::uint64_t,rig_ring_slots> rows{};std::array<bool,rig_ring_slots> vr{};std::array<std::uint8_t,rig_ring_slots> src{};UINT bytes{}; // v1212 rows: the capturing draw's current-rows hash (under mutex_)
        std::atomic<bool> ready{};std::atomic<std::uint32_t> last{~0u};std::atomic<unsigned> run{};ID3D11Device* device{};
        void clear() noexcept {for(unsigned i=0;i<rig_ring_slots;++i) {view[i].Reset();slot[i].Reset();tag[i].store(~0u,std::memory_order_relaxed);from_upload[i]=false;}upload.clear();run.store(0);last.store(~0u);}};
    // v1210 draw-time probe (diagnostics): for the first own rig draw of each model in a render, right after the engine's draw and on its
    // context (GPU order), copies of what that draw read: t0 (our ring slot), t1 (the engine's current palette), b2 (our pool rows). Read
    // back on the immediate context once the render's mask census is in (its command lists have executed) and compared with what the CPU
    // meant to give it: v1211 the t1 its eye's previous render read (that render's probe) and the pool bytes ObjectMotion wrote (probe_arm).
    struct Probe {std::uint64_t display{~0ull};unsigned model{},state{},polls{};std::uint32_t tag{};bool deferred{};
        Microsoft::WRL::ComPtr<ID3D11Buffer> pal,cur,cb;std::vector<std::uint8_t> want_cb,got_cur;  // v1211: got_cur = the t1 this draw read (bytes)
        std::uint32_t frame{},eye{};std::uint64_t layout{};std::vector<std::uint8_t> got_pal,got_cb;std::uint32_t mask[3]{};}; // v1212: for the dumps
    // v1212 forensics: the image skin per engine frame (skin_copied, under mutex_): calls / uploads / commits per model, the outcome codes seen
    // (bit = why), and the full-body rig-turn count at the frame's first upload
    struct SkinFrame {std::uint32_t frame{~0u};std::uint8_t calls[3]{},uploads[3]{},commits[3]{},why[3]{};std::uint64_t turns{};};
    static std::array<SkinFrame,64> skin_log_;
    inline static unsigned dumps_wild_{},dumps_clean_{};inline static std::uint64_t dump_clean_display_{~0ull},probes_seen_{};
    inline static std::atomic<std::uint64_t> pair_rows_mismatch_{},skin_switch_{};inline static std::array<std::atomic<bool>,3> skin_vr_{},skin_held_{}; // v1213, v1214
    // v1214: per render, what its own rig pairs were made of (OR over its draws): 1 the previous render drew an engine pose (no VR pose), 2 it drew
    // the held image, 4 this render draws the held image. A wild census of that render is filed by it (guard_cause: engine pose / held / motion).
    struct PairSrc {std::atomic<std::uint64_t> display{~0ull};std::atomic<unsigned> bits{};};static std::array<PairSrc,128> pair_src_;
    inline static thread_local unsigned tl_pair_src_{};
public:
    inline static std::array<std::atomic<std::uint64_t>,3> guard_cause_{}; // v1214: wild renders [after an engine-pose render, held image involved, neither = true motion]
    static void note_pair(std::uint64_t display) noexcept { // ObjectMotion, after an own pair (previous_palette true)
        if(display==~0ull) return;PairSrc& p=pair_src_[display%pair_src_.size()];
        if(auto d=p.display.load(std::memory_order_acquire);d!=display && p.display.compare_exchange_strong(d,display)) p.bits.store(0,std::memory_order_relaxed);
        p.bits.fetch_or(tl_pair_src_,std::memory_order_relaxed);
    }
private:
    static std::string skin_json(std::uint32_t from,std::uint32_t to) { // under mutex_
        std::ostringstream o;o<<'[';bool first=true;
        for(std::uint32_t f=from;f<=to && f-from<16;++f) {const SkinFrame& s=skin_log_[f%skin_log_.size()];if(s.frame!=f) continue;
            o<<(first?"":",")<<"{\"frame\":"<<f<<",\"turns\":"<<s.turns;first=false;
            static constexpr const char* names[4]{"calls","uploads","commits","why_bits"};const std::uint8_t* const v[4]{s.calls,s.uploads,s.commits,s.why};
            for(unsigned k=0;k<4;++k) {o<<",\""<<names[k]<<"\":[";for(unsigned m=0;m<3;++m) o<<(m?",":"")<<unsigned(v[k][m]);o<<']';}
            o<<'}';}
        o<<']';return o.str();
    }
    // v1212: one binary file per (render, model): the render's probe record and the same model's records of display-1 and display-2 (when kept).
    // Record: u64 display, u32 frame, u32 tag (the slot's render), u32 model, u32 eye, u64 layout, u32 mask[3], u32 pal/cur/cb byte counts, then
    // the slot palette (t0), the current palette (t1) and the b2 bytes, all as the draw read them. Read by tools/rig_wild_dump.py.
    static void dump(const Probe& p,const char* kind) noexcept { // under mutex_
        if(dump_dir.empty()) return;
        try {
            std::ofstream f(dump_dir+L"\\rig-dump-"+std::wstring(kind,kind+std::strlen(kind))+L"-"+std::to_wstring(p.display)+L"-m"+std::to_wstring(p.model)+L".bin",std::ios::binary);
            if(!f) return;
            std::array<const Probe*,3> recs{&p,nullptr,nullptr};
            for(const auto& q:probes_) for(unsigned d=1;d<3;++d) if(q.state==2 && q.model==p.model && q.display+d==p.display && !q.got_pal.empty()) recs[d]=&q;
            const std::uint32_t n=static_cast<std::uint32_t>((recs[1]?1:0)+(recs[2]?1:0)+1);f.write("D2RIGD1",8);f.write(reinterpret_cast<const char*>(&n),4);
            for(const Probe* r:recs) if(r) {
                const std::uint32_t h[]={r->frame,r->tag,r->model,r->eye};const std::uint32_t b[]={static_cast<std::uint32_t>(r->got_pal.size()),static_cast<std::uint32_t>(r->got_cur.size()),static_cast<std::uint32_t>(r->got_cb.size())};
                f.write(reinterpret_cast<const char*>(&r->display),8);f.write(reinterpret_cast<const char*>(h),sizeof h);f.write(reinterpret_cast<const char*>(&r->layout),8);
                f.write(reinterpret_cast<const char*>(r->mask),12);f.write(reinterpret_cast<const char*>(b),sizeof b);
                f.write(reinterpret_cast<const char*>(r->got_pal.data()),b[0]);f.write(reinterpret_cast<const char*>(r->got_cur.data()),b[1]);f.write(reinterpret_cast<const char*>(r->got_cb.data()),b[2]);
            }
        } catch(...) {}
    }
public:
    inline static std::wstring dump_dir; // v1212: dxgi_probe (Present thread) sets it when the probe is on; dumps are written on that thread
    inline static std::atomic<std::uint64_t> rig_turns_now{}; // v1212: dxgi_probe, each Present: full_body.rig_turns()
private:
    static std::array<Probe,32> probes_;inline static unsigned probe_next_{};
    inline static std::array<std::atomic<std::uint64_t>,8> probe_tally_{}; // [wild*4 + pal_eq*2 + cb_eq]
    inline static std::array<std::string,120> probe_notes_{};inline static unsigned probe_notes_n_{}; // v1213: every wild display of a run (was 12)
    inline static std::atomic<std::uint64_t> races_{},no_commit_{},nested_scopes_{},probe_dropped_{},capture_refused_{},probe_prev_unknown_{};
    inline static thread_local unsigned tl_scope_depth_{};inline static thread_local std::uint64_t tl_probe_display_{~0ull};inline static thread_local std::vector<std::uint8_t> tl_probe_cb_;
    static bool make_staging(ID3D11Device* device,ID3D11Resource* src,Microsoft::WRL::ComPtr<ID3D11Buffer>& out) noexcept {
        Microsoft::WRL::ComPtr<ID3D11Buffer> b;if(!device || !src || FAILED(src->QueryInterface(IID_PPV_ARGS(&b)))) return false;
        D3D11_BUFFER_DESC d{};b->GetDesc(&d);
        if(out) {D3D11_BUFFER_DESC h{};out->GetDesc(&h);if(h.ByteWidth==d.ByteWidth && h.MiscFlags==(d.MiscFlags&D3D11_RESOURCE_MISC_BUFFER_STRUCTURED)) return true;out.Reset();}
        d.Usage=D3D11_USAGE_STAGING;d.BindFlags=0;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;d.MiscFlags&=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;if(!d.MiscFlags) d.StructureByteStride=0;
        return SUCCEEDED(device->CreateBuffer(&d,nullptr,&out));
    }
    static void probe_capture(ID3D11DeviceContext* c) noexcept { // Scope::after, right after the engine's draw (t0 still our slot, b2 our pool)
        const unsigned model=tl_model_,k=tl_bound_slot_;if(model>=ring_.size() || k>=rig_ring_slots || !tl_current_) return;
        Microsoft::WRL::ComPtr<ID3D11Buffer> cb;c->VSGetConstantBuffers(2,1,&cb);Microsoft::WRL::ComPtr<ID3D11Resource> cur;tl_current_->GetResource(&cur);
        Microsoft::WRL::ComPtr<ID3D11Device> device;c->GetDevice(&device);
        if(!cb || !cur || !device) return;
        try {
            std::lock_guard<std::mutex> lock(mutex_);
            Ring& r=ring_[model];
            if(!r.ready.load(std::memory_order_relaxed) || r.tag[k].load(std::memory_order_relaxed)!=tl_bound_tag_ || !r.slot[k] || device.Get()!=r.device) return;
            for(const auto& p:probes_) if(p.state && p.display==tl_probe_display_ && p.model==model) return; // one per render and model
            Probe* p=nullptr;for(unsigned i=0;i<probes_.size() && !p;++i) {Probe& q=probes_[(probe_next_+i)%probes_.size()];if(q.state!=1) p=&q;}
            if(!p) {probe_dropped_.fetch_add(1,std::memory_order_relaxed);return;}
            ++probe_next_;p->state=0;
            if(!make_staging(device.Get(),r.slot[k].Get(),p->pal) || !make_staging(device.Get(),cur.Get(),p->cur) || !make_staging(device.Get(),cb.Get(),p->cb)) return;
            c->CopyResource(p->pal.Get(),r.slot[k].Get());c->CopyResource(p->cur.Get(),cur.Get());c->CopyResource(p->cb.Get(),cb.Get());
            p->got_cur.clear();p->got_pal.clear();p->got_cb.clear();p->want_cb=tl_probe_cb_;p->display=tl_probe_display_;p->model=model;p->tag=tl_bound_tag_;p->polls=0;
            p->frame=tl_probe_frame_;p->eye=tl_probe_eye_;p->layout=tl_probe_layout_;
            p->deferred=c->GetType()==D3D11_DEVICE_CONTEXT_DEFERRED;p->state=1;
        } catch(...) {}
    }
    // v1211: over the model's real joints only (arms 69, body 20; the packed tail is padding): max |translation| difference (m) where both
    // are finite, and the count of non-finite floats in `a`
    static unsigned probe_joints(unsigned model) noexcept {return model<2?69u:20u;}
    static double palette_gap(const float* a,const float* b,std::size_t bytes,unsigned joints) noexcept {
        double gap=0;for(std::size_t j=0;j<joints && (j+1)*48<=bytes;++j) for(unsigned t:{3u,7u,11u}) {const double d=std::abs(double(a[j*12+t])-double(b[j*12+t]));if(d==d && d<1e30) gap=std::max(gap,d);}
        return gap;
    }
    static unsigned non_finite(const float* a,std::size_t bytes,unsigned joints) noexcept {
        unsigned n=0;for(std::size_t i=0;i<joints*12u && (i+1)*4<=bytes;++i) n+=!std::isfinite(a[i]);return n;
    }
    static void poll_probes(ID3D11DeviceContext* immediate) noexcept { // under mutex_
        // oldest first: a render's slot is compared with the t1 its eye's previous render (display - 2) read
        std::array<Probe*,32> order{};unsigned n=0;for(auto& p:probes_) if(p.state==1) order[n++]=&p;
        std::sort(order.begin(),order.begin()+n,[](const Probe* x,const Probe* y) {return x->display<y->display;});
        for(unsigned i=0;i<n;++i) {Probe& p=*order[i];
            std::uint32_t m[3]{};
            if(!mask_counts(p.display,m)) {if(++p.polls>2000) p.state=0;continue;} // the render's census (its lists have executed) not in yet
            const Probe* q=nullptr;bool wait=false;
            for(const auto& x:probes_) if(x.display+2==p.display && x.model==p.model) {if(x.state==1) wait=true;else if(x.state==2 && !x.got_cur.empty()) q=&x;}
            if(wait && ++p.polls<=2000) continue;
            D3D11_MAPPED_SUBRESOURCE a{},b{},cbm{};
            if(FAILED(immediate->Map(p.pal.Get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&a)) || !a.pData) continue;
            if(FAILED(immediate->Map(p.cur.Get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&b)) || !b.pData) {immediate->Unmap(p.pal.Get(),0);continue;}
            if(FAILED(immediate->Map(p.cb.Get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&cbm)) || !cbm.pData) {immediate->Unmap(p.cur.Get(),0);immediate->Unmap(p.pal.Get(),0);continue;}
            D3D11_BUFFER_DESC pd{},cd{};p.pal->GetDesc(&pd);p.cb->GetDesc(&cd);
            const std::size_t pal_bytes=pd.ByteWidth,cb_bytes=std::min<std::size_t>(cd.ByteWidth,p.want_cb.size());const unsigned joints=probe_joints(p.model);
            const auto* gp=static_cast<const float*>(a.pData);const auto* gc=static_cast<const float*>(b.pData);const auto* gb=static_cast<const float*>(cbm.pData);
            try {p.got_cur.assign(static_cast<const std::uint8_t*>(b.pData),static_cast<const std::uint8_t*>(b.pData)+pal_bytes);
                p.got_pal.assign(static_cast<const std::uint8_t*>(a.pData),static_cast<const std::uint8_t*>(a.pData)+pal_bytes); // v1212: kept for the dumps
                p.got_cb.assign(static_cast<const std::uint8_t*>(cbm.pData),static_cast<const std::uint8_t*>(cbm.pData)+cd.ByteWidth);} catch(...) {p.got_cur.clear();p.got_pal.clear();p.got_cb.clear();}
            for(unsigned j=0;j<3;++j) p.mask[j]=m[j];
            // pal_eq: the slot this draw read == the current palette its eye's previous render drew (by construction since v1211); unknown: false, counted
            const bool known=q && q->got_cur.size()==pal_bytes;if(!known) probe_prev_unknown_.fetch_add(1,std::memory_order_relaxed);
            const bool pal_eq=known && !std::memcmp(gp,q->got_cur.data(),std::min<std::size_t>(pal_bytes,joints*48u)),cb_eq=cb_bytes && !std::memcmp(gb,p.want_cb.data(),cb_bytes);
            const double slot_cur=palette_gap(gp,gc,pal_bytes,joints);const unsigned nf_slot=non_finite(gp,pal_bytes,joints),nf_cur=non_finite(gc,pal_bytes,joints);
            std::size_t cb_first=~std::size_t{0};for(std::size_t b4=0;b4+4<=cb_bytes && cb_first==~std::size_t{0};b4+=4) if(std::memcmp(gb+b4/4,p.want_cb.data()+b4,4)) cb_first=b4/4;
            const bool wild=m[2]>0;probe_tally_[(wild?4u:0u)+(pal_eq?2u:0u)+(cb_eq?1u:0u)].fetch_add(1,std::memory_order_relaxed);
            if((wild || ((!pal_eq || !cb_eq) && known && probe_notes_n_<4)) && probe_notes_n_<probe_notes_.size()) try { // wild renders first; at most 4 other mismatches
                float want_f=0;if(cb_first!=~std::size_t{0}) std::memcpy(&want_f,p.want_cb.data()+cb_first*4,4);
                std::ostringstream o;o<<"{\"display\":"<<p.display<<",\"model\":"<<p.model<<",\"tag\":"<<p.tag<<",\"wild\":"<<(wild?1:0)<<",\"prev_drawn_eq\":"<<(known?(pal_eq?1:0):-1)
                 <<",\"slot_vs_cur_m\":"<<slot_cur<<",\"slot_non_finite\":"<<nf_slot<<",\"cur_non_finite\":"<<nf_cur<<",\"cb_eq\":"<<(cb_eq?1:0)<<",\"cb_first_float\":"<<static_cast<long long>(cb_first==~std::size_t{0}?-1:static_cast<long long>(cb_first))
                 <<",\"cb_gpu\":"<<(cb_first==~std::size_t{0}?0.f:gb[cb_first])<<",\"cb_cpu\":"<<want_f<<",\"draw_deferred\":"<<(p.deferred?1:0)<<",\"mask\":["<<m[0]<<','<<m[1]<<','<<m[2]<<']'
                 <<",\"frame\":"<<p.frame<<",\"eye\":"<<p.eye<<",\"skin\":"<<skin_json(p.tag>2?p.tag-2:0,p.frame)<<'}'; // v1212: the image skin from two frames before the slot's render on
                probe_notes_[probe_notes_n_++]=o.str();
            } catch(...) {}
            // v1212 dumps (at most 12 wild + 3 clean files a run): every model of the first 4 wild renders; every model of one clean render
            // after 600 probes (pal and cb as intended), for the side-by-side
            ++probes_seen_;
            if(wild && dumps_wild_<12) {dump(p,"wild");++dumps_wild_;}
            else if(!wild && m[0] && pal_eq && cb_eq && dumps_clean_<3 && (dump_clean_display_==p.display || (dump_clean_display_==~0ull && probes_seen_>600))) {dump_clean_display_=p.display;dump(p,"clean");++dumps_clean_;}
            immediate->Unmap(p.cb.Get(),0);immediate->Unmap(p.cur.Get(),0);immediate->Unmap(p.pal.Get(),0);p.state=2;
        }
    }
public:
    inline static std::atomic<bool> probe_on{false}; // v1210: dxgi_probe, each Present: rig motion on and (v1216) build/rig-forensics
    // ObjectMotion, at an own rig draw: the b2 bytes it binds (its pool), for the draw-time probe of this render (display) and model
    // v1212: + the render's frame and eye and the draw's row layout (ObjectMotion layout byte), for the dumps
    static void probe_arm(std::uint64_t display,const void* cb,UINT bytes,std::uint32_t frame=0,unsigned eye=0,std::uint64_t layout=0) noexcept {
        if(!probe_on.load(std::memory_order_relaxed) || display==~0ull || !cb || !bytes) return;
        try {tl_probe_cb_.assign(static_cast<const std::uint8_t*>(cb),static_cast<const std::uint8_t*>(cb)+bytes);tl_probe_display_=display;tl_probe_frame_=frame;tl_probe_eye_=eye;tl_probe_layout_=layout;} catch(...) {}
    }
private:
    inline static thread_local std::uint32_t tl_probe_frame_{},tl_probe_eye_{};inline static thread_local std::uint64_t tl_probe_layout_{};
public:
private:
    struct Fingerprint {Microsoft::WRL::ComPtr<ID3D11Buffer> cur,oth;std::vector<std::uint8_t> cpu;bool pending{};};
    static std::array<Fingerprint,3> fingerprints_;inline static std::array<std::atomic<std::uint64_t>,4> fp_{};inline static std::atomic<std::uint64_t> fp_first_diff_{~0ull};
    inline static std::atomic<std::uint64_t> uploads_{},no_upload_{},layout_refused_{};
    struct MaskCensus {std::atomic<std::uint64_t> display{~0ull};std::array<std::atomic<std::uint32_t>,3> n{};};
    static std::array<MaskCensus,128> mask_census_;
    struct Guard {ID3D11Device* device{};Microsoft::WRL::ComPtr<ID3D11VertexShader> vs;Microsoft::WRL::ComPtr<ID3D11PixelShader> ps;Microsoft::WRL::ComPtr<ID3D11BlendState> blend;
        Microsoft::WRL::ComPtr<ID3D11DepthStencilState> depth;Microsoft::WRL::ComPtr<ID3D11RasterizerState> raster;Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;ID3D11Resource* rtv_of{};bool failed{};};
    static Guard guard_;
    static std::array<Ring,3> ring_;inline static thread_local bool tl_own_{};inline static thread_local Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> tl_held_view_;inline static thread_local bool tl_held_{},tl_depth_{};
    inline static std::atomic<std::uint64_t> held_draws_{};
    // v1295: the context of a draw outside the one-view's mapped passes (Scope), and the outcome of each held mark (mark_held)
    inline static thread_local ID3D11DeviceContext* tl_unmapped_c_{};inline static thread_local bool tl_scoped_{};inline static std::array<std::atomic<std::uint64_t>,6> held_marks_{};
    // v1295, mark_held for a draw outside the one-view's mapped passes: 1 it writes depth (its depth state) into the scene depth this mask is
    // made for (the replay's depth resource, target_.depth): replayed; 2 no depth write; 3 another depth target (a shadow map, another view's
    // depth, none yet: replaying it would remake the mask for that depth)
    static unsigned unmapped_writes_scene_depth(ID3D11DeviceContext* c) noexcept {
        ID3D11DepthStencilState* state{};UINT ref{};c->OMGetDepthStencilState(&state,&ref);
        const int writes=writes_depth(state);
        if(state) state->Release();
        if(writes<=0) return 2;
        ID3D11DepthStencilView* dsv{};c->OMGetRenderTargets(0,nullptr,&dsv);
        ID3D11Resource* depth{};if(dsv) {dsv->GetResource(&depth);dsv->Release();}
        bool same=false;
        if(depth) {ID3D11Resource* const scene=scene_depth_.load(std::memory_order_relaxed);if(scene) same=depth==scene;else {std::lock_guard<std::mutex> lock(mutex_);same=target_.depth==depth;}}   // v1327: the scene depth FsrTaa takes
        if(depth) depth->Release();
        return same?1:3;
    }
    inline static std::atomic<std::uint64_t> own_pairs_{},zero_pairs_{},no_history_{},unpaired_{},rotations_{},ring_restarts_{},ring_repeats_{},foreign_ours_{},ring_late_{},ring_young_{};
    // P's view (made like the draw's current palette view) when the model's ring holds this eye's previous render, else null
    // Held by the caller's thread until the draw's Scope ends (a reset may release the ring meanwhile). ~13 rig draws a render: the lock is cheap.
    static ID3D11ShaderResourceView* ring_view(ID3D11DeviceContext* c,unsigned model,std::uint32_t frame,std::uint64_t rows,std::uint32_t now=~0u) noexcept {
        if(model>=ring_.size()) return nullptr;
        Ring& r=ring_[model];
        if(!r.ready.load(std::memory_order_acquire)) return nullptr;
        // v1206: `frame` = the render whose palette the draw needs (this eye's previous render, from its receipt). Only the slot tagged with
        // exactly that frame: written by that render's skin copy and not reused for rig_ring_slots engine frames (no rotation can move it)
        const unsigned k=frame%rig_ring_slots;
        if(frame==~0u || r.tag[k].load(std::memory_order_acquire)!=frame) {ring_late_.fetch_add(1,std::memory_order_relaxed);return nullptr;}
        std::lock_guard<std::mutex> lock(mutex_);
        if(!r.ready.load(std::memory_order_relaxed) || r.tag[k].load(std::memory_order_relaxed)!=frame) return nullptr;
        if(rows && r.rows[k]!=rows) {pair_rows_mismatch_.fetch_add(1,std::memory_order_relaxed);return nullptr;} // v1212: not the slot draw's rows
        if(const unsigned n=now%rig_ring_slots;now!=~0u && r.tag[n].load(std::memory_order_relaxed)==now && r.vr[n]!=r.vr[k]) {skin_switch_.fetch_add(1,std::memory_order_relaxed);return nullptr;} // v1213
        ID3D11Device* device{};c->GetDevice(&device);if(device) device->Release();
        if(device!=r.device) return nullptr; // the ring is another device's
        if(!r.view[k] && r.slot[k]) {
            D3D11_SHADER_RESOURCE_VIEW_DESC vd{};tl_current_->GetDesc(&vd);
            if(FAILED(device->CreateShaderResourceView(r.slot[k].Get(),&vd,&r.view[k]))) failures_.fetch_add(1,std::memory_order_relaxed);
        }
        tl_pair_src_=r.src[k];if(const unsigned n=now%rig_ring_slots;now!=~0u && r.tag[n].load(std::memory_order_relaxed)==now) tl_pair_src_|=static_cast<unsigned>(r.src[n]&2u)<<1; // v1214
        tl_bound_slot_=k;tl_bound_tag_=frame;tl_bound_buffer_=reinterpret_cast<std::uintptr_t>(r.slot[k].Get());
        tl_held_view_=r.view[k];return tl_held_view_.Get();
    }
    // the unpaired draws' binding pattern (t0..t3: 0 none, 1 this model wrapper 0, 2 wrapper 1, 3 another rig model's, 4 another resource)
    inline static std::array<std::atomic<std::uint64_t>,625> unpaired_patterns_{},depth_only_patterns_{};
    inline static std::atomic<std::uint64_t> depth_only_{};inline static std::atomic<int> unpaired_pass_{-2},depth_only_pass_{-2};inline static std::atomic<unsigned> unpaired_targets_{};
    inline static thread_local int tl_pass_{-1};inline static thread_local bool tl_foreign_t0_{};
public:
    // v1209 forensics (ObjectMotion's per-draw record): the last ring slot bound on this thread, the draw's model and current palette view
    inline static thread_local unsigned tl_bound_slot_{~0u};inline static thread_local std::uint32_t tl_bound_tag_{~0u};inline static thread_local std::uintptr_t tl_bound_buffer_{};
    static unsigned draw_model() noexcept {return tl_model_;}
    static bool draw_foreign_t0() noexcept {return tl_foreign_t0_;}
    static std::uintptr_t draw_current() noexcept {ID3D11Resource* r{};if(tl_current_) tl_current_->GetResource(&r);const auto a=reinterpret_cast<std::uintptr_t>(r);if(r) r->Release();return a;}
private:
    // v1169 diagnostic: the last foreign t0 buffer seen (see is_rig) and how many distinct ones
    inline static std::atomic<std::uint64_t> foreign_t0_{};inline static std::atomic<UINT> foreign_bytes_{},foreign_current_bytes_{},foreign_bind_{},foreign_misc_{},foreign_stride_{},
        foreign_usage_{},foreign_cpu_{},foreign_format_{},foreign_dimension_{},foreign_elements_{},foreign_distinct_{},foreign_count_{};
    inline static std::array<std::atomic<std::uintptr_t>,16> foreign_seen_{};
    static void describe_foreign(ID3D11ShaderResourceView* t0,ID3D11ShaderResourceView* t1) noexcept {
        const auto buffer_desc=[](ID3D11ShaderResourceView* v,D3D11_BUFFER_DESC& d) {
            ID3D11Resource* r{};v->GetResource(&r);ID3D11Buffer* b{};const auto at=reinterpret_cast<std::uintptr_t>(r);
            if(r) {r->QueryInterface(__uuidof(ID3D11Buffer),reinterpret_cast<void**>(&b));r->Release();}
            if(b) {b->GetDesc(&d);b->Release();}
            return at;};
        D3D11_BUFFER_DESC d{},cd{};const auto at=buffer_desc(t0,d);buffer_desc(t1,cd);
        for(const auto& r:ring_) if(r.ready.load(std::memory_order_acquire)) for(const auto& b:r.slot) if(at==reinterpret_cast<std::uintptr_t>(b.Get())) foreign_ours_.fetch_add(1,std::memory_order_relaxed); // v1179: a mod buffer left bound
        D3D11_SHADER_RESOURCE_VIEW_DESC vd{};t0->GetDesc(&vd);
        foreign_bytes_.store(d.ByteWidth,std::memory_order_relaxed);foreign_current_bytes_.store(cd.ByteWidth,std::memory_order_relaxed);foreign_bind_.store(d.BindFlags,std::memory_order_relaxed);
        foreign_misc_.store(d.MiscFlags,std::memory_order_relaxed);foreign_stride_.store(d.StructureByteStride,std::memory_order_relaxed);foreign_usage_.store(d.Usage,std::memory_order_relaxed);
        foreign_cpu_.store(d.CPUAccessFlags,std::memory_order_relaxed);foreign_format_.store(vd.Format,std::memory_order_relaxed);foreign_dimension_.store(vd.ViewDimension,std::memory_order_relaxed);
        foreign_elements_.store(vd.ViewDimension==D3D11_SRV_DIMENSION_BUFFEREX?vd.BufferEx.NumElements:vd.Buffer.NumElements,std::memory_order_relaxed);
        for(auto& s:foreign_seen_) {std::uintptr_t k=s.load(std::memory_order_relaxed);if(k==at) return;if(!k && s.compare_exchange_strong(k,at)) {foreign_distinct_.fetch_add(1,std::memory_order_relaxed);return;}}
    }inline static thread_local UINT tl_prev_slot_{},tl_saved_slot_{};
    inline static std::atomic<std::uint32_t> epoch_{1};inline static thread_local unsigned tl_pattern_{};

    static unsigned hash(const void* p) noexcept {return static_cast<unsigned>((reinterpret_cast<std::uintptr_t>(p)>>4)*0x9e3779b97f4a7c15ull>>54);}
    static int writes_depth(ID3D11DepthStencilState* s) noexcept { // 1 writes, 0 not, -1 table full
        if(!s) return default_writes_.load(std::memory_order_relaxed);
        const unsigned h=hash(s);
        for(unsigned i=0;i<slots;++i) {
            Entry& e=table_[(h+i)&(slots-1)];
            if(e.used.load(std::memory_order_acquire)) {if(e.key.load(std::memory_order_relaxed)==s) return e.writes?1:0;continue;}
            std::lock_guard<std::mutex> lock(mutex_);
            if(e.used.load(std::memory_order_relaxed)) {--i;continue;} // taken meanwhile: look at it again
            D3D11_DEPTH_STENCIL_DESC d{};s->GetDesc(&d);s->AddRef(); // kept: its address is never reused for another state
            e.writes=d.DepthEnable && d.DepthWriteMask==D3D11_DEPTH_WRITE_MASK_ALL;e.key.store(s,std::memory_order_relaxed);e.used.store(true,std::memory_order_release);
            return e.writes?1:0;
        }
        failures_.fetch_add(1,std::memory_order_relaxed);return -1;
    }
    static bool is_rig(ID3D11DeviceContext* c) noexcept {
        if(!published_buffers_.load(std::memory_order_relaxed)) return false;
        constexpr unsigned slots_max=8; // v1168: t0..t7 (v1167 looked at t0..t2 only); v1171: t0..t2 without the rig motion feature
        const unsigned scan=motion.load(std::memory_order_relaxed)?slots_max:3u;
        ID3D11ShaderResourceView* views[slots_max]{};c->VSGetShaderResources(0,scan,views);
        bool hit=false;int which[slots_max]{-1,-1,-1,-1,-1,-1,-1,-1}; // the rig buffer slot (model*2 + wrapper) each view is of
        for(unsigned k=0;k<scan;++k) if(auto* v=views[k]) {
            ID3D11Resource* r{};v->GetResource(&r);const auto at=reinterpret_cast<std::uintptr_t>(r);
            for(unsigned i=0;i<buffer_slots;++i) if(at && buffers_[i].load(std::memory_order_relaxed)==at) {which[k]=static_cast<int>(i);hit=true;}
            if(r) r->Release();
        }
        // v1166: the prepass binding (t0 previous, t1 current, the two wrappers of one model): keep the current view for previous_palette
        // v1167: t0 == t1 (the engine's own history reset, 0x25da80) is the prepass form too. v1168: the previous palette is the slot other
        // than t1 that holds this model's wrapper (t0 in the measured prepass); none: no previous palette to set (classified by the caller).
        tl_prepass_=false;tl_prev_slot_=0;
        if(which[1]>=0) for(unsigned k=0;k<scan && !tl_prepass_;++k) if(k!=1 && which[k]>=0 && which[k]/2==which[1]/2) {tl_prepass_=true;tl_prev_slot_=k;}
        tl_pattern_=0;
        for(unsigned k=0;k<4;++k) tl_pattern_=tl_pattern_*5+(which[k]>=0?(which[1]>=0 && which[k]/2!=which[1]/2?3u:1u+static_cast<unsigned>(which[k]%2)):views[k] || (k==1 && tl_current_)?4u:0u);
        // v1169 (sim v1168: 3.8 prepass draws per Present, pattern 4100/4200: t1 this model's current palette, t0 a buffer that is none of
        // the six rig palettes, t2/t3 empty): the measured prepass layout (ro_previousframeskinningmatrices at t0, ro_matrices at t1) with a
        // previous palette the engine took elsewhere. t0 is the previous-palette slot by layout: it gets this eye's own copy (or the current
        // palette) like any prepass draw. Its buffer is described in the status (foreign_t0) to name it in the next sim.
        tl_foreign_t0_=false;
        if(motion.load(std::memory_order_relaxed) && !tl_prepass_ && which[1]>=0 && views[0] && which[0]<0 && !views[2] && !views[3]) {
            tl_prepass_=true;tl_prev_slot_=0;tl_foreign_t0_=true;foreign_t0_.fetch_add(1,std::memory_order_relaxed);
            describe_foreign(views[0],views[1]);
        }
        if(tl_prepass_) {tl_model_=static_cast<unsigned>(which[1]/2);tl_current_=views[1];views[1]=nullptr;}
        tl_body_=hit;for(unsigned k=0;k<scan;++k) if(which[k]>=0 && which[k]/2!=2) tl_body_=false; // v1555: model 2 = the avatar body
        for(auto* v:views) if(v) v->Release();
        return hit;
    }
    // Under mutex_: the shader and states (once), and the rig target for this depth resource (recreated on a new depth/size).
    static void new_device(ID3D11Device* device) { // under mutex_
        target_={};ps_.Reset();ps_own_.Reset();ps_held_.Reset();ps_target_rig_.Reset();ps_target_held_.Reset();nearest_.Reset();equal_.Reset();blend_.Reset();made_=make_failed_=false;device_=device;
        uav_={};uav_state_=0; // v1286
    }
    // v1286, under mutex_ for the current device: the UAV replay's shaders and states, made once; false (the v1285 replay for this device) below
    // FL 11.0, without typed UAVs of R32G32_FLOAT / R32_UINT or R32_UINT atomic max, or when a shader or state cannot be made
    static bool uav_ready(ID3D11Device* device) {
        if(const int s=uav_state_.load(std::memory_order_relaxed)) return s==1;
        UINT f2=0,f1=0;D3D11_FEATURE_DATA_FORMAT_SUPPORT2 a{DXGI_FORMAT_R32_UINT,0};
        const bool fl=device->GetFeatureLevel()>=D3D_FEATURE_LEVEL_11_0 && SUCCEEDED(device->CheckFormatSupport(DXGI_FORMAT_R32G32_FLOAT,&f2)) && SUCCEEDED(device->CheckFormatSupport(DXGI_FORMAT_R32_UINT,&f1)) &&
            (f2&D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW) && (f1&D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW) &&
            SUCCEEDED(device->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT2,&a,sizeof a)) && (a.OutFormatSupport2&D3D11_FORMAT_SUPPORT2_UAV_ATOMIC_UNSIGNED_MIN_OR_MAX);
        if(!fl) {uav_state_=2;return false;}
        UavKit k{};char src[320];bool ok=true;
        const auto ps=[&](Microsoft::WRL::ComPtr<ID3D11PixelShader>& out) {Microsoft::WRL::ComPtr<ID3DBlob> code;
            ok=ok && SUCCEEDED(::d2vr::shader_cache::d3d_compile(src,std::strlen(src),nullptr,nullptr,nullptr,"main","ps_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,nullptr)) &&
               SUCCEEDED(device->CreatePixelShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&out));};
        // v1288 (sim v1287: the Heart frayed in the rebuilt eye): the mask is a key too, InterlockedMax(asuint(z) << 2 | class), decoded by
        // the copy (u2). Plain stores made "the last replay that passed EQUAL wins" depend on the order the stores land: the output merger
        // orders colour writes, nothing orders the UAV stores of two replayed draws, and a depth-failed pixel of a 2x2 quad may store
        // (WARP does: tests/rig_replay_uav_check.cpp variant 2 lost 166 of 204 strap pixels to the body replayed after them). Under the
        // engine's reverse-Z GREATER/GREATER_EQUAL depth the draws passing EQUAL at a pixel come with growing z, so the max IS the last
        // writer in any order, and a later farther part's stray store loses. z in [0,1] leaves the top two bits free.
        for(unsigned y=0;y<6;++y) {   // 2026-12-03: 4/5 = held by hand 0/1 (three class bits, the depth's lowest mantissa bit dropped)
            // the v1285 mask value (z, class) where the draw passes depth EQUAL; early depth: no write where it fails (v1310: 3 = held, no rig target)
            std::snprintf(src,sizeof src,"RWTexture2D<uint> m:register(u%u);[earlydepthstencil] void main(float4 p:SV_Position){InterlockedMax(m[uint2(p.xy)],((asuint(p.z)>>1)<<3)|%uu);}",uav_slot+1,y);ps(k.mask[y]);}
        for(unsigned y=0;y<2;++y) {   // the glass keys keep the whole depth: asuint(z) << 2 | 2 held / 0 (the copy's u3)
            std::snprintf(src,sizeof src,"RWTexture2D<uint> m:register(u%u);[earlydepthstencil] void main(float4 p:SV_Position){InterlockedMax(m[uint2(p.xy)],(asuint(p.z)<<2)|%uu);}",uav_slot+1,y*2);ps(k.glass_key[y]);}
        for(unsigned held=0;held<2;++held) for(unsigned s=0;s<2;++s) { // nearest wins: max of (depth bits << 1 | rig); z <= 0 never won the v1285 GREATER over its clear
            std::snprintf(src,sizeof src,"RWTexture2DArray<uint> s:register(u%u);void main(float4 p:SV_Position){if(p.z>0) InterlockedMax(s[uint3(uint2(p.xy),%u)],(asuint(p.z)<<1)|%uu);}",uav_slot,s,held?0u:1u);
            ps(k.slice[held][s]);}
        // the conversion (take_target): slice k.z of the render rectangle k.xy -> x depth, y 255 rig / 253 held (0 0 none) when k.w, both slices zeroed
        static const char cs[]="RWTexture2DArray<uint> s:register(u0);RWTexture2DArray<float2> o:register(u1);cbuffer C:register(b0){uint4 k;};"
            "[numthreads(8,8,1)] void main(uint3 i:SV_DispatchThreadID){if(any(i.xy>=k.xy)) return;"
            "if(k.w) {const uint v=s[uint3(i.xy,k.z)];o[uint3(i.xy,0)]=v?float2(asfloat(v>>1),(v&1)?255.0:253.0):float2(0,0);}"
            "s[uint3(i.xy,0)]=0;s[uint3(i.xy,1)]=0;}";
        Microsoft::WRL::ComPtr<ID3DBlob> code;
        ok=ok && SUCCEEDED(::d2vr::shader_cache::d3d_compile(cs,sizeof cs-1,nullptr,nullptr,nullptr,"main","cs_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,nullptr)) &&
           SUCCEEDED(device->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&k.convert));
        D3D11_BUFFER_DESC b{};b.ByteWidth=16;b.Usage=D3D11_USAGE_DEFAULT;b.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
        D3D11_DEPTH_STENCIL_DESC od{};od.DepthEnable=FALSE;od.DepthWriteMask=D3D11_DEPTH_WRITE_MASK_ZERO;od.DepthFunc=D3D11_COMPARISON_ALWAYS;od.StencilEnable=FALSE;
        D3D11_BLEND_DESC nb{};nb.RenderTarget[0].RenderTargetWriteMask=0; // no colour to any engine target (IndependentBlendEnable off: all eight)
        ok=ok && SUCCEEDED(device->CreateBuffer(&b,nullptr,&k.cb)) && SUCCEEDED(device->CreateDepthStencilState(&od,&k.off)) && SUCCEEDED(device->CreateBlendState(&nb,&k.none));
        D3D11_DEPTH_STENCIL_DESC gd=od;gd.DepthEnable=TRUE;gd.DepthFunc=D3D11_COMPARISON_GREATER_EQUAL;   // the glass replay: in front of the opaque (reverse-Z), no write
        ok=ok && SUCCEEDED(device->CreateDepthStencilState(&gd,&k.glass));
        if(!ok) {uav_state_=3;return false;}
        uav_=k;uav_state_=1;return true;
    }
    static bool prepare(ID3D11Device* device,ID3D11Resource* depth,const D3D11_TEXTURE2D_DESC& dd,bool& created) {
        created=false;
        if(device_!=device) new_device(device); // a new device
        if(!made_ && !make_failed_) {
            // v1179: y = 1 when the draw had this eye's own previous palette and rows (its MV pixels are own motion), else 0
            static const char src[]="float2 main(float4 p:SV_Position):SV_Target{return float2(p.z,0);}";
            static const char src_own[]="float2 main(float4 p:SV_Position):SV_Target{return float2(p.z,1);}";
            static const char src_held[]="float2 main(float4 p:SV_Position):SV_Target{return float2(p.z,2);}"; // v1183: a held rigid item
            Microsoft::WRL::ComPtr<ID3DBlob> code,code_own,code_held;
            D3D11_DEPTH_STENCIL_DESC ds{};ds.DepthEnable=TRUE;ds.DepthWriteMask=D3D11_DEPTH_WRITE_MASK_ZERO;ds.DepthFunc=D3D11_COMPARISON_EQUAL;ds.StencilEnable=FALSE;
            D3D11_BLEND_DESC bs{};bs.RenderTarget[0].RenderTargetWriteMask=D3D11_COLOR_WRITE_ENABLE_ALL; // no blending, every channel
            make_failed_=FAILED(::d2vr::shader_cache::d3d_compile(src,sizeof src-1,nullptr,nullptr,nullptr,"main","ps_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,nullptr)) ||
                FAILED(device->CreatePixelShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&ps_)) ||
                FAILED(::d2vr::shader_cache::d3d_compile(src_own,sizeof src_own-1,nullptr,nullptr,nullptr,"main","ps_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code_own,nullptr)) ||
                FAILED(device->CreatePixelShader(code_own->GetBufferPointer(),code_own->GetBufferSize(),nullptr,&ps_own_)) ||
                FAILED(::d2vr::shader_cache::d3d_compile(src_held,sizeof src_held-1,nullptr,nullptr,nullptr,"main","ps_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code_held,nullptr)) ||
                FAILED(device->CreatePixelShader(code_held->GetBufferPointer(),code_held->GetBufferSize(),nullptr,&ps_held_)) ||
                FAILED(device->CreateDepthStencilState(&ds,&equal_)) || FAILED(device->CreateBlendState(&bs,&blend_));
            if(!make_failed_) { // v1190: the rig target's shaders and nearest-wins depth state
                static const char src_tr[]="float2 main(float4 p:SV_Position):SV_Target{return float2(p.z,255);}";
                static const char src_th[]="float2 main(float4 p:SV_Position):SV_Target{return float2(p.z,253);}";
                Microsoft::WRL::ComPtr<ID3DBlob> a,b;D3D11_DEPTH_STENCIL_DESC nd{};nd.DepthEnable=TRUE;nd.DepthWriteMask=D3D11_DEPTH_WRITE_MASK_ALL;nd.DepthFunc=D3D11_COMPARISON_GREATER;
                make_failed_=FAILED(::d2vr::shader_cache::d3d_compile(src_tr,sizeof src_tr-1,nullptr,nullptr,nullptr,"main","ps_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&a,nullptr)) ||
                    FAILED(device->CreatePixelShader(a->GetBufferPointer(),a->GetBufferSize(),nullptr,&ps_target_rig_)) ||
                    FAILED(::d2vr::shader_cache::d3d_compile(src_th,sizeof src_th-1,nullptr,nullptr,nullptr,"main","ps_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&b,nullptr)) ||
                    FAILED(device->CreatePixelShader(b->GetBufferPointer(),b->GetBufferSize(),nullptr,&ps_target_held_)) ||
                    FAILED(device->CreateDepthStencilState(&nd,&nearest_));
            }
            made_=!make_failed_;
        }
        if(!made_) return false;
        const bool want_uav=!legacy_replay.load(std::memory_order_relaxed) && uav_state_.load(std::memory_order_relaxed)==1; // v1286
        if(target_.depth==depth && target_.w==dd.Width && target_.h==dd.Height && (target_.rtv || target_.mask_uav) && static_cast<bool>(target_.keys)==want_uav) return true;
        if(target_.depth) {recreated_.fetch_add(1,std::memory_order_relaxed);const auto lost=since_take_.exchange(0,std::memory_order_relaxed);if(lost) {lost_events_.fetch_add(1,std::memory_order_relaxed);lost_replays_.fetch_add(lost,std::memory_order_relaxed);}}   // v1327
        target_={};
        D3D11_TEXTURE2D_DESC t{};t.Width=dd.Width;t.Height=dd.Height;t.MipLevels=t.ArraySize=1;t.Format=DXGI_FORMAT_R32G32_FLOAT;t.SampleDesc.Count=1;
        t.Usage=D3D11_USAGE_DEFAULT;t.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;Target n{};
        if(want_uav) { // v1286: the slices' keys (no slice targets, no slice depth); v1288: the mask is keys too (R32_UINT, no RTV/SRV)
            D3D11_TEXTURE2D_DESC m=t;m.Format=DXGI_FORMAT_R32_UINT;m.BindFlags=D3D11_BIND_UNORDERED_ACCESS;D3D11_TEXTURE2D_DESC a=m;a.ArraySize=2;
            D3D11_UNORDERED_ACCESS_VIEW_DESC kv{};kv.Format=a.Format;kv.ViewDimension=D3D11_UAV_DIMENSION_TEXTURE2DARRAY;kv.Texture2DArray.ArraySize=2;
            if(FAILED(device->CreateTexture2D(&m,nullptr,&tex)) || FAILED(device->CreateUnorderedAccessView(tex.Get(),nullptr,&n.mask_uav)) ||
               FAILED(device->CreateTexture2D(&a,nullptr,&n.keys)) || FAILED(device->CreateUnorderedAccessView(n.keys.Get(),&kv,&n.key_uav))) return false;
            Microsoft::WRL::ComPtr<ID3D11Texture2D> gt;if(SUCCEEDED(device->CreateTexture2D(&m,nullptr,&gt))) device->CreateUnorderedAccessView(gt.Get(),nullptr,&n.glass_uav);   // (none: no glass layer)
        } else if(FAILED(device->CreateTexture2D(&t,nullptr,&tex)) || FAILED(device->CreateRenderTargetView(tex.Get(),nullptr,&n.rtv)) ||
           FAILED(device->CreateShaderResourceView(tex.Get(),nullptr,&n.srv))) return false;
        else { // v1190: the rig target and its own depth (same size)
            D3D11_TEXTURE2D_DESC a=t;a.ArraySize=2; // v1199: slice h = the hypothesis "the draw is a render of eye h"
            if(FAILED(device->CreateTexture2D(&a,nullptr,&n.trg))) return false;
            D3D11_TEXTURE2D_DESC z=a;z.Format=DXGI_FORMAT_D32_FLOAT;z.BindFlags=D3D11_BIND_DEPTH_STENCIL;Microsoft::WRL::ComPtr<ID3D11Texture2D> zt;
            if(FAILED(device->CreateTexture2D(&z,nullptr,&zt))) return false;
            for(UINT k=0;k<2;++k) {
                D3D11_RENDER_TARGET_VIEW_DESC rv{};rv.Format=t.Format;rv.ViewDimension=D3D11_RTV_DIMENSION_TEXTURE2DARRAY;rv.Texture2DArray.FirstArraySlice=k;rv.Texture2DArray.ArraySize=1;
                D3D11_DEPTH_STENCIL_VIEW_DESC dv{};dv.Format=z.Format;dv.ViewDimension=D3D11_DSV_DIMENSION_TEXTURE2DARRAY;dv.Texture2DArray.FirstArraySlice=k;dv.Texture2DArray.ArraySize=1;
                if(FAILED(device->CreateRenderTargetView(n.trg.Get(),&rv,&n.trg_rtv[k])) || FAILED(device->CreateDepthStencilView(zt.Get(),&dv,&n.trg_dsv[k]))) return false;
            }
        }
        n.depth=depth;n.hold=depth;n.w=dd.Width;n.h=dd.Height;target_=n;created=true;
        return true;
    }
    // v1286: the UAV replay unless the knob asks for v1285 or this device cannot do it (counted per draw by reason)
    static void replay(ID3D11DeviceContext* c,const DrawArgs& a,DrawFn draw,TargetsFn targets,TargetsUavFn targets_uav) noexcept {
        if(!legacy_replay.load(std::memory_order_relaxed) && replay_uav(c,a,draw,targets,targets_uav)) return;
        replay_legacy(c,a,draw,targets);
    }
    // v1286, under mutex_: a UAV on `out` (array slice 0, R32G32_FLOAT), cached per output texture (FsrTaa's two eyes); null without the UAV flag
    static Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> out_view(ID3D11Texture2D* out) {
        for(const auto& o:target_.outs) if(o.first==out && o.second) return o.second;
        D3D11_TEXTURE2D_DESC d{};out->GetDesc(&d);
        if(!(d.BindFlags&D3D11_BIND_UNORDERED_ACCESS) || d.Format!=DXGI_FORMAT_R32G32_FLOAT || d.SampleDesc.Count!=1) return {};
        Microsoft::WRL::ComPtr<ID3D11Device> device;out->GetDevice(&device);
        D3D11_UNORDERED_ACCESS_VIEW_DESC v{};v.Format=d.Format;v.ViewDimension=D3D11_UAV_DIMENSION_TEXTURE2DARRAY;v.Texture2DArray.ArraySize=1;
        auto& slot=target_.outs[target_.next_out++%target_.outs.size()];slot={};
        if(!device || FAILED(device->CreateUnorderedAccessView(out,&v,&slot.second))) {slot={};return {};}
        slot.first=out;return slot.second;
    }
    // v1286: the slices' keys -> `out` (slice `slice`, the w x h rectangle; none when null) and both slices zeroed, one dispatch. The CS
    // shader, b0 and u0/u1 of `c` are restored.
    static bool convert_keys(ID3D11DeviceContext* c,ID3D11UnorderedAccessView* keys,ID3D11UnorderedAccessView* out,ID3D11ComputeShader* cs,ID3D11Buffer* cb,UINT w,UINT h,unsigned slice) noexcept {
        if(!c || !keys || !cs || !cb || !w || !h) return false;
        const UINT k[4]{w,h,slice,out?1u:0u};c->UpdateSubresource(cb,0,nullptr,k,0,0);
        ID3D11ComputeShader* old_cs{};c->CSGetShader(&old_cs,nullptr,nullptr);ID3D11Buffer* old_cb{};c->CSGetConstantBuffers(0,1,&old_cb);ID3D11UnorderedAccessView* old_uav[2]{};c->CSGetUnorderedAccessViews(0,2,old_uav);
        ID3D11UnorderedAccessView* uav[2]{keys,out};c->CSSetShader(cs,nullptr,0);c->CSSetConstantBuffers(0,1,&cb);c->CSSetUnorderedAccessViews(0,2,uav,nullptr);
        c->Dispatch((w+7)/8,(h+7)/8,1);
        const UINT keep[2]{~0u,~0u};c->CSSetUnorderedAccessViews(0,2,old_uav,keep);c->CSSetConstantBuffers(0,1,&old_cb);c->CSSetShader(old_cs,nullptr,0);
        for(auto* u:old_uav) if(u) u->Release();
        if(old_cb) old_cb->Release();
        if(old_cs) old_cs->Release();
        conversions_.fetch_add(1,std::memory_order_relaxed);return true;
    }
    // v1286: false = this device has no UAV replay (the context untouched): the caller replays the v1285 way. Otherwise the same three draws
    // as v1285 (mask, slice 0, slice 1) with the engine's targets kept, or, when its set leaves no room or has PS UAVs, with its RTVs unbound.
    static bool replay_uav(ID3D11DeviceContext* c,const DrawArgs& a,DrawFn draw,TargetsFn targets,TargetsUavFn targets_uav) noexcept {
        std::array<ID3D11RenderTargetView*,D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> rtvs{};ID3D11DepthStencilView* dsv{};std::array<ID3D11UnorderedAccessView*,D3D11_PS_CS_UAV_REGISTER_COUNT> uavs{};
        c->OMGetRenderTargetsAndUnorderedAccessViews(static_cast<UINT>(rtvs.size()),rtvs.data(),&dsv,0,static_cast<UINT>(uavs.size()),uavs.data());
        const auto release_targets=[&] {for(auto* r:rtvs) if(r) r->Release();if(dsv) dsv->Release();for(auto* u:uavs) if(u) u->Release();};
        if(!dsv) {no_dsv_.fetch_add(1,std::memory_order_relaxed);release_targets();return true;}
        Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> mask_uav,key_uav,glass_uav; // held: a reset cannot free them mid-replay
        Microsoft::WRL::ComPtr<ID3D11PixelShader> ps;std::array<Microsoft::WRL::ComPtr<ID3D11PixelShader>,2> slice_ps;Microsoft::WRL::ComPtr<ID3D11DepthStencilState> equal,off;Microsoft::WRL::ComPtr<ID3D11BlendState> none;
        bool ready=true;
        {
            ID3D11Resource* depth{};dsv->GetResource(&depth);
            D3D11_TEXTURE2D_DESC dd{};ID3D11Texture2D* dt{};
            if(depth && SUCCEEDED(depth->QueryInterface(__uuidof(ID3D11Texture2D),reinterpret_cast<void**>(&dt))) && dt) {dt->GetDesc(&dd);dt->Release();}
            ID3D11Device* device{};c->GetDevice(&device);bool created=false;
            try {
                std::lock_guard<std::mutex> lock(mutex_);
                if(device && device_!=device) new_device(device);
                ready=device && uav_ready(device);
                if(ready && dd.SampleDesc.Count==1 && dd.Width && prepare(device,depth,dd,created) && target_.keys) {
                    mask_uav=target_.mask_uav;key_uav=target_.key_uav;glass_uav=target_.glass_uav;ps=uav_.mask[paired.load(std::memory_order_relaxed)?(tl_held_body_?3:tl_held_?(tl_side_==0?4:tl_side_==1?5:2):(tl_own_ || tl_body_)?1:0):(tl_held_?(tl_no_target_?3:2):tl_own_?1:0)];slice_ps=uav_.slice[tl_held_?1:0];   // v1569: paired: 251 = a body-carried item, 253 = every held thing;   // v1555: class 1 (255) = body in paired mode
                    equal=equal_;off=uav_.off;none=uav_.none;
                }
            } catch(...) {}
            if(device) device->Release();
            if(depth) depth->Release();
            if(ready && dd.SampleDesc.Count!=1) msaa_.fetch_add(1,std::memory_order_relaxed);
            else if(ready && !mask_uav) failures_.fetch_add(1,std::memory_order_relaxed);
            else if(ready && created) {const UINT zero_u[4]{};c->ClearUnorderedAccessViewUint(mask_uav.Get(),zero_u);c->ClearUnorderedAccessViewUint(key_uav.Get(),zero_u);if(glass_uav) c->ClearUnorderedAccessViewUint(glass_uav.Get(),zero_u);}
        }
        if(!ready) {fallbacks_[uav_state_.load(std::memory_order_relaxed)==2?2:3].fetch_add(1,std::memory_order_relaxed);release_targets();return false;}
        if(!mask_uav) {release_targets();return true;}
        UINT rtv_count=0;for(UINT i=0;i<rtvs.size();++i) if(rtvs[i]) rtv_count=i+1;
        UINT uav_first=static_cast<UINT>(uavs.size()),uav_end=0;for(UINT i=0;i<uavs.size();++i) if(uavs[i]) {uav_first=std::min(uav_first,i);uav_end=i+1;}
        const bool engine_uavs=uav_end>0,keep=!engine_uavs && rtv_count<=uav_slot; // keep: the engine's targets stay bound (the fast path)
        if(!keep) fallbacks_[engine_uavs?1:0].fetch_add(1,std::memory_order_relaxed);
        const auto om=[&](UINT n,ID3D11RenderTargetView* const* r,ID3D11DepthStencilView* d,UINT first,UINT count,ID3D11UnorderedAccessView* const* u,const UINT* k) {
            if(targets_uav) targets_uav(c,n,r,d,first,count,u,k);else c->OMSetRenderTargetsAndUnorderedAccessViews(n,r,d,first,count,u,k);};
        ID3D11PixelShader* engine_ps{};std::array<ID3D11ClassInstance*,256> classes{};UINT class_count=256;c->PSGetShader(&engine_ps,classes.data(),&class_count);
        ID3D11DepthStencilState* dss{};UINT ref{};c->OMGetDepthStencilState(&dss,&ref);
        ID3D11BlendState* blend{};float factor[4]{};UINT mask{};c->OMGetBlendState(&blend,factor,&mask);
        ID3D11UnorderedAccessView* ours[2]{key_uav.Get(),mask_uav.Get()};
        if(keep) om(D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL,nullptr,nullptr,uav_slot,2,ours,nullptr); // the only OM change of the fast path
        else om(0,nullptr,dsv,uav_slot,2,ours,nullptr); // fallback: no engine RTV (no room, or its UAVs would be replaced), its DSV for the test
        c->PSSetShader(ps.Get(),nullptr,0);c->OMSetDepthStencilState(equal.Get(),0);c->OMSetBlendState(none.Get(),nullptr,0xffffffff);
        {const SwapView swap(c);draw(c,a);}   // v1310: an instanced held mesh draws only its held instances into the mask
        // the slices: the same draw per hypothesis eye with its retargeted rows (v1199), depth off: InterlockedMax is the nearest-wins
        if(tl_target_[0] || tl_target_[1]) {
            const auto bind=target_bind.load(std::memory_order_relaxed);const auto restore=target_restore.load(std::memory_order_relaxed);
            bool drew=false;const SliceSwap slices(c);   // v1315
            for(unsigned k=0;k<2;++k) {
                if(tl_target_[k] && slices.bind(k,bind,restore)) {
                    if(!drew) c->OMSetDepthStencilState(off.Get(),0);
                    c->PSSetShader(slice_ps[k].Get(),nullptr,0);draw(c,a);drew=true;
                } else {target_slice_misses_[k].fetch_add(1,std::memory_order_relaxed);target_misses_frame_[k].fetch_add(1,std::memory_order_relaxed);}
            }
            if(drew && restore && !slices.on) restore(c);
            if(drew) {target_draws_.fetch_add(1,std::memory_order_relaxed);target_draws_frame_.fetch_add(1,std::memory_order_relaxed);}
            else target_misses_.fetch_add(1,std::memory_order_relaxed);
        } else if(target_on.load(std::memory_order_relaxed) && !tl_no_target_) {for(auto& m:target_misses_frame_) m.fetch_add(1,std::memory_order_relaxed);no_retarget_[tl_held_?1:0].fetch_add(1,std::memory_order_relaxed);no_retarget_frame_.fetch_add(1,std::memory_order_relaxed);note_no_retarget(a);} // a rig/held draw without its retarget (v1295: counted)
        if(keep) {ID3D11UnorderedAccessView* no[2]{};om(D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL,nullptr,nullptr,uav_slot,2,no,nullptr);}
        else if(engine_uavs) { // its exact set, UAVs with their hidden counters kept (-1)
            std::array<UINT,D3D11_PS_CS_UAV_REGISTER_COUNT> counts;counts.fill(~0u);om(rtv_count,rtvs.data(),dsv,uav_first,uav_end-uav_first,uavs.data()+uav_first,counts.data());
        } else if(rtv_count<D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT) om(rtv_count,rtvs.data(),dsv,rtv_count,0,nullptr,nullptr); // its RTVs and DSV, no UAV
        else {om(0,nullptr,nullptr,0,0,nullptr,nullptr);targets(c,rtv_count,rtvs.data(),dsv);} // eight RTVs: no UAV start slot left
        c->PSSetShader(engine_ps,class_count?classes.data():nullptr,class_count);c->OMSetDepthStencilState(dss,ref);c->OMSetBlendState(blend,factor,mask);
        if(engine_ps) engine_ps->Release();
        for(UINT i=0;i<class_count && i<classes.size();++i) if(classes[i]) classes[i]->Release();
        if(dss) dss->Release();
        if(blend) blend->Release();
        release_targets();
        replays_.fetch_add(1,std::memory_order_relaxed);replays_frame_.fetch_add(1,std::memory_order_relaxed);uav_replays_.fetch_add(1,std::memory_order_relaxed);since_take_.fetch_add(1,std::memory_order_relaxed);
        return true;
    }
    // 2026-12-03: the glass replay (see glass_mode): one draw, the engine's targets kept, its PS / depth state / blend state restored
    static void replay_glass(ID3D11DeviceContext* c,const DrawArgs& a,DrawFn draw,TargetsUavFn targets_uav) noexcept {
        if(legacy_replay.load(std::memory_order_relaxed)) {glass_skips_[0].fetch_add(1,std::memory_order_relaxed);return;}
        std::array<ID3D11RenderTargetView*,D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> rtvs{};ID3D11DepthStencilView* dsv{};std::array<ID3D11UnorderedAccessView*,D3D11_PS_CS_UAV_REGISTER_COUNT> uavs{};
        c->OMGetRenderTargetsAndUnorderedAccessViews(static_cast<UINT>(rtvs.size()),rtvs.data(),&dsv,0,static_cast<UINT>(uavs.size()),uavs.data());
        UINT rtv_count=0;for(UINT i=0;i<rtvs.size();++i) if(rtvs[i]) {rtv_count=i+1;rtvs[i]->Release();}
        bool engine_uavs=false;for(auto* u:uavs) if(u) {engine_uavs=true;u->Release();}
        if(!dsv) return;
        Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> glass,mask_uav,key_uav;Microsoft::WRL::ComPtr<ID3D11PixelShader> ps;
        Microsoft::WRL::ComPtr<ID3D11DepthStencilState> test;Microsoft::WRL::ComPtr<ID3D11BlendState> none;bool created=false,kit=false;
        {
            ID3D11Resource* depth{};dsv->GetResource(&depth);dsv->Release();
            D3D11_TEXTURE2D_DESC dd{};ID3D11Texture2D* dt{};
            if(depth && SUCCEEDED(depth->QueryInterface(__uuidof(ID3D11Texture2D),reinterpret_cast<void**>(&dt))) && dt) {dt->GetDesc(&dd);dt->Release();}
            ID3D11Device* device{};c->GetDevice(&device);
            try {
                std::lock_guard<std::mutex> lock(mutex_);
                if(device && device_!=device) new_device(device);
                kit=device && uav_ready(device);
                if(kit && dd.SampleDesc.Count==1 && dd.Width && prepare(device,depth,dd,created) && target_.keys) {
                    glass=target_.glass_uav;mask_uav=target_.mask_uav;key_uav=target_.key_uav;ps=uav_.glass_key[tl_glass_held_?1:0];test=uav_.glass;none=uav_.none;}
            } catch(...) {}
            if(device) device->Release();
            if(depth) depth->Release();
        }
        if(created) {const UINT zero_u[4]{};if(mask_uav) c->ClearUnorderedAccessViewUint(mask_uav.Get(),zero_u);if(key_uav) c->ClearUnorderedAccessViewUint(key_uav.Get(),zero_u);if(glass) c->ClearUnorderedAccessViewUint(glass.Get(),zero_u);}   // v1593 review: a new target is cleared even without a glass texture
        if(!glass || !ps || !test) {glass_skips_[kit?1:0].fetch_add(1,std::memory_order_relaxed);return;}
        if(engine_uavs || rtv_count>uav_slot) {glass_skips_[2].fetch_add(1,std::memory_order_relaxed);return;}   // ponytail: no unbound-RTV fallback (add replay_uav's when this counts)
        const auto om=[&](ID3D11UnorderedAccessView* const* u) {
            if(targets_uav) targets_uav(c,D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL,nullptr,nullptr,uav_slot,2,u,nullptr);
            else c->OMSetRenderTargetsAndUnorderedAccessViews(D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL,nullptr,nullptr,uav_slot,2,u,nullptr);};
        ID3D11PixelShader* engine_ps{};std::array<ID3D11ClassInstance*,256> classes{};UINT class_count=256;c->PSGetShader(&engine_ps,classes.data(),&class_count);
        ID3D11DepthStencilState* dss{};UINT ref{};c->OMGetDepthStencilState(&dss,&ref);
        ID3D11BlendState* blend{};float factor[4]{};UINT mask{};c->OMGetBlendState(&blend,factor,&mask);
        ID3D11UnorderedAccessView* ours[2]{nullptr,glass.Get()},*no[2]{};   // the mask PS writes u7
        om(ours);c->PSSetShader(ps.Get(),nullptr,0);c->OMSetDepthStencilState(test.Get(),0);c->OMSetBlendState(none.Get(),nullptr,0xffffffff);
        {const SwapView swap(c);draw(c,a);}
        om(no);c->PSSetShader(engine_ps,class_count?classes.data():nullptr,class_count);c->OMSetDepthStencilState(dss,ref);c->OMSetBlendState(blend,factor,mask);
        if(engine_ps) engine_ps->Release();
        for(UINT i=0;i<class_count && i<classes.size();++i) if(classes[i]) classes[i]->Release();
        if(dss) dss->Release();
        if(blend) blend->Release();
        glass_replays_[tl_pass_==33?0:1].fetch_add(1,std::memory_order_relaxed);if(tl_glass_held_) glass_held_.fetch_add(1,std::memory_order_relaxed);
        if(tl_eye_>=0) eye_glass_[tl_eye_].fetch_add(1,std::memory_order_relaxed);
    }
    static void replay_legacy(ID3D11DeviceContext* c,const DrawArgs& a,DrawFn draw,TargetsFn targets) noexcept { // the v1285 replay (v1286 name)
        std::array<ID3D11RenderTargetView*,D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> rtvs{};ID3D11DepthStencilView* dsv{};
        c->OMGetRenderTargets(static_cast<UINT>(rtvs.size()),rtvs.data(),&dsv);
        const auto release_targets=[&] {for(auto* r:rtvs) if(r) r->Release();if(dsv) dsv->Release();};
        if(!dsv) {no_dsv_.fetch_add(1,std::memory_order_relaxed);release_targets();return;}
        ID3D11RenderTargetView* rig{};Microsoft::WRL::ComPtr<ID3D11PixelShader> ps;Microsoft::WRL::ComPtr<ID3D11DepthStencilState> equal;Microsoft::WRL::ComPtr<ID3D11BlendState> opaque; // held: a reset cannot free them mid-replay
        std::array<Microsoft::WRL::ComPtr<ID3D11RenderTargetView>,2> trg_rtv;std::array<Microsoft::WRL::ComPtr<ID3D11DepthStencilView>,2> trg_dsv;Microsoft::WRL::ComPtr<ID3D11PixelShader> trg_ps;Microsoft::WRL::ComPtr<ID3D11DepthStencilState> nearest; // v1190
        {
            ID3D11Resource* depth{};dsv->GetResource(&depth);
            D3D11_TEXTURE2D_DESC dd{};ID3D11Texture2D* dt{};
            if(depth && SUCCEEDED(depth->QueryInterface(__uuidof(ID3D11Texture2D),reinterpret_cast<void**>(&dt))) && dt) {dt->GetDesc(&dd);dt->Release();}
            if(dd.SampleDesc.Count!=1) msaa_.fetch_add(1,std::memory_order_relaxed);
            else {
                ID3D11Device* device{};c->GetDevice(&device);bool created=false;
                try {
                    std::lock_guard<std::mutex> lock(mutex_);
                    if(device && dd.Width && prepare(device,depth,dd,created)) {rig=target_.rtv.Get();rig->AddRef();ps=tl_held_body_?ps_own_:tl_held_?ps_held_:(tl_own_ || (tl_body_ && paired.load(std::memory_order_relaxed)))?ps_own_:ps_;equal=equal_;opaque=blend_;   // v1555: own (255) = body in paired mode
                        trg_rtv=target_.trg_rtv;trg_dsv=target_.trg_dsv;trg_ps=tl_held_?ps_target_held_:ps_target_rig_;nearest=nearest_;}
                } catch(...) {}
                if(device) device->Release();
                if(rig && created) {const float zero[4]{};c->ClearRenderTargetView(rig,zero);for(unsigned k=0;k<2;++k) {c->ClearRenderTargetView(trg_rtv[k].Get(),zero);c->ClearDepthStencilView(trg_dsv[k].Get(),D3D11_CLEAR_DEPTH,0.f,0);}}
                if(!rig) failures_.fetch_add(1,std::memory_order_relaxed);
            }
            if(depth) depth->Release();
        }
        if(!rig) {release_targets();return;}
        UINT rtv_count=0;for(UINT i=0;i<rtvs.size();++i) if(rtvs[i]) rtv_count=i+1;
        ID3D11PixelShader* engine_ps{};std::array<ID3D11ClassInstance*,256> classes{};UINT class_count=256;c->PSGetShader(&engine_ps,classes.data(),&class_count);
        ID3D11DepthStencilState* dss{};UINT ref{};c->OMGetDepthStencilState(&dss,&ref);
        ID3D11BlendState* blend{};float factor[4]{};UINT mask{};c->OMGetBlendState(&blend,factor,&mask);
        targets(c,1,&rig,dsv);
        c->PSSetShader(ps.Get(),nullptr,0);c->OMSetDepthStencilState(equal.Get(),0);c->OMSetBlendState(opaque.Get(),nullptr,0xffffffff);
        {const SwapView swap(c);draw(c,a);}   // v1310
        // v1190: the same draw in the stale eye's target camera (retargeted per-instance rows), nearest wins among the replayed draws
        if((tl_target_[0] || tl_target_[1]) && trg_rtv[0] && trg_rtv[1] && trg_dsv[0] && trg_dsv[1]) {
            const auto bind=target_bind.load(std::memory_order_relaxed);const auto restore=target_restore.load(std::memory_order_relaxed);
            bool drew=false;const SliceSwap slices(c);   // v1315
            for(unsigned k=0;k<2;++k) { // v1199: one replay per hypothesis slice
                ID3D11RenderTargetView* t=trg_rtv[k].Get();
                if(tl_target_[k] && slices.bind(k,bind,restore)) {
                    targets(c,1,&t,trg_dsv[k].Get());c->PSSetShader(trg_ps.Get(),nullptr,0);c->OMSetDepthStencilState(nearest.Get(),0);
                    draw(c,a);drew=true;
                } else {target_slice_misses_[k].fetch_add(1,std::memory_order_relaxed);target_misses_frame_[k].fetch_add(1,std::memory_order_relaxed);}
            }
            if(drew && restore && !slices.on) restore(c);
            if(drew) {target_draws_.fetch_add(1,std::memory_order_relaxed);target_draws_frame_.fetch_add(1,std::memory_order_relaxed);}
            else target_misses_.fetch_add(1,std::memory_order_relaxed);
        } else if(target_on.load(std::memory_order_relaxed) && !tl_no_target_) {for(auto& m:target_misses_frame_) m.fetch_add(1,std::memory_order_relaxed);no_retarget_[tl_held_?1:0].fetch_add(1,std::memory_order_relaxed);no_retarget_frame_.fetch_add(1,std::memory_order_relaxed);note_no_retarget(a);} // a rig/held draw without its retarget (v1295: counted)
        targets(c,rtv_count,rtvs.data(),dsv); // the engine's exact set again; the rig target is unbound
        c->PSSetShader(engine_ps,class_count?classes.data():nullptr,class_count);c->OMSetDepthStencilState(dss,ref);c->OMSetBlendState(blend,factor,mask);
        if(engine_ps) engine_ps->Release();
        for(UINT i=0;i<class_count && i<classes.size();++i) if(classes[i]) classes[i]->Release();
        if(dss) dss->Release();
        if(blend) blend->Release();
        rig->Release();release_targets();
        replays_.fetch_add(1,std::memory_order_relaxed);replays_frame_.fetch_add(1,std::memory_order_relaxed);
    }
};
inline std::array<RigMask::NoRetarget,12> RigMask::no_retarget_draws_{};
inline std::array<RigMask::Entry,RigMask::slots> RigMask::table_{};
inline RigMask::Target RigMask::target_{};
inline std::array<RigMask::SkinFrame,64> RigMask::skin_log_{};
inline std::array<RigMask::PairSrc,128> RigMask::pair_src_{};
inline std::array<RigMask::Probe,32> RigMask::probes_{};
inline std::array<RigMask::Fingerprint,3> RigMask::fingerprints_{};
inline std::array<RigMask::MaskCensus,128> RigMask::mask_census_{};
inline RigMask::Guard RigMask::guard_{};
inline std::array<RigMask::Ring,3> RigMask::ring_{};
} // namespace d2vr
