// src/hull_contact.hpp: a sphere against a prop's REAL hull (exact over faces, edges and corners; a posed body), and the contact solve touching a
// bottle's hull where it really is instead of at the cylinder fitted to its render bounds (hand_contact.hpp prop_shape).
#include "../src/hand_contact.hpp"
#include "../src/native_rigid_body.hpp"
#include <cmath>
#include <cstdio>
#include <cstdlib>
using namespace d2vr;
#define CHECK(x) do{if(!(x)){std::printf("FAIL %d: %s\n",__LINE__,#x);std::exit(1);}}while(0)
static bool near(double a,double b,double t=1e-6) {return std::abs(a-b)<=t;}
static WorldTrackedPose pose_at(Vec3 p) {return WorldTrackedPose{p,{{{1,0,0},{0,1,0},{0,0,1}}}};}
static HandProxies one_sphere(Vec3 c,double r) {HandProxies p{};for(auto& s:p) s={{1e6,1e6,1e6},0};p[0]={c,r};return p;}

int main() {
    { // a 10 x 10 x 20 cm box: face, edge, corner and inside distances are exact, the normals the surface's
        std::vector<Vec3> v;for(int i=-1;i<=1;i+=2) for(int j=-1;j<=1;j+=2) for(int k=-1;k<=1;k+=2) v.push_back({.05*i,.05*j,.1*k});
        const auto shape=build_prop_shape(v,0,true);CHECK(shape && shape->whole.solid);
        const HullQuery q{&*shape,pose_at({0,0,0})};Vec3 n{};
        CHECK(near(q.distance({.15,0,0},n),.10) && near(n.x,1,1e-9));
        CHECK(near(q.distance({.1,.1,0},n),std::sqrt(.005),1e-9) && near(n.x,std::sqrt(.5),1e-9) && near(n.y,std::sqrt(.5),1e-9));  // along an edge: the true distance, not the largest plane's .05
        CHECK(near(q.distance({.1,.1,.2},n),std::sqrt(.05*.05*2+.1*.1),1e-9) && n.x>0 && n.y>0 && n.z>0);                         // off a corner
        CHECK(near(q.distance({0,0,0},n),-.05));                                                                                // inside: the nearest face
        const WorldTrackedPose turned{{1,2,3},{{{0,1,0},{-1,0,0},{0,0,1}}}};                                                     // body x -> world +y
        const HullQuery t{&*shape,turned};CHECK(near(t.distance({1,2.15,3},n),.10) && near(n.y,1,1e-9) && near(n.x,0,1e-9));
    }
    // a tapered bottle: a body ring r=.04 (z -.12 and 0), a neck ring r=.012 (z .12), 8-gon rings
    std::vector<Vec3> bottle;
    for(int a=0;a<8;++a) {const double t=a*3.14159265358979323846/4;
        bottle.push_back({.04*std::cos(t),.04*std::sin(t),-.12});bottle.push_back({.04*std::cos(t),.04*std::sin(t),0});bottle.push_back({.012*std::cos(t),.012*std::sin(t),.12});}
    const auto shape=build_prop_shape(bottle,0,true);CHECK(shape && shape->whole.solid);
    {   // the body's side at its vertex direction (x axis): the surface is at .04, the neck's at its own width
        const HullQuery q{&*shape,pose_at({0,0,0})};Vec3 n{};
        CHECK(std::abs(q.distance({.06,0,-.05},n)-.02)<1e-6 && near(n.x,1,1e-9));
        const double neck=q.distance({.03,0,.10},n);CHECK(neck>.012 && neck<.02 && n.x>.9);  // 3 cm out at z=.10: the real neck is ~1.7 cm wide, not the body's
    }
    {   // the contact solve: a 1 cm sphere (a blade's bead) beside the neck. The fitted shape is the render box's cylinder; the hull is the neck.
        NativeRigidBody body{};body.pose=pose_at({0,0,0});body.bounds=NativeGrabBounds{{-.04,-.04,-.12},{.04,.04,.12}};body.hull=&*shape;
        const auto fitted=prop_shape(body);
        const HullQuery query{&*shape,body.pose};
        const Vec3 at{.03,0,.10};const auto proxies=one_sphere(at,.01);
        ContactInput plain;const auto old=hand_contact(proxies,fitted,{0,0,0},{0,0,0},.4,{},plain);
        ContactInput real;real.hull=&query;const auto now=hand_contact(proxies,fitted,{0,0,0},{0,0,0},.4,{},real);
        CHECK(old.touching);   // the render-bounds shape reports a touch 3 cm out beside a 1.7 cm neck...
        CHECK(!now.touching);  // ...the real hull does not
        const Vec3 at2{.019,0,.10};const auto proxies2=one_sphere(at2,.01);
        const auto hit=hand_contact(proxies2,fitted,{0,0,0},{0,0,0},.4,{},real);
        CHECK(hit.touching && hit.outward.x>0 && length(hit.outward)<.01);   // touching at the real surface, the way out is the surface normal by the overlap
        Vec3 n{};std::printf("neck gap at2 %.4f\n",query.distance(at2,n));
    }
    std::printf("hull_contact_check: ok\n");
    return 0;
}
