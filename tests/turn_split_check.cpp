// v1573 check: sw_turn_split keeps the walking translation and swaps the rotation about the camera pivot.
// Build: cl /nologo /std:c++17 /EHsc /I third_party\openxr\include tests\turn_split_check.cpp
#include <windows.h>
#include <openxr/openxr.h>
#include "../src/spacewarp_math.hpp"
#include <cassert>
#include <cmath>
#include <cstdio>
using namespace d2vr;
static SwRigid yaw_about(double deg,const std::array<double,3>& c) {
    SwRigid r;const double a=deg*3.14159265358979/180;r.r={std::cos(a),0,std::sin(a), 0,1,0, -std::sin(a),0,std::cos(a)};
    for(int i=0;i<3;++i) {r.t[i]=c[i];for(int k=0;k<3;++k) r.t[i]-=r.r[i*3+k]*c[k];}
    return r;
}
static SwRigid move(double x,double z) {SwRigid r;r.t={x,0,z};return r;}
int main() {
    const std::array<double,3> c{12.,1.7,-40.};               // camera away from the world origin
    const SwRigid walk=move(.03,.01)*yaw_about(2.,c);          // game-clock share: 2 deg + 3 cm
    const SwRigid turn=yaw_about(1.5,c);                       // display share: 1.5 deg
    const SwRigid o=sw_turn_split(walk,turn,c);
    const SwRigid want=move(.03,.01)*yaw_about(1.5,c);
    for(int i=0;i<9;++i) assert(std::abs(o.r[i]-want.r[i])<1e-12);
    for(int i=0;i<3;++i) assert(std::abs(o.t[i]-want.t[i])<1e-9);
    const auto p=o.apply(c);assert(std::abs(p[0]-c[0]-.03)<1e-9 && std::abs(p[2]-c[2]-.01)<1e-9);  // the camera only walks
    // v1575: a 3 degree turn 30 m from the origin moves the camera 0, the world origin 1.6 m (the old cut test)
    {const std::array<double,3> away{30.,1.7,5.};const SwRigid t3=yaw_about(3.,away);
     assert(t3.step()>.5 && t3.step_at(away)<1e-9);}
    std::puts("turn_split_check OK");
}
