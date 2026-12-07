// src/weapon_profile.hpp: the bead chain strung along a weapon's measured cross-sections stays on the weapon's real hull. A synthetic dagger
// (guard + tapered blade, convex) is built into a hull, fitted, and compared: no bead pokes out of the hull by more than 5 mm, every corner of
// the hull's sections is within 1 cm of a bead; the generated real profiles (weapon_profile_data.hpp) give a valid, in-order, 24-bead-or-less chain.
#include "../src/weapon_profile.hpp"
#include "../src/weapon_parts.hpp"
#include "../src/hull_contact.hpp"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <unordered_map>
using namespace d2vr;
#define CHECK(x) do{if(!(x)){std::printf("FAIL %d: %s\n",__LINE__,#x);std::exit(1);}}while(0)
using weapon_profile_data::Station;

// the worst bead poke outside the hull, and the worst section corner left uncovered by the beads (both metres)
static void fit(const std::vector<Station>& st,unsigned& beads_out,double& poke,double& uncovered,double min_radius) {
    std::vector<Vec3> cloud;
    for(const auto& s:st) for(int j=-1;j<=1;j+=2) for(int k=-1;k<=1;k+=2) cloud.push_back({s.x,s.y+j*s.hy,s.z+k*s.hz});
    const double inner0=st.front().x+.03,inner1=st.back().x-.03; // a flat end's corners are out of a sphere chain's reach by nature: coverage is judged between the ends
    const auto hull=build_hull(cloud,0);CHECK(hull && hull->solid);
    const WeaponProfile profile{st.data(),st.size()};unsigned count=0;
    const auto beads=weapon_profile_beads(profile,-9,min_radius,count);CHECK(count>=2 && count<=weapon_body_spheres);
    beads_out=count;poke=-1e9;uncovered=0;
    for(unsigned i=0;i<count;++i) {Vec3 n{};const double d=hull_distance_own(*hull,hull->to_own({beads[i].x,beads[i].y,beads[i].z}),n);poke=std::max(poke,d+beads[i].r);}
    for(const auto& p:cloud) {if(p.x<inner0 || p.x>inner1) continue;double best=1e9;
        for(unsigned i=0;i<count;++i) best=std::min(best,length(p-Vec3{beads[i].x,beads[i].y,beads[i].z})-beads[i].r);
        uncovered=std::max(uncovered,best);}
}
// 2026-12-06: the measured fit of every weapon and upgrade part mesh. artifacts/weapon-lab/<key>.f32 holds the mesh's own surface samples (3 mm lattice,
// float xyz, written by tools/weapon_profiles.py); the collider is the compiled-in ball set (centres in the headers, radius weapon_surface_radius):
// the worst mesh-to-collider gap = max over samples of (distance to the nearest centre - radius, floored at 0). The bar is 5 mm.
static std::vector<float> load_samples(const std::string& key) {
    std::ifstream f("artifacts/weapon-lab/"+key+".f32",std::ios::binary);std::vector<float> v;if(!f) return v;
    f.seekg(0,std::ios::end);const auto n=static_cast<std::size_t>(f.tellg())/4;f.seekg(0);v.resize(n);f.read(reinterpret_cast<char*>(v.data()),static_cast<std::streamsize>(n*4));return v;
}
struct BallGrid {
    std::unordered_map<std::uint64_t,std::vector<unsigned>> cell;const std::vector<std::array<float,3>>* pts{};
    static std::uint64_t key(int x,int y,int z) {return (static_cast<std::uint64_t>(x+4096)<<40)|(static_cast<std::uint64_t>(y+4096)<<20)|static_cast<std::uint64_t>(z+4096);}
    explicit BallGrid(const std::vector<std::array<float,3>>& p) : pts(&p) {
        for(unsigned i=0;i<p.size();++i) cell[key(int(std::floor(p[i][0]*100)),int(std::floor(p[i][1]*100)),int(std::floor(p[i][2]*100)))].push_back(i);
    }
    double nearest(const float* q) const {
        const int cx=int(std::floor(q[0]*100)),cy=int(std::floor(q[1]*100)),cz=int(std::floor(q[2]*100));double best=1e9;
        for(int r=1;r<=3 && best>.012;++r)   // rings of cells; 1 cm cells, so ring r finds everything within (r-1) cm
            for(int x=cx-r;x<=cx+r;++x) for(int y=cy-r;y<=cy+r;++y) for(int z=cz-r;z<=cz+r;++z) {
                const auto it=cell.find(key(x,y,z));if(it==cell.end()) continue;
                for(const unsigned i:it->second) {const auto& c=(*pts)[i];best=std::min(best,std::sqrt(double((c[0]-q[0])*(c[0]-q[0])+(c[1]-q[1])*(c[1]-q[1])+(c[2]-q[2])*(c[2]-q[2]))));}
            }
        return best;
    }
};
static double worst_gap(const std::vector<std::array<float,3>>& balls,const std::vector<float>& samples) {
    const BallGrid grid(balls);double worst=0;
    for(std::size_t i=0;i+2<samples.size();i+=3) worst=std::max(worst,grid.nearest(&samples[i])-weapon_surface_radius);
    return std::max(worst,0.);
}
static std::vector<std::array<float,3>> to_vec(const float (*s)[3],unsigned n) {std::vector<std::array<float,3>> v(n);for(unsigned i=0;i<n;++i) v[i]={s[i][0],s[i][1],s[i][2]};return v;}

