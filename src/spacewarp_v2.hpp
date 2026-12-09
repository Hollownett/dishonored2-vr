#pragma once
// INTEGRATION NOTE (spacewarp v2, feature flag build/spacewarp-v2, default off)
// In dxgi_probe.cpp read the knob next to spacewarp_rig_mask_knob and set game_xr->spacewarp_v2. In GameXr add
// `bool spacewarp_v2{}; std::unique_ptr<SpacewarpV2> sw_v2_;`. In generate_spacewarp_, after `in.rig` is decided (the v1555 block) and
// before the truth / submit branches call sw_pass_->run(...), branch: when spacewarp_v2 && in.rig (v2 needs the exact rig mask; without
// it keep v1), build SpacewarpV2Params q from what is already computed for p:
//   q.source_tan=p.source_tan; q.target_tan=p.target_tan; q.m10=p.m10; q.m11=p.m11; q.m=p.m; q.c=p.c   (output_camera: head + locomotion)
//   q.jitter=stale_depth_jitter_[eye] (render texels, FSR sign; times spacewarp_depth_jitter's sign if that knob stays)
//   q.colour_camera=true; q.colour_m=p.colour_m; q.colour_tan=p.colour_tan
//   q.rest=p.rest (to_pass(motion.rest), the play-space step L, used ONLY for mask 255)
//   q.hand=p.hand; q.hand_on=p.hand_on (to_pass(motion.hand[s]) = L * hand step: locomotion is inside, not added again)
//   q.palm[s]={p.palm[s][0..2]}; q.tip[s]=p.weapon[s] b end with q.tip_on[s]=p.weapon[s][6]>0 (side choice for masked texels only)
//   q.world_to_source=p.world_to_source; q.motion_share = a CONSTANT display share (0.5 at half rate: period / (2 period)), not world_share
//   q.mover_cap=p.mover_cap; q.encode_srgb=p.encode_srgb
//   round 2: q.elbow_at[s]={elbow xyz in source camera coordinates (Si.apply(cam.elbows[s])), 1} where cam.elbow_bits has side s;
//   q.pull_push stays true (false: round-1 seed-colour holes, for A/B)
//   round 3, copied 1:1 from p after fill_body: body_on body_up body_axis legs_on leg_point leg_step leg_cap legs_local torso_on
//   torso_step torso_rho torso_pelvis_h torso_neck_h (they pick a 255 texel's step; leg_past, body_radius/floor/top/cap, torso_past_* unused)
// SpacewarpV2Inputs v{in.colour,in.depth,in.motion,in.rig,in.width,in.height}; then sw_v2_->run(context_.Get(),v,q,rtv,width_,height_)
// in place of sw_pass_->run (both the truth target and the submitted image). Nothing else (prev frame, body, legs, stereo/temporal fill)
// is read by v2. Construct sw_v2_ lazily like sw_pass_. words()/cells() captures: use cells() (seed index | FILLED, or EMPTY).
//
// Spacewarp v2: one eye's real frame forward-warped to a generated frame's camera with one motion per layer, from the rig mask alone:
//   world (mask 0): the camera only (unprojected through the source projection WITH the depth's raster jitter, reprojected by the target);
//     a mover (motion texture w >= mover_px) also by its motion texture times the caller's constant share (capped at mover_cap);
//   held 253/251: that side's rigid hand step (side = the nearer palm-to-tip segment; the mask decides ownership); arms 254/252 the same,
//     or with a drawn elbow lerp(hand step, rest step, u), u along palm -> elbow clamped 0..1 (the upper arm: the play space);
//   body 255: the play-space step. Sky (depth 0): a direction.
// Passes: Classify (each texel's layer), Edge (RIGID: its 3x3 lands as an affine patch wherever it leaves its own surface), Splat
// (InterlockedMax on 1/z then InterlockedMin on the texel index: nearest wins, deterministic; round 6: within 1-3 % a hand/arm
// beats a held part, the body, the world), Crack (round 6: a gap or a farther cell inside one surface takes that surface), Fill (jump steps 1..64: an empty cell takes
// a neighbour WORLD seed, the farthest), Pull/Push (a pyramid of the static world's colour, farthest group per texel), Resolve (per output pixel the 3x3 cells' nearest, own and
// farthest-world seeds are tried front to back: the pixel's ray at that seed's depth is moved back by the seed's layer motion into the
// source, refined twice on the source depth (bilinear on the jittered grid), and accepted only where the source shows that layer at that
// depth. Colour there is filtered (Catmull-Rom) on RIGID texels, else point-sampled from the nearest RIGID texel of that surface: the
// unjittered colour image's edge texels hold either side. Nothing accepted: the pushed pyramid, a smooth background, never a hand's).
// Ponytail: the pyramid levels are RGBA32F (~36 B per render texel over all levels); RGBA16F halves it (the CPU reference would round).
// Coordinates as spacewarp_pass.hpp (OpenXR camera axes, source camera metres, P' = r P + t). Lab: tests/spacewarp_v2_check.cpp.
// TODO: previous generated frame as a disocclusion history.
#include "spacewarp_pass.hpp"   // SpacewarpRigid, shader_cache, D3D11 headers
#include <algorithm>
#include <atomic>
#include <cmath>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

namespace d2vr {
struct SpacewarpV2Params {
    std::array<double,4> source_tan{},target_tan{};   // tan(left), tan(right), tan(up), tan(down)
    double m10{},m11{};                                // distance ahead = m11 / (depth + m10)
    std::array<double,2> jitter{};                     // depth raster jitter, render texels: texel t sampled uv (t + 0.5 - jitter) / size (y down)
    std::array<double,9> m{1,0,0,0,1,0,0,0,1};        // the target camera in source coordinates: columns = its axes (row-major)
    std::array<double,3> c{};                          // its centre
    bool colour_camera{};std::array<double,9> colour_m{1,0,0,0,1,0,0,0,1};std::array<double,4> colour_tan{};   // canted renders
    SpacewarpRigid rest{};                             // the play-space step (mask 255)
    std::array<SpacewarpRigid,2> hand{};std::array<bool,2> hand_on{};   // per-side hand steps (incl. the play space); off: rest
    std::array<std::array<double,3>,2> palm{},tip{};std::array<bool,2> tip_on{};   // side choice for masked texels
    // round 2: each drawn elbow (source camera coordinates, w 1 = on). An ARM texel (254/252) then moves by lerp(hand step, rest step, u),
    // u its place along palm -> elbow (0 at the palm, 1 at the elbow and past it: the upper arm moves with the play space). Held parts
    // (253/251) keep the hand step. Off: the arm takes the hand step.
    std::array<std::array<double,4>,2> elbow_at{};
    bool pull_push{true};
    // round 3: the player's body (mask 255), copied 1:1 from SpacewarpParams (same names and meanings; game_xr fill_body). They only pick
    // WHICH step a body texel takes, never ownership: the torso step by height (rho at the pelvis's height -> 1 at the neck's, as v1460's
    // TorsoStep), each drawn leg capsule's own step (leg_step along hip-knee, knee-heel, heel-toe), blended continuously: each capsule's
    // weight is 1 within its radius and falls smoothly to 0 at twice it, times 2^(-16 (r - rmin)) (r: distance / radius; round 4: the nearest
    // capsule's step as v1's LegStep, continuous where two are equally near); the legs' share is the largest weight, the rest the torso's.
    // legs_local: a leg step is the leg's own motion carried by the play space, rest(P + step) (capped at leg_cap); off: v1439's world
    // displacement (its part beyond the play space capped). Needs body_on (body_up, body_axis: the root at the feet). Off: the play space.
    bool body_on{};std::array<double,3> body_up{0,1,0},body_axis{};
    bool legs_on{};std::array<std::array<double,4>,8> leg_point{};std::array<std::array<double,3>,8> leg_step{};double leg_cap{.15};bool legs_local{};
    bool torso_on{};std::array<double,3> torso_step{};double torso_rho{1},torso_pelvis_h{},torso_neck_h{};   // round 2: uncovered background from a pull-push pyramid of the world's colour (off: the fill seed's own colour)
    std::array<double,9> world_to_source{1,0,0,0,1,0,0,0,1};   // rows: the source camera's axes in the world (motion xyz -> source)
    double motion_share{};                             // CONSTANT share of the motion texture's span (0: movers stay)
    double mover_px{3},mover_cap{.03};                 // mover flag threshold (motion w, px); displacement cap (m, 0: none)
    bool sharp{true};                                  // Catmull-Rom colour resample (v1429), else bilinear
    bool encode_srgb{};                                // the target stores sRGB values in a UNORM format
    // v1600 glass vote: what is seen THROUGH clear glass moves with the wall, not the glass. Per glass texel a temporal vote against this eye's
    // previous real frame (colour, SpacewarpV2Inputs::prev_colour) tells "colour fixed on the glass" from "colour of the wall behind"; the
    // latter is resampled through the raw depth. prev_world: this source's camera coordinates -> the previous source's (as SpacewarpParams),
    // prev_colour_m/_tan: the previous frame's colour camera. Off, or no previous colour / glass layer: v1598 exactly.
    // 2026-12-04 (v1603): glass_strips (needs glass_vote): (1) GlassVote also writes a per-16x16-tile tint T = G / W (G the colour of the THROUGH texels, W of the
    // glass-free STILL texels of the tile); (2) LEADING strip: a pixel inside the moved glass whose raw (wall) point was seen directly in the source (outside
    // the glass) shows that wall colour times T; (3) TRAILING strip: a wall pixel the glass just left, whose wall point was seen through the glass, shows the
    // source colour / T (Resolve's TrailColour); (4) the vote's speckle stabiliser (a weak 2:1 vote counts with 5 of 8 strong neighbours, a strong one with 2).
    // Off: v1602 exactly (bit for bit).
    bool glass_strips{true};
    // 2026-12-05 (v1603, user: ghosting in a CARRIED bottle): a carried bottle's translucent texels (mask 253, side 0, glass in front of the raw depth) move with their hand,
    // so the vote ran nowhere on them and what is seen THROUGH the bottle rode with the hand: a 45 Hz double image inside it. held_glass_vote gives them the same vote:
    // their glass hypothesis rides the hand into the previous real frame (prev_hand: this source's camera -> the previous frame's camera for a point carried with that
    // hand, as SpacewarpParams::prev_hand), the wall hypothesis stays the world's. THROUGH texels of a hand layer then resample through the raw depth. Off, or a hand
    // without prev_hand_on: v1602 exactly (bit for bit).
    bool held_glass_vote{true};std::array<SpacewarpRigid,2> prev_hand{};std::array<bool,2> prev_hand_on{};
    bool glass_vote{};SpacewarpRigid prev_world{};std::array<double,9> prev_colour_m{1,0,0,0,1,0,0,0,1};std::array<double,4> prev_colour_tan{};
    // 2026-12-04 the drawn skeletons (the caller sets these only when EVERY drawn hand has one; all false = v1600 exactly). hand_joint: per hand
    // the wrist, then thumb/index/medium/ring/pinky x 3 joints, source camera; a joint at the origin is missing. BoneDist(side,P) = the nearest
    // bone's distance less its radius (palm: wrist -> each digit's first joint 2.8 cm, thumb 2; fingers 1.5; forearm wrist -> drawn elbow 4).
    // skel_side: an ARM texel is sided by the smaller BoneDist (tie: hand 0), not the palm -> elbow segment. skel_fill: a rig seed also fills (up
    // to step 16) where the other side's rig is not clearly behind and the seed hand's capsules cover the point. skel_wrist: the arm blend's u
    // runs from the wrist (the hand, heel and fingers whole take the hand step), not the palm point.
    std::array<std::array<std::array<double,3>,16>,2> hand_joint{};bool skel_side{},skel_fill{},skel_wrist{};
    // 2026-12-04 (v1602): self-occlusion inside ONE side's rig (a finger over the palm, a hand over its sleeve, fingers over a held handle).
    // (A) Fill's skeleton bit takes the occluder from either side (a held handle: 3 cm of bone distance); (B) Resolve: where the hand
    // hypothesis lands on a nearer part of the same rig, the pixel shows that part (the rig as one rigid image), not the wall. Off: as before.
    bool self_occlusion{true};
    bool skel_hole{true};   // 2026-12-05 (v1603): the HandHole pass (build/spacewarp-no-v2-skeleton-hole): an EMPTY cell where a hand's capsules were hidden in the source takes that hand's own seed (needs the skeleton block)
    bool rig_background{false};   // 2026-12-05 (trail, Fable 5.2 design; user: a hand over a hand or a held weapon fills the hole from the world, not from the rig behind it): Fill's Hidden bit 2, needs both hands drawn, no skeleton
    bool body_fill{true};   // 2026-12-06 (H3, user: a hand over my body leaves lines): Fill takes a BODY seed over a world one where body seeds are the majority of a cell's rank-1 neighbours; Resolve then uses the body pyramid (build/spacewarp-no-body-fill)
    bool skel_box{true};   // 2026-12-05 (review): false = no culling box (the lab asserts the box changes no pixel)
};
struct SpacewarpV2Inputs {
    ID3D11ShaderResourceView* colour{};   // linear-light view of the source eye image
    ID3D11ShaderResourceView* depth{};    // R32_FLOAT reverse-Z, render rectangle at the top left
    ID3D11ShaderResourceView* motion{};   // optional RGBA16F (eye_motion_pass.hpp): xyz world metres, w object motion px
    ID3D11ShaderResourceView* rig{};      // R8_UINT rig mask (rig_mask.hpp), required for hands to move
    unsigned width{},height{};
    // optional R32_FLOAT, the depth's size: the reverse-Z depth of the nearest translucent surface (glass: it writes no depth) in front of the
    // opaque one, 0 where none. Each texel then moves at max(depth, glass): the glass's own place, not the wall's behind it. Null: no pass.
    ID3D11ShaderResourceView* glass{};
    // 2026-12-03 (user: a sword crossing the other hand's weapon tears, a thin background line): optional R8_UINT, the rig mask's size: 1/2 =
    // a held (253) texel drawn for hand 0/1 (rig_mask.hpp mark_held_side), 0 unknown. A known texel takes its own hand's step; unknown (or
    // null) keeps the geometric side (the nearer palm-to-tip segment), which is ambiguous where two held things cross.
    ID3D11ShaderResourceView* side{};
    ID3D11ShaderResourceView* prev_colour{};   // v1600: optional, this eye's previous real frame's colour (linear-light view), for the glass vote
};
struct SpacewarpV2Constants {
    float src_tan[4],dst_tan[4],col_tan[4],grid[4],terms[4],jit[4];   // terms: m10, m11, share, mover_px; jit: xy, mover_cap, sharp
    float M[3][4],C[4],CM[3][4],W2S[3][4];
    float H0[3][4],H1[3][4],RR[3][4],I0[3][4],I1[3][4],IR[3][4];      // steps and their inverses
    float palm0[4],palm1[4],tip0[4],tip1[4],elb0[4],elb1[4];          // w: on
    std::uint32_t flags[4];                                           // x pull-push, y motion, z rig, w encode sRGB
    float out[4];
    std::uint32_t step[4];                                            // x: fill step
    float body_up[4],body_axis[4],torso[4],torso_lean[4],legs[4];     // round 3: up (w on), root, torso step (w on), rho/pelvis/neck, on/local/cap
    float leg_p[8][4],leg_d[8][4];                                    //   leg points (w radius), their steps
    float PW[3][4],PCM[3][4],pcol_tan[4],vote[4];                     // v1600 glass vote: previous source rigid, previous colour camera; vote.x on, .y self-occlusion, .z strips (v1603)
    float joint[32][4],skel[4];                                       // 2026-12-04: skeleton joints (w 1: present), skel: x side, y fill, z wrist
    float skel_box[2][4];                                             // v1602: per side the target-grid uv box (x0,y0,x1,y1) where that side's rig can lie (Hidden's bit 1)
    float PH[6][4];                                                   // v1603 held glass vote: per hand (0, 1) the previous-frame rigid for a point riding it; vote.w: bit 0/1 hand 0/1 on
    float skel_ball[2][4];                                            // 2026-12-05 HandHole: per side a source-space sphere (xyz, radius) round the wrist and the digit joints (+ 3 cm)
    float trail[4];                                                   // 2026-12-05 (trail): x 1 = Hidden's bit 2 on (both hands drawn)
    float hole_occ[2][4];                                             // 2026-12-05 HandHole, CPU only (past the HLSL cbuffer): per side the target box of the hand WITHOUT its forearm (what can cover the other hand)
};
static_assert(sizeof(SpacewarpV2Constants)%16==0,"constant buffer size");
inline constexpr std::uint32_t sw2_fill_max=64;   // fill steps 1, 2, 4 .. 64: holes up to 127 cells
inline constexpr std::uint32_t sw2_rig_fill_max_step=4;   // 2026-12-02: a rig seed may fill only at steps 1, 2, 4 (reach 7 cells; the HLSL Fill repeats the 4)
inline constexpr std::uint32_t sw2_rig_skel_fill_max_step=16;   // 2026-12-04: a skeleton-confirmed seed (skel_fill) up to step 16 (HLSL Fill repeats the 16)

// 2026-12-05 HandHole's dispatch rect (cells x0,y0,x1,y1; origin and size multiples of 8, clipped to the grid), shared with the CPU mirror. A hover hole is a cell of side s's own box that the OTHER hand covered
// in the source: that hand sat within its own target box moved back by at most one frame's motion, so the pass runs on box_s intersect (box_other grown by 5 % of the view: a hand sweeps about
// 6 deg a frame at the fastest; the lab's hover scenes overlap outright). Both sides need a skeleton box; no overlap (or one hand): no dispatch, bit for bit today's image.
inline bool sw2_hole_rect(const SpacewarpV2Constants& k,unsigned w,unsigned h,int* r) {
    if(!(k.skel[3]>0)) return false;
    constexpr double m=.05;double x0=1e30,y0=1e30,x1=-1e30,y1=-1e30;
    for(int s=0;s<2;++s) {
        if(k.joint[0][3]<=0 || k.joint[16][3]<=0) return false;
        const float* a=k.skel_box[s];const float* o=k.hole_occ[1-s];
        const double ax0=std::max<double>(a[0],-1),ay0=std::max<double>(a[1],-1),ax1=std::min<double>(a[2],2),ay1=std::min<double>(a[3],2);
        const double bx0=std::max<double>(o[0],-1)-m,by0=std::max<double>(o[1],-1)-m,bx1=std::min<double>(o[2],2)+m,by1=std::min<double>(o[3],2)+m;
        const double ix0=std::max(ax0,bx0),iy0=std::max(ay0,by0),ix1=std::min(ax1,bx1),iy1=std::min(ay1,by1);
        if(ix0<=ix1 && iy0<=iy1) {x0=std::min(x0,ix0);y0=std::min(y0,iy0);x1=std::max(x1,ix1);y1=std::max(y1,iy1);}
    }
    if(!(x0<=x1 && y0<=y1)) return false;
    const int ix0=static_cast<int>(std::max(0.,std::floor(x0*w)))&~7,iy0=static_cast<int>(std::max(0.,std::floor(y0*h)))&~7;
    int ix1=static_cast<int>(std::min<double>(w,std::ceil(std::min(x1,1.)*w))),iy1=static_cast<int>(std::min<double>(h,std::ceil(std::min(y1,1.)*h)));
    if(ix1<=ix0 || iy1<=iy0) return false;
    ix1=std::min<int>(static_cast<int>(w),ix0+(ix1-ix0+7)/8*8);iy1=std::min<int>(static_cast<int>(h),iy0+(iy1-iy0+7)/8*8);
    r[0]=ix0;r[1]=iy0;r[2]=ix1;r[3]=iy1;return true;
}

inline SpacewarpV2Constants spacewarp_v2_constants(const SpacewarpV2Params& p,unsigned w,unsigned h,bool motion,bool rig,unsigned ow,unsigned oh) {
    SpacewarpV2Constants k{};
    const auto f4=[](float* o,double a,double b,double c,double d) {o[0]=static_cast<float>(a);o[1]=static_cast<float>(b);o[2]=static_cast<float>(c);o[3]=static_cast<float>(d);};
    const auto rows=[&](float (*o)[4],const SpacewarpRigid& r) {for(int i=0;i<3;++i) f4(o[i],r.r[i*3],r.r[i*3+1],r.r[i*3+2],r.t[i]);};
    const auto inv=[](const SpacewarpRigid& r) {
        SpacewarpRigid q;for(int i=0;i<3;++i) for(int j=0;j<3;++j) q.r[i*3+j]=r.r[j*3+i];
        for(int i=0;i<3;++i) q.t[i]=-(q.r[i*3]*r.t[0]+q.r[i*3+1]*r.t[1]+q.r[i*3+2]*r.t[2]);
        return q;
    };
    f4(k.src_tan,p.source_tan[0],p.source_tan[1],p.source_tan[2],p.source_tan[3]);f4(k.dst_tan,p.target_tan[0],p.target_tan[1],p.target_tan[2],p.target_tan[3]);
    const auto& ct=p.colour_camera?p.colour_tan:p.source_tan;f4(k.col_tan,ct[0],ct[1],ct[2],ct[3]);
    f4(k.grid,w,h,1.0/w,1.0/h);f4(k.terms,p.m10,p.m11,p.motion_share,p.mover_px);f4(k.jit,p.jitter[0],p.jitter[1],p.mover_cap,p.sharp?1:0);
    const std::array<double,9> I{1,0,0,0,1,0,0,0,1};const auto& cm=p.colour_camera?p.colour_m:I;
    for(int i=0;i<3;++i) {f4(k.M[i],p.m[i*3],p.m[i*3+1],p.m[i*3+2],0);f4(k.CM[i],cm[i*3],cm[i*3+1],cm[i*3+2],0);
                          f4(k.W2S[i],p.world_to_source[i*3],p.world_to_source[i*3+1],p.world_to_source[i*3+2],0);}
    f4(k.C,p.c[0],p.c[1],p.c[2],0);
    const SpacewarpRigid h0=p.hand_on[0]?p.hand[0]:p.rest,h1=p.hand_on[1]?p.hand[1]:p.rest;
    rows(k.H0,h0);rows(k.H1,h1);rows(k.RR,p.rest);rows(k.I0,inv(h0));rows(k.I1,inv(h1));rows(k.IR,inv(p.rest));
    f4(k.palm0,p.palm[0][0],p.palm[0][1],p.palm[0][2],p.hand_on[0]?1:0);f4(k.palm1,p.palm[1][0],p.palm[1][1],p.palm[1][2],p.hand_on[1]?1:0);
    f4(k.tip0,p.tip[0][0],p.tip[0][1],p.tip[0][2],p.tip_on[0]?1:0);f4(k.tip1,p.tip[1][0],p.tip[1][1],p.tip[1][2],p.tip_on[1]?1:0);
    f4(k.elb0,p.elbow_at[0][0],p.elbow_at[0][1],p.elbow_at[0][2],p.hand_on[0] && p.elbow_at[0][3]>0?1:0);
    f4(k.elb1,p.elbow_at[1][0],p.elbow_at[1][1],p.elbow_at[1][2],p.hand_on[1] && p.elbow_at[1][3]>0?1:0);
    k.flags[0]=p.pull_push?1u:0u;k.flags[1]=motion?1u:0u;k.flags[2]=rig?1u:0u;k.flags[3]=p.encode_srgb?1u:0u;
    f4(k.out,ow,oh,1.0/ow,1.0/oh);k.step[0]=1;k.vote[1]=p.self_occlusion?1.f:0.f;k.vote[2]=p.glass_strips?1.f:0.f;   // v1602: vote.y self-occlusion; v1603: vote.z strips (run() clears it without the vote)
    if(p.body_on && (p.torso_on || p.legs_on)) {
        f4(k.body_up,p.body_up[0],p.body_up[1],p.body_up[2],1);f4(k.body_axis,p.body_axis[0],p.body_axis[1],p.body_axis[2],0);
        if(p.torso_on) {f4(k.torso,p.torso_step[0],p.torso_step[1],p.torso_step[2],1);f4(k.torso_lean,p.torso_rho,p.torso_pelvis_h,p.torso_neck_h,0);}
        if(p.legs_on) {f4(k.legs,1,p.legs_local?1:0,p.leg_cap,0);
            for(int i=0;i<8;++i) {f4(k.leg_p[i],p.leg_point[i][0],p.leg_point[i][1],p.leg_point[i][2],p.leg_point[i][3]);f4(k.leg_d[i],p.leg_step[i][0],p.leg_step[i][1],p.leg_step[i][2],0);}}
    }
    f4(k.trail,p.rig_background && p.hand_on[0] && p.hand_on[1]?1:0,p.body_fill?1:0,0,0);   // 2026-12-05 (trail): outside the skeleton block, no bones needed
    if(p.skel_side || p.skel_fill || p.skel_wrist) {   // 2026-12-04
        for(int s=0;s<2;++s) for(int j=0;j<16;++j) {const auto& x=p.hand_joint[s][j];const bool on=x[0]*x[0]+x[1]*x[1]+x[2]*x[2]>=1e-8;f4(k.joint[s*16+j],on?x[0]:0,on?x[1]:0,on?x[2]:0,on?1:0);}
        f4(k.skel,p.skel_side?1:0,p.skel_fill?1:0,p.skel_wrist?1:0,p.skel_hole?1:0);   // .w (2026-12-05): HandHole
        for(int s=0;s<2;++s) {   // HandHole's pre-reject: the sphere round the wrist and digit joints
            double c[3]{},n=0;for(int j=0;j<16;++j) if(k.joint[s*16+j][3]>0) {for(int a=0;a<3;++a) c[a]+=k.joint[s*16+j][a];n+=1;}
            double r=0;if(n>0) {for(int a=0;a<3;++a) c[a]/=n;for(int j=0;j<16;++j) if(k.joint[s*16+j][3]>0) r=std::max(r,std::sqrt(std::pow(k.joint[s*16+j][0]-c[0],2)+std::pow(k.joint[s*16+j][1]-c[1],2)+std::pow(k.joint[s*16+j][2]-c[2],2)));r+=.028-.008;}
            f4(k.skel_ball[s],c[0],c[1],c[2],r);
        }
        // v1602: where side s's rig can show in the TARGET uv: Hidden's bit 1 needs BoneDist(seed side, Qt) <= 5 mm (3 cm held), Qt on the SEED's own side's bones, and the box is
        // tested at the hole cell's uv (p): outside it the shader skips the test. 2026-12-05 (v1603 perf): only the target projections of BoneDist's capsules (the source ones and
        // the weapon tip were never used), each point padded by the exact perspective bound r sqrt(1 + tan^2) / (d - r) per axis (r = the capsule's radius + the 3 cm held slack:
        // 6 cm digits and palm, 7 cm forearm) plus 2 texels; a point nearer than r (or behind the camera): the whole image. An ARM texel moves by lerp(hand step, rest step, u) (u
        // along wrist -> elbow): the forearm's target lies between wrist@hand and elbow@rest, so the segments wrist/elbow x hand/rest are clipped at target depth .12 m and
        // grown, and the wrist and palm at the rest step too. Hidden skips the box for seeds nearer than .19 m (the clipped part; review: a held seed, r 7 cm, pr 1.02, can test against the clipped part up to Z = .186).
        for(int s=0;s<2;++s) {
            const SpacewarpRigid& hs=p.hand_on[s]?p.hand[s]:p.rest;
            double bx0=1e9,by0=1e9,bx1=-1e9,by1=-1e9,hx0=1e9,hy0=1e9,hx1=-1e9,hy1=-1e9;bool any=false,full=false,fore=false,hfull=false;
            const auto target=[&](const std::array<double,3>& P,const SpacewarpRigid& step) {   // the target camera's coordinates of P moved by `step`
                const double X[3]{step.r[0]*P[0]+step.r[1]*P[1]+step.r[2]*P[2]+step.t[0]-p.c[0],step.r[3]*P[0]+step.r[4]*P[1]+step.r[5]*P[2]+step.t[1]-p.c[1],step.r[6]*P[0]+step.r[7]*P[1]+step.r[8]*P[2]+step.t[2]-p.c[2]};
                return std::array<double,3>{p.m[0]*X[0]+p.m[3]*X[1]+p.m[6]*X[2],p.m[1]*X[0]+p.m[4]*X[1]+p.m[7]*X[2],p.m[2]*X[0]+p.m[5]*X[1]+p.m[8]*X[2]};   // MulMT
            };
            const auto grow=[&](const std::array<double,3>& q,double r) {
                const double d=-q[2];
                if(!(d>r)) {full=true;if(!fore) hfull=true;return;}
                const auto& t=p.target_tan;const double wx=t[1]-t[0],wy=t[3]-t[2],ax=q[0]/d,ay=q[1]/d,ux=(ax-t[0])/wx,uy=(ay-t[2])/wy;
                const double px=r*std::sqrt(1+ax*ax)/(d-r)/std::abs(wx)+2.0/w,py=r*std::sqrt(1+ay*ay)/(d-r)/std::abs(wy)+2.0/h;
                bx0=std::min(bx0,ux-px);bx1=std::max(bx1,ux+px);by0=std::min(by0,uy-py);by1=std::max(by1,uy+py);any=true;
                if(!fore) {hx0=std::min(hx0,ux-px);hx1=std::max(hx1,ux+px);hy0=std::min(hy0,uy-py);hy1=std::max(hy1,uy+py);}
            };
            const auto segment=[&](std::array<double,3> a,std::array<double,3> b) {   // clipped at target depth .12 m, grown at the forearm's radius
                const double da=-a[2],db=-b[2];if(da<.12 && db<.12) return;fore=true;struct Off {bool& f;~Off() {f=false;}} off{fore};
                if(da<.12) for(int i=0;i<3;++i) a[static_cast<std::size_t>(i)]+=(b[static_cast<std::size_t>(i)]-a[static_cast<std::size_t>(i)])*((.12-da)/(db-da));
                else if(db<.12) for(int i=0;i<3;++i) b[static_cast<std::size_t>(i)]+=(a[static_cast<std::size_t>(i)]-b[static_cast<std::size_t>(i)])*((.12-db)/(da-db));
                grow(a,.07);grow(b,.07);
            };
            for(int j=1;j<16;++j) if(k.joint[s*16+j][3]>0) grow(target(p.hand_joint[s][static_cast<std::size_t>(j)],hs),.06);
            if(k.joint[s*16][3]>0) {
                const auto& w0=p.hand_joint[s][0];grow(target(w0,hs),.06);
                if(p.hand_on[s]) {
                    grow(target(w0,p.rest),.06);grow(target(p.palm[s],p.rest),.06);
                    if(p.elbow_at[s][3]>0) {
                        const std::array<double,3> e{p.elbow_at[s][0],p.elbow_at[s][1],p.elbow_at[s][2]};
                        segment(target(w0,hs),target(e,hs));segment(target(w0,hs),target(e,p.rest));segment(target(w0,p.rest),target(e,p.rest));
                        segment(target(e,hs),target(e,p.rest));segment(target(w0,p.rest),target(e,hs));   // 2026-12-05 review: the other two edges of the forearm's hull (clipping 3 of the 6 missed rule lines crossing the plane)
                    }
                }
            }
            if(k.joint[s*16][3]<=0) {bx0=by0=1e9;bx1=by1=-1e9;}   // v1602 review: no wrist, BoneDist is 1e9, bit 1 never holds: an empty box
            else if(!any || full || !p.skel_box) {bx0=by0=-1e9;bx1=by1=1e9;}   // (skel_box false: the whole image, the lab's no-box reference)
            f4(k.skel_box[s],bx0,by0,bx1,by1);
            if(hfull) {hx0=hy0=-1e9;hx1=hy1=1e9;}   // (a hand point nearer than its radius: the whole image, as the box)
            f4(k.hole_occ[s],hx0,hy0,hx1,hy1);
        }
    }
    if(p.glass_vote) {   // v1600 (the caller sets vote[0] only when the glass layer and the previous colour are there)
        for(int i=0;i<3;++i) {f4(k.PW[i],p.prev_world.r[i*3],p.prev_world.r[i*3+1],p.prev_world.r[i*3+2],p.prev_world.t[i]);
                              f4(k.PCM[i],p.prev_colour_m[i*3],p.prev_colour_m[i*3+1],p.prev_colour_m[i*3+2],0);}
        f4(k.pcol_tan,p.prev_colour_tan[0],p.prev_colour_tan[1],p.prev_colour_tan[2],p.prev_colour_tan[3]);
        unsigned hb=0;   // v1603: the held glass vote's hands
        if(p.held_glass_vote) for(int s=0;s<2;++s) if(p.prev_hand_on[s]) {
            hb|=1u<<s;for(int i=0;i<3;++i) f4(k.PH[s*3+i],p.prev_hand[s].r[i*3],p.prev_hand[s].r[i*3+1],p.prev_hand[s].r[i*3+2],p.prev_hand[s].t[i]);
        }
        k.vote[3]=static_cast<float>(hb);
    }
    {int r[4];if(!sw2_hole_rect(k,w,h,r)) k.skel[3]=0;else {k.step[2]=static_cast<std::uint32_t>(r[0]);k.step[3]=static_cast<std::uint32_t>(r[1]);}}   // 2026-12-05: the pass runs (and Hidden's tighter bound applies) only where the two hands' boxes meet
    return k;
}

class SpacewarpV2 {
public:
    explicit SpacewarpV2(ID3D11Device* device);
    static const std::string& shader_source();
    // v1602: D3DCompile of every entry into the shader cache, off the render thread (Fill + Resolve took 70-90 s: the game froze at the
    // first generated frame after each shader change). Once per process; a second caller waits for the first. warm_done(): it has finished.
    static void warm_cache() noexcept;
    static bool warm_done() noexcept {return warm_flag_().load();}
    static std::atomic<bool>& warm_flag_() noexcept {static std::atomic<bool> f{false};return f;}
    // Draws the generated image into `target` (out_width x out_height). false: bad inputs or a resource could not be made.
    bool run(ID3D11DeviceContext* c,const SpacewarpV2Inputs& in,const SpacewarpV2Params& p,ID3D11RenderTargetView* target,unsigned out_width,unsigned out_height);
    ID3D11Texture2D* words() const {return word_[1].t.Get();}   // bench only (tests/swcost_bench.inc): each texel's word (layer, RIGID, THROUGH) after the last run
    ID3D11Texture2D* cells() const {return index_[last_side_].t.Get();}   // seed index | FILLED (bit 31), or EMPTY
    std::uint64_t passes{},votes{},holes{};   // votes: runs where the glass vote ran (v1600); holes: runs where HandHole dispatched (2026-12-05)
    void (*mark)(void*,const char*){};void* mark_ctx{};   // bench only (tests/swcost_bench.inc): called after each stage
private:
    template<class T> using Ptr=Microsoft::WRL::ComPtr<T>;
    struct Grid {Ptr<ID3D11Texture2D> t;Ptr<ID3D11UnorderedAccessView> u;Ptr<ID3D11ShaderResourceView> s;};
    bool grids_(unsigned w,unsigned h);
    Ptr<ID3D11Device> device_;
    Ptr<ID3D11ComputeShader> merge_,merge_vote_,classify_,edge_,vote_,tile_list_,splat_depth_,splat_index_,crack_,coarse_pass_,fill_,hole_,pull0_,pull_,push_;Ptr<ID3D11VertexShader> vs_;Ptr<ID3D11PixelShader> resolve_;
    Ptr<ID3D11Buffer> constants_;Ptr<ID3D11SamplerState> linear_;
    std::array<Grid,2> depth_,index_,word_;Grid merged_,coarse_,tint_;   // tint_ (v1603): RGBA16F per 16x16 tile, rgb the glass's tint, a 1 valid
    
