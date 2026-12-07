#pragma once
// v1649 (H1): a held weapon as a signed-distance GRID built from its tight boxes (weapon_parts.hpp: the base mesh's boxes plus every attached upgrade
// part's, ~6000 for a fully upgraded pistol, every mesh point inside a box, faces <= 6 mm off the mesh). The station profile of weapon_solid.hpp
// only knows the base mesh at 2 cm sections: a scope, a barrel, a crossbow mod or Emily's and DOTO's own meshes were not there for the hand. Here the
// hand's palm, forearm and finger guard query the real shape: field = trilinear interpolation of a 6 mm grid in the model frame (metres, scale 1),
// the gradient analytic (8 loads). Built once per composition on a background thread (about 100 ms for a full pistol); until it is ready the
// caller keeps the station solid. Beyond the grid (padded 10 cm) the field is the distance to the grid box plus its edge value: a lower bound.
// Pure: no engine access.
#include "tracked_pose.hpp"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <vector>

namespace d2vr {
struct SdfBox {Vec3 centre{};Vec3 axes[3]{};Vec3 half{};};   // model frame; axes orthonormal
struct WeaponSdfGrid {
    static constexpr double band=.018,pad=.10;
    Vec3 lo{};double cell{.006};int nx{},ny{},nz{};Vec3 bmin{},bmax{};std::vector<float> v;std::atomic<bool> ready{false};
    Vec3 centre_model{};double radius_model{};
    static double box_sd(const SdfBox& b,Vec3 p,Vec3* grad=nullptr) noexcept {
        const Vec3 d=p-b.centre;const double l[3]{dot(d,b.axes[0]),dot(d,b.axes[1]),dot(d,b.axes[2])},h[3]{b.half.x,b.half.y,b.half.z};
        double q[3];for(int i=0;i<3;++i) q[i]=std::abs(l[i])-h[i];
        const double o0=std::max(q[0],0.),o1=std::max(q[1],0.),o2=std::max(q[2],0.),out=std::sqrt(o0*o0+o1*o1+o2*o2);
        (void)grad;
        if(out>0) return out;
        return std::max({q[0],q[1],q[2]});
    }
    // Builds the grid (call once, any thread); sets ready last.
    void build(const std::vector<SdfBox>& boxes) {
        if(boxes.empty()) return;
        Vec3 mn{1e9,1e9,1e9},mx{-1e9,-1e9,-1e9};
        std::vector<Vec3> ext(boxes.size());
        for(std::size_t i=0;i<boxes.size();++i) {
            const auto& b=boxes[i];Vec3 e{};
            e.x=std::abs(b.axes[0].x)*b.half.x+std::abs(b.axes[1].x)*b.half.y+std::abs(b.axes[2].x)*b.half.z;
            e.y=std::abs(b.axes[0].y)*b.half.x+std::abs(b.axes[1].y)*b.half.y+std::abs(b.axes[2].y)*b.half.z;
            e.z=std::abs(b.axes[0].z)*b.half.x+std::abs(b.axes[1].z)*b.half.y+std::abs(b.axes[2].z)*b.half.z;
            ext[i]=e;
            mn={std::min(mn.x,b.centre.x-e.x),std::min(mn.y,b.centre.y-e.y),std::min(mn.z,b.centre.z-e.z)};
            mx={std::max(mx.x,b.centre.x+e.x),std::max(mx.y,b.centre.y+e.y),std::max(mx.z,b.centre.z+e.z)};
        }
        bmin=mn;bmax=mx;centre_model=(mn+mx)*.5;radius_model=length(mx-mn)*.5;
        lo=mn-Vec3{pad,pad,pad};const Vec3 hi=mx+Vec3{pad,pad,pad};
        double c=cell;
        for(;;) {nx=static_cast<int>(std::ceil((hi.x-lo.x)/c))+1;ny=static_cast<int>(std::ceil((hi.y-lo.y)/c))+1;nz=static_cast<int>(std::ceil((hi.z-lo.z)/c))+1;
            if(static_cast<std::int64_t>(nx)*ny*nz<=2500000) break;c*=1.25;}
        cell=c;
        const float far_v=1e3f;v.assign(static_cast<std::size_t>(nx)*ny*nz,far_v);
        const auto idx=[&](int i,int j,int k) {return (static_cast<std::size_t>(k)*ny+j)*nx+i;};
        for(std::size_t bi=0;bi<boxes.size();++bi) {   // the narrow band: every voxel within `band` of a box
            const auto& b=boxes[bi];const Vec3 e=ext[bi];
            const int i0=std::max(0,static_cast<int>(std::floor((b.centre.x-e.x-band-lo.x)/cell))),i1=std::min(nx-1,static_cast<int>(std::ceil((b.centre.x+e.x+band-lo.x)/cell)));
            const int j0=std::max(0,static_cast<int>(std::floor((b.centre.y-e.y-band-lo.y)/cell))),j1=std::min(ny-1,static_cast<int>(std::ceil((b.centre.y+e.y+band-lo.y)/cell)));
            const int k0=std::max(0,static_cast<int>(std::floor((b.centre.z-e.z-band-lo.z)/cell))),k1=std::min(nz-1,static_cast<int>(std::ceil((b.centre.z+e.z+band-lo.z)/cell)));
            for(int k=k0;k<=k1;++k) for(int j=j0;j<=j1;++j) for(int i=i0;i<=i1;++i) {
                const Vec3 p{lo.x+i*cell,lo.y+j*cell,lo.z+k*cell};const float sd=static_cast<float>(box_sd(b,p));
                float& dst=v[idx(i,j,k)];if(sd<dst) dst=sd;
            }
        }
        // outward: a two-sweep chamfer (3-4-5 weights) from every voxel that holds a value; inside voxels keep theirs
        const float w1=static_cast<float>(cell),w2=static_cast<float>(cell*1.4142),w3=static_cast<float>(cell*1.7321);
        const auto relax=[&](int i,int j,int k,int di,int dj,int dk,float w) {
            const int a=i+di,b=j+dj,c2=k+dk;if(a<0||b<0||c2<0||a>=nx||b>=ny||c2>=nz) return;
            const float nv=v[idx(a,b,c2)];if(nv<0 || nv>=far_v) return;
            float& d=v[idx(i,j,k)];if(d>=0 && nv+w<d) d=nv+w;
        };
        for(int k=0;k<nz;++k) for(int j=0;j<ny;++j) for(int i=0;i<nx;++i) {
            for(int dk=-1;dk<=0;++dk) for(int dj=-1;dj<=1;++dj) for(int di=-1;di<=1;++di) {
                if(dk==0 && (dj>0 || (dj==0 && di>=0))) continue;
                const int m=std::abs(di)+std::abs(dj)+std::abs(dk);relax(i,j,k,di,dj,dk,m==1?w1:m==2?w2:w3);
            }
        }
        for(int k=nz-1;k>=0;--k) for(int j=ny-1;j>=0;--j) for(int i=nx-1;i>=0;--i) {
            for(int dk=0;dk<=1;++dk) for(int dj=-1;dj<=1;++dj) for(int di=-1;di<=1;++di) {
                if(dk==0 && (dj<0 || (dj==0 && di<=0))) continue;
                const int m=std::abs(di)+std::abs(dj)+std::abs(dk);relax(i,j,k,di,dj,dk,m==1?w1:m==2?w2:w3);
            }
        }
        ready.store(true,std::memory_order_release);
    }
    bool is_ready() const noexcept {return ready.load(std::memory_order_acquire);}
    // The field (metres) at a model-frame point, its gradient (about unit) when asked.
    double eval(Vec3 p,Vec3* grad) const noexcept {
        const double gx=(p.x-lo.x)/cell,gy=(p.y-lo.y)/cell,gz=(p.z-lo.z)/cell;
        const double cx=std::clamp(gx,0.,nx-1.001),cy=std::clamp(gy,0.,ny-1.001),cz=std::clamp(gz,0.,nz-1.001);
        const int i=static_cast<int>(cx),j=static_cast<int>(cy),k=static_cast<int>(cz);
        const double fx=cx-i,fy=cy-j,fz=cz-k;
        const std::size_t b=(static_cast<std::size_t>(k)*ny+j)*nx+i,sy=nx,sz=static_cast<std::size_t>(nx)*ny;
        const double c000=v[b],c100=v[b+1],c010=v[b+sy],c110=v[b+sy+1],c001=v[b+sz],c101=v[b+sz+1],c011=v[b+sz+sy],c111=v[b+sz+sy+1];
        const double x00=c000+(c100-c000)*fx,x10=c010+(c110-c010)*fx,x01=c001+(c101-c001)*fx,x11=c011+(c111-c011)*fx;
        const double y0=x00+(x10-x00)*fy,y1=x01+(x11-x01)*fy,val=y0+(y1-y0)*fz;
        const double out_x=(gx<0?-gx:gx>nx-1?gx-(nx-1):0.)*cell,out_y=(gy<0?-gy:gy>ny-1?gy-(ny-1):0.)*cell,out_z=(gz<0?-gz:gz>nz-1?gz-(nz-1):0.)*cell;
        const double outside=std::sqrt(out_x*out_x+out_y*out_y+out_z*out_z);
        if(grad) {
            if(outside>0) {const Vec3 d{gx<0?-out_x:out_x,gy<0?-out_y:out_y,gz<0?-out_z:out_z};*grad=d*(1./outside);}
            else {
                const double dx=((c100-c000)*(1-fy)+(c110-c010)*fy)*(1-fz)+((c101-c001)*(1-fy)+(c111-c011)*fy)*fz;
                const double dy=((c010-c000)*(1-fx)+(c110-c100)*fx)*(1-fz)+((c011-c001)*(1-fx)+(c111-c101)*fx)*fz;
                const double dz=((c001-c000)*(1-fx)+(c101-c100)*fx)*(1-fy)+((c011-c010)*(1-fx)+(c111-c110)*fx)*fy;
                *grad=Vec3{dx,dy,dz}*(1./cell);
            }
        }
        return val+outside;
    }
};
}  // namespace d2vr
