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
#include <cmath>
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
};
static_assert(sizeof(SpacewarpV2Constants)%16==0,"constant buffer size");
inline constexpr std::uint32_t sw2_fill_max=64;   // fill steps 1, 2, 4 .. 64: holes up to 127 cells
inline constexpr std::uint32_t sw2_rig_fill_max_step=4;   // 2026-12-02: a rig seed may fill only at steps 1, 2, 4 (reach 7 cells; the HLSL Fill repeats the 4)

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
    f4(k.out,ow,oh,1.0/ow,1.0/oh);k.step[0]=1;
    if(p.body_on && (p.torso_on || p.legs_on)) {
        f4(k.body_up,p.body_up[0],p.body_up[1],p.body_up[2],1);f4(k.body_axis,p.body_axis[0],p.body_axis[1],p.body_axis[2],0);
        if(p.torso_on) {f4(k.torso,p.torso_step[0],p.torso_step[1],p.torso_step[2],1);f4(k.torso_lean,p.torso_rho,p.torso_pelvis_h,p.torso_neck_h,0);}
        if(p.legs_on) {f4(k.legs,1,p.legs_local?1:0,p.leg_cap,0);
            for(int i=0;i<8;++i) {f4(k.leg_p[i],p.leg_point[i][0],p.leg_point[i][1],p.leg_point[i][2],p.leg_point[i][3]);f4(k.leg_d[i],p.leg_step[i][0],p.leg_step[i][1],p.leg_step[i][2],0);}}
    }
    return k;
}