    Ptr<ID3D11Buffer> vote_buf_,vote_args_;   // vote_args_: immutable {0,1,1}, copied over vote_buf_'s indirect args each run
    Ptr<ID3D11UnorderedAccessView> vote_u_;Ptr<ID3D11ShaderResourceView> vote_s_;
    unsigned grid_w_{},grid_h_{};int last_side_{};   // word_: [0] layers, [1] words
    struct Level {Grid pull,z,pushed,pull_b,pushed_b;unsigned w{},h{};};std::vector<Level> levels_;   // round 5: _b the body group   // round 2: pull-push levels 1.. (half the grid, then halves)
};

inline const std::string& SpacewarpV2::shader_source() {static const std::string text=R"HLSL(
cbuffer V2 : register(b0) {
    float4 srcTan; float4 dstTan; float4 colTan; float4 grid; float4 terms; float4 jit;
    float4 M[3]; float4 C; float4 CM[3]; float4 W2S[3];
    float4 H0[3]; float4 H1[3]; float4 RR[3]; float4 I0[3]; float4 I1[3]; float4 IR[3];
    float4 palm0; float4 palm1; float4 tip0; float4 tip1; float4 elb0; float4 elb1;
    uint4 flags; float4 outSize; uint4 step;
    float4 bodyUp; float4 bodyAxis; float4 torso; float4 torsoLean; float4 legs; float4 legP[8]; float4 legD[8];
    float4 PW[3]; float4 PCM[3]; float4 pcolTan; float4 vote;   // v1600 glass vote
    float4 joint[32]; float4 skel;   // 2026-12-04: skeleton joints (w present), skel: x side, y fill, z wrist
    float4 skelBox[2];               // v1602: per side the uv box (x0,y0,x1,y1) of its rig, source and target projections
    float4 PH[6];                    // v1603 held glass vote: hand 0's then hand 1's previous rigid (3 rows each); vote.w the hands' on-bits
    float4 skelBall[2];              // 2026-12-05 HandHole: per side the sphere round the wrist and digit joints (source space, w the radius)
    float4 rigTrail;                 // 2026-12-05 (trail): x 1 = Hidden's bit 2 (both hands drawn)
};
Texture2D<float> depthTex : register(t0);
Texture2D<float4> motionTex : register(t1);
Texture2D<uint> rigTex : register(t2);
Texture2D<float4> colourTex : register(t3);
Texture2D<uint> depthIn : register(t4);
Texture2D<uint> indexIn : register(t5);
Texture2D<uint> wordTex : register(t6);    // each texel's word (Edge): bits 0-3 its layer, bit 4 RIGID (round 7)
Texture2D<uint> layerTex : register(t7);   // Classify's layers (Edge's input)
Texture2D<float4> pyrIn : register(t8);    // pull-push: the finer level (rgb, weight)
Texture2D<float2> zIn : register(t9);      //   its target distance (x world, y body)
Texture2D<float4> coarseIn : register(t10);//   the coarser level's pushed colour (Resolve: level 1)
Texture2D<float4> pyrInB : register(t11);  // round 5: the body group's finer level
Texture2D<float4> coarseInB : register(t12);//  and its coarser pushed level
Texture2D<float> glassTex : register(t13); // optional: the nearest translucent surface's depth in front of the opaque one (0 none)
Texture2D<uint> sideTex : register(t14);  // optional: a held texel's own hand + 1 (0 unknown)
Texture2D<float> rawTex : register(t15);  // v1600: the raw (opaque) depth, depthTex being max(raw, glass) after Merge
Texture2D<float4> prevColour : register(t16); // v1600: this eye's previous real frame's colour (glass vote)
ByteAddressBuffer voteList : register(t18);   // v1602: the 16x16 tiles holding a glass texel (GlassVote's DispatchIndirect maps its group through it)
Texture2D<float4> tintTex : register(t19); // v1603: GlassVote's per-16x16-tile glass tint (rgb), a 1 valid
Texture2D<uint> coarseDepth : register(t17); // v1602: per 4x4 cells the largest splat depth bits (Crack's early-out)
RWTexture2D<float> mergedOut : register(u6);//  Merge: max(depth, glass), bound as depthTex for every later pass
RWTexture2D<float4> pyrOut : register(u3);
RWTexture2D<float2> zOut : register(u4);
RWTexture2D<float4> pyrOutB : register(u5);
SamplerState linearClamp : register(s0);
RWTexture2D<uint> depthOut : register(u0);
RWTexture2D<uint> indexOut : register(u1);
RWTexture2D<uint> wordOut : register(u2);
RWTexture2D<uint> coarseOut : register(u7);
RWByteAddressBuffer voteBuf : register(u7);   // Merge only: [0..2] indirect dispatch args {tiles,1,1}, [16+4i] tile ids
static const uint EMPTY=0xffffffffu, FILLED=0x80000000u, INDEX=0x7fffffffu;
static const uint STILL=0u, MOVER=1u, HAND0=2u, HAND1=3u, BODY=4u, ARM0=5u, ARM1=6u, SKY=7u, ITEM=8u, RIGID=16u, THROUGH=32u, LAYER=15u;
static const int2 DIRS[8]={int2(1,0),int2(-1,0),int2(0,1),int2(0,-1),int2(1,1),int2(-1,-1),int2(1,-1),int2(-1,1)};

float Ahead(float d) {return terms.y/(d+terms.x);}
float Z(uint bits) {return bits>1u?1/asfloat(bits):1e30;}   // a grid cell's target distance (sky: far)
float3 Ray(float4 t,float2 uv) {return float3(t.x+uv.x*(t.y-t.x),t.z+uv.y*(t.w-t.z),-1);}
float3 MulM(float3 v) {return float3(dot(M[0].xyz,v),dot(M[1].xyz,v),dot(M[2].xyz,v));}
float3 MulMT(float3 v) {return M[0].xyz*v.x+M[1].xyz*v.y+M[2].xyz*v.z;}
float3 MulCT(float3 v) {return CM[0].xyz*v.x+CM[1].xyz*v.y+CM[2].xyz*v.z;}
float3 Rigid3(float4 a,float4 b,float4 c,float3 p) {return float3(dot(a.xyz,p)+a.w,dot(b.xyz,p)+b.w,dot(c.xyz,p)+c.w);}
#define Rigid(R,p) Rigid3(R[0],R[1],R[2],p)   // (2026-12-05: an array parameter made fxc fail with X4000 inside the Fill / Resolve loops)
bool ToImage(float4 t,float3 q,out float2 uv) {
    uv=0; if(!(q.z< -1e-6)) return false;
    const float2 a=q.xy/-q.z; uv=float2((a.x-t.x)/(t.y-t.x),(a.y-t.z)/(t.w-t.z)); return all(abs(uv)<1e6);
}
bool Inside(float2 s) {return all(s>=0) && all(s<1);}
float2 TexelUv(uint2 t) {return (float2(t)+.5-jit.xy)*grid.zw;}   // where depth texel t sampled the source view
float3 SourcePoint(uint2 t) {return Ray(srcTan,TexelUv(t))*Ahead(depthTex[t]);}
uint2 Unpack(uint i) {i&=INDEX; return uint2(i%uint(grid.x),i/uint(grid.x));}
uint2 Nearest(float2 s) {return uint2(clamp(int2(floor(s*grid.xy+jit.xy)),int2(0,0),int2(grid.xy)-1));}
float SegDist(float3 p,float3 a,float3 b) {const float3 ab=b-a; const float u=saturate(dot(p-a,ab)/max(dot(ab,ab),1e-12)); return distance(p,a+u*ab);}
// the mask says "the player's arm or held thing"; only WHICH side comes from the palms (the nearer palm-to-tip segment)
// 2026-12-03 (user: the line still shows "pointing the sword into my sleeve"): an ARM texel is sided by the arms (palm -> drawn elbow), a
// held one by the held things (palm -> weapon tip): a blade lying on the other sleeve claimed that sleeve's texels for its own hand.
// 2026-12-03 (user: the line on the fingers when a hand meets the other hand): an arm's segment runs past the palm to the fingertips (9 cm
// along elbow -> palm): fingers reaching to the other palm were nearer that palm than their own.
float3 Fingers(float3 palm,float4 elb) {const float3 d=palm-elb.xyz;const float l=length(d);return elb.w>0 && l>1e-4?palm+d*(.09/l):palm;}
// 2026-12-04: the nearest bone of a hand's skeleton (SpacewarpV2Params::hand_joint): distance less the bone's radius, 1e9 without a wrist
float BoneDist(uint side,float3 P) {
    const uint b=side*16; const float3 w=joint[b].xyz; if(joint[b].w<=0) return 1e9;
    float best=1e9;
    [unroll] for(int f=0;f<5;++f) {
        float3 a=w;
        [unroll] for(int k=0;k<3;++k) {
            const float4 c=joint[b+1+3*f+k]; if(c.w<=0) break;
            best=min(best,SegDist(P,a,c.xyz)-(k==0?(f==0?.02:.028):.015)); a=c.xyz;
        }
    }
    const float4 el=side==0?elb0:elb1; if(el.w>0) best=min(best,SegDist(P,w,el.xyz)-.04);
    return best;
}
uint HandSide(float3 P,bool arm) {
    const bool on0=palm0.w>0,on1=palm1.w>0;
    if(arm && skel.x>0 && on0 && on1 && joint[0].w>0 && joint[16].w>0) return BoneDist(0,P)<=BoneDist(1,P)?HAND0:HAND1;   // 2026-12-04
    const float3 a0=arm?Fingers(palm0.xyz,elb0):palm0.xyz,a1=arm?Fingers(palm1.xyz,elb1):palm1.xyz;
    const float3 e0=arm?(elb0.w>0?elb0.xyz:palm0.xyz):(tip0.w>0?tip0.xyz:palm0.xyz),e1=arm?(elb1.w>0?elb1.xyz:palm1.xyz):(tip1.w>0?tip1.xyz:palm1.xyz);
    if(on0 && on1) return SegDist(P,a0,e0)<=SegDist(P,a1,e1)?HAND0:HAND1;
    if(on0) return HAND0;
    if(on1) return HAND1;
    return BODY;
}
// 2026-12-02 (user, VD: "a thin white line" with a sword close to the hand): the rig mask's depth-epsilon test misses silhouette texels; such a
// rim stayed with the world while the arm or held thing moved: a thin line of it left behind. A texel the mask left out takes the value of a
// neighbour (8) that is a hand, arm or held texel at its depth (5 % + 1 cm): the rig's own rim, never a surface behind it.
// sd: the texel's own hand + 1 (sideTex), a rim texel's from the first held neighbour that knows its hand
uint RigAt(uint2 t,out uint sd) {
    const uint k=rigTex[t]; sd=sideTex[t]; if(k!=0u || depthTex[t]<=1e-7) return k;
    const float a=Ahead(depthTex[t]); uint best=0u; sd=0u;
    [unroll] for(int i=0;i<8;++i) {
        const int2 n=int2(t)+DIRS[i]; if(any(n<0) || any(n>=int2(grid.xy))) continue;
        const uint kn=rigTex[uint2(n)]; if(kn<252u || kn==255u) continue;
        const float an=Ahead(depthTex[uint2(n)]); if(abs(an-a)<=.05*an+.01) {best=max(best,kn); if(sd==0u && kn==253u) sd=sideTex[uint2(n)];}
    }
    return best;
}
uint RigAt(uint2 t) {uint sd; return RigAt(t,sd);}
uint ClassifyLayer(uint2 t) {
    if(depthTex[t]<=1e-7) return SKY;
    if(flags.z!=0u) {
        uint sd; const uint k=RigAt(t,sd); if(k==255u) return BODY;
        if(k==251u) return ITEM;   // round 7: an item the body carries (belt, holster): the torso's step, never a hand's
        if(k==253u && ((sd==1u && palm0.w>0) || (sd==2u && palm1.w>0))) return sd==1u?HAND0:HAND1;   // the hand its draw was placed in
        if(k>=252u) {
            const uint s=HandSide(SourcePoint(t),k==254u || k==252u);   // an arm texel of a hand with a drawn elbow: the palm-to-elbow blend
            if((k==254u || k==252u) && ((s==HAND0 && elb0.w>0) || (s==HAND1 && elb1.w>0))) return s==HAND0?ARM0:ARM1;
            return s;
        }
    }
    // a glass texel (the merged depth is the glass's) is never a mover: its motion vector belongs to the opaque surface behind it
    if(flags.y!=0u && terms.z>0 && motionTex[t].w>=terms.w && !(glassTex[t]>0 && glassTex[t]>=depthTex[t])) return MOVER;
    return STILL;
}
uint LayerOf(uint2 t) {return wordTex[t]&LAYER;}
bool IsHand(uint L) {return L==HAND0 || L==HAND1 || L==ARM0 || L==ARM1;}   // round 5: a hand, its arm or what it holds (not the body)
// round 2: an arm texel's displacement, lerp(hand step, rest step, u), u along palm -> elbow (clamped: the hand before the palm, the play
// space past the elbow)
// round 3: a body texel's displacement (SpacewarpV2Params body_on ...): the torso's (v1460 TorsoStep) blended with the legs' (each capsule
// weight 1 within its radius, smoothstep to 0 at twice it; the legs' share = the largest weight). Continuous in P: no seam.
float3 TorsoDisp(float3 P) {
    if(torso.w<=0) return Rigid(RR,P)-P;
    const float h=dot(P-bodyAxis.xyz,bodyUp.xyz),span=torsoLean.z-torsoLean.y;
    const float wt=span>.05?lerp(saturate(torsoLean.x),1,saturate((h-torsoLean.y)/span)):1;
    return Rigid(RR,P+torso.xyz*wt)-P;
}
float3 BodyDisp(float3 P) {
    const float3 dt=TorsoDisp(P); if(legs.x<=0) return dt;
    // round 4 (lab vs v1: two legs 0.2 m apart, one stepping, moved 1.7 px short): each capsule's step weighted by its falloff AND a soft
    // minimum of r (2^(-16 (r - rmin))): the nearest capsule's step, as v1, where one is clearly nearest; continuous where two are equal
    float r[6],uu[6]; float rmin=1e30;
    [unroll] for(int c=0;c<6;++c) {
        const int i=4*(c/3)+c%3; const float3 a=legP[i].xyz,ab=legP[i+1].xyz-a;
        uu[c]=saturate(dot(P-a,ab)/max(dot(ab,ab),1e-12)); r[c]=distance(P,a+uu[c]*ab)/max(legP[i].w,1e-4); rmin=min(rmin,r[c]);
    }
    float3 sum=0; float ws=0,m=0;
    [unroll] for(int j=0;j<6;++j) {
        const int i=4*(j/3)+j%3;
        float f=saturate(2-r[j]); f=f*f*(3-2*f); m=max(m,f);
        const float w=f*exp2(-16*(r[j]-rmin));
        sum+=lerp(legD[i].xyz,legD[i+1].xyz,uu[j])*w; ws+=w;
    }
    if(ws<=0) return dt;
    float3 lm=sum/ws,dl; const float3 rest=Rigid(RR,P)-P;
    if(legs.y>0) {const float l=length(lm); if(legs.z>0 && l>legs.z) lm*=legs.z/l; dl=Rigid(RR,P+lm)-P;}
    else {float3 e=lm-rest; const float l=length(e); if(legs.z>0 && l>legs.z) e*=legs.z/l; dl=rest+e;}
    return lerp(dt,dl,m);
}
float3 ArmDisp(uint L,float3 P) {
    const float4 el=L==ARM0?elb0:elb1; float3 pa=L==ARM0?palm0.xyz:palm1.xyz;
    const float4 wr=joint[L==ARM0?0:16]; if(skel.z>0 && wr.w>0) pa=wr.xyz;   // 2026-12-04: u from the wrist, the whole hand takes the hand step
    const float3 ab=el.xyz-pa; const float u=saturate(dot(P-pa,ab)/max(dot(ab,ab),1e-8));
    float3 dh; if(L==ARM0) dh=Rigid(H0,P)-P; else dh=Rigid(H1,P)-P;
    return lerp(dh,Rigid(RR,P)-P,u);
}
float3 MoverDisp(uint2 t) {
    const float3 mo=motionTex[t].xyz; float3 m=float3(dot(W2S[0].xyz,mo),dot(W2S[1].xyz,mo),dot(W2S[2].xyz,mo))*terms.z;
    const float l=length(m); if(jit.z>0 && l>jit.z) m*=jit.z/l;
    return m;
}
float3 Forward(uint L,uint2 t,float3 P) {
    if(L==HAND0) return Rigid(H0,P);
    if(L==HAND1) return Rigid(H1,P);
    if(L==BODY) return P+BodyDisp(P);
    if(L==ITEM) return P+TorsoDisp(P);   // round 7: carried rigidly on the pelvis/torso, no leg capsule
    if(L==MOVER) return P+MoverDisp(t);
    if(L==ARM0 || L==ARM1) return P+ArmDisp(L,P);
    return P;
}
float3 Backward(uint L,uint2 t,float3 X) {
    if(L==HAND0) return Rigid(I0,X);
    if(L==HAND1) return Rigid(I1,X);
    if(L==ITEM) {   // round 7: the fixed point of Q = X - TorsoDisp(Q) (rigid without a torso step)
        float3 Q=Rigid(IR,X); if(bodyUp.w<=0 || torso.w<=0) return Q;
        [unroll] for(int i=0;i<6;++i) Q=X-TorsoDisp(Q);
        return Q;
    }
    if(L==BODY) {   // the body rule is not rigid: the fixed point of Q = X - BodyDisp(Q) from the play space's inverse
        float3 Q=Rigid(IR,X); if(bodyUp.w<=0) return Q;
        [unroll] for(int i=0;i<6;++i) Q=X-BodyDisp(Q);
        return Q;
    }
    if(L==MOVER) return X-MoverDisp(t);
    if(L==ARM0 || L==ARM1) {   // not rigid: the fixed point of Q = X - ArmDisp(Q) (the blend varies slowly: converges)
        float3 Q=X-ArmDisp(L,X);
        [unroll] for(int i=0;i<4;++i) Q=X-ArmDisp(L,Q);
        return Q;
    }
    return X;
}
// 2026-12-05 (v1603 shader size): Hidden (Fill only) runs Backward's fixed-point iterations as loops: fxc unrolled them (6 x BodyDisp with its 6 capsules ...) at every
// inlined call (Fill: 8 neighbours x 2 calls: 933 KB of DXBC, 55 s). The same arithmetic in the same order: bit-identical, and Hidden runs for a few rig seeds only.
float3 BackwardF(uint L,uint2 t,float3 X) {
    if(L==ITEM) {float3 Q=Rigid(IR,X); if(bodyUp.w<=0 || torso.w<=0) return Q; [loop] for(int i=0;i<6;++i) Q=X-TorsoDisp(Q); return Q;}
    if(L==BODY) {float3 Q=Rigid(IR,X); if(bodyUp.w<=0) return Q; [loop] for(int i=0;i<6;++i) Q=X-BodyDisp(Q); return Q;}
    if(L==ARM0 || L==ARM1) {float3 Q=X-ArmDisp(L,X); [loop] for(int i=0;i<4;++i) Q=X-ArmDisp(L,Q); return Q;}
    if(L==HAND0) return Rigid(I0,X);
    if(L==HAND1) return Rigid(I1,X);
    if(L==MOVER) return X-MoverDisp(t);
    return X;   // (world)
}
groupshared uint tileGlass;
[numthreads(8,8,1)] void Merge(uint3 id : SV_DispatchThreadID) {   // depthTex: the raw depth here (the vote off: the v1598 one-liner)
    if(all(id.xy<uint2(grid.xy))) mergedOut[id.xy]=max(depthTex[id.xy],glassTex[id.xy]);
}
// 16x16 tiles (v1602 review): DispatchIndirect's X count is limited to 65535, 8x8 tiles overflow from ~2048x2048; 16x16 are safe up to 4080x4080
[numthreads(16,16,1)] void MergeVote(uint3 id : SV_DispatchThreadID,uint gi : SV_GroupIndex,uint3 gid : SV_GroupID) {
    if(gi==0u) tileGlass=0u; GroupMemoryBarrierWithGroupSync();
    if(all(id.xy<uint2(grid.xy))) {const float r=depthTex[id.xy],g=glassTex[id.xy]; mergedOut[id.xy]=max(r,g); if(g>r) InterlockedOr(tileGlass,1u);}
    GroupMemoryBarrierWithGroupSync();
    [branch] if(gi==0u && tileGlass!=0u) {uint slot; voteBuf.InterlockedAdd(0,1u,slot); voteBuf.Store(16+slot*4,gid.y*((uint(grid.x)+15u)/16u)+gid.x);}   // v1602: a tile GlassVote has work in
}
[numthreads(8,8,1)] void Classify(uint3 id : SV_DispatchThreadID) {
    if(any(id.xy>=uint2(grid.xy))) return; wordOut[id.xy]=ClassifyLayer(id.xy);
}
)HLSL"
R"HLSL(  // (split: MSVC caps one string literal at 16 KB)
// where texel t lands in the target (texels)
bool TargetOf(int2 t,out float2 o) {
    const uint L=layerTex[t]&LAYER; float3 q;
    if(L==SKY) q=MulMT(Ray(srcTan,TexelUv(uint2(t)))); else q=MulMT(Forward(L,uint2(t),SourcePoint(uint2(t)))-C.xyz);
    const bool ok=ToImage(dstTan,q,o); o*=grid.xy; return ok;
}
// texel n continues texel p's surface: the same layer, no depth step (5 % + 1 cm)
bool SameSurface(int2 p,int2 n) {
    if((layerTex[p]&LAYER)!=(layerTex[n]&LAYER)) return false;
    const float dp=depthTex[p],dn=depthTex[n]; if(dp<=1e-7 || dn<=1e-7) return dp<=1e-7 && dn<=1e-7;
    const float a=Ahead(dp); return abs(Ahead(dn)-a)<=.05*a+.01;
}
// RIGID: across every opposite pair of the 3x3 texels around t that leaves t's surface, they land as an affine patch (second difference
// within a quarter texel), so a filtered colour there holds nothing of a surface that moved otherwise (a moving layer's edge, a depth edge
// under parallax). Nothing moving: all rigid. One surface's own creases stay rigid (it moves as one).
[numthreads(8,8,1)] void Edge(uint3 id : SV_DispatchThreadID) {
    const int2 p=int2(id.xy); if(any(p>=int2(grid.xy))) return;
    float2 o0; bool rigid=TargetOf(p,o0);
    const int2 ax[4]={int2(1,0),int2(0,1),int2(1,1),int2(1,-1)};
    [unroll] for(int k=0;k<4;++k) {
        const int2 a=p+ax[k],b=p-ax[k]; if(any(a<0) || any(b<0) || any(a>=int2(grid.xy)) || any(b>=int2(grid.xy))) continue;
        if(SameSurface(p,a) && SameSurface(p,b)) continue;
        float2 oa,ob; if(!TargetOf(a,oa) || !TargetOf(b,ob) || length(oa+ob-2*o0)>.25) rigid=false;
    }
    wordOut[p]=(layerTex[p]&LAYER)|(rigid?RIGID:0u);
}
bool Land(uint2 t,out uint2 cell,out uint bits) {
    cell=0; bits=0; const uint L=LayerOf(t); float3 q;
    if(L==SKY) {q=MulMT(Ray(srcTan,TexelUv(t))); bits=1u;}
    else {   // round 6 (headset: hand "bubbles" in the body): within ~1-3 % of depth a hand or arm wins over a held part, that over the body,
             // that over the world (a priority as a depth bias on the splat key; a hand pressed on the coat stays whole)
        float pr=1; if(flags.z!=0u) {const uint k=RigAt(t); pr=k==254u || k==252u?1.03:k==253u?1.02:k==255u || k==251u?1.01:1;}
        q=MulMT(Forward(L,t,SourcePoint(t))-C.xyz); bits=asuint(pr/max(-q.z,1e-6));
    }
    float2 o; if(!ToImage(dstTan,q,o)) return false;
    const float2 f=floor(o*grid.xy); if(any(f<0) || any(f>=grid.xy)) return false;
    cell=uint2(f); return true;
}
[numthreads(8,8,1)] void Clear(uint3 id : SV_DispatchThreadID) {
    if(any(id.xy>=uint2(grid.xy))) return; depthOut[id.xy]=0; indexOut[id.xy]=EMPTY;
}
[numthreads(8,8,1)] void SplatDepth(uint3 id : SV_DispatchThreadID) {
    if(any(id.xy>=uint2(grid.xy))) return; uint2 cell; uint bits; if(Land(id.xy,cell,bits)) InterlockedMax(depthOut[cell],bits);
}
[numthreads(8,8,1)] void Coarse(uint3 id : SV_DispatchThreadID) {   // v1602: the largest splat bits per 4x4 cells (Crack's early-out), after SplatDepth
    const int2 g=int2(grid.xy); if(any(int2(id.xy)*4>=g)) return;
    uint m=0; [unroll] for(int j=0;j<16;++j) {const int2 c=int2(id.xy)*4+int2(j&3,j>>2); if(all(c<g)) m=max(m,depthOut[c]);}
    coarseOut[id.xy]=m;
}
[numthreads(8,8,1)] void SplatIndex(uint3 id : SV_DispatchThreadID) {
    if(any(id.xy>=uint2(grid.xy))) return; uint2 cell; uint bits; if(!Land(id.xy,cell,bits) || bits!=depthOut[cell]) return;
    InterlockedMin(indexOut[cell],id.y*uint(grid.x)+id.x);
}
)HLSL"
R"HLSL(  // (split: MSVC caps one string literal at 16 KB)
// round 6 (headset: white lines along stretched sleeves and elbows): a crack in a surface's forward splat. A cell that is empty, or holds
// a surface clearly farther (5 % + 1 cm) than the first such drawn cells on both sides of a line through it (within 4 cells; 4 lines),
// takes the nearer of those two when they are one surface: the same layer, depths within 5 % + 1 cm, source texels at most 2 apart
// (neighbours in the source, and at 2 apart the texel between them that surface too; a gap between two parts, such as between fingers,
// or a corner something moved away from, stays open). Runs between Splat and Fill.
// 2026-12-02 (user, VD: "a thin white line" where a hand comes near a held sword or prop): the rig's layers count as one surface here. A held
// thing split between the two palms (the side is the nearer palm) took two steps and opened a crack that Fill never seeds from the rig.
bool OneSurface(uint a,uint b) {return a==b || (IsHand(a) && IsHand(b));}
[numthreads(8,8,1)] void Crack(uint3 id : SV_DispatchThreadID) {
    const int2 p=int2(id.xy),g=int2(grid.xy); if(any(p>=g)) return;
    const uint pd=depthIn[p],pi=indexIn[p]; const float zp=pi==EMPTY?1e30:Z(pd);
    // v1602: a drawn cell changes only if some drawn cell within 4 cells is clearly nearer (the search's own test); the 4x4 blocks that cover
    // [p-4,p+4] hold the largest bits there (nearer = larger): none clearly nearer = the cell keeps its value (exact). Empty cells search.
    [branch] if(pi!=EMPTY) {
        const float lim=.95*zp-.01; const int2 b0=max(p-4,0)>>2,b1=min(p+4,g-1)>>2; bool closer=false;
        for(int by=b0.y;by<=b1.y;++by) for(int bx=b0.x;bx<=b1.x;++bx) if(Z(coarseDepth[int2(bx,by)])<lim) closer=true;
        if(!closer) {depthOut[p]=pd; indexOut[p]=pi; return;}
    }
    uint cd=0,ci=EMPTY;
    const int2 ax[4]={int2(1,0),int2(0,1),int2(1,1),int2(1,-1)};
    [unroll] for(int k=0;k<4;++k) {
        uint ia=EMPTY,ib=EMPTY,da=0,db=0;
        [unroll] for(int s=1;s<=4;++s) {
            const int2 a=p-ax[k]*s,b=p+ax[k]*s;
            if(ia==EMPTY && all(a>=0) && all(a<g)) {const uint i=indexIn[a]; if(i!=EMPTY && Z(depthIn[a])<.95*zp-.01) {ia=i; da=depthIn[a];}}
            if(ib==EMPTY && all(b>=0) && all(b<g)) {const uint i=indexIn[b]; if(i!=EMPTY && Z(depthIn[b])<.95*zp-.01) {ib=i; db=depthIn[b];}}
        }
        if(ia==EMPTY || ib==EMPTY) continue;
        const uint2 ta=Unpack(ia),tb=Unpack(ib); if(!OneSurface(LayerOf(ta),LayerOf(tb)) || any(abs(int2(ta)-int2(tb))>2)) continue;
        const float za=Z(da),zb=Z(db); if(abs(za-zb)>.05*min(za,zb)+.01) continue;
        [branch] if(rigTrail.x>0 && abs(za-zb)>.004) {const uint La=LayerOf(ta),Lb=LayerOf(tb); if(((La==HAND1 || La==ARM1)?1u:0u)!=((Lb==HAND1 || Lb==ARM1)?1u:0u)) continue;}   // 2026-12-05 (trail, review S2): two DIFFERENT hands more than 4 mm apart are not one surface: the band is Fill's (trail), not a stretch of the nearer hand
        // 2 apart: the source texel between them is that surface too (else the gap is something that moved away: disoccluded)
        const uint2 tm=(ta+tb)/2; if(any(abs(int2(ta)-int2(tb))==2) && (!OneSurface(LayerOf(tm),LayerOf(ta)) || abs(Ahead(depthTex[tm])-Ahead(depthTex[ta]))>.05*Ahead(depthTex[ta])+.01)) continue;
        const bool takeA=da>db || (da==db && (ia&INDEX)<(ib&INDEX)); const uint d=takeA?da:db,i=takeA?ia:ib;
        if(ci==EMPTY || d>cd || (d==cd && (i&INDEX)<(ci&INDEX))) {cd=d; ci=i;}
    }
    depthOut[p]=ci!=EMPTY?cd:pd; indexOut[p]=ci!=EMPTY?ci:pi;
}
)HLSL"
R"HLSL(  // (split: MSVC caps one string literal at 16 KB)
// fill preference: the world and the body (1); a hand, its arm or a held part (0) never seed a fill
uint Rank(uint idx) {return IsHand(LayerOf(Unpack(idx)))?0u:1u;}   // round 5: the body may seed (it lies behind a hand)
// 2026-12-02: a rig seed (a hand, arm or held thing) fills a cell only where its surface was HIDDEN, not absent: the source-view point it
// would have there lies behind the other side's rig (the other hand / its held thing, nearer there). A true disocclusion of one hand by
// the other (a held bar sliding off the other hand) then shows that hand, not the far wall. Rank 2 beats the world (1).
uint Side(uint L) {return (L==HAND1 || L==ARM1)?1u:0u;}
// 2026-12-04: bit 0 the old test (steps up to 4); bit 1 (skel.y): the other side's rig there is in front of the seed (by 4 mm) and
// Q is inside the seed hand's own capsules: a finger 1.5 cm in front of a palm hides it, the palm's seeds fill there (steps up to 16)
// 2026-12-04 (v1602 perf): only the bits the step can use (want0: steps up to 4, want1: the skeleton kind up to 16); fxc evaluates both
// sides of ?: and && , so the caller branches explicitly (v1598-v1601 ran Hidden for every rig candidate at all 7 steps)
static const float HoleShrink=.008;   // the claimed surface lies this far inside BoneDist's capsules (they are fatter than the mesh: the claim must not paint hand over the wall around it)
// 2026-12-05 (trail, Fable 5.2 design): bit 2 (want2: trail.x, steps up to 16): a hole opened by a moving occluder is a band along its trailing edge as wide as its motion RELATIVE to the layer behind;
// the seed's surface continued to p lay 4 mm behind the OTHER side's rig (m), m's own target lies mr off p, and the hidden point (m - t) is downstream of the seed, no farther than mr + 2 texels, near the motion line. No bones.
uint Hidden(int2 p,uint idx,uint bits,bool want0,bool want1,bool want2) {
    const uint2 t=Unpack(idx); const uint L=LayerOf(t); float2 s; uint h=0u;
    const float3 dir=MulM(Ray(dstTan,(float2(p)+.5)*grid.zw));
    [branch] if(want0) {const float3 Q=BackwardF(L,t,dir*Z(bits)+C.xyz);
        if(ToImage(srcTan,Q,s) && Inside(s)) {const uint2 n=Nearest(s); const uint Ln=LayerOf(n);
            if(IsHand(Ln) && Side(Ln)!=Side(L) && Ahead(depthTex[n])<.95*(-Q.z)-.01) h=1u;}}
    // bit 1 at the seed's TRUE depth (the splat key holds distance / Land's priority, 3 % nearer for an arm): the other side's rig must lie
    // in FRONT of it by 4 mm (Fable review: two hands parting at one depth open a sliver of wall, never hand)
    // v1602 review: the box is the SEED's own rig (BoneDist(Side(L),Qt) must hold, Qt on that side's bones); empty without its wrist joint
    const float4 sb=skelBox[Side(L)]; const float2 puv=(float2(p)+.5)*grid.zw;
    const bool self=vote.y>0;   // 2026-12-04 (v1602): the occluder may be the seed's own side (a finger over its palm)
    const bool inBox=(all(puv>=sb.xy) && all(puv<=sb.zw)) || Z(bits)<.19;   // 2026-12-05 (v1603 perf): the box holds the forearm clipped at .12 m of target depth: a nearer seed always tests
    [branch] if((want1 && inBox) || want2) {
        uint k=rigTex[t]; [branch] if(k==0u) k=RigAt(t); const float pr=k==254u || k==252u?1.03:k==253u?1.02:1;   // (RigAt's rim search only for a texel the mask left out)
        const float3 Qt=BackwardF(L,t,dir*(Z(bits)*pr)+C.xyz); float2 st;
        if(ToImage(srcTan,Qt,st) && Inside(st)) {const uint2 m=Nearest(st); const uint Lm=LayerOf(m);
            // layer and depth tests first, BoneDist (the expensive one) last; a held handle lies inside the fist: 3 cm of slack (k 253)
            [branch] if(IsHand(Lm) && (self || Side(Lm)!=Side(L))) {
                [branch] if(Ahead(depthTex[m])< -Qt.z-.004) {
                    bool tr=false;
                    [branch] if(want2 && Side(Lm)!=Side(L)) {
                        float2 o; [branch] if(ToImage(dstTan,MulMT(Forward(Lm,m,SourcePoint(m))-C.xyz),o)) {   // (TargetOf reads layerTex, Classify's input: not bound in Fill)
                            const float2 mr=o*grid.xy-(float2(p)+.5),v=float2(int2(m)-int2(t)); const float lm=length(mr),lv=length(v);
                            tr=lm>=.5 && lv<=lm+2 && dot(v,mr)>0 && abs(v.x*mr.y-v.y*mr.x)<=(1+.35*lv)*lm;
                        }
                    }
                    // 2026-12-05 (trail, review M1.3b): a seed on the rig/WORLD silhouette carries the wall's colour (anti-aliased edge): only a seed whose 4 neighbours are all rig may seed
                    [branch] if(tr) {const int2 g=int2(grid.xy)-1; tr=IsHand(LayerOf(uint2(clamp(int2(t)+int2(1,0),int2(0,0),g)))) && IsHand(LayerOf(uint2(clamp(int2(t)-int2(1,0),int2(0,0),g)))) && IsHand(LayerOf(uint2(clamp(int2(t)+int2(0,1),int2(0,0),g)))) && IsHand(LayerOf(uint2(clamp(int2(t)-int2(0,1),int2(0,0),g))));}
                    [branch] if(tr) h|=4u;
                    else {[branch] if(want1 && inBox) {[branch] if(BoneDist(Side(L),Qt)<=((self && k==253u)?.03:(skel.w>0?.005-HoleShrink:.005))) h|=2u;}}
                }
            }
        }
    }
    return h;
}
// a candidate seed: higher rank, then farther (smaller 1/z bits), then the lower texel index
bool Better(uint r,uint d,uint i,uint br,uint bd,uint bi) {return bi==EMPTY || r>br || (r==br && (d<bd || (d==bd && (i&INDEX)<(bi&INDEX))));}
// 2026-12-06 (H3, round 2): what lies at the two ends of a line through a hole cell: the first DRAWN (not empty, not filled) cell that is not a hand's, within 32 cells.
// 1 body, 2 world, 0 none. Two world ends = a slit/gap the hand covered (keep the world); two body ends = the body continues behind the hand.
uint EndClass(int2 p,int2 d) {
    [loop] for(int r=1;r<=32;++r) {
        const int2 q=p+d*r; if(any(q<0) || any(q>=int2(grid.xy))) return 0u;
        const uint qi=indexIn[q]; if(qi==EMPTY || (qi&FILLED)!=0u) continue;
        const uint L=LayerOf(Unpack(qi)); if(IsHand(L)) continue;
        return (L==BODY || L==ITEM)?1u:2u;
    }
    return 0u;
}
void FillCell(int2 p) {
    if(any(p>=int2(grid.xy))) return;
    uint bd=depthIn[p],bi=indexIn[p];
    if(bi==EMPTY) {
        uint fd=0,fi=EMPTY,fr=0; const int s=int(step.x);
        // 2026-12-05 (v1603 shader size): the 8 neighbours' loads (and ranks) stay unrolled, the acceptance (Better, Hidden: Backward, BoneDist ...) runs once in a [loop] in the same k order
        // (fxc inlined Hidden 8 times: 933 KB of DXBC, 55 s). The result is bit-identical.
        uint cn[8],cd[8],cr[8];
        [unroll] for(int k=0;k<8;++k) {
            cn[k]=EMPTY; cd[k]=0u; cr[k]=0u;
            const int2 n=p+DIRS[k]*s;
            [branch] if(all(n>=0) && all(n<int2(grid.xy))) {const uint ni=indexIn[n]; if(ni!=EMPTY) {cn[k]=ni; cd[k]=depthIn[n]; cr[k]=Rank(ni);}}
        }
        [loop] for(int k=0;k<8;++k) {
            const uint ni=cn[k]; if(ni==EMPTY) continue;
            const uint nd=cd[k]; uint nr=cr[k];
            if(nr==0u) {if(!Better(2u,nd,ni,fr,fd,fi)) continue; const bool w0=step.x<=4u,w1=skel.y>0 && step.x<=16u,w2=rigTrail.x>0 && step.x<=16u; uint h=0u;   /* v1602 perf: a rig seed that would lose as rank 2 anyway skips Hidden (same result) */  [branch] if(w0 || w1 || w2) h=Hidden(p,ni,nd,w0,w1,w2); if((h&7u)==0u) continue; nr=2u;}   // round 2: never the rig (a crack in a hand: Resolve tries its cells), unless it was hidden (4 = sw2_rig_fill_max_step; 16 = sw2_rig_skel_fill_max_step for the skeleton kind)
            if(Better(nr,nd,ni,fr,fd,fi)) {fd=nd;fi=ni;fr=nr;}
        }
        // 2026-12-06 (H3, user: "a hand over my body leaves lines at its borders: fill from the body"): the farthest-first rule takes the WORLD across a body's silhouette for a hole the HAND uncovered
        // inside/at the body. Where body seeds are at least as many as world seeds among the 8 neighbours, the farthest body seed wins (Resolve then uses the body pyramid for it)
        [branch] if(rigTrail.y>0 && fi!=EMPTY && fr==1u) {
            uint nb=0,nw=0,bbi=EMPTY,bbd=0,wm=0u,bm=0u;   // wm/bm: bit k set = neighbour k is a world / body cell
            [unroll] for(int k=0;k<8;++k) {
                if(cn[k]==EMPTY) continue; const uint Lk=LayerOf(Unpack(cn[k]));
                if(Lk==BODY || Lk==ITEM) {++nb; bm|=1u<<k; if(bbi==EMPTY || cd[k]<bbd) {bbi=cn[k]; bbd=cd[k];}}
                else if(!IsHand(Lk)) {++nw; wm|=1u<<k;}
            }
            // world on two OPPOSITE sides: a slit between body parts (a gap, a thin far thing), not the body's edge: the world stays
            const bool slit=(((wm&(wm>>1))|(bm&(bm>>1)))&0x55u)!=0u;   // pairs (0,1) (2,3) (4,5) (6,7); body on two opposite sides too: a narrow gap between body parts (a slit to the world), not the body's edge
            const uint Lf=LayerOf(Unpack(fi));
            [branch] if(nb>0u && Lf!=BODY && Lf!=ITEM) {
                int vote=0; bool veto=false; [branch] if(step.x<=4u) {[loop] for(int a=0;a<4 && !veto;++a) {const uint e1=EndClass(p,DIRS[2*a]),e2=EndClass(p,DIRS[2*a+1]); vote+=(e1==1u && e2==1u)?1:0; veto=veto || (e1==2u && e2==2u);}}   // perf (coordinator): the line search only in the fine steps (hand-edge holes); coarse steps keep the majority rule (+0.2 ms/eye when every step searched)   // world on both ends of any line: a slit, the world stays
                if(!veto && (vote>0 || (nb>=3u && nb>nw && !slit))) {fi=bbi; fd=bbd;}
            }
        }
        if(fi!=EMPTY) {bd=fd;bi=fi|FILLED;}
    }
    depthOut[p]=bd; indexOut[p]=bi;
}
// 2026-12-09: Fill only changes EMPTY cells, so it runs over the 16x16 tiles that still hold one after Crack/HandHole (TileList's list; both ping-pong sides agree everywhere else)
[numthreads(16,16,1)] void FillList(uint3 gtid : SV_GroupThreadID,uint3 gid : SV_GroupID) {
    const uint tile=voteList.Load(16+gid.x*4),tx=(uint(grid.x)+15u)/16u; FillCell(int2(uint2(tile%tx,tile/tx))*16+int2(gtid.xy));
}
groupshared uint tileHole;
[numthreads(16,16,1)] void TileList(uint3 id : SV_DispatchThreadID,uint gi : SV_GroupIndex,uint3 gid : SV_GroupID) {   // side 1 (Crack's, HandHole's result) -> side 0, and the tiles with an EMPTY cell
    if(gi==0u) tileHole=0u; GroupMemoryBarrierWithGroupSync();
    if(all(id.xy<uint2(grid.xy))) {const uint d=depthIn[id.xy],i=indexIn[id.xy]; depthOut[id.xy]=d; indexOut[id.xy]=i; if(i==EMPTY) InterlockedOr(tileHole,1u);}
    GroupMemoryBarrierWithGroupSync();
    [branch] if(gi==0u && tileHole!=0u) {uint slot; voteBuf.InterlockedAdd(0,1u,slot); voteBuf.Store(16+slot*4,gid.y*((uint(grid.x)+15u)/16u)+gid.x);}
}
)HLSL"
R"HLSL(  // (split: MSVC caps one string literal at 16 KB)
// 2026-12-05 (v1603, user: "one hand over the other, moving it: holes filled with light or background"; Fable 5.2's design): HandHole, between Crack and Fill. An EMPTY cell whose
// target ray hits side s's own capsules (BoneDist's: digits, palm fan, forearm), at a point the source HID behind something nearer (any layer), takes that side's nearest drawn
// mesh seed, FILLED, at the hit's depth: Resolve's seed colour then paints the lower hand there, Fill treats the cell as an ordinary rig neighbour. Neighbour reads ignore EMPTY and
// FILLED alike and only EMPTY becomes FILLED, so the in-place pass is order-free. Off (skel.w) or no skeleton: not dispatched. skelBall: per side the wrist + digit joints' sphere + 3 cm
float RayCap(float3 o,float3 d,float3 a,float3 b,float r) {   // ray (o, unit d) vs the capsule a-b: the nearest positive t, or -1
    const float3 ba=b-a,oa=o-a; const float baba=dot(ba,ba),bard=dot(ba,d),baoa=dot(ba,oa);
    const float aa=baba-bard*bard,bb=baba*dot(d,oa)-baoa*bard,cc=baba*dot(oa,oa)-baoa*baoa-r*r*baba,h=bb*bb-aa*cc;
    [branch] if(baba>1e-10 && h>=0 && aa>1e-10) {const float t=(-bb-sqrt(h))/aa,y=baoa+t*bard; if(t>0 && y>0 && y<baba) return t;}
    float best=1e30;
    [unroll] for(int e=0;e<2;++e) {const float3 oc=e==0?oa:o-b; const float bq=dot(d,oc),hh=bq*bq-(dot(oc,oc)-r*r); if(hh>0) {const float t=-bq-sqrt(hh); if(t>0) best=min(best,t);}}
    return best<1e29?best:-1;
}
groupshared uint hhSeed[2]; groupshared uint hhNeed;
// the nearest drawn cell of side s's own mesh round c: 8 directions, rings 1..8 then growing by a quarter (shared by the 8x8 group: a flat colour, and one search per group and side instead of one per cell)
uint HoleSeed(int2 c,uint s) {
    [loop] for(int r=1;r<=160;r+=max(1,r>>2)) {
        [loop] for(int k=0;k<8;++k) {
            const int2 q=c+DIRS[k]*r; if(any(q<0) || any(q>=int2(grid.xy))) continue;
            const uint qi=indexOut[q]; if(qi==EMPTY || (qi&FILLED)!=0u) continue;
            const uint2 tq=Unpack(qi); const uint Lq=LayerOf(tq); if(!IsHand(Lq) || Side(Lq)!=s) continue;
            const uint kq=rigTex[tq]; if(kq!=254u && kq!=252u) continue;   // the mesh itself: not a held thing, not a RigAt rim texel
            return qi;
        }
    }
    return EMPTY;
}
[numthreads(8,8,1)] void HandHole(uint3 id : SV_DispatchThreadID,uint gi : SV_GroupIndex,uint3 gid : SV_GroupID) {
    if(gi==0u) {hhSeed[0]=EMPTY; hhSeed[1]=EMPTY; hhNeed=0u;}
    GroupMemoryBarrierWithGroupSync();
    const int2 p=int2(id.xy)+int2(step.zw);
    float bz=1e30; uint bs=0u; bool found=false;
    [branch] if(all(p<int2(grid.xy)) && indexOut[p]==EMPTY) {   // the one load most cells pay
    const float2 puv=(float2(p)+.5)*grid.zw; const float3 dir=MulM(Ray(dstTan,puv)); const float il=1/length(dir);
    [unroll] for(uint s=0u;s<2u;++s) {
        const float4 sb=skelBox[s];
        [branch] if(all(puv>=sb.xy) && all(puv<=sb.zw) && joint[s*16].w>0) {   // (explicit branches: fxc must not flatten the rest into every EMPTY cell)
        float3 o,e; if(s==0u) {o=Rigid(I0,C.xyz); e=Rigid(I0,C.xyz+dir);} else {o=Rigid(I1,C.xyz); e=Rigid(I1,C.xyz+dir);}   // the ray in the hand's source space
        const float3 d=(e-o)*il; float t=1e30; const float3 w=joint[s*16].xyz; const float4 el=s==0u?elb0:elb1;
        [branch] if(el.w>0) {const float h=RayCap(o,d,w,el.xyz,.04-HoleShrink); if(h>0) t=h;}
        const float4 ball=skelBall[s]; const float3 oc=ball.xyz-o; const float tc=dot(oc,d);
        [branch] if(dot(oc,oc)-tc*tc<=ball.w*ball.w) {
            [unroll] for(int f=0;f<5;++f) {float3 a=w; [unroll] for(int k=0;k<3;++k) {const float4 c=joint[s*16+1+3*f+k]; if(c.w<=0) break; const float h=RayCap(o,d,a,c.xyz,(k==0?(f==0?.02:.028):.015)-HoleShrink); if(h>0) t=min(t,h); a=c.xyz;}}
        }
        [branch] if(t<1e30) {
            // one step with the true motion (the forearm's blend is not rigid), then Hidden's tests: the hit is on the hand's own bones, and the source texel there is 4 mm nearer
            const uint L=el.w>0?(s==0u?ARM0:ARM1):(s==0u?HAND0:HAND1); const float z=t*il;
            const float3 Q=BackwardF(L,uint2(0,0),dir*z+C.xyz); const float bd=BoneDist(s,Q)+HoleShrink;
            [branch] if(abs(bd)<=.004 && z<bz) {
                float2 st; [branch] if(ToImage(srcTan,Q,st) && Inside(st)) {
                    const float dm=depthTex[Nearest(st)];
                    [branch] if(dm>1e-7 && Ahead(dm)< -Q.z-.004) {bz=z; bs=s; found=true;}   // hidden there, not absent
                }
            }
        }
        }
    }
    }
    [branch] if(found) InterlockedOr(hhNeed,1u<<bs);
    GroupMemoryBarrierWithGroupSync();
    [branch] if(gi<2u && ((hhNeed>>gi)&1u)!=0u) hhSeed[gi]=HoleSeed(min(int2(gid.xy)*8+int2(step.zw)+4,int2(grid.xy)-1),gi);
    GroupMemoryBarrierWithGroupSync();
    [branch] if(found) {const uint si=hhSeed[bs]; if(si!=EMPTY) {depthOut[p]=asuint(1.03/bz); indexOut[p]=si|FILLED;}}   // no seed: today's behaviour; Land's arm priority, as Hidden expects (Z(bits)*pr)
}
)HLSL"
R"HLSL(  // (split: MSVC caps one string literal at 16 KB)
struct Vertex {float4 position : SV_POSITION; float2 uv : TEXCOORD0;};
Vertex FullVS(uint id : SV_VertexID) {Vertex v; v.uv=float2((id<<1)&2,id&2); v.position=float4(v.uv*float2(2,-2)+float2(-1,1),0,1); return v;}
// the source's device depth at uv s, bilinear on the jittered grid (exact on a plane), the nearest texel where the 2x2 straddle an edge
float DepthAtT(Texture2D<float> tex,float2 s,out bool ok) {   // v1600: any depth texture (Try: the merged one, the glass vote: the raw one)
    const float2 x=s*grid.xy-.5+jit.xy; const int2 b=int2(floor(x)); const float2 f=x-float2(b);
    float d[4]; float lo=1e30,hi=0; bool sky=false;
    [unroll] for(int k=0;k<4;++k) {
        d[k]=tex[clamp(b+int2(k&1,k>>1),int2(0,0),int2(grid.xy)-1)];
        if(d[k]<=1e-7) sky=true; else {const float a=Ahead(d[k]); lo=min(lo,a); hi=max(hi,a);}
    }
    if(sky || hi-lo>.02*lo+.002) {const float dn=tex[Nearest(s)]; ok=dn>1e-7; return dn;}
    ok=true; return lerp(lerp(d[0],d[1],f.x),lerp(d[2],d[3],f.x),f.y);
}
float DepthAt(float2 s,out bool ok) {return DepthAtT(depthTex,s,ok);}
// The output pixel (target uv) as seed idx's layer at target distance z: moved back by that layer's motion into the source, refined twice
// on the source depth; true when the source shows that layer there at that depth. Q: the source point (sky: a direction).
// 2026-12-05 (v1603): a failure before the final landing leaves Q = 0 (ToImage then fails), so a caller can recompute the landing from Q (Resolve's (B) and rim) and find none
static float3 tryQ0;   // 2026-12-05 (review): Try's first hypothesis point (the seed's layer at its splat depth), read by Resolve's (B) gate right after the first Try (a second Backward in Resolve cost 0.02 ms)
bool Try(float2 uv,uint idx,float z,out float3 Q,out uint L) {
    const uint2 t=Unpack(idx); L=LayerOf(t); const float3 dir=MulM(Ray(dstTan,uv)); float2 s;
    if(L==SKY) {Q=dir; return ToImage(srcTan,Q,s) && Inside(s) && LayerOf(Nearest(s))==SKY;}
    Q=Backward(L,t,dir*z+C.xyz); tryQ0=Q;
    [unroll] for(int i=0;i<2;++i) {
        bool ok; if(!ToImage(srcTan,Q,s) || !Inside(s)) return false;
        const float d=DepthAt(s,ok); if(!ok) {Q=0; return false;}
        const float zt=-MulMT(Forward(L,t,Ray(srcTan,s)*Ahead(d))-C.xyz).z; if(!(zt>1e-4)) {Q=0; return false;}
        Q=Backward(L,t,dir*zt+C.xyz);
    }
    bool ok; if(!ToImage(srcTan,Q,s) || !Inside(s)) return false;
    if(LayerOf(Nearest(s))!=L) return false;
    const float a=Ahead(DepthAt(s,ok));
    return ok && abs(a+Q.z)<=.01*a+.005;
}
// v1429: Catmull-Rom from 5 bilinear taps, clamped to the 2x2 texels around the point
float3 SharpSample(float2 uv) {
    uint w,h; colourTex.GetDimensions(w,h); const float2 size=float2(w,h);
    const float2 pos=uv*size,t1=floor(pos-.5)+.5,f=pos-t1;
    const float2 w0=f*(-.5+f*(1-.5*f)),w1=1+f*f*(-2.5+1.5*f),w2=f*(.5+f*(2-1.5*f)),w3=f*f*(-.5+.5*f);
    const float2 w12=w1+w2,t12=(t1+w2/w12)/size,t0=(t1-1)/size,t3=(t1+2)/size;
    float3 c=colourTex.SampleLevel(linearClamp,float2(t0.x,t12.y),0).rgb*(w0.x*w12.y)
            +colourTex.SampleLevel(linearClamp,float2(t12.x,t0.y),0).rgb*(w12.x*w0.y)
            +colourTex.SampleLevel(linearClamp,t12,0).rgb*(w12.x*w12.y)
            +colourTex.SampleLevel(linearClamp,float2(t3.x,t12.y),0).rgb*(w3.x*w12.y)
            +colourTex.SampleLevel(linearClamp,float2(t12.x,t3.y),0).rgb*(w12.x*w3.y);
    c/=(w0.x*w12.y+w12.x*w0.y+w12.x*w12.y+w3.x*w12.y+w12.x*w3.y);
    const int2 b=clamp(int2(floor(pos-.5)),int2(0,0),int2(size)-2);
    const float3 a00=colourTex.Load(int3(b,0)).rgb,a10=colourTex.Load(int3(b+int2(1,0),0)).rgb,a01=colourTex.Load(int3(b+int2(0,1),0)).rgb,a11=colourTex.Load(int3(b+int2(1,1),0)).rgb;
    return clamp(c,min(min(a00,a10),min(a01,a11)),max(max(a00,a10),max(a01,a11)));
}
// mode 0: the nearest texel, 1: bilinear, 2: Catmull-Rom when on (its 4x4 taps reach 2 texels), else bilinear
float3 Colour(float3 P,uint mode) {
    float2 c; if(!ToImage(colTan,MulCT(P),c)) return 0; c=saturate(c);
    uint w,h; colourTex.GetDimensions(w,h);
    if(mode==0u) return colourTex.Load(int3(min(uint2(c*float2(w,h)),uint2(w,h)-1),0)).rgb;
    if(mode==2u && jit.w>0) return SharpSample(c);
    return colourTex.SampleLevel(linearClamp,c,0).rgb;
}
// The colour of layer L's surface at source point Q: filtered where the depth texel there is RIGID (Catmull-Rom where its 3x3 is too); else (an edge between differently moving
// surfaces: the colour image is unjittered, its edge texels hold either side) point-sampled at the nearest RIGID texel of the same layer and
// surface within 2 texels, whose colour texel lies inside it whatever the jitter; none: point-sampled at Q
float3 SurfaceColour(float3 Q,uint L,uint maxMode=2u) {   // maxMode 1: never Catmull-Rom (the pyramid: a blur anyway)
    float2 s; if(!ToImage(srcTan,Q,s)) return Colour(Q,0u);
    const int2 n=int2(Nearest(s));
    const uint wn=wordTex[n];
    // 2026-12-05 (v1603, self_occlusion): the RIGID shortcut only where the texel is layer L's own: a body hypothesis landing on a RIGID rig texel was filtered from the rig's colour
    if((wn&RIGID) && (vote.y<=0 || (wn&LAYER)==L)) {   // round 3: Catmull-Rom only where the 3x3 around is RIGID too (its taps reach 2 texels), else bilinear
        bool wide=maxMode>=2u;   // (maxMode 1: the 3x3 scan could only say 1 anyway)
        [branch] if(wide) {[unroll] for(int k=0;k<8;++k) wide=wide && (wordTex[clamp(n+DIRS[k],int2(0,0),int2(grid.xy)-1)]&RIGID)!=0u;}
        return Colour(Q,min(wide?2u:1u,maxMode));
    }
    const float a=-Q.z; float best=1e30; int2 bt=n;
    [loop] for(int j=0;j<25;++j) {
        const int2 m=n+int2(j%5-2,j/5-2); if(any(m<0) || any(m>=int2(grid.xy))) continue;
        const uint w=wordTex[m]; if((w&LAYER)!=L || !(w&RIGID)) continue;
        if(L!=SKY && abs(Ahead(depthTex[m])-a)>.05*a+.01) continue;
        const float2 e=TexelUv(uint2(m))*grid.xy-s*grid.xy; const float d2=dot(e,e); if(d2<best) {best=d2; bt=m;}
    }
    if(best>=1e30) return Colour(Q,0u);
    return Colour(L==SKY?Ray(srcTan,TexelUv(uint2(bt))):SourcePoint(uint2(bt)),0u);
}
)HLSL"
R"HLSL(  // (split: MSVC caps one string literal at 16 KB)
// v1600 glass vote (see SpacewarpV2Params::glass_vote). A glass texel in front of a STILL opaque surface: is its colour fixed on the glass
// (a label, a highlight, an opaque pane) or the wall's behind it (clear glass)? Both hypotheses are projected into this eye's previous real
// frame (the glass point, the raw point) and compared with the colour now over the 3x3 texels. THROUGH only where the raw point matches the
// previous colour clearly better (2:1) and the two disagree at all: a flipping vote is a 13-20 px jump, so anything unclear stays v1598.
bool PrevAt(float3 P,float w,uint hs,out float3 rgb,out float2 uv) {   // P in this source's camera coordinates (w 0: a direction), the previous colour there; hs 1/2: P rides hand 0/1 (v1603)
    rgb=0; uv=0; float3 X;
    [branch] if(hs==0u) X=float3(dot(PW[0].xyz,P)+w*PW[0].w,dot(PW[1].xyz,P)+w*PW[1].w,dot(PW[2].xyz,P)+w*PW[2].w);
    else {const uint b=hs*3u-3u; X=float3(dot(PH[b].xyz,P)+w*PH[b].w,dot(PH[b+1u].xyz,P)+w*PH[b+1u].w,dot(PH[b+2u].xyz,P)+w*PH[b+2u].w);}
    if(!ToImage(pcolTan,PCM[0].xyz*X.x+PCM[1].xyz*X.y+PCM[2].xyz*X.z,uv) || any(uv<0) || any(uv>=1)) return false;
    rgb=prevColour.SampleLevel(linearClamp,uv,0).rgb; return true;
}
// 2026-12-05 (v1603, held glass vote): 1/2 where texel n is held glass (mask 253, glass in front of the raw depth) of hand 0/1 whose previous pose is known, else 0
uint HeldHs(int2 n,float gn,float rn) {
    const uint hb=uint(vote.w+.5); uint hs=0u;
    // 2026-12-05 (review E1): nested, fxc does not short-circuit &&: the rigTex load ran for every voting texel with the knob off (still glass too)
    [branch] if(hb!=0u) {[branch] if(gn>rn) {[branch] if(rigTex[n]==253u) {const uint L=layerTex[n]&LAYER; hs=(L==HAND0 && (hb&1u)!=0u)?1u:((L==HAND1 && (hb&2u)!=0u)?2u:0u);}}}
    return hs;
}
// 2026-12-04 (v1603): the vote's class per texel: 0 none, 1 weak (2:1), 2 strong (4:1: the v1600 rule). Strips off: THROUGH = strong, as before.
uint VoteClass(int2 p,float3 tint) {   // tint: the wall's colour is compared as tint * previous (1: the v1600 vote; the strips' second round passes the tile's tint T)
    uint pw,ph; prevColour.GetDimensions(pw,ph);
    float eg=0,er=0,mean=0;
    [unroll] for(int j=0;j<9;++j) {
        const int2 n=clamp(p+int2(j%3-1,j/3-1),int2(0,0),int2(grid.xy)-1);
        const float gn=glassTex[n],rn=rawTex[n],dg=max(gn,rn); const bool sky=rn<=1e-7,gsky=dg<=1e-7;
        const float3 ray=Ray(srcTan,TexelUv(uint2(n))); const float3 c=Colour(ray,1u);
        float3 a,b; float2 ua,ub;
        const uint hs=HeldHs(n,gn,rn);   // a held glass neighbour's glass point rides its hand into the previous frame, the wall's stays the world's
        if(!PrevAt(gsky?ray:ray*Ahead(dg),gsky?0:1,gsky?0u:hs,a,ua) || !PrevAt(sky?ray:ray*Ahead(rn),sky?0:1,0u,b,ub)) return 0u;
        if(j==4 && length((ua-ub)*float2(pw,ph))<1) return 0u;
        eg+=dot(abs(c-a),1/3.); er+=dot(abs(c-b*tint),1/3.); mean+=dot(abs(c),1/3.);
    }
    eg/=9; er/=9; mean/=9;
    if(!(eg>.04*mean+.004)) return 0u;   // (4:1: lab picture: 2:1 cut a highlight's halo into patches; the weak class only counts next to strong ones)
    return er<.25*eg?2u:(er<.5*eg?1u:0u);
}
// fixed-point sums of a tile's colours (clamped to 0..64, 12 bits of fraction) and distances (m, 10 bits): 256 texels never overflow a uint
uint FixC(float v) {return uint(clamp(v,0.,64.)*4096.+.5);}
uint FixD(float v) {return uint(clamp(v,0.,1000.)*1024.+.5);}
groupshared uint tvCls[256];
groupshared float4 tvT;
groupshared uint tvSum[10];   // G rgb, G count, G distance (the THROUGH texels), W rgb, W count, W distance (the glass-free STILL texels)
[numthreads(16,16,1)] void GlassVote(uint3 gtid : SV_GroupThreadID,uint3 gid : SV_GroupID,uint gi : SV_GroupIndex) {   // after Edge: ORs THROUGH into the word; DispatchIndirect over the glass tiles
    const uint tile=voteList.Load(16+gid.x*4),tx=(uint(grid.x)+15u)/16u; const uint2 tc=uint2(tile%tx,tile/tx);
    const int2 p=int2(tc)*16+int2(gtid.xy); const bool strips=vote.z>0;
    if(gi<10u) tvSum[gi]=0u;
    GroupMemoryBarrierWithGroupSync();
    uint cls=0u; bool elig=false;
    [branch] if(all(p<int2(grid.xy))) {
        const float g0=glassTex[p],r0=rawTex[p];
        // v1603: a texel of glass a hand carries (mask 253 made by the glass copy: no side) votes too; a placed opaque held part (side known) never
        const bool stillOk=(layerTex[p]&LAYER)==STILL && rigTex[p]==0u;
        const bool heldOk=!stillOk && sideTex[p]==0u && HeldHs(p,g0,r0)!=0u;
        [branch] if(r0>1e-7 && (stillOk || heldOk) && motionTex[p].w<terms.w) {
            [branch] if(g0>r0) {cls=VoteClass(p,float3(1,1,1)); elig=true;}
            else if(strips) {   // a glass-free texel of the tile: the wall's own colour (W)
                const float3 c=Colour(Ray(srcTan,TexelUv(uint2(p))),1u);
                InterlockedAdd(tvSum[5],FixC(c.r)); InterlockedAdd(tvSum[6],FixC(c.g)); InterlockedAdd(tvSum[7],FixC(c.b)); InterlockedAdd(tvSum[8],1u); InterlockedAdd(tvSum[9],FixD(Ahead(r0)));
            }
        }
    }
    tvCls[gi]=cls;
    GroupMemoryBarrierWithGroupSync();
    uint thr=cls==2u?1u:0u;
    [branch] if(strips && cls!=0u) {   // spatial hysteresis in the 16x16 tile (neighbours clamped at its border): strong with >= 2 strong neighbours, weak with >= 5 of 8
        uint ns=0u,nv=0u;   // 2026-12-05 (review): out-of-tile neighbours are skipped (clamping counted the texel itself, a lone corner texel passed), the rules scale with the valid ones nv
        [unroll] for(int k=0;k<8;++k) {const int2 q=int2(gtid.xy)+DIRS[k]; if(any(q<0) || any(q>15)) continue; ++nv; ns+=tvCls[q.y*16+q.x]==2u?1u:0u;}
        thr=(cls==2u && ns*4u>=nv) || (cls==1u && ns*8u>=5u*nv)?1u:0u;
    }
    [branch] if(thr!=0u) {
        wordOut[p]=wordOut[p]|THROUGH;
        [branch] if(strips) {   // the colour of a texel marked THROUGH (highlights and etch are not): G
            const float3 c=Colour(Ray(srcTan,TexelUv(uint2(p))),1u);
            InterlockedAdd(tvSum[0],FixC(c.r)); InterlockedAdd(tvSum[1],FixC(c.g)); InterlockedAdd(tvSum[2],FixC(c.b)); InterlockedAdd(tvSum[3],1u); InterlockedAdd(tvSum[4],FixD(Ahead(rawTex[p])));
        }
    }
    GroupMemoryBarrierWithGroupSync();
    [branch] if(strips && gi==0u) {   // the tile's tint T = G / W per channel, valid with >= 24 texels of each, a lit wall, and both at one distance (2 % + 1 cm; review 2026-12-05)
        const uint gN=tvSum[3],wN=tvSum[8]; float4 o=0;
        [branch] if(gN>=24u && wN>=24u) {
            const float3 G=float3(tvSum[0],tvSum[1],tvSum[2])/(4096.*gN),W=float3(tvSum[5],tvSum[6],tvSum[7])/(4096.*wN);
            const float dg=tvSum[4]/(1024.*gN),dw=tvSum[9]/(1024.*wN);
            const float3 lw=float3(.2126,.7152,.0722); const float lr=dot(G,lw)/max(dot(W,lw),1e-4);
            // a channel the wall barely has (W < .03) is noise as a ratio: the luma ratio stands in for it
            if(dot(W,lw)>.02 && abs(dg-dw)<=.02*dg+.01) o=float4(W.r<.03?lr:G.r/W.r,W.g<.03?lr:G.g/W.g,W.b<.03?lr:G.b/W.b,1);
        }
        pyrOut[tc]=o;   // (u3: the pyramid's UAV slot, free here)
        tvT=o;
    }
    GroupMemoryBarrierWithGroupSync();
    // second round (strips): a glass texel the plain vote did not take, in a tile with a tint: the wall's colour is T * previous. At the leading edge the
    // previous frame saw the wall point bare, the current one through the tinted glass, so the plain vote (current vs previous) calls it "glass" for any tint
    // far from 1. Strong (4:1) with T only.
    // 2026-12-05 (review): only a texel the vote found nothing in (cls 0: the stabiliser's rejects stay rejected) and only a real tint (|T - 1| > .12 somewhere)
    [branch] if(strips && elig && cls==0u && tvT.w>.5 && all(tvT.rgb>=.2) && all(tvT.rgb<=1.2) && any(abs(tvT.rgb-1)>.12)) {
        [branch] if(VoteClass(p,tvT.rgb)==2u) wordOut[p]=wordOut[p]|THROUGH;
    }
}
// the pixel's ray (target uv) from distance d0 onto the RAW surface, refined twice on the raw depth as Try does on the merged one (v1600); Qr the point, m
// the source texel it lands on. false: it left the source or met sky.
bool RawMarch(float2 uv,float d0,out float3 Qr,out float2 s,out uint2 m) {
    const float3 dir=MulM(Ray(dstTan,uv)); Qr=dir*d0+C.xyz; s=0; m=0;
    [unroll] for(int i=0;i<2;++i) {
        bool ok; if(!ToImage(srcTan,Qr,s) || !Inside(s)) return false;
        const float d=DepthAtT(rawTex,s,ok); if(!ok) return false;
        const float zt=-MulMT(Ray(srcTan,s)*Ahead(d)-C.xyz).z; if(!(zt>1e-4)) return false;
        Qr=dir*zt+C.xyz;
    }
    if(!ToImage(srcTan,Qr,s) || !Inside(s)) return false;
    m=Nearest(s); return true;
}
// the output pixel's colour through THROUGH glass: the pixel's ray at the raw surface's depth (refined twice on the RAW depth as Try does on
// the merged one) in the source, accepted only where it lands on the same glass (5 % + 2 cm), THROUGH and RIGID, at the raw depth it hit.
// Q: Try's source point (the glass hypothesis). false: keep Try's colour.
// 2026-12-04 (v1603, strips): the LEADING strip: the raw point lands on a texel WITHOUT glass (the wall seen directly in the source, outside the glass):
// that must be a STILL, RIGID texel at the raw depth; its colour is the bare wall's, times the tile's tint T (the tile of n, of the middle, of m: the first
// valid one, every channel in .2 .. 1.2). No tint: keep Try's colour.
// 2026-12-05 (review): T is only valid in tiles that straddle a glass edge, and a strip is ~15 px wide: the mean of the valid, in-range T of the 3x3 tiles around the strip's
// middle (lo: the smallest channel accepted), a 1 in w when there is one
float4 TileTint(int2 mid,float lo) {
    uint tw,th; tintTex.GetDimensions(tw,th); const int2 tc=mid>>4; float3 sum=0; float cnt=0;
    [unroll] for(int j=0;j<9;++j) {
        const int2 q=tc+int2(j%3-1,j/3-1); if(any(q<0) || any(q>=int2(tw,th))) continue;
        const float4 T=tintTex[q]; if(T.a<.5 || any(T.rgb<lo) || any(T.rgb>1.2)) continue; sum+=T.rgb; cnt+=1;
    }
    return cnt>0?float4(sum/cnt,1):float4(0,0,0,0);
}
bool ThroughColour(float2 uv,float3 Q,out float3 rgb) {
    rgb=0; float2 s; if(!ToImage(srcTan,Q,s)) return false;
    const uint2 n=Nearest(s); if((wordTex[n]&THROUGH)==0u) return false;   // first and alone: the one load most pixels pay (Fable review)
    const float g=glassTex[n],r=rawTex[n]; if(!(g>r) || r<=1e-7) return false;
    float3 Qr; uint2 m; if(!RawMarch(uv,Ahead(r),Qr,s,m)) return false;
    const uint w=wordTex[m]; bool ok,lead=false;
    [branch] if(glassTex[m]>rawTex[m]) {
        if((w&(THROUGH|RIGID))!=(THROUGH|RIGID)) return false;
        const float gn=Ahead(g),gm=Ahead(glassTex[m]); if(abs(gm-gn)>.05*gn+.02) return false;
    } else {
        if(vote.z<=0 || (w&(LAYER|RIGID))!=(STILL|RIGID)) return false;
        lead=true;
    }
    const float a=Ahead(DepthAtT(rawTex,s,ok)); if(!ok || abs(a+Qr.z)>.01*a+.005) return false;
    [branch] if(lead) {
        const float4 T=TileTint(int2((n+m)>>1),.2); if(T.a<.5) return false;
        rgb=Colour(Qr,1u)*T.rgb; return true;
    }
    rgb=Colour(Qr,1u); return true;
}
// 2026-12-04 (v1603, strips): the TRAILING strip. A wall pixel the glass just left: its wall point lies in the source behind the glass, where the merged
// depth is the glass's, so neither hypothesis passes Try's depth test and the cell would take the hole fill. The cell's seed is a glass-free STILL texel (idx,
// z its target distance): the pixel's ray is marched onto the RAW depth; it must land on a THROUGH, RIGID glass texel at the raw depth; the wall's colour is
// what that texel shows divided by its tile's tint (valid, every channel in .2 .. 1.2). false: today's fallbacks.
bool TrailColour(float2 uv,uint idx,float z,out float3 rgb) {
    rgb=0; const uint2 t=Unpack(idx); if(LayerOf(t)!=STILL || glassTex[t]>rawTex[t]) return false;
    float3 Qr; float2 s; uint2 m; if(!RawMarch(uv,z,Qr,s,m)) return false;
    const uint w=wordTex[m]; if(!(glassTex[m]>rawTex[m]) || (w&(THROUGH|RIGID))!=(THROUGH|RIGID)) return false;
    bool ok; const float a=Ahead(DepthAtT(rawTex,s,ok)); if(!ok || abs(a+Qr.z)>.01*a+.005) return false;
    const float4 T=TileTint(int2(m),.35); if(T.a<.5) return false;   // (a strong dark tint divides the wall's colour up: .35)
    rgb=clamp(Colour(Qr,1u)/T.rgb,0.,16.); return true;
}
float3 SeedColour(uint idx) {const uint2 t=Unpack(idx); const uint L=LayerOf(t); return SurfaceColour(L==SKY?Ray(srcTan,TexelUv(t)):SourcePoint(t),L);}
)HLSL"
R"HLSL(  // (split: MSVC caps one string literal at 16 KB)
// round 2 (FSR 3 frame interpolation style hole fill): pull-push pyramids of the background's colour in the target grid; round 5 (D2 lift
// frames: a hand lifting off the player's leg uncovered the leg, the world-only pyramid painted the floor): two groups, the static world
// (STILL, SKY) and the player's body (BODY); a hole takes the group of its farthest background seed. Level 0 (computed on the fly): each
// drawn, not filled cell, its surface colour and target distance. Pull: each texel the mean of its 2x2 children that hold colour and lie
// in the farthest group (within 10 % of the farthest), weight their summed weight (at most 1). Push: each texel lerp(the coarser level
// bilinear, its own mean, its weight). An uncovered pixel takes level 1's pushed colour bilinear: smooth, never a hand's colour.
bool BackCell(int2 c,out float3 rgb,out float z,out uint L) {
    rgb=0; z=0; L=SKY; const uint idx=indexIn[c]; if(idx==EMPTY || (idx&FILLED)) return false;
    const uint2 t=Unpack(idx); L=LayerOf(t); if(L!=STILL && L!=SKY && L!=BODY && L!=ITEM) return false;
    z=Z(depthIn[c]); rgb=SurfaceColour(L==SKY?Ray(srcTan,TexelUv(t)):SourcePoint(t),L,1u); return true;
}
void PullMean(float3 c[4],float w[4],float z[4],out float4 o,out float oz) {
    float zmax=0; [unroll] for(int k=0;k<4;++k) if(w[k]>0) zmax=max(zmax,z[k]);
    float3 sum=0; float ws=0,zs=0;
    [unroll] for(int j=0;j<4;++j) if(w[j]>0 && z[j]>=.9*zmax) {sum+=c[j]*w[j]; ws+=w[j]; zs+=z[j]*w[j];}
    o=ws>0?float4(sum/ws,min(ws,1)):float4(0,0,0,0); oz=ws>0?zs/ws:0;
}
[numthreads(8,8,1)] void Pull0(uint3 id : SV_DispatchThreadID) {
    uint W,H; pyrOut.GetDimensions(W,H); if(any(id.xy>=uint2(W,H))) return;
    float3 c[4],cb[4]; float w[4],z[4],wb[4],zb[4];
    [unroll] for(int k=0;k<4;++k) {
        const int2 q=int2(id.xy)*2+int2(k&1,k>>1); c[k]=0; w[k]=0; z[k]=0; cb[k]=0; wb[k]=0; zb[k]=0;
        float3 rgb; float zz; uint L;
        if(all(q<int2(grid.xy)) && BackCell(q,rgb,zz,L)) {if(L==BODY || L==ITEM) {cb[k]=rgb; wb[k]=1; zb[k]=zz;} else {c[k]=rgb; w[k]=1; z[k]=zz;}}
    }
    float4 o,ob; float oz,ozb; PullMean(c,w,z,o,oz); PullMean(cb,wb,zb,ob,ozb); pyrOut[id.xy]=o; pyrOutB[id.xy]=ob; zOut[id.xy]=float2(oz,ozb);
}
[numthreads(8,8,1)] void Pull(uint3 id : SV_DispatchThreadID) {
    uint W,H,iw,ih; pyrOut.GetDimensions(W,H); pyrIn.GetDimensions(iw,ih); if(any(id.xy>=uint2(W,H))) return;
    float3 c[4],cb[4]; float w[4],z[4],wb[4],zb[4];
    [unroll] for(int k=0;k<4;++k) {
        const int2 q=int2(id.xy)*2+int2(k&1,k>>1); c[k]=0; w[k]=0; z[k]=0; cb[k]=0; wb[k]=0; zb[k]=0;
        if(all(q<int2(iw,ih))) {const float4 v=pyrIn[q],vb=pyrInB[q]; const float2 zz=zIn[q]; c[k]=v.rgb; w[k]=v.a; z[k]=zz.x; cb[k]=vb.rgb; wb[k]=vb.a; zb[k]=zz.y;}
    }
    float4 o,ob; float oz,ozb; PullMean(c,w,z,o,oz); PullMean(cb,wb,zb,ob,ozb); pyrOut[id.xy]=o; pyrOutB[id.xy]=ob; zOut[id.xy]=float2(oz,ozb);
}
float3 LoadBilinear(Texture2D<float4> t,float2 x) {   // x in texels (centres at integers), clamped
    uint w,h; t.GetDimensions(w,h); const int2 b=int2(floor(x)),m=int2(w,h)-1; const float2 f=x-float2(b);
    const float3 a=lerp(t[clamp(b,int2(0,0),m)].rgb,t[clamp(b+int2(1,0),int2(0,0),m)].rgb,f.x);
    const float3 d=lerp(t[clamp(b+int2(0,1),int2(0,0),m)].rgb,t[clamp(b+int2(1,1),int2(0,0),m)].rgb,f.x);
    return lerp(a,d,f.y);
}
[numthreads(8,8,1)] void Push(uint3 id : SV_DispatchThreadID) {   // step.y 1: the top level (no coarser one)
    uint W,H; pyrOut.GetDimensions(W,H); if(any(id.xy>=uint2(W,H))) return;
    const float4 own=pyrIn[id.xy],ownb=pyrInB[id.xy]; const float2 x=(float2(id.xy)+.5)*.5-.5;
    float3 up=own.rgb,upb=ownb.rgb; if(step.y==0u) {up=LoadBilinear(coarseIn,x); upb=LoadBilinear(coarseInB,x);}
    pyrOut[id.xy]=float4(lerp(up,own.rgb,saturate(own.a)),1); pyrOutB[id.xy]=float4(lerp(upb,ownb.rgb,saturate(ownb.a)),1);
}
// round 5 (D2 draw frames: a leg entering from below the source frame was painted with the floor): a hole connected to the image border
// (straight to the nearest edge only through undrawn cells, within 64) is content entering from outside the source frustum. It extends
// the nearest drawn seed inward along that line, of any layer: the pixel's ray at that seed's depth moved back by the seed's layer motion,
// clamped into the source image (the warped image's edge clamp). Interior holes keep the pyramids.
bool BorderExtend(float2 uv,int2 cell,out float3 rgb) {
    rgb=0; const int2 g=int2(grid.xy);
    int d=cell.x; int2 dir=int2(-1,0);
    if(g.x-1-cell.x<d) {d=g.x-1-cell.x; dir=int2(1,0);}
    if(cell.y<d) {d=cell.y; dir=int2(0,-1);}
    if(g.y-1-cell.y<d) {d=g.y-1-cell.y; dir=int2(0,1);}
    if(d>64) return false;
    [loop] for(int k=0;k<=d;++k) {const uint i=indexIn[cell+dir*k]; if(i!=EMPTY && (i&FILLED)==0u) return false;}
    uint seed=EMPTY; float zs=0;
    [loop] for(int j=1;j<=64;++j) {
        const int2 c=cell-dir*j; if(any(c<0) || any(c>=g)) break;
        const uint i=indexIn[c]; if(i!=EMPTY && (i&FILLED)==0u) {seed=i; zs=Z(depthIn[c]); break;}
    }
    if(seed==EMPTY) return false;
    const uint2 t=Unpack(seed); const uint L=LayerOf(t); const float3 ray=MulM(Ray(dstTan,uv));
    float3 Q; if(L==SKY) Q=ray; else Q=Backward(L,t,ray*zs+C.xyz);
    float2 s; if(!ToImage(srcTan,Q,s)) return false;
    rgb=Colour(Ray(srcTan,clamp(s,.5*grid.zw,1-.5*grid.zw)),1u); return true;
}
float4 Resolve(Vertex v) : SV_TARGET {
    const float2 uv=v.position.xy*outSize.zw;
    const uint2 cell=min(uint2(uv*grid.xy),uint2(grid.xy)-1);
    const uint idx=indexIn[cell];
    float3 rgb;
    if(idx==EMPTY) {if(!BorderExtend(uv,int2(cell),rgb)) rgb=Colour(MulM(Ray(dstTan,uv)),2u);}   // nothing reached the cell: else a direction
    else {
        uint ni=EMPTY,nd=0,bi=EMPTY,bd=0,br=0;   // the 3x3 cells' nearest seed; the farthest (not a hand's first) only where the first two Tries fail
        [unroll] for(int j=0;j<9;++j) {
            const int2 q=int2(cell)+int2(j%3-1,j/3-1); if(any(q<0) || any(q>=int2(grid.xy))) continue;
            const uint qi=indexIn[q]; if(qi==EMPTY) continue;
            const uint qd=depthIn[q];
            if(ni==EMPTY || qd>nd || (qd==nd && (qi&INDEX)<(ni&INDEX))) {ni=qi;nd=qd;}
        }
        // (fxc does not short-circuit && : each Try sits in its own if, or a later one would overwrite Q and L)
        float3 Q; uint L; bool triedB=false; bool done=Try(uv,ni,Z(nd),Q,L);
        // 2026-12-04 (v1602): the hand hypothesis landed on a nearer part of the SAME rig (finger over palm, cuff over hand, fingers over a handle):
        // the pixel shows the surface at the landing point, never the wall behind it. Any depth.
        // 2026-12-05 (v1603): only a TRUE self-occlusion: the landing texel lies in front of the hypothesis by 4 mm (Hidden's margin); a plain depth mismatch
        // landing on a farther rig texel (a held item over the legs) no longer takes the rig's colour.
        [branch] if(!done && vote.y>0 && IsHand(L)) {   // (the landing is recomputed from Q here: Try leaves Q = 0 where it never got there)
            float2 sl; [branch] if(ToImage(srcTan,Q,sl) && Inside(sl)) {
                const uint2 m=Nearest(sl); const uint Ls=LayerOf(m);
                [branch] if(IsHand(Ls) && Side(Ls)==Side(L)) {
                    // 2026-12-05 (v1603 review): the landing texel must also lie in front of the HYPOTHESIS point (the seed's layer at its splat depth: Try's first Q, tryQ0): Try re-depths Q onto
                    // the nearer texel, so `dl < -Q.z` alone missed a converged landing (an ARM seed under a HAND texel 4 cm nearer: (B) did not fire). Either test fires: the review's pure
                    // hypothesis gate fired LESS than v1603's in the lab sweep (+29 % truth rig px showing wall), this union only adds the missed cases (lab 24h). (The splat key is 1-3 % nearer
                    // than the seed's true depth for a held thing or an arm: tryQ0 is that much nearer, so the gate is STRICTER by it; review A3: scaled back by the seed's own priority below.)
                    const float dl=Ahead(depthTex[m]); const uint kq=rigTex[Unpack(ni)]; const float pr=(kq==254u || kq==252u)?1.03:(kq==253u?1.02:1.0);
                    [branch] if(dl< max(-Q.z,-tryQ0.z*pr)-.004) {Q=Ray(srcTan,sl)*dl; L=Ls; done=true;}
                }
            }
        }
        if(!done && (idx&INDEX)!=(ni&INDEX)) done=Try(uv,idx,Z(depthIn[cell]),Q,L);
        [branch] if(!done) {
            [unroll] for(int j=0;j<9;++j) {
                const int2 q=int2(cell)+int2(j%3-1,j/3-1); if(any(q<0) || any(q>=int2(grid.xy))) continue;
                const uint qi=indexIn[q]; if(qi==EMPTY) continue;
                const uint qd=depthIn[q],qr=IsHand(LayerOf(Unpack(qi)))?0u:1u;
                if(Better(qr,qd,qi,br,bd,bi)) {bi=qi;bd=qd;br=qr;}
            }
            if((bi&INDEX)!=(ni&INDEX) && (bi&INDEX)!=(idx&INDEX)) {done=Try(uv,bi,Z(bd),Q,L); triedB=true;}   // (triedB: Q is its landing for the rim below)
        }
        bool trail=false; [branch] if(!done && vote.x>0 && vote.z>0) trail=TrailColour(uv,idx,Z(depthIn[cell]),rgb);   // v1603: a wall pixel the glass left
        bool edge=false; if(!done && !trail && (idx&FILLED)!=0u) edge=BorderExtend(uv,int2(cell),rgb);   // content entering from outside the frame
        // 2026-12-05 (v1603, self_occlusion): the RIM. The farthest background seed's hypothesis landed on a rig texel (the hand's edge: the pixel is where the real frame
        // anti-aliased the hand against the surface behind it) and that surface also exists in the 3x3 around the landing at the hypothesis' depth (5 % + 1 cm,
        // SurfaceColour's test): the pixel is that surface (SurfaceColour: a bilinear or edge-texel colour would hold the hand's), never the hand's grip colour nor the pyramid's.
        bool rim=false; float3 rimc=0;
        // 2026-12-05 (v1603 review, findings 1 and 2): only a texel a world seed FILLED may take the rim (an unfilled cell is a surface that landed here, a hand-filled one a hidden rig seed's: both keep
        // their own colour), and the rim texels must be RIGID (an edge texel holds the hand's colour: a wall sliver 1-3 texels wide would take it)
        [branch] if(!done && !trail && !edge && vote.y>0 && br>0u && triedB && L!=SKY && (idx&FILLED)!=0u && !IsHand(LayerOf(Unpack(idx)))) {
            float2 sr; [branch] if(ToImage(srcTan,Q,sr) && Inside(sr) && IsHand(LayerOf(Nearest(sr)))) {
                const int2 nr=int2(Nearest(sr)); const float a=-Q.z;
                [loop] for(int j=0;j<9;++j) {
                    const int2 m=nr+int2(j%3-1,j/3-1); if(any(m<0) || any(m>=int2(grid.xy))) continue;
                    const uint wm=wordTex[uint2(m)]; if((wm&LAYER)!=L || !(wm&RIGID)) continue;
                    if(abs(Ahead(depthTex[uint2(m)])-a)<=.05*a+.01) {rim=true; break;}
                }
            }
            [branch] if(rim) rimc=SurfaceColour(Q,L);   // (the nearest RIGID texel of that surface: the edge texels hold the hand's colour too)
        }
        if(done) {
            rgb=SurfaceColour(Q,L);
            if(vote.x>0 && (L==STILL || (vote.w>0 && (L==HAND0 || L==HAND1)))) {float3 th; if(ThroughColour(uv,Q,th)) rgb=th;}   // v1600: clear glass shows the wall behind it
        }
        else if(trail) {}
        else if(edge) {}
        else if(rim) rgb=rimc;
        else if((idx&FILLED)==0u) rgb=SeedColour(idx);   // round 6: a surface landed in this cell: its own colour, never the background
        else if(IsHand(LayerOf(Unpack(idx)))) rgb=SeedColour(idx);   // 2026-12-02: filled from a hidden rig seed (Fill): its colour, not the world pyramid
        else if(br>0u && flags.x!=0u) {   // uncovered: the background pyramid of the farthest seed's group
            // 2026-12-05 (v1603): step 4 (the pyramid group from the cell's own filled seed, or the 3x3's majority) was tried and REVERTED: the lab's body cases (thigh, torso/leg) got worse
            // (1.1 px): Fill takes the FARTHEST neighbour, a world cell across the silhouette, for a body hole
            uint lb=LayerOf(Unpack(bi));
            [branch] if(rigTrail.y>0 && lb!=BODY && lb!=ITEM && (idx&FILLED)!=0u) {   // 2026-12-06 (H3): a cell filled from a body seed whose 3x3 holds mostly body takes the body pyramid (Fill's own majority test)
                const uint li=LayerOf(Unpack(idx));
                [branch] if(li==BODY || li==ITEM) {
                    uint nb=0,nw=0; [unroll] for(int j=0;j<9;++j) {const int2 q=int2(cell)+int2(j%3-1,j/3-1); if(any(q<0) || any(q>=int2(grid.xy))) continue; const uint qi=indexIn[q]; if(qi==EMPTY) continue; const uint lq=LayerOf(Unpack(qi)); if(lq==BODY || lq==ITEM) ++nb; else if(!IsHand(lq)) ++nw;}
                    if(nb>=3u && nb>nw) lb=li;
                }
            }
            if(lb==BODY || lb==ITEM) rgb=LoadBilinear(coarseInB,uv*grid.xy*.5-.5); else rgb=LoadBilinear(coarseIn,uv*grid.xy*.5-.5);
        }
        else rgb=SeedColour(br>0u?bi:idx);   // the background's own colour (all hands around: the hand's)
    }
    if(flags.w!=0u) rgb=rgb<=.0031308?rgb*12.92:1.055*pow(max(rgb,1e-8),1/2.4)-.055;
    return float4(rgb,1);
}
)HLSL";return text;}

