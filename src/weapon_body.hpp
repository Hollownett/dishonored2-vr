#pragma once
// The drawn weapon's own physical model (user 2026-11-05: "add to guns a real physical model, same as to hands, so guns can collide with
// other physical objects"; then "can do same for sword?"). The hands are solid because NativeHandContact solves loose dynamic props
// (bottles, chairs, corpse limbs) against a set of sphere proxies and writes the prop's velocity (hand_contact.hpp); a hand holding a
// weapon had no such body of its own (dxgi_probe.cpp publishes only an empty open hand), so a pistol's barrel or a sword's blade passed
// through what it was driven into and only the world sweep (weapon_collision.hpp) stopped the hand.
//
// This builds the same kind of proxy set for the weapon: overlapping balls of its half thickness along the barrel or blade, so the union's
// surface is the weapon's box (a thin blade's chain of beads, a thick barrel's sleeve). The numbers are the ones the weapon sweep already
// uses for its segment (dxgi_probe.cpp: up, back, length, radius, from the weapon models and build/gun-shape), so what the weapon collides
// with as a body and what already stops it at a wall are one shape. NativeHandContact::publish_weapon hands the proxies to the same solve
// the hands get.
//
// Pure: no engine read, no thread, no allocation.
#include "hand_contact.hpp"
#include "tracked_pose.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <memory>
#include <vector>