class SpacewarpV2 {
public:
    explicit SpacewarpV2(ID3D11Device* device);
    static const std::string& shader_source();
    // Draws the generated image into `target` (out_width x out_height). false: bad inputs or a resource could not be made.
    bool run(ID3D11DeviceContext* c,const SpacewarpV2Inputs& in,const SpacewarpV2Params& p,ID3D11RenderTargetView* target,unsigned out_width,unsigned out_height);
    ID3D11Texture2D* cells() const {return index_[last_side_].t.Get();}   // seed index | FILLED (bit 31), or EMPTY
    std::uint64_t passes{};
private:
    template<class T> using Ptr=Microsoft::WRL::ComPtr<T>;
    struct Grid {Ptr<ID3D11Texture2D> t;Ptr<ID3D11UnorderedAccessView> u;Ptr<ID3D11ShaderResourceView> s;};
    bool grids_(unsigned w,unsigned h);
    Ptr<ID3D11Device> device_;
    Ptr<ID3D11ComputeShader> merge_,classify_,edge_,clear_,splat_depth_,splat_index_,crack_,fill_,pull0_,pull_,push_;Ptr<ID3D11VertexShader> vs_;Ptr<ID3D11PixelShader> resolve_;
    Ptr<ID3D11Buffer> constants_;Ptr<ID3D11SamplerState> linear_;
    std::array<Grid,2> depth_,index_,word_;Grid merged_;unsigned grid_w_{},grid_h_{};int last_side_{};   // word_: [0] layers, [1] words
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
RWTexture2D<float> mergedOut : register(u6);//  Merge: max(depth, glass), bound as depthTex for every later pass
RWTexture2D<float4> pyrOut : register(u3);
RWTexture2D<float2> zOut : register(u4);
RWTexture2D<float4> pyrOutB : register(u5);
SamplerState linearClamp : register(s0);
RWTexture2D<uint> depthOut : register(u0);
RWTexture2D<uint> indexOut : register(u1);
RWTexture2D<uint> wordOut : register(u2);
static const uint EMPTY=0xffffffffu, FILLED=0x80000000u, INDEX=0x7fffffffu;
static const uint STILL=0u, MOVER=1u, HAND0=2u, HAND1=3u, BODY=4u, ARM0=5u, ARM1=6u, SKY=7u, ITEM=8u, RIGID=16u, LAYER=15u;
static const int2 DIRS[8]={int2(1,0),int2(-1,0),int2(0,1),int2(0,-1),int2(1,1),int2(-1,-1),int2(1,-1),int2(-1,1)};

float Ahead(float d) {return terms.y/(d+terms.x);}
float Z(uint bits) {return bits>1u?1/asfloat(bits):1e30;}   // a grid cell's target distance (sky: far)
float3 Ray(float4 t,float2 uv) {return float3(t.x+uv.x*(t.y-t.x),t.z+uv.y*(t.w-t.z),-1);}
float3 MulM(float3 v) {return float3(dot(M[0].xyz,v),dot(M[1].xyz,v),dot(M[2].xyz,v));}
float3 MulMT(float3 v) {return M[0].xyz*v.x+M[1].xyz*v.y+M[2].xyz*v.z;}
float3 MulCT(float3 v) {return CM[0].xyz*v.x+CM[1].xyz*v.y+CM[2].xyz*v.z;}
float3 Rigid(float4 R[3],float3 p) {return float3(dot(R[0].xyz,p)+R[0].w,dot(R[1].xyz,p)+R[1].w,dot(R[2].xyz,p)+R[2].w);}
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
uint HandSide(float3 P,bool arm) {
    const bool on0=palm0.w>0,on1=palm1.w>0;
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
    const float4 pa=L==ARM0?palm0:palm1,el=L==ARM0?elb0:elb1;
    const float3 ab=el.xyz-pa.xyz; const float u=saturate(dot(P-pa.xyz,ab)/max(dot(ab,ab),1e-8));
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
[numthreads(8,8,1)] void Merge(uint3 id : SV_DispatchThreadID) {   // depthTex: the raw depth here
    if(any(id.xy>=uint2(grid.xy))) return; mergedOut[id.xy]=max(depthTex[id.xy],glassTex[id.xy]);
}
[numthreads(8,8,1)] void Classify(uint3 id : SV_DispatchThreadID) {
    if(any(id.xy>=uint2(grid.xy))) return; wordOut[id.xy]=ClassifyLayer(id.xy);
}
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
bool Hidden(int2 p,uint idx,uint bits) {
    const uint2 t=Unpack(idx); const uint L=LayerOf(t); float2 s;
    const float3 Q=Backward(L,t,MulM(Ray(dstTan,(float2(p)+.5)*grid.zw))*Z(bits)+C.xyz);
    if(!ToImage(srcTan,Q,s) || !Inside(s)) return false;
    const uint2 n=Nearest(s); const uint Ln=LayerOf(n);
    return IsHand(Ln) && Side(Ln)!=Side(L) && Ahead(depthTex[n])<.95*(-Q.z)-.01;
}
// a candidate seed: higher rank, then farther (smaller 1/z bits), then the lower texel index
bool Better(uint r,uint d,uint i,uint br,uint bd,uint bi) {return bi==EMPTY || r>br || (r==br && (d<bd || (d==bd && (i&INDEX)<(bi&INDEX))));}
[numthreads(8,8,1)] void Fill(uint3 id : SV_DispatchThreadID) {
    const int2 p=int2(id.xy); if(any(p>=int2(grid.xy))) return;
    uint bd=depthIn[p],bi=indexIn[p];
    if(bi==EMPTY) {
        uint fd=0,fi=EMPTY,fr=0; const int s=int(step.x);
        [unroll] for(int k=0;k<8;++k) {
            const int2 n=p+DIRS[k]*s; if(any(n<0) || any(n>=int2(grid.xy))) continue;
            const uint ni=indexIn[n]; if(ni==EMPTY) continue;
            const uint nd=depthIn[n]; uint nr=Rank(ni);
            if(nr==0u) {if(step.x<=4u && Hidden(p,ni,nd)) nr=2u; else continue;}   // round 2: never the rig (a crack in a hand: Resolve tries its cells), unless it was hidden (4 = sw2_rig_fill_max_step)
            if(Better(nr,nd,ni,fr,fd,fi)) {fd=nd;fi=ni;fr=nr;}
        }
        if(fi!=EMPTY) {bd=fd;bi=fi|FILLED;}
    }
    depthOut[p]=bd; indexOut[p]=bi;
}
)HLSL"
R"HLSL(  // (split: MSVC caps one string literal at 16 KB)
struct Vertex {float4 position : SV_POSITION; float2 uv : TEXCOORD0;};
Vertex FullVS(uint id : SV_VertexID) {Vertex v; v.uv=float2((id<<1)&2,id&2); v.position=float4(v.uv*float2(2,-2)+float2(-1,1),0,1); return v;}
// the source's device depth at uv s, bilinear on the jittered grid (exact on a plane), the nearest texel where the 2x2 straddle an edge
float DepthAt(float2 s,out bool ok) {
    const float2 x=s*grid.xy-.5+jit.xy; const int2 b=int2(floor(x)); const float2 f=x-float2(b);
    float d[4]; float lo=1e30,hi=0; bool sky=false;
    [unroll] for(int k=0;k<4;++k) {
        d[k]=depthTex[clamp(b+int2(k&1,k>>1),int2(0,0),int2(grid.xy)-1)];
        if(d[k]<=1e-7) sky=true; else {const float a=Ahead(d[k]); lo=min(lo,a); hi=max(hi,a);}
    }
    if(sky || hi-lo>.02*lo+.002) {const float dn=depthTex[Nearest(s)]; ok=dn>1e-7; return dn;}
    ok=true; return lerp(lerp(d[0],d[1],f.x),lerp(d[2],d[3],f.x),f.y);
}
// The output pixel (target uv) as seed idx's layer at target distance z: moved back by that layer's motion into the source, refined twice
// on the source depth; true when the source shows that layer there at that depth. Q: the source point (sky: a direction).
bool Try(float2 uv,uint idx,float z,out float3 Q,out uint L) {
    const uint2 t=Unpack(idx); L=LayerOf(t); const float3 dir=MulM(Ray(dstTan,uv)); float2 s;
    if(L==SKY) {Q=dir; return ToImage(srcTan,Q,s) && Inside(s) && LayerOf(Nearest(s))==SKY;}
    Q=Backward(L,t,dir*z+C.xyz);
    [unroll] for(int i=0;i<2;++i) {
        bool ok; if(!ToImage(srcTan,Q,s) || !Inside(s)) return false;
        const float d=DepthAt(s,ok); if(!ok) return false;
        const float zt=-MulMT(Forward(L,t,Ray(srcTan,s)*Ahead(d))-C.xyz).z; if(!(zt>1e-4)) return false;
        Q=Backward(L,t,dir*zt+C.xyz);
    }
    bool ok; if(!ToImage(srcTan,Q,s) || !Inside(s) || LayerOf(Nearest(s))!=L) return false;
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
    if(wordTex[n]&RIGID) {   // round 3: Catmull-Rom only where the 3x3 around is RIGID too (its taps reach 2 texels), else bilinear
        bool wide=true;
        [unroll] for(int k=0;k<8;++k) wide=wide && (wordTex[clamp(n+DIRS[k],int2(0,0),int2(grid.xy)-1)]&RIGID)!=0u;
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
float3 SeedColour(uint idx) {const uint2 t=Unpack(idx); const uint L=LayerOf(t); return SurfaceColour(L==SKY?Ray(srcTan,TexelUv(t)):SourcePoint(t),L);}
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
        uint ni=EMPTY,nd=0,bi=EMPTY,bd=0,br=0;   // the 3x3 cells' nearest seed, and the farthest (not a hand's first)
        [unroll] for(int j=0;j<9;++j) {
            const int2 q=int2(cell)+int2(j%3-1,j/3-1); if(any(q<0) || any(q>=int2(grid.xy))) continue;
            const uint qi=indexIn[q]; if(qi==EMPTY) continue;
            const uint qd=depthIn[q],qr=IsHand(LayerOf(Unpack(qi)))?0u:1u;
            if(ni==EMPTY || qd>nd || (qd==nd && (qi&INDEX)<(ni&INDEX))) {ni=qi;nd=qd;}
            if(Better(qr,qd,qi,br,bd,bi)) {bi=qi;bd=qd;br=qr;}
        }
        // (fxc does not short-circuit && : each Try sits in its own if, or a later one would overwrite Q and L)
        float3 Q; uint L; bool done=Try(uv,ni,Z(nd),Q,L);
        if(!done && (idx&INDEX)!=(ni&INDEX)) done=Try(uv,idx,Z(depthIn[cell]),Q,L);
        if(!done && (bi&INDEX)!=(ni&INDEX) && (bi&INDEX)!=(idx&INDEX)) done=Try(uv,bi,Z(bd),Q,L);
        bool edge=false; if(!done && (idx&FILLED)!=0u) edge=BorderExtend(uv,int2(cell),rgb);   // content entering from outside the frame
        if(done) rgb=SurfaceColour(Q,L);
        else if(edge) {}
        else if((idx&FILLED)==0u) rgb=SeedColour(idx);   // round 6: a surface landed in this cell: its own colour, never the background
        else if(IsHand(LayerOf(Unpack(idx)))) rgb=SeedColour(idx);   // 2026-12-02: filled from a hidden rig seed (Fill): its colour, not the world pyramid
        else if(br>0u && flags.x!=0u) {   // uncovered: the background pyramid of the farthest seed's group
            const uint lb=LayerOf(Unpack(bi)); if(lb==BODY || lb==ITEM) rgb=LoadBilinear(coarseInB,uv*grid.xy*.5-.5); else rgb=LoadBilinear(coarseIn,uv*grid.xy*.5-.5);
        }
        else rgb=SeedColour(br>0u?bi:idx);   // the background's own colour (all hands around: the hand's)
    }
    if(flags.w!=0u) rgb=rgb<=.0031308?rgb*12.92:1.055*pow(max(rgb,1e-8),1/2.4)-.055;
    return float4(rgb,1);
}
)HLSL";return text;}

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
    cs("Merge",merge_);cs("Pull0",pull0_);cs("Pull",pull_);cs("Push",push_);cs("Classify",classify_);cs("Edge",edge_);cs("Clear",clear_);cs("SplatDepth",splat_depth_);cs("SplatIndex",splat_index_);cs("Crack",crack_);cs("Fill",fill_);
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
    grid_w_=grid_h_=0;merged_={};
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
    if(!make(merged_,w,h,DXGI_FORMAT_R32_FLOAT)) return false;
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
    if(in.glass) {   // the glass layer: every later pass reads max(depth, glass) as its depth
        ID3D11UnorderedAccessView* u[1]{merged_.u.Get()},*none[1]{};c->CSSetUnorderedAccessViews(6,1,u,nullptr);
        c->CSSetShader(merge_.Get(),nullptr,0);c->Dispatch(gx,gy,1);c->CSSetUnorderedAccessViews(6,1,none,nullptr);
        depth=merged_.s.Get();c->CSSetShaderResources(0,1,&depth);
    }
    const auto bind_out=[&](int side) {ID3D11UnorderedAccessView* u[2]{side>=0?depth_[side].u.Get():nullptr,side>=0?index_[side].u.Get():nullptr};c->CSSetUnorderedAccessViews(0,2,u,nullptr);};
    const auto bind_in=[&](int side) {ID3D11ShaderResourceView* s[2]{side>=0?depth_[side].s.Get():nullptr,side>=0?index_[side].s.Get():nullptr};c->CSSetShaderResources(4,2,s);};
    {   // each texel's layer, then its word (RIGID); Splat, Fill and Resolve read the words as t6
        ID3D11UnorderedAccessView* none[1]{};ID3D11ShaderResourceView* nones[2]{};c->CSSetShaderResources(6,2,nones);
        ID3D11UnorderedAccessView* u0[1]{word_[0].u.Get()};c->CSSetUnorderedAccessViews(2,1,u0,nullptr);
        c->CSSetShader(classify_.Get(),nullptr,0);c->Dispatch(gx,gy,1);c->CSSetUnorderedAccessViews(2,1,none,nullptr);
        ID3D11ShaderResourceView* layers[1]{word_[0].s.Get()};c->CSSetShaderResources(7,1,layers);
        ID3D11UnorderedAccessView* u1[1]{word_[1].u.Get()};c->CSSetUnorderedAccessViews(2,1,u1,nullptr);
        c->CSSetShader(edge_.Get(),nullptr,0);c->Dispatch(gx,gy,1);c->CSSetUnorderedAccessViews(2,1,none,nullptr);
        ID3D11ShaderResourceView* words[2]{word_[1].s.Get(),nullptr};c->CSSetShaderResources(6,2,words);
    }
    bind_in(-1);bind_out(0);
    c->CSSetShader(clear_.Get(),nullptr,0);c->Dispatch(gx,gy,1);
    c->CSSetShader(splat_depth_.Get(),nullptr,0);c->Dispatch(gx,gy,1);
    c->CSSetShader(splat_index_.Get(),nullptr,0);c->Dispatch(gx,gy,1);
    int side=0;
    {bind_out(-1);bind_in(0);bind_out(1);c->CSSetShader(crack_.Get(),nullptr,0);c->Dispatch(gx,gy,1);bind_out(-1);bind_in(-1);side=1;}   // round 6
    c->CSSetShader(fill_.Get(),nullptr,0);
    for(std::uint32_t s=1;s<=sw2_fill_max;s*=2) {
        if(!upload(s)) return false;
        bind_out(-1);bind_in(side);bind_out(1-side);c->Dispatch(gx,gy,1);bind_out(-1);bind_in(-1);side=1-side;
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
        c->CSSetUnorderedAccessViews(3,3,nu,nullptr);
    }
    {ID3D11ShaderResourceView* nones[15]{};c->CSSetShaderResources(0,15,nones);c->CSSetShader(nullptr,nullptr,0);}
    D3D11_VIEWPORT vp{0,0,static_cast<float>(out_width),static_cast<float>(out_height),0,1};c->RSSetViewports(1,&vp);
    c->OMSetRenderTargets(1,&target,nullptr);c->OMSetBlendState(nullptr,nullptr,0xffffffff);c->OMSetDepthStencilState(nullptr,0);c->RSSetState(nullptr);
    c->IASetInputLayout(nullptr);c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->HSSetShader(nullptr,nullptr,0);c->DSSetShader(nullptr,nullptr,0);c->GSSetShader(nullptr,nullptr,0);
    c->VSSetShader(vs_.Get(),nullptr,0);c->PSSetShader(resolve_.Get(),nullptr,0);
    ID3D11ShaderResourceView* ps[13]{depth,in.motion,in.rig,in.colour,depth_[side].s.Get(),index_[side].s.Get(),word_[1].s.Get(),nullptr,nullptr,nullptr,
                                     levels_[0].pushed.s.Get(),nullptr,levels_[0].pushed_b.s.Get()};c->PSSetShaderResources(0,13,ps);
    ID3D11SamplerState* samplers[]{linear_.Get()};c->PSSetSamplers(0,1,samplers);
    c->Draw(3,0);
    ID3D11ShaderResourceView* nones[13]{};c->PSSetShaderResources(0,13,nones);
    ++passes;return true;
}

