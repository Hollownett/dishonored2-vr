#pragma once
// A hand's or weapon's sphere against a prop's REAL shape (user 2026-12-05: "weapons collide with the exact physical shape of props"):
// signed distance and outward normal of a world point to the convex hull a NativeRigidBody carries (prop_hull.hpp PropShape::whole, the
// game's Havok hull or its render mesh's hull), instead of the cylinder/box fitted to the render bounds (hand_contact.hpp prop_shape).
// ConvexHull::distance is exact inside and over a face, but short of the true distance near an edge or corner (the largest plane distance);
// a sphere grazing a bottle's shoulder wants the true one, so outside a face's footprint the closest point comes from the hull's own faces
// (triangulated once per hull, cached). Surface = hull grown by its convex radius. Not solid (a point or a segment): the capsule.
// Pure apart from the cache (mutex-guarded); build/no-hull-contact keeps the old shapes (dxgi_probe.cpp).
#include "prop_hull.hpp"
#include <map>
#include <mutex>

namespace d2vr {

namespace hull_contact_detail {
struct Tri {Vec3 a,b,c;};
// Closest point of a triangle to p (Ericson, Real-Time Collision Detection 5.1.5).
inline Vec3 closest_on_triangle(Vec3 p,const Tri& t) noexcept {
    const Vec3 ab=t.b-t.a,ac=t.c-t.a,ap=p-t.a;
    const double d1=dot(ab,ap),d2=dot(ac,ap);if(d1<=0 && d2<=0) return t.a;
    const Vec3 bp=p-t.b;const double d3=dot(ab,bp),d4=dot(ac,bp);if(d3>=0 && d4<=d3) return t.b;
    const double vc=d1*d4-d3*d2;if(vc<=0 && d1>=0 && d3<=0) return t.a+ab*(d1/(d1-d3));
    const Vec3 cp=p-t.c;const double d5=dot(ab,cp),d6=dot(ac,cp);if(d6>=0 && d5<=d6) return t.c;
    const double vb=d5*d2-d1*d6;if(vb<=0 && d2>=0 && d6<=0) return t.a+ac*(d2/(d2-d6));
    const double va=d3*d6-d5*d4;if(va<=0 && (d4-d3)>=0 && (d5-d6)>=0) return t.b+(t.c-t.b)*((d4-d3)/((d4-d3)+(d5-d6)));
    const double denom=1/(va+vb+vc);return t.a+ab*(vb*denom)+ac*(vc*denom);
}
// The hull's faces as triangles (own frame): per plane, the vertices on it ordered round their centroid, fanned from the centroid.
inline std::vector<Tri> triangulate(const ConvexHull& h) {
    std::vector<Tri> out;const double eps=2e-5+1e-4*h.half.x;
    for(const auto& pl:h.planes) {
        const Vec3 n{pl[0],pl[1],pl[2]};std::vector<Vec3> on;
        for(const auto& v:h.vertices) if(std::abs(dot(n,v)-pl[3])<=eps && std::none_of(on.begin(),on.end(),[&](Vec3 u) {return length(u-v)<1e-7;})) on.push_back(v);
        if(on.size()<3) continue;
        Vec3 c{};for(const auto& v:on) c=c+v;c=c*(1./on.size());
        Vec3 u=on[0]-c;u=u-n*dot(u,n);const double ul=length(u);if(ul<1e-12) continue;u=u*(1/ul);const Vec3 w=cross(n,u);
        std::sort(on.begin(),on.end(),[&](Vec3 a,Vec3 b) {return std::atan2(dot(a-c,w),dot(a-c,u))<std::atan2(dot(b-c,w),dot(b-c,u));});
        for(std::size_t i=0;i<on.size();++i) out.push_back({c,on[i],on[(i+1)%on.size()]});
    }
    return out;
}
inline const std::vector<Tri>& faces(const ConvexHull& h) {
    static std::mutex mutex;static std::map<const ConvexHull*,std::vector<Tri>> cache; // ponytail: keyed by the hull's address (prop_hull's cache never frees); a hull rebuilt elsewhere re-triangulates once
    std::lock_guard<std::mutex> l(mutex);
    auto it=cache.find(&h);
    if(it==cache.end()) it=cache.insert_or_assign(&h,triangulate(h)).first; // empty (degenerate) results stay cached: no per-frame rebuild
    return it->second;
}
}  // namespace hull_contact_detail

// The own-frame signed distance and outward unit normal of the hull surface at q (negative inside).
inline double hull_distance_own(const ConvexHull& h,Vec3 q,Vec3& normal) {
    normal={};
    if(!h.solid) {
        const Vec3 ab=h.b-h.a;const double l2=dot(ab,ab),t=l2>1e-12?std::clamp(dot(q-h.a,ab)/l2,0.,1.):0.;
        const Vec3 d=q-(h.a+ab*t);const double l=length(d);if(l>1e-9) normal=d*(1/l);
        return l-h.radius;
    }
    double m=-1e300;std::size_t best=0;
    for(std::size_t i=0;i<h.planes.size();++i) {const auto& p=h.planes[i];const double s=p[0]*q.x+p[1]*q.y+p[2]*q.z-p[3];if(s>m) {m=s;best=i;}}
    if(h.planes.empty()) return 1e9;
    const Vec3 fn{h.planes[best][0],h.planes[best][1],h.planes[best][2]};
    if(m<=0) {normal=fn;return m-h.radius;}                               // inside: the nearest face
    const Vec3 foot=q-fn*m;                                               // over the face's own footprint: the plane distance is the distance
    bool inside=true;for(const auto& p:h.planes) if(p[0]*foot.x+p[1]*foot.y+p[2]*foot.z-p[3]>1e-6) {inside=false;break;}
    if(inside) {normal=fn;return m-h.radius;}
    Vec3 closest=foot;double least=1e300;                                  // beyond an edge or a corner: the nearest point of the faces
    for(const auto& t:hull_contact_detail::faces(h)) {const Vec3 c=hull_contact_detail::closest_on_triangle(q,t);const double d=length(q-c);if(d<least) {least=d;closest=c;}}
    if(least>1e299) {normal=fn;return m-h.radius;}
    if(least>1e-9) normal=(q-closest)*(1/least);else normal=fn;
    return least-h.radius;
}

// A prop's real shape at its pose, for hand_contact.hpp (ContactInput::hull).
struct HullQuery {
    const PropShape* shape{};WorldTrackedPose pose{};
    // The world point's signed distance to the surface and, in `normal`, the outward world unit normal.
    double distance(Vec3 world,Vec3& normal) const {
        const auto& w=shape->whole;const Vec3 d=world-pose.position;
        const Vec3 body{dot(d,pose.basis[0]),dot(d,pose.basis[1]),dot(d,pose.basis[2])};
        Vec3 own{};const double dist=hull_distance_own(w,w.to_own(body),own);
        const Vec3 nb=w.axes[0]*own.x+w.axes[1]*own.y+w.axes[2]*own.z;
        normal=pose.basis[0]*nb.x+pose.basis[1]*nb.y+pose.basis[2]*nb.z;
        return dist;
    }
    // How far the surface reaches from the world point `from` (a bound: the own box's half diagonal from its centre). The contact's cull uses it: the
    // fitted shape's reach is short of a box's corners (a cube fitted as a 6 cm ball: a finger on its corner 10 cm out was never tested).
    double reach(Vec3 from) const {
        const auto& w=shape->whole;const Vec3 c=pose.position+pose.basis[0]*w.centre.x+pose.basis[1]*w.centre.y+pose.basis[2]*w.centre.z;
        return length(c-from)+length(w.half);
    }
};

}  // namespace d2vr
