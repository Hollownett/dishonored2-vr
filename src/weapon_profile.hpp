#pragma once
// A held weapon's REAL shape as a bead chain (user 2026-12-05: "good weapons collision, exact physical shape, with props"). weapon_body.hpp
// strings equal beads along one line (a sword is 24 beads of 2 cm, a pistol a 3.5 cm tube); this strings beads along the weapon's cross-section
// stations instead, measured from the game's own player weapon meshes (tools/weapon_profiles.py -> weapon_profile_data.hpp): each bead sits at
// the section's centre with the section's own size, so the sword's 9 x 14 cm hand guard is there and its blade is the 9 mm x 4.4 cm slab it
// is (a sphere cannot be flat: the bead is the geometric mean of the half extents, never more than the longer one), a pistol's grip hangs
// below its barrel, a crossbow's bow is wide.
// Frame: the model's own (x forward = the grip's basis[0], y across, z up = basis[2]). The sword's tip lands at x=.65, the blade length the
// mod already uses, so for the sword the model frame IS the grip frame. A gun's model frame vs its authored frame is not verified live:
// guns are on (test, 2026-12-05); build/no-weapon-profile-guns in dxgi_probe.cpp turns them off.
// Pure: no engine read, no thread.
#include "weapon_body.hpp"
#include "weapon_profile_data.hpp"
#include "weapon_surface_data.hpp"
#include <array>
#include <string_view>
#include <vector>

