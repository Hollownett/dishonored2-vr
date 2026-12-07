// Lab for src/hand_compound.hpp (compound hand body, phase 1): the byte layouts against docs/native-hand-body-re.md "Compound hand body",
// the hand and weapon children, the frame maths the native read-back uses, the angular / PlayerLink drive, and the filter rules.
#include "hand_compound.hpp"
#include "weapon_surface_data.hpp"
#include <iterator>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
using namespace d2vr;
using namespace d2vr::hand_compound;
#define CHECK(x) do{if(!(x)){std::printf("FAIL %d: %s\n",__LINE__,#x);std::exit(1);}}while(0)
namespace {
std::uint32_t u32(const std::byte* p,std::size_t at) {std::uint32_t v;std::memcpy(&v,p+at,4);return v;}
float f32(const std::byte* p,std::size_t at) {float v;std::memcpy(&v,p+at,4);return v;}
std::uint64_t u64(const std::byte* p,std::size_t at) {std::uint64_t v;std::memcpy(&v,p+at,8);return v;}
Vec3 rot(Vec3 v,Vec3 axis,double a) {double c=std::cos(a),s=std::sin(a);return v*c+cross(axis,v)*s+axis*(dot(axis,v)*(1-c));}
std::array<Vec3,3> rotated(std::array<Vec3,3> b,Vec3 axis,double a) {for(auto& x:b) x=rot(x,axis,a);return b;}
WorldTrackedPose pose(Vec3 p,std::array<Vec3,3> b={{{1,0,0},{0,1,0},{0,0,1}}}) {WorldTrackedPose w;w.position=p;w.basis=b;return w;}
constexpr std::uint32_t R1Recipe_filter_for_lab=hand_body::hand_filter_word(false);   // R1Recipe::filter (hand_body.hpp), 0x000885e4
}
int main() {
    const std::array<Vec3,3> I{{{1,0,0},{0,1,0},{0,0,1}}};
    {   // hknpShapeInstance: 0x806f70 defaults + 0xc96b60 flags
        alignas(16) std::byte b[instance_size];
        const void* shape=reinterpret_cast<const void*>(std::uintptr_t{0x123456789a0});
        write_instance(b,I,{0,0,0},shape);
        CHECK(f32(b,0)==1 && f32(b,4)==0 && f32(b,8)==0 && u32(b,0x0c)==0x3f000040u);
        CHECK(f32(b,0x10)==0 && f32(b,0x14)==1 && f32(b,0x18)==0 && u32(b,0x1c)==0);
        CHECK(f32(b,0x20)==0 && f32(b,0x24)==0 && f32(b,0x28)==1 && u32(b,0x2c)==0);
        CHECK(f32(b,0x30)==0 && f32(b,0x34)==0 && f32(b,0x38)==0 && u32(b,0x3c)==0x3f800000u);
        for(int k=0;k<4;++k) CHECK(f32(b,0x40+4*k)==1);
        CHECK(u64(b,0x50)==0x123456789a0ull && u32(b,0x58)==0xffffffffu);
        for(std::size_t k=0x5c;k<0x80;++k) CHECK(b[k]==std::byte{0});   // +0x60 == 0: a live instance
        write_instance(b,I,{0,0,.01},shape);CHECK(u32(b,0x0c)==0x3f000042u && f32(b,0x38)==.01f);
        write_instance(b,rotated(I,{0,0,1},1.5707963),{0,0,0},shape);CHECK(u32(b,0x0c)==0x3f000044u);
        write_instance(b,rotated(I,{0,0,1},1.5707963),{.1,0,0},shape);CHECK(u32(b,0x0c)==0x3f000046u);
        write_instance(b,rotated(I,{0,0,1},.0005),{0,0,0},shape);CHECK(u32(b,0x0c)==0x3f000040u);   // within 0xae11a0's 0.001: identity
        write_instance(b,rotated(I,{0,0,1},.002),{0,0,0},shape);CHECK(u32(b,0x0c)==0x3f000044u);
    }
    {   // hknpCompoundShapeCinfo (0xc96dc0) and hknpMassConfig
        alignas(16) std::byte c[compound_cinfo_size];alignas(16) std::byte m[0x10]{};
        const void* inst=reinterpret_cast<const void*>(std::uintptr_t{0x1000});
        write_mass_config(m,1.8,1.5);
        write_compound_cinfo(c,inst,7,m);
        CHECK(u64(c,0)==0x1000 && u32(c,8)==7 && u32(c,0xc)==0 && u64(c,0x10)==0 && u64(c,0x18)==reinterpret_cast<std::uintptr_t>(m) && u64(c,0x20)==0);
        CHECK(u32(m,0)==2 && f32(m,4)==1.5f && f32(m,8)==1.8f);
    }
    {   // the hand: palm box, 4 fingers, thumb, forearm; the left mirrors the right across y
        const auto r=hand_children(1),l=hand_children(0);
        CHECK(r.n==7 && l.n==7 && r.c[0].kind==Child::box);
        CHECK(std::fabs(r.c[0].half.x*2-.10)<1e-9 && std::fabs(r.c[0].half.y*2-.03)<1e-9 && std::fabs(r.c[0].half.z*2-.09)<1e-9);
        for(unsigned i=1;i<7;++i) CHECK(r.c[i].kind==Child::capsule && r.c[i].radius>.005 && r.c[i].radius<.04);
        CHECK(r.c[5].a.y>0 && l.c[5].a.y<0 && std::fabs(r.c[5].b.y+l.c[5].b.y)<1e-12);   // thumb on the palm side of each hand
        const double forearm=length(r.c[6].b-r.c[6].a);CHECK(forearm>.2 && forearm<.3);
        double vol=r.c[0].half.x*r.c[0].half.y*r.c[0].half.z*8;
        for(unsigned i=1;i<7;++i) {const double rr=r.c[i].radius;vol+=3.14159265*rr*rr*length(r.c[i].b-r.c[i].a)+4./3*3.14159265*rr*rr*rr;}
        CHECK(vol>5e-4 && vol<2e-3);   // ~1.4 litres: 1.8 kg at ~1300 kg/m^3, a believable forearm and hand
    }
    {   // weapons: bounded boxes covering every station's slab
        struct W {const weapon_profile_data::Station* st;std::size_t n;};
        const W ws[]{{weapon_profile_data::sword,std::size(weapon_profile_data::sword)},{weapon_profile_data::pistol,std::size(weapon_profile_data::pistol)},
                     {weapon_profile_data::crossbow,std::size(weapon_profile_data::crossbow)}};
        for(const auto& w:ws) for(unsigned max:{1u,3u,6u}) {
            const auto b=weapon_children(w.st,w.n,max);
            CHECK(b.n>=1 && b.n<=max);
            double box_vol=0,own=0;
            for(unsigned i=0;i<b.n;++i) {CHECK(b.c[i].kind==Child::box && b.c[i].convex_radius>0 && b.c[i].convex_radius<=b.c[i].half.y);box_vol+=8*b.c[i].half.x*b.c[i].half.y*b.c[i].half.z;}
            for(std::size_t k=0;k<w.n;++k) {
                own+=4*w.st[k].hy*w.st[k].hz*.02;
                bool covered=false;
                for(unsigned i=0;i<b.n && !covered;++i) {
                    const auto& c=b.c[i];
                    covered=std::fabs(w.st[k].x-c.centre.x)<=c.half.x+1e-6 && std::fabs(w.st[k].y-c.centre.y)+w.st[k].hy<=c.half.y+1e-5 &&
                            std::fabs(w.st[k].z-c.centre.z)+w.st[k].hz<=c.half.z+1e-5;
                }
                CHECK(covered);
            }
            CHECK(box_vol>=own*.999);
            if(max==6) CHECK(box_vol<own*3);   // six boxes stay close to the mesh (the sword: guard and blade apart)
        }
        const auto sw=weapon_children(weapon_profile_data::sword,std::size(weapon_profile_data::sword),6,.12);   // hilt stations left to the hand
        CHECK(sw.n>=1);for(unsigned i=0;i<sw.n;++i) CHECK(sw.c[i].centre.x-sw.c[i].half.x>=.11-1e-9);
        CHECK(weapon_children(nullptr,3,6).n==0 && weapon_children(weapon_profile_data::sword,3,0).n==0 && weapon_children(weapon_profile_data::sword,3,6,1,3.).n==0);
        // into the hand frame: model x along the hand's -z (a pistol held pointing down), origin 5 cm forward
        // v1645: the fitted boxes fit next to the hand, cover the mesh surface, and the crossbow's bow is no longer a 10 cm plate
        const unsigned held_max=max_children-hand_children(1).n;
        using B=weapon_profile_data::Box;
        struct Fit {const B* b;unsigned n;const float (*surf)[3];unsigned sn;};
        const auto fit=[](const B* b,std::size_t n,const float (*s)[3],std::size_t sn) {return Fit{b,static_cast<unsigned>(n),s,static_cast<unsigned>(sn)};};
        namespace pd=weapon_profile_data;namespace sd=weapon_surface_data;
        for(const auto& f:{fit(pd::sword_boxes,std::size(pd::sword_boxes),sd::sword,std::size(sd::sword)),fit(pd::pistol_boxes,std::size(pd::pistol_boxes),sd::pistol,std::size(sd::pistol)),
                           fit(pd::crossbow_boxes,std::size(pd::crossbow_boxes),sd::crossbow,std::size(sd::crossbow)),fit(pd::doto_knife_boxes,std::size(pd::doto_knife_boxes),nullptr,0),
                           fit(pd::doto_assassinsword_boxes,std::size(pd::doto_assassinsword_boxes),nullptr,0)}) {
            CHECK(f.n>=2 && f.n<=held_max);
            const auto c=weapon_box_children(f.b,f.n,held_max);CHECK(c.n==f.n);
            for(unsigned i=0;i<c.n;++i) CHECK(c.c[i].kind==Child::box && c.c[i].half.x>=.002 && c.c[i].convex_radius<=c.c[i].half.y*.5+1e-12);
            for(unsigned i=0;i<f.sn;++i) {   // surface cell means: inside some box (6 mm: a cell's mean may sit between two boxes)
                double best=1e9;
                for(unsigned j=0;j<f.n;++j) {const auto& b=f.b[j];
                    const double dx=std::max(0.,std::abs(double(f.surf[i][0])-b.cx)-b.hx),dy=std::max(0.,std::abs(double(f.surf[i][1])-b.cy)-b.hy),dz=std::max(0.,std::abs(double(f.surf[i][2])-b.cz)-b.hz);
                    best=std::min(best,std::sqrt(dx*dx+dy*dy+dz*dz));}
                CHECK(best<.006);
            }
            CHECK(weapon_box_children(f.b,f.n,f.n-1).n==0 && weapon_box_children(f.b,f.n,held_max,3.).n==0);
        }
        {double vb=0,vs=0;for(const auto& b:pd::crossbow_boxes) vb+=8*b.hx*b.hy*b.hz;
         const auto st=weapon_children(pd::crossbow,std::size(pd::crossbow),6);for(unsigned i=0;i<st.n;++i) vs+=8*st.c[i].half.x*st.c[i].half.y*st.c[i].half.z;
         CHECK(vb<.5*vs);}
        const auto pist=weapon_children(weapon_profile_data::pistol,std::size(weapon_profile_data::pistol),4);
        const std::array<Vec3,3> ax{{{0,0,-1},{0,1,0},{1,0,0}}};
        const auto h=children_in_hand(pist,ax,{.05,0,0});
        CHECK(h.n==pist.n);
        for(unsigned i=0;i<h.n;++i) {
            CHECK(length(h.c[i].centre-(Vec3{.05,0,0}+Vec3{pist.c[i].centre.z,pist.c[i].centre.y,-pist.c[i].centre.x}))<1e-9);
            CHECK(length(h.c[i].axes[0]-ax[0])<1e-12 && length(h.c[i].half-pist.c[i].half)<1e-12);
        }
    }
    {   // frames: quat_from_basis is the rotation whose columns are the basis (0xaa0390); rotate(q, local) undoes 0xc85dc0's local store
        std::srand(7);
        for(int k=0;k<200;++k) {
            const Vec3 axis=unit({std::rand()/(double)RAND_MAX-.5,std::rand()/(double)RAND_MAX-.5,std::rand()/(double)RAND_MAX-.5+1e-3});
            const double a=(std::rand()/(double)RAND_MAX)*6.2831853-3.14159265;
            const auto b=rotated(I,axis,a);const auto q=quat_from_basis(b);
            for(int i=0;i<3;++i) CHECK(length(rotate(q,I[static_cast<size_t>(i)])-b[static_cast<size_t>(i)])<1e-9);
            const Vec3 w{1.5,-2,.25};const Quat conj{-q.x,-q.y,-q.z,q.w};
            CHECK(length(rotate(q,rotate(conj,w))-w)<1e-9);
        }
        CHECK(length(com_velocity(origin_velocity({1,2,3},{0,0,4},{.1,0,0}),{0,0,4},{.1,0,0})-Vec3{1,2,3})<1e-12);
        CHECK(length(com_velocity({0,0,0},{0,0,4},{.1,0,0})-Vec3{0,.4,0})<1e-12);   // a spin about the origin moves the offset COM
    }
    {   // angular drive: converges, never overshoots, respects the spin and torque caps, at any frame rate
        for(double dt:{1./90,1./45,1./30,1./144}) for(double deg:{20.,90.,170.}) {
            DriveConfig c;
            const Vec3 axis=unit({.3,-.5,.8});
            auto body=pose({0,0,0});const auto target=pose({0,0,0},rotated(I,axis,deg*3.14159265/180));
            Vec3 w{};double prev=1e9;bool converged=false;double t=0;
            for(int i=0;i<static_cast<int>(1.5/dt);++i) {
                const auto o=angular_step(target,body,w,dt,c);CHECK(o.valid);
                CHECK(length(o.angular)<=c.max_spin+1e-9);
                CHECK(length(o.angular-w)<=c.max_torque/c.inertia*dt+1e-9);
                const Vec3 err=hand_servo_detail::rotation_error(body,target);
                CHECK(length(err)<=prev+1e-9);                       // monotone: no overshoot, no wobble
                if(length(err)>1e-6) CHECK(dot(err,axis)>-1e-9);     // never past the target (the error never flips)
                prev=length(err);
                w=o.angular;body.basis=rotated(body.basis,length(w)>0?unit(w):Vec3{0,0,1},length(w)*dt);
                t+=dt;
                if(!converged && length(hand_servo_detail::rotation_error(body,target))<.0175) {converged=true;CHECK(t<.6);}
            }
            CHECK(converged && length(hand_servo_detail::rotation_error(body,target))<1e-3 && length(w)<.05);
        }
        DriveConfig weak;weak.max_torque=.2;   // 10 rad/s^2: the cap must bind and flag
        const auto o=angular_step(pose({0,0,0},rotated(I,{0,0,1},1.)),pose({0,0,0}),{},1./90,weak);
        CHECK(o.torque_capped && std::fabs(length(o.angular)-10./90)<1e-9);
        CHECK(!angular_step(pose({0,0,0}),pose({0,0,0}),{std::nan(""),0,0},1./90,weak).valid);
        CHECK(!angular_step(pose({0,0,0}),pose({0,0,0}),{},0,weak).valid);
        const auto still=angular_step(pose({0,0,0}),pose({0,0,0}),{0,0,3},1./90,DriveConfig{});   // on target: the spin is braked, not reversed past zero
        CHECK(dot(still.angular,{0,0,3})>=0 && length(still.angular)<3);
    }
    {   // the whole PlayerLink law on a rigid body whose COM is 12 cm behind its origin (the forearm): position and orientation converge
        DriveConfig c;
        auto body=pose({0,0,0});const Vec3 com_local{-.12,0,0};
        const auto target=pose({.3,-.2,.1},rotated(I,unit({0,1,1}),1.2));
        Vec3 v_com{},w{};double prev_gap=1e9;bool capped_once=false;
        const double dt=1./90;
        for(int i=0;i<90;++i) {
            const Vec3 com=body.position+body.basis[0]*com_local.x;
            const auto o=drive_step(target,{},body,com,v_com,w,dt,c);CHECK(o.valid);
            capped_once=capped_once || o.force_capped;
            CHECK(o.gap<=prev_gap+1e-9);prev_gap=o.gap;
            v_com=o.linear;w=o.angular;
            // integrate as the solver does: the COM moves with v_com, the body turns about the COM
            const Vec3 com_next=com+v_com*dt;
            body.basis=length(w)>0?rotated(body.basis,unit(w),length(w)*dt):body.basis;
            body.position=com_next-body.basis[0]*com_local.x;
        }
        CHECK(length(body.position-target.position)<.002 && length(hand_servo_detail::rotation_error(body,target))<.01);
        DriveConfig weak;weak.max_force=9;   // 5 m/s^2 for 1.8 kg
        const auto o=drive_step(pose({1,0,0}),{},pose({0,0,0}),{0,0,0},{},{},1./90,weak);
        CHECK(o.force_capped && std::fabs(length(o.linear)-5./90)<1e-9);
        const auto heavy=drive_step(pose({1,0,0}),{},pose({0,0,0}),{0,0,0},{},{},1./90,weak,1.8);   // a held 1.8 kg halves it
        CHECK(std::fabs(length(heavy.linear)-2.5/90)<1e-9);
    }
    {   // filter: the pair word, the allowed set, never the player
        CHECK(pair_filter==0x000887e4u && filter_allowed(pair_filter) && filter_allowed(R1Recipe_filter_for_lab));
        CHECK(hand_body::layers_collide(pair_filter,pair_filter));                    // hand L x hand R
        CHECK(!hand_body::layers_collide(pair_filter,hand_body::hand_filter_word(false)));   // a hand on the stripped (R1 / hold) word meets no hand
        for(unsigned player:{hand_body::layer_player,hand_body::layer_player_hitbox,hand_body::layer_player_dead,hand_body::layer_player_physics})
            CHECK(!hand_body::layers_collide(pair_filter,hand_body::filter_word(player,0x07ffffffu)));
        CHECK(!filter_allowed(hand_body::filter_word(hand_body::layer_debris,hand_body::word_mask(pair_filter)|hand_body::layer_bit(hand_body::layer_player))));
        CHECK(!filter_allowed(hand_body::filter_word(hand_body::layer_rigid_body,hand_body::word_mask(pair_filter))));
        CHECK(!filter_allowed(hand_body::filter_word(hand_body::layer_debris,hand_body::layer_bit(hand_body::layer_debris))));   // world layers kept
        CHECK(compound_word_for(R1Recipe_filter_for_lab,R1Recipe_filter_for_lab)==pair_filter);
        const std::uint32_t stripped=hand_body::filter_word(hand_body::layer_debris,hand_body::word_mask(R1Recipe_filter_for_lab)&~hand_body::layer_bit(hand_body::layer_npc_body_ragdoll));
        CHECK(compound_word_for(stripped,R1Recipe_filter_for_lab)==stripped);
    }
    std::printf("hand_compound_check: all checks passed\n");
    return 0;
}