// The tight boxes (weapon_box_data.hpp): miss = the worst distance from a mesh sample to its nearest box (0 inside); overshoot = the worst distance from the
// boxes' UNION surface (box-face lattice points, 3 mm, that no other box covers) to the mesh. Bars: miss <= 3 mm, overshoot <= 6 mm.
struct TightGap {double miss{},over{};unsigned n{};};
static TightGap tight_gap(const char* name,const std::vector<float>& samples) {
    TightGap g{};const auto* t=weapon_tight_find(name);if(!t) return g;g.n=t->n;const auto* b=t->box;
    const auto outside=[&](const weapon_profile_data::Box& x,double px,double py,double pz,double grow) {
        const double dx=std::max(std::abs(px-x.cx)-x.hx-grow,0.),dy=std::max(std::abs(py-x.cy)-x.hy-grow,0.),dz=std::max(std::abs(pz-x.cz)-x.hz-grow,0.);
        return std::sqrt(dx*dx+dy*dy+dz*dz);};
    for(std::size_t i=0;i+2<samples.size();i+=15) {   // every 5th sample
        double best=1e9;for(unsigned k=0;k<t->n && best>0;++k) best=std::min(best,outside(b[k],samples[i],samples[i+1],samples[i+2],0));
        g.miss=std::max(g.miss,best);
    }
    std::vector<std::array<float,3>> mesh(samples.size()/3);for(std::size_t i=0;i<mesh.size();++i) mesh[i]={samples[3*i],samples[3*i+1],samples[3*i+2]};
    const BallGrid grid(mesh);
    for(unsigned k=0;k<t->n;++k) {
        const double c[3]{b[k].cx,b[k].cy,b[k].cz},h[3]{b[k].hx,b[k].hy,b[k].hz};
        for(int ax=0;ax<3;++ax) for(int sg=-1;sg<=1;sg+=2) {
            const int u=(ax+1)%3,v=(ax+2)%3;const int nu=std::max(1,int(std::ceil(2*h[u]/.003))),nv=std::max(1,int(std::ceil(2*h[v]/.003)));
            for(int iu=0;iu<=nu;++iu) for(int iv=0;iv<=nv;++iv) {
                double p[3];p[ax]=c[ax]+sg*h[ax];const double eu=std::min(.0003,h[u]*.5),ev=std::min(.0003,h[v]*.5);   // inset 0.3 mm: float rounding must not make a shared edge look exposed
                p[u]=c[u]-h[u]+eu+(2*h[u]-2*eu)*iu/nu;p[v]=c[v]-h[v]+ev+(2*h[v]-2*ev)*iv/nv;
                bool covered=false;{double q[3]{p[0],p[1],p[2]};q[ax]+=sg*.0008;   // exposed iff the point just outside the face is in no box
                    for(unsigned o=0;o<t->n && !covered;++o) covered=o!=k && outside(b[o],q[0],q[1],q[2],0)<=.0002;}
                if(covered) continue;
                const float q[3]{float(p[0]),float(p[1]),float(p[2])};g.over=std::max(g.over,grid.nearest(q));
            }
        }
    }
    return g;
}

