#pragma once
// Spacewarp generation pass (docs/SPACEWARP-PLAN-2026-11-19.md section 4; the GPU port of tools/spacewarp_replay.cpp's `sw`, whose
// rules section 9 measured): one eye's rendered image extrapolated forward to another camera and moment.
//
// Per source texel (render size) a 3D point from the reverse-Z depth, moved by its class:
//   rig texel (rig mask nonzero) within a drawn palm's reach: that hand's rigid motion (the controller's change since the render);
//   v1418, a held thing's far part (a sword's blade, a gun's barrel: past the palm's reach, within hand_far of it, ahead of the grip) that
//   the previous real frame confirms moved with that hand and did not stand still in the world: that hand's rigid motion too;
//   v1419, anything within a hand's weapon body (the sword's .65 m blade line, a gun's barrel: SpacewarpParams::weapon): that hand's motion;
//   other rig texel: its own motion texture if it has one (w >= 0.5 px), else the rest-of-rig rigid motion (the play space's step);
//   world texel with object motion (w >= mover_px, 3 px): its motion texture's world displacement times `motion_share`;
//   still world: not moved (exact parallax from the camera change alone); sky (depth 0): a direction, turned only.
// Then: Splat (depth test as InterlockedMax on 1/z, a second pass writes the winning texel's index), Crack (a cell between two cells of
// one surface that is empty or farther than both takes the nearer: AFW v2's Crack), Fill (each empty cell takes the farthest of the
// first surfaces it meets in 8 directions: the background is stretched, never the foreground), Resolve (each output pixel's cell depth back-projected into the source
// image, bilinear in linear light through an _SRGB view; filled cells show their seed's own colour; cells nothing reached fall back to
// a rotation-only look-up). The output is drawn into a render target view, so it can be an XR swapchain image directly.
//
// Coordinates: OpenXR camera axes (x right, y up, z back: -z ahead), metres; image u,v in 0..1 with v down; FOVs as tangents. The
// target camera is given in source camera coordinates: columns of m = its axes, c = its centre (a source point P is m^T (P - c) there).
// Rigid motions act on source camera points: P' = r P + t.
//
// Runs on the caller's context inside its own state scope (the caller saves and restores state). Lab: tests/spacewarp_pass_check.cpp;
// replay against the CPU prototype: tools/spacewarp_replay.cpp (SW_GPU=1).
#include <d3d11.h>
#include <d3dcompiler.h>
#include "shader_cache.hpp"
#include <wrl/client.h>
#include <array>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>

