// Hand-driven valves (src/crank_hand.hpp): the hand's turning earns run time, a still hand gets the slow 1/3 turn.
#include "../src/crank_hand.hpp"
#include <cassert>
#include <cmath>
#include <cstdio>
using namespace d2vr;
namespace {
constexpr double pi=3.14159265358979323846,dt=1./90.;
// hub at (2,0,1), axis = world +X row (a wheel facing the player at the origin); hand circles in the YZ plane
CrankHand::Input pose(double ang,double roll=0,double r=.2) {
    CrankHand::Input in{};in.hub={2,0,1};in.player={0,0,1};in.axes={{{1,0,0},{0,1,0},{0,0,1}}};
    in.hand={2,r*std::cos(ang),1+r*std::sin(ang)};
    in.basis={{{0,std::cos(roll),std::sin(roll)},{0,-std::sin(roll),std::cos(roll)},{1,0,0}}};   // basis[2] is the axis itself, basis[0] rolls
    return in;
}
struct Result {unsigned runs{},idles{};};
// n frames: the hand pose from f(i), one game frame each
template<class F> Result drive(CrankHand& h,unsigned n,F f) {Result r;for(unsigned i=0;i<n;++i) {h.feed(f(i),dt);(h.run(dt)?r.runs:r.idles)++;}return r;}
}
int main() {
    {   // 1 rev/s, radius 0.2 m: runs continuously
        CrankHand h;auto r=drive(h,180,[](unsigned i){return pose(2*pi*i*dt);});
        std::printf("circle: runs %u idles %u\n",r.runs,r.idles);assert(r.runs>=178 && r.idles<=2);
    }
    {   // still hand: idle for 0.5 s, then 0.25 s run / 0.5 s idle (1/3)
        CrankHand h;auto r0=drive(h,40,[](unsigned){return pose(1.0);});   // 0.44 s
        std::printf("still start: runs %u idles %u\n",r0.runs,r0.idles);assert(r0.runs==0);
        auto r=drive(h,675,[](unsigned){return pose(1.0);});   // 7.5 s
        const double duty=double(r.runs)/(r.runs+r.idles);std::printf("still duty %.3f\n",duty);assert(duty>.30 && duty<.37);
    }
    {   // wrist roll only (hand fixed at the hub: inside the 6 cm core): turns the wheel
        CrankHand h;auto r=drive(h,180,[](unsigned i){return pose(0,2*pi*i*dt,.0);});
        std::printf("roll: runs %u idles %u\n",r.runs,r.idles);assert(r.runs>=178);
    }
    {   // a 90 degree tracking pop in one frame is ignored; the circle after it carries on from the new angle
        CrankHand h;drive(h,30,[](unsigned){return pose(0.5);});   // settle (builds the still timer)
        CrankHand g;g.feed(pose(0.5),dt);g.feed(pose(0.5+pi/2),dt);
        assert(g.pops==1);
        // right after the pop no budget: the first frames still follow the still-hand rules (idle before 0.5 s)
        assert(!g.run(dt));
    }
    {   // budget cap: a long fast spin banks at most 0.3 s; after the hand stops it runs ~0.3 s then idles
        CrankHand h;drive(h,200,[](unsigned i){return pose(4*pi*i*dt);});
        unsigned run=0;for(unsigned i=0;i<27;++i) {h.feed(pose(1.0),dt);if(h.run(dt)) ++run;}   // 0.3 s of stopped hand
        std::printf("coast frames %u (cap 0.3 s = 27)\n",run);assert(run<=28 && run>=24);
        run=0;for(unsigned i=0;i<14;++i) {h.feed(pose(1.0),dt);if(h.run(dt)) ++run;}
        assert(run==0);   // 0.15 s more: budget gone, still timer < 0.5 s
    }
    std::puts("crank_hand_check OK");
    return 0;
}
