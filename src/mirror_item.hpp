#pragma once
// v145817: an item fixed at `tag` in the left arm's joint frame, mirrored across the body's sagittal plane onto the right arm's joint
// frame. The plane is fitted to every left_/right_ bind joint pair (normal: mean left-minus-right direction, through the pairs' mid
// points). The item is symmetric across its own XZ plane, so its mirror image is x' = S x, y' = -S y, z' = S z.
// residual_mm: the worst pair's miss of that plane (how mirrored the skeletons are).
#include "body_ik.hpp"
#include <algorithm>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace d2vr::fullbody {
using body::Xf;
struct MirroredItem {Xf tag{};unsigned pairs{};double residual_mm{};};
inline std::optional<MirroredItem> mirror_item(const body::Skeleton& l,const body::Skeleton& r,const std::string& left_joint,const std::string& right_joint,const Xf& tag) {
    try {
        std::vector<std::pair<std::size_t,std::size_t>> pairs;
        for(std::size_t i=0;i<l.names.size() && i<l.bind.size();++i) {
            const auto& name=l.names[i];if(name.rfind("left_",0)!=0) continue;
            const std::string other="right_"+name.substr(5);
            for(std::size_t j=0;j<r.names.size() && j<r.bind.size();++j) if(r.names[j]==other) {
                if(length(l.bind[i].p-r.bind[j].p)>.02) pairs.push_back({i,j});
                break;}
        }
        if(pairs.size()<4) return {};
        Vec3 sum{};for(const auto& pr:pairs) sum=sum+unit(l.bind[pr.first].p-r.bind[pr.second].p);
        if(!(length(sum)>1e-6)) return {};
        const Vec3 n=unit(sum);double d0=0;
        for(const auto& pr:pairs) d0+=dot(n,(l.bind[pr.first].p+r.bind[pr.second].p)*.5);
        d0/=static_cast<double>(pairs.size());
        const auto mirror_p=[&](Vec3 p) {return p-n*(2*(dot(n,p)-d0));};const auto mirror_v=[&](Vec3 v) {return v-n*(2*dot(n,v));};
        MirroredItem out{};out.pairs=static_cast<unsigned>(pairs.size());
        for(const auto& pr:pairs) out.residual_mm=std::max(out.residual_mm,length(mirror_p(l.bind[pr.first].p)-r.bind[pr.second].p)*1000);
        const auto li=static_cast<std::size_t>(l.find(left_joint)),ri=static_cast<std::size_t>(r.find(right_joint));
        if(li>=l.bind.size() || ri>=r.bind.size()) return {};
        const Xf w=body::mul(l.bind[li],tag);
        const Vec3 x=mirror_v(rotated(w.q,{1,0,0})),y=mirror_v(rotated(w.q,{0,1,0}))*-1.,z=mirror_v(rotated(w.q,{0,0,1}));
        const Xf mirrored{body::from_axes(unit(x),unit(y),unit(z)),mirror_p(w.p)};
        out.tag=body::mul(body::inverse(r.bind[ri]),mirrored);
        if(!finite(out.tag.p)) return {};
        return out;
    } catch(...) {return {};}
}
} // namespace d2vr::fullbody