namespace d2vr {
struct SpacewarpRigid {std::array<double,9> r{1,0,0,0,1,0,0,0,1};std::array<double,3> t{};};
struct SpacewarpInputs {
    ID3D11ShaderResourceView* colour{};  // the source eye image (display size), an _SRGB (or float) view: sampled in linear light
    ID3D11ShaderResourceView* depth{};   // R32_FLOAT reverse-Z device depth; the render rectangle (width x height) at the top left
    ID3D11ShaderResourceView* motion{};  // optional: RGBA16F (eye_motion_pass.hpp), same rectangle
    // optional: R8_UINT rig mask (rig_mask.hpp), same rectangle. v1555: EXACT ownership (paired stereo): 254/252 the arms, 253/251 held
    // weapon/prop parts, 255 the avatar body (rig_body: the body's draws are in the mask, so no other texel is body), 0 the world
    ID3D11ShaderResourceView* rig{};
    unsigned width{},height{};           // the render rectangle
    ID3D11ShaderResourceView* prev_depth{};unsigned prev_width{},prev_height{};  // v1418, optional: the previous real frame's depth (R32_FLOAT) and its rectangle
    // 2026-11-29 (stereo fill), optional: the other eye's colour image (an _SRGB view, as `colour`) and depth (its render rectangle) of the same real frame
    ID3D11ShaderResourceView* other_colour{};ID3D11ShaderResourceView* other_depth{};unsigned other_width{},other_height{};
    ID3D11ShaderResourceView* prev_colour{};   // 2026-11-29 (temporal fill), optional: this eye's previous real frame's colour (an _SRGB view)
    bool rig_body{};                           // v1555: with `rig`, the avatar body is covered by the mask (flags.w bit 2)
};
struct SpacewarpParams {
    std::array<double,4> source_tan{},target_tan{};  // tan(left), tan(right), tan(up), tan(down)
    double m10{},m11{};                               // distance ahead = m11 / (depth + m10)
    std::array<double,9> m{1,0,0,0,1,0,0,0,1};       // the target camera in source camera coordinates (row-major; columns = its axes)
    std::array<double,3> c{};
    std::array<double,9> world_to_source{1,0,0,0,1,0,0,0,1}; // rows: the source camera's axes in the world (motion texture xyz -> camera)
    double motion_share{};                            // share of the motion texture's span to apply (0: movers stay)
    std::array<SpacewarpRigid,2> hand{};std::array<bool,2> hand_on{};
    // 2026-11-29 (truth runs: the forearm of a reaching hand moved rigidly with the hand in generated frames, while the real one turns about
    // the elbow): the elbow's own step and its place (source camera coordinates, w 1 = on); a hand texel past the wrist takes the hand's step
    // blended toward the elbow's along the palm-to-elbow line (ArmDisp)
    std::array<SpacewarpRigid,2> elbow{};std::array<std::array<double,4>,2> elbow_at{};
    // 2026-11-29 (sim class map, D2 sweep: a moving hand that overlaps its own previous place is a patchwork of hand and "rest of rig"
    // texels, because the still-world and the hand-step tests both explain an overlapping texel and the hover-bubble rule then calls the
    // fingers deeper than the palm scenery): the drawn hand's own skeleton, source camera coordinates: [0] the wrist, then thumb 01, 02,
    // end, and index, medium, ring, pinky 01, 03, end. A texel within the palm (wrist to each finger's 01, 2.8 cm) or a finger bone
    // (1.5 cm) is that hand's, whatever its past: the hand itself is never split. hand_joints_on per hand.
    std::array<std::array<std::array<double,3>,16>,2> hand_joint{};std::array<bool,2> hand_joints_on{};
    // 2026-11-29 (plan B3): the source depth's raster jitter in render texels (FSR convention: texel t sampled the unjittered position
    // t + 0.5 - jitter); the colour image is the upscaler's, without it. 0: texel centres (as before).
    std::array<double,2> depth_jitter{};
    bool edge_gather{};   // 2026-11-29 (plan 3.4): silhouette pixels gather their surface by back-projection (build/spacewarp-edge-gather)
    // 2026-11-29 (Fable 5.2 review of the truth runs): carry_fix - the carry rule (what the player carries moves with the play space) leaves
    // the texels within a drawn palm's reach to the hand; forearm - a capsule from each drawn palm to its drawn elbow moves with that arm
    // (ArmStep); arm_segments - v2026-11-29 ArmDisp (the hand texels blended toward the elbow's step: doubled the hand error, opt-in)
    bool carry_fix{},forearm{},arm_segments{};
    std::array<std::array<double,4>,2> palm{};        // each drawn palm in source camera coordinates (OpenXR axes) and the reach it owns
    SpacewarpRigid rest{};bool rest_on{};             // the rest of the rig
    double rig_near{};                                // no rig mask: texels nearer than this (metres) or within a palm's reach are rig
    bool encode_srgb{};                               // the target stores sRGB-encoded values in a UNORM format: encode the output
    // The colour image's own camera when it is not the depth's: a canted render is resampled to the straight view before submission
    // (game_xr.hpp, v808: same eye position, the cant turned back off, the runtime's FOV), while the depth stays canted. colour_m: its
    // axes in source camera coordinates (columns, row-major); colour_tan: its FOV. Off: the colour image is the source camera's.
    bool colour_camera{};std::array<double,9> colour_m{1,0,0,0,1,0,0,0,1};std::array<double,4> colour_tan{};
    // v1418 (headset 2026-11-19: the tips of a sword, a gun and a crossbow doubled; the part near the hand was fine): a held thing reaches
    // past its palm's reach (sim dumps: held pixels 0.22-0.43 m from the palm, all ahead of the grip; the forearm 0.17-0.33 m behind it).
    // Without a rig mask its far part was scenery and stayed behind the moving hand. Now a point within hand_far of the nearest drawn palm
    // (past its reach), at most -hand_back behind that hand's grip along the grip's forward axis (grip: axis in source coordinates, w = the
    // axis . the grip's origin), is that hand's when the previous real frame of this eye confirms it: its depth shows a surface where the
    // hand's last step puts the point (prev_hand: source camera -> the previous frame's camera, the point carried back with the hand) and
    // not where it would be had it stood still in the world (prev_world). A wall or a table near the hand is confirmed still and stays; an
    // NPC that does not move with the hand is not the hand's. prev_tan, prev_m10/m11: that render's FOV and depth terms. Off: palm reach only.
    // v1419 (headset on v1418: the sword's tip still doubled): the mod's sword blade is .65 m from the grip (dxgi_probe sword_blade_length),
    // past v1418's .5 m; hand_far is now .8 m, and the hand's own test allows .015 m per metre from the palm (a few tenths of a degree
    // between the drawn grip and the drawn weapon), the still-world test stays exact.
    bool prev_on{};double hand_far{.8},hand_back{-.12};std::array<double,4> prev_tan{};double prev_m10{},prev_m11{};
    SpacewarpRigid prev_world{};std::array<SpacewarpRigid,2> prev_hand{};std::array<bool,2> prev_hand_on{};std::array<std::array<double,4>,2> grip{};
    bool debug_tint_held{};  // v1418 diagnostics (build/spacewarp-tint-held): pixels whose texel the held-far-part rule gave a hand are tinted magenta
    bool debug_tint_classes{};  // v1432 diagnostics (build/spacewarp-tint-classes): every texel by class: hands green, rest of rig yellow, movers cyan, body magenta
    // v1419: each hand's weapon body in source camera coordinates: a (xyz), b (xyz), radius (0: none). Everything within it is that hand's,
    // unconditionally, like its palm's reach: the weapon follows the hand the way the hand does (user, headset v1418: "make the weapon
    // interpolate the same way as the arms").
    std::array<std::array<double,7>,2> weapon{};
    // v1423 (user, headset v1422: "corpses artifact a lot while walking"): what the player carries (a body on the shoulder, a dragged corpse,
    // the player's own body) moves with the play space. A point between rig_near and carry_reach whose previous real frame shows it where
    // the play space's step puts it (prev_rest: source camera -> the previous camera, the point carried back with the play space), and not
    // where it would be had it stood still in the world (prev_world), takes the rest-of-rig motion. Needs prev_on.
    bool carry_on{};SpacewarpRigid prev_rest{};double carry_reach{1.6},carry_slack{.03};
    // v1424: rims and moving edges (the Edge pass). Off (build/spacewarp-legacy-edges): every texel drawn with its own colour, as v1423.
    bool soft_edges{true};
    // v1426: a mover's extrapolated displacement is capped (metres): walking NPCs (1.5 m/s: 1.7 cm a slot) pass, a sword swing that reverses
    // between real frames (5-10 m/s) cannot overshoot far (sim: a guard's raised arm carried up while the next real frame swung it down)
    double mover_cap{.03};
    // v1429: the colour is resampled with Catmull-Rom (5 bilinear taps) clamped to the 2x2 texels around the point, not bilinear: a generated
    // frame as sharp as the real ones (bilinear at fractional positions softened fine detail every other frame: 45 Hz shimmer). Off: bilinear.
    bool sharp_resample{true};
    // v1432 (user, headset v1431: "player body (especially legs) still has a lot of ghosting"): the player's own body. v1431 had no rule for
    // it: legs past the carried rule's 1.6 m (the feet, looking down) were still world, and the carried test itself fails inside a walking
    // leg (the leg overlaps its own previous place, so the previous frame "confirms it still"): parts of a leg stayed behind every generated
    // frame while the rest moved on. The engine draws the player's body without motion vectors (sim class tint 2026-11-20: w < 1 px over the
    // legs), so the body is found by its place instead: inside the player's own vertical cylinder (axis through body_axis, the player model's
    // root at the feet, source camera coordinates; body_radius about the collision capsule's, so no wall or crate stands inside it), more
    // than body_floor above the root (the floor and a planted foot stay still) and lower than body_top (below the head), outside both palms'
    // reach, and not shown as scenery by the previous real frame (still in the world and not carried with the player: rubble above the
    // root). Such a texel takes the play space's step (walking, turning: class 3), or where the engine does give it a motion vector that
    // stays within body_cap of that step (its own animation), its full extrapolated motion (class 5). A motion vector further off (a
    // guard's sword swinging beside the player) leaves it to the other rules (a capped mover).
    bool body_on{};std::array<double,3> body_up{0,1,0},body_axis{};double body_radius{.35},body_floor{.06},body_top{1.4},body_cap{.08};
    // v1438 (user, headset v1437: "fix legs warping ... minor ghosting around player legs"): the body rule moved the legs rigidly with the play
    // space, so the walk cycle's own swing doubled every generated frame. The mod draws the legs itself (full_body_driver: the femur, tibia
    // and ankle joints of each body upload): per leg the hip, knee and ankle in source camera coordinates (w: the radius of the segment
    // starting there: thigh, shin; the ankle's a sphere for the foot) and each joint's displacement to the target slot (its step since the
    // previous real frame times the mover share, source camera coordinates). A body texel without a motion vector within a segment takes
    // the segment's interpolated step as its own motion (class 5, capped at body_cap beyond the play space's step).
    // v1439 (user, headset v1438: "legs warp a lot when a player is running or walking ... fix them the same as the arms"): per leg four points
    // (hip, knee, ankle, toe; w: the radius of the capsule to the next point: thigh, shin, foot), each point's displacement to the target
    // slot (leg_step) and its step since the previous real frame (leg_past, the previous-frame test). A texel within a capsule, above the
    // floor, anywhere around the player (a running stride leaves the body cylinder), is the leg's unless the previous real frame shows it
    // standing still in the world and not where the leg's last step carries it. Its own motion beyond the play space's step is capped at
    // leg_cap.
    bool legs_on{};std::array<std::array<double,4>,8> leg_point{};std::array<std::array<double,3>,8> leg_step{},leg_past{};double leg_cap{.15};
    // v1460 (user: "fix the player's body and legs warp in spacewarp mode, do the same as for the hands"):
    // legs_local: leg_step is each point's own motion beyond the locomotion (the rest motion): a leg texel is drawn at rest(P + step), capped
    // at leg_cap, the way a hand texel is drawn at L (V^-1 dG V) P (game_xr: the step in the play space, a planted foot's kept in the world).
    // Off: v1439's world displacement to the slot. legs_floor: with legs_local, the leg capsules hold texels from this height above the root
    // (v1439 used the cylinder's 0.25 m floor, which also cut the ankles and feet out of the leg rule: they stood still in every generated
    // frame); the floor itself (below it) stays.
    bool legs_local{};double legs_floor{.015};
    // v1460: the torso. Inside the body cylinder a texel without a motion vector (not scenery) is drawn at rest(P + w * torso_step) instead of
    // rest(P): the full-body solver hangs the torso from the tracked head, so it moves with the head's step from the image's time to the
    // slot's (game_xr spacewarp_torso_step, source camera coordinates), as a hand with its grip's. w: 1 at and above the neck's height
    // (torso_neck_h above the root), torso_rho at and below the pelvis's (torso_pelvis_h): standing, the solver keeps the pelvis over the
    // feet and the torso leans (rho ~0); moving, the pelvis follows the neck (rho ~1). Off: the play space's step only (v1432).
    bool torso_on{};std::array<double,3> torso_step{};double torso_rho{1},torso_pelvis_h{},torso_neck_h{};
    // v1460: the torso's own scenery test. torso_past_on: the pelvis's and the neck's world steps since the previous real frame (source axes)
    // are known; a cylinder texel that the previous real frame shows standing still in the world and not where the torso's own last step puts
    // it (that step at its height, between the pelvis's and the neck's) is scenery. v1432's test carried the point with the play space alone,
    // which cannot tell a wall from the torso while the player stands and leans (the cylinder now stands under the drawn pelvis, which follows
    // the head). Off: v1432's test.
    bool torso_past_on{};std::array<double,3> torso_past_pelvis{},torso_past_neck{};
    // v1438 (docs/research/FRAMEGEN-OTHER-MODS.md item 2: thin cracks on very close magnified surfaces): Crack bridges a hole between two
    // cells of one surface up to crack_reach cells away on each side, past 2 only between source neighbours (v1437: 2)
    int crack_reach{4};
    // v1438: scenery inside a hand's volume (the palm's outer shell, a weapon body) confirmed still by the previous real frame stays (shader
    // StillBesideHand). Off: v1437 (the volume takes everything in it).
    bool hand_scenery{true};
    // 2026-11-29 (stereo fill, plan 3.5 source 1; truth runs: ~12 % of the fast-reach error was the area a moving hand uncovers, filled with
    // invented colour): an uncovered pixel this eye's image cannot show is looked up in the OTHER eye's image of the same real frame, which
    // sees behind a near thing from the interocular distance aside. The pixel's ray is marched through the other eye's depth over the depths
    // around the hole's background seed; the first surface it enters there (and that the other eye shows as a surface, not an edge) gives a
    // real pixel. Where the other eye does not see it either (the far side of a hand, vertical motion), today's blend stays.
    // other_from_source: this eye's source camera -> the other eye's; other_tan, other_m10/m11: its render FOV and depth terms;
    // other_colour_m/_tan: its colour image's camera (axes in its source camera coordinates, columns, row-major) and FOV.
    bool stereo_fill{};SpacewarpRigid other_from_source{};std::array<double,4> other_tan{};double other_m10{},other_m11{};
    std::array<double,9> other_colour_m{1,0,0,0,1,0,0,0,1};std::array<double,4> other_colour_tan{};
    // 2026-11-29 (temporal fill; truth runs, D2: walking forward, 66 % of the generated frames' error was a band at the bottom edge, floor
    // the source frame never saw and Fill stretched): an uncovered pixel that neither this eye's image nor the other eye's shows is looked up
    // in this eye's PREVIOUS real frame (the camera was elsewhere: walking forward it saw the near floor), marched through its depth as
    // StereoFill marches the other eye's (needs prev_on: prevDepth, PW, prevTan, prevTerms). Not the moving hands, their weapons or the
    // player's own body (they moved since). prev_colour_m/_tan: that frame's colour camera.
    bool temporal_fill{};std::array<double,9> prev_colour_m{1,0,0,0,1,0,0,0,1};std::array<double,4> prev_colour_tan{};
    // 2026-11-29 (D2 body truth runs, looking down while walking past a door: the door frame within rig_near slid with the player, the
    // plan's A6): a point nearer than rig_near that the previous real frame shows standing still in the world and NOT where the play space's
    // step carries it is scenery, not the rig (the upper arms move with the play space and keep the rule; standing still both tests pass
    // and nothing changes). Needs prev_on and carry_on.
    bool near_scenery{};
    double palm_core{.12};   // v1547: a palm's core radius (m): every texel within it is that hand's (Core() in the shader)
};

class SpacewarpPass {
public:
    // v1429: three passes (144 texels): a close hand moving fast (5 m/s at 0.4 m: ~125 render texels a slot) left the middle of its hole
    // unfilled, and an unfilled cell looks its direction up in the source: the hand at its old place
    static constexpr int fill_passes=3;static constexpr std::uint32_t fill_reach=48;  // texels each fill pass searches per direction
    explicit SpacewarpPass(ID3D11Device* device);
    static const std::string& shader_source();
    static void warm_cache() noexcept;  // v1428: fill the shader cache off the main thread
    // Draws the extrapolated image into `target` (out_width x out_height). false: a resource could not be made (nothing drawn).
    bool run(ID3D11DeviceContext* c,const SpacewarpInputs& in,const SpacewarpParams& p,ID3D11RenderTargetView* target,unsigned out_width,unsigned out_height);
    std::uint64_t passes{};
    // 2026-11-29 truth captures (tools/spacewarp_truth_score.py layers): the last run's texel words (class, rim, edge; render size, R32_UINT)
    // and its output cells (source texel index | SKY | FILLED, or EMPTY)
    ID3D11Texture2D* words() const {return word_[1].t.Get();}
    ID3D11Texture2D* cells() const {return index_[last_side_].t.Get();}
private:
    template<class T> using Ptr=Microsoft::WRL::ComPtr<T>;
    struct Constants {
        float source_tan[4],target_tan[4],grid[4],terms[4];  // terms: m10, m11, motion_share, mover_px
        float M[3][4],C[4],W2S[3][4],H0[3][4],H1[3][4],RR[3][4],palm0[4],palm1[4];
        std::uint32_t flags[4];                               // hand0, hand1, rest, motion | rig << 1
        float out[4];
        std::uint32_t step[4];                                // x v1424 soft edges on; crack/fill: y distance; z encode sRGB; w tint
        float CM[3][4],colour_tan[4];                         // the colour image's camera (rows of colour_m) and FOV
        float PW[3][4],PH0[3][4],PH1[3][4],prev_tan[4],prev_terms[4],prev_grid[4],grip0[4],grip1[4];  // v1418; terms: m10, m11, hand_far, hand_back
        std::uint32_t prev_flags[4];                          // v1418: on, hand0, hand1
        float wa0[4],wb0[4],wa1[4],wb1[4];                    // v1419: the weapon bodies (wa.w: radius, 0 none)
        float PR[3][4],carry[4];                              // v1423: carried-with-the-player test; carry: reach, slack per metre, on
        float misc[4];                                        // v1426: x mover cap (metres)
        float body_up[4],body[4],body_axis[4];                // v1432: up (w on); x radius, y floor, z top, w cap; the root (source)
        float legs[4],leg_p[8][4],leg_d[8][4],leg_b[8][4];    // v1439: x on, z cap; each leg's hip, knee, ankle, toe (w radius), slot steps, past steps
                                                              // v1460: legs y 1 = legs_local, w its floor
        float torso[4],torso_lean[4];                         // v1460: xyz the torso step (w on); x rho, y pelvis height, z neck height
        float torso_past_p[4],torso_past_n[4];                // v1460: the pelvis's and the neck's past world steps (n.w on)
        float E0[3][4],E1[3][4],elb0[4],elb1[4];              // 2026-11-29: the elbows' steps and places (w on)
        float jitter[4];                                      // 2026-11-29: xy the source depth's raster jitter (render texels)
        float opts[4];                                        // 2026-11-29: x edge gather, y carry fix, z forearm capsules, w arm segments
        float OS[3][4],other_tan[4],other_terms[4],OCM[3][4],other_colour_tan[4];   // 2026-11-29 stereo fill; other_terms: m10, m11, rectangle w, h (0: off)
        float hand_joint[32][4];float hand_skel[4];           // 2026-11-29: each hand's skeleton (16 joints, source camera); x/y on
        float PCM[3][4],prev_colour_tan[4],temporal[4];       // 2026-11-29 temporal fill: the previous frame's colour camera, FOV; x on
    };
    static_assert(sizeof(Constants)%16==0,"constant buffer size");
    struct Grid {Ptr<ID3D11Texture2D> t;Ptr<ID3D11UnorderedAccessView> u;Ptr<ID3D11ShaderResourceView> s;};
    bool grids_(unsigned w,unsigned h);
    Ptr<ID3D11Device> device_;
    Ptr<ID3D11ComputeShader> clear_,splat_depth_,splat_index_,crack_,fill_,classify_,edge_,blend_cs_,blur_cs_;
    Ptr<ID3D11VertexShader> vs_;Ptr<ID3D11PixelShader> resolve_;
    Ptr<ID3D11Buffer> constants_;Ptr<ID3D11SamplerState> linear_;
    std::array<Grid,2> depth_,index_;  // ping-pong: [0] the splat's, [1] the other side of each crack/fill pass
    std::array<Grid,2> word_;          // v1424: [0] Classify's classes, [1] Edge's texel words (render size, R32_UINT)
    Grid blend_;                       // v1424: each uncovered cell's blended background (render size, RGBA16F; w 1 = valid)
    Grid disp_;                        // v1425: each texel's displacement (render size, RGBA32F), Edge's output
    Grid blend2_;                      // v1425: BlurBlend's other side (RGBA16F)
    unsigned grid_w_{},grid_h_{};int last_side_{};
};

inline const std::string& SpacewarpPass::shader_source() {static const std::string text=R"HLSL(
cbuffer Sw : register(b0) {
    float4 srcTan; float4 dstTan; float4 grid; float4 terms;
    float4 M[3]; float4 C; float4 W2S[3]; float4 H0[3]; float4 H1[3]; float4 RR[3]; float4 palm0; float4 palm1;
    uint4 flags; float4 outSize; uint4 step; float4 CM[3]; float4 colourTan;
    float4 PW[3]; float4 PH0[3]; float4 PH1[3]; float4 prevTan; float4 prevTerms; float4 prevGrid; float4 grip0; float4 grip1; uint4 prevFlags;
    float4 wa0; float4 wb0; float4 wa1; float4 wb1;
    float4 PR[3]; float4 carryTerms;
    float4 misc;
    float4 bodyUp; float4 body; float4 bodyAxis;  // v1432: the player's body cylinder (bodyUp.w on; body: radius, floor, top, cap; the root)
    float4 legs; float4 legP[8]; float4 legD[8]; float4 legB[8];  // v1439: the drawn legs (SpacewarpParams::legs_on); v1460 legs.y legs_local, legs.w its floor
    float4 torso; float4 torsoLean;  // v1460: the torso step (w on); rho, pelvis height, neck height (SpacewarpParams::torso_on)
    float4 torsoPastP; float4 torsoPastN;  // v1460: the pelvis's and the neck's world steps since the previous real frame (torsoPastN.w on)
    float4 E0[3]; float4 E1[3]; float4 elb0; float4 elb1;  // 2026-11-29: the elbows' steps and places (elb.w on)
    float4 depthJitter;  // 2026-11-29: xy the source depth's raster jitter (render texels; SpacewarpParams::depth_jitter)
    float4 opts;         // 2026-11-29: x edge gather, y carry fix, z forearm capsules, w arm segments (SpacewarpParams)
    float4 OS[3]; float4 otherTan; float4 otherTerms; float4 OCM[3]; float4 otherColourTan;   // 2026-11-29 stereo fill (otherTerms.z 0: off)
    float4 handJoint[32]; float4 handSkel;   // 2026-11-29: the hands' skeletons (SpacewarpParams::hand_joint); handSkel.x/.y on
    float4 PCM[3]; float4 prevColourTan; float4 temporal;   // 2026-11-29 temporal fill (temporal.x on)
};
Texture2D<float> depthTex : register(t0);
Texture2D<float4> motionTex : register(t1);
Texture2D<uint> rigTex : register(t2);
Texture2D<float4> colourTex : register(t3);
Texture2D<uint> depthIn : register(t4);
Texture2D<uint> indexIn : register(t5);
Texture2D<float> prevDepth : register(t6);
Texture2D<uint> wordTex : register(t7);    // v1424: each source texel's word (Edge's output): class, tint, rim, edge and its inward direction
Texture2D<uint> classTex : register(t8);   // v1424: Classify's output (class, tint), Edge's input
Texture2D<float4> otherColourTex : register(t12);   // 2026-11-29 stereo fill: the other eye's colour (linear light) and depth
Texture2D<float> otherDepthTex : register(t13);
Texture2D<float4> prevColourTex : register(t14);   // 2026-11-29 temporal fill: this eye's previous real frame (linear light)
SamplerState linearClamp : register(s0);
RWTexture2D<uint> depthOut : register(u0);
RWTexture2D<uint> indexOut : register(u1);
RWTexture2D<uint> wordOut : register(u2);
Texture2D<float4> blendTex : register(t9);     // v1424: Blend's output, read by Resolve
RWTexture2D<float4> blendOut : register(u3);
Texture2D<float4> blurIn : register(t11);      // v1425: BlurBlend's input (one direction per pass)
Texture2D<float4> dispTex : register(t10);     // v1425: each texel's displacement (Edge's output, the class's motion feathered on one surface)
RWTexture2D<float4> dispOut : register(u4);
static const uint EMPTY=0xffffffffu, SKY=0x80000000u, FILLED=0x40000000u, INDEX=0x3fffffffu;  // v1432: class 5 = the player's body; v1460: 6 = the torso
// v1424 texel word: bits 0-2 the class (0 still, 1 hand 0, 2 hand 1, 3 the rest of the rig, 4 its motion texture, 5 v1432 the body (legs),
// 6 v1460 the torso, 7 sky), bit 3 held-rule
// tint, bit 4 rim (a texel within EDGE_R of a nearer surface that moves differently: its colour is part that surface's), bit 5 a moving
// surface's edge (its colour is part what lies behind it), bits 6-8 that edge's inward direction (k * 45 degrees, texel x right, y down)
static const uint CLASS=7u, SKYCLASS=7u, TINT=8u, RIM=16u, FGEDGE=32u, FEATHER=512u;  // v1425: bit 9, the displacement is dispTex's
static const uint ARMW=2048u;  // 2026-11-29: bit 11, a hand-class texel on its forearm capsule (ArmStep)
static const uint LEGW=1024u;  // v1438: bit 10, a body texel (class 5) whose own motion is the drawn leg's (LegStep), not the motion texture's
static const int EDGE_R=2;

float Ahead(float d) {return terms.y/(d+terms.x);}
float3 Ray(float4 t,float2 uv) {return float3(t.x+uv.x*(t.y-t.x),t.z+uv.y*(t.w-t.z),-1);}
float3 MulM(float3 v) {return float3(dot(M[0].xyz,v),dot(M[1].xyz,v),dot(M[2].xyz,v));}
float3 MulMT(float3 v) {return M[0].xyz*v.x+M[1].xyz*v.y+M[2].xyz*v.z;}
float3 MulCT(float3 v) {return CM[0].xyz*v.x+CM[1].xyz*v.y+CM[2].xyz*v.z;}  // a source-camera point or direction in the colour camera
bool ToImage(float4 t,float3 q,out float2 uv) {
    uv=0; if(!(q.z< -1e-6)) return false;
    const float2 a=q.xy/-q.z; uv=float2((a.x-t.x)/(t.y-t.x),(a.y-t.z)/(t.w-t.z)); return all(abs(uv)<1e6);
}
float3 Rigid(float4 R[3],float3 p) {return float3(dot(R[0].xyz,p)+R[0].w,dot(R[1].xyz,p)+R[1].w,dot(R[2].xyz,p)+R[2].w);}
float2 TexelAt(uint2 t) {return (float2(t)+.5-depthJitter.xy)*grid.zw;}
// v1547: a palm's core, every texel of which is that hand's (SpacewarpParams::palm_core; v1438-v1546 12 cm)
float Core() {return depthJitter.z>0?depthJitter.z:.12;}  // 2026-11-29: where depth texel t sampled the source view
float3 SourcePoint(uint2 t) {return Ray(srcTan,TexelAt(t))*Ahead(depthTex[t]);}
)HLSL"
R"HLSL(  // (split: MSVC caps one string literal at 16 KB)
// v1418: does the previous real frame's depth show a surface at P carried by R into that frame's camera? 1 yes, 0 no, -1 outside that
// image. Yes: P's distance there within 0.5 % + 3 mm of one of the 2 x 2 texels around it, or within their range where they lie on one
// smooth surface (a slope between texels), never across an edge.
int PrevShows(float4 R[3],float3 P,float slack) {
    const float3 q=Rigid(R,P); float2 s;
    if(!ToImage(prevTan,q,s) || any(s<0) || any(s>=1)) return -1;
    const int2 o=int2(floor(s*prevGrid.xy-.5));const float z=-q.z,tol=.005*z+.003+slack;
    float lo=1e30,hi=0;bool hit=false;
    [unroll] for(int k=0;k<4;++k) {
        const int2 c=clamp(o+int2(k&1,k>>1),int2(0,0),int2(prevGrid.xy)-1);
        const float d=prevDepth[c]; if(d<=1e-7) continue;  // sky: no surface there
        const float a=prevTerms.y/(d+prevTerms.x); lo=min(lo,a); hi=max(hi,a); hit=hit || abs(a-z)<=tol;
    }
    if(hit) return 1;
    return hi>0 && hi-lo<=.02*z+.01 && z>=lo-tol && z<=hi+tol?1:0;
}
// v1418: the hand (0, 1) that owns P as the far part of what it holds (SpacewarpParams::prev_on), else -1
int FarHand(float3 P,float d0,float d1) {
    if(prevFlags.x==0u) return -1;
    const bool zero=d0<=d1; const float ds=zero?d0:d1;
    if(ds>prevTerms.z || ds<=(zero?palm0.w:palm1.w)) return -1;
    const float slack=.015*ds;  // v1419: the drawn weapon vs the drawn grip, a few tenths of a degree
    if(zero) {
        if(flags.x==0u || prevFlags.y==0u || dot(P,grip0.xyz)-grip0.w<prevTerms.w || PrevShows(PH0,P,slack)!=1) return -1;
        return PrevShows(PW,P,0)==1?-1:0;
    }
    if(flags.y==0u || prevFlags.z==0u || dot(P,grip1.xyz)-grip1.w<prevTerms.w || PrevShows(PH1,P,slack)!=1) return -1;
    return PrevShows(PW,P,0)==1?-1:1;
}
// v1419: distance from p to the segment a-b
float SegmentDistance(float3 p,float3 a,float3 b) {const float3 ab=b-a;const float t=saturate(dot(p-a,ab)/max(dot(ab,ab),1e-12));return distance(p,a+t*ab);}
// v1419: the hand (0, 1) whose weapon body holds P, else -1
int WeaponHand(float3 P) {
    if(flags.x!=0u && wa0.w>0 && SegmentDistance(P,wa0.xyz,wb0.xyz)<=wa0.w) return 0;
    if(flags.y!=0u && wa1.w>0 && SegmentDistance(P,wa1.xyz,wb1.xyz)<=wa1.w) return 1;
    return -1;
}
// v1438 (user, headset v1437: "a warp area around the hands, like a bubble, when hands hover over some object ... same around the
// weapons"): a hand's volume (its palm's reach, its weapon body) took everything inside it, a table under a hovering hand too. Now a point
// there that the previous real frame shows standing still in the world and not where the hand's last step carries it is scenery. Both
// fit on a flat surface sliding along itself; in a palm's outer shell (loose) such a point beyond the palm, seen from the eye, is still
// scenery (the forearm and the fingers lie nearer or within the inner 12 cm, which stays the hand's). misc.w 0: v1437 (no test).
bool StillBesideHand(int side,float3 P,float d,bool loose) {
    if(misc.w<=0 || prevFlags.x==0u || (side==0?prevFlags.y:prevFlags.z)==0u || PrevShows(PW,P,0)!=1) return false;
    if((side==0?PrevShows(PH0,P,.015*d):PrevShows(PH1,P,.015*d))!=1) return true;
    return loose && length(P)>length(side==0?palm0.xyz:palm1.xyz)+.05;
}
// v1439: the drawn leg capsule nearest P (relative to its radius): thigh, shin, foot of either leg. m: its displacement to the slot, b: its
// step since the previous real frame, both interpolated along the capsule. false: no leg there.
bool LegStep(float3 P,out float3 m,out float3 b) {
    m=0; b=0; if(legs.x<=0) return false; float best=1;
    [unroll] for(int k=0;k<2;++k) [unroll] for(int s=0;s<3;++s) {
        const int i=4*k+s;
        const float3 a=legP[i].xyz,ab=legP[i+1].xyz-a;
        const float u=saturate(dot(P-a,ab)/max(dot(ab,ab),1e-12)); const float r=distance(P,a+u*ab)/max(legP[i].w,1e-4);
        if(r<best) {best=r; m=lerp(legD[i].xyz,legD[i+1].xyz,u); b=lerp(legB[i].xyz,legB[i+1].xyz,u);}
    }
    return best<1;
}
// v1460: a torso texel's displacement (class 6): drawn at rest(P + w * torso step), w from the pelvis's share at its height to 1 at the neck's
float3 TorsoStep(float3 P) {
    const float h=dot(P-bodyAxis.xyz,bodyUp.xyz),span=torsoLean.z-torsoLean.y;
    const float wt=span>.05?lerp(saturate(torsoLean.x),1,saturate((h-torsoLean.y)/span)):1;
    const float3 q=P+torso.xyz*wt;
    return (flags.z!=0u?Rigid(RR,q):q)-P;
}
// v1460: a torso point's world step since the previous real frame: the pelvis's at and below its height, the neck's at and above its own
float3 TorsoPast(float3 P) {
    const float h=dot(P-bodyAxis.xyz,bodyUp.xyz),span=torsoLean.z-torsoLean.y;
    return lerp(torsoPastP.xyz,torsoPastN.xyz,span>.05?saturate((h-torsoLean.y)/span):1);
}
// 2026-11-29: P within one of this hand's bones: the palm (the wrist to each finger's first joint, 2.8 cm; to the thumb's, 2 cm) or a
// finger (1.5 cm). Joints: [0] wrist, then 3 per digit (thumb, index, medium, ring, pinky); a joint at the origin is missing.
bool HandBone(int side,float3 P) {
    const int b=side*16; const float3 w=handJoint[b].xyz;
    if(dot(P-w,P-w)>.09) return false;   // nothing of the hand is 30 cm from its wrist
    [loop] for(int f=0;f<5;++f) {
        float3 a=w;
        [loop] for(int k=0;k<3;++k) {
            const float3 c=handJoint[b+1+3*f+k].xyz; if(dot(c,c)<1e-8) break;
            const float r=k==0?(f==0?.02:.028):.015;
            const float3 ab=c-a; const float u=saturate(dot(P-a,ab)/max(dot(ab,ab),1e-8));
            if(distance(P,a+u*ab)<=r) return true;
            a=c;
        }
    }
    return false;
}
// 2026-11-29: P on the forearm from this palm to its elbow (a capsule of 6.5 cm; no forearm under 15 cm)
bool ForearmHas(float4 palm,float4 elb,float3 P) {
    const float3 a=elb.xyz-palm.xyz; const float L2=dot(a,a); if(L2<.0225) return false;
    const float u=dot(P-palm.xyz,a)/L2; if(u<0 || u>1) return false;
    return distance(P,palm.xyz+u*a)<=.065;
}
// The texel's class (the rules in this header's comment; v1424: decided once per texel, its displacement from the class)
// v1555: with an exact rig mask (flags.w bit 1, paired stereo) only what the game drew as the player's arms (254/252), held parts (253/251)
// and body (255) can move with the player; every other texel is the world (still, or a mover by its motion texture), whatever lies near a
// palm, a weapon body or inside the body cylinder. Bit 2: the body is in the mask (else the body rules keep testing unmasked texels).
uint ClassOf(uint2 t,float3 P) {
    const float4 mo=(flags.w&1u)?motionTex[t]:0;
    const float d0=palm0.w>0?distance(P,palm0.xyz):1e9,d1=palm1.w>0?distance(P,palm1.xyz):1e9;
    const bool exact=(flags.w&2u)!=0u; const uint mk=exact?rigTex[t]:0u;
    const bool held=mk==253u,arm=!exact || mk==254u || mk==252u,bodyOk=!exact || (flags.w&4u)==0u || mk==255u || mk==251u;   // v1569: 251 = a body-carried item (paired mask)
    int heldBy=!exact || held?WeaponHand(P):-1;
    if(heldBy>=0 && !exact && StillBesideHand(heldBy,P,heldBy==0?d0:d1,false)) heldBy=-1;  // v1438: scenery inside a weapon body stays
    if(heldBy<0 && (!exact || held || mk==0u)) heldBy=FarHand(P,d0,d1);
    if(heldBy<0 && held) heldBy=flags.x!=0u && (d0<=d1 || flags.y==0u)?0:flags.y!=0u?1:-1;  // v1555: a held part beyond its weapon body: the nearer hand's
    if(heldBy==0) return 1u|TINT;
    if(heldBy==1) return 2u|TINT;
    // 2026-11-29: the drawn hand's own skeleton (SpacewarpParams::hand_joint): its palm and finger bones are the hand, whatever their past
    if(arm && flags.x!=0u && handSkel.x>0 && HandBone(0,P)) return 1u;
    if(arm && flags.y!=0u && handSkel.y>0 && HandBone(1,P)) return 2u;
    // v1534 (user: "spacewarp makes a lot of artifacts around the hand when I take items from the pouch"; Fable 5.2): a palm's outer shell (past
    // its inner 12 cm) no longer hides the player's body: the coat and the thigh under a hand at the belt took the hand's step (a bubble up to
    // 44 cm wide at the hip). In the shell a leg or torso point is the body's when the previous real frame shows it where the BODY's own last
    // step carries it from and not where the hand's does. The inner 12 cm stays the hand's. misc.w 0 (the v1437 switch): as before.
    const bool in0=arm && d0<=palm0.w,in1=arm && d1<=palm1.w;   // v1555: with the mask, only an arm texel is in a palm's reach
    // 2026-11-29 (Fable 5.2; truth runs: half the fast-reach error was the sleeve beyond a palm's reach, class 3 with no motion of its own while
    // the arm moved): each forearm capsule, past the palm's inner 12 cm, moves with its arm (ArmStep)
    if(opts.z>0 && arm) {
        if(flags.x!=0u && elb0.w>0 && d0>Core() && d0<=d1 && ForearmHas(palm0,elb0,P)) return 1u|ARMW;
        if(flags.y!=0u && elb1.w>0 && d1>Core() && ForearmHas(palm1,elb1,P)) return 2u|ARMW;
    }
    const bool shellBody=misc.w>0 && prevFlags.x!=0u && !(in0 && d0<=Core()) && !(in1 && d1<=Core());
    const bool handCarries=(in0 && prevFlags.y!=0u && PrevShows(PH0,P,.015*d0)==1) || (in1 && prevFlags.z!=0u && PrevShows(PH1,P,.015*d1)==1);
    // v1439: the drawn legs, anywhere around the player, above the floor; scenery beside them (still in the world, not carried by the leg's
    // last step) stays
    if(bodyOk && legs.x>0 && bodyUp.w>0 && ((!in0 && !in1) || shellBody)) {
        float3 lm,lb;
        if(LegStep(P,lm,lb) && dot(P-bodyAxis.xyz,bodyUp.xyz)>(legs.y>0?legs.w:body.y)) {  // v1460: the legs' own floor (the feet too)
            const bool scenery=prevFlags.x!=0u && PrevShows(PW,P,0)==1 && PrevShows(PW,P-lb,.01+.01*length(P))!=1;
            if(!scenery && ((!in0 && !in1) || (PrevShows(PW,P-lb,.01+.01*length(P))==1 && !handCarries))) return 5u|LEGW;
        }
    }
    // v1432: the player's own body (legs, torso): inside the player's cylinder above the floor (SpacewarpParams::body_on)
    if(bodyOk && bodyUp.w>0 && ((!in0 && !in1) || shellBody)) {
        const bool shell=in0 || in1;   // v1534: confirmed by the body's own past step below
        const float3 q=P-bodyAxis.xyz; const float h=dot(q,bodyUp.xyz); const float3 hor=q-h*bodyUp.xyz;
        if(h>body.y && h<body.z && dot(hor,hor)<body.x*body.x) {
            if((flags.w&1u)!=0u && terms.z>0 && mo.w>=terms.w) {
                // a motion vector: its own motion when it stays within body_cap of the play space's step (sim 2026-11-20: a guard's sword
                // swing in melee range is further off and stays with the other rules below)
                const float3 rest=flags.z!=0u?Rigid(RR,P)-P:0;
                const float3 m=float3(dot(W2S[0].xyz,mo.xyz),dot(W2S[1].xyz,mo.xyz),dot(W2S[2].xyz,mo.xyz))*terms.z;
                if(length(m-rest)<=body.w && (!shell || !handCarries)) return 5u;
            } else if(flags.z!=0u) {  // none (the engine draws the player's body without one): the play space's step, unless the previous real
                // frame shows scenery there (sim 2026-11-20: rubble a few cm above the root inside the cylinder slid with the player): confirmed
                // still in the world and not where the play space's step puts it. A leg overlapping its own previous place matches both: body.
                // without a usable previous frame (after a gap or a cut) scenery cannot be told apart: no body texel then (review)
                // v1460: with the torso's own past step known, "carried" means where that step puts it (TorsoPast), not the play space's alone
                if(prevFlags.x!=0u && carryTerms.z>0) {
                    const bool still=PrevShows(PW,P,0)==1;
                    const bool carried=torso.w>0 && torsoPastN.w>0?PrevShows(PW,P-TorsoPast(P),.01+.01*length(P))==1:
                                                                   PrevShows(PR,P,carryTerms.y*length(P))==1;
                    const bool scenery=still && !carried;
                    // v1534: in a palm's shell only a point the body's own step carried, and not the hand's
                    if(!scenery && (!shell || (carried && !handCarries))) return torso.w>0?6u:3u;  // (v1439: the drawn legs are taken above, before the cylinder); v1460: the torso with the head
                }
            }
        }
    }
    // v1555: a world texel under the exact mask: still or a mover, unless the previous real frame shows it moved with a hand (within its
    // palm's reach and not standing still in the world: something the mask missed in that hand)
    if(exact && mk==0u) {
        if(prevFlags.x!=0u && PrevShows(PW,P,0)!=1) {
            if(flags.x!=0u && prevFlags.y!=0u && d0<=palm0.w && d0<=d1 && PrevShows(PH0,P,.015*d0)==1) return 1u;
            if(flags.y!=0u && prevFlags.z!=0u && d1<=palm1.w && PrevShows(PH1,P,.015*d1)==1) return 2u;
        }
        // v1556: what the player carries and the mask does not cover (a body on the shoulder, a thing the game's Use holds): the carry rule
        // (v1423), confirmed by the previous real frame - carried with the play space, not standing still in the world
        if(prevFlags.x!=0u && carryTerms.z>0) {const float r=length(P);
            if(r<carryTerms.x && PrevShows(PR,P,carryTerms.y*r)==1 && PrevShows(PW,P,0)!=1) return flags.z!=0u?3u:0u;}
        return mo.w>=terms.w && terms.z>0?4u:0u;
    }
    // v1423: what the player carries, confirmed by the previous real frame, moves with the rest of the rig
    if(prevFlags.x!=0u && carryTerms.z>0) {
        const float r=length(P);
        // 2026-11-29 (Fable 5.2, truth: a swinging hand 0.6 m out was class 3 while walking): not within a drawn palm's reach (opts.y)
        // 2026-11-29 (Fable 5.2; D2 class map: a sweeping hand's interior overlapped its own previous place, passed the carried test and
        // stood still as class 3): the hand's core (inner 12 cm) always stays the hand's; its shell only where the hand's own last step
        // explains the texel (handCarries), so a carried body beside a hand keeps the carry rule
        const bool handReach=opts.y>0 && ((in0 && flags.x!=0u && (d0<=Core() || handCarries)) || (in1 && flags.y!=0u && (d1<=Core() || handCarries)));
        if(r>=C.w && r<carryTerms.x && !handReach && PrevShows(PR,P,carryTerms.y*r)==1 && PrevShows(PW,P,0)!=1) return flags.z!=0u?3u:0u;
    }
    // without a rig mask (true stereo): what lies within a drawn palm's reach, or nearer than C.w metres, is the player's rig
    // v1438: scenery in a palm's outer shell (past the inner 12 cm) stays (StillBesideHand)
    const bool beside0=d0<=palm0.w && d0>Core() && StillBesideHand(0,P,d0,true),beside1=d1<=palm1.w && d1>Core() && StillBesideHand(1,P,d1,true);
    // 2026-11-29: near scenery (SpacewarpParams::near_scenery): still in the world and not carried by the play space's step
    const bool nearScenery=temporal.y>0 && prevFlags.x!=0u && carryTerms.z>0 && length(P)<C.w && PrevShows(PW,P,0)==1 && PrevShows(PR,P,carryTerms.y*length(P))!=1;
    const bool nearRig=C.w>0 && ((length(P)<C.w && !nearScenery) || (d0<=palm0.w && !beside0) || (d1<=palm1.w && !beside1));
    if(exact) {   // v1555: the masked player: an arm texel in a palm's reach is that hand's, else its own motion, else the rest of the rig
        if(arm && flags.x!=0u && in0 && d0<=d1) return 1u;
        if(arm && flags.y!=0u && in1) return 2u;
        if(mo.w>=.5 && terms.z>0) return 4u;
        return flags.z!=0u?3u:0u;
    }
    const uint rig=nearRig?1u:0u;
    if(rig!=0u) {
        if(flags.x!=0u && d0<=palm0.w && d0<=d1 && !beside0) return 1u;
        if(flags.y!=0u && d1<=palm1.w && !beside1) return 2u;
        if(mo.w>=.5 && terms.z>0) return 4u;
        if(flags.z!=0u) return 3u;
        return 0u;
    }
    return mo.w>=terms.w && terms.z>0?4u:0u;
}
)HLSL"
R"HLSL(  // (split: MSVC caps one string literal at 16 KB)
// 2026-11-29: a hand texel along the forearm, from the hand's step (the first quarter: hand and wrist) to the elbow's own at the elbow
// 2026-11-29 (Fable 5.2): a forearm texel (ARMW): the hand's step AT the palm and the elbow's at the elbow, along the segment (no lever arm of
// the wrist's turn down the forearm, which ArmDisp carried)
float3 ArmStep(float4 H[3],float4 E[3],float4 palm,float4 elb,float3 P) {
    const float3 a=elb.xyz-palm.xyz; const float u=saturate(dot(P-palm.xyz,a)/max(dot(a,a),1e-4));
    return lerp(Rigid(H,palm.xyz)-palm.xyz,Rigid(E,elb.xyz)-elb.xyz,u);
}
float3 ArmDisp(float4 H[3],float4 E[3],float4 palm,float4 elb,float3 P) {
    const float3 dh=Rigid(H,P)-P;
    if(elb.w<=0 || opts.w<=0) return dh;   // 2026-11-29: only with arm segments on (the elbows are also the forearm capsules')
    const float3 a=elb.xyz-palm.xyz; const float L2=dot(a,a); if(L2<1e-4) return dh;
    const float s=saturate((dot(P-palm.xyz,a)/L2-.25)/.75);
    return lerp(dh,Rigid(E,P)-P,s);
}
// The texel's displacement in source camera metres, from its class
float3 DisplaceW(uint w,uint2 t,float3 P) {
    const uint c=w&CLASS;
    if(c==1u) return (w&ARMW)?ArmStep(H0,E0,palm0,elb0,P):ArmDisp(H0,E0,palm0,elb0,P);
    if(c==2u) return (w&ARMW)?ArmStep(H1,E1,palm1,elb1,P):ArmDisp(H1,E1,palm1,elb1,P);
    if(c==3u) return Rigid(RR,P)-P;
    if(c==6u) return TorsoStep(P);  // v1460
    if(c==5u) {  // v1432: the play space's step plus the texel's own motion beyond it (the walk cycle), only that part capped
        const float3 rest=flags.z!=0u?Rigid(RR,P)-P:0;
        float3 r;
        if((w&LEGW) && legs.y>0) {  // v1460: the leg's own step (capped), carried by the locomotion: rest(P + step), as a hand
            float3 lm,lb; LegStep(P,lm,lb);
            const float l=length(lm); if(legs.z>0 && l>legs.z) lm*=legs.z/l;
            return (flags.z!=0u?Rigid(RR,P+lm):P+lm)-P;
        }
        if(w&LEGW) {float3 lm,lb; LegStep(P,lm,lb); r=lm-rest;}  // v1438/v1439: the drawn leg's step
        else {const float4 mo=motionTex[t]; r=float3(dot(W2S[0].xyz,mo.xyz),dot(W2S[1].xyz,mo.xyz),dot(W2S[2].xyz,mo.xyz))*terms.z-rest;}
        const float l=length(r),cap=(w&LEGW)?legs.z:body.w; if(cap>0 && l>cap) r*=cap/l;  // v1439: the legs' own cap
        return rest+r;
    }
    if(c==4u) {
        const float4 mo=motionTex[t];float3 m=float3(dot(W2S[0].xyz,mo.xyz),dot(W2S[1].xyz,mo.xyz),dot(W2S[2].xyz,mo.xyz))*terms.z;
        const float l=length(m);if(misc.x>0 && l>misc.x) m*=misc.x/l;  // v1426: the mover cap
        return m;
    }
    return 0;
}
[numthreads(8,8,1)] void Classify(uint3 id : SV_DispatchThreadID) {
    if(any(id.xy>=uint2(grid.xy))) return;
    wordOut[id.xy]=depthTex[id.xy]<=1e-7?SKYCLASS:ClassOf(id.xy,SourcePoint(id.xy));
}
// v1424 (user, headset v1423: "around the hands, weapons, carried bodies and my own body a silhouette frame, a lot of ghosting"): the colour
// image's edges are soft (anti-aliasing, the upscaler, the depth's own jitter) while the depth's are hard. Where two neighbours move
// differently (by more than half a texel), the farther one within EDGE_R texels of the nearer is a rim: its colour is part the nearer
// surface's, so it is not drawn (its cells are filled from beyond it) and no filled cell shows it. The nearer one's edge texel takes its
// colour from further inside (bits 6-8), not the background it leaves. A thin thing seen with background on both sides keeps its own.
[numthreads(8,8,1)] void Edge(uint3 id : SV_DispatchThreadID) {
    const int2 p=int2(id.xy); if(any(p>=int2(grid.xy))) return;
    uint w=classTex[p]; const uint c=w&CLASS; const bool sky=c==SKYCLASS;
    const float3 D=sky?0:DisplaceW(w,uint2(p),SourcePoint(uint2(p)));
    if(step.x==0u) {wordOut[p]=w;return;}  // build/spacewarp-legacy-edges
    const float z=sky?1e30:Ahead(depthTex[p]);
    const float texel=(srcTan.y-srcTan.x)*grid.z;  // tangent per texel
    bool rim=false; float2 away=0; float behind=0;
    [loop] for(int y=-EDGE_R;y<=EDGE_R;++y) [loop] for(int x=-EDGE_R;x<=EDGE_R;++x) {
        const int2 n=p+int2(x,y);
        if((x==0 && y==0) || any(n<0) || any(n>=int2(grid.xy))) continue;
        const uint wn=classTex[n]; const uint cn=wn&CLASS; if(cn==c) continue;
        const bool skyn=cn==SKYCLASS; const float zn=skyn?1e30:Ahead(depthTex[n]);
        const float3 Dn=skyn?0:DisplaceW(wn,uint2(n),SourcePoint(uint2(n)));
        const float gap=length(Dn-D);
        if(zn<z*.95-.01) {if(gap>.5*texel*zn) rim=true;}
        else if(zn>z*1.05+.01 && gap>.5*texel*z) {away+=float2(x,y)*rsqrt(float(x*x+y*y)); behind+=1;}
    }
    if(rim) w|=RIM;
    else if(!sky && behind>0 && length(away)>.5*behind) {
        const uint dir=uint(round(atan2(-away.y,-away.x)/.78539816)+8)%8u;
        w|=FGEDGE|(dir<<6);
    }
    // v1425 (sim crops: thin lines of the wall through a sleeve): one surface split between two classes (the part of an arm within the palm's
    // reach moves with the hand, the rest with the body) tore along the class boundary whenever the two motions differed. Within 4 texels of
    // such a boundary on the same surface (depth within 5 %), the displacement is the tent-weighted mean of that surface's texels around it:
    // the surface stretches across the boundary instead of tearing. Only between the player's own parts (the hands, the rest of the rig):
    // a mover on a wall, or a carried body on the floor, keeps its hard boundary. Depth edges keep theirs (the rim rules above).
    float3 Df=D;
    const bool own=(c>=1u && c<=3u) || c==5u || c==6u;  // hand 0, hand 1, the rest of the rig, v1432 the body, v1460 the torso
    if(own) {
        bool seam=false;
        [loop] for(int y=-4;y<=4 && !seam;y+=2) [loop] for(int x=-4;x<=4;x+=2) {
            const int2 n=p+int2(x,y); if(any(n<0) || any(n>=int2(grid.xy))) continue;
            const uint cn=classTex[n]&CLASS; if(cn==c || ((cn<1u || cn>3u) && cn!=5u && cn!=6u)) continue;
            if(abs(Ahead(depthTex[n])-z)<=.05*z+.005) {seam=true;break;}
        }
        if(seam) {
            float3 sum=0; float wsum=0;
            [loop] for(int y=-4;y<=4;++y) [loop] for(int x=-4;x<=4;++x) {
                const int2 n=p+int2(x,y); if(any(n<0) || any(n>=int2(grid.xy))) continue;
                const uint wn=classTex[n]; if(((wn&CLASS)<1u || (wn&CLASS)>3u) && (wn&CLASS)!=5u && (wn&CLASS)!=6u) continue;
                const float dn=depthTex[n]; if(abs(Ahead(dn)-z)>.05*z+.005) continue;
                const float wt=5-float(max(abs(x),abs(y)));
                sum+=DisplaceW(wn,uint2(n),SourcePoint(uint2(n)))*wt; wsum+=wt;
            }
            if(wsum>0) {Df=sum/wsum;w|=FEATHER;dispOut[p]=float4(Df,0);}  // only feathered texels write (and read) the texture
        }
    }
    wordOut[p]=w;
}
// v1425: a texel's displacement: Edge's feathered one, else its class's
float3 Disp(uint w,uint2 t,float3 P) {return (w&FEATHER)?dispTex[t].xyz:DisplaceW(w,t,P);}
// The cell a source texel lands in and its 1/z bits (sky: 1, the farthest non-empty); false: outside the target or behind it, or a rim
bool Land(uint2 t,out uint2 cell,out uint bits) {
    cell=0; bits=0;
    const uint w=wordTex[t]; if(w&RIM) return false;
    const float2 uv=TexelAt(t); const float d=depthTex[t]; float3 q;
    if(d<=1e-7) {q=MulMT(Ray(srcTan,uv)); bits=1u;}
    else {const float3 P=Ray(srcTan,uv)*Ahead(d); q=MulMT(P+Disp(w,t,P)-C.xyz); bits=asuint(1/max(-q.z,1e-6));}  // v1425: feathered where Edge said so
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
    InterlockedMin(indexOut[cell],(id.y*uint(grid.x)+id.x)|(bits==1u?SKY:0u));
}
float Z(uint bits) {return bits>1u?1/asfloat(bits):1e30;}
bool Surface(uint idx) {return idx!=EMPTY && (idx&(SKY|FILLED))==0u;}
// Crack (distance step.y): from depthIn/indexIn to depthOut/indexOut
[numthreads(8,8,1)] void Crack(uint3 id : SV_DispatchThreadID) {
    const int2 p=int2(id.xy); if(any(p>=int2(grid.xy))) return;
    uint bd=depthIn[p],bi=indexIn[p]; const float zi=bi==EMPTY?1e30:Z(bd); float best=1e30;
    const int2 dirs[4]={int2(1,0),int2(0,1),int2(1,1),int2(1,-1)};
    // v1438 (docs/research/FRAMEGEN-OTHER-MODS.md item 2, thin cracks on very close magnified surfaces): past 2 cells a side, only between
    // two cells whose source texels are neighbours (within 2 texels) of one class: one surface splatted apart by magnification. A gap a
    // mover left beside a surface at its own depth (lab: the mover on a wall, whose edge texels neighbour the wall's) stays a hole
    const int reach=misc.z>0?int(misc.z):2;
    for(int k=0;k<4;++k) for(int d=1;d<=reach;++d) {
        const int2 a=p-dirs[k]*d,b=p+dirs[k]*d;
        if(any(a<0) || any(b<0) || any(a>=int2(grid.xy)) || any(b>=int2(grid.xy))) continue;
        const uint ia=indexIn[a],ib=indexIn[b]; if(!Surface(ia) || !Surface(ib)) continue;
        if(d>2) {
            const uint sa=ia&INDEX,sb=ib&INDEX; const int2 ta=int2(sa%uint(grid.x),sa/uint(grid.x)),tb=int2(sb%uint(grid.x),sb/uint(grid.x));
            if(any(abs(ta-tb)>2) || (wordTex[uint2(ta)]&CLASS)!=(wordTex[uint2(tb)]&CLASS)) continue;  // and of one class (moving alike)
        }
        const uint da=depthIn[a],db=depthIn[b]; const float za=Z(da),zb=Z(db);
        if(abs(za-zb)>.1*min(za,zb) || !(zi>1.1*max(za,zb))) continue;
        const bool takeA=za<=zb; const float z=takeA?za:zb;
        if(z<best) {best=z;bd=takeA?da:db;bi=takeA?ia:ib;}
    }
    depthOut[p]=bd; indexOut[p]=bi;
}
// Fill: an empty cell looks for the first non-empty cell in 8 directions (up to step.y texels) and takes the farthest of them (the
// background behind what moved, never the foreground beside the hole); among seeds within 1 % of the same depth, the closest. Marked
// filled (a sky seed stays sky).
[numthreads(8,8,1)] void Fill(uint3 id : SV_DispatchThreadID) {
    const int2 p=int2(id.xy); if(any(p>=int2(grid.xy))) return;
    uint bd=depthIn[p],bi=indexIn[p];
    if(bi==EMPTY) {
        uint fd=0,fi=EMPTY; float fz=0; int fs=0;
        const int2 dirs[8]={int2(1,0),int2(-1,0),int2(0,1),int2(0,-1),int2(1,1),int2(-1,-1),int2(1,-1),int2(-1,1)};
        [loop] for(int k=0;k<8;++k) {
            [loop] for(int s=1;s<=int(step.y);++s) {
                const int2 n=p+dirs[k]*s; if(any(n<0) || any(n>=int2(grid.xy))) break;
                const uint ni=indexIn[n]; if(ni==EMPTY) continue;
                const uint nd=depthIn[n]; const float nz=Z(nd);
                if(fi==EMPTY || nz>fz*1.01 || (nz>=fz*.99 && s<fs)) {fd=nd;fi=ni;fz=nz;fs=s;}
                break;
            }
        }
        if(fi!=EMPTY) {bd=fd;bi=(fi&SKY)?fi:(fi|FILLED);}
    }
    depthOut[p]=bd; indexOut[p]=bi;
}
)HLSL"
R"HLSL(  // (split: MSVC caps one string literal at 16 KB)
struct Vertex {float4 position : SV_POSITION; float2 uv : TEXCOORD0;};
Vertex FullVS(uint id : SV_VertexID) {Vertex v; v.uv=float2((id<<1)&2,id&2); v.position=float4(v.uv*float2(2,-2)+float2(-1,1),0,1); return v;}
float2 TexelUv(uint idx) {const uint i=idx&INDEX; return TexelAt(uint2(i%uint(grid.x),i/uint(grid.x)));}
// The source image shows this source-camera point: it falls inside it and the source depth there agrees within 2 %
bool Seen(float3 Pk,out uint2 tt) {
    float2 sk; tt=0; if(!ToImage(srcTan,Pk,sk) || any(sk<0) || any(sk>=1)) return false;
    tt=min(uint2(max(sk*grid.xy+depthJitter.xy,0)),uint2(grid.xy)-1); const float d=depthTex[tt]; if(d<=1e-7) return false;
    const float a=Ahead(d); return abs(a+Pk.z)<=.02*a;
}
// v1429: Catmull-Rom from 5 bilinear taps (the corner taps dropped, weights renormalised), clamped to the 2x2 texels around the point
// (no ringing or halo at an edge). uv in 0..1 of the colour image.
float3 SharpSampleTex(Texture2D<float4> tex,float2 uv) {
    uint w,h;tex.GetDimensions(w,h);const float2 size=float2(w,h);
    const float2 pos=uv*size,t1=floor(pos-.5)+.5,f=pos-t1;
    const float2 w0=f*(-.5+f*(1-.5*f)),w1=1+f*f*(-2.5+1.5*f),w2=f*(.5+f*(2-1.5*f)),w3=f*f*(-.5+.5*f);
    const float2 w12=w1+w2,t12=(t1+w2/w12)/size,t0=(t1-1)/size,t3=(t1+2)/size;
    float3 c=tex.SampleLevel(linearClamp,float2(t0.x,t12.y),0).rgb*(w0.x*w12.y)
            +tex.SampleLevel(linearClamp,float2(t12.x,t0.y),0).rgb*(w12.x*w0.y)
            +tex.SampleLevel(linearClamp,t12,0).rgb*(w12.x*w12.y)
            +tex.SampleLevel(linearClamp,float2(t3.x,t12.y),0).rgb*(w3.x*w12.y)
            +tex.SampleLevel(linearClamp,float2(t12.x,t3.y),0).rgb*(w12.x*w3.y);
    c/=(w0.x*w12.y+w12.x*w0.y+w12.x*w12.y+w3.x*w12.y+w12.x*w3.y);
    const int2 b=clamp(int2(floor(pos-.5)),int2(0,0),int2(size)-2);
    const float3 a00=tex.Load(int3(b,0)).rgb,a10=tex.Load(int3(b+int2(1,0),0)).rgb,a01=tex.Load(int3(b+int2(0,1),0)).rgb,a11=tex.Load(int3(b+int2(1,1),0)).rgb;
    return clamp(c,min(min(a00,a10),min(a01,a11)),max(max(a00,a10),max(a01,a11)));
}
float3 SharpSample(float2 uv) {return SharpSampleTex(colourTex,uv);}
// 2026-11-29 (stereo fill, SpacewarpParams::stereo_fill): the other eye's distance along its own view to the surface it shows at its image
// point s (1e30: none, sky)
float3 MulOCT(float3 v) {return OCM[0].xyz*v.x+OCM[1].xyz*v.y+OCM[2].xyz*v.z;}
float OtherAhead(float2 s) {
    const float d=otherDepthTex[min(uint2(max(s,0)*otherTerms.zw),uint2(otherTerms.zw)-1)]; return d<=1e-7?1e30:otherTerms.y/(d+otherTerms.x);
}
// The pixel's ray (source camera coordinates: C + dir z - dSeed, z ahead of the target camera; dSeed: the hole's background seed's own
// displacement, 0 for still scenery) marched in even disparity steps from just behind what this eye's image shows on that ray (zOcc, the
// occluder that hid the hole; else half the seed's depth) to max(3 zSeed, zSeed + 2 m), through the other eye's depth: each step from free
// space (in front of the other eye's surface) into it is bisected; the surface met there must be one the other eye shows (within 2 % + 1 cm
// of its depth), lie inside its colour image, not beside a nearer edge there (its colour filter would bleed that edge in) and not within a
// drawn palm's reach or a weapon body (the moving hand itself, seen from the side). A refused crossing does not end the march (Fable 5.2:
// the ray can pass behind a finger in the other eye and meet a wall it does show). The colour is the other eye's, through its colour camera.
float OtherAheadT(int2 t) {
    const float d=otherDepthTex[clamp(t,int2(0,0),int2(otherTerms.zw)-1)]; return d<=1e-7?1e30:otherTerms.y/(d+otherTerms.x);
}
bool StereoAccept(float3 Xs,float3 X,out float3 rgb) {
    rgb=0; float2 sh; if(!ToImage(otherTan,X,sh) || any(sh<0) || any(sh>=1)) return false;
    const int2 ti=int2(sh*otherTerms.zw); const float a=OtherAheadT(ti); if(!(abs(a+X.z)<=.02*a+.01)) return false;
    const int2 nb[4]={int2(1,0),int2(-1,0),int2(0,1),int2(0,-1)};   // the colour filter reaches ~1.5 display px: one depth texel
    [unroll] for(int j=0;j<4;++j) if(OtherAheadT(ti+nb[j])<.95*a-.005) return false;
    if((flags.x!=0u && palm0.w>0 && distance(Xs,palm0.xyz)<palm0.w) || (flags.y!=0u && palm1.w>0 && distance(Xs,palm1.xyz)<palm1.w) || WeaponHand(Xs)>=0) return false;
    float2 c; if(!ToImage(otherColourTan,MulOCT(X),c) || any(c<0) || any(c>=1)) return false;
    rgb=SharpSampleTex(otherColourTex,c); return true;
}
bool StereoFill(float2 uv,float zSeed,float zOcc,float3 dSeed,out float3 rgb) {
    rgb=0; if(otherTerms.z<=0 || !(zSeed>0) || zSeed>1e4) return false;
    const float3 dir=MulM(Ray(dstTan,uv)),o=C.xyz-dSeed;
    const float z0=zOcc>0 && zOcc<.9*zSeed?1.03*zOcc+.02:max(.1,.5*zSeed),z1=max(3*zSeed,zSeed+2);
    if(!(z1>z0)) return false;
    float prevS=0,prevZ=z0; bool have=false;
    [loop] for(int k=0;k<=24;++k) {
        const float z=1/lerp(1/z0,1/z1,float(k)/24); const float3 Xo=Rigid(OS,o+dir*z); float2 so;
        if(!ToImage(otherTan,Xo,so) || any(so<0) || any(so>=1)) {have=false;continue;}
        const float s=OtherAhead(so)+Xo.z;   // > 0: the point lies in front of the other eye's surface (free space)
        if(have && prevS>0 && s<=0) {
            float lo=prevZ,hi=z;
            [loop] for(int b=0;b<6;++b) {
                const float m=.5*(lo+hi); const float3 Xm=Rigid(OS,o+dir*m); float2 sm;
                if(ToImage(otherTan,Xm,sm) && OtherAhead(saturate(sm))+Xm.z>0) lo=m; else hi=m;
            }
            if(StereoAccept(o+dir*hi,Rigid(OS,o+dir*hi),rgb)) return true;
        }
        prevS=s; prevZ=z; have=true;
    }
    return false;
}
// 2026-11-29 (temporal fill, SpacewarpParams::temporal_fill): StereoFill's march through this eye's previous real frame (PW: source camera
// -> that frame's camera). Refused: the hands and what they hold, and the player's own body (all moved since that frame).
float PrevAheadT(int2 t) {
    const float d=prevDepth[clamp(t,int2(0,0),int2(prevGrid.xy)-1)]; return d<=1e-7?1e30:prevTerms.y/(d+prevTerms.x);
}
bool TemporalAccept(float3 Xs,float3 X,out float3 rgb) {
    rgb=0; float2 sh; if(!ToImage(prevTan,X,sh) || any(sh<0) || any(sh>=1)) return false;
    const int2 ti=int2(sh*prevGrid.xy); const float a=PrevAheadT(ti); if(!(abs(a+X.z)<=.02*a+.01)) return false;
    const int2 nb[4]={int2(1,0),int2(-1,0),int2(0,1),int2(0,-1)};
    [unroll] for(int j=0;j<4;++j) if(PrevAheadT(ti+nb[j])<.95*a-.005) return false;
    if((flags.x!=0u && palm0.w>0 && distance(Xs,palm0.xyz)<palm0.w) || (flags.y!=0u && palm1.w>0 && distance(Xs,palm1.xyz)<palm1.w) || WeaponHand(Xs)>=0) return false;
    if(bodyUp.w>0) {const float3 q=Xs-bodyAxis.xyz; const float hh=dot(q,bodyUp.xyz); const float3 hor=q-hh*bodyUp.xyz; if(hh>body.y && hh<body.z && dot(hor,hor)<body.x*body.x) return false;}
    {float3 lm,lb; if(legs.x>0 && LegStep(Xs,lm,lb)) return false;}
    float2 c; if(!ToImage(prevColourTan,PCM[0].xyz*X.x+PCM[1].xyz*X.y+PCM[2].xyz*X.z,c) || any(c<0) || any(c>=1)) return false;
    rgb=SharpSampleTex(prevColourTex,c); return true;
}
bool TemporalFill(float2 uv,float zSeed,float zOcc,float3 dSeed,out float3 rgb) {
    rgb=0; if(temporal.x<=0 || prevFlags.x==0u || !(zSeed>0) || zSeed>1e4) return false;
    const float3 dir=MulM(Ray(dstTan,uv)),o=C.xyz-dSeed;
    const float z0=zOcc>0 && zOcc<.9*zSeed?1.03*zOcc+.02:max(.1,.5*zSeed),z1=max(3*zSeed,zSeed+2);
    if(!(z1>z0)) return false;
    float prevS=0,prevZ=z0; bool have=false;
    [loop] for(int k=0;k<=24;++k) {
        const float z=1/lerp(1/z0,1/z1,float(k)/24); const float3 Xp=Rigid(PW,o+dir*z); float2 sp;
        if(!ToImage(prevTan,Xp,sp) || any(sp<0) || any(sp>=1)) {have=false;continue;}
        const float s=PrevAheadT(int2(sp*prevGrid.xy))+Xp.z;
        if(have && prevS>0 && s<=0) {
            float lo=prevZ,hi=z;
            [loop] for(int b=0;b<6;++b) {
                const float m=.5*(lo+hi); const float3 Xm=Rigid(PW,o+dir*m); float2 sm;
                if(ToImage(prevTan,Xm,sm) && PrevAheadT(int2(saturate(sm)*prevGrid.xy))+Xm.z>0) lo=m; else hi=m;
            }
            if(TemporalAccept(o+dir*hi,Rigid(PW,o+dir*hi),rgb)) return true;
        }
        prevS=s; prevZ=z; have=true;
    }
    return false;
}
// v1424: a grid cell's texel colour (linear light) through the colour camera: a surface texel at its point, a sky texel in its direction
float3 TexelColour(uint idx) {
    const uint i=idx&INDEX; const uint2 t=uint2(i%uint(grid.x),i/uint(grid.x));
    const float3 Pt=(idx&SKY)?Ray(srcTan,TexelUv(idx)):SourcePoint(t);
    float2 s; if(!ToImage(colourTan,MulCT(Pt),s)) s=TexelUv(idx);
    return colourTex.SampleLevel(linearClamp,saturate(s),0).rgb;
}
// v1424 (the shards and streaks where a moving thing was): an uncovered cell's colour blends the background around it, the first drawn
// (not filled) cell in each of 8 directions that is not nearer than 3/4 of the cell's own depth (the thing that moved is) and moves like
// the cell's own seed (a mover on a wall at the wall's depth is not its background), weighted by 1/distance. false: none found (the seed's
// own colour then)
uint WordOf(uint idx) {const uint i=idx&INDEX; return wordTex[uint2(i%uint(grid.x),i/uint(grid.x))];}
bool Uncovered(uint2 cell,uint seed,out float3 rgb) {
    rgb=0; float wsum=0; const float zc=Z(depthIn[cell]); const uint cls=WordOf(seed)&CLASS;
    const int2 dirs[8]={int2(1,0),int2(-1,0),int2(0,1),int2(0,-1),int2(1,1),int2(-1,-1),int2(1,-1),int2(-1,1)};
    [loop] for(int k=0;k<8;++k) {
        [loop] for(int s=1;s<=96;++s) {  // v1429: 96 (wider holes)
            const int2 n=int2(cell)+dirs[k]*s; if(any(n<0) || any(n>=int2(grid.xy))) break;
            const uint ni=indexIn[n]; if(ni==EMPTY || (ni&FILLED)) continue;
            if(Z(depthIn[n])<.75*zc || (WordOf(ni)&CLASS)!=cls) break;
            const float wgt=1/float(s); rgb+=TexelColour(ni)*wgt; wsum+=wgt; break;
        }
    }
    if(wsum<=0) return false;
    rgb/=wsum; return true;
}
// v1424: once per uncovered cell (render size, not per output pixel): its blended background
[numthreads(8,8,1)] void Blend(uint3 id : SV_DispatchThreadID) {
    const uint2 p=id.xy; if(any(p>=uint2(grid.xy))) return;
    const uint idx=depthIn[p]!=0u?indexIn[p]:EMPTY;
    float3 rgb=0; bool ok=false;
    if(step.x!=0u && idx!=EMPTY && (idx&FILLED)) ok=Uncovered(p,idx,rgb);
    blendOut[p]=float4(rgb,ok?1+float(WordOf(idx)&CLASS):0);  // w: 1 + the seed's class (BlurBlend mixes only equal ones)
}
// v1425: the blend's 8-direction seams (a star in each uncovered area) softened: a tent blur over the uncovered cells only (drawn cells
// neither contribute nor change), filled from the same class of background, 7 taps, along x when step.y is 1, along y when 2
[numthreads(8,8,1)] void BlurBlend(uint3 id : SV_DispatchThreadID) {
    const int2 p=int2(id.xy); if(any(p>=int2(grid.xy))) return;
    const float4 c0=blurIn[p]; if(c0.w<=0) {blendOut[p]=c0;return;}
    const int2 dir=step.y==1u?int2(1,0):int2(0,1);
    float3 sum=0; float n=0;
    [unroll] for(int k=-3;k<=3;++k) {
        const int2 q=p+dir*k; if(any(q<0) || any(q>=int2(grid.xy))) continue;
        const float4 v=blurIn[q]; if(v.w!=c0.w) continue;
        const float wt=4-abs(float(k)); sum+=v.rgb*wt; n+=wt;
    }
    blendOut[p]=float4(sum/n,c0.w);
}
)HLSL"
R"HLSL(  // (split: MSVC caps one string literal at 16 KB)
// 2026-11-29 (plan 3.4, backward gather; build/spacewarp-edge-gather): a pixel whose 3x3 cells hold more than one drawn surface (another
// class, or a depth step over 5 %) is a silhouette: the cell grid alone puts its edge on whole render cells, a step the real frame's
// anti-aliased edge does not have. Each candidate surface, nearest first (at most 3), back-projects the pixel's ray at its own depth through
// its own displacement; the first that lands on a source texel of its own class at that depth (within 2 %, no rim) gives the pixel its
// exact source point. None: the pixel keeps its cell's surface (the path below).
bool Gather(float2 uv,uint2 cell,out float3 P) {
    P=0; uint ci[3]={EMPTY,EMPTY,EMPTY}; float cz[3]={1e30,1e30,1e30}; uint cc[3]={8u,8u,8u}; uint seen=0u;   // the 3 nearest distinct surfaces
    [unroll] for(int j=0;j<9;++j) {
        const int2 q=int2(cell)+int2(j%3-1,j/3-1); if(any(q<0) || any(q>=int2(grid.xy))) continue;
        const uint qi=depthIn[q]!=0u?indexIn[q]:EMPTY; if(qi==EMPTY || (qi&(SKY|FILLED))) {seen|=0x100u;continue;}   // Fable 5.2: an edge against sky or a hole
        const float qz=Z(depthIn[q]); const uint qc=WordOf(qi)&CLASS;
        const bool qown=(qc>=1u && qc<=3u) || qc==5u || qc==6u;   // Fable 5.2: the rig's own classes on one surface are one candidate (Edge feathers them)
        bool known=false; [unroll] for(int k=0;k<3;++k) known=known || (ci[k]!=EMPTY && (cc[k]==qc || (qown && ((cc[k]>=1u && cc[k]<=3u) || cc[k]==5u || cc[k]==6u))) && abs(cz[k]-qz)<=.05*min(cz[k],qz));
        if(known) continue;
        ++seen; int far=0; [unroll] for(int k=1;k<3;++k) if(cz[k]>cz[far]) far=k;
        [unroll] for(int k=0;k<3;++k) if(k==far && qz<cz[k]) {ci[k]=qi;cz[k]=qz;cc[k]=qc;}
    }
    if((seen&0xffu)+(seen>>8)<2u) return false;
    [unroll] for(int pass_=0;pass_<3;++pass_) {   // nearest first
        int b=0; [unroll] for(int k=1;k<3;++k) if(cz[k]<cz[b]) b=k;
        uint bi=EMPTY; float bz=1e30; uint bc=8u; [unroll] for(int k=0;k<3;++k) if(k==b) {bi=ci[k];bz=cz[k];bc=cc[k];}
        if(bi==EMPTY) break;
        const uint i=bi&INDEX; const uint2 t=uint2(i%uint(grid.x),i/uint(grid.x)); const uint w=wordTex[t];
        const float3 d=Disp(w,t,SourcePoint(t)),Pk=MulM(Ray(dstTan,uv)*bz)+C.xyz-d;
        uint2 tt; if(Seen(Pk,tt)) {const uint wt=wordTex[tt]; if((wt&CLASS)==bc && !(wt&RIM)) {P=Pk; return true;}}
        [unroll] for(int k=0;k<3;++k) if(k==b) {ci[k]=EMPTY;cz[k]=1e30;}
    }
    return false;
}
float4 Resolve(Vertex v) : SV_TARGET {
    const float2 uv=v.position.xy*outSize.zw;
    const uint2 cell=min(uint2(uv*grid.xy),uint2(grid.xy)-1);
    const uint idx=depthIn[cell]!=0u?indexIn[cell]:EMPTY;
    // the point (for the sky and uncovered cells: the direction) in source camera coordinates whose colour this pixel shows: the pixel's
    // ray at the cell's depth, back into the source (minus the texel's displacement), wherever the source sees that point (its depth there
    // agrees within 2 %: also in a filled cell on a magnified surface, if its seed did not move); else the texel's own point (a hole behind something that moved
    // shows its background seed, never the foreground in front of it). Then looked up in the colour image through its own camera.
    float3 P;bool tint=false,blended=false;float2 inward=0;float3 blend=0;uint tintClass=0u;
    bool stereo=false;float3 stereoRgb=0;   // 2026-11-29: a real pixel from the other eye (StereoFill)
    if(idx==EMPTY || (idx&SKY)) {
        P=MulM(Ray(dstTan,uv));
        // v1424: a sky cell whose direction the source shows covered by something that moved (or by a rim) shows its own sky texel instead:
        // the sky a moving hand uncovers is not the hand looked up again
        float2 s0;
        if(idx!=EMPTY && ToImage(srcTan,P,s0) && all(s0>=0) && all(s0<1)) {
            const uint w0=wordTex[min(uint2(s0*grid.xy),uint2(grid.xy)-1)];
            if((w0&CLASS)!=SKYCLASS || (w0&RIM)!=0u) P=Ray(srcTan,TexelUv(idx));
        }
        bool gathered=false;
        if(opts.x>0) {float3 Pg; if(Gather(uv,cell,Pg)) {P=Pg;gathered=true;}}   // Fable 5.2: a surface's exact edge into sky or an empty cell
        if(!gathered && idx==EMPTY) {   // 2026-11-29: nothing reached the cell (a very wide hole, the image's edge): the other eye, then this eye's previous frame
            stereo=StereoFill(uv,2,0,0,stereoRgb);
            if(!stereo) stereo=TemporalFill(uv,2,0,0,stereoRgb);
        }
    } else {
        const uint i=idx&INDEX; const uint2 t=uint2(i%uint(grid.x),i/uint(grid.x)); const float3 Ps=SourcePoint(t); const uint w=wordTex[t];
        if(step.w!=0u) {tint=(w&TINT)!=0u;tintClass=w&CLASS;}
        const float3 d=Disp(w,t,Ps),Pk=MulM(Ray(dstTan,uv)*Z(depthIn[cell]))+C.xyz-d;
        // a filled cell takes the back-projected point only from still parts of the source (its seed and the texel it lands on): the
        // place a mover left shows its seed's colour, never the mover seen again. v1424: no cell takes it from a rim texel either.
        uint2 tt; bool use=Seen(Pk,tt);
        if(use) {
            const uint wt=wordTex[tt];
            if(wt&RIM) use=false;
            else if(idx&FILLED) use=all(d==0) && all(Disp(wt,tt,SourcePoint(tt))==0);
        }
        P=use?Pk:Ps;
        if(!use && (idx&FILLED)) {   // 2026-11-29: the other eye shows what this one cannot; zOcc: what this eye shows on that ray (the occluder)
            float zOcc=0; float2 so; if(ToImage(srcTan,Pk,so) && all(so>=0) && all(so<1)) {const float dd=depthTex[min(uint2(max(so*grid.xy+depthJitter.xy,0)),uint2(grid.xy)-1)]; if(dd>1e-7) zOcc=Ahead(dd);}
            stereo=StereoFill(uv,Z(depthIn[cell]),zOcc,d,stereoRgb);
            if(!stereo) stereo=TemporalFill(uv,Z(depthIn[cell]),zOcc,d,stereoRgb);   // 2026-11-29: then this eye's previous real frame
        }
        if(!stereo && !use && (idx&FILLED) && step.x!=0u) {const float4 b=blendTex[cell];if(b.w>0) {blended=true;blend=b.rgb;}}  // v1424: not one seed's streak (Blend)
        // v1424: a moving surface's edge texel shows the colour 1.5 texels further in, not the background it was drawn over
        if(!(idx&FILLED) && (w&FGEDGE)) {const float a=float((w>>6)&7u)*.78539816;inward=float2(cos(a),sin(a))*1.5;}
        if(opts.x>0) {float3 Pg; if(Gather(uv,cell,Pg)) {P=Pg;inward=0;blended=false;stereo=false;}}  // 2026-11-29: exact silhouettes
    }
    float2 s; if(!ToImage(colourTan,MulCT(P),s)) s=uv;
    s+=inward*grid.zw*float2((srcTan.y-srcTan.x)/(colourTan.y-colourTan.x),(srcTan.w-srcTan.z)/(colourTan.w-colourTan.z));
    float3 rgb;  // v1429 (an if, not a ternary: HLSL evaluates both sides of ?:)
    if(stereo) rgb=stereoRgb;
    else if(blended) rgb=blend;
    else if(misc.y>0) rgb=SharpSample(saturate(s));
    else rgb=colourTex.SampleLevel(linearClamp,saturate(s),0).rgb;
    if(step.w==2u) {  // v1432 diagnostics: the class of the texel each pixel came from
        if(tintClass==1u || tintClass==2u) rgb=lerp(rgb,float3(0,1,0),.5);
        else if(tintClass==3u) rgb=lerp(rgb,float3(1,1,0),.5);
        else if(tintClass==4u) rgb=lerp(rgb,float3(0,1,1),.5);
        else if(tintClass==5u) rgb=lerp(rgb,float3(1,0,1),.6);
        else if(tintClass==6u) rgb=lerp(rgb,float3(1,.5,0),.6);  // v1460: the torso, orange
    } else if(tint) rgb=lerp(rgb,float3(1,0,1),.6);
    if(step.z!=0u) rgb=rgb<=.0031308?rgb*12.92:1.055*pow(max(rgb,1e-8),1/2.4)-.055;  // a UNORM target holding sRGB values
    return float4(rgb,1);
}
)HLSL";return text;}
inline void SpacewarpPass::warm_cache() noexcept {
    try {
        const auto& text=shader_source();
        for(const char* e:{"Clear","SplatDepth","SplatIndex","Crack","Fill","Classify","Edge","Blend","BlurBlend"}) {Ptr<ID3DBlob> b,er;(void)shader_cache::compile(text,"spacewarp",e,"cs_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,&b,&er);}
        {Ptr<ID3DBlob> b,er;(void)shader_cache::compile(text,"spacewarp","FullVS","vs_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,&b,&er);}
        {Ptr<ID3DBlob> b,er;(void)shader_cache::compile(text,"spacewarp","Resolve","ps_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,&b,&er);}
    } catch(...) {}
}
inline SpacewarpPass::SpacewarpPass(ID3D11Device* device):device_(device) {
    const std::string& source=shader_source();  // v1428: static (warm_cache)
    const auto compile=[&](const char* entry,const char* target) {
        Ptr<ID3DBlob> blob,errors;
        if(FAILED(shader_cache::compile(source,"spacewarp",entry,target,D3DCOMPILE_OPTIMIZATION_LEVEL3,&blob,&errors)))  // v1428: disk cache
            throw std::runtime_error(std::string("spacewarp shader ")+entry+": "+(errors?static_cast<const char*>(errors->GetBufferPointer()):"compile failed"));
        return blob;
    };
    const auto cs=[&](const char* entry,Ptr<ID3D11ComputeShader>& out) {
        const auto b=compile(entry,"cs_5_0");
        if(FAILED(device_->CreateComputeShader(b->GetBufferPointer(),b->GetBufferSize(),nullptr,&out))) throw std::runtime_error(std::string("spacewarp CS ")+entry);
    };
    cs("Clear",clear_);cs("SplatDepth",splat_depth_);cs("SplatIndex",splat_index_);cs("Crack",crack_);cs("Fill",fill_);
    cs("Classify",classify_);cs("Edge",edge_);cs("Blend",blend_cs_);cs("BlurBlend",blur_cs_);  // v1424, v1425
    {const auto b=compile("FullVS","vs_5_0");if(FAILED(device_->CreateVertexShader(b->GetBufferPointer(),b->GetBufferSize(),nullptr,&vs_))) throw std::runtime_error("spacewarp VS");}
    {const auto b=compile("Resolve","ps_5_0");if(FAILED(device_->CreatePixelShader(b->GetBufferPointer(),b->GetBufferSize(),nullptr,&resolve_))) throw std::runtime_error("spacewarp PS");}
    D3D11_BUFFER_DESC cb{};cb.ByteWidth=sizeof(Constants);cb.Usage=D3D11_USAGE_DYNAMIC;cb.BindFlags=D3D11_BIND_CONSTANT_BUFFER;cb.CPUAccessFlags=D3D11_CPU_ACCESS_WRITE;
    if(FAILED(device_->CreateBuffer(&cb,nullptr,&constants_))) throw std::runtime_error("spacewarp constants");
    D3D11_SAMPLER_DESC sd{};sd.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;sd.AddressU=sd.AddressV=sd.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;sd.MaxLOD=D3D11_FLOAT32_MAX;
    if(FAILED(device_->CreateSamplerState(&sd,&linear_))) throw std::runtime_error("spacewarp sampler");
}

inline bool SpacewarpPass::grids_(unsigned w,unsigned h) {
    if(w==grid_w_ && h==grid_h_ && depth_[0].t) return true;
    for(auto* set:{&depth_,&index_,&word_}) for(auto& g:*set) g={};
    blend_={};disp_={};blend2_={};
    grid_w_=grid_h_=0;
    D3D11_TEXTURE2D_DESC d{};d.Width=w;d.Height=h;d.MipLevels=1;d.ArraySize=1;d.Format=DXGI_FORMAT_R32_UINT;d.SampleDesc.Count=1;
    d.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS;
    for(auto* set:{&depth_,&index_,&word_}) for(auto& g:*set)
        if(FAILED(device_->CreateTexture2D(&d,nullptr,&g.t)) || FAILED(device_->CreateUnorderedAccessView(g.t.Get(),nullptr,&g.u)) ||
           FAILED(device_->CreateShaderResourceView(g.t.Get(),nullptr,&g.s))) return false;
    d.Format=DXGI_FORMAT_R32G32B32A32_FLOAT;  // v1425: displacements
    if(FAILED(device_->CreateTexture2D(&d,nullptr,&disp_.t)) || FAILED(device_->CreateUnorderedAccessView(disp_.t.Get(),nullptr,&disp_.u)) ||
       FAILED(device_->CreateShaderResourceView(disp_.t.Get(),nullptr,&disp_.s))) return false;
    d.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;  // v1424: Blend's colours
    if(FAILED(device_->CreateTexture2D(&d,nullptr,&blend_.t)) || FAILED(device_->CreateUnorderedAccessView(blend_.t.Get(),nullptr,&blend_.u)) ||
       FAILED(device_->CreateShaderResourceView(blend_.t.Get(),nullptr,&blend_.s))) return false;
    if(FAILED(device_->CreateTexture2D(&d,nullptr,&blend2_.t)) || FAILED(device_->CreateUnorderedAccessView(blend2_.t.Get(),nullptr,&blend2_.u)) ||
       FAILED(device_->CreateShaderResourceView(blend2_.t.Get(),nullptr,&blend2_.s))) return false;
    grid_w_=w;grid_h_=h;return true;
}

inline bool SpacewarpPass::run(ID3D11DeviceContext* c,const SpacewarpInputs& in,const SpacewarpParams& p,ID3D11RenderTargetView* target,
                               unsigned out_width,unsigned out_height) {
    if(!c || !in.colour || !in.depth || !target || !in.width || !in.height || !out_width || !out_height || in.width*static_cast<std::uint64_t>(in.height)>0x3fffffffull) return false;
    if(!grids_(in.width,in.height)) return false;
    Constants k{};
    const auto f4=[](float* o,double a,double b,double cc,double d) {o[0]=static_cast<float>(a);o[1]=static_cast<float>(b);o[2]=static_cast<float>(cc);o[3]=static_cast<float>(d);};
    f4(k.source_tan,p.source_tan[0],p.source_tan[1],p.source_tan[2],p.source_tan[3]);f4(k.target_tan,p.target_tan[0],p.target_tan[1],p.target_tan[2],p.target_tan[3]);
    f4(k.grid,in.width,in.height,1.0/in.width,1.0/in.height);f4(k.terms,p.m10,p.m11,p.motion_share,3.0);
    for(int i=0;i<3;++i) {
        f4(k.M[i],p.m[i*3],p.m[i*3+1],p.m[i*3+2],0);f4(k.W2S[i],p.world_to_source[i*3],p.world_to_source[i*3+1],p.world_to_source[i*3+2],0);
        f4(k.H0[i],p.hand[0].r[i*3],p.hand[0].r[i*3+1],p.hand[0].r[i*3+2],p.hand[0].t[i]);f4(k.H1[i],p.hand[1].r[i*3],p.hand[1].r[i*3+1],p.hand[1].r[i*3+2],p.hand[1].t[i]);
        f4(k.E0[i],p.elbow[0].r[i*3],p.elbow[0].r[i*3+1],p.elbow[0].r[i*3+2],p.elbow[0].t[i]);f4(k.E1[i],p.elbow[1].r[i*3],p.elbow[1].r[i*3+1],p.elbow[1].r[i*3+2],p.elbow[1].t[i]);
        f4(k.RR[i],p.rest.r[i*3],p.rest.r[i*3+1],p.rest.r[i*3+2],p.rest.t[i]);
    }
    f4(k.C,p.c[0],p.c[1],p.c[2],in.rig?0:p.rig_near);f4(k.palm0,p.palm[0][0],p.palm[0][1],p.palm[0][2],p.palm[0][3]);f4(k.elb0,p.elbow_at[0][0],p.elbow_at[0][1],p.elbow_at[0][2],p.elbow_at[0][3]);f4(k.elb1,p.elbow_at[1][0],p.elbow_at[1][1],p.elbow_at[1][2],p.elbow_at[1][3]);f4(k.palm1,p.palm[1][0],p.palm[1][1],p.palm[1][2],p.palm[1][3]);
    k.flags[0]=p.hand_on[0];k.flags[1]=p.hand_on[1];k.flags[2]=p.rest_on;k.flags[3]=(in.motion?1u:0u)|(in.rig?2u:0u)|(in.rig && in.rig_body?4u:0u);
    f4(k.out,out_width,out_height,1.0/out_width,1.0/out_height);f4(k.jitter,p.depth_jitter[0],p.depth_jitter[1],static_cast<float>(p.palm_core),0);f4(k.opts,p.edge_gather?1:0,p.carry_fix?1:0,p.forearm?1:0,p.arm_segments?1:0);
    k.temporal[1]=p.near_scenery && p.prev_on && p.carry_on?1.f:0.f;   // 2026-11-29 near scenery
    if(p.temporal_fill && in.prev_colour && p.prev_on && in.prev_depth && in.prev_width && in.prev_height) {   // 2026-11-29 temporal fill (needs the previous frame's depth: prev_on)
        k.temporal[0]=1;
        for(int i=0;i<3;++i) f4(k.PCM[i],p.prev_colour_m[i*3],p.prev_colour_m[i*3+1],p.prev_colour_m[i*3+2],0);
        f4(k.prev_colour_tan,p.prev_colour_tan[0],p.prev_colour_tan[1],p.prev_colour_tan[2],p.prev_colour_tan[3]);
    }
    for(unsigned side=0;side<2;++side) if(p.hand_joints_on[side]) {   // 2026-11-29: the hands' skeletons
        k.hand_skel[side]=1;
        for(unsigned j=0;j<16;++j) f4(k.hand_joint[side*16+j],p.hand_joint[side][j][0],p.hand_joint[side][j][1],p.hand_joint[side][j][2],0);
    }
    if(p.stereo_fill && in.other_colour && in.other_depth && in.other_width && in.other_height) {   // 2026-11-29 stereo fill
        for(int i=0;i<3;++i) {f4(k.OS[i],p.other_from_source.r[i*3],p.other_from_source.r[i*3+1],p.other_from_source.r[i*3+2],p.other_from_source.t[i]);
                              f4(k.OCM[i],p.other_colour_m[i*3],p.other_colour_m[i*3+1],p.other_colour_m[i*3+2],0);}
        f4(k.other_tan,p.other_tan[0],p.other_tan[1],p.other_tan[2],p.other_tan[3]);f4(k.other_terms,p.other_m10,p.other_m11,in.other_width,in.other_height);
        f4(k.other_colour_tan,p.other_colour_tan[0],p.other_colour_tan[1],p.other_colour_tan[2],p.other_colour_tan[3]);
    }k.step[0]=p.soft_edges?1u:0u;f4(k.misc,p.mover_cap,p.sharp_resample?1:0,p.crack_reach,p.hand_scenery?1:0);
    k.step[2]=p.encode_srgb?1u:0u;k.step[3]=p.debug_tint_classes?2u:p.debug_tint_held?1u:0u;
    if(p.body_on) {f4(k.body_up,p.body_up[0],p.body_up[1],p.body_up[2],1);f4(k.body,p.body_radius,p.body_floor,p.body_top,p.body_cap);  // v1432
                   f4(k.body_axis,p.body_axis[0],p.body_axis[1],p.body_axis[2],0);
                   if(p.torso_on) {f4(k.torso,p.torso_step[0],p.torso_step[1],p.torso_step[2],1);f4(k.torso_lean,p.torso_rho,p.torso_pelvis_h,p.torso_neck_h,0);  // v1460
                       if(p.torso_past_on) {f4(k.torso_past_p,p.torso_past_pelvis[0],p.torso_past_pelvis[1],p.torso_past_pelvis[2],0);
                                            f4(k.torso_past_n,p.torso_past_neck[0],p.torso_past_neck[1],p.torso_past_neck[2],1);}}
                   if(p.legs_on) {f4(k.legs,1,p.legs_local?1:0,p.leg_cap,p.legs_floor);  // v1439; v1460 legs_local, its floor
                       for(unsigned i=0;i<8;++i) {f4(k.leg_p[i],p.leg_point[i][0],p.leg_point[i][1],p.leg_point[i][2],p.leg_point[i][3]);
                           f4(k.leg_d[i],p.leg_step[i][0],p.leg_step[i][1],p.leg_step[i][2],0);f4(k.leg_b[i],p.leg_past[i][0],p.leg_past[i][1],p.leg_past[i][2],0);}}}
    {const auto& cm=p.colour_camera?p.colour_m:std::array<double,9>{1,0,0,0,1,0,0,0,1};const auto& ct=p.colour_camera?p.colour_tan:p.source_tan;
     for(int i=0;i<3;++i) f4(k.CM[i],cm[i*3],cm[i*3+1],cm[i*3+2],0);f4(k.colour_tan,ct[0],ct[1],ct[2],ct[3]);}
    f4(k.wa0,p.weapon[0][0],p.weapon[0][1],p.weapon[0][2],p.weapon[0][6]);f4(k.wb0,p.weapon[0][3],p.weapon[0][4],p.weapon[0][5],0);  // v1419
    f4(k.wa1,p.weapon[1][0],p.weapon[1][1],p.weapon[1][2],p.weapon[1][6]);f4(k.wb1,p.weapon[1][3],p.weapon[1][4],p.weapon[1][5],0);
    if(p.prev_on && in.prev_depth && in.prev_width && in.prev_height) {  // v1418
        for(int i=0;i<3;++i) {
            f4(k.PW[i],p.prev_world.r[i*3],p.prev_world.r[i*3+1],p.prev_world.r[i*3+2],p.prev_world.t[i]);
            f4(k.PH0[i],p.prev_hand[0].r[i*3],p.prev_hand[0].r[i*3+1],p.prev_hand[0].r[i*3+2],p.prev_hand[0].t[i]);
            f4(k.PH1[i],p.prev_hand[1].r[i*3],p.prev_hand[1].r[i*3+1],p.prev_hand[1].r[i*3+2],p.prev_hand[1].t[i]);
        }
        f4(k.prev_tan,p.prev_tan[0],p.prev_tan[1],p.prev_tan[2],p.prev_tan[3]);f4(k.prev_terms,p.prev_m10,p.prev_m11,p.hand_far,p.hand_back);
        f4(k.prev_grid,in.prev_width,in.prev_height,0,0);f4(k.grip0,p.grip[0][0],p.grip[0][1],p.grip[0][2],p.grip[0][3]);f4(k.grip1,p.grip[1][0],p.grip[1][1],p.grip[1][2],p.grip[1][3]);
        k.prev_flags[0]=1;k.prev_flags[1]=p.prev_hand_on[0];k.prev_flags[2]=p.prev_hand_on[1];
        if(p.carry_on) {  // v1423
            for(int i=0;i<3;++i) f4(k.PR[i],p.prev_rest.r[i*3],p.prev_rest.r[i*3+1],p.prev_rest.r[i*3+2],p.prev_rest.t[i]);
            f4(k.carry,p.carry_reach,p.carry_slack,1,0);
        }
    }
    const auto upload=[&](std::uint32_t distance) {
        k.step[1]=distance;D3D11_MAPPED_SUBRESOURCE m{};
        if(FAILED(c->Map(constants_.Get(),0,D3D11_MAP_WRITE_DISCARD,0,&m))) return false;
        std::memcpy(m.pData,&k,sizeof k);c->Unmap(constants_.Get(),0);return true;
    };
    if(!upload(1)) return false;
    ID3D11Buffer* cbs[]{constants_.Get()};c->CSSetConstantBuffers(0,1,cbs);c->PSSetConstantBuffers(0,1,cbs);
    ID3D11ShaderResourceView* inputs[4]{in.depth,in.motion,in.rig,in.colour};c->CSSetShaderResources(0,4,inputs);
    ID3D11ShaderResourceView* previous[1]{k.prev_flags[0]?in.prev_depth:nullptr};c->CSSetShaderResources(6,1,previous);
    const UINT gx=(in.width+7)/8,gy=(in.height+7)/8;
    const auto bind_out=[&](int side) {ID3D11UnorderedAccessView* u[2]{depth_[side].u.Get(),index_[side].u.Get()};c->CSSetUnorderedAccessViews(0,2,u,nullptr);};
    const auto bind_in=[&](int side) {ID3D11ShaderResourceView* s[2]{side>=0?depth_[side].s.Get():nullptr,side>=0?index_[side].s.Get():nullptr};c->CSSetShaderResources(4,2,s);};
    {   // v1424: each texel's class once, then its rim / edge word (Edge reads the classes as t8, writes u2; the rest read the words as t7)
        ID3D11UnorderedAccessView* none[1]{};ID3D11ShaderResourceView* nones[2]{};c->CSSetShaderResources(7,2,nones);
        ID3D11UnorderedAccessView* cls[1]{word_[0].u.Get()};c->CSSetUnorderedAccessViews(2,1,cls,nullptr);
        c->CSSetShader(classify_.Get(),nullptr,0);c->Dispatch(gx,gy,1);
        c->CSSetUnorderedAccessViews(2,1,none,nullptr);
        ID3D11ShaderResourceView* classes[1]{word_[0].s.Get()};c->CSSetShaderResources(8,1,classes);
        ID3D11UnorderedAccessView* words[1]{word_[1].u.Get()};c->CSSetUnorderedAccessViews(2,1,words,nullptr);
        ID3D11UnorderedAccessView* disps[1]{disp_.u.Get()};c->CSSetUnorderedAccessViews(4,1,disps,nullptr);  // v1425
        c->CSSetShader(edge_.Get(),nullptr,0);c->Dispatch(gx,gy,1);
        c->CSSetUnorderedAccessViews(4,1,none,nullptr);
        ID3D11ShaderResourceView* displacements[1]{disp_.s.Get()};c->CSSetShaderResources(10,1,displacements);
        c->CSSetUnorderedAccessViews(2,1,none,nullptr);
        ID3D11ShaderResourceView* texel_words[2]{word_[1].s.Get(),nullptr};c->CSSetShaderResources(7,2,texel_words);
    }
    bind_in(-1);bind_out(0);
    c->CSSetShader(clear_.Get(),nullptr,0);c->Dispatch(gx,gy,1);
    c->CSSetShader(splat_depth_.Get(),nullptr,0);c->Dispatch(gx,gy,1);
    c->CSSetShader(splat_index_.Get(),nullptr,0);c->Dispatch(gx,gy,1);
    int side=0;  // the grid holding the latest result
    const auto step=[&](ID3D11ComputeShader* shader) {
        ID3D11UnorderedAccessView* none[2]{};c->CSSetUnorderedAccessViews(0,2,none,nullptr);
        bind_in(side);bind_out(1-side);c->CSSetShader(shader,nullptr,0);c->Dispatch(gx,gy,1);bind_in(-1);side=1-side;
    };
    step(crack_.Get());step(crack_.Get());
    for(int i=0;i<fill_passes;++i) {if(!upload(fill_reach)) return false;step(fill_.Get());}  // a second pass reaches on from filled seeds
    last_side_=side;
    if(p.soft_edges) {   // v1424: the uncovered cells' blended background, from the final grid (t4/t5), the colour (t3) and the texel words (t7)
        ID3D11UnorderedAccessView* none[2]{};c->CSSetUnorderedAccessViews(0,2,none,nullptr);bind_in(side);
        ID3D11SamplerState* samplers[]{linear_.Get()};c->CSSetSamplers(0,1,samplers);
        ID3D11UnorderedAccessView* b[1]{blend_.u.Get()};c->CSSetUnorderedAccessViews(3,1,b,nullptr);
        c->CSSetShader(blend_cs_.Get(),nullptr,0);c->Dispatch(gx,gy,1);
        ID3D11UnorderedAccessView* nb[1]{};c->CSSetUnorderedAccessViews(3,1,nb,nullptr);bind_in(-1);
        // v1425: blur the blend along x (blend_ -> blend2_), then along y (blend2_ -> blend_)
        c->CSSetShader(blur_cs_.Get(),nullptr,0);ID3D11ShaderResourceView* nsrv[1]{};
        for(int pass_=0;pass_<2;++pass_) {
            if(!upload(pass_?2u:1u)) return false;
            Grid& from=pass_?blend2_:blend_;Grid& to=pass_?blend_:blend2_;
            ID3D11ShaderResourceView* src[1]{from.s.Get()};c->CSSetShaderResources(11,1,src);
            ID3D11UnorderedAccessView* dst[1]{to.u.Get()};c->CSSetUnorderedAccessViews(3,1,dst,nullptr);
            c->Dispatch(gx,gy,1);
            c->CSSetUnorderedAccessViews(3,1,nb,nullptr);c->CSSetShaderResources(11,1,nsrv);
        }
    }
    {ID3D11UnorderedAccessView* none[2]{};c->CSSetUnorderedAccessViews(0,2,none,nullptr);ID3D11ShaderResourceView* nones[12]{};c->CSSetShaderResources(0,12,nones);c->CSSetShader(nullptr,nullptr,0);}
    // resolve at the output size
    D3D11_VIEWPORT vp{0,0,static_cast<float>(out_width),static_cast<float>(out_height),0,1};c->RSSetViewports(1,&vp);
    c->OMSetRenderTargets(1,&target,nullptr);c->OMSetBlendState(nullptr,nullptr,0xffffffff);c->OMSetDepthStencilState(nullptr,0);c->RSSetState(nullptr);
    c->IASetInputLayout(nullptr);c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->HSSetShader(nullptr,nullptr,0);c->DSSetShader(nullptr,nullptr,0);c->GSSetShader(nullptr,nullptr,0);
    c->VSSetShader(vs_.Get(),nullptr,0);c->PSSetShader(resolve_.Get(),nullptr,0);
    ID3D11ShaderResourceView* ps[11]{in.depth,in.motion,in.rig,in.colour,depth_[side].s.Get(),index_[side].s.Get(),previous[0],word_[1].s.Get(),nullptr,blend_.s.Get(),disp_.s.Get()};
    c->PSSetShaderResources(0,11,ps);
    {ID3D11ShaderResourceView* other[3]{k.other_terms[2]>0?in.other_colour:nullptr,k.other_terms[2]>0?in.other_depth:nullptr,k.temporal[0]>0?in.prev_colour:nullptr};c->PSSetShaderResources(12,3,other);}   // 2026-11-29
    ID3D11SamplerState* samplers[]{linear_.Get()};c->PSSetSamplers(0,1,samplers);
    c->Draw(3,0);
    ID3D11ShaderResourceView* nones[15]{};c->PSSetShaderResources(0,15,nones);
    ++passes;return true;
}
} // namespace d2vr
