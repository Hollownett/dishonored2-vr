#pragma once
// v1648 (H1): the other hand's weapon as slab boxes for the finger solver, cut from the measured cross-sections (weapon_profile_data.hpp stations,
// the same data weapon_solid.hpp uses for the palm and forearm) instead of the fitted boxes: each 1 cm slab of the weapon nearest the fingers is
// one box that covers the section there (centre and half extents, the larger of the slab's two ends, so a finger resting on it never sits inside
// the mesh; a rise of 2 cm per cm leaves at most 1 cm of air on a steep ramp). The fitted boxes (weapon_profile_data *_boxes) stay for weapons
// without stations (DOTO) and for build/legacy-finger-boxes.
#include "finger_ik.hpp"
#include "weapon_profile_data.hpp"
#include <algorithm>
#include <cmath>
#include <vector>
namespace d2vr::rig {
// frame/scale: the weapon's drawn model frame; here: the fingers' palm; reach: slabs farther than this from `here` are skipped. Returns the count (<= room).
inline unsigned station_slab_boxes(const WorldTrackedPose& frame,double scale,const weapon_profile_data::Station* st,std::size_t n,Vec3 here,double reach,HeldShape* out,unsigned room) {
    if(!st || n<2 || room==0 || !(scale>.5 && scale<2.)) return 0;
    struct Cand {double d;unsigned i;};
    Cand cand[64];unsigned nc=0;
    const auto& fb=frame.basis;
    for(std::size_t i=0;i+1<n && nc<64;++i) {
        const auto& a=st[i];const auto& b=st[i+1];
        const double ymin=std::min(a.y-a.hy,b.y-b.hy),ymax=std::max(a.y+a.hy,b.y+b.hy),zmin=std::min(a.z-a.hz,b.z-b.hz),zmax=std::max(a.z+a.hz,b.z+b.hz);
        const Vec3 c=frame.position+fb[0]*(.5*(a.x+b.x)*scale)+fb[1]*(.5*(ymin+ymax)*scale)+fb[2]*(.5*(zmin+zmax)*scale);
        const double d=length(here-c);
        if(d<=reach+.04) cand[nc++]={d,static_cast<unsigned>(i)};
    }
    std::sort(cand,cand+nc,[](const Cand& l,const Cand& r) {return l.d<r.d;});
    unsigned cnt=0;
    for(unsigned k=0;k<nc && cnt<room;++k) {
        const auto& a=st[cand[k].i];const auto& b=st[cand[k].i+1];
        const double ymin=std::min(a.y-a.hy,b.y-b.hy),ymax=std::max(a.y+a.hy,b.y+b.hy),zmin=std::min(a.z-a.hz,b.z-b.hz),zmax=std::max(a.z+a.hz,b.z+b.hz);
        HeldShape h{};
        h.frame.position=frame.position+fb[0]*(.5*(a.x+b.x)*scale)+fb[1]*(.5*(ymin+ymax)*scale)+fb[2]*(.5*(zmin+zmax)*scale);
        h.frame.basis=fb;h.half={.5*std::abs(b.x-a.x)*scale,.5*(ymax-ymin)*scale,.5*(zmax-zmin)*scale};h.radius=0;
        out[cnt++]=h;
    }
    return cnt;
}
// v1649: the composed weapon's tight boxes (weapon_parts.hpp WorldBox: centre, axes[3], half; world frame) nearest `here`, as finger-solver boxes.
// ponytail: nearest `room` by centre distance minus the box's own radius; the finger guard (finger_weapon_guard.hpp, on the weapon grid) is the backstop for what the cap leaves out.
template<class Box> inline unsigned nearest_tight_boxes(const Box* boxes,std::size_t n,Vec3 here,double reach,HeldShape* out,unsigned room) {
    if(!boxes || !n || !room) return 0;
    struct C {double d;unsigned i;};std::vector<C> c;c.reserve(256);
    for(std::size_t i=0;i<n;++i) {const double d=length(boxes[i].centre-here)-length(boxes[i].half);if(d<=reach) c.push_back({d,static_cast<unsigned>(i)});}
    const std::size_t m=std::min<std::size_t>(room,c.size());
    std::partial_sort(c.begin(),c.begin()+m,c.end(),[](const C& a,const C& b) {return a.d<b.d;});
    for(std::size_t k=0;k<m;++k) {const auto& b=boxes[c[k].i];auto& h=out[k];h=HeldShape{};h.frame.position=b.centre;h.frame.basis={b.axes[0],b.axes[1],b.axes[2]};h.half=b.half;h.radius=0;}
    return static_cast<unsigned>(m);
}
}  // namespace d2vr::rig
