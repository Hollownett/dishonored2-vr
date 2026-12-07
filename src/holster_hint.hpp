#pragma once
// 2026-11-27 (user: "when I holster a weapon or put a mine in a pouch, draw a simple pouch symbol near my hip, like other VR games"):
// a small head-facing pouch glyph at the body place a hand can use right now. Pure policy + the 32x32 image; game_xr draws it.
// Shown while the hand is within approach_scale x the place's radius; faint on the approach, bright (gold) once inside the place.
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
        const double d=length(hand-*c),outer=r*approach_scale;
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
