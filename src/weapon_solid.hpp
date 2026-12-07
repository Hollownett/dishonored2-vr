#pragma once
// 2026-12-05 (H5; user, headset v1641: "when I try to stroke the sword with my hand, the sword just goes through my hand ... when I stroke a
// crossbow or gun the hand jumped a lot, up and down"): the held weapon as a SOLID for the other, bare hand (HandWeaponContact::update_solid).
// Before, that pair was one capsule along the weapon (dxgi_probe.cpp: the sword a 2 cm round rod - its 9 mm blade's flat sat 1.5 cm inside it -,
// a gun its barrel tube alone) resolved by the v1065 rule: the deepest pair only, the current normal (a hand pressed past the rod's axis
// flipped to the far side: the blade went through it) and a speed split (the gun hand was pushed too, by a share that changed every frame).
// This is the weapon's measured cross-sections (weapon_profile_data.hpp, the game's own player meshes, 2 cm stations) as one smooth field: at
// each x along the weapon the section is the stations' box interpolated linearly (centre and half extents), so a hand sliding along the
// weapon sees a surface without the steps of a box or bead chain and the guard is a short ramp. Exact for a constant section (the blade
// slab, a barrel), a level-set approximation where the section changes; the normal is the field's gradient.
// Pure: no engine read, no allocation.
#include "tracked_pose.hpp"
#include "weapon_profile_data.hpp"
#include "weapon_sdf.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <memory>

