#pragma once
// A held weapon's collider = its base mesh + every ATTACHED UPGRADE PART, each posed by the part entity's own live frame (user, headset v1647:
// "weapon shapes are far from precise, especially with upgrades"). Data: tools/weapon_profiles.py -> weapon_part_data.hpp (every part mesh of
// the pistols and crossbows; surface = ball centres, worst mesh-to-collider gap <= 4.5 mm, tests/weapon_hull_fit_check.cpp measures it again).
// A part's vertices are in its own entity frame (a tagged part such as the pistol magazine sits at its joint), so the caller reads each part
// entity's frame and the weapon model's frame at the same tick and hands the part's pose IN the weapon model frame (weapon_part_local);
// the composed surface is then in the same model frame as the base's, and rides the drawn weapon frame exactly as the base does.
// Pure: no engine read; the live read is weapon_parts_live.hpp.
//
// FOR HAND / FINGER CODE (v1649): the composed collider of a side's held weapon IN THE WORLD, at the frame the weapon is drawn with:
//     bool weapon_collider_world(unsigned side,WeaponColliderWorld& out);
// out.balls = the surface (ball centres, radius out.ball_radius = 4 mm, worst mesh gap 4.3 mm), out.boxes = the tight boxes (oriented, world, every mesh
// point inside, faces <= 6 mm off the mesh; up to ~4000 with parts: weapon_box_data::tight_max for one mesh), out.parts = attached upgrade parts included.
// false: nothing published for that side in the last 250 ms (no weapon, or the weapon is not drawn at a known frame): use your own fallback. The render
// thread publishes it each frame the contact block poses the weapon (dxgi_probe.cpp, weapon_collider_publish); any thread may read it (mutex, one
// transform per new stamp). weapon_collider_near(side,world_centre,radius,out) is the same but only what lies within `radius` of a point (a grid query, no
// full transform): use it from a hand. `out` is reused (no allocation once grown). Replaces drawn_weapon_boxes' 24 coarse boxes where the caller can take more.
#include "weapon_profile.hpp"
#include "weapon_part_data.hpp"
#include "weapon_box_data.hpp"
#include <chrono>
#include <mutex>
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <memory>
#include <string_view>
#include <vector>