inline void SpacewarpV2::warm_cache() noexcept {   // v1602: the constructor's entries and flags (a missing one just compiles in the constructor)
    static std::once_flag once;
    try {std::call_once(once,[] {
        static const char* const cs[]={"Merge","MergeVote","GlassVote","Pull0","Pull","Push","Classify","Edge","SplatDepth","SplatIndex","Crack","Coarse","FillList","TileList","HandHole"};
        const auto one=[](const char* entry,const char* target) {Ptr<ID3DBlob> blob,errors;(void)shader_cache::compile(shader_source(),"spacewarp_v2",entry,target,D3DCOMPILE_OPTIMIZATION_LEVEL3,&blob,&errors);};
        std::thread r;   // Resolve (~30 s) beside Fill (~55 s): the two long ones in parallel
        try {r=std::thread([&] {SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_BELOW_NORMAL);one("Resolve","ps_5_0");});} catch(...) {one("Resolve","ps_5_0");}
        one("FullVS","vs_5_0");for(const char* e:cs) one(e,"cs_5_0");
        if(r.joinable()) r.join();
    });} catch(...) {}
    warm_flag_()=true;   // also after a failure: the constructor then compiles (and throws) as before
}

inline SpacewarpV2::SpacewarpV2(ID3D11Device* device):device_(device) {
    const std::string& source=shader_source();
    const auto compile=[&](const char* entry,const char* target) {
        Ptr<ID3DBlob> blob,errors;
        if(FAILED(shader_cache::compile(source,"spacewarp_v2",entry,target,D3DCOMPILE_OPTIMIZATION_LEVEL3,&blob,&errors)))
            throw std::runtime_error(std::string("spacewarp v2 shader ")+entry+": "+(errors?static_cast<const char*>(errors->GetBufferPointer()):"compile failed"));
        return blob;
    };
    const auto cs=[&](const char* entry,Ptr<ID3D11ComputeShader>& out) {
        const auto b=compile(entry,"cs_5_0");
        if(FAILED(device_->CreateComputeShader(b->GetBufferPointer(),b->GetBufferSize(),nullptr,&out))) throw std::runtime_error(std::string("spacewarp v2 CS ")+entry);
    };
    cs("Merge",merge_);cs("MergeVote",merge_vote_);cs("GlassVote",vote_);cs("Pull0",pull0_);cs("Pull",pull_);cs("Push",push_);cs("Classify",classify_);cs("Edge",edge_);cs("SplatDepth",splat_depth_);cs("SplatIndex",splat_index_);cs("Crack",crack_);cs("Coarse",coarse_pass_);cs("FillList",fill_);cs("TileList",tile_list_);cs("HandHole",hole_);
    {const auto b=compile("FullVS","vs_5_0");if(FAILED(device_->CreateVertexShader(b->GetBufferPointer(),b->GetBufferSize(),nullptr,&vs_))) throw std::runtime_error("spacewarp v2 VS");}
    {const auto b=compile("Resolve","ps_5_0");if(FAILED(device_->CreatePixelShader(b->GetBufferPointer(),b->GetBufferSize(),nullptr,&resolve_))) throw std::runtime_error("spacewarp v2 PS");}
    D3D11_BUFFER_DESC cb{};cb.ByteWidth=sizeof(SpacewarpV2Constants);cb.Usage=D3D11_USAGE_DYNAMIC;cb.BindFlags=D3D11_BIND_CONSTANT_BUFFER;cb.CPUAccessFlags=D3D11_CPU_ACCESS_WRITE;
    if(FAILED(device_->CreateBuffer(&cb,nullptr,&constants_))) throw std::runtime_error("spacewarp v2 constants");
    D3D11_SAMPLER_DESC sd{};sd.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;sd.AddressU=sd.AddressV=sd.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;sd.MaxLOD=D3D11_FLOAT32_MAX;
    if(FAILED(device_->CreateSamplerState(&sd,&linear_))) throw std::runtime_error("spacewarp v2 sampler");
}

