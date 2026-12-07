#pragma once
// Fingers against the OTHER hand and its held weapon, and the held weapon's line for hand_weapon_contact.hpp (docs/hand-pair-collision.md).
// Pure maths: the shapes are finger_ik.hpp HeldShapes, so the fingers stop on the other hand exactly as they stop on a wall or a prop
// (finger_contact's entry rule: a finger already inside a shape is not blocked by it until it has left it, so nothing pops).
#include "finger_ik.hpp"
#include "hand_weapon_contact.hpp"
#include <algorithm>
#include <array>
#include <cmath>

namespace d2vr {
// The held weapon as a line in its hand's grip frame (start, unit axis, length, radius): recorded where the world sweep builds it, so the
// hand/weapon contact uses the same weapon the sweep uses (copies included), then posed on the grip the contact sees.
struct WeaponLine {Vec3 start{},axis{};double length{},radius{};bool blade{};};
inline Vec3 grip_into(const WorldTrackedPose& g,Vec3 v) noexcept {return {dot(v,g.basis[0]),dot(v,g.basis[1]),dot(v,g.basis[2])};}
inline Vec3 grip_out(const WorldTrackedPose& g,Vec3 v) noexcept {return g.basis[0]*v.x+g.basis[1]*v.y+g.basis[2]*v.z;}
inline WeaponLine weapon_line_local(const WorldTrackedPose& grip,Vec3 start,Vec3 axis,double length,double radius,bool blade) noexcept {
    return {grip_into(grip,start-grip.position),grip_into(grip,unit(axis)),length,radius,blade};
}
inline HwcCapsule weapon_capsule(const WorldTrackedPose& grip,const WeaponLine& l) noexcept {
    const Vec3 a=grip.position+grip_out(grip,l.start);
    return {a,a+grip_out(grip,l.axis)*l.length,l.radius};
}
}

