// Table-sweep lab (user, headset v1639: "I can't push forks and plates from a table with my bare hand"): the hand's (and forearm's)
// contact against real-ish thin props on a table, the service's per-prop bookkeeping (PropDrag, sticky contact, write dt) and an engine
// model: the hand is sampled at 90 Hz, the service writes at the 60 Hz physics tick, the engine takes table friction off before it moves the
// prop. The drawn hand rides the table 5 mm up (the hand clamp's skin), the tracked one presses 1 cm into it. Props are translated, never turned.
// Prints prop travel per scenario for the soft model (HandContactConfig::kinematic false, build/soft-hand-contact) and the kinematic one.
// LAB_BEFORE: compiled against the pre-change header (build/h2-before), both columns are the old model and the forearm does nothing.
#include "hand_contact.hpp"
#include "../src/native_rigid_body.hpp"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
using namespace d2vr;
#define CHECK(x) do{if(!(x)){std::printf("FAIL %d: %s\n",__LINE__,#x);std::exit(1);}}while(0)

namespace {
constexpr double kG=9.81,kRender=1./90,kPhysics=1./60,kEdge=.35,kTableTop=0,kClampSkin=.005;
rig::HandGeometry synthetic_geometry() {   // tests/hand_contact_check.cpp's hand: fingers along +Y, palm normal -Z
    rig::HandGeometry g{};g.palm_in={0,0,-1};
    for(unsigned f=0;f<5;++f) {
        g.finger[f].pivot={.04-.02*f,f?.08:.03,0};
        g.finger[f].bone={Vec3{0,.03,0},Vec3{0,.02,0},Vec3{0,.02,0}};
        g.finger[f].axis={-1,0,0};
        g.finger[f].hinge={Vec3{-1,0,0},Vec3{-1,0,0},Vec3{-1,0,0}};
    }
    return g;
}
WorldTrackedPose hand_pose(Vec3 position,Vec3 fingers,Vec3 facing) {const Vec3 f=unit(fingers),n=unit(facing);return {position,{{cross(n,f),f,n*-1.}}};}
std::vector<Vec3> box_vertices(Vec3 h) {std::vector<Vec3> v;for(int i=-1;i<=1;i+=2) for(int j=-1;j<=1;j+=2) for(int k=-1;k<=1;k+=2) v.push_back({h.x*i,h.y*j,h.z*k});return v;}
std::vector<Vec3> disc_vertices(double r,double hz) {std::vector<Vec3> v;for(int a=0;a<16;++a) {const double t=a*3.14159265358979323846/8;v.push_back({r*std::cos(t),r*std::sin(t),-hz});v.push_back({r*std::cos(t),r*std::sin(t),hz});}return v;}

struct Prop {std::string name;std::vector<Vec3> vertices;double radius{},mass{};};
enum class Body {palm_down,edge,forearm};
struct Run {double moved{},peak{},peak_over_hand{};bool off{};unsigned writes{};};
struct Options {double lag_x{};double wall=1e9;bool still{};double still_overlap{};double mu=.4;double press=.01,above=kClampSkin;};   // press: the tracked hand under the drawn one; above: the drawn hand's lowest sphere over the table

std::vector<ContactSphere> forearm_spheres(Vec3 wrist,Vec3 elbow) {   // native_hand_contact.hpp forearm_proxies' layout
    std::vector<ContactSphere> out;
    for(int i=0;i<5;++i) {const double t=.15+.2*i;out.push_back({wrist+(elbow-wrist)*t,.028+(.04-.028)*t});}
    return out;
}

// One sweep: the body moves +X at `speed` from just short of the prop for 0.6 m; the prop starts at x = 0.10 on a table that ends at kEdge.
Run sweep(const Prop& prop,Body body,double speed,const HandContactConfig& cfg,bool forearm_on,const Options& o={}) {
    const auto shape_ptr=build_prop_shape(prop.vertices,prop.radius,true);CHECK(shape_ptr && shape_ptr->whole.solid);
    const PropShape& hull=*shape_ptr;
    Vec3 lo{1e9,1e9,1e9},hi{-1e9,-1e9,-1e9};for(const auto& v:prop.vertices) {lo={std::min(lo.x,v.x),std::min(lo.y,v.y),std::min(lo.z,v.z)};hi={std::max(hi.x,v.x),std::max(hi.y,v.y),std::max(hi.z,v.z)};}
    lo=lo-Vec3{prop.radius,prop.radius,prop.radius};hi=hi+Vec3{prop.radius,prop.radius,prop.radius};
    Vec3 p{.10,0,kTableTop-lo.z},v{};const double start=p.x;
    const auto geometry=synthetic_geometry();
    const auto proxies_at=[&](Vec3 at)->std::vector<ContactSphere> {
        if(body==Body::forearm) return forearm_spheres(at,at+Vec3{0,-.26,0});
        const auto pose=body==Body::palm_down?hand_pose(at,{0,1,0},{0,0,-1}):hand_pose(at,{0,1,0},{1,0,0});
        const auto a=hand_proxies(geometry,pose,std::array<float,5>{0,0,0,0,0});return {a.begin(),a.end()};
    };
    // The drawn hand: its lowest sphere kClampSkin over the table; its leading sphere 5 cm short of the prop (a still hand: overlapping it by still_overlap).
    Vec3 origin{};{
        const auto s=proxies_at({});double low=1e9,front=-1e9;for(const auto& q:s) {low=std::min(low,q.centre.z-q.radius);front=std::max(front,q.centre.x+q.radius);}
        origin={p.x+lo.x-(o.still?-o.still_overlap:.05)-front,0,kTableTop+o.above-low};
        if(body!=Body::forearm) origin.y=-.05;   // the fingers (+Y) across the fork's middle
        else origin.y=.13;
        if(o.still) {   // a still hand: moved in until its tracked spheres (1 cm lower) are still_overlap into the hull
            const PropShape& h=hull;const HullQuery q{&h,{p,{{{1,0,0},{0,1,0},{0,0,1}}}}};
            for(origin.x=p.x+lo.x-.1;origin.x<p.x;origin.x+=.0005) {
                double m=1e9;for(const auto& sp:proxies_at(origin+Vec3{0,0,-.01})) {Vec3 n{};m=std::min(m,q.distance(sp.centre,n)-sp.radius);}
                if(m<=-o.still_overlap) break;
            }
        }
    }
    const double travel=o.still?0.:.6,move_s=travel/std::max(speed,1e-9),end_s=(o.still?2.:move_s+.6);
    const auto drawn_at=[&](double t) {return origin+Vec3{speed*std::clamp(t-.1,0.,move_s),0,0}*(o.still?0.:1.);};
    HandMotion motion;PropDrag drag;double engaged_until=-1,engaged_at=0;
    Run r{};std::vector<ContactSphere> published;Vec3 published_velocity{};
    double next_render=0,next_physics=0;
    while(next_physics<=end_s) {
        if(next_render<=next_physics) {   // a render frame: sample the tracked hand, publish the drawn proxies
            const Vec3 drawn=drawn_at(next_render),tracked=drawn+Vec3{o.lag_x,0,-o.press};
            motion.sample(tracked,next_render);published=proxies_at(drawn);published_velocity=motion.velocity();
            next_render+=kRender;continue;
        }
        const double now=next_physics;
        // the service (native_hand_contact.hpp): observe, the contact, the write
        drag.observe(v,now);
        NativeRigidBody nb{};nb.pose={p,{{{1,0,0},{0,1,0},{0,0,1}}}};nb.bounds=NativeGrabBounds{p+lo,p+hi};nb.hull=&hull;
        const auto fitted=prop_shape(nb);const HullQuery query{&hull,nb.pose};
        ContactInput in;in.hull=&query;in.engaged=engaged_until>now;in.lag={o.lag_x,0,-o.press};
        in.friction=drag.compensation();in.trim=drag.trim();in.age=in.engaged?now-engaged_at:0.;in.blocked=drag.blocked(now);in.stalled=drag.stalled(now);
        const double since=drag.since_write(now);in.dt=since>0?std::clamp(since,1./240,1./30):1./90;
        bool pushed=false;
        const auto solve=[&](const ContactInput& input,Vec3 velocity) {
            const auto res=hand_contact(published,fitted,velocity,v,prop.mass,cfg,input);
            if(std::getenv("LABDBG")) {double m=1e9;for(const auto& q:published) {Vec3 n{};m=std::min(m,query.distance(q.centre,n)-q.radius);}std::printf("t %.3f hv %.2f min %.4f touch %d drive %d push %d v %.2f | fit %.3f %.3f %.3f r %.3f at %.3f %.3f %.3f p %.3f %.3f %.3f\n",now,length(velocity),m,res.touching,res.driving,res.push,length(res.velocity),fitted.half.x,fitted.half.y,fitted.half.z,fitted.radius,fitted.frame.position.x,fitted.frame.position.y,fitted.frame.position.z,p.x,p.y,p.z);}
            if(res.driving) {if(engaged_until<=now) engaged_at=now;engaged_until=now+.15;}
            drag.steer(res,now);
            if(res.push) {v=res.velocity;pushed=true;}
        };
        if(body!=Body::forearm) solve(in,published_velocity);
        else if(forearm_on) {ContactInput arm=in;arm.lag={};arm.lag_known=true;solve(arm,published_velocity);}
        if(pushed) {drag.wrote(v,now);++r.writes;}
        // the engine step: friction first (on the table), gravity, the move
        const bool supported=p.x<kEdge && p.z+lo.z<=kTableTop+1e-6;
        if(supported) {
            const double flat=std::hypot(v.x,v.y),loss=o.mu*kG*kPhysics;
            if(flat>0) {const double k=std::max(0.,flat-loss)/flat;v.x*=k;v.y*=k;}
            v.z=std::max(v.z,0.);
        } else v.z-=kG*kPhysics;
        p=p+v*kPhysics;
        if(p.x<kEdge && p.z+lo.z<kTableTop) {p.z=kTableTop-lo.z;v.z=std::max(v.z,0.);}
        if(p.x+hi.x>o.wall) {p.x=o.wall-hi.x;v.x=std::min(v.x,0.);}
        r.peak=std::max(r.peak,std::hypot(v.x,v.y));
        if(speed>0) r.peak_over_hand=std::max(r.peak_over_hand,std::hypot(v.x,v.y)-speed);
        if(p.z+hi.z<kTableTop-.05) {r.off=true;break;}
        next_physics+=kPhysics;
    }
    r.moved=p.x-start;
    return r;
}

// A 10 kg limb of a 70 kg body lying on the floor (mu .5), pushed by the palm (facing the motion) at `speed` for 0.5 s. The limb swings free
// for `slack` m of its joint (0: rigid, the whole 70 kg answers every write), then drags the 60 kg rest (one momentum, a tight joint).
// Returns the limb's travel (m) and the rest's.
std::pair<double,double> ragdoll(double speed,const HandContactConfig& cfg,double slack) {
    const Prop limb{"limb",box_vertices({.06,.2,.06}),.01,10};
    const auto shape_ptr=build_prop_shape(limb.vertices,limb.radius,true);const PropShape& hull=*shape_ptr;
    const Vec3 lo{-.07,-.21,-.07},hi{.07,.21,.07};const double total=70;
    Vec3 p{.1,0,.07},v{};const double start=p.x;double rest_x=p.x,rest_v=0;
    const auto geometry=synthetic_geometry();
    HandMotion motion;PropDrag drag;double engaged_until=-1,engaged_at=0;
    std::array<ContactSphere,hand_proxy_count> published{};Vec3 published_velocity{};
    const Vec3 origin{p.x+lo.x-.06,-.05,.07};
    double next_render=0,next_physics=0;
    while(next_physics<=.7) {
        if(next_render<=next_physics) {
            const Vec3 at=origin+Vec3{speed*std::clamp(next_render-.1,0.,.5),0,0};
            motion.sample(at,next_render);published=hand_proxies(geometry,hand_pose(at,{0,1,0},{1,0,0}),std::array<float,5>{0,0,0,0,0});published_velocity=motion.velocity();
            next_render+=kRender;continue;
        }
        const double now=next_physics;drag.observe(v,now);
        NativeRigidBody nb{};nb.pose={p,{{{1,0,0},{0,1,0},{0,0,1}}}};nb.bounds=NativeGrabBounds{p+lo,p+hi};nb.hull=&hull;
        const auto fitted=prop_shape(nb);const HullQuery query{&hull,nb.pose};
        ContactInput in;in.hull=&query;in.engaged=engaged_until>now;in.lag_known=true;in.friction=drag.compensation();in.trim=drag.trim();
        in.age=in.engaged?now-engaged_at:0.;in.blocked=drag.blocked(now);in.stalled=drag.stalled(now);
        const double since=drag.since_write(now);in.dt=since>0?std::clamp(since,1./240,1./30):1./90;
        auto c=cfg;c.heavy_kg=40;   // NativeHandContact::heavy_kg_ragdoll
        const auto res=hand_contact(published,fitted,published_velocity,v,limb.mass,c,in);
        if(std::getenv("LABDBG")) {double m=1e9;for(const auto& q:published) {Vec3 n{};m=std::min(m,query.distance(q.centre,n)-q.radius);}std::printf("rag t %.3f hv %.2f min %.4f touch %d drive %d push %d v %.2f cap %d\n",now,length(published_velocity),m,res.touching,res.driving,res.push,length(res.velocity),res.capped);}
        if(res.driving) {if(engaged_until<=now) engaged_at=now;engaged_until=now+.15;}
        drag.steer(res,now);
        if(res.push) {v=res.velocity;drag.wrote(v,now);}
        const double loss=.5*kG*kPhysics,rest=total-limb.mass;
        const auto rub=[&](double& x) {x=x>0?std::max(0.,x-loss):std::min(0.,x+loss);};
        if(p.x-rest_x>=slack-1e-9 && v.x>rest_v) {const double shared=(v.x*limb.mass+rest_v*rest)/total;v.x=rest_v=shared;}   // the joint is taut: one momentum
        rub(v.x);rub(rest_v);v.y=v.z=0;
        p.x+=v.x*kPhysics;rest_x+=rest_v*kPhysics;
        if(p.x-rest_x>slack) p.x=rest_x+slack;
        next_physics+=kPhysics;
    }
    return {p.x-start,rest_x-.1};
}
}  // namespace