inline bool SpacewarpV2::grids_(unsigned w,unsigned h) {
    if(w==grid_w_ && h==grid_h_ && depth_[0].t) return true;
    for(auto* set:{&depth_,&index_,&word_}) for(auto& g:*set) g={};
    grid_w_=grid_h_=0;merged_={};coarse_={};tint_={};vote_buf_.Reset();vote_u_.Reset();vote_s_.Reset();
    D3D11_TEXTURE2D_DESC d{};d.Width=w;d.Height=h;d.MipLevels=1;d.ArraySize=1;d.Format=DXGI_FORMAT_R32_UINT;d.SampleDesc.Count=1;
    d.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS;
    for(auto* set:{&depth_,&index_,&word_}) for(auto& g:*set)
        if(FAILED(device_->CreateTexture2D(&d,nullptr,&g.t)) || FAILED(device_->CreateUnorderedAccessView(g.t.Get(),nullptr,&g.u)) ||
           FAILED(device_->CreateShaderResourceView(g.t.Get(),nullptr,&g.s))) return false;
    levels_.clear();
    const auto make=[&](Grid& g,unsigned lw,unsigned lh,DXGI_FORMAT f) {
        D3D11_TEXTURE2D_DESC e=d;e.Width=lw;e.Height=lh;e.Format=f;
        return SUCCEEDED(device_->CreateTexture2D(&e,nullptr,&g.t)) && SUCCEEDED(device_->CreateUnorderedAccessView(g.t.Get(),nullptr,&g.u)) &&
               SUCCEEDED(device_->CreateShaderResourceView(g.t.Get(),nullptr,&g.s));
    };
    if(!make(merged_,w,h,DXGI_FORMAT_R32_FLOAT) || !make(coarse_,(w+3)/4,(h+3)/4,DXGI_FORMAT_R32_UINT) ||
        !make(tint_,(w+15)/16,(h+15)/16,DXGI_FORMAT_R16G16B16A16_FLOAT)) return false;   // v1603: the glass tint per 16x16 tile
    {   // v1602: 16 bytes of DispatchIndirect args, then one tile id per 16x16 tile
        const UINT bytes=16+4*((w+15)/16)*((h+15)/16);
        D3D11_BUFFER_DESC bd{};bd.ByteWidth=bytes;bd.Usage=D3D11_USAGE_DEFAULT;bd.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS;
        bd.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS|D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;
        D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};ud.Format=DXGI_FORMAT_R32_TYPELESS;ud.ViewDimension=D3D11_UAV_DIMENSION_BUFFER;ud.Buffer.NumElements=bytes/4;ud.Buffer.Flags=D3D11_BUFFER_UAV_FLAG_RAW;
        D3D11_SHADER_RESOURCE_VIEW_DESC sv{};sv.Format=DXGI_FORMAT_R32_TYPELESS;sv.ViewDimension=D3D11_SRV_DIMENSION_BUFFEREX;sv.BufferEx.NumElements=bytes/4;sv.BufferEx.Flags=D3D11_BUFFEREX_SRV_FLAG_RAW;
        if(FAILED(device_->CreateBuffer(&bd,nullptr,&vote_buf_)) || FAILED(device_->CreateUnorderedAccessView(vote_buf_.Get(),&ud,&vote_u_)) ||
           FAILED(device_->CreateShaderResourceView(vote_buf_.Get(),&sv,&vote_s_))) return false;
        if(!vote_args_) {const UINT args[3]{0,1,1};D3D11_BUFFER_DESC ab{};ab.ByteWidth=12;ab.Usage=D3D11_USAGE_IMMUTABLE;ab.BindFlags=D3D11_BIND_SHADER_RESOURCE;D3D11_SUBRESOURCE_DATA init{args,0,0};
            if(FAILED(device_->CreateBuffer(&ab,&init,&vote_args_))) return false;}
    }
    for(unsigned lw=w,lh=h;lw>1 || lh>1 || levels_.empty();) {
        lw=(lw+1)/2;lh=(lh+1)/2;Level l;l.w=lw;l.h=lh;
        if(!make(l.pull,lw,lh,DXGI_FORMAT_R32G32B32A32_FLOAT) || !make(l.z,lw,lh,DXGI_FORMAT_R32G32_FLOAT) || !make(l.pushed,lw,lh,DXGI_FORMAT_R32G32B32A32_FLOAT) ||
           !make(l.pull_b,lw,lh,DXGI_FORMAT_R32G32B32A32_FLOAT) || !make(l.pushed_b,lw,lh,DXGI_FORMAT_R32G32B32A32_FLOAT)) {levels_.clear();return false;}
        levels_.push_back(std::move(l));
    }
    grid_w_=w;grid_h_=h;return true;
}