int main() {
    // a dagger: 8 x 5 cm guard, then a blade tapering from 2.5 x 1.8 cm to a 4 mm point over 30 cm (every section convex with the next: a tapered stack)
    std::vector<Station> dagger{{0.00f,0,0,.020f,.025f},{0.02f,0,0,.025f,.020f},{0.04f,0,0,.025f,.020f},{0.06f,0,0,.022f,.018f},{0.08f,0,0,.020f,.016f}};
    for(int i=0;i<=15;++i) {const float t=i/15.f,x=.10f+.30f*t;dagger.push_back({x,0,0,.018f*(1-t)+.004f*t,.025f*(1-t)+.004f*t});}
    // the taper stack is not convex across the guard (a notch from .025 to .018): hull it per part, the guard and the blade, as props' hulls are per piece
    for(int part=0;part<2;++part) {
        std::vector<Station> p(part?dagger.begin()+5:dagger.begin(),part?dagger.end():dagger.begin()+5);
        unsigned beads=0;double poke=0,uncovered=0;fit(p,beads,poke,uncovered,0.);
        std::printf("part %d: %u beads, worst poke %.2f mm, worst uncovered corner %.2f mm\n",part,beads,poke*1000,uncovered*1000);
        CHECK(poke<=.005);       // no bead outside the hull by more than 5 mm
        CHECK(uncovered<=.010);  // the hull's section corners within 1 cm of a bead
    }
    // the chain keeps its order and never exceeds the array, whatever the profile (a 24-bead cap, then evenly spaced with the guard kept)
    {const WeaponProfile p{dagger.data(),dagger.size()};unsigned n=0;const auto b=weapon_profile_beads(p,-9,.004,n);
     CHECK(n>=2 && n<=weapon_body_spheres);for(unsigned i=1;i<n;++i) CHECK(b[i].x>b[i-1].x);}
    // the generated profiles (tools/weapon_profiles.py): valid chains; the sword's tip is the .65 m blade the mod uses; the guard's bead is wide, the blade's small
    for(const char* kind:{"sword","pistol","crossbow"}) {
        const auto p=weapon_profile_for(kind);CHECK(p.valid());unsigned n=0;const auto b=weapon_profile_beads(p,kind[0]=='s'?.01:-9.,.012,n);
        CHECK(n>=2 && n<=weapon_body_spheres);for(unsigned i=0;i<n;++i) CHECK(b[i].r>0 && b[i].r<.12 && std::isfinite(b[i].x+b[i].y+b[i].z));
        std::printf("%s: %u beads, x %.3f..%.3f\n",kind,n,b[0].x,b[n-1].x);
    }
    {const auto p=weapon_profile_for("sword");CHECK(std::abs(weapon_profile_tip(p)-.65)<.01);unsigned n=0;const auto b=weapon_profile_beads(p,.01,.012,n);
     double guard=0,blade=1;for(unsigned i=0;i<n;++i) {if(b[i].x<.12) guard=std::max(guard,b[i].r);if(b[i].x>.3 && b[i].x<.5) blade=std::min(blade,b[i].r);}
     CHECK(guard>.04 && blade<.02);}
    {   // posed: the body follows the grip (x forward), reversed points it back down the hand
        const WorldTrackedPose grip{{1,2,3},{{{0,1,0},{-1,0,0},{0,0,1}}}};const auto p=weapon_profile_for("sword");
        const auto body=weapon_body_profile(grip,p,.01,.012,0.);CHECK(body.valid() && std::abs(body.tip.y-(2+.65))<.01 && std::abs(body.tip.x-1)<1e-9);
        const auto rev=weapon_body_profile(grip,p,.01,.012,0.,true);CHECK(rev.valid() && rev.tip.y<2);
    }
    {   // the REAL surface (weapon_surface_data.hpp): a box 2 mm off the blade's flat is not touched (the beads, 12 mm balls on a 9 mm blade, touch it);
        // 2 mm into the flat it is. Then the pistol's grip, which hangs below the barrel, touches a box under it.
        const WorldTrackedPose grip{{0,0,0},{{{1,0,0},{0,1,0},{0,0,1}}}};
        const auto body=weapon_body_profile(grip,weapon_profile_for("sword"),.01,.012,0.);CHECK(body.surface && body.surface_n>500);
        std::vector<ContactSphere> pts;weapon_surface_spheres(body.surface,body.surface_n,body.frame,body.scale,body.reversed,pts);CHECK(pts.size()==body.surface_n);
        double flat=0;for(const auto& q:pts) if(q.centre.x>.35 && q.centre.x<.45) flat=std::max(flat,q.centre.y);
        CHECK(flat>.003 && flat<.006);   // the blade's flat face, from the game mesh: 4.5 mm off its centre plane
        const auto box=[](Vec3 c) {rig::HeldShape s{};s.frame={c,{{{1,0,0},{0,1,0},{0,0,1}}}};s.half={.05,.05,.05};return s;};
        const double face=flat+weapon_surface_radius;
        ContactInput w;w.rigid=true;   // a weapon is solved rigid (no kinematic hand skin, hand_contact.hpp)
        CHECK(!hand_contact(pts,box({.4,face+.002+.05,0}),{0,1,0},{},1.,HandContactConfig{},w).touching);
        CHECK(hand_contact(body.proxies,box({.4,face+.002+.05,0}),{0,1,0},{},1.,HandContactConfig{},w).touching);
        CHECK(hand_contact(pts,box({.4,face-.002+.05,0}),{0,1,0},{},1.,HandContactConfig{},w).touching);
        const auto gun=weapon_body_profile(grip,weapon_profile_for("pistol"),-9.,.012,0.);CHECK(gun.surface && gun.surface_n>500);
        weapon_surface_spheres(gun.surface,gun.surface_n,gun.frame,gun.scale,false,pts);
        Vec3 low{0,0,1};for(const auto& q:pts) if(q.centre.z<low.z) low=q.centre;
        CHECK(low.z<-.06);   // the grip hangs below the barrel
        CHECK(hand_contact(pts,box({low.x,low.y,low.z-weapon_surface_radius-.05+.002}),{0,0,-1},{},1.,HandContactConfig{},w).touching);
        std::printf("surface: sword %u points, blade flat %.1f mm; pistol %u points, grip bottom z %.3f\n",body.surface_n,flat*1000,gun.surface_n,low.z);
    }
    {   // every weapon and part mesh: the worst mesh-to-collider gap against the dumped mesh samples
        double worst_all=0;unsigned measured=0;std::vector<std::pair<std::string,TightGap>> tight_rows;
        const char* bases[]={"sword","pistol","crossbow","emily_pistol","emily_crossbow","guard_sword","doto_assassinsword","doto_knife","doto_voltaic"};
        std::printf("%-30s %8s %7s %6s %9s\n","mesh","samples","balls","boxes","gap(mm)");
        for(const char* kind:bases) {
            const auto p=weapon_profile_for(kind);CHECK(p.valid() && p.surface && p.surface_n>100 && p.box_n==24 && p.box_less_n[0]==18 && p.box_less_n[1]==12 && p.box_less_n[2]==8);
            const auto samples=load_samples(kind);const auto balls=to_vec(p.surface,p.surface_n);
            if(samples.empty()) {std::printf("%-30s %8s %7u %6u   (no samples: run tools/weapon_profiles.py)\n",kind,"-",p.surface_n,p.box_n);continue;}
            const double g=worst_gap(balls,samples);worst_all=std::max(worst_all,g);++measured;
            std::printf("%-30s %8zu %7u %6u %9.2f\n",kind,samples.size()/3,p.surface_n,p.box_n,g*1000);CHECK(g<=.005);
            const auto tg=tight_gap(kind,samples);tight_rows.push_back({kind,tg});std::printf("  tight %u boxes miss %.2f over %.2f mm\n",tg.n,tg.miss*1000,tg.over*1000);CHECK(tg.n>0 && tg.miss<=.003 && tg.over<=.006);
        }
        for(const auto& part:weapon_part_data::parts) {
            CHECK(part.surface_n>10 && part.box_n>=1);
            const auto samples=load_samples(part.name);const auto balls=to_vec(part.surface,part.surface_n);
            if(samples.empty()) {std::printf("%-30s %8s %7u %6u   (no samples)\n",part.name,"-",part.surface_n,part.box_n);continue;}
            const double g=worst_gap(balls,samples);worst_all=std::max(worst_all,g);++measured;
            std::printf("%-30s %8zu %7u %6u %9.2f\n",part.name,samples.size()/3,part.surface_n,part.box_n,g*1000);CHECK(g<=.005);
            const auto tg=tight_gap(part.name,samples);tight_rows.push_back({part.name,tg});CHECK(tg.n>0 && tg.miss<=.003 && tg.over<=.006);
        }
        {unsigned most=0;double wm=0,wo=0;std::printf("tight boxes (miss<=3 mm, overshoot<=6 mm):\n");
         for(const auto& [n,g]:tight_rows) {most=std::max(most,g.n);wm=std::max(wm,g.miss);wo=std::max(wo,g.over);std::printf("  %-30s %5u boxes  miss %.2f mm  overshoot %.2f mm\n",n.c_str(),g.n,g.miss*1000,g.over*1000);}
         std::printf("tight boxes: max %u per mesh, worst miss %.2f mm, worst overshoot %.2f mm\n",most,wm*1000,wo*1000);CHECK(most==weapon_box_data::tight_max);}
        std::printf("worst mesh-to-collider gap over %u meshes: %.2f mm (bar 5 mm)\n",measured,worst_all*1000);
        CHECK(measured==0 || worst_all<=.005);
        // the composed collider: a part posed by a non-identity local frame keeps its gap (the transform path the runtime uses), and the upgrade map resolves the decl names
        const auto* acc=weapon_part_find("gun_player_snipe");CHECK(acc);
        const double a=.7,ca=std::cos(a),sa=std::sin(a);   // 40 degrees about z, 3 cm shifted
        const WeaponPartPlace place{acc,{{.03,-.01,.02},{{{ca,sa,0},{-sa,ca,0},{0,0,1}}}}};
        const auto comp=weapon_compose(weapon_profile_for("pistol"),&place,1);
        CHECK(comp.parts==1 && comp.surface_n()==weapon_profile_for("pistol").surface_n+acc->surface_n && comp.box_n>=3+8 && comp.box_n<=24);
        const auto s_acc=load_samples("gun_player_snipe");
        if(!s_acc.empty()) {
            std::vector<float> moved(s_acc.size());
            for(std::size_t i=0;i+2<s_acc.size();i+=3) {const Vec3 w=place.local.position+place.local.basis[0]*s_acc[i]+place.local.basis[1]*s_acc[i+1]+place.local.basis[2]*s_acc[i+2];moved[i]=float(w.x);moved[i+1]=float(w.y);moved[i+2]=float(w.z);}
            const double g=worst_gap(to_vec(comp.surface(),comp.surface_n()),moved);std::printf("composed pistol + snipe scope posed (40 deg, 3 cm): scope gap %.2f mm\n",g*1000);CHECK(g<=.005);
        }
        const auto m=weapon_upgrade_parts("components/characters/player/base/attributes/gun_accuracy_2_Emily.equipmentupgrade");
        CHECK(m[0] && m[1] && std::string(m[0]->name)=="gun_emily_accuracy_lvl1" && std::string(m[1]->name)=="gun_emily_accuracy_lvl2");
        CHECK(!weapon_upgrade_parts("gun_bullet_storage_1")[0] && !weapon_upgrade_parts("")[1]);
        CHECK(std::string(weapon_kind_refine("pistol","models/weapons/gun_player/ply_gun_emily"))=="emily_pistol" && std::string(weapon_kind_refine("sword","emily"))=="sword");
        // a crossbow with every box budget: the base's boxes shrink to leave room for the parts'
        const WeaponPartPlace ps[]={{weapon_part_find("crossbow_corvo_range"),{{0,0,0},{{{1,0,0},{0,1,0},{0,0,1}}}}},{weapon_part_find("crossbow_corvo_firelock"),{{0,0,0},{{{1,0,0},{0,1,0},{0,0,1}}}}},{weapon_part_find("crossbow_corvo_nailgun"),{{0,0,0},{{{1,0,0},{0,1,0},{0,0,1}}}}}};
        const auto cc=weapon_compose(weapon_profile_for("crossbow"),ps,3);CHECK(cc.parts==3 && cc.box_n<=24 && cc.box_n>=3*3+8);
        // the world collider: published at a known frame, read back transformed (translation + a 90 degree turn about z), stale after 250 ms is not tested here
        {const auto sw=weapon_compose(weapon_profile_for("sword"),nullptr,0);CHECK(sw.tight && sw.tight->size()>100);
         const WorldTrackedPose f{{1,2,3},{{{0,1,0},{-1,0,0},{0,0,1}}}};weapon_collider_publish(0,sw,f,1.,false,7);
         WeaponColliderWorld w;CHECK(weapon_collider_world(0,w) && w.valid && w.stamp==7 && w.balls.size()==sw.surface_n() && w.boxes.size()==sw.tight->size() && !weapon_collider_world(1,w));
         weapon_collider_world(0,w);const auto& p0=(*sw.points)[0];const Vec3 e=f.position+f.basis[0]*p0[0]+f.basis[1]*p0[1]+f.basis[2]*p0[2];CHECK(length(w.balls[0]-e)<1e-5);
         const auto& b0=sw.tight->front();CHECK(length(w.boxes[0].centre-(f.position+f.basis[0]*b0.centre.x+f.basis[1]*b0.centre.y+f.basis[2]*b0.centre.z))<1e-5);
         weapon_collider_clear(0);CHECK(!weapon_collider_world(0,w));}
        {const auto sw=weapon_compose(weapon_profile_for("sword"),nullptr,0);CHECK(sw.tight && sw.tight->size()>100);   // the world collider: published at a known frame, read back transformed
         const WorldTrackedPose f{{1,2,3},{{{0,1,0},{-1,0,0},{0,0,1}}}};weapon_collider_publish(0,sw,f,1.,false,7);
         WeaponColliderWorld w;CHECK(weapon_collider_world(0,w) && w.valid && w.stamp==7 && w.balls.size()==sw.surface_n() && w.boxes.size()==sw.tight->size() && !weapon_collider_world(1,w));
         const auto& p0=(*sw.points)[0];const Vec3 e=f.position+f.basis[0]*p0[0]+f.basis[1]*p0[1]+f.basis[2]*p0[2];CHECK(length(w.balls[0]-e)<1e-5);
         const auto& b0=sw.tight->front();CHECK(length(w.boxes[0].centre-(f.position+f.basis[0]*b0.centre.x+f.basis[1]*b0.centre.y+f.basis[2]*b0.centre.z))<1e-5);
         weapon_collider_clear(0);CHECK(!weapon_collider_world(0,w));}
        {   // the box grid: every box whose bounds touch the region is returned (vs brute force), and weapon_collider_near = weapon_collider_world filtered
            const auto cb=weapon_compose(weapon_profile_for("crossbow"),nullptr,0);CHECK(cb.grid && cb.tight);
            unsigned misses=0,queries=0;std::vector<std::uint32_t> got;
            for(int q=0;q<400;++q) {
                const Vec3 c{-.1+.45*((q*37)%100)/100.,-.17+.34*((q*53)%100)/100.,-.12+.22*((q*71)%100)/100.};const double r=.01+.05*((q*19)%10)/10.;
                cb.grid->query(c-Vec3{r,r,r},c+Vec3{r,r,r},got);++queries;
                for(std::size_t i=0;i<cb.tight->size();++i) {
                    const auto& b=(*cb.tight)[i];const Vec3 d=b.centre-c;   // axis-aligned boxes here: exact test
                    const bool touch=std::abs(d.x)<=b.half.x+r && std::abs(d.y)<=b.half.y+r && std::abs(d.z)<=b.half.z+r;
                    if(touch && !std::binary_search(got.begin(),got.end(),static_cast<std::uint32_t>(i))) ++misses;
                }
            }
            std::printf("box grid: %u queries, %u missed boxes, last query returned %zu of %zu%s",queries,misses,got.size(),cb.tight->size(),"\n");CHECK(misses==0);
            const WorldTrackedPose f{{.5,-.2,1.},{{{0,1,0},{-1,0,0},{0,0,1}}}};weapon_collider_publish(1,cb,f,1.,false,9);
            const Vec3 hand=f.position+f.basis[0]*.1+f.basis[2]*.02;WeaponColliderWorld all,near;
            CHECK(weapon_collider_world(1,all) && weapon_collider_near(1,hand,.05,near));
            unsigned want=0;for(const auto& b:all.boxes) {const Vec3 d=b.centre-hand;const double ex=std::abs(b.axes[0].x)*b.half.x+std::abs(b.axes[1].x)*b.half.y+std::abs(b.axes[2].x)*b.half.z,
                ey=std::abs(b.axes[0].y)*b.half.x+std::abs(b.axes[1].y)*b.half.y+std::abs(b.axes[2].y)*b.half.z,ez=std::abs(b.axes[0].z)*b.half.x+std::abs(b.axes[1].z)*b.half.y+std::abs(b.axes[2].z)*b.half.z;
                if(std::abs(d.x)<=ex+.05 && std::abs(d.y)<=ey+.05 && std::abs(d.z)<=ez+.05) ++want;}
            std::printf("collider near a hand (5 cm): %zu of %zu boxes, %zu of %zu balls (aabb-touching boxes %u)%s",near.boxes.size(),all.boxes.size(),near.balls.size(),all.balls.size(),want,"\n");
            CHECK(near.boxes.size()>=want && near.boxes.size()<all.boxes.size()/2 && !near.balls.empty() && near.balls.size()<all.balls.size()/2);
            weapon_collider_clear(1);
        }
        {   // the Voltaic runs along y: its bead chain follows that axis (stations along x gave 5 beads in a row across the gun's width)
            const auto vp=weapon_profile_for("doto_voltaic");CHECK(vp.axis==1);unsigned n=0;const auto beads=weapon_profile_beads(vp,-1e9,.012,n);
            double y0=1e9,y1=-1e9;for(unsigned i=0;i<n;++i) {y0=std::min(y0,beads[i].y-beads[i].r);y1=std::max(y1,beads[i].y+beads[i].r);}
            std::printf("voltaic bead chain: %u beads, y %.3f..%.3f (mesh y +-0.13)%s",n,y0,y1,"\n");CHECK(n>=4 && y0<-.10 && y1>.10);
        }
        std::printf("crossbow + 3 parts: %u boxes, %u points\n",cc.box_n,cc.surface_n());
    }
    std::printf("weapon_hull_fit_check: ok\n");
    return 0;
}