int main() {
    HandContactConfig soft{},kin{};
#ifndef LAB_BEFORE
    soft.kinematic=false;kin.kinematic=true;
    const bool forearm_on=true;
#else
    const bool forearm_on=false;
#endif
    const std::vector<Prop> props{
        {"fork 2mm",box_vertices({.01,.09,.001}),.001,.1},                 // the brief's fork: 2 cm x 18 cm, 2 mm thick
        {"cutlery 6mm",box_vertices({.004,.108,.002}),.001,.1},            // the live knife hull (prop-hulls.jsonl: 0.6 x 1.0 x 21.8 cm, r 1 mm)
        {"plate",disc_vertices(.118,.0055),.002,.4}};                    // 24 cm across, 1.5 cm thick
    std::printf("%-12s %-9s %5s | %-26s | %-26s\n","prop","body","m/s","soft: moved cm / off / pk","kinematic: moved cm / off / pk");
    double kin_fork_1=0,kin_plate_1=0,kin_plate_05=0;bool kin_off_fork_2=false;
    for(const auto& prop:props) for(const Body b:{Body::palm_down,Body::edge,Body::forearm}) for(const double s:{.5,1.,2.}) {
        const auto a=sweep(prop,b,s,soft,false),k=sweep(prop,b,s,kin,forearm_on);
        std::printf("%-12s %-9s %5.1f | %7.1f %5s %6.2f (%3u w) | %7.1f %5s %6.2f (%3u w)\n",prop.name.c_str(),b==Body::palm_down?"palm-down":b==Body::edge?"edge":"forearm",s,
            a.moved*100,a.off?"OFF":"-",a.peak,a.writes,k.moved*100,k.off?"OFF":"-",k.peak,k.writes);
        CHECK(k.peak_over_hand<.45);   // never thrown much faster than the hand (hand + the spring's .3 + the friction give-back)
        if(prop.name=="fork 2mm" && b==Body::edge && s==1.) kin_fork_1=k.moved;
        if(prop.name=="fork 2mm" && b==Body::edge && s==2.) kin_off_fork_2=k.off;
        if(prop.name=="plate" && b==Body::palm_down && s==1.) kin_plate_1=k.moved;
        if(prop.name=="plate" && b==Body::edge && s==.5) kin_plate_05=k.moved;
    }
    {   // a hovering hand (not clamped: tracked = drawn, its lowest sphere 2 mm over the table)
        Options hover;hover.press=0;hover.above=.002;
        for(const auto& prop:props) for(const Body b:{Body::palm_down,Body::edge}) for(const double s:{.5,1.}) {
            const auto a=sweep(prop,b,s,soft,false,hover),k=sweep(prop,b,s,kin,forearm_on,hover);
            std::printf("hover %-12s %-9s %4.1f m/s | soft %6.1f cm %3s (%3u w) | kinematic %6.1f cm %3s (%3u w)\n",prop.name.c_str(),b==Body::palm_down?"palm-down":"edge",s,
                a.moved*100,a.off?"OFF":"-",a.writes,k.moved*100,k.off?"OFF":"-",k.writes);
            CHECK(k.peak_over_hand<.45);
        }
    }
    {   // the drawn hand held 2 cm off its tracked one horizontally by a wall's clamp (ContactInput::lag untrusted)
        Options o;o.lag_x=-.02;
        const auto a=sweep(props[2],Body::edge,1.,soft,false,o),k=sweep(props[2],Body::edge,1.,kin,forearm_on,o);
        std::printf("plate edge 1 m/s, 2 cm foreign lag: soft %.1f cm, kinematic %.1f cm\n",a.moved*100,k.moved*100);
#ifndef LAB_BEFORE
        CHECK(k.moved>.2);
#endif
    }
    {   // stability: a still hand overlapping a plate's rim 5 mm for 2 s; a box pushed into a wall
        Options still;still.still=true;still.still_overlap=.005;
        const auto a=sweep(props[2],Body::edge,0.,soft,false,still),k=sweep(props[2],Body::edge,0.,kin,false,still);
        const Prop box{"box",box_vertices({.05,.05,.05}),.01,1};
        const auto kb=sweep(box,Body::edge,0.,kin,false,still);
        std::printf("still hand 5 mm into a 1 kg box's side, 2 s: kinematic %.1f cm (%u writes, peak %.2f)\n",kb.moved*100,kb.writes,kb.peak);
        CHECK(kb.moved<.03 && kb.peak<.35);
        std::printf("still hand 5 mm into the plate, 2 s: soft %.1f cm (%u writes, peak %.2f), kinematic %.1f cm (%u writes, peak %.2f)\n",a.moved*100,a.writes,a.peak,k.moved*100,k.writes,k.peak);
        CHECK(k.moved<.03 && k.peak<.35);
        Options wall;wall.wall=.25;
        const auto w=sweep(box,Body::edge,1.,kin,false,wall);
        std::printf("1 kg box pushed into a wall at 1 m/s: %u writes, peak %.2f m/s, moved %.1f cm\n",w.writes,w.peak,w.moved*100);
        CHECK(w.peak<1.45);
    }
    {   // a 10 kg limb of a 70 kg body
        for(const double slack:{0.,.15}) for(const double s:{.5,1.}) {
            const auto a=ragdoll(s,soft,slack),k=ragdoll(s,kin,slack);
            std::printf("ragdoll (joint slack %2.0f cm) palm push %.1f m/s, 0.5 s: soft limb %5.1f cm body %5.1f cm | kinematic limb %5.1f cm body %5.1f cm\n",slack*100,s,a.first*100,a.second*100,k.first*100,k.second*100);
        }
    }
#ifndef LAB_BEFORE
    CHECK(kin_fork_1>.15);      // a fork is swept along with an edge-on hand at 1 m/s...
    CHECK(kin_off_fork_2);      // ...and off the table at 2 m/s
    CHECK(kin_plate_1>.15);     // a plate under a palm-down hand sliding sideways is carried
    CHECK(kin_plate_05>.15);    // a slow edge-on push moves a plate with the hand
#else
    (void)kin_fork_1;(void)kin_off_fork_2;(void)kin_plate_1;(void)kin_plate_05;
#endif
    std::printf("hand_push_props_check ok\n");
    return 0;
}