inline bool SpacewarpV2::run(ID3D11DeviceContext* c,const SpacewarpV2Inputs& in,const SpacewarpV2Params& p,ID3D11RenderTargetView* target,
                             unsigned out_width,unsigned out_height) {
    if(!c || !in.colour || !in.depth || !target || !in.width || !in.height || !out_width || !out_height || in.width*static_cast<std::uint64_t>(in.height)>0x7fffffffull) return false;
    if(!grids_(in.width,in.height)) return false;
    SpacewarpV2Constants k=spacewarp_v2_constants(p,in.width,in.height,in.motion!=nullptr,in.rig!=nullptr,out_width,out_height);
    const bool vote=p.glass_vote && in.glass && in.prev_colour;k.vote[0]=vote?1.f:0.f;   // v1600
    const bool strips=vote && p.glass_strips;k.vote[2]=strips?1.f:0.f;   // v1603
    const auto upload=[&](std::uint32_t s,std::uint32_t top=0) {
        k.step[0]=s;k.step[1]=top;D3D11_MAPPED_SUBRESOURCE m{};
        if(FAILED(c->Map(constants_.Get(),0,D3D11_MAP_WRITE_DISCARD,0,&m))) return false;
        std::memcpy(m.pData,&k,sizeof k);c->Unmap(constants_.Get(),0);return true;
    };
    if(!upload(1)) return false;
    ID3D11Buffer* cbs[]{constants_.Get()};c->CSSetConstantBuffers(0,1,cbs);c->PSSetConstantBuffers(0,1,cbs);
    ID3D11ShaderResourceView* inputs[4]{in.depth,in.motion,in.rig,in.colour};c->CSSetShaderResources(0,4,inputs);
    const UINT gx=(in.width+7)/8,gy=(in.height+7)/8;
    ID3D11ShaderResourceView* depth=in.depth;c->CSSetShaderResources(13,1,&in.glass);   // (null: reads 0, no glass texel)
    c->CSSetShaderResources(14,1,&in.side);   // (null: reads 0, every held texel sided by geometry)
    {ID3D11ShaderResourceView* v[2]{in.depth,vote?in.prev_colour:nullptr};c->CSSetShaderResources(15,2,v);}   // v1600: the raw depth, the previous colour
    {ID3D11SamplerState* samplers[]{linear_.Get()};c->CSSetSamplers(0,1,samplers);}
    if(in.glass) {   // the glass layer: every later pass reads max(depth, glass) as its depth
        if(vote) {const D3D11_BOX b{0,0,0,12,1,1};c->CopySubresourceRegion(vote_buf_.Get(),0,0,0,0,vote_args_.Get(),0,&b);}   // v1602: no glass tile yet (no per-run driver copy)
        ID3D11UnorderedAccessView* u[2]{merged_.u.Get(),vote?vote_u_.Get():nullptr},*none[2]{};c->CSSetUnorderedAccessViews(6,2,u,nullptr);
        c->CSSetShader((vote?merge_vote_:merge_).Get(),nullptr,0);c->Dispatch(vote?(in.width+15)/16:gx,vote?(in.height+15)/16:gy,1);c->CSSetUnorderedAccessViews(6,2,none,nullptr);if(mark) mark(mark_ctx,"merge");
        depth=merged_.s.Get();c->CSSetShaderResources(0,1,&depth);
    }
    const auto bind_out=[&](int side) {ID3D11UnorderedAccessView* u[2]{side>=0?depth_[side].u.Get():nullptr,side>=0?index_[side].u.Get():nullptr};c->CSSetUnorderedAccessViews(0,2,u,nullptr);};
    const auto bind_in=[&](int side) {ID3D11ShaderResourceView* s[2]{side>=0?depth_[side].s.Get():nullptr,side>=0?index_[side].s.Get():nullptr};c->CSSetShaderResources(4,2,s);};
    {   // each texel's layer, then its word (RIGID); Splat, Fill and Resolve read the words as t6
        ID3D11UnorderedAccessView* none[1]{};ID3D11ShaderResourceView* nones[2]{};c->CSSetShaderResources(6,2,nones);
        ID3D11UnorderedAccessView* u0[1]{word_[0].u.Get()};c->CSSetUnorderedAccessViews(2,1,u0,nullptr);
        c->CSSetShader(classify_.Get(),nullptr,0);c->Dispatch(gx,gy,1);c->CSSetUnorderedAccessViews(2,1,none,nullptr);if(mark) mark(mark_ctx,"classify");
        ID3D11ShaderResourceView* layers[1]{word_[0].s.Get()};c->CSSetShaderResources(7,1,layers);
        ID3D11UnorderedAccessView* u1[1]{word_[1].u.Get()};c->CSSetUnorderedAccessViews(2,1,u1,nullptr);
        c->CSSetShader(edge_.Get(),nullptr,0);c->Dispatch(gx,gy,1);if(mark) mark(mark_ctx,"edge");
        if(vote) {
            if(strips) {const float zero[4]{};ID3D11UnorderedAccessView* tu[1]{tint_.u.Get()};c->ClearUnorderedAccessViewFloat(tint_.u.Get(),zero);c->CSSetUnorderedAccessViews(3,1,tu,nullptr);}   // v1603: tiles outside the vote list read invalid
            c->CSSetShaderResources(18,1,vote_s_.GetAddressOf());c->CSSetShader(vote_.Get(),nullptr,0);c->DispatchIndirect(vote_buf_.Get(),0);++votes;
            if(strips) {ID3D11UnorderedAccessView* tn[1]{};c->CSSetUnorderedAccessViews(3,1,tn,nullptr);}
            if(mark) mark(mark_ctx,"vote");
        }   // v1600: ORs THROUGH into the words Edge just wrote (typed R32_UINT UAV read)
        c->CSSetUnorderedAccessViews(2,1,none,nullptr);
        ID3D11ShaderResourceView* words[2]{word_[1].s.Get(),nullptr};c->CSSetShaderResources(6,2,words);
    }
    bind_in(-1);bind_out(0);
    {ID3D11ShaderResourceView* none17[1]{};c->CSSetShaderResources(17,1,none17);ID3D11UnorderedAccessView* u7[1]{coarse_.u.Get()};c->CSSetUnorderedAccessViews(7,1,u7,nullptr);}
    {const UINT zero[4]{},empty[4]{0xffffffffu,0xffffffffu,0xffffffffu,0xffffffffu};c->ClearUnorderedAccessViewUint(depth_[0].u.Get(),zero);c->ClearUnorderedAccessViewUint(index_[0].u.Get(),empty);if(mark) mark(mark_ctx,"clear");}   /* the Clear dispatch, as a constant clear */
    c->CSSetShader(splat_depth_.Get(),nullptr,0);c->Dispatch(gx,gy,1);
    c->CSSetShader(splat_index_.Get(),nullptr,0);c->Dispatch(gx,gy,1);
    c->CSSetShader(coarse_pass_.Get(),nullptr,0);c->Dispatch((gx+3)/4,(gy+3)/4,1);if(mark) mark(mark_ctx,"splat");
    {ID3D11UnorderedAccessView* none7[1]{};c->CSSetUnorderedAccessViews(7,1,none7,nullptr);ID3D11ShaderResourceView* s17[1]{coarse_.s.Get()};c->CSSetShaderResources(17,1,s17);}
    int side=0;
    {bind_out(-1);bind_in(0);bind_out(1);c->CSSetShader(crack_.Get(),nullptr,0);c->Dispatch(gx,gy,1);bind_out(-1);bind_in(-1);side=1;if(mark) mark(mark_ctx,"crack");}   // round 6
    if(int r[4];sw2_hole_rect(k,in.width,in.height,r)) {   // 2026-12-05 HandHole (in place on the post-Crack grid, side 1): only where the two hands' boxes meet (see sw2_hole_rect; the constants already carry the rect origin)
        bind_out(-1);bind_in(-1);bind_out(1);c->CSSetShader(hole_.Get(),nullptr,0);c->Dispatch((r[2]-r[0]+7)/8,(r[3]-r[1]+7)/8,1);bind_out(-1);if(mark) mark(mark_ctx,"hole");++holes;
    }
    {   /* the tiles still holding an EMPTY cell (side 1 is the grid now): side 0 := side 1, so both sides agree outside the list */
        const D3D11_BOX b{0,0,0,12,1,1};c->CopySubresourceRegion(vote_buf_.Get(),0,0,0,0,vote_args_.Get(),0,&b);
        ID3D11ShaderResourceView* no18[1]{};c->CSSetShaderResources(18,1,no18);
        bind_out(-1);bind_in(1);bind_out(0);ID3D11UnorderedAccessView* u7[1]{vote_u_.Get()},*n7[1]{};c->CSSetUnorderedAccessViews(7,1,u7,nullptr);
        c->CSSetShader(tile_list_.Get(),nullptr,0);c->Dispatch((in.width+15)/16,(in.height+15)/16,1);c->CSSetUnorderedAccessViews(7,1,n7,nullptr);bind_out(-1);bind_in(-1);
        c->CSSetShaderResources(18,1,vote_s_.GetAddressOf());if(mark) mark(mark_ctx,"fill list");
    }
    c->CSSetShader(fill_.Get(),nullptr,0);
    for(std::uint32_t s=1;s<=sw2_fill_max;s*=2) {
        if(!upload(s)) return false;
        bind_out(-1);bind_in(side);bind_out(1-side);c->DispatchIndirect(vote_buf_.Get(),0);bind_out(-1);bind_in(-1);side=1-side;
        if(mark) mark(mark_ctx,s==1?"fill 1":s==2?"fill 2":s==4?"fill 4":s==8?"fill 8":s==16?"fill 16":s==32?"fill 32":"fill 64");
    }
    last_side_=side;
    if(p.pull_push) {   // round 2: the world's colour pyramid (Pull0 reads the final grid t4/t5, the words t6, the colour t3)
        ID3D11UnorderedAccessView* nu[3]{};ID3D11ShaderResourceView* ns[5]{};
        ID3D11SamplerState* samplers[]{linear_.Get()};c->CSSetSamplers(0,1,samplers);bind_in(side);
        const auto out=[&](Grid* a,Grid* b,Grid* e) {ID3D11UnorderedAccessView* u[3]{a?a->u.Get():nullptr,b?b->u.Get():nullptr,e?e->u.Get():nullptr};c->CSSetUnorderedAccessViews(3,3,u,nullptr);};
        const auto groups=[](unsigned n) {return (n+7)/8;};
        out(&levels_[0].pull,&levels_[0].z,&levels_[0].pull_b);c->CSSetShader(pull0_.Get(),nullptr,0);c->Dispatch(groups(levels_[0].w),groups(levels_[0].h),1);
        c->CSSetShader(pull_.Get(),nullptr,0);
        for(std::size_t l=1;l<levels_.size();++l) {
            out(nullptr,nullptr,nullptr);ID3D11ShaderResourceView* in2[4]{levels_[l-1].pull.s.Get(),levels_[l-1].z.s.Get(),nullptr,levels_[l-1].pull_b.s.Get()};c->CSSetShaderResources(8,4,in2);
            out(&levels_[l].pull,&levels_[l].z,&levels_[l].pull_b);c->Dispatch(groups(levels_[l].w),groups(levels_[l].h),1);
        }
        out(nullptr,nullptr,nullptr);c->CSSetShaderResources(8,5,ns);c->CSSetShader(push_.Get(),nullptr,0);
        for(std::size_t l=levels_.size();l-->0;) {
            const bool top=l+1==levels_.size();if(!upload(1,top?1u:0u)) return false;
            ID3D11ShaderResourceView* in3[5]{levels_[l].pull.s.Get(),nullptr,top?nullptr:levels_[l+1].pushed.s.Get(),levels_[l].pull_b.s.Get(),top?nullptr:levels_[l+1].pushed_b.s.Get()};
            c->CSSetShaderResources(8,5,in3);out(&levels_[l].pushed,nullptr,&levels_[l].pushed_b);c->Dispatch(groups(levels_[l].w),groups(levels_[l].h),1);
            out(nullptr,nullptr,nullptr);c->CSSetShaderResources(8,5,ns);
        }
        c->CSSetUnorderedAccessViews(3,3,nu,nullptr);if(mark) mark(mark_ctx,"pull-push");
    }
    {ID3D11ShaderResourceView* nones[19]{};c->CSSetShaderResources(0,19,nones);c->CSSetShader(nullptr,nullptr,0);}
    D3D11_VIEWPORT vp{0,0,static_cast<float>(out_width),static_cast<float>(out_height),0,1};c->RSSetViewports(1,&vp);
    c->OMSetRenderTargets(1,&target,nullptr);c->OMSetBlendState(nullptr,nullptr,0xffffffff);c->OMSetDepthStencilState(nullptr,0);c->RSSetState(nullptr);
    c->IASetInputLayout(nullptr);c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->HSSetShader(nullptr,nullptr,0);c->DSSetShader(nullptr,nullptr,0);c->GSSetShader(nullptr,nullptr,0);
    c->VSSetShader(vs_.Get(),nullptr,0);c->PSSetShader(resolve_.Get(),nullptr,0);
    ID3D11ShaderResourceView* ps[16]{depth,in.motion,in.rig,in.colour,depth_[side].s.Get(),index_[side].s.Get(),word_[1].s.Get(),nullptr,nullptr,nullptr,
                                     levels_[0].pushed.s.Get(),nullptr,levels_[0].pushed_b.s.Get(),vote?in.glass:nullptr,nullptr,vote?in.depth:nullptr};c->PSSetShaderResources(0,16,ps);   // v1600: t13 glass, t15 raw depth
    {ID3D11ShaderResourceView* t19[1]{strips?tint_.s.Get():nullptr};c->PSSetShaderResources(19,1,t19);}   // v1603: the glass tint
    ID3D11SamplerState* samplers[]{linear_.Get()};c->PSSetSamplers(0,1,samplers);
    c->Draw(3,0);if(mark) mark(mark_ctx,"resolve");
    ID3D11ShaderResourceView* nones[20]{};c->PSSetShaderResources(0,20,nones);
    ++passes;return true;
}

