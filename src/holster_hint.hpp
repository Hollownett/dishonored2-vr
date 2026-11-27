#pragma once
// 2026-11-27 (user: "when I holster a weapon or put a mine in a pouch, draw a simple pouch symbol near my hip, like other VR mods"):
// a small head-facing pouch glyph at the body place a hand can use right now. Pure policy + the 32x32 image; game_xr draws it.
// Shown while the hand is within approach_scale x the place's radius; faint on the approach, bright (gold) once inside the place.
#include "holster_rig.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

namespace d2vr {
struct HolsterHint {Vec3 centre{};float strength{};bool inside{};HolsterPlace place{};};
namespace holster_hint {
constexpr double approach_scale=2.2;
// Which places a hand holding `held` can use: the same table as HolsterRig::classify (sword: shoulders, gun: hips, gadget / Heart: any,
// empty: pouches and the pocket), narrowed by what is switched on. Swords get no hint (the shoulder is behind the head).
inline bool usable(HeldKind held,HolsterPlace p,bool stow_on,bool heart_on,bool draw_on,bool have_pouch_item) {
    const bool shoulder=p==HolsterPlace::shoulder_left || p==HolsterPlace::shoulder_right;
    const bool hip=p==HolsterPlace::hip_left || p==HolsterPlace::hip_right;
    const bool pouch=p==HolsterPlace::pouch_left || p==HolsterPlace::pouch_right;
    switch(held) {
        case HeldKind::gun: return p==HolsterPlace::hip_left;   // the gun holster is the left hip (GunGrip, the drawn hip copy)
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
// A pouch: a rounded bag outline with a flap and a button, cream (gold when inside), alpha = strength. Straight alpha, sRGB.
inline std::array<std::uint8_t,32*32*4> image(float strength,bool inside) {
    std::array<std::uint8_t,32*32*4> px{};
    const auto box=[](double x,double y,double cx,double cy,double hx,double hy,double r) {   // signed distance to a rounded box
        const double qx=std::fabs(x-cx)-hx+r,qy=std::fabs(y-cy)-hy+r;
        return std::hypot(std::max(qx,0.),std::max(qy,0.))+std::min(std::max(qx,qy),0.)-r;
    };
    for(int y=0;y<32;++y) for(int x=0;x<32;++x) {
        const double fx=x+.5,fy=y+.5;
        const double bag=std::fabs(box(fx,fy,16,18,11,10,4))-1.3;                     // body outline
        const double flap=std::fabs(box(fx,fy,16,11,11,3.2,2))-1.1;                    // flap across the top
        const double button=std::hypot(fx-16,fy-15.5)-2.2;                             // the clasp
        const double fill=box(fx,fy,16,18,11,10,4);                                    // faint inside so it reads on dark scenes
        double a=std::clamp(.5-std::min({bag,flap,button}),0.,1.);
        if(fill<0) a=std::max(a,.22);
        const auto i=static_cast<std::size_t>((y*32+x)*4);
        px[i]=inside?255:236;px[i+1]=inside?204:228;px[i+2]=inside?92:210;
        px[i+3]=static_cast<std::uint8_t>(std::clamp(a*strength*255.,0.,255.));
    }
    return px;
}
} // namespace holster_hint
} // namespace d2vr