namespace d2vr::rig {
inline constexpr double other_hand_reach=.14;   // m from this palm: farther parts are out of every finger's reach (knuckle offset + finger)
// A capsule as a HeldShape (finger_ik.hpp: half {h,0,0} along basis[0]); a point (a==b) is a sphere.
inline HeldShape capsule_shape(Vec3 a,Vec3 b,double radius) noexcept {
    const Vec3 d=b-a;const double l=length(d);
    const Vec3 x=l>1e-9?d*(1./l):Vec3{1,0,0};
    const Vec3 y=unit(cross(x,std::abs(x.x)<.9?Vec3{1,0,0}:Vec3{0,1,0}));
    HeldShape s{};s.frame.position=(a+b)*.5;s.frame.basis={x,y,cross(x,y)};s.half={l*.5,0,0};s.radius=radius;
    return s;
}
// The other hand's palm as finger_ik's ThumbBody has it (3 cm under the skin, the knuckles' span, the thumb's root to the knuckles), in the world.
inline HeldShape palm_box_shape(const HandGeometry& hand,const WorldTrackedPose& palm) {
    const ThumbBody body(hand,FingerAngles{});
    const auto w=[&](Vec3 v) {return palm.basis[0]*v.x+palm.basis[1]*v.y+palm.basis[2]*v.z;};
    const Vec3 x{1,0,0};Vec3 n=cross(x,body.along);if(dot(n,hand.palm_in)<0) n=n*-1;   // orthonormal with ThumbBody's across and along
    const Vec3 c=(body.lo+body.hi)*.5,h=(body.hi-body.lo)*.5;
    HeldShape s{};s.frame.position=palm.position+w(body.skin+x*c.x+body.along*c.y+n*c.z);
    s.frame.basis={unit(w(x)),unit(w(body.along)),unit(w(n))};s.half=h;s.radius=0;
    return s;
}
// Adds the other hand's parts nearest `here` (this hand's palm) to shapes[count..room): its palm box, its fingers' phalanges as drawn
// (`turns`: finger_ik turns per joint; null for a hand whose fingers are the game's, a weapon fist: its palm alone) and its held weapon
// (null: none). Only parts within other_hand_reach, nearest first. Returns the new count; `kinds` gets "hand" for each one added.
// v1645 (user: "fingers following the gun's shape instead of some predefined boxes"): weapon_boxes, the drawn weapon as its mesh's fitted
// boxes (world), replace the weapon capsule when given.
inline constexpr unsigned other_weapon_boxes_max=24;
inline unsigned add_other_hand_shapes(const HandGeometry& other,const WorldTrackedPose& other_palm,const FingerAngles* turns,const HwcCapsule* weapon,
                                      Vec3 here,HeldShape* shapes,const char** kinds,unsigned count,unsigned room,const HeldShape* weapon_boxes=nullptr,unsigned weapon_box_n=0) {
    if(count>=room) return count;
    constexpr unsigned most=1+15+other_weapon_boxes_max;
    std::array<HeldShape,most> parts{};std::array<double,most> gap{};unsigned n=0;
    const auto w=[&](Vec3 p) {return other_palm.position+other_palm.basis[0]*p.x+other_palm.basis[1]*p.y+other_palm.basis[2]*p.z;};
    const auto seg_gap=[&](Vec3 a,Vec3 b,double r) {const Vec3 ab=b-a;const double t=std::clamp(dot(here-a,ab)/std::max(dot(ab,ab),1e-12),0.,1.);return length(here-(a+ab*t))-r;};
    {const auto box=palm_box_shape(other,other_palm);parts[n]=box;gap[n++]=length(here-box.frame.position)-length(box.half);}
    if(turns) for(unsigned f=0;f<5;++f) {
        const auto p=finger_points(other.finger[f],{(*turns)[f][0],(*turns)[f][1],(*turns)[f][2]});
        for(unsigned k=0;k<3;++k) {const Vec3 a=w(p[k]),b=w(p[k+1]);parts[n]=capsule_shape(a,b,other.thickness[f]);gap[n++]=seg_gap(a,b,other.thickness[f]);}
    }
    if(weapon_boxes && weapon_box_n) for(unsigned i=0;i<weapon_box_n && i<other_weapon_boxes_max;++i) {
        const auto& b=weapon_boxes[i];const Vec3 d=here-b.frame.position;
        const Vec3 o{std::max(0.,std::abs(dot(d,b.frame.basis[0]))-b.half.x),std::max(0.,std::abs(dot(d,b.frame.basis[1]))-b.half.y),std::max(0.,std::abs(dot(d,b.frame.basis[2]))-b.half.z)};
        parts[n]=b;gap[n++]=length(o);}
    else if(weapon && weapon->radius>0) {parts[n]=capsule_shape(weapon->a,weapon->b,weapon->radius);gap[n++]=seg_gap(weapon->a,weapon->b,weapon->radius);}
    std::array<unsigned,most> order{};for(unsigned i=0;i<n;++i) order[i]=i;
    std::sort(order.begin(),order.begin()+n,[&](unsigned a,unsigned b) {return gap[a]<gap[b];});
    for(unsigned i=0;i<n && count<room;++i) {
        const unsigned k=order[i];
        if(!(gap[k]<=other_hand_reach) || !finite(parts[k].frame.position)) break;
        shapes[count]=parts[k];kinds[count++]="hand";
    }
    return count;
}
// 2026-12-05 (v1603): the hand as capsules for HandWeaponContact::update_solid: two palm capsules along the ThumbBody box (v1603; v1603 had edge lines), then (turns given) the 15 phalanges as drawn, r = thickness - 5 mm (finger_contact's curl takes the first contact; only the residual
// pushes). World space through the palm frame. Returns the count (2, or 17); `out` holds HwcSide::solid_max.
inline unsigned solid_hand_capsules(const HandGeometry& hand,const WorldTrackedPose& palm,const FingerAngles* turns,HwcCapsule* out) {
    const auto box=palm_box_shape(hand,palm);
    const Vec3 c=box.frame.position,x=box.frame.basis[0]*box.half.x,y=box.frame.basis[1]*box.half.y;
    // 2026-12-05 (v1603): two capsules ALONG the palm (y) at x = +-half/2, r = half/2 (>= 1.5 cm): the whole palm is solid, no hole between thumb root and knuckles
    const double pr=std::max(.015,box.half.x*.5);const Vec3 xo=box.frame.basis[0]*(box.half.x*.5);
    unsigned n=0;out[n++]={c-y-xo,c+y-xo,pr};out[n++]={c-y+xo,c+y+xo,pr};
    if(!turns) return n;
    const auto w=[&](Vec3 p) {return palm.position+palm.basis[0]*p.x+palm.basis[1]*p.y+palm.basis[2]*p.z;};
    for(unsigned f=0;f<5;++f) {
        const auto p=finger_points(hand.finger[f],{(*turns)[f][0],(*turns)[f][1],(*turns)[f][2]});
        for(unsigned k=0;k<3;++k) out[n++]={w(p[k]),w(p[k+1]),std::max(.003,hand.thickness[f]-.005)};
    }
    return n;
}
}