// CPU reference of the same math (float, as the shaders), for the lab check. Images row-major; colour linear light.
struct SpacewarpV2Cpu {
    unsigned width{},height{};std::vector<float> depth;std::vector<std::array<float,4>> motion;std::vector<std::uint8_t> rig;   // motion/rig empty: unbound
    unsigned colour_width{},colour_height{};std::vector<std::array<float,4>> colour;
    std::vector<float> glass;   // SpacewarpV2Inputs::glass (empty: unbound)
    std::vector<std::uint8_t> side;   // SpacewarpV2Inputs::side (empty: unbound)
    std::vector<std::array<float,4>> prev_colour;   // SpacewarpV2Inputs::prev_colour, colour_width x colour_height (empty: unbound)
};
namespace sw2_cpu {
struct F2 {float x,y;};
struct F3 {float x,y,z;};
inline F3 operator+(F3 a,F3 b) {return {a.x+b.x,a.y+b.y,a.z+b.z};}
inline F3 operator-(F3 a,F3 b) {return {a.x-b.x,a.y-b.y,a.z-b.z};}
inline F3 operator*(F3 a,float s) {return {a.x*s,a.y*s,a.z*s};}
inline float dot(F3 a,F3 b) {return a.x*b.x+a.y*b.y+a.z*b.z;}
inline float len(F3 a) {return std::sqrt(dot(a,a));}
inline F3 xyz(const float* v) {return {v[0],v[1],v[2]};}
inline float sat(float v) {return std::clamp(v,0.f,1.f);}
constexpr std::uint32_t EMPTY=0xffffffffu,FILLED=0x80000000u,INDEX=0x7fffffffu;
constexpr unsigned STILL=0,MOVER=1,HAND0=2,HAND1=3,BODY=4,ARM0=5,ARM1=6,SKY=7,ITEM=8,RIGID=16,THROUGH=32,LAYER=15;
constexpr int DX[8]={1,-1,0,0,1,-1,1,-1},DY[8]={0,0,1,-1,1,-1,-1,1};
inline std::uint32_t bits_of(float f) {std::uint32_t u;std::memcpy(&u,&f,4);return u;}
inline float float_of(std::uint32_t u) {float f;std::memcpy(&f,&u,4);return f;}

struct Ref {
    const SpacewarpV2Cpu& in;const SpacewarpV2Constants& k;int W,H;std::vector<std::uint32_t> dg,ig;std::vector<unsigned> lw,word;
    Ref(const SpacewarpV2Cpu& i,const SpacewarpV2Constants& kk):in(i),k(kk),W(static_cast<int>(i.width)),H(static_cast<int>(i.height)) {}
    float depth(int x,int y) const {const std::size_t i=static_cast<std::size_t>(y*W+x);return in.glass.empty()?in.depth[i]:std::max(in.depth[i],in.glass[i]);}   // Merge
    bool glass(int x,int y) const {const std::size_t i=static_cast<std::size_t>(y*W+x);return !in.glass.empty() && in.glass[i]>0 && in.glass[i]>=in.depth[i];}
    std::array<float,4> mo(int x,int y) const {return in.motion.empty()?std::array<float,4>{}:in.motion[static_cast<std::size_t>(y*W+x)];}
    unsigned rig(int x,int y) const {return in.rig.empty()?0u:in.rig[static_cast<std::size_t>(y*W+x)];}
    unsigned side_of(int x,int y) const {return in.side.empty()?0u:in.side[static_cast<std::size_t>(y*W+x)];}
    unsigned rig_at(int x,int y,unsigned* sd=nullptr) const {   // RigAt (the shader's comment)
        unsigned s0=0u;unsigned& s=sd?*sd:s0;s=side_of(x,y);
        const unsigned m=rig(x,y);if(m!=0u || depth(x,y)<=1e-7f) return m;
        s=0u;
        const float a=ahead(depth(x,y));unsigned best=0u;const int dx[8]={1,-1,0,0,1,1,-1,-1},dy[8]={0,0,1,-1,1,-1,1,-1};
        for(int i=0;i<8;++i) {
            const int nx=x+dx[i],ny=y+dy[i];if(nx<0 || ny<0 || nx>=W || ny>=H) continue;
            const unsigned kn=rig(nx,ny);if(kn<252u || kn==255u) continue;
            const float an=ahead(depth(nx,ny));if(std::abs(an-a)<=.05f*an+.01f) {best=std::max(best,kn);if(s==0u && kn==253u) s=side_of(nx,ny);}
        }
        return best;
    }
    float ahead(float d) const {return k.terms[1]/(d+k.terms[0]);}
    static F3 ray(const float* t,F2 uv) {return {t[0]+uv.x*(t[1]-t[0]),t[2]+uv.y*(t[3]-t[2]),-1};}
    F3 mulM(F3 v) const {return {dot(xyz(k.M[0]),v),dot(xyz(k.M[1]),v),dot(xyz(k.M[2]),v)};}
    F3 mulMT(F3 v) const {return xyz(k.M[0])*v.x+xyz(k.M[1])*v.y+xyz(k.M[2])*v.z;}
    F3 mulCT(F3 v) const {return xyz(k.CM[0])*v.x+xyz(k.CM[1])*v.y+xyz(k.CM[2])*v.z;}
    static F3 rigid(const float (*R)[4],F3 p) {return {dot(xyz(R[0]),p)+R[0][3],dot(xyz(R[1]),p)+R[1][3],dot(xyz(R[2]),p)+R[2][3]};}
    static bool to_image(const float* t,F3 q,F2& uv) {
        uv={0,0};if(!(q.z< -1e-6f)) return false;
        const float ax=q.x/-q.z,ay=q.y/-q.z;uv={(ax-t[0])/(t[1]-t[0]),(ay-t[2])/(t[3]-t[2])};return std::abs(uv.x)<1e6f && std::abs(uv.y)<1e6f;
    }
    static bool inside(F2 s) {return s.x>=0 && s.y>=0 && s.x<1 && s.y<1;}
    F2 texel_uv(int x,int y) const {return {(static_cast<float>(x)+.5f-k.jit[0])*k.grid[2],(static_cast<float>(y)+.5f-k.jit[1])*k.grid[3]};}
    F3 source_point(int x,int y) const {return ray(k.src_tan,texel_uv(x,y))*ahead(depth(x,y));}
    void unpack(std::uint32_t i,int& x,int& y) const {i&=INDEX;x=static_cast<int>(i%static_cast<std::uint32_t>(W));y=static_cast<int>(i/static_cast<std::uint32_t>(W));}
    void nearest(F2 s,int& x,int& y) const {
        x=std::clamp(static_cast<int>(std::floor(s.x*k.grid[0]+k.jit[0])),0,W-1);y=std::clamp(static_cast<int>(std::floor(s.y*k.grid[1]+k.jit[1])),0,H-1);
    }
    static float seg(F3 p,F3 a,F3 b) {const F3 ab=b-a;const float u=sat(dot(p-a,ab)/std::max(dot(ab,ab),1e-12f));return len(p-(a+ab*u));}
    float bone_dist(unsigned s,F3 P) const {   // mirrors BoneDist()
        const float (*j)[4]=k.joint+s*16;const F3 w=xyz(j[0]);if(j[0][3]<=0) return 1e9f;
        float best=1e9f;
        for(int f=0;f<5;++f) {
            F3 a=w;
            for(int q=0;q<3;++q) {const float* c=j[1+3*f+q];if(c[3]<=0) break;best=std::min(best,seg(P,a,xyz(c))-(q==0?(f==0?.02f:.028f):.015f));a=xyz(c);}
        }
        const float* el=s==0?k.elb0:k.elb1;if(el[3]>0) best=std::min(best,seg(P,w,xyz(el))-.04f);
        return best;
    }
    unsigned hand_side(F3 P,bool arm) const {   // mirrors HandSide(): arms by palm -> elbow, held things by palm -> weapon tip
        const bool on0=k.palm0[3]>0,on1=k.palm1[3]>0;
        if(arm && k.skel[0]>0 && on0 && on1 && k.joint[0][3]>0 && k.joint[16][3]>0) return bone_dist(0,P)<=bone_dist(1,P)?HAND0:HAND1;   // 2026-12-04
        const F3 e0=arm?(k.elb0[3]>0?xyz(k.elb0):xyz(k.palm0)):(k.tip0[3]>0?xyz(k.tip0):xyz(k.palm0)),e1=arm?(k.elb1[3]>0?xyz(k.elb1):xyz(k.palm1)):(k.tip1[3]>0?xyz(k.tip1):xyz(k.palm1));
        const auto fingers=[&](F3 palm,const float* elb) {const F3 d=palm-xyz(elb);const float l=len(d);return elb[3]>0 && l>1e-4f?palm+d*(.09f/l):palm;};   // mirrors Fingers()
        const F3 a0=arm?fingers(xyz(k.palm0),k.elb0):xyz(k.palm0),a1=arm?fingers(xyz(k.palm1),k.elb1):xyz(k.palm1);
        if(on0 && on1) return seg(P,a0,e0)<=seg(P,a1,e1)?HAND0:HAND1;
        if(on0) return HAND0;
        if(on1) return HAND1;
        return BODY;
    }
    unsigned layer(int x,int y) const {return word[static_cast<std::size_t>(y*W+x)]&LAYER;}
    unsigned classify_layer(int x,int y) const {
        if(depth(x,y)<=1e-7f) return SKY;
        if(k.flags[2]) {
            unsigned sd=0u;const unsigned m=rig_at(x,y,&sd);if(m==255u) return BODY;
            if(m==251u) return ITEM;
            if(m==253u && ((sd==1u && k.palm0[3]>0) || (sd==2u && k.palm1[3]>0))) return sd==1u?HAND0:HAND1;
            if(m>=252u) {
                const unsigned s=hand_side(source_point(x,y),m==254u || m==252u);
                if((m==254u || m==252u) && ((s==HAND0 && k.elb0[3]>0) || (s==HAND1 && k.elb1[3]>0))) return s==HAND0?ARM0:ARM1;
                return s;
            }
        }
        if(k.flags[1] && k.terms[2]>0 && mo(x,y)[3]>=k.terms[3] && !glass(x,y)) return MOVER;
        return STILL;
    }
    static bool is_hand(unsigned L) {return L==HAND0 || L==HAND1 || L==ARM0 || L==ARM1;}
    F3 torso_disp(F3 P) const {
        if(k.torso[3]<=0) return rigid(k.RR,P)-P;
        const float h=dot(P-xyz(k.body_axis),xyz(k.body_up)),span=k.torso_lean[2]-k.torso_lean[1];
        const float rho=sat(k.torso_lean[0]),wt=span>.05f?rho+(1-rho)*sat((h-k.torso_lean[1])/span):1;
        return rigid(k.RR,P+xyz(k.torso)*wt)-P;
    }
    F3 body_disp(F3 P) const {
        const F3 dt=torso_disp(P);if(k.legs[0]<=0) return dt;
        float r[6],uu[6],rmin=1e30f;
        for(int c=0;c<6;++c) {
            const int i=4*(c/3)+c%3;const F3 a=xyz(k.leg_p[i]),ab=xyz(k.leg_p[i+1])-a;
            uu[c]=sat(dot(P-a,ab)/std::max(dot(ab,ab),1e-12f));r[c]=len(P-(a+ab*uu[c]))/std::max(k.leg_p[i][3],1e-4f);rmin=std::min(rmin,r[c]);
        }
        F3 sum{0,0,0};float ws=0,m=0;
        for(int j=0;j<6;++j) {
            const int i=4*(j/3)+j%3;float f=sat(2-r[j]);f=f*f*(3-2*f);m=std::max(m,f);
            const float w=f*std::exp2(-16*(r[j]-rmin));
            const F3 d0=xyz(k.leg_d[i]),d1=xyz(k.leg_d[i+1]);sum=sum+(d0+(d1-d0)*uu[j])*w;ws+=w;
        }
        if(ws<=0) return dt;
        F3 lm=sum*(1/ws),dl;const F3 rest=rigid(k.RR,P)-P;
        if(k.legs[1]>0) {const float l=len(lm);if(k.legs[2]>0 && l>k.legs[2]) lm=lm*(k.legs[2]/l);dl=rigid(k.RR,P+lm)-P;}
        else {F3 e=lm-rest;const float l=len(e);if(k.legs[2]>0 && l>k.legs[2]) e=e*(k.legs[2]/l);dl=rest+e;}
        return dt+(dl-dt)*m;
    }
    F3 arm_disp(unsigned L,F3 P) const {
        const float* pa=L==ARM0?k.palm0:k.palm1;const float* el=L==ARM0?k.elb0:k.elb1;
        const float* wr=k.joint[L==ARM0?0:16];F3 pp=xyz(pa);if(k.skel[2]>0 && wr[3]>0) pp=xyz(wr);   // 2026-12-04: u from the wrist
        const F3 ab=xyz(el)-pp;const float u=sat(dot(P-pp,ab)/std::max(dot(ab,ab),1e-8f));
        const F3 dh=(L==ARM0?rigid(k.H0,P):rigid(k.H1,P))-P,dr=rigid(k.RR,P)-P;
        return dh+(dr-dh)*u;
    }
    F3 mover_disp(int x,int y) const {
        const auto m4=mo(x,y);const F3 v{m4[0],m4[1],m4[2]};
        F3 m=F3{dot(xyz(k.W2S[0]),v),dot(xyz(k.W2S[1]),v),dot(xyz(k.W2S[2]),v)}*k.terms[2];
        const float l=len(m);if(k.jit[2]>0 && l>k.jit[2]) m=m*(k.jit[2]/l);
        return m;
    }
    F3 forward(unsigned L,int x,int y,F3 P) const {
        if(L==HAND0) return rigid(k.H0,P);
        if(L==HAND1) return rigid(k.H1,P);
        if(L==BODY) return P+body_disp(P);
        if(L==ITEM) return P+torso_disp(P);
        if(L==MOVER) return P+mover_disp(x,y);
        if(L==ARM0 || L==ARM1) return P+arm_disp(L,P);
        return P;
    }
    F3 backward(unsigned L,int x,int y,F3 X) const {
        if(L==HAND0) return rigid(k.I0,X);
        if(L==HAND1) return rigid(k.I1,X);
        if(L==ITEM) {F3 Q=rigid(k.IR,X);if(k.body_up[3]<=0 || k.torso[3]<=0) return Q;for(int i=0;i<6;++i) Q=X-torso_disp(Q);return Q;}
        if(L==BODY) {F3 Q=rigid(k.IR,X);if(k.body_up[3]<=0) return Q;for(int i=0;i<6;++i) Q=X-body_disp(Q);return Q;}
        if(L==MOVER) return X-mover_disp(x,y);
        if(L==ARM0 || L==ARM1) {F3 Q=X-arm_disp(L,X);for(int i=0;i<4;++i) Q=X-arm_disp(L,Q);return Q;}
        return X;
    }
    bool land(int x,int y,int& cx,int& cy,std::uint32_t& b) const {
        cx=cy=0;b=0;const unsigned L=layer(x,y);F3 q;
        if(L==SKY) {q=mulMT(ray(k.src_tan,texel_uv(x,y)));b=1u;}
        else {
            float pr=1;if(k.flags[2]) {const unsigned m=rig_at(x,y);pr=m==254u || m==252u?1.03f:m==253u?1.02f:m==255u || m==251u?1.01f:1.f;}
            q=mulMT(forward(L,x,y,source_point(x,y))-xyz(k.C));b=bits_of(pr/std::max(-q.z,1e-6f));
        }
        F2 o;if(!to_image(k.dst_tan,q,o)) return false;
        const float fx=std::floor(o.x*k.grid[0]),fy=std::floor(o.y*k.grid[1]);
        if(fx<0 || fy<0 || fx>=k.grid[0] || fy>=k.grid[1]) return false;
        cx=static_cast<int>(fx);cy=static_cast<int>(fy);return true;
    }
    unsigned rank(std::uint32_t idx) const {int x,y;unpack(idx,x,y);return is_hand(layer(x,y))?0u:1u;}
    static unsigned side(unsigned L) {return (L==HAND1 || L==ARM1)?1u:0u;}
    unsigned hidden(int px,int py,std::uint32_t idx,std::uint32_t bits) const {   // mirrors Hidden() in the Fill shader (bit 0 old, bit 1 skeleton)
        int tx,ty;unpack(idx,tx,ty);const unsigned L=layer(tx,ty);unsigned h=0u;
        const F3 dir=mulM(ray(k.dst_tan,{(static_cast<float>(px)+.5f)*k.grid[2],(static_cast<float>(py)+.5f)*k.grid[3]}));
        const F3 Q=backward(L,tx,ty,dir*zof(bits)+xyz(k.C));
        F2 s;if(to_image(k.src_tan,Q,s) && inside(s)) {int nx,ny;nearest(s,nx,ny);const unsigned Ln=layer(nx,ny);
            if(is_hand(Ln) && side(Ln)!=side(L) && ahead(depth(nx,ny))<.95f*(-Q.z)-.01f) h=1u;}
        const float* sb=k.skel_box[side(L)];const float ux=(static_cast<float>(px)+.5f)*k.grid[2],uy=(static_cast<float>(py)+.5f)*k.grid[3];
        const bool self=k.vote[1]>0;   // v1602: the occluder may be the seed's own side
        const bool in_box=(ux>=sb[0] && uy>=sb[1] && ux<=sb[2] && uy<=sb[3]) || zof(bits)<.19f;
        if((k.skel[1]>0 && in_box) || k.trail[0]>0) {   // bit 1 (and bit 2, 2026-12-05 trail) at the seed's true depth (Land's priority), the other rig 4 mm in front
            const unsigned m=rig_at(tx,ty);const float pr=m==254u || m==252u?1.03f:m==253u?1.02f:1.f;
            const F3 Qt=backward(L,tx,ty,dir*(zof(bits)*pr)+xyz(k.C));F2 st;
            if(to_image(k.src_tan,Qt,st) && inside(st)) {int mx,my;nearest(st,mx,my);const unsigned Lm=layer(mx,my);
                if(is_hand(Lm) && (self || side(Lm)!=side(L)) && ahead(depth(mx,my))< -Qt.z-.004f) {
                bool tr=false;F2 o;
                if(k.trail[0]>0 && side(Lm)!=side(L) && target_of(mx,my,o)) {
                    const float rx=o.x-(static_cast<float>(px)+.5f),ry=o.y-(static_cast<float>(py)+.5f),vx=static_cast<float>(mx-tx),vy=static_cast<float>(my-ty);
                    const float lm=std::sqrt(rx*rx+ry*ry),lvv=std::sqrt(vx*vx+vy*vy);
                    tr=lm>=.5f && lvv<=lm+2.f && vx*rx+vy*ry>0.f && std::abs(vx*ry-vy*rx)<=(1.f+.35f*lvv)*lm;
                }
                if(tr) {const int dx4[4]={1,-1,0,0},dy4[4]={0,0,1,-1};for(int j=0;j<4;++j) tr=tr && is_hand(layer(std::clamp(tx+dx4[j],0,W-1),std::clamp(ty+dy4[j],0,H-1)));}   // review M1.3b
                if(tr) h|=4u;
                else if(k.skel[1]>0 && in_box && bone_dist(side(L),Qt)<=((self && m==253u)?.03f:(k.skel[3]>0?.005f-hole_shrink:.005f))) h|=2u;
            }}
        }
        return h;
    }
    bool target_of(int x,int y,F2& o) const {
        const unsigned L=lw[static_cast<std::size_t>(y*W+x)];
        const F3 q=L==SKY?mulMT(ray(k.src_tan,texel_uv(x,y))):mulMT(forward(L,x,y,source_point(x,y))-xyz(k.C));
        const bool ok=to_image(k.dst_tan,q,o);o={o.x*k.grid[0],o.y*k.grid[1]};return ok;
    }
    bool same_surface(int px,int py,int nx,int ny) const {
        if(lw[static_cast<std::size_t>(py*W+px)]!=lw[static_cast<std::size_t>(ny*W+nx)]) return false;
        const float dp=depth(px,py),dn=depth(nx,ny);if(dp<=1e-7f || dn<=1e-7f) return dp<=1e-7f && dn<=1e-7f;
        const float a=ahead(dp);return std::abs(ahead(dn)-a)<=.05f*a+.01f;
    }
    void classify() {
        const std::size_t n=static_cast<std::size_t>(W*H);lw.resize(n);word.resize(n);
        for(int y=0;y<H;++y) for(int x=0;x<W;++x) lw[static_cast<std::size_t>(y*W+x)]=classify_layer(x,y);
        const int ax[4]={1,0,1,1},ay[4]={0,1,1,-1};
        for(int y=0;y<H;++y) for(int x=0;x<W;++x) {
            F2 o0;bool rigid=target_of(x,y,o0);
            for(int j=0;j<4;++j) {
                const int a0=x+ax[j],a1=y+ay[j],b0=x-ax[j],b1=y-ay[j];if(a0<0 || a1<0 || b0<0 || b1<0 || a0>=W || a1>=H || b0>=W || b1>=H) continue;
                if(same_surface(x,y,a0,a1) && same_surface(x,y,b0,b1)) continue;
                F2 oa,ob;if(!target_of(a0,a1,oa) || !target_of(b0,b1,ob)) {rigid=false;continue;}
                const float ex=oa.x+ob.x-2*o0.x,ey=oa.y+ob.y-2*o0.y;if(std::sqrt(ex*ex+ey*ey)>.25f) rigid=false;
            }
            word[static_cast<std::size_t>(y*W+x)]=lw[static_cast<std::size_t>(y*W+x)]|(rigid?RIGID:0u);
        }
        if(k.vote[0]>0) glass_vote();   // GlassVote
    }
    float glass_at(int x,int y) const {return in.glass[static_cast<std::size_t>(y*W+x)];}
    float raw_at(int x,int y) const {return in.depth[static_cast<std::size_t>(y*W+x)];}
    F3 prev_bilinear(F2 uv) const {   // the previous colour, D3D linear, clamp addressing (same size as the colour)
        const int cw=static_cast<int>(in.colour_width),ch=static_cast<int>(in.colour_height);
        const float x=uv.x*static_cast<float>(cw)-.5f,y=uv.y*static_cast<float>(ch)-.5f;const int bx=static_cast<int>(std::floor(x)),by=static_cast<int>(std::floor(y));
        const float fx=x-static_cast<float>(bx),fy=y-static_cast<float>(by);
        const auto at=[&](int i,int j) {const auto& c=in.prev_colour[static_cast<std::size_t>(std::clamp(j,0,ch-1))*in.colour_width+static_cast<std::size_t>(std::clamp(i,0,cw-1))];return F3{c[0],c[1],c[2]};};
        const F3 a=at(bx,by)*(1-fx)+at(bx+1,by)*fx,b=at(bx,by+1)*(1-fx)+at(bx+1,by+1)*fx;return a*(1-fy)+b*fy;
    }
    bool prev_at(F3 P,float w,unsigned hs,F3& rgb,F2& uv) const {   // PrevAt()
        rgb={0,0,0};uv={0,0};
        const auto* R=hs==0?k.PW:k.PH+(hs*3-3);
        const F3 X{dot(xyz(R[0]),P)+w*R[0][3],dot(xyz(R[1]),P)+w*R[1][3],dot(xyz(R[2]),P)+w*R[2][3]};
        const F3 q=xyz(k.PCM[0])*X.x+xyz(k.PCM[1])*X.y+xyz(k.PCM[2])*X.z;
        if(!to_image(k.pcol_tan,q,uv) || uv.x<0 || uv.y<0 || uv.x>=1 || uv.y>=1) return false;
        rgb=prev_bilinear(uv);return true;
    }
    unsigned held_hs(int x,int y,float gn,float rn) const {   // HeldHs()
        const unsigned hb=static_cast<unsigned>(k.vote[3]+.5f);unsigned hs=0;
        if(hb!=0u && gn>rn && rig(x,y)==253u) {const unsigned L=layer(x,y);hs=(L==HAND0 && (hb&1u))?1u:((L==HAND1 && (hb&2u))?2u:0u);}
        return hs;
    }
    unsigned vote_class(int x,int y,F3 tn={1,1,1}) const {   // VoteClass(): 0 none, 1 weak (2:1), 2 strong (4:1); tn: the tile's tint (1: the v1600 vote)
        float eg=0,er=0,mean=0;
        for(int j=0;j<9;++j) {
            const int nx=std::clamp(x+j%3-1,0,W-1),ny=std::clamp(y+j/3-1,0,H-1);
            const float gn=glass_at(nx,ny),rn=raw_at(nx,ny),dgl=std::max(gn,rn);const bool sky=rn<=1e-7f,gsky=dgl<=1e-7f;
            const F3 r=ray(k.src_tan,texel_uv(nx,ny)),c=colour(r,1);F3 a,b;F2 ua,ub;
            const unsigned hs=held_hs(nx,ny,gn,rn);
            if(!prev_at(gsky?r:r*ahead(dgl),gsky?0.f:1.f,gsky?0u:hs,a,ua) || !prev_at(sky?r:r*ahead(rn),sky?0.f:1.f,0u,b,ub)) return 0u;
            if(j==4 && std::sqrt(((ua.x-ub.x)*static_cast<float>(in.colour_width))*((ua.x-ub.x)*static_cast<float>(in.colour_width))+((ua.y-ub.y)*static_cast<float>(in.colour_height))*((ua.y-ub.y)*static_cast<float>(in.colour_height)))<1) return 0u;
            const auto l1=[](F3 u,F3 v) {return (std::abs(u.x-v.x)+std::abs(u.y-v.y)+std::abs(u.z-v.z))*(1/3.f);};
            eg+=l1(c,a);er+=l1(c,F3{b.x*tn.x,b.y*tn.y,b.z*tn.z});mean+=(std::abs(c.x)+std::abs(c.y)+std::abs(c.z))*(1/3.f);
        }
        eg/=9;er/=9;mean/=9;
        if(!(eg>.04f*mean+.004f)) return 0u;
        return er<.25f*eg?2u:(er<.5f*eg?1u:0u);
    }
    static std::uint32_t fix_c(float v) {return static_cast<std::uint32_t>(std::clamp(v,0.f,64.f)*4096.f+.5f);}
    static std::uint32_t fix_d(float v) {return static_cast<std::uint32_t>(std::clamp(v,0.f,1000.f)*1024.f+.5f);}
    std::vector<std::array<float,4>> tint;   // v1603: GlassVote's tint texture, per 16x16 tile (rgb, a 1 valid)
    std::array<float,4> tile_tint(int x,int y,float lo) const {   // TileTint(): the mean of the valid in-range T of the 3x3 tiles around texel (x,y)
        const int tx=(W+15)/16,ty=(H+15)/16;float sum[3]={0,0,0},cnt=0;
        for(int j=0;j<9;++j) {
            const int qx=(x>>4)+j%3-1,qy=(y>>4)+j/3-1;if(qx<0 || qy<0 || qx>=tx || qy>=ty) continue;
            const auto& T=tint[static_cast<std::size_t>(qy*tx+qx)];if(T[3]<.5f || T[0]<lo || T[1]<lo || T[2]<lo || T[0]>1.2f || T[1]>1.2f || T[2]>1.2f) continue;
            sum[0]+=T[0];sum[1]+=T[1];sum[2]+=T[2];cnt+=1;
        }
        return cnt>0?std::array<float,4>{sum[0]/cnt,sum[1]/cnt,sum[2]/cnt,1}:std::array<float,4>{0,0,0,0};
    }
    void glass_vote() {   // GlassVote(): every 16x16 tile that holds a glass texel (the shader's vote list)
        const int tx=(W+15)/16,ty=(H+15)/16;tint.assign(static_cast<std::size_t>(tx*ty),{0,0,0,0});const bool strips=k.vote[2]>0;
        for(int by=0;by<ty;++by) for(int bx=0;bx<tx;++bx) {
            const int x0=bx*16,y0=by*16,x1=std::min(W,x0+16),y1=std::min(H,y0+16);
            bool any=false;for(int y=y0;y<y1;++y) for(int x=x0;x<x1;++x) any=any || glass_at(x,y)>raw_at(x,y);
            if(!any) continue;
            unsigned cls[16][16]={};bool elig[16][16]={};std::uint32_t sum[10]={};
            for(int y=y0;y<y1;++y) for(int x=x0;x<x1;++x) {
                const float g0=glass_at(x,y),r0=raw_at(x,y);
                const bool still_ok=layer(x,y)==STILL && rig(x,y)==0u,held_ok=!still_ok && side_of(x,y)==0u && held_hs(x,y,g0,r0)!=0u;
                if(!(r0>1e-7f && (still_ok || held_ok) && mo(x,y)[3]<k.terms[3])) continue;
                if(g0>r0) {cls[y-y0][x-x0]=vote_class(x,y);elig[y-y0][x-x0]=true;}
                else if(strips) {const F3 c=colour(ray(k.src_tan,texel_uv(x,y)),1);sum[5]+=fix_c(c.x);sum[6]+=fix_c(c.y);sum[7]+=fix_c(c.z);++sum[8];sum[9]+=fix_d(ahead(r0));}
            }
            for(int y=y0;y<y1;++y) for(int x=x0;x<x1;++x) {
                const int lx=x-x0,ly=y-y0;const unsigned c=cls[ly][lx];if(!c) continue;
                bool thr=c==2u;
                if(strips) {unsigned ns=0,nv=0;for(int j=0;j<8;++j) {const int qx=lx+DX[j],qy=ly+DY[j];if(qx<0 || qy<0 || qx>15 || qy>15) continue;++nv;ns+=cls[qy][qx]==2u;}   // 2026-12-05 (review): mirrors GlassVote
                    thr=(c==2u && ns*4u>=nv) || (c==1u && ns*8u>=5u*nv);}
                if(!thr) continue;
                word[static_cast<std::size_t>(y*W+x)]|=THROUGH;
                if(strips) {const F3 cc=colour(ray(k.src_tan,texel_uv(x,y)),1);sum[0]+=fix_c(cc.x);sum[1]+=fix_c(cc.y);sum[2]+=fix_c(cc.z);++sum[3];sum[4]+=fix_d(ahead(raw_at(x,y)));}
            }
            if(strips) {
                const std::uint32_t gN=sum[3],wN=sum[8];std::array<float,4> o{0,0,0,0};
                if(gN>=24u && wN>=24u) {
                    const float fg=4096.f*static_cast<float>(gN),fw=4096.f*static_cast<float>(wN);
                    const F3 G{static_cast<float>(sum[0])/fg,static_cast<float>(sum[1])/fg,static_cast<float>(sum[2])/fg},Wc{static_cast<float>(sum[5])/fw,static_cast<float>(sum[6])/fw,static_cast<float>(sum[7])/fw};
                    const float dm_g=static_cast<float>(sum[4])/(1024.f*static_cast<float>(gN)),dm_w=static_cast<float>(sum[9])/(1024.f*static_cast<float>(wN));
                    const float lum_g=G.x*.2126f+G.y*.7152f+G.z*.0722f,lum_w=Wc.x*.2126f+Wc.y*.7152f+Wc.z*.0722f,lr=lum_g/std::max(lum_w,1e-4f);
                    if(lum_w>.02f && std::abs(dm_g-dm_w)<=.02f*dm_g+.01f) o={Wc.x<.03f?lr:G.x/Wc.x,Wc.y<.03f?lr:G.y/Wc.y,Wc.z<.03f?lr:G.z/Wc.z,1};
                }
                tint[static_cast<std::size_t>(by*tx+bx)]=o;
                if(o[3]>.5f && o[0]>=.2f && o[1]>=.2f && o[2]>=.2f && o[0]<=1.2f && o[1]<=1.2f && o[2]<=1.2f && (std::abs(o[0]-1)>.12f || std::abs(o[1]-1)>.12f || std::abs(o[2]-1)>.12f))   // the second round (GlassVote)
                    for(int y=y0;y<y1;++y) for(int x=x0;x<x1;++x) if(elig[y-y0][x-x0] && cls[y-y0][x-x0]==0u && vote_class(x,y,F3{o[0],o[1],o[2]})==2u) word[static_cast<std::size_t>(y*W+x)]|=THROUGH;
            }
        }
    }
    bool raw_march(F2 uv,float d0,F3& Qr,F2& s,int& mx,int& my) const {   // RawMarch()
        const F3 dir=mulM(ray(k.dst_tan,uv));Qr=dir*d0+xyz(k.C);s={0,0};mx=my=0;
        for(int i=0;i<2;++i) {
            bool ok;if(!to_image(k.src_tan,Qr,s) || !inside(s)) return false;
            const float d=depth_at(s,ok,true);if(!ok) return false;
            const float zt=-mulMT(ray(k.src_tan,s)*ahead(d)-xyz(k.C)).z;if(!(zt>1e-4f)) return false;
            Qr=dir*zt+xyz(k.C);
        }
        if(!to_image(k.src_tan,Qr,s) || !inside(s)) return false;
        nearest(s,mx,my);return true;
    }
    bool through_colour(F2 uv,F3 Q,F3& rgb) const {   // ThroughColour()
        rgb={0,0,0};F2 s;if(!to_image(k.src_tan,Q,s)) return false;
        int nx,ny;nearest(s,nx,ny);const float g=glass_at(nx,ny),r=raw_at(nx,ny);
        if(!(g>r) || r<=1e-7f || !(word[static_cast<std::size_t>(ny*W+nx)]&THROUGH)) return false;
        F3 Qr;int mx,my;if(!raw_march(uv,ahead(r),Qr,s,mx,my)) return false;
        const unsigned w=word[static_cast<std::size_t>(my*W+mx)];bool ok,lead=false;
        if(glass_at(mx,my)>raw_at(mx,my)) {
            if((w&(THROUGH|RIGID))!=(THROUGH|RIGID)) return false;
            const float gn=ahead(g),gm=ahead(glass_at(mx,my));if(std::abs(gm-gn)>.05f*gn+.02f) return false;
        } else {
            if(k.vote[2]<=0 || (w&(LAYER|RIGID))!=(STILL|RIGID)) return false;
            lead=true;
        }
        const float a=ahead(depth_at(s,ok,true));if(!ok || std::abs(a+Qr.z)>.01f*a+.005f) return false;
        if(lead) {
            const std::array<float,4> T=tile_tint((nx+mx)/2,(ny+my)/2,.2f);if(T[3]<.5f) return false;
            const F3 c=colour(Qr,1);rgb={c.x*T[0],c.y*T[1],c.z*T[2]};return true;
        }
        rgb=colour(Qr,1);return true;
    }
    bool trail_colour(F2 uv,std::uint32_t idx,float z,F3& rgb) const {   // TrailColour()
        rgb={0,0,0};int tx,ty;unpack(idx,tx,ty);if(layer(tx,ty)!=STILL || glass_at(tx,ty)>raw_at(tx,ty)) return false;
        F3 Qr;F2 s;int mx,my;if(!raw_march(uv,z,Qr,s,mx,my)) return false;
        const unsigned w=word[static_cast<std::size_t>(my*W+mx)];if(!(glass_at(mx,my)>raw_at(mx,my)) || (w&(THROUGH|RIGID))!=(THROUGH|RIGID)) return false;
        bool ok;const float a=ahead(depth_at(s,ok,true));if(!ok || std::abs(a+Qr.z)>.01f*a+.005f) return false;
        const std::array<float,4> T=tile_tint(mx,my,.35f);if(T[3]<.5f) return false;
        const F3 c=colour(Qr,1);const auto cl=[](float v) {return std::clamp(v,0.f,16.f);};rgb={cl(c.x/T[0]),cl(c.y/T[1]),cl(c.z/T[2])};return true;
    }
    static bool better(unsigned r,std::uint32_t d,std::uint32_t i,unsigned br,std::uint32_t bd,std::uint32_t bi) {
        return bi==EMPTY || r>br || (r==br && (d<bd || (d==bd && (i&INDEX)<(bi&INDEX))));
    }
    // round 6: Crack (the shader's comment)
    static bool one_surface(unsigned a,unsigned b) {return a==b || (is_hand(a) && is_hand(b));}
    void crack() {
        std::vector<std::uint32_t> d2=dg,i2=ig;const int ax[4]={1,0,1,1},ay[4]={0,1,1,-1};
        for(int y=0;y<H;++y) for(int x=0;x<W;++x) {
            const std::size_t pi=static_cast<std::size_t>(y*W+x);const float zp=ig[pi]==EMPTY?1e30f:zof(dg[pi]);
            std::uint32_t cd=0,ci=EMPTY;
            for(int k3=0;k3<4;++k3) {
                std::uint32_t ia=EMPTY,ib=EMPTY,da=0,db=0;
                for(int s=1;s<=4;++s) {
                    const int axx=x-ax[k3]*s,ayy=y-ay[k3]*s,bxx=x+ax[k3]*s,byy=y+ay[k3]*s;
                    if(ia==EMPTY && axx>=0 && ayy>=0 && axx<W && ayy<H) {const std::size_t q=static_cast<std::size_t>(ayy*W+axx);if(ig[q]!=EMPTY && zof(dg[q])<.95f*zp-.01f) {ia=ig[q];da=dg[q];}}
                    if(ib==EMPTY && bxx>=0 && byy>=0 && bxx<W && byy<H) {const std::size_t q=static_cast<std::size_t>(byy*W+bxx);if(ig[q]!=EMPTY && zof(dg[q])<.95f*zp-.01f) {ib=ig[q];db=dg[q];}}
                }
                if(ia==EMPTY || ib==EMPTY) continue;
                int tax,tay,tbx,tby;unpack(ia,tax,tay);unpack(ib,tbx,tby);
                if(!one_surface(layer(tax,tay),layer(tbx,tby)) || std::abs(tax-tbx)>2 || std::abs(tay-tby)>2) continue;
                const float za=zof(da),zb=zof(db);if(std::abs(za-zb)>.05f*std::min(za,zb)+.01f) continue;
                if(k.trail[0]>0 && side(layer(tax,tay))!=side(layer(tbx,tby)) && std::abs(za-zb)>.004f) continue;   // 2026-12-05 (trail, review S2)
                const int tmx=(tax+tbx)/2,tmy=(tay+tby)/2;const float aa=ahead(depth(tax,tay));
                if((std::abs(tax-tbx)==2 || std::abs(tay-tby)==2) && (!one_surface(layer(tmx,tmy),layer(tax,tay)) || std::abs(ahead(depth(tmx,tmy))-aa)>.05f*aa+.01f)) continue;
                const bool take_a=da>db || (da==db && (ia&INDEX)<(ib&INDEX));const std::uint32_t d=take_a?da:db,i=take_a?ia:ib;
                if(ci==EMPTY || d>cd || (d==cd && (i&INDEX)<(ci&INDEX))) {cd=d;ci=i;}
            }
            if(ci!=EMPTY) {d2[pi]=cd;i2[pi]=ci;}
        }
        dg.swap(d2);ig.swap(i2);
    }
    // 2026-12-05 (v1603): HandHole's mirror (the shader's comment); in place on dg/ig, only EMPTY -> FILLED, so a sequential loop equals the GPU
    static float ray_cap(F3 o,F3 d,F3 a,F3 b,float r) {
        const F3 ba=b-a,oa=o-a;const float baba=dot(ba,ba),bard=dot(ba,d),baoa=dot(ba,oa);
        const float aa=baba-bard*bard,bb=baba*dot(d,oa)-baoa*bard,cc=baba*dot(oa,oa)-baoa*baoa-r*r*baba,h=bb*bb-aa*cc;
        if(baba>1e-10f && h>=0 && aa>1e-10f) {const float t=(-bb-std::sqrt(h))/aa,y=baoa+t*bard;if(t>0 && y>0 && y<baba) return t;}
        float best=1e30f;
        for(int e=0;e<2;++e) {const F3 oc=e==0?oa:o-b;const float bq=dot(d,oc),hh=bq*bq-(dot(oc,oc)-r*r);if(hh>0) {const float t=-bq-std::sqrt(hh);if(t>0) best=std::min(best,t);}}
        return best<1e29f?best:-1.f;
    }
    std::size_t hole_px{},trail_px{};static constexpr float hole_shrink=.008f;
    void hand_hole() {
        int rect[4];if(!sw2_hole_rect(k,static_cast<unsigned>(W),static_cast<unsigned>(H),rect)) return;
        std::map<std::uint64_t,std::uint32_t> seeds;
        for(int y=0;y<H;++y) for(int x=0;x<W;++x) {
            if(x<rect[0] || y<rect[1] || x>=rect[2] || y>=rect[3]) continue;
            const std::size_t pi=static_cast<std::size_t>(y*W+x);if(ig[pi]!=EMPTY) continue;
            const F2 puv{(static_cast<float>(x)+.5f)*k.grid[2],(static_cast<float>(y)+.5f)*k.grid[3]};const F3 dir=mulM(ray(k.dst_tan,puv));const float il=1/len(dir);
            float bz=1e30f;unsigned bs=0;bool found=false;
            for(unsigned s=0;s<2;++s) {
                const float* sb=k.skel_box[s];if(puv.x<sb[0] || puv.y<sb[1] || puv.x>sb[2] || puv.y>sb[3] || k.joint[s*16][3]<=0) continue;
                const float (*I)[4]=s==0?k.I0:k.I1;const F3 o=rigid(I,xyz(k.C)),e=rigid(I,xyz(k.C)+dir);
                const F3 d=(e-o)*il;float t=1e30f;const F3 w=xyz(k.joint[s*16]);const float* el=s==0?k.elb0:k.elb1;
                if(el[3]>0) {const float h=ray_cap(o,d,w,xyz(el),.04f-hole_shrink);if(h>0) t=h;}
                const float* ball=k.skel_ball[s];const F3 oc=xyz(ball)-o;const float tc=dot(oc,d);
                if(dot(oc,oc)-tc*tc<=ball[3]*ball[3]) {
                    for(int f=0;f<5;++f) {F3 a=w;for(int q=0;q<3;++q) {const float* c=k.joint[s*16+1+3*f+q];if(c[3]<=0) break;const float h=ray_cap(o,d,a,xyz(c),(q==0?(f==0?.02f:.028f):.015f)-hole_shrink);if(h>0) t=std::min(t,h);a=xyz(c);}}
                }
                if(t>=1e30f) continue;
                const unsigned L=el[3]>0?(s==0?ARM0:ARM1):(s==0?HAND0:HAND1);float z=t*il;F3 Q{0,0,0};float bd=1e9f;
                Q=backward(L,0,0,dir*z+xyz(k.C));bd=bone_dist(s,Q)+hole_shrink;
                if(std::abs(bd)>.004f || z>=bz) continue;
                F2 st;if(!to_image(k.src_tan,Q,st) || !inside(st)) continue;
                int nx,ny;nearest(st,nx,ny);const float dm=depth(nx,ny);if(dm<=1e-7f || !(ahead(dm)< -Q.z-.004f)) continue;
                bz=z;bs=s;found=true;
            }
            if(!found) continue;
            const int gx=std::min(x/8*8+4,W-1),gy=std::min(y/8*8+4,H-1);   // the 8x8 group's centre (the shader's HoleSeed is shared by the group)
            std::uint32_t si=EMPTY;const std::uint64_t key=(static_cast<std::uint64_t>(gy)*static_cast<std::uint64_t>(W)+static_cast<std::uint64_t>(gx))*2+bs;
            if(const auto it=seeds.find(key);it!=seeds.end()) si=it->second;
            else {
                for(int r=1;r<=160 && si==EMPTY;r+=std::max(1,r>>2)) for(int j=0;j<8;++j) {
                    const int qx=gx+DX[j]*r,qy=gy+DY[j]*r;if(qx<0 || qy<0 || qx>=W || qy>=H) continue;
                    const std::uint32_t qi=ig[static_cast<std::size_t>(qy*W+qx)];if(qi==EMPTY || (qi&FILLED)!=0u) continue;
                    int tx,ty;unpack(qi,tx,ty);const unsigned Lq=layer(tx,ty);if(!is_hand(Lq) || side(Lq)!=bs) continue;
                    const unsigned kq=rig(tx,ty);if(kq!=254u && kq!=252u) continue;
                    si=qi;break;
                }
                seeds[key]=si;
            }
            if(si==EMPTY) continue;
            dg[pi]=bits_of(1.03f/bz);ig[pi]=si|FILLED;++hole_px;
        }
    }
    void splat_and_fill() {
        classify();const std::size_t n=static_cast<std::size_t>(W*H);dg.assign(n,0);ig.assign(n,EMPTY);
        for(int y=0;y<H;++y) for(int x=0;x<W;++x) {int cx,cy;std::uint32_t b;if(land(x,y,cx,cy,b)) {auto& d=dg[static_cast<std::size_t>(cy*W+cx)];d=std::max(d,b);}}
        for(int y=0;y<H;++y) for(int x=0;x<W;++x) {
            int cx,cy;std::uint32_t b;if(!land(x,y,cx,cy,b) || b!=dg[static_cast<std::size_t>(cy*W+cx)]) continue;
            auto& i=ig[static_cast<std::size_t>(cy*W+cx)];i=std::min(i,static_cast<std::uint32_t>(y*W+x));
        }
        crack();hand_hole();
        for(std::uint32_t s=1;s<=sw2_fill_max;s*=2) {
            std::vector<std::uint32_t> d2=dg,i2=ig;
            for(int y=0;y<H;++y) for(int x=0;x<W;++x) {
                const std::size_t p=static_cast<std::size_t>(y*W+x);if(ig[p]!=EMPTY) continue;
                std::uint32_t fd=0,fi=EMPTY;unsigned fr=0;bool ftr=false;
                for(int j=0;j<8;++j) {
                    const int nx=x+DX[j]*static_cast<int>(s),ny=y+DY[j]*static_cast<int>(s);if(nx<0 || ny<0 || nx>=W || ny>=H) continue;
                    const std::size_t q=static_cast<std::size_t>(ny*W+nx);if(ig[q]==EMPTY) continue;
                    unsigned nr=rank(ig[q]);bool tr=false;if(nr==0) {const unsigned h=s<=sw2_rig_skel_fill_max_step?hidden(x,y,ig[q],dg[q]):0u;if(((h&1u) && s<=sw2_rig_fill_max_step) || (h&6u)) nr=2;else continue;tr=(h&6u)==4u;}if(better(nr,dg[q],ig[q],fr,fd,fi)) {fd=dg[q];fi=ig[q];fr=nr;ftr=tr;}
                }
                if(k.trail[1]>0 && fi!=EMPTY && fr==1u) {   // 2026-12-06 (H3): the shader's body-majority override (Fill)
                    unsigned nb=0,nw=0,wm=0,bm=0;std::uint32_t bbi=EMPTY,bbd=0;
                    for(int j=0;j<8;++j) {
                        const int nx=x+DX[j]*static_cast<int>(s),ny=y+DY[j]*static_cast<int>(s);if(nx<0 || ny<0 || nx>=W || ny>=H) continue;
                        const std::size_t q=static_cast<std::size_t>(ny*W+nx);if(ig[q]==EMPTY) continue;int tx,ty;unpack(ig[q],tx,ty);const unsigned Lk=layer(tx,ty);
                        if(Lk==BODY || Lk==ITEM) {++nb;bm|=1u<<j;if(bbi==EMPTY || dg[q]<bbd) {bbi=ig[q];bbd=dg[q];}}
                        else if(!is_hand(Lk)) {++nw;wm|=1u<<j;}
                    }
                    const bool slit=(((wm&(wm>>1))|(bm&(bm>>1)))&0x55u)!=0u;int fx,fy;unpack(fi,fx,fy);const unsigned Lf=layer(fx,fy);
                    if(nb>0u && Lf!=BODY && Lf!=ITEM) {
                        const auto end_class=[&](int dx,int dy) {for(int r=1;r<=32;++r) {const int qx=x+dx*r,qy=y+dy*r;if(qx<0 || qy<0 || qx>=W || qy>=H) return 0u;
                            const std::uint32_t qi=ig[static_cast<std::size_t>(qy*W+qx)];if(qi==EMPTY || (qi&FILLED)) continue;int tx,ty;unpack(qi,tx,ty);const unsigned L=layer(tx,ty);if(is_hand(L)) continue;return (L==BODY || L==ITEM)?1u:2u;}return 0u;};
                        int vote=0;bool veto=false;if(s<=4u) for(int a=0;a<4 && !veto;++a) {const unsigned e1=end_class(DX[2*a],DY[2*a]),e2=end_class(DX[2*a+1],DY[2*a+1]);vote+=(e1==1u && e2==1u)?1:0;veto=veto || (e1==2u && e2==2u);}
                        if(!veto && (vote>0 || (nb>=3u && nb>nw && !slit))) {fi=bbi;fd=bbd;}
                    }
                }
                if(fi!=EMPTY) {d2[p]=fd;i2[p]=fi|FILLED;if(ftr) ++trail_px;}   // 2026-12-05 (trail): cells that took a rank-2 seed through bit 2 alone
            }
            dg.swap(d2);ig.swap(i2);
        }
    }
    static float zof(std::uint32_t b) {return b>1u?1/float_of(b):1e30f;}
    float dval(int x,int y,bool raw) const {return raw?in.depth[static_cast<std::size_t>(y*W+x)]:depth(x,y);}   // v1600: raw = the opaque depth (rawTex)
    float depth_at(F2 s,bool& ok,bool raw=false) const {
        const float x=s.x*k.grid[0]-.5f+k.jit[0],y=s.y*k.grid[1]-.5f+k.jit[1];const int bx=static_cast<int>(std::floor(x)),by=static_cast<int>(std::floor(y));
        const float fx=x-static_cast<float>(bx),fy=y-static_cast<float>(by);
        float d[4];float lo=1e30f,hi=0;bool sky=false;
        for(int j=0;j<4;++j) {
            d[j]=dval(std::clamp(bx+(j&1),0,W-1),std::clamp(by+(j>>1),0,H-1),raw);
            if(d[j]<=1e-7f) sky=true; else {const float a=ahead(d[j]);lo=std::min(lo,a);hi=std::max(hi,a);}
        }
        if(sky || hi-lo>.02f*lo+.002f) {int nx,ny;nearest(s,nx,ny);const float dn=dval(nx,ny,raw);ok=dn>1e-7f;return dn;}
        ok=true;const float a=d[0]+(d[1]-d[0])*fx,b=d[2]+(d[3]-d[2])*fx;return a+(b-a)*fy;
    }
    mutable F3 try_q0{0,0,0};   // review: Try's first hypothesis point, mirrors tryQ0
    bool try_(F2 uv,std::uint32_t idx,float z,F3& Q,unsigned& L) const {   // Q = 0 where it never got to a landing: see Try()
        int tx,ty;unpack(idx,tx,ty);L=layer(tx,ty);const F3 dir=mulM(ray(k.dst_tan,uv));F2 s;
        if(L==SKY) {Q=dir;if(!to_image(k.src_tan,Q,s) || !inside(s)) return false;int nx,ny;nearest(s,nx,ny);return layer(nx,ny)==SKY;}
        Q=backward(L,tx,ty,dir*z+xyz(k.C));try_q0=Q;
        for(int i=0;i<2;++i) {
            bool ok;if(!to_image(k.src_tan,Q,s) || !inside(s)) return false;
            const float d=depth_at(s,ok);if(!ok) {Q={0,0,0};return false;}
            const float zt=-mulMT(forward(L,tx,ty,ray(k.src_tan,s)*ahead(d))-xyz(k.C)).z;if(!(zt>1e-4f)) {Q={0,0,0};return false;}
            Q=backward(L,tx,ty,dir*zt+xyz(k.C));
        }
        bool ok;if(!to_image(k.src_tan,Q,s) || !inside(s)) return false;
        int nx,ny;nearest(s,nx,ny);if(layer(nx,ny)!=L) return false;
        const float a=ahead(depth_at(s,ok));
        return ok && std::abs(a+Q.z)<=.01f*a+.005f;
    }
    F3 load(int x,int y) const {const auto& c=in.colour[static_cast<std::size_t>(y)*in.colour_width+static_cast<std::size_t>(x)];return {c[0],c[1],c[2]};}
    F3 bilinear(F2 uv) const {   // D3D linear, clamp addressing
        const int cw=static_cast<int>(in.colour_width),ch=static_cast<int>(in.colour_height);
        const float x=uv.x*static_cast<float>(cw)-.5f,y=uv.y*static_cast<float>(ch)-.5f;const int bx=static_cast<int>(std::floor(x)),by=static_cast<int>(std::floor(y));
        const float fx=x-static_cast<float>(bx),fy=y-static_cast<float>(by);
        const auto at=[&](int i,int j) {return load(std::clamp(i,0,cw-1),std::clamp(j,0,ch-1));};
        const F3 a=at(bx,by)*(1-fx)+at(bx+1,by)*fx,b=at(bx,by+1)*(1-fx)+at(bx+1,by+1)*fx;return a*(1-fy)+b*fy;
    }
    F3 sharp(F2 uv) const {
        const float sx=static_cast<float>(in.colour_width),sy=static_cast<float>(in.colour_height);
        const auto one=[](float pos,float& t1,float& w0,float& w12,float& w3,float& t12,float& t0,float& t3,float size) {
            t1=std::floor(pos-.5f)+.5f;const float f=pos-t1;
            w0=f*(-.5f+f*(1-.5f*f));const float w1=1+f*f*(-2.5f+1.5f*f),w2=f*(.5f+f*(2-1.5f*f));w3=f*f*(-.5f+.5f*f);
            w12=w1+w2;t12=(t1+w2/w12)/size;t0=(t1-1)/size;t3=(t1+2)/size;
        };
        float t1x,w0x,w12x,w3x,t12x,t0x,t3x,t1y,w0y,w12y,w3y,t12y,t0y,t3y;
        one(uv.x*sx,t1x,w0x,w12x,w3x,t12x,t0x,t3x,sx);one(uv.y*sy,t1y,w0y,w12y,w3y,t12y,t0y,t3y,sy);
        F3 c=bilinear({t0x,t12y})*(w0x*w12y)+bilinear({t12x,t0y})*(w12x*w0y)+bilinear({t12x,t12y})*(w12x*w12y)+bilinear({t3x,t12y})*(w3x*w12y)+bilinear({t12x,t3y})*(w12x*w3y);
        c=c*(1/(w0x*w12y+w12x*w0y+w12x*w12y+w3x*w12y+w12x*w3y));
        const int bx=std::clamp(static_cast<int>(std::floor(uv.x*sx-.5f)),0,static_cast<int>(in.colour_width)-2),by=std::clamp(static_cast<int>(std::floor(uv.y*sy-.5f)),0,static_cast<int>(in.colour_height)-2);
        const F3 a00=load(bx,by),a10=load(bx+1,by),a01=load(bx,by+1),a11=load(bx+1,by+1);
        const auto cl=[](float v,float a,float b,float cc,float d) {return std::clamp(v,std::min(std::min(a,b),std::min(cc,d)),std::max(std::max(a,b),std::max(cc,d)));};
        return {cl(c.x,a00.x,a10.x,a01.x,a11.x),cl(c.y,a00.y,a10.y,a01.y,a11.y),cl(c.z,a00.z,a10.z,a01.z,a11.z)};
    }
    F3 colour(F3 P,unsigned mode) const {
        F2 c;if(!to_image(k.col_tan,mulCT(P),c)) return {0,0,0};c={sat(c.x),sat(c.y)};
        if(mode==0) return load(std::min(static_cast<int>(c.x*static_cast<float>(in.colour_width)),static_cast<int>(in.colour_width)-1),
                              std::min(static_cast<int>(c.y*static_cast<float>(in.colour_height)),static_cast<int>(in.colour_height)-1));
        return mode==2 && k.jit[3]>0?sharp(c):bilinear(c);
    }
    F3 surface_colour(F3 Q,unsigned L,unsigned max_mode=2) const {
        F2 s;if(!to_image(k.src_tan,Q,s)) return colour(Q,0);
        int nx,ny;nearest(s,nx,ny);
        const unsigned wn=word[static_cast<std::size_t>(ny*W+nx)];
        if((wn&RIGID) && (k.vote[1]<=0 || (wn&LAYER)==L)) {   // 2026-12-05 (v1603, self_occlusion): the shortcut only for layer L's own texel
            bool wide=true;
            for(int j=0;j<8;++j) wide=wide && (word[static_cast<std::size_t>(std::clamp(ny+DY[j],0,H-1)*W+std::clamp(nx+DX[j],0,W-1))]&RIGID)!=0;
            return colour(Q,std::min(wide?2u:1u,max_mode));
        }
        const float a=-Q.z;float best=1e30f;int bx=nx,by=ny;
        for(int j=0;j<25;++j) {
            const int mx=nx+j%5-2,my=ny+j/5-2;if(mx<0 || my<0 || mx>=W || my>=H) continue;
            const unsigned w=word[static_cast<std::size_t>(my*W+mx)];if((w&LAYER)!=L || !(w&RIGID)) continue;
            if(L!=SKY && std::abs(ahead(depth(mx,my))-a)>.05f*a+.01f) continue;
            const F2 t=texel_uv(mx,my);const float ex=t.x*k.grid[0]-s.x*k.grid[0],ey=t.y*k.grid[1]-s.y*k.grid[1],d2=ex*ex+ey*ey;
            if(d2<best) {best=d2;bx=mx;by=my;}
        }
        if(best>=1e30f) return colour(Q,0);
        return colour(L==SKY?ray(k.src_tan,texel_uv(bx,by)):source_point(bx,by),0);
    }
    F3 seed_colour(std::uint32_t idx) const {int x,y;unpack(idx,x,y);const unsigned L=layer(x,y);return surface_colour(L==SKY?ray(k.src_tan,texel_uv(x,y)):source_point(x,y),L);}
    // pull-push pyramid (levels 1..): pull (rgb, weight), z, pushed
    // pull-push pyramids (levels 1..): per group (0 the static world, 1 the body) pull (rgb, weight), z, pushed
    struct Lv {int w,h;std::array<std::vector<std::array<float,4>>,2> pull,pushed;std::array<std::vector<float>,2> z;};std::vector<Lv> lv;
    static void pull_mean(const F3* c,const float* w,const float* z,std::array<float,4>& o,float& oz) {
        float zmax=0;for(int j=0;j<4;++j) if(w[j]>0) zmax=std::max(zmax,z[j]);
        F3 sum{0,0,0};float ws=0,zs=0;
        for(int j=0;j<4;++j) if(w[j]>0 && z[j]>=.9f*zmax) {sum=sum+c[j]*w[j];ws+=w[j];zs+=z[j]*w[j];}
        if(ws>0) {o={sum.x/ws,sum.y/ws,sum.z/ws,std::min(ws,1.f)};oz=zs/ws;} else {o={0,0,0,0};oz=0;}
    }
    static F3 load_bilinear(const Lv& l,int g,float x,float y) {
        const int bx=static_cast<int>(std::floor(x)),by=static_cast<int>(std::floor(y));const float fx=x-static_cast<float>(bx),fy=y-static_cast<float>(by);
        const auto at=[&](int i,int j) {const auto& v=l.pushed[static_cast<std::size_t>(g)][static_cast<std::size_t>(std::clamp(j,0,l.h-1)*l.w+std::clamp(i,0,l.w-1))];return F3{v[0],v[1],v[2]};};
        const F3 a=at(bx,by)+(at(bx+1,by)-at(bx,by))*fx,d=at(bx,by+1)+(at(bx+1,by+1)-at(bx,by+1))*fx;return a+(d-a)*fy;
    }
    void pull_push() {
        lv.clear();
        for(int w=W,h=H;w>1 || h>1 || lv.empty();) {
            w=(w+1)/2;h=(h+1)/2;Lv l{w,h,{},{},{}};const std::size_t n=static_cast<std::size_t>(w*h);
            for(int g=0;g<2;++g) {l.pull[static_cast<std::size_t>(g)].resize(n);l.pushed[static_cast<std::size_t>(g)].resize(n);l.z[static_cast<std::size_t>(g)].resize(n);}
            lv.push_back(std::move(l));
        }
        for(std::size_t li=0;li<lv.size();++li) {
            Lv& l=lv[li];
            for(int y=0;y<l.h;++y) for(int x=0;x<l.w;++x) {
                F3 c[2][4];float w[2][4],z[2][4];
                for(int j=0;j<4;++j) {
                    const int qx=x*2+(j&1),qy=y*2+(j>>1);for(int g=0;g<2;++g) {c[g][j]={0,0,0};w[g][j]=0;z[g][j]=0;}
                    if(li==0) {
                        if(qx>=W || qy>=H) continue;
                        const std::uint32_t idx=ig[static_cast<std::size_t>(qy*W+qx)];if(idx==EMPTY || (idx&FILLED)) continue;
                        int tx,ty;unpack(idx,tx,ty);const unsigned L=layer(tx,ty);if(L!=STILL && L!=SKY && L!=BODY && L!=ITEM) continue;
                        const int g=L==BODY || L==ITEM?1:0;
                        c[g][j]=surface_colour(L==SKY?ray(k.src_tan,texel_uv(tx,ty)):source_point(tx,ty),L,1);w[g][j]=1;z[g][j]=zof(dg[static_cast<std::size_t>(qy*W+qx)]);
                    } else {
                        const Lv& f=lv[li-1];if(qx>=f.w || qy>=f.h) continue;
                        for(int g=0;g<2;++g) {const std::size_t q=static_cast<std::size_t>(qy*f.w+qx);const auto& v=f.pull[static_cast<std::size_t>(g)][q];
                            c[g][j]={v[0],v[1],v[2]};w[g][j]=v[3];z[g][j]=f.z[static_cast<std::size_t>(g)][q];}
                    }
                }
                const std::size_t o=static_cast<std::size_t>(y*l.w+x);
                for(int g=0;g<2;++g) pull_mean(c[g],w[g],z[g],l.pull[static_cast<std::size_t>(g)][o],l.z[static_cast<std::size_t>(g)][o]);
            }
        }
        for(std::size_t li=lv.size();li-->0;) {
            Lv& l=lv[li];const bool top=li+1==lv.size();
            for(int g=0;g<2;++g) for(int y=0;y<l.h;++y) for(int x=0;x<l.w;++x) {
                const auto& own=l.pull[static_cast<std::size_t>(g)][static_cast<std::size_t>(y*l.w+x)];const F3 o{own[0],own[1],own[2]};
                const F3 up=top?o:load_bilinear(lv[li+1],g,(static_cast<float>(x)+.5f)*.5f-.5f,(static_cast<float>(y)+.5f)*.5f-.5f);
                const F3 r=up+(o-up)*sat(own[3]);l.pushed[static_cast<std::size_t>(g)][static_cast<std::size_t>(y*l.w+x)]={r.x,r.y,r.z,1};
            }
        }
    }
    static bool drawn(std::uint32_t i) {return i!=EMPTY && (i&FILLED)==0;}
    bool border_extend(F2 uv,int cx,int cy,F3& rgb) const {
        rgb={0,0,0};int d=cx,dx=-1,dy=0;
        if(W-1-cx<d) {d=W-1-cx;dx=1;dy=0;}
        if(cy<d) {d=cy;dx=0;dy=-1;}
        if(H-1-cy<d) {d=H-1-cy;dx=0;dy=1;}
        if(d>64) return false;
        for(int k3=0;k3<=d;++k3) if(drawn(ig[static_cast<std::size_t>((cy+dy*k3)*W+cx+dx*k3)])) return false;
        std::uint32_t seed=EMPTY;float zs=0;
        for(int j=1;j<=64;++j) {
            const int x=cx-dx*j,y=cy-dy*j;if(x<0 || y<0 || x>=W || y>=H) break;
            const std::uint32_t i=ig[static_cast<std::size_t>(y*W+x)];if(drawn(i)) {seed=i;zs=zof(dg[static_cast<std::size_t>(y*W+x)]);break;}
        }
        if(seed==EMPTY) return false;
        int tx,ty;unpack(seed,tx,ty);const unsigned L=layer(tx,ty);const F3 r=mulM(ray(k.dst_tan,uv));
        const F3 Q=L==SKY?r:backward(L,tx,ty,r*zs+xyz(k.C));
        F2 s;if(!to_image(k.src_tan,Q,s)) return false;
        s={std::clamp(s.x,.5f*k.grid[2],1-.5f*k.grid[2]),std::clamp(s.y,.5f*k.grid[3],1-.5f*k.grid[3])};
        rgb=colour(ray(k.src_tan,s),1);return true;
    }
    F3 resolve(F2 uv) const {
        const int cx=std::min(static_cast<int>(uv.x*k.grid[0]),W-1),cy=std::min(static_cast<int>(uv.y*k.grid[1]),H-1);
        const std::uint32_t idx=ig[static_cast<std::size_t>(cy*W+cx)];
        if(idx==EMPTY) {F3 e;return border_extend(uv,cx,cy,e)?e:colour(mulM(ray(k.dst_tan,uv)),2);}
        std::uint32_t ni=EMPTY,nd=0,bi=EMPTY,bd=0;unsigned br=0;
        for(int j=0;j<9;++j) {
            const int qx=cx+j%3-1,qy=cy+j/3-1;if(qx<0 || qy<0 || qx>=W || qy>=H) continue;
            const std::size_t q=static_cast<std::size_t>(qy*W+qx);const std::uint32_t qi=ig[q];if(qi==EMPTY) continue;
            int tx,ty;unpack(qi,tx,ty);const std::uint32_t qd=dg[q];const unsigned qr=is_hand(layer(tx,ty))?0u:1u;
            if(ni==EMPTY || qd>nd || (qd==nd && (qi&INDEX)<(ni&INDEX))) {ni=qi;nd=qd;}
            if(better(qr,qd,qi,br,bd,bi)) {bi=qi;bd=qd;br=qr;}
        }
        F3 Q{0,0,0};unsigned L=0;bool triedB=false;bool done=try_(uv,ni,zof(nd),Q,L);
        if(!done && k.vote[1]>0 && is_hand(L)) {   // v1602 (B), mirrors Resolve()
            F2 sl;if(to_image(k.src_tan,Q,sl) && inside(sl)) {
                int nx,ny;nearest(sl,nx,ny);const unsigned Ls=layer(nx,ny);
                if(is_hand(Ls) && side(L)==side(Ls)) {
                    const float dl=ahead(depth(nx,ny));   // review: also the HYPOTHESIS point (try_q0 at the seed's true depth), mirrors Resolve()
                    int sx,sy;unpack(ni,sx,sy);const unsigned kq=rig(sx,sy);const float pr=(kq==254u || kq==252u)?1.03f:(kq==253u?1.02f:1.0f);
                    if(dl<std::max(-Q.z,-try_q0.z*pr)-.004f) {Q=ray(k.src_tan,sl)*dl;L=Ls;done=true;}}}}
        if(!done && (idx&INDEX)!=(ni&INDEX)) done=try_(uv,idx,zof(dg[static_cast<std::size_t>(cy*W+cx)]),Q,L);
        if(!done && (bi&INDEX)!=(ni&INDEX) && (bi&INDEX)!=(idx&INDEX)) {done=try_(uv,bi,zof(bd),Q,L);triedB=true;}
        if(done) {F3 th;if(k.vote[0]>0 && (L==STILL || (k.vote[3]>0 && (L==HAND0 || L==HAND1))) && through_colour(uv,Q,th)) return th;return surface_colour(Q,L);}   // v1600
        {F3 tc;if(k.vote[0]>0 && k.vote[2]>0 && trail_colour(uv,idx,zof(dg[static_cast<std::size_t>(cy*W+cx)]),tc)) return tc;}   // v1603: a wall pixel the glass left
        F3 e;if((idx&FILLED) && border_extend(uv,cx,cy,e)) return e;
        if(k.vote[1]>0 && br>0 && triedB && L!=SKY && (idx&FILLED) && !(([&]{int ix,iy;unpack(idx,ix,iy);return is_hand(layer(ix,iy));})())) {   // 2026-12-05 the rim, mirrors Resolve()
            F2 sr;int nx,ny;if(to_image(k.src_tan,Q,sr) && inside(sr) && (nearest(sr,nx,ny),is_hand(layer(nx,ny)))) {
                const float a=-Q.z;bool rim=false;
                for(int j=0;j<9 && !rim;++j) {
                    const int mx=nx+j%3-1,my=ny+j/3-1;if(mx<0 || my<0 || mx>=W || my>=H || layer(mx,my)!=L || !(word[static_cast<std::size_t>(my*W+mx)]&RIGID)) continue;
                    if(std::abs(ahead(depth(mx,my))-a)<=.05f*a+.01f) rim=true;
                }
                if(rim) return surface_colour(Q,L);
            }
        }
        if(!(idx&FILLED)) return seed_colour(idx);
        {int tx,ty;unpack(idx,tx,ty);if(is_hand(layer(tx,ty))) return seed_colour(idx);}   // filled from a hidden rig seed
        if(br>0 && k.flags[0]) {int tx,ty;unpack(bi,tx,ty);unsigned lb=layer(tx,ty);
            if(k.trail[1]>0 && lb!=BODY && lb!=ITEM && (idx&FILLED)) {int ix,iy;unpack(idx,ix,iy);const unsigned li=layer(ix,iy);   // 2026-12-06 (H3): mirrors Resolve's body-pyramid test
                if(li==BODY || li==ITEM) {unsigned nb=0,nw=0;for(int j=0;j<9;++j) {const int qx=cx+j%3-1,qy=cy+j/3-1;if(qx<0 || qy<0 || qx>=W || qy>=H) continue;const std::uint32_t qi=ig[static_cast<std::size_t>(qy*W+qx)];if(qi==EMPTY) continue;int tx2,ty2;unpack(qi,tx2,ty2);const unsigned lq=layer(tx2,ty2);if(lq==BODY || lq==ITEM) ++nb;else if(!is_hand(lq)) ++nw;}
                    if(nb>=3u && nb>nw) lb=li;}}
            return load_bilinear(lv[0],lb==BODY || lb==ITEM?1:0,uv.x*k.grid[0]*.5f-.5f,uv.y*k.grid[1]*.5f-.5f);}
        return seed_colour(br>0?bi:idx);
    }
};
} // namespace sw2_cpu

