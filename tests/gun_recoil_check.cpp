// Host check of src/gun_recoil.hpp (2026-11-28): the kick's envelope (rest, peak at the rise, under 1% by the end of the return), the stacked
// cap, and the kicked grip (muzzle up about the grip, pushed back, still a rigid frame; no kick, the grip itself).
#include "src/gun_recoil.hpp"
#include <cstdio>
using namespace d2vr;
static int failures=0;
#define EXPECT(c) do{if(!(c)){std::printf("FAIL %s:%d %s\n",__FILE__,__LINE__,#c);++failures;}}while(0)
static bool near(double a,double b,double t=1e-9) {return std::abs(a-b)<=t;}
int main() {
    using namespace gun_recoil;
    Recoil r;
    EXPECT(r.value(5)==0);
    r.fire(10,pistol);
    EXPECT(near(r.value(10),0) && near(r.value(10+pistol.rise_s/2),.5) && near(r.value(10+pistol.rise_s),1,1e-6));
    EXPECT(r.value(10+pistol.rise_s+pistol.return_s)<.01);            // back at rest by the end of the return
    EXPECT(r.value(10+pistol.rise_s+.05)<1 && r.value(10+pistol.rise_s+.05)>.5);
    // shots in a row build up, capped at 1.5
    Recoil s;for(int i=0;i<6;++i) s.fire(20+i*.02,crossbow);
    EXPECT(s.value(20+5*.02+crossbow.rise_s)<=cap+1e-9 && s.value(20+5*.02+crossbow.rise_s)>1.2);
    // the kicked grip: a level gun pointing +x, left +y, up +z
    const WorldTrackedPose grip{{1,2,1.3},{Vec3{1,0,0},Vec3{0,1,0},Vec3{0,0,1}}};
    const double peak=10+pistol.rise_s;
    const auto k=r.apply(grip,peak);
    const double a=pistol.pitch_deg*3.14159265358979323846/180;
    EXPECT(near(k.basis[0].z,std::sin(a),1e-6) && k.basis[0].x>0);                 // the muzzle rises
    EXPECT(near(dot(k.basis[0],k.basis[2]),0,1e-9) && near(length(k.basis[0]),1,1e-9) && near(dot(cross(k.basis[0],k.basis[1]),k.basis[2]),1,1e-9));
    EXPECT(near(k.position.x,1-pistol.back_m,1e-6) && near(k.position.z,1.3+pistol.up_m,1e-6) && near(k.position.y,2));   // pushed back and up
    const auto rest=r.apply(grip,30);
    EXPECT(rest.position.x==grip.position.x && rest.basis[0].z==0);                  // at rest: the grip itself
    if(failures) return 1;
    std::printf("gun_recoil_check: ok\n");return 0;
}