namespace d2vr {

// The drawn weapon's body in the grip's own frame, metres: the barrel (or blade) runs along the grip's forward axis (sword_blade_axis,
// basis[0]); its breech sits `up` along basis[2] and `back` behind the grip, the tip `length` further on; `radius` is the half thickness,
// which is also the sweep's radius. `reversed` (a reverse grip) points it back down the hand, as the blade axis does.
struct WeaponBodyShape {double up{},back{},length{},radius{};};

// The proxies are the hands' type, so the contact model solves them unchanged. The count follows the half thickness: a 3.5 cm barrel gets
// 16 (spaced 0.7 r), a 2 cm blade the whole array (its beads overlap enough that a 1 cm prop has no hole to slip through). The ceiling is
// the hands' own array size: a bead past it would write over this body's fields, so it is asserted, not assumed. The parking value fills
// the rest of the array.
inline constexpr unsigned weapon_body_spheres=static_cast<unsigned>(hand_proxy_count);
static_assert(weapon_body_spheres<=hand_proxy_count,"a weapon body must fit the hands' proxy array");
inline constexpr Vec3 weapon_body_park{1e6,1e6,1e6};

struct WeaponBody {
    HandProxies proxies{};   // for NativeHandContact::publish_weapon
    unsigned count{};        // real spheres (the rest are parked at weapon_body_park, radius 0: inside nothing)
    Vec3 breech{},tip{};     // the barrel/blade segment in the world
    Vec3 sample{};           // the point the body's motion is sampled at: 60% of the way out (a poke is the tip's speed, a shove along the
                             // middle's; one velocity cannot be right for both. A blade's tip in a swing moves far faster than this point,
                             // which is what the sword's own impact poke is for)
    // 2026-12-05 (user: "real weapons collision body, same as physical props contact"): the game mesh's surface points (weapon_surface_data.hpp,
    // model frame) and the frame/scale they are posed by; the contact solve uses them instead of the beads when set. The beads stay the cull.
    const float (*surface)[3]{};unsigned surface_n{};WorldTrackedPose frame{};double scale{1};bool reversed{};
    std::shared_ptr<const void> surface_owner;   // v1648: keeps a COMPOSED surface (weapon_parts.hpp: base + upgrade parts) alive while the physics thread solves it; empty for the static tables
    bool valid() const {return count>0 && finite(breech) && finite(tip) && finite(sample);}
};
inline constexpr double weapon_surface_radius=.004;   // each surface point's ball: 1 cm cells, so a prop's corner meets the surface within ~3 mm
// The surface in the world, as contact spheres (out is reused: no allocation once it has grown).
inline void weapon_surface_spheres(const float (*surface)[3],unsigned n,const WorldTrackedPose& f,double scale,bool reversed,std::vector<ContactSphere>& out) {
    out.clear();if(!surface) return;out.reserve(n);
    const Vec3 fwd=f.basis[0]*(reversed?-scale:scale),side=f.basis[1]*scale,up=f.basis[2]*scale;
    for(unsigned i=0;i<n;++i) out.push_back({f.position+fwd*surface[i][0]+side*surface[i][1]+up*surface[i][2],weapon_surface_radius});
}

// 2026-12-05 (user, headset v1639: "the sword tip and blade go through the objects; it should push the object instead"): the swept contact.
// The service solves at the physics rate and sees the weapon only where it was last published (render rate); a blade tip at 5 m/s moves
// 5-8 cm between two poses, so a 2 cm prop could lie wholly between them and never be touched. The current pose is solved first (a weapon
// pressed into a prop: one solve, its real depth); when it pushes nothing, each surface point is moved from its previous published place to
// its current one in steps of at most weapon_sweep_step and the first step that pushes is the contact, at the velocity those points moved
// with (a tip strike is the tip's own speed, not the smoothed velocity of the blade's middle).
// Cost (user: "mod CPU high"; lab weapon_sweep_lab): a point whose path never comes within weapon_cull_margin of the prop's box (the fitted
// shape grown by its radius: the hull lies inside it), or whose hull plane distance (a lower bound of the hull distance) is past its reach,
// never reaches the contact solve's hull query (whose edge/corner search walks every face of the hull).
inline constexpr double weapon_sweep_step=.01,weapon_sweep_max=.5,weapon_cull_margin=.02,weapon_point_speed_max=12.,weapon_sweep_dt_max=.1;
inline constexpr unsigned weapon_sweep_steps_max=48;
// The deepest this many points (by the cheap bound) are solved: a pressed pistol muzzle has ~90 points within reach of a bottle, and a point
// beyond a hull edge costs a walk over every face (~0.8 us each: 75 us a service in the lab). The deepest dozen carry the contact's normal and depth.
inline constexpr unsigned weapon_contact_points=16;
struct WeaponSweepResult {HandContact contact;Vec3 velocity{};unsigned steps{},step{},candidates{},solved{};};
// The hull's largest plane distance at a world point, its radius taken off: never more than the true distance (-1e9: not a solid hull).
inline double hull_plane_bound(const HullQuery& q,Vec3 world) {
    const auto& w=q.shape->whole;if(!w.solid || w.planes.empty()) return -1e9;
    const Vec3 d=world-q.pose.position;const Vec3 own=w.to_own({dot(d,q.pose.basis[0]),dot(d,q.pose.basis[1]),dot(d,q.pose.basis[2])});
    double m=-1e300;for(const auto& p:w.planes) m=std::max(m,p[0]*own.x+p[1]*own.y+p[2]*own.z-p[3]);
    return m-w.radius;
}
// prev: the same points at the previous published pose, dt the seconds between the two (prev empty or dt outside (0, weapon_sweep_dt_max]: the
// current pose alone, at `velocity`). points/index: scratch, reused (no allocation once grown).
inline WeaponSweepResult weapon_swept_contact(const std::vector<ContactSphere>& prev,const std::vector<ContactSphere>& cur,double dt,
        const rig::HeldShape& shape,Vec3 velocity,Vec3 body_velocity,double mass,const HandContactConfig& cfg,const ContactInput& in,
        std::vector<ContactSphere>& points,std::vector<unsigned>& index) {
    WeaponSweepResult r{};r.contact.velocity=body_velocity;r.velocity=velocity;
    const Vec3 ext=shape.half+Vec3{shape.radius,shape.radius,shape.radius};
    const auto box=[&](Vec3 p) {const Vec3 d=p-shape.frame.position;   // outside the shape's box (0 inside): never more than the true distance
        const double x=std::max(std::abs(dot(d,shape.frame.basis[0]))-ext.x,0.),y=std::max(std::abs(dot(d,shape.frame.basis[1]))-ext.y,0.),
                     z=std::max(std::abs(dot(d,shape.frame.basis[2]))-ext.z,0.);
        return std::sqrt(x*x+y*y+z*z);};
    const double slack=in.engaged?cfg.engage_slack:0.,margin=weapon_cull_margin+slack;   // a sticky contact reaches engage_slack past the surface
    const bool swept=prev.size()==cur.size() && dt>0 && dt<=weapon_sweep_dt_max;
    // candidates: points whose path's box (in the prop's axes) meets the prop's box grown by the point's reach; per axis, no square root
    index.clear();double travel=0;
    const Vec3 o=shape.frame.position;const double e[3]{ext.x,ext.y,ext.z};
    for(unsigned i=0;i<cur.size();++i) {
        const Vec3 c=cur[i].centre-o;const double lim=cur[i].radius+margin;bool inside=true;
        for(unsigned k=0;k<3 && inside;++k) {
            const double u=dot(c,shape.frame.basis[k]),w=swept?dot(prev[i].centre-o,shape.frame.basis[k]):u;
            inside=std::max(u,w)>=-e[k]-lim && std::min(u,w)<=e[k]+lim;
        }
        if(!inside) continue;
        index.push_back(i);if(swept) travel=std::max(travel,length(cur[i].centre-prev[i].centre));
    }
    r.candidates=static_cast<unsigned>(index.size());
    if(index.empty()) return r;
    const bool sweep=swept && travel<=weapon_sweep_max;   // farther: a teleport or a snap turn carried it, not a swing
    r.steps=sweep?std::clamp(static_cast<unsigned>(std::ceil(travel/weapon_sweep_step)),1u,weapon_sweep_steps_max):1u;
    // One step: the candidates at t (1 = the current pose) that can reach the prop, solved at their own velocity. false: none can.
    thread_local std::vector<std::pair<double,unsigned>> ranked;   // (bound, candidate) of one step
    const auto solve=[&](double t,HandContact& out,Vec3& v) {
        points.clear();ranked.clear();Vec3 moved{};
        const auto at=[&](unsigned i) {return sweep?prev[i].centre+(cur[i].centre-prev[i].centre)*t:cur[i].centre;};
        for(const unsigned i:index) {
            const Vec3 p=at(i);
            double bound=box(p);if(bound>cur[i].radius+margin) continue;
            if(in.hull) {bound=hull_plane_bound(*in.hull,p);if(bound>cur[i].radius+slack) continue;}
            ranked.push_back({bound-cur[i].radius,i});
        }
        if(ranked.empty()) return false;
        if(ranked.size()>weapon_contact_points) {std::nth_element(ranked.begin(),ranked.begin()+weapon_contact_points,ranked.end());ranked.resize(weapon_contact_points);}
        for(const auto& [bound,i]:ranked) {points.push_back({at(i),cur[i].radius});if(sweep) moved=moved+(cur[i].centre-prev[i].centre);}
        v=velocity;
        if(sweep) {v=moved*(1/(static_cast<double>(points.size())*dt));const double s=length(v);if(s>weapon_point_speed_max) v=v*(weapon_point_speed_max/s);}
        ++r.solved;out=hand_contact(points,shape,v,body_velocity,mass,cfg,in);return true;
    };
    HandContact now{};Vec3 now_v=velocity;
    const bool reached=solve(1.,now,now_v);
    if(reached) {r.contact=now;r.velocity=now_v;r.step=r.steps;}
    if((reached && now.push) || r.steps<2) return r;
    for(unsigned k=1;k<r.steps;++k) {   // the current pose pushes nothing: did the weapon pass through the prop's surface on the way here?
        HandContact c{};Vec3 v{};
        if(!solve(static_cast<double>(k)/r.steps,c,v) || !c.push) continue;
        r.contact=c;r.velocity=v;r.step=k;return r;
    }
    return r;
}

// The overlap is chosen so the union stays close to the box: spheres of radius r spaced s dip r - sqrt(r^2-(s/2)^2) below the surface
// between them (2.2 mm at s = 0.7 r for a 3.5 cm barrel; ~6 mm for a 2 cm blade at the array's limit).
inline constexpr double weapon_body_spacing=.7;

inline WeaponBody weapon_body(const WorldTrackedPose& grip,const WeaponBodyShape& shape,bool reversed=false) noexcept {
    WeaponBody out{};
    for(auto& proxy:out.proxies) proxy={weapon_body_park,0};
    if(!finite(grip.position) || !(shape.length>0) || !(shape.radius>0) || shape.radius>.2 || shape.length>.8) return out;
    for(const auto axis:grip.basis) if(!finite(axis) || std::abs(dot(axis,axis)-1)>1e-4) return out;
    const auto forward=grip.basis[0]*(reversed?-1.:1.);
    out.breech=grip.position+grip.basis[2]*shape.up-forward*shape.back;
    out.tip=out.breech+forward*shape.length;
    const double spacing=shape.radius*weapon_body_spacing;
    unsigned count=static_cast<unsigned>(std::ceil(shape.length/spacing))+1;
    count=std::clamp(count,2u,weapon_body_spheres);
    for(unsigned i=0;i<count;++i) {
        const double t=static_cast<double>(i)/static_cast<double>(count-1);
        out.proxies[i]={out.breech+(out.tip-out.breech)*t,shape.radius};
    }
    out.count=count;out.sample=out.breech+(out.tip-out.breech)*.6;
    return out;
}

// The same body for a shape given as the four numbers the sweep takes (dxgi_probe.cpp's GunShape), so the two never drift.
inline WeaponBody weapon_body(const WorldTrackedPose& grip,double up,double back,double length,double radius,bool reversed=false) noexcept {
    return weapon_body(grip,WeaponBodyShape{up,back,length,radius},reversed);
}

}  // namespace d2vr