// CPU reference of the same math (float, as the shaders), for the lab check. Images row-major; colour linear light.
struct SpacewarpV2Cpu {
    unsigned width{},height{};std::vector<float> depth;std::vector<std::array<float,4>> motion;std::vector<std::uint8_t> rig;   // motion/rig empty: unbound
    unsigned colour_width{},colour_height{};std::vector<std::array<float,4>> colour;
    std::vector<float> glass;   // SpacewarpV2Inputs::glass (empty: unbound)
    std::vector<std::uint8_t> side;   // SpacewarpV2Inputs::side (empty: unbound)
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
constexpr unsigned STILL=0,MOVER=1,HAND0=2,HAND1=3,BODY=4,ARM0=5,ARM1=6,SKY=7,ITEM=8,RIGID=16,LAYER=15;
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
    unsigned hand_side(F3 P,bool arm) const {   // mirrors HandSide(): arms by palm -> elbow, held things by palm -> weapon tip
        const bool on0=k.palm0[3]>0,on1=k.palm1[3]>0;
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
        const F3 ab=xyz(el)-xyz(pa);const float u=sat(dot(P-xyz(pa),ab)/std::max(dot(ab,ab),1e-8f));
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
    bool hidden(int px,int py,std::uint32_t idx,std::uint32_t bits) const {   // mirrors Hidden() in the Fill shader
        int tx,ty;unpack(idx,tx,ty);const unsigned L=layer(tx,ty);
        const F3 Q=backward(L,tx,ty,mulM(ray(k.dst_tan,{(static_cast<float>(px)+.5f)*k.grid[2],(static_cast<float>(py)+.5f)*k.grid[3]}))*zof(bits)+xyz(k.C));
        F2 s;if(!to_image(k.src_tan,Q,s) || !inside(s)) return false;
        int nx,ny;nearest(s,nx,ny);const unsigned Ln=layer(nx,ny);
        return is_hand(Ln) && side(Ln)!=side(L) && ahead(depth(nx,ny))<.95f*(-Q.z)-.01f;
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
                const int tmx=(tax+tbx)/2,tmy=(tay+tby)/2;const float aa=ahead(depth(tax,tay));
                if((std::abs(tax-tbx)==2 || std::abs(tay-tby)==2) && (!one_surface(layer(tmx,tmy),layer(tax,tay)) || std::abs(ahead(depth(tmx,tmy))-aa)>.05f*aa+.01f)) continue;
                const bool take_a=da>db || (da==db && (ia&INDEX)<(ib&INDEX));const std::uint32_t d=take_a?da:db,i=take_a?ia:ib;
                if(ci==EMPTY || d>cd || (d==cd && (i&INDEX)<(ci&INDEX))) {cd=d;ci=i;}
            }
            if(ci!=EMPTY) {d2[pi]=cd;i2[pi]=ci;}
        }
        dg.swap(d2);ig.swap(i2);
    }
    void splat_and_fill() {
        classify();const std::size_t n=static_cast<std::size_t>(W*H);dg.assign(n,0);ig.assign(n,EMPTY);
        for(int y=0;y<H;++y) for(int x=0;x<W;++x) {int cx,cy;std::uint32_t b;if(land(x,y,cx,cy,b)) {auto& d=dg[static_cast<std::size_t>(cy*W+cx)];d=std::max(d,b);}}
        for(int y=0;y<H;++y) for(int x=0;x<W;++x) {
            int cx,cy;std::uint32_t b;if(!land(x,y,cx,cy,b) || b!=dg[static_cast<std::size_t>(cy*W+cx)]) continue;
            auto& i=ig[static_cast<std::size_t>(cy*W+cx)];i=std::min(i,static_cast<std::uint32_t>(y*W+x));
        }
        crack();
        for(std::uint32_t s=1;s<=sw2_fill_max;s*=2) {
            std::vector<std::uint32_t> d2=dg,i2=ig;
            for(int y=0;y<H;++y) for(int x=0;x<W;++x) {
                const std::size_t p=static_cast<std::size_t>(y*W+x);if(ig[p]!=EMPTY) continue;
                std::uint32_t fd=0,fi=EMPTY;unsigned fr=0;
                for(int j=0;j<8;++j) {
                    const int nx=x+DX[j]*static_cast<int>(s),ny=y+DY[j]*static_cast<int>(s);if(nx<0 || ny<0 || nx>=W || ny>=H) continue;
                    const std::size_t q=static_cast<std::size_t>(ny*W+nx);if(ig[q]==EMPTY) continue;
                    unsigned nr=rank(ig[q]);if(nr==0) {if(s<=sw2_rig_fill_max_step && hidden(x,y,ig[q],dg[q])) nr=2;else continue;}if(better(nr,dg[q],ig[q],fr,fd,fi)) {fd=dg[q];fi=ig[q];fr=nr;}
                }
                if(fi!=EMPTY) {d2[p]=fd;i2[p]=fi|FILLED;}
            }
            dg.swap(d2);ig.swap(i2);
        }
    }
    static float zof(std::uint32_t b) {return b>1u?1/float_of(b):1e30f;}
    float depth_at(F2 s,bool& ok) const {
        const float x=s.x*k.grid[0]-.5f+k.jit[0],y=s.y*k.grid[1]-.5f+k.jit[1];const int bx=static_cast<int>(std::floor(x)),by=static_cast<int>(std::floor(y));
        const float fx=x-static_cast<float>(bx),fy=y-static_cast<float>(by);
        float d[4];float lo=1e30f,hi=0;bool sky=false;
        for(int j=0;j<4;++j) {
            d[j]=depth(std::clamp(bx+(j&1),0,W-1),std::clamp(by+(j>>1),0,H-1));
            if(d[j]<=1e-7f) sky=true; else {const float a=ahead(d[j]);lo=std::min(lo,a);hi=std::max(hi,a);}
        }
        if(sky || hi-lo>.02f*lo+.002f) {int nx,ny;nearest(s,nx,ny);const float dn=depth(nx,ny);ok=dn>1e-7f;return dn;}
        ok=true;const float a=d[0]+(d[1]-d[0])*fx,b=d[2]+(d[3]-d[2])*fx;return a+(b-a)*fy;
    }
    bool try_(F2 uv,std::uint32_t idx,float z,F3& Q,unsigned& L) const {
        int tx,ty;unpack(idx,tx,ty);L=layer(tx,ty);const F3 dir=mulM(ray(k.dst_tan,uv));F2 s;
        if(L==SKY) {Q=dir;if(!to_image(k.src_tan,Q,s) || !inside(s)) return false;int nx,ny;nearest(s,nx,ny);return layer(nx,ny)==SKY;}
        Q=backward(L,tx,ty,dir*z+xyz(k.C));
        for(int i=0;i<2;++i) {
            bool ok;if(!to_image(k.src_tan,Q,s) || !inside(s)) return false;
            const float d=depth_at(s,ok);if(!ok) return false;
            const float zt=-mulMT(forward(L,tx,ty,ray(k.src_tan,s)*ahead(d))-xyz(k.C)).z;if(!(zt>1e-4f)) return false;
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
        if(word[static_cast<std::size_t>(ny*W+nx)]&RIGID) {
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
        F3 Q{0,0,0};unsigned L=0;bool done=try_(uv,ni,zof(nd),Q,L);
        if(!done && (idx&INDEX)!=(ni&INDEX)) done=try_(uv,idx,zof(dg[static_cast<std::size_t>(cy*W+cx)]),Q,L);
        if(!done && (bi&INDEX)!=(ni&INDEX) && (bi&INDEX)!=(idx&INDEX)) done=try_(uv,bi,zof(bd),Q,L);
        if(done) return surface_colour(Q,L);
        F3 e;if((idx&FILLED) && border_extend(uv,cx,cy,e)) return e;
        if(!(idx&FILLED)) return seed_colour(idx);
        {int tx,ty;unpack(idx,tx,ty);if(is_hand(layer(tx,ty))) return seed_colour(idx);}   // filled from a hidden rig seed
        if(br>0 && k.flags[0]) {int tx,ty;unpack(bi,tx,ty);const unsigned lb=layer(tx,ty);return load_bilinear(lv[0],lb==BODY || lb==ITEM?1:0,uv.x*k.grid[0]*.5f-.5f,uv.y*k.grid[1]*.5f-.5f);}
        return seed_colour(br>0?bi:idx);
    }
};
} // namespace sw2_cpu