namespace d2vr {

struct WeaponProfile {const weapon_profile_data::Station* st{};std::size_t n{};const float (*surface)[3]{};unsigned surface_n{};
    const weapon_profile_data::Box* box{};unsigned box_n{};   // v1645: the mesh's fitted boxes (tools/weapon_profiles.py fit_boxes)
    // v1648: the same fit stopped at 18 / 12 / 8 boxes (the greedy split's own states): a held part's boxes take the difference to the cap
    const weapon_profile_data::Box* box_less[3]{};unsigned box_less_n[3]{};
    const weapon_profile_data::Station* ast{};std::size_t an{};unsigned axis{};   // v1650: stations along the mesh's longest model axis (0 x, 1 y, 2 z): the bead chain's; {along,c(axis+1),c(axis+2),h(axis+1),h(axis+2)}
    const char* name{};   // the kind key (weapon_box_data::tight / the generated arrays are named by it)
    bool valid() const {return st && n>=2;}};
// kinds: sword pistol crossbow (Corvo's), emily_pistol emily_crossbow, guard_sword, DOTO: doto_assassinsword doto_knife doto_voltaic
inline WeaponProfile weapon_profile_for(const char* kind) noexcept {
    using namespace weapon_profile_data;
    const std::string_view k(kind);
    namespace sd=weapon_surface_data;
#define D2VR_COUNT(a) static_cast<unsigned>(sizeof a/sizeof *a)
#define D2VR_PROFILE(w) {w,sizeof w/sizeof *w,sd::w,D2VR_COUNT(sd::w),w##_boxes,D2VR_COUNT(w##_boxes),{w##_boxes18,w##_boxes12,w##_boxes8},{D2VR_COUNT(w##_boxes18),D2VR_COUNT(w##_boxes12),D2VR_COUNT(w##_boxes8)},w##_ax,sizeof w##_ax/sizeof *w##_ax,w##_ax_id,#w}
    if(k=="sword") return D2VR_PROFILE(sword);
    if(k=="pistol") return D2VR_PROFILE(pistol);
    if(k=="crossbow") return D2VR_PROFILE(crossbow);
    if(k=="emily_pistol") return D2VR_PROFILE(emily_pistol);
    if(k=="emily_crossbow") return D2VR_PROFILE(emily_crossbow);
    if(k=="guard_sword") return D2VR_PROFILE(guard_sword);
    if(k=="doto_assassinsword") return D2VR_PROFILE(doto_assassinsword);
    if(k=="doto_knife") return D2VR_PROFILE(doto_knife);
    if(k=="doto_voltaic") return D2VR_PROFILE(doto_voltaic);
#undef D2VR_PROFILE
#undef D2VR_COUNT
    return {};
}
// The profile's tip (largest x) and breech (smallest x), metres.
inline double weapon_profile_tip(const WeaponProfile& p) noexcept {return p.valid()?p.st[p.n-1].x:0.;}

// A bead's radius for a section of half extents hy, hz: their geometric mean (the sphere that carries the section's area), at least
// min_radius (a blade's 9 mm is too thin to string with 24 beads) but never more than the section's longer half extent.
inline double weapon_bead_radius(double hy,double hz,double min_radius) noexcept {
    return std::min(std::max(std::sqrt(hy*hz),min_radius),std::max(hy,hz));
}

struct ProfileBead {double x{},y{},z{},r{};};
// The section at x, interpolated between the stations (held at the ends).
inline ProfileBead weapon_profile_at(const WeaponProfile& p,double x,double min_radius) noexcept {
    const auto bead=[&](const weapon_profile_data::Station& s) {return ProfileBead{s.x,s.y,s.z,weapon_bead_radius(s.hy,s.hz,min_radius)};};
    if(x<=p.st[0].x) {auto b=bead(p.st[0]);b.x=x;return b;}
    for(std::size_t i=1;i<p.n;++i) if(x<=p.st[i].x) {
        const auto a=bead(p.st[i-1]),c=bead(p.st[i]);const double t=c.x>a.x?(x-a.x)/(c.x-a.x):0.;
        return {x,a.y+(c.y-a.y)*t,a.z+(c.z-a.z)*t,a.r+(c.r-a.r)*t};
    }
    auto b=bead(p.st[p.n-1]);b.x=x;return b;
}
// The chain: walk the stations from the first to the last, a bead every weapon_body_spacing radii (as weapon_body does); more than the
// array holds: weapon_body_spheres beads evenly spaced, each at least .55 of their spacing in radius so neighbours still overlap
// (neck .43 r) and each at least the largest section within half a spacing of it (a guard between two beads is never missed).
// x_from: the first station used (the sword's hilt behind the fist belongs to the hand).
inline std::array<ProfileBead,weapon_body_spheres> weapon_profile_beads(const WeaponProfile& p,double x_from,double min_radius,unsigned& count) noexcept {
    std::array<ProfileBead,weapon_body_spheres> out{};count=0;
    if(!p.valid()) return out;
    if(p.axis!=0 && p.ast && p.an>=2) {   // v1650: a mesh whose long axis is y or z (the Voltaic): chain along it, then back to model coordinates
        WeaponProfile q=p;q.st=p.ast;q.n=p.an;q.axis=0;out=weapon_profile_beads(q,-1e9,min_radius,count);
        for(unsigned i=0;i<count;++i) {double m[3];m[p.axis]=out[i].x;m[(p.axis+1)%3]=out[i].y;m[(p.axis+2)%3]=out[i].z;out[i].x=m[0];out[i].y=m[1];out[i].z=m[2];}
        return out;
    }
    const double x0=std::max(x_from,static_cast<double>(p.st[0].x)),x1=p.st[p.n-1].x;
    if(!(x1>x0)) return out;
    // the end beads sit one radius inside the ends, or the chain would poke a radius past the tip and the breech
    double lo=x0+weapon_profile_at(p,x0,min_radius).r,hi=x1-weapon_profile_at(p,x1,min_radius).r;
    if(!(hi>lo)) {lo=x0;hi=x1;}
    std::vector<ProfileBead> walk;
    for(double x=lo;x<hi+1e-9 && walk.size()<=weapon_body_spheres;) {
        const auto b=weapon_profile_at(p,x,min_radius);walk.push_back(b);
        if(x>=hi) break;
        x=std::min(x+std::max(b.r*weapon_body_spacing,.004),hi);
    }
    if(walk.size()<=weapon_body_spheres) {for(std::size_t i=0;i<walk.size();++i) out[i]=walk[i];count=static_cast<unsigned>(walk.size());return out;}
    const double step=(hi-lo)/(weapon_body_spheres-1);
    for(unsigned i=0;i<weapon_body_spheres;++i) {
        const double x=lo+step*i;auto b=weapon_profile_at(p,x,min_radius);
        for(double u=x-step*.5;u<=x+step*.5+1e-9;u+=step*.125) b.r=std::max(b.r,weapon_profile_at(p,std::clamp(u,x0,x1),min_radius).r);
        b.r=std::max(b.r,step*.55);out[i]=b;
    }
    count=weapon_body_spheres;
    return out;
}

// The weapon body from the profile, in the grip's frame; `skin` is added to every bead (weapon_body_skin for guns). reversed: points back down the hand.
// scale: the drawn model's uniform scale (model+0x1860) when grip IS the drawn model frame; 1 for a hand frame.
inline WeaponBody weapon_body_profile(const WorldTrackedPose& grip,const WeaponProfile& p,double x_from,double min_radius,double skin,bool reversed=false,double scale=1.) noexcept {
    WeaponBody out{};
    for(auto& proxy:out.proxies) proxy={weapon_body_park,0};
    if(!p.valid() || !finite(grip.position) || !(scale>.5 && scale<2.)) return out;
    for(const auto axis:grip.basis) if(!finite(axis) || std::abs(dot(axis,axis)-1)>1e-4) return out;
    unsigned count=0;const auto beads=weapon_profile_beads(p,x_from,min_radius,count);
    if(count<2) return out;
    const auto forward=grip.basis[0]*(reversed?-1.:1.);
    for(unsigned i=0;i<count;++i)
        out.proxies[i]={grip.position+(forward*beads[i].x+grip.basis[1]*beads[i].y+grip.basis[2]*beads[i].z)*scale,beads[i].r*scale+skin};
    out.count=count;
    const auto model=[&](const ProfileBead& b) {return grip.position+(forward*b.x+grip.basis[1]*b.y+grip.basis[2]*b.z)*scale;};
    if(p.axis!=0) {out.breech=model(beads[0]);out.tip=model(beads[count-1]);}   // the chain's own ends: the long axis is not x
    else {out.breech=grip.position+forward*(std::max(x_from,static_cast<double>(p.st[0].x))*scale);out.tip=grip.position+forward*(p.st[p.n-1].x*scale);}
    out.sample=out.breech+(out.tip-out.breech)*.6;
    out.surface=p.surface;out.surface_n=p.surface_n;out.frame=grip;out.scale=scale;out.reversed=reversed;
    return out;
}

}  // namespace d2vr
