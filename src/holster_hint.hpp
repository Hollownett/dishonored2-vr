#pragma once
// 2026-11-27 (user: "when I holster a weapon or put a mine in a pouch, draw a simple pouch symbol near my hip, like other VR games"):
// a small head-facing pouch glyph at the body place a hand can use right now. Pure policy + the 128x128 image; game_xr draws it.
// Pouch/Heart hints show while the hand is within approach_scale x the place's radius (faint on the approach, bright/gold inside).
// 2026-12-20 (v1786b, tester's white gun-hip icon): hip-place hints are INSIDE-ONLY (the reported icon is the gun hip; a
// gadget stowed at a hip is the same place). A hip icon is only selected once the hand is inside the hip radius, so it
// cannot float in the approach ring/foreground when a body/pelvis frame is shifted. Pouch/Heart keep their approach ring.
#include "holster_rig.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

namespace d2vr {
// 2026-11-28 (user: "make belt icons slot relative: on a hip a gun icon, on the heart a heart icon, on belt items one mine/grenade icon")
enum class HintIcon : unsigned char {gadget,gun,heart};
struct HolsterHint {Vec3 centre{};float strength{};bool inside{};HolsterPlace place{};HintIcon icon{};};
namespace holster_hint {
constexpr double approach_scale=2.2;
inline bool hip_place(HolsterPlace p) noexcept {return p==HolsterPlace::hip_left || p==HolsterPlace::hip_right;}
// Hip places have no approach ring: both the pick and the draw guard require an inside hint (an icon at the hip, not in front).
inline double approach_scale_for(HolsterPlace p) noexcept {return hip_place(p)?1.0:approach_scale;}
// What the slot gives or takes for this hand: a hand putting something back shows that thing (a mine stowed at a hip goes to the belt),
// an empty hand shows what the place holds (hip: its gun, the pocket: the Heart, a pouch: its gadget).
inline HintIcon icon_for(HolsterPlace p,HeldKind held) noexcept {
    switch(held) {
        case HeldKind::gadget: return HintIcon::gadget;
        case HeldKind::heart: return HintIcon::heart;
        case HeldKind::gun: return HintIcon::gun;
        default: return p==HolsterPlace::hip_left || p==HolsterPlace::hip_right?HintIcon::gun:p==HolsterPlace::heart_pocket?HintIcon::heart:HintIcon::gadget;
    }
}
// The hint is a 7-8 cm quad at a body place. A bad body/pelvis frame or a stale mapping can put that place in
// the headset's near field; drawing the slot icon there would cover the view with one huge bitmap for a frame.
// A real hip/pouch/chest hint is always tens of centimetres from the eye, so keep a conservative near/far band.
inline constexpr double hint_min_eye_m=0.30,hint_max_eye_m=2.0;
inline bool hint_in_view_range(const Vec3& centre,const Vec3& eye) noexcept {
    if(!finite(centre) || !finite(eye)) return false;
    const double d=length(centre-eye);
    return std::isfinite(d) && d>=hint_min_eye_m && d<=hint_max_eye_m;
}
// Where a body place may appear in XR local space (OpenXR: +Y up, -Z forward). The eye/head midpoint and the hand are the
// current tracked poses at draw time, so this is independent of headset resolution/FOV and body calibration. A hint that
// is not near the hand that is using the place, or that is at eye level/in front of the face, is not at its place: do not
// draw it there. Bounds allow physical lean/crouch; a hip is ~0.7 m below the eyes (the hip hint is inside-only).
struct HintPlaceBand {double min_drop{},max_drop{},min_horizontal{},max_horizontal{},max_hand{},max_vertical{},
    max_hand_inside{},max_vertical_inside{};};
inline HintPlaceBand hint_place_band(HolsterPlace p) noexcept {
    switch(p) {
        // v1784b: the old bands allowed a yellow (inside) hip icon lifted ~0.36 m above the hand (the v1783 root-step
        // magnitude) to pass: 0.48 m hand radius, 0.40 m hand height, 0.12 m minimum drop, 0.20 m minimum range. A raised
        // hip/chest hint at 0.43 m from the eye was still drawn (hand 0.36 m away, drop 0.29 m). A real hip/pouch is well
        // below the eyes (~0.6 m); an inside hint's hand is within the place's radius (~0.17 m hip, 0.13 m pouch/Heart).
        // v1786b: hip hints are inside-only (holster_hint::pick never selects a hip in the approach ring, and
        // holster_layer rejects any hip hint with inside=false). The hip band is therefore the inside bound for both
        // cases: 0.17 m place radius + a 0.03 m re-placement/controller margin, and the horizontal body zone is
        // bounded (0.55 m) so a grossly shifted pelvis cannot keep the icon inside the old 0.95 m band.
        case HolsterPlace::hip_left: case HolsterPlace::hip_right: return {.40,1.15,0.,.55,.20,.18,.20,.18};
        case HolsterPlace::pouch_left: case HolsterPlace::pouch_right: return {.35,1.15,0.,.95,.32,.28,.17,.15};
        case HolsterPlace::heart_pocket: return {.12,.75,0.,.75,.32,.28,.17,.15};
        default: return {.40,1.30,0.,1.10,.50,.40,.25,.20};
    }
}
// Place band around the current head: a hip/pouch hint sits below the eyes (drop = eye.y - centre.y on +Y up), and near the
// body laterally/forward; the Heart pocket sits lower on the chest. A point in front of the face at eye level fails.
inline bool hint_in_body_zone(const HolsterHint& h,const Vec3& eye) noexcept {
    if(!finite(h.centre) || !finite(eye)) return false;
    const auto band=hint_place_band(h.place);
    const double drop=eye.y-h.centre.y;
    const double horizontal=std::hypot(h.centre.x-eye.x,h.centre.z-eye.z);
    return std::isfinite(drop) && std::isfinite(horizontal) &&
           drop>=band.min_drop && drop<=band.max_drop &&
           horizontal>=band.min_horizontal && horizontal<=band.max_horizontal;
}
// A hint is shown while the hand is within the place's approach ring (pouch/Heart 0.286 m), and the hand is inside the
// place's radius (hip 0.17 m, pouch/Heart 0.13 m) for the gold "inside" icon; hips are inside-only (see
// approach_scale_for). At draw time it must still be near that hand in XR: a stale/mis-mapped centre (e.g. 0.7 m in front
// while the hand is at the hip, or a 0.36 m root step lifting a gold inside hint to chest height) fails.
inline bool hint_near_hand(const HolsterHint& h,const Vec3& hand) noexcept {
    if(!finite(h.centre) || !finite(hand)) return false;
    const auto band=hint_place_band(h.place);
    const double d=length(h.centre-hand);
    const double vertical=std::fabs(h.centre.y-hand.y);
    const double max_d=h.inside?band.max_hand_inside:band.max_hand;
    const double max_v=h.inside?band.max_vertical_inside:band.max_vertical;
    return std::isfinite(d) && std::isfinite(vertical) && d<=max_d && vertical<=max_v;
}
// Which places a hand holding `held` can use: the same table as HolsterRig::classify (sword: shoulders, gun: hips, gadget / Heart: any,
// empty: pouches and the pocket), narrowed by what is switched on. Swords get no hint (the shoulder is behind the head).
// gun_hip: the hip a gun goes to (0 left, 1 right: the gun hand's own side, dxgi_probe active_hip_side).
inline bool usable(HeldKind held,HolsterPlace p,bool stow_on,bool heart_on,bool draw_on,bool have_pouch_item,unsigned gun_hip=0) {
    const bool shoulder=p==HolsterPlace::shoulder_left || p==HolsterPlace::shoulder_right;
    const bool hip=p==HolsterPlace::hip_left || p==HolsterPlace::hip_right;
    const bool pouch=p==HolsterPlace::pouch_left || p==HolsterPlace::pouch_right;
    switch(held) {
        case HeldKind::gun: return gun_hip<2 && p==(gun_hip==1?HolsterPlace::hip_right:HolsterPlace::hip_left);   // 2 = its hip is full   // the gun hand's own hip (GunGrip, the drawn hip copy)
        case HeldKind::gadget: return stow_on && (pouch || hip);   // a mine / grenade goes back to the belt
        case HeldKind::heart: return heart_on && (p==HolsterPlace::heart_pocket || pouch);
        case HeldKind::empty: return draw_on && ((pouch && have_pouch_item) || (p==HolsterPlace::heart_pocket && heart_on));
        default: (void)shoulder;return false;
    }
}
// The nearest usable place within its approach radius, or nothing. centre(p) returns the place's world centre (nullopt = unavailable),
// radius(p) its radius. strength: .35 at the approach edge rising to .7 at the place's edge, 1 inside.
template<class Centre,class Radius,class Usable>
std::optional<HolsterHint> pick(Vec3 hand,Centre centre,Radius radius,Usable usable_place) {
    std::optional<HolsterHint> best;double best_d=1e9;
    if(!finite(hand)) return best;
    for(unsigned i=1;i<static_cast<unsigned>(HolsterPlace::count);++i) {
        const auto p=static_cast<HolsterPlace>(i);
        if(!usable_place(p)) continue;
        const auto c=centre(p);if(!c || !finite(*c)) continue;
        const double r=radius(p);if(!(r>0)) continue;
        const double d=length(hand-*c),outer=r*approach_scale_for(p);
        if(d>=outer || d>=best_d) continue;
        HolsterHint h{*c,1.f,d<r,p};
        if(!h.inside) h.strength=static_cast<float>(.35+.35*std::clamp((outer-d)/(outer-r),0.,1.));
        best=h;best_d=d;
    }
    return best;
}
// v1548 (user, D2 headset v1547: "the Heart icon sometimes appears by itself"): an empty hand's draw hint at a place where hands rest and gesture
// (the chest pocket: an empty hand is the default state, and the 2.2 x approach ring took ~29 cm around the chest) waits until the hand has
// SETTLED in the place: inside its radius, slower than max_speed, for dwell_ms. One per hand, fed every control sample.
struct Settle {
    double max_speed=.6;std::uint64_t dwell_ms=150;
    Vec3 prev{};std::uint64_t prev_ms{},since{};double speed{99};bool have{};
    bool update(Vec3 hand,const std::optional<Vec3>& centre,double radius,std::uint64_t now_ms) noexcept {
        if(!finite(hand)) {since=0;have=false;return false;}
        if(have && now_ms>prev_ms+3) speed=length(hand-prev)/(static_cast<double>(now_ms-prev_ms)/1000.);
        if(!have || now_ms>prev_ms+3) {prev=hand;prev_ms=now_ms;have=true;}
        const bool in=centre && finite(*centre) && length(hand-*centre)<radius && speed<max_speed;
        if(!in) {since=0;return false;}
        if(!since) since=now_ms;
        return now_ms-since>=dwell_ms;
    }
};
// The image: slot_icon.hpp (2026-11-28; the pouch glyph that stood here for every place is gone).
} // namespace holster_hint
} // namespace d2vr