// The generated image (out_width x out_height, RGBA, linear unless encode_srgb) as the GPU passes make it.
inline std::vector<std::array<float,4>> spacewarp_v2_reference(const SpacewarpV2Cpu& in,const SpacewarpV2Params& p,unsigned out_width,unsigned out_height,std::size_t* trail_px=nullptr) {   // trail_px (2026-12-05): cells the trail bit filled
    SpacewarpV2Constants k=spacewarp_v2_constants(p,in.width,in.height,!in.motion.empty(),!in.rig.empty(),out_width,out_height);
    k.vote[0]=p.glass_vote && !in.glass.empty() && !in.prev_colour.empty()?1.f:0.f;   // v1600
    k.vote[2]=k.vote[0]>0 && p.glass_strips?1.f:0.f;   // v1603
    sw2_cpu::Ref r(in,k);r.splat_and_fill();if(trail_px) *trail_px=r.trail_px;if(p.pull_push) r.pull_push();
    std::vector<std::array<float,4>> out(static_cast<std::size_t>(out_width)*out_height);
    for(unsigned y=0;y<out_height;++y) for(unsigned x=0;x<out_width;++x) {
        sw2_cpu::F3 c=r.resolve({(static_cast<float>(x)+.5f)*k.out[2],(static_cast<float>(y)+.5f)*k.out[3]});
        if(p.encode_srgb) {const auto e=[](float v) {return v<=.0031308f?v*12.92f:1.055f*std::pow(std::max(v,1e-8f),1/2.4f)-.055f;};c={e(c.x),e(c.y),e(c.z)};}
        out[static_cast<std::size_t>(y)*out_width+x]={c.x,c.y,c.z,1};
    }
    return out;
}
} // namespace d2vr