namespace d2vr {
struct WeaponSolid {
    const weapon_profile_data::Station* st{};std::size_t n{};
    Vec3 origin{};Vec3 ax[3]{};   // the model frame in the world: ax[0] forward (a reverse grip already flipped), ax[1] across, ax[2] up; unit
    double scale{1};
    // v1649: the weapon's real shape (base mesh + attached parts) as a grid; set, it answers every query and the stations are only the fallback.
    std::shared_ptr<const WeaponSdfGrid> grid{};
    // v1649: a solid made of capsules alone (the other hand: palm, fingers, forearm; model frame = world axes at `origin`, scale 1), or capsules added to the weapon.
    static constexpr unsigned cap_max=20;
    Vec3 ca[cap_max]{},cb[cap_max]{};float cr[cap_max]{};unsigned ncap{};const void* tag{};
    const void* id() const noexcept {return tag?tag:grid?static_cast<const void*>(grid.get()):static_cast<const void*>(st);}
    bool valid() const noexcept {return ((st && n>=2) || (grid && grid->is_ready()) || ncap) && std::isfinite(scale) && scale>.5 && scale<2. && finite(origin) && finite(ax[0]) && finite(ax[1]) && finite(ax[2]);}
    double x0() const noexcept {return st?st[0].x:0.;}
    double x1() const noexcept {return st?st[n-1].x:0.;}
    Vec3 local(Vec3 p) const noexcept {const Vec3 d=p-origin;return {dot(d,ax[0])/scale,dot(d,ax[1])/scale,dot(d,ax[2])/scale};}
    Vec3 world_dir(Vec3 l) const noexcept {return ax[0]*l.x+ax[1]*l.y+ax[2]*l.z;}
    Vec3 local_dir(Vec3 w) const noexcept {return {dot(w,ax[0]),dot(w,ax[1]),dot(w,ax[2])};}
    // Signed distance-like field in metres (negative inside), at a model-frame point. Each face's distance is divided by sqrt(1 + slope^2)
    // of that face along x (a guard or a stock's step rises 4-11 cm in 2 cm: without it the field would overstate distances there by up to
    // 3.5x and a hand would be found clear inside it); the slope is blended between neighbouring intervals' midpoints, so it is continuous.
    double field_local(Vec3 q) const noexcept {return eval_local(q,nullptr);}
    // The same with its gradient (model frame, about unit length: the slope's own change along x is left out).
    double eval_local(Vec3 q,Vec3* grad) const noexcept {
        if(!ncap) return eval_base(q,grad);
        double best=1e9;Vec3 bg{0,0,1};
        if((st && n>=2) || grid) best=eval_base(q,&bg);
        for(unsigned c=0;c<ncap;++c) {
            const Vec3 ab=cb[c]-ca[c];const double l2=dot(ab,ab),t=l2>1e-12?std::clamp(dot(q-ca[c],ab)/l2,0.,1.):0.;
            const Vec3 d=q-(ca[c]+ab*t);const double dl=length(d),f=(dl-cr[c])*scale;   // metres, as eval_base
            if(f<best) {best=f;bg=dl>1e-9?d*(1./dl):Vec3{0,0,1};}
        }
        if(grad) *grad=bg;
        return best;
    }
    double eval_base(Vec3 q,Vec3* grad) const noexcept {
        if(grid) {Vec3 g;const double f=grid->eval(q,&g);if(grad) *grad=g;return f*scale;}
        const double xc=std::clamp(q.x,x0(),x1());
        std::size_t i=1;while(i<n-1 && st[i].x<xc) ++i;   // ponytail: linear scan of <= 40 stations; a uniform-step index if profiles grow
        const auto& a=st[i-1];const auto& b=st[i];const double t=b.x>a.x?std::clamp((xc-a.x)/(b.x-a.x),0.,1.):0.;
        const double cy=a.y+(b.y-a.y)*t,cz=a.z+(b.z-a.z)*t,hy=a.hy+(b.hy-a.hy)*t,hz=a.hz+(b.hz-a.hz)*t;
        const double sy=q.y>=cy?1.:-1.,sz=q.z>=cz?1.:-1.;
        // the outward face's extent slope in interval j (1..n-1), y (axis 0) or z (axis 1)
        const auto slope=[&](std::size_t j,int axis) {
            const auto& u=st[j-1];const auto& v=st[j];const double dx=v.x-u.x;if(!(dx>1e-9)) return 0.;
            return axis==0?(sy*(v.y-u.y)+(v.hy-u.hy))/dx:(sz*(v.z-u.z)+(v.hz-u.hz))/dx;};
        const auto blended=[&](int axis) {
            const std::size_t nb=t<.5?(i>1?i-1:i):(i+1<n?i+1:i);const double w=std::abs(t-.5);
            return slope(i,axis)*(1-w)+slope(nb,axis)*w;};
        const double ky=blended(0),kz=blended(1),ly=std::sqrt(1+ky*ky),lz=std::sqrt(1+kz*kz);
        const double qa=std::max(x0()-q.x,q.x-x1()),qy=(sy*(q.y-cy)-hy)/ly,qz=(sz*(q.z-cz)-hz)/lz;
        const Vec3 ga{q.x<x0()?-1.:1.,0,0},gy{-ky/ly,sy/ly,0},gz{-kz/lz,0,sz/lz};
        const double pa=std::max(qa,0.),py=std::max(qy,0.),pz=std::max(qz,0.),out=std::sqrt(pa*pa+py*py+pz*pz);
        if(out>0) {
            if(grad) *grad=(ga*pa+gy*py+gz*pz)*(1./out);
            return out*scale;
        }
        const double m=std::max({qa,qy,qz});
        if(grad) *grad=m==qa?ga:m==qy?gy:gz;
        return m*scale;
    }
    double field(Vec3 world) const noexcept {return field_local(local(world));}
    // Unit outward normal. A point exactly on a medial plane may return any face's normal.
    Vec3 normal(Vec3 world) const noexcept {Vec3 nw;eval(world,nw);return nw;}
    double eval(Vec3 world,Vec3& normal_world) const noexcept {Vec3 g;const double f=eval_local(local(world),&g);const double l=length(g);normal_world=l>1e-12?world_dir(g*(1./l)):ax[2];return f;}
    // The bounding sphere (cull): centre and radius, world.
    Vec3 centre() const noexcept {if(ncap && !grid && !st) return origin;if(grid) return origin+world_dir(grid->centre_model)*scale;return origin+ax[0]*((x0()+x1())*.5*scale);}
    double reach() const noexcept {
        if(ncap && !grid && !st) return .6;
        if(grid) return grid->radius_model*scale;
        double m=0;for(std::size_t i=0;i<n;++i) m=std::max(m,std::hypot(std::abs(static_cast<double>(st[i].y))+st[i].hy,std::abs(static_cast<double>(st[i].z))+st[i].hz));
        return std::hypot((x1()-x0())*.5,m)*scale;
    }
    // How far along unit dir (world) a point must move until the field reaches `level` (a hand capsule's radius); at most `cap`.
    double exit_along(Vec3 p,Vec3 dir,double level,double cap) const noexcept {
        if(field(p)>=level) return 0;
        double lo=0,hi=-1;
        for(double t=.004;t<=cap+1e-9;t+=.004) {if(field(p+dir*t)>=level) {hi=t;break;}lo=t;}
        if(hi<0) return cap;
        for(int k=0;k<10;++k) {const double m=(lo+hi)*.5;(field(p+dir*m)>=level?hi:lo)=m;}
        return hi;
    }
};
// The weapon posed by its model frame (the drawn model's frame, or the hand grip whose frame IS the model's: the sword). reversed: a reverse
// grip points the model back down the hand (forward flipped; the field is mirror-symmetric in its use, distances are unchanged).
inline WeaponSolid weapon_solid(const WorldTrackedPose& frame,const weapon_profile_data::Station* st,std::size_t n,double scale=1.,bool reversed=false) noexcept {
    WeaponSolid w{};w.st=st;w.n=n;w.origin=frame.position;w.ax[0]=frame.basis[0]*(reversed?-1.:1.);w.ax[1]=frame.basis[1];w.ax[2]=frame.basis[2];w.scale=scale;
    for(const auto& a:w.ax) if(!finite(a) || std::abs(dot(a,a)-1)>1e-3) {w.st=nullptr;break;}
    return w;
}
// A weapon with no measured profile (an unknown kind, DOTO's knife, a gun-shape override) as the same kind of solid: its contact capsule a -> b
// as a square section of half extent r, so it gets the same sliding proxy and pace instead of the capsule rule. st: two stations, caller storage.
inline WeaponSolid weapon_solid_capsule(Vec3 a,Vec3 b,double r,weapon_profile_data::Station (&st)[2]) noexcept {
    WeaponSolid w{};const double len=length(b-a);
    if(!(len>.01) || !(r>0) || !finite(a) || !finite(b)) return w;
    const Vec3 x=(b-a)*(1./len);const Vec3 h=std::abs(x.z)<.9?Vec3{0,0,1}:Vec3{1,0,0};const Vec3 y=unit(cross(h,x)),z=cross(x,y);
    st[0]={0.f,0.f,0.f,static_cast<float>(r),static_cast<float>(r)};st[1]={static_cast<float>(len),0.f,0.f,static_cast<float>(r),static_cast<float>(r)};
    w.st=st;w.n=2;w.origin=a;w.ax[0]=x;w.ax[1]=y;w.ax[2]=z;
    return w;
}
}  // namespace d2vr

namespace d2vr {
// The weapon from its grid alone (no station profile: DOTO's Voltaic, Emily's meshes, a weapon with parts). frame: the drawn model frame.
inline WeaponSolid weapon_solid_grid(const WorldTrackedPose& frame,std::shared_ptr<const WeaponSdfGrid> grid,double scale=1.,bool reversed=false) noexcept {
    WeaponSolid w{};w.grid=std::move(grid);w.origin=frame.position;w.ax[0]=frame.basis[0]*(reversed?-1.:1.);w.ax[1]=frame.basis[1];w.ax[2]=frame.basis[2];w.scale=scale;
    for(const auto& a:w.ax) if(!finite(a) || std::abs(dot(a,a)-1)>1e-3) {w.grid.reset();break;}
    return w;
}
}  // namespace d2vr
