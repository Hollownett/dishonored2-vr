#pragma once
// v1648 (H1): the last word on the fingers against the other hand's held weapon. The finger chain (finger_contact -> pose filter -> put_out) rate
// limits how fast a finger turns, so a hand swept into a weapon fingers first drove tips 7-30 mm into the surface for a few frames (tests/
// weapon_hand_block_lab.cpp). After put_out, any phalanx deeper than `slack` in the weapon's measured solid (weapon_solid.hpp, the field the palm and
// forearm already slide on) is curled in (proximal joint first, 0.06 rad a step) until it clears; a finger that cannot clear stays curled as far as
// it goes (the palm field then holds the hand off). Pure: no engine access.
#include "finger_ik.hpp"
#include "weapon_solid.hpp"
#include <algorithm>
namespace d2vr::rig {
struct FingerGuardStats {unsigned fingers_curled{};double deepest_mm{};};
inline FingerGuardStats finger_clear_of_solid(const HandGeometry& hand,const WorldTrackedPose& palm,FingerAngles& turns,const WeaponSolid& solid,double slack=.001,unsigned first_finger=0) {
    FingerGuardStats st{};
    if(!solid.valid()) return st;
    const auto w=[&](Vec3 p) {return palm.position+palm.basis[0]*p.x+palm.basis[1]*p.y+palm.basis[2]*p.z;};
    // a hand solid (v1649) is judged at the full finger thickness
    const auto depth_of=[&](unsigned f,const std::array<double,3>& t) {
        const auto p=finger_points(hand.finger[f],t);const double r=std::max(.003,hand.thickness[f]-((solid.ncap && !solid.st && !solid.grid)?.002:.005));double worst=-1;
        for(unsigned k=0;k<3;++k) for(int i=0;i<=8;++i) {const Vec3 q=w(p[k]+(p[k+1]-p[k])*(i/8.));worst=std::max(worst,r-solid.field(q));}
        return worst;
    };
    for(unsigned f=first_finger;f<5;++f) {
        std::array<double,3> t{turns[f][0],turns[f][1],turns[f][2]};
        double d=depth_of(f,t);st.deepest_mm=std::max(st.deepest_mm,d*1000);
        if(d<=slack) continue;
        bool moved=false;
        for(unsigned s=0;s<3 && d>slack;++s) for(int k=0;k<30 && d>slack;++k) {t[s]+=.06;d=depth_of(f,t);moved=true;if(t[s]>2.0) break;}
        if(moved) {for(unsigned s=0;s<3;++s) turns[f][s]=static_cast<float>(t[s]);++st.fingers_curled;}
    }
    return st;
}
}  // namespace d2vr::rig
