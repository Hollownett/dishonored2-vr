// v1528 (Fable 5.2 design, src/mine_sensor_override.hpp): the landing in a body's own frame and back (what the engine's 0x450c80 does), the
// rigid check, and the acquisition detour: our 0x1c sensor bytes and "valid" only for the armed component, handle and time; the game's own
// answer otherwise.
#define D2VR_TESTING
#include "../src/mine_sensor_override.hpp"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
using namespace d2vr;
namespace {
bool near(double a,double b,double t=1e-5) {return std::abs(a-b)<=t;}
mine_sensor::BodyFrame frame(double yaw,double pitch,Vec3 t) {   // rotation columns of Rz(yaw)*Rx(pitch), then the translation
    const double cy=std::cos(yaw),sy=std::sin(yaw),cp=std::cos(pitch),sp=std::sin(pitch);
    const double R[3][3]{{cy,-sy*cp,sy*sp},{sy,cy*cp,-cy*sp},{0,sp,cp}};   // R[row][col]
    mine_sensor::BodyFrame b{};
    for(unsigned c=0;c<3;++c) {for(unsigned r=0;r<3;++r) b.m[c*4+r]=static_cast<float>(R[r][c]);b.m[c*4+3]=0;}
    b.m[12]=static_cast<float>(t.x);b.m[13]=static_cast<float>(t.y);b.m[14]=static_cast<float>(t.z);b.m[15]=1;
    return b;
}
unsigned char game_sensor[0x30];
bool game_answer=false;
bool fake_original(void*,unsigned char* s,float* dist) {std::memset(s,0xab,0x1c);if(dist) *dist=99.f;return game_answer;}
}
int main() {
    // 1. world -> body local -> world is the point again, and a normal turns back to itself
    const auto b=frame(0.7,-0.4,{3.5,-2.25,1.125});
    assert(mine_sensor::rigid(b));
    const Vec3 p{4.1,-1.9,0.6},n{0.2672612,0.5345225,0.8017837};
    const auto lp=mine_sensor::local_point(b,p);const auto back=mine_sensor::world_point(b,lp);
    assert(near(back.x,p.x,1e-4) && near(back.y,p.y,1e-4) && near(back.z,p.z,1e-4));
    const auto ln=mine_sensor::local_dir(b,n);
    const Vec3 nb{b.m[0]*ln[0]+b.m[4]*ln[1]+b.m[8]*ln[2],b.m[1]*ln[0]+b.m[5]*ln[1]+b.m[9]*ln[2],b.m[2]*ln[0]+b.m[6]*ln[1]+b.m[10]*ln[2]};
    assert(near(nb.x,n.x) && near(nb.y,n.y) && near(nb.z,n.z));
    // a body that moved (a walking guard): the same local spot lands where the body carried it
    const auto moved=frame(0.7+0.5,-0.4,{3.5+1.0,-2.25,1.125});
    const auto carried=mine_sensor::world_point(moved,lp);
    assert(!near(carried.x,p.x,1e-2));   // not left behind in the world
    // 2. rigid: a scaled or broken frame is refused
    auto scaled=b;for(unsigned i=0;i<3;++i) scaled.m[i]*=1.2f;assert(!mine_sensor::rigid(scaled));
    auto broken=b;broken.m[5]=std::nanf("");assert(!mine_sensor::rigid(broken));
    // 3. the gate: the armed component, a valid handle, before the deadline
    mine_sensor::Arm a{};a.seq=7;a.comp=0x1000;a.p=lp;a.n=ln;a.handle=0x02000123;a.dist=4.5f;a.until_ms=5000;
    assert(mine_sensor::applies(a,0x1000,4999) && !mine_sensor::applies(a,0x2000,10) && !mine_sensor::applies(a,0x1000,5001));
    auto nohandle=a;nohandle.handle=0x02ffffff;assert(!mine_sensor::applies(nohandle,0x1000,10));
    // 4. the detour: the game's own call first, then ours for the armed component only
    MineSensorOverride::set_original_for_test(&fake_original);
    MineSensorOverride::test_now_ms=100;
    float dist=0;
    MineSensorOverride::arm(a);
    assert(MineSensorOverride::detour(reinterpret_cast<void*>(0x1000),game_sensor,&dist));   // valid although the game said no
    mine_sensor::SensorFields got{};std::memcpy(&got,game_sensor,sizeof got);
    for(unsigned i=0;i<3;++i) {assert(got.p[i]==lp[i]);assert(got.n[i]==ln[i]);}
    assert(got.handle==0x02000123 && dist==4.5f && MineSensorOverride::took(7) && MineSensorOverride::overrides.load()==1);
    assert(game_sensor[0x1c]==0);   // +0x20 onward (the entity handle) left as the game wrote it
    dist=0;assert(!MineSensorOverride::detour(reinterpret_cast<void*>(0x2000),game_sensor,&dist) && dist==99.f && game_sensor[0]==0xab);   // another component
    MineSensorOverride::test_now_ms=6000;assert(!MineSensorOverride::detour(reinterpret_cast<void*>(0x1000),game_sensor,&dist));          // too late
    MineSensorOverride::test_now_ms=100;MineSensorOverride::disarm(7);assert(!MineSensorOverride::detour(reinterpret_cast<void*>(0x1000),game_sensor,&dist));   // disarmed
    game_answer=true;assert(MineSensorOverride::detour(reinterpret_cast<void*>(0x1000),game_sensor,&dist) && game_sensor[0]==0xab);       // the game's own valid spot stays
    MineSensorOverride::enabled=false;MineSensorOverride::arm(a);game_answer=false;
    assert(!MineSensorOverride::detour(reinterpret_cast<void*>(0x1000),game_sensor,&dist));   // the knob off: never ours
    std::printf("mine_sensor_check: round trip, carried spot, rigid, gate and detour ok\n");
    return 0;
}