namespace d2vr {

using SurfacePoints=std::vector<std::array<float,3>>;
inline constexpr std::size_t weapon_parts_points_max=8000;   // a crossbow with every part is ~3500; more parts than this are dropped, base first

inline const weapon_part_data::Part* weapon_part_find(std::string_view key) noexcept {
    for(const auto& p:weapon_part_data::parts) if(key==p.name) return &p;
    return nullptr;
}
// An upgrade decl's own name ("components/characters/player/base/attributes/gun_accuracy_1_corvo", any case, maybe an extension) -> the parts
// it spawns: [0] its static part model (the entity at the upgrade record + 0x10), [1] its part def (+0x18). null where it has none.
inline std::array<const weapon_part_data::Part*,2> weapon_upgrade_parts(std::string_view name) noexcept {
    std::array<const weapon_part_data::Part*,2> out{};
    if(const auto slash=name.find_last_of("/\\");slash!=std::string_view::npos) name.remove_prefix(slash+1);
    if(const auto dot=name.find('.');dot!=std::string_view::npos) name=name.substr(0,dot);
    for(const auto& u:weapon_part_data::upgrade_map) {
        if(name.size()!=std::string_view(u.upgrade).size()) continue;
        bool same=true;for(std::size_t i=0;i<name.size() && same;++i) same=std::tolower(static_cast<unsigned char>(name[i]))==u.upgrade[i];
        if(!same) continue;
        if(*u.statik) out[0]=weapon_part_find(u.statik);
        if(*u.def) out[1]=weapon_part_find(u.def);
        break;
    }
    return out;
}

// A part's pose in the weapon model frame: basis[k] = the part's axis k in model coordinates, position in model units (the weapon's scale divided out).
struct WeaponPartPlace {const weapon_part_data::Part* part{};WorldTrackedPose local{};};
inline WorldTrackedPose weapon_part_local(const WorldTrackedPose& weapon,double scale,const WorldTrackedPose& part) noexcept {
    const auto l=[&](Vec3 v) {return Vec3{dot(v,weapon.basis[0]),dot(v,weapon.basis[1]),dot(v,weapon.basis[2])};};
    return {l(part.position-weapon.position)*(1/scale),{l(part.basis[0]),l(part.basis[1]),l(part.basis[2])}};
}
inline bool weapon_part_pose_ok(const WorldTrackedPose& p) noexcept {
    if(!finite(p.position) || length(p.position)>.5) return false;   // a part sits within half a metre of the weapon's origin
    for(const auto& a:p.basis) if(!finite(a) || std::abs(dot(a,a)-1)>2e-2) return false;
    for(unsigned i=0;i<3;++i) for(unsigned j=0;j<i;++j) if(std::abs(dot(p.basis[i],p.basis[j]))>2e-2) return false;   // orthonormal
    return dot(cross(p.basis[0],p.basis[1]),p.basis[2])>.9;   // right handed
}
inline bool weapon_part_pose_same(const WorldTrackedPose& a,const WorldTrackedPose& b) noexcept {   // 0.3 mm, 0.2 degrees
    if(length(a.position-b.position)>3e-4) return false;
    for(unsigned k=0;k<3;++k) if(length(a.basis[k]-b.basis[k])>3.5e-3) return false;
    return true;
}

struct OrientedBox {Vec3 centre{};std::array<Vec3,3> axes{};Vec3 half{};};   // model frame
inline constexpr unsigned composed_boxes_max=32;
inline constexpr std::size_t composed_tight_max=6000;   // base ~2000 + parts; the HandCompoundNative box cache (1024) is too small for these: callers cap or take the 24-box set
using TightBoxes=std::vector<OrientedBox>;
// A uniform grid of box indices over the model frame (2 cm cells), built once per composed weapon: query(lo,hi) = the boxes whose own bounds touch the
// axis-aligned region [lo,hi] (model frame), each index once. ponytail: a box is binned by its AABB, so an oriented box may come back for a region it just misses.
struct BoxGrid {
    static constexpr double cell=.02;static constexpr int cells_max=96;   // per axis: a weapon is < 1.9 m
    Vec3 lo{};int n[3]{};std::vector<std::uint32_t> start,items;
    void build(const TightBoxes& boxes) {
        start.clear();items.clear();n[0]=n[1]=n[2]=0;if(boxes.empty()) return;
        std::vector<Vec3> bl(boxes.size()),bh(boxes.size());Vec3 L{1e9,1e9,1e9},H{-1e9,-1e9,-1e9};
        for(std::size_t i=0;i<boxes.size();++i) {
            const auto& b=boxes[i];Vec3 e{};
            for(unsigned k=0;k<3;++k) {const double h=k==0?b.half.x:k==1?b.half.y:b.half.z;e=e+Vec3{std::abs(b.axes[k].x)*h,std::abs(b.axes[k].y)*h,std::abs(b.axes[k].z)*h};}
            bl[i]=b.centre-e;bh[i]=b.centre+e;
            L={std::min(L.x,bl[i].x),std::min(L.y,bl[i].y),std::min(L.z,bl[i].z)};H={std::max(H.x,bh[i].x),std::max(H.y,bh[i].y),std::max(H.z,bh[i].z)};
        }
        lo=L;const double ext[3]{H.x-L.x,H.y-L.y,H.z-L.z};
        for(int k=0;k<3;++k) n[k]=std::clamp(static_cast<int>(ext[k]/cell)+1,1,cells_max);
        const std::size_t total=static_cast<std::size_t>(n[0])*n[1]*n[2];
        std::vector<std::vector<std::uint32_t>> bins(total);
        for(std::size_t i=0;i<boxes.size();++i) {
            int a[3],c[3];const double l[3]{bl[i].x-lo.x,bl[i].y-lo.y,bl[i].z-lo.z},h[3]{bh[i].x-lo.x,bh[i].y-lo.y,bh[i].z-lo.z};
            for(int k=0;k<3;++k) {a[k]=std::clamp(static_cast<int>(std::floor(l[k]/cell)),0,n[k]-1);c[k]=std::clamp(static_cast<int>(std::floor(h[k]/cell)),0,n[k]-1);}
            for(int x=a[0];x<=c[0];++x) for(int y=a[1];y<=c[1];++y) for(int z=a[2];z<=c[2];++z) bins[(static_cast<std::size_t>(x)*n[1]+y)*n[2]+z].push_back(static_cast<std::uint32_t>(i));
        }
        start.reserve(total+1);for(const auto& b:bins) {start.push_back(static_cast<std::uint32_t>(items.size()));items.insert(items.end(),b.begin(),b.end());}
        start.push_back(static_cast<std::uint32_t>(items.size()));
    }
    // out is cleared; indices ascending, each once
    void query(Vec3 qlo,Vec3 qhi,std::vector<std::uint32_t>& out) const {
        out.clear();if(start.empty()) return;
        int a[3],c[3];const double l[3]{qlo.x-lo.x,qlo.y-lo.y,qlo.z-lo.z},h[3]{qhi.x-lo.x,qhi.y-lo.y,qhi.z-lo.z};
        for(int k=0;k<3;++k) {if(h[k]<0 || l[k]>n[k]*cell) return;a[k]=std::clamp(static_cast<int>(std::floor(l[k]/cell)),0,n[k]-1);c[k]=std::clamp(static_cast<int>(std::floor(h[k]/cell)),0,n[k]-1);}
        for(int x=a[0];x<=c[0];++x) for(int y=a[1];y<=c[1];++y) for(int z=a[2];z<=c[2];++z) {
            const std::size_t at=(static_cast<std::size_t>(x)*n[1]+y)*n[2]+z;out.insert(out.end(),items.begin()+start[at],items.begin()+start[at+1]);
        }
        std::sort(out.begin(),out.end());out.erase(std::unique(out.begin(),out.end()),out.end());
    }
};
inline const weapon_box_data::Tight* weapon_tight_find(const char* name) noexcept {
    if(!name) return nullptr;
    for(const auto& t:weapon_box_data::tight) if(std::string_view(t.name)==name) return &t;
    return nullptr;
}

// The composed collider of one held weapon: surface points (shared: the physics thread keeps it alive while it solves) and fitted boxes.
struct ComposedWeapon {
    std::shared_ptr<const SurfacePoints> points;
    unsigned parts{};                                   // how many part meshes are in `points`
    std::array<OrientedBox,composed_boxes_max> boxes{};unsigned box_n{};   // the coarse set (<= 24 with the parts), model frame
    std::shared_ptr<const TightBoxes> tight;                                // the tight set: base + parts, model frame
    std::shared_ptr<const BoxGrid> grid;                                    // its cell index (weapon_collider_near)
    const float (*surface() const)[3] {return points && !points->empty()?reinterpret_cast<const float (*)[3]>(points->data()):nullptr;}
    unsigned surface_n() const {return points?static_cast<unsigned>(points->size()):0u;}
};
inline ComposedWeapon weapon_compose(const WeaponProfile& base,const WeaponPartPlace* parts,unsigned n,unsigned box_cap=24) {
    ComposedWeapon out{};
    if(!base.surface || !base.surface_n) return out;
    auto pts=std::make_shared<SurfacePoints>();pts->reserve(base.surface_n+1024);
    for(unsigned i=0;i<base.surface_n;++i) pts->push_back({base.surface[i][0],base.surface[i][1],base.surface[i][2]});
    std::array<const WeaponPartPlace*,16> used{};unsigned nu=0;
    for(unsigned i=0;i<n && nu<used.size();++i) {
        if(!parts[i].part || !weapon_part_pose_ok(parts[i].local) || pts->size()+parts[i].part->surface_n>weapon_parts_points_max) continue;
        const auto& p=parts[i].local;
        for(unsigned k=0;k<parts[i].part->surface_n;++k) {
            const auto* q=parts[i].part->surface[k];const Vec3 w=p.position+p.basis[0]*q[0]+p.basis[1]*q[1]+p.basis[2]*q[2];
            pts->push_back({static_cast<float>(w.x),static_cast<float>(w.y),static_cast<float>(w.z)});
        }
        used[nu++]=&parts[i];
    }
    out.points=std::move(pts);out.parts=nu;
    {   // the tight boxes: the base's, then each used part's through its local pose
        auto tb=std::make_shared<TightBoxes>();
        const Vec3 ex{1,0,0},ey{0,1,0},ez{0,0,1};
        if(const auto* t=weapon_tight_find(base.name)) for(unsigned i=0;i<t->n;++i) tb->push_back({{t->box[i].cx,t->box[i].cy,t->box[i].cz},{ex,ey,ez},{t->box[i].hx,t->box[i].hy,t->box[i].hz}});
        for(unsigned i=0;i<nu;++i) if(const auto* t=weapon_tight_find(used[i]->part->name)) {
            if(tb->size()+t->n>composed_tight_max) continue;
            const auto& p=used[i]->local;
            for(unsigned k=0;k<t->n;++k) {const auto& b=t->box[k];tb->push_back({p.position+p.basis[0]*b.cx+p.basis[1]*b.cy+p.basis[2]*b.cz,p.basis,{b.hx,b.hy,b.hz}});}
        }
        auto g=std::make_shared<BoxGrid>();g->build(*tb);out.grid=std::move(g);
        out.tight=std::move(tb);
    }
    // boxes: the base's fit at the largest budget that leaves room for the parts' own boxes under the cap
    unsigned need=0;for(unsigned i=0;i<nu;++i) need+=used[i]->part->box_n;
    const weapon_profile_data::Box* set=nullptr;unsigned set_n=0;
    if(base.box && base.box_n+need<=box_cap) {set=base.box;set_n=base.box_n;}
    for(unsigned b=0;!set && b<3;++b) if(base.box_less[b] && base.box_less_n[b]+need<=box_cap) {set=base.box_less[b];set_n=base.box_less_n[b];}
    const Vec3 ex{1,0,0},ey{0,1,0},ez{0,0,1};
    for(unsigned i=0;set && i<set_n && out.box_n<composed_boxes_max;++i)
        out.boxes[out.box_n++]={{set[i].cx,set[i].cy,set[i].cz},{ex,ey,ez},{set[i].hx,set[i].hy,set[i].hz}};
    for(unsigned i=0;set && i<nu;++i) {
        const auto& p=used[i]->local;
        for(unsigned k=0;k<used[i]->part->box_n && out.box_n<box_cap && out.box_n<composed_boxes_max;++k) {
            const auto& b=used[i]->part->box[k];const Vec3 c=p.position+p.basis[0]*b.cx+p.basis[1]*b.cy+p.basis[2]*b.cz;
            out.boxes[out.box_n++]={c,p.basis,{b.hx,b.hy,b.hz}};
        }
    }
    return out;
}

// The body solves on the composed surface (the base's static table when nothing is attached: the same points).
inline void weapon_body_use(WeaponBody& body,const ComposedWeapon& c) noexcept {
    if(!c.points || !body.valid()) return;
    body.surface=c.surface();body.surface_n=c.surface_n();body.surface_owner=std::static_pointer_cast<const void>(c.points);
}

// Per hand, render thread: recompose only when the base or a part's pose changed (an animated part moves only while it plays).
class WeaponComposer {
public:
    // returns true when `current()` changed (a new shared buffer: the sweep restarts from the new pose)
    bool update(const WeaponProfile& base,const WeaponPartPlace* parts,unsigned n,unsigned box_cap=24) {
        if(!base.surface) {const bool had=static_cast<bool>(out_.points);out_={};n_=0;return had;}
        bool same=out_.points && base_==base.surface && n==n_;
        for(unsigned i=0;same && i<n;++i) same=parts[i].part==placed_[i].part && weapon_part_pose_same(parts[i].local,placed_[i].local);
        if(same) return false;
        n_=std::min<unsigned>(n,static_cast<unsigned>(placed_.size()));base_=base.surface;
        for(unsigned i=0;i<n_;++i) placed_[i]=parts[i];
        out_=weapon_compose(base,placed_.data(),n_,box_cap);++recomposed_;
        return true;
    }
    const ComposedWeapon& current() const {return out_;}
    std::uint64_t recomposed() const {return recomposed_;}
    void reset() {out_={};n_=0;base_=nullptr;}
private:
    ComposedWeapon out_{};std::array<WeaponPartPlace,16> placed_{};unsigned n_{};const float (*base_)[3]{};std::uint64_t recomposed_{};
};

// ---- the composed collider in the world (see the header comment). Published by the render thread, read by anyone.
struct WorldBox {Vec3 centre{};std::array<Vec3,3> axes{};Vec3 half{};};
struct WeaponColliderWorld {
    bool valid{};unsigned parts{};double ball_radius{weapon_surface_radius};std::uint64_t stamp{};
    std::vector<Vec3> balls;std::vector<WorldBox> boxes;
};
namespace detail {
struct ColliderSlot {ComposedWeapon c;WorldTrackedPose frame{};double scale{1};bool reversed{};std::uint64_t stamp{};std::chrono::steady_clock::time_point at{};bool valid{};};
struct ColliderStore {std::mutex m;ColliderSlot slot[2];};
inline ColliderStore& collider_store() {static ColliderStore s;return s;}
}
inline void weapon_collider_publish(unsigned side,const ComposedWeapon& c,const WorldTrackedPose& frame,double scale,bool reversed,std::uint64_t stamp) {
    if(side>1 || !c.points) return;
    auto& st=detail::collider_store();std::lock_guard<std::mutex> l(st.m);
    st.slot[side]={c,frame,scale,reversed,stamp,std::chrono::steady_clock::now(),true};
}
inline void weapon_collider_clear(unsigned side) {if(side>1) return;auto& st=detail::collider_store();std::lock_guard<std::mutex> l(st.m);st.slot[side].valid=false;}
inline bool weapon_collider_world(unsigned side,WeaponColliderWorld& out) {
    out.valid=false;if(side>1) return false;
    detail::ColliderSlot s;
    {auto& st=detail::collider_store();std::lock_guard<std::mutex> l(st.m);
     if(!st.slot[side].valid || std::chrono::steady_clock::now()-st.slot[side].at>std::chrono::milliseconds(250)) return false;
     s=st.slot[side];}
    const double fs=s.reversed?-s.scale:s.scale;
    const Vec3 fwd=s.frame.basis[0]*fs,side_v=s.frame.basis[1]*s.scale,up=s.frame.basis[2]*s.scale;
    out.parts=s.c.parts;out.stamp=s.stamp;out.ball_radius=weapon_surface_radius;
    out.balls.clear();out.boxes.clear();
    if(s.c.points) {out.balls.reserve(s.c.points->size());for(const auto& p:*s.c.points) out.balls.push_back(s.frame.position+fwd*p[0]+side_v*p[1]+up*p[2]);}
    const auto to_world=[&](Vec3 v) {return s.frame.position+fwd*v.x+side_v*v.y+up*v.z;};
    const auto dir=[&](Vec3 a) {return s.frame.basis[0]*(a.x*(s.reversed?-1.:1.))+s.frame.basis[1]*a.y+s.frame.basis[2]*a.z;};
    if(s.c.tight) {out.boxes.reserve(s.c.tight->size());
        for(const auto& b:*s.c.tight) out.boxes.push_back({to_world(b.centre),{dir(b.axes[0]),dir(b.axes[1]),dir(b.axes[2])},b.half*s.scale});}
    out.valid=!out.balls.empty();
    return out.valid;
}

// Only what is near a point (H1: the boxes by the hand, not ~2000 of them): the boxes (world) whose bounds touch the sphere (world_centre, radius) and the
// balls inside it grown by their radius. false: nothing published. `out` is reused. Cost: one grid query + a linear pass over the balls (< 3000).
inline bool weapon_collider_near(unsigned side,Vec3 world_centre,double radius,WeaponColliderWorld& out) {
    out.valid=false;if(side>1) return false;
    detail::ColliderSlot s;
    {auto& st=detail::collider_store();std::lock_guard<std::mutex> l(st.m);
     if(!st.slot[side].valid || std::chrono::steady_clock::now()-st.slot[side].at>std::chrono::milliseconds(250)) return false;
     s=st.slot[side];}
    const double sg=s.reversed?-1.:1.,sc=s.scale>1e-6?s.scale:1.;
    const Vec3 d=world_centre-s.frame.position;
    const Vec3 m{dot(d,s.frame.basis[0])*sg/sc,dot(d,s.frame.basis[1])/sc,dot(d,s.frame.basis[2])/sc};   // the centre in the model frame
    const double r=radius/sc;
    out.parts=s.c.parts;out.stamp=s.stamp;out.ball_radius=weapon_surface_radius;out.balls.clear();out.boxes.clear();
    const Vec3 fwd=s.frame.basis[0]*(sg*sc),sd=s.frame.basis[1]*sc,up=s.frame.basis[2]*sc;
    if(s.c.points) for(const auto& p:*s.c.points) {
        const double dx=p[0]-m.x,dy=p[1]-m.y,dz=p[2]-m.z,rr=r+weapon_surface_radius/sc;
        if(dx*dx+dy*dy+dz*dz<=rr*rr) out.balls.push_back(s.frame.position+fwd*p[0]+sd*p[1]+up*p[2]);
    }
    if(s.c.tight && s.c.grid) {
        thread_local std::vector<std::uint32_t> idx;s.c.grid->query(m-Vec3{r,r,r},m+Vec3{r,r,r},idx);
        const auto dir=[&](Vec3 a) {return s.frame.basis[0]*(a.x*sg)+s.frame.basis[1]*a.y+s.frame.basis[2]*a.z;};
        for(const auto i:idx) {const auto& b=(*s.c.tight)[i];
            out.boxes.push_back({s.frame.position+fwd*b.centre.x+sd*b.centre.y+up*b.centre.z,{dir(b.axes[0]),dir(b.axes[1]),dir(b.axes[2])},b.half*sc});}
    }
    out.valid=!out.balls.empty() || !out.boxes.empty();
    return out.valid;
}

// The base kind refined by the weapon entity's decl name (lower case): Emily's pistol and crossbow have meshes of their own.
inline const char* weapon_kind_refine(const char* kind,std::string_view decl_name) noexcept {
    const std::string_view k(kind?kind:"");
    const bool emily=decl_name.find("emily")!=std::string_view::npos;
    if(k=="pistol" && emily) return "emily_pistol";
    if(k=="crossbow" && emily) return "emily_crossbow";
    return kind?kind:"";
}

}  // namespace d2vr