// The generated image (out_width x out_height, RGBA, linear unless encode_srgb) as the GPU passes make it.
inline std::vector<std::array<float,4>> spacewarp_v2_reference(const SpacewarpV2Cpu& in,const SpacewarpV2Params& p,unsigned out_width,unsigned out_height) {
    const SpacewarpV2Constants k=spacewarp_v2_constants(p,in.width,in.height,!in.motion.empty(),!in.rig.empty(),out_width,out_height);
    sw2_cpu::Ref r(in,k);r.splat_and_fill();if(p.pull_push) r.pull_push();
    std::vector<std::array<float,4>> out(static_cast<std::size_t>(out_width)*out_height);
    for(unsigned y=0;y<out_height;++y) for(unsigned x=0;x<out_width;++x) {
        sw2_cpu::F3 c=r.resolve({(static_cast<float>(x)+.5f)*k.out[2],(static_cast<float>(y)+.5f)*k.out[3]});
        if(p.encode_srgb) {const auto e=[](float v) {return v<=.0031308f?v*12.92f:1.055f*std::pow(std::max(v,1e-8f),1/2.4f)-.055f;};c={e(c.x),e(c.y),e(c.z)};}
        out[static_cast<std::size_t>(y)*out_width+x]={c.x,c.y,c.z,1};
    }
    return out;
}
} // namespace d2vr
