#pragma once
// Bonelab-style hand body, phase 1 (pure: no windows.h, no engine call). One hknp dynamic body per hand with a COMPOUND shape (palm box, four
// finger capsules, thumb capsule, forearm capsule; a held weapon's boxes added as more children), driven toward the controller by a critically
// damped, force- and torque-capped linear AND angular velocity law (Blade & Sorcery's PlayerLink: separate linear/angular strength and max force).
// Every byte layout here is docs/native-hand-body-re.md "Compound hand body"; src/hand_body_native.hpp makes the engine calls.
// Frame: the drive target's (WorldTrackedPose: x forward, y left, z up), origin = the calibrated palm point. Geometry defaults are a first guess
// for the integration helper to calibrate against rig::HandGeometry (clamp_palm_box): nothing draws from them yet.
#include "hand_body_commands.hpp"
#include "hand_servo.hpp"
#include "tracked_pose.hpp"
#include "weapon_profile_data.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace d2vr::hand_compound {

// ---- engine layouts (RE doc "Compound hand body")
inline constexpr std::size_t instance_size=0x80;        // hknpShapeInstance (stride in 0xc98490, copy 0xb9a10)
inline constexpr std::size_t compound_size=0x100;       // hknpCompoundShape (engine allocates 0x100 before 0xc985b0: 0x809250, 0x16f51b)
inline constexpr std::size_t compound_cinfo_size=0x28;  // 0xc96dc0 writes +0x00..+0x27
inline constexpr std::size_t capsule_size=0x1b0;        // 0xcb16a0(8 vertices, 6 faces, 24 indices, 0x90)
inline constexpr std::size_t box_build_config_size=0x30;// 0xca0d50 writes +0x00..+0x2e
inline constexpr std::size_t mass_config_size=0xc;      // hknpMassConfig {u32 type, f32 inertia factor, f32 mass (>0) or -density}
inline constexpr std::uint32_t instance_w0_default=0x3f000040u;   // 0x806f70: col0.w (flags: 0x40 counts for mass)
inline constexpr std::uint32_t instance_w0_translated=2u,instance_w0_rotated=4u,instance_w0_keep=0xc0fffff9u,instance_w_tag=0x3f000000u;   // 0xc96b60
inline constexpr std::uint32_t mass_type_children=2;    // 0xca0d50's default type; 0xc97760 sums children for type 1 or 2 (0 = AABB box)
inline constexpr unsigned char quality_dynamic=3,quality_critical=7,quality_grenade=10,quality_projectile=11;   // hknpBodyQualityId presets [I]
inline constexpr unsigned max_children=32;   // v1645: 7 hand + up to 24 fitted weapon boxes (was 16)

// Havok quaternion (x, y, z, w), the rotation whose matrix columns are the basis (hkRotation::set 0xaa0390 is the standard conversion).
struct Quat {double x{},y{},z{},w{1};};
inline Quat quat_from_basis(const std::array<Vec3,3>& b) {   // columns b[0], b[1], b[2] (orthonormal, right handed)
    const double m00=b[0].x,m11=b[1].y,m22=b[2].z,tr=m00+m11+m22;Quat q;
    if(tr>0) {const double s=std::sqrt(tr+1)*2;q={(b[1].z-b[2].y)/s,(b[2].x-b[0].z)/s,(b[0].y-b[1].x)/s,s/4};}
    else if(m00>m11 && m00>m22) {const double s=std::sqrt(1+m00-m11-m22)*2;q={s/4,(b[1].x+b[0].y)/s,(b[2].x+b[0].z)/s,(b[1].z-b[2].y)/s};}
    else if(m11>m22) {const double s=std::sqrt(1+m11-m00-m22)*2;q={(b[1].x+b[0].y)/s,s/4,(b[2].y+b[1].z)/s,(b[2].x-b[0].z)/s};}
    else {const double s=std::sqrt(1+m22-m00-m11)*2;q={(b[2].x+b[0].z)/s,(b[2].y+b[1].z)/s,s/4,(b[0].y-b[1].x)/s};}
    const double n=std::sqrt(q.x*q.x+q.y*q.y+q.z*q.z+q.w*q.w);
    return n>0?Quat{q.x/n,q.y/n,q.z/n,q.w/n}:Quat{};
}
// v rotated by q (setBodyVelocity 0xc85dc0 stores the angular velocity as rotate(conj(motion q), world): world = rotate(q, local)).
inline Vec3 rotate(const Quat& q,Vec3 v) {
    const Vec3 u{q.x,q.y,q.z};const Vec3 t=cross(u,v)*2.;
    return v+t*q.w+cross(u,t);
}
// Phase 2 (the drawn compound hand): the few quaternion operations the render-rate draw needs (hand_visual_source.hpp CompoundHandDraw).
inline Quat conj(const Quat& q) {return {-q.x,-q.y,-q.z,q.w};}
inline Quat mul(const Quat& a,const Quat& b) {
    return {a.w*b.x+a.x*b.w+a.y*b.z-a.z*b.y,a.w*b.y-a.x*b.z+a.y*b.w+a.z*b.x,a.w*b.z+a.x*b.y-a.y*b.x+a.z*b.w,a.w*b.w-a.x*b.x-a.y*b.y-a.z*b.z};
}
inline Quat slerp(Quat a,Quat b,double t) {   // shortest arc; t outside [0,1] is clamped
    t=std::clamp(t,0.,1.);double d=a.x*b.x+a.y*b.y+a.z*b.z+a.w*b.w;
    if(d<0) {b={-b.x,-b.y,-b.z,-b.w};d=-d;}
    double wa=1-t,wb=t;
    if(d<.9995) {const double th=std::acos(std::min(d,1.)),s=std::sin(th);wa=std::sin((1-t)*th)/s;wb=std::sin(t*th)/s;}
    Quat q{a.x*wa+b.x*wb,a.y*wa+b.y*wb,a.z*wa+b.z*wb,a.w*wa+b.w*wb};
    const double n=std::sqrt(q.x*q.x+q.y*q.y+q.z*q.z+q.w*q.w);
    return n>0?Quat{q.x/n,q.y/n,q.z/n,q.w/n}:Quat{};
}
inline std::array<Vec3,3> basis_of(const Quat& q) {return {rotate(q,{1,0,0}),rotate(q,{0,1,0}),rotate(q,{0,0,1})};}
inline double angle_of(const Quat& q) {return 2*std::acos(std::min(std::fabs(q.w),1.));}

// ---- children (hand frame)
struct Child {
    enum Kind:unsigned char {capsule,box} kind{capsule};
    Vec3 a{},b{};double radius{};                                                   // capsule: endpoints in the hand frame (identity instance)
    Vec3 centre{},half{};std::array<Vec3,3> axes{{{1,0,0},{0,1,0},{0,0,1}}};       // box: centred AABB shape, instance = (axes, centre)
    double convex_radius{.005};
};
struct Children {std::array<Child,max_children> c{};unsigned n{};
    bool add(const Child& x) {if(n>=c.size()) return false;c[n++]=x;return true;}};

struct HandGeometry {   // the right hand (side 1); the left (side 0) mirrors y: palm normal +y for the right hand, -y for the left
    Vec3 palm_centre{0,0,0},palm_half{.05,.015,.045};     // 10 x 3 x 9 cm (forward x thickness x up)
    double finger_from=.05,finger_to=.13,finger_radius=.009;
    std::array<double,4> finger_z{{.03,.01,-.01,-.03}};   // index on the thumb (up) side
    Vec3 thumb_a{.0,.01,.045},thumb_b{.06,.025,.06};double thumb_radius=.011;
    double forearm_from=-.06,forearm_to=-.31,forearm_radius=.03;   // wrist back ~25 cm
    double mass_kg=1.8,inertia_factor=1.5;                // inertia factor: the engine's own default (0xca0d50 +0x18)
};
inline Children hand_children(unsigned side,const HandGeometry& g=HandGeometry{}) {
    const double my=side?1.:-1.;   // the mod's sides: 0 left, 1 right (finger_ik.hpp); the geometry is the right hand's
    const auto m=[my](Vec3 v) {return Vec3{v.x,v.y*my,v.z};};
    Children out;
    Child palm;palm.kind=Child::box;palm.centre=m(g.palm_centre);palm.half=g.palm_half;out.add(palm);
    for(const double z:g.finger_z) {Child f;f.a={g.finger_from,0,z};f.b={g.finger_to,0,z};f.radius=g.finger_radius;out.add(f);}
    Child t;t.a=m(g.thumb_a);t.b=m(g.thumb_b);t.radius=g.thumb_radius;out.add(t);
    Child arm;arm.a={g.forearm_from,0,0};arm.b={g.forearm_to,0,0};arm.radius=g.forearm_radius;out.add(arm);
    return out;
}

// A held weapon as boxes in the WEAPON MODEL frame (weapon_profile_data stations: x forward, z up), at most `max` boxes: consecutive 2 cm stations
// are merged while their bounding box overfills the stations' own slabs by no more than `overfill` (the blade becomes one 9 mm slab, the guard
// its own box). More runs than `max`: the tolerance is relaxed until they fit. x_from: stations before it belong to the hand (the sword's hilt).
inline Children weapon_children(const weapon_profile_data::Station* st,std::size_t n,unsigned max,double x_from=-1e9,double scale=1.,double overfill=.35) {
    Children out;
    if(!st || n<1 || max<1 || max>max_children || !(scale>.5 && scale<2.)) return out;
    std::size_t first=0;while(first<n && st[first].x<x_from) ++first;
    if(first>=n) return out;
    constexpr double dx=.02;   // the generator's station spacing
    for(double tol=overfill;;tol*=1.5) {
        out=Children{};
        bool fits=true;
        for(std::size_t i=first;i<n && fits;) {
            double lo_y=st[i].y-st[i].hy,hi_y=st[i].y+st[i].hy,lo_z=st[i].z-st[i].hz,hi_z=st[i].z+st[i].hz,own=4*st[i].hy*st[i].hz*dx;
            std::size_t j=i+1;
            for(;j<n;++j) {
                const double ly=std::min(lo_y,static_cast<double>(st[j].y-st[j].hy)),hy=std::max(hi_y,static_cast<double>(st[j].y+st[j].hy));
                const double lz=std::min(lo_z,static_cast<double>(st[j].z-st[j].hz)),hz=std::max(hi_z,static_cast<double>(st[j].z+st[j].hz));
                const double own_j=own+4*st[j].hy*st[j].hz*dx;
                if((hy-ly)*(hz-lz)*dx*static_cast<double>(j-i+1)>(1+tol)*own_j) break;
                lo_y=ly;hi_y=hy;lo_z=lz;hi_z=hz;own=own_j;
            }
            const double x0=st[i].x-dx/2,x1=st[j-1].x+dx/2;
            Child b;b.kind=Child::box;
            b.centre=Vec3{(x0+x1)/2,(lo_y+hi_y)/2,(lo_z+hi_z)/2}*scale;b.half=Vec3{(x1-x0)/2,std::max((hi_y-lo_y)/2,.002),std::max((hi_z-lo_z)/2,.002)}*scale;
            b.convex_radius=std::min({.004,b.half.x*.5,b.half.y*.5,b.half.z*.5});
            fits=out.add(b) && out.n<=max;
            i=j;
        }
        if(fits) return out;
        if(tol>1e3) return Children{};   // unreachable for n<=40 stations and max>=1 (one box covers all)
    }
}
// v1645: the mesh's fitted boxes (weapon_profile_data *_boxes, model frame) as children; more than `max`: none (the caller falls back to
// weapon_children). User headset v1644: the crossbow's 2 cm stations made its bow a 10 cm thick plate.
inline Children weapon_box_children(const weapon_profile_data::Box* b,unsigned n,unsigned max,double scale=1.) {
    Children out;
    if(!b || n<1 || n>max || max>max_children || !(scale>.5 && scale<2.)) return out;
    for(unsigned i=0;i<n;++i) {
        Child c;c.kind=Child::box;c.centre=Vec3{b[i].cx,b[i].cy,b[i].cz}*scale;c.half=Vec3{b[i].hx,b[i].hy,b[i].hz}*scale;
        c.convex_radius=std::min({.004,c.half.x*.5,c.half.y*.5,c.half.z*.5});
        if(!out.add(c)) return Children{};
    }
    return out;
}
// The weapon's children moved into the hand frame by the grip (weapon model frame -> hand frame: axes and origin of the model in the hand).
inline Children children_in_hand(const Children& weapon,const std::array<Vec3,3>& model_axes,Vec3 model_origin) {
    Children out;
    for(unsigned i=0;i<weapon.n;++i) {
        Child c=weapon.c[i];
        const auto to=[&](Vec3 p) {return model_origin+model_axes[0]*p.x+model_axes[1]*p.y+model_axes[2]*p.z;};
        const auto dir=[&](Vec3 v) {return model_axes[0]*v.x+model_axes[1]*v.y+model_axes[2]*v.z;};
        if(c.kind==Child::box) {c.centre=to(c.centre);for(auto& ax:c.axes) ax=dir(ax);}
        else {c.a=to(c.a);c.b=to(c.b);}
        out.add(c);
    }
    return out;
}

// ---- byte writers (exactly what the engine's own builders write; the native side passes these buffers to the engine)
namespace detail {
inline void put32(std::byte* p,std::size_t at,std::uint32_t v) {std::memcpy(p+at,&v,4);}
inline void putf(std::byte* p,std::size_t at,float v) {std::memcpy(p+at,&v,4);}
inline std::uint32_t get32(const std::byte* p,std::size_t at) {std::uint32_t v;std::memcpy(&v,p+at,4);return v;}
}
// One hknpShapeInstance (0x80, 16-aligned): the 0x806f70 defaults, then shape (0xc96b20 without the reference: mod shapes have memSize 0) and
// transform (0xc96b60: the 4 columns' xyz, col0.w flag 2 = translated, 4 = rotated, both w lanes tagged 0x3f000000).
inline void write_instance(std::byte* out,const std::array<Vec3,3>& axes,Vec3 origin,const void* shape) {
    std::memset(out,0,instance_size);
    const Vec3 cols[4]{axes[0],axes[1],axes[2],origin};
    for(unsigned c=0;c<4;++c) {detail::putf(out,c*16,static_cast<float>(cols[c].x));detail::putf(out,c*16+4,static_cast<float>(cols[c].y));detail::putf(out,c*16+8,static_cast<float>(cols[c].z));}
    for(unsigned k=0;k<4;++k) detail::putf(out,0x40+4*k,1.f);   // scale (1,1,1,1)
    const auto p=reinterpret_cast<std::uintptr_t>(shape);std::memcpy(out+0x50,&p,8);
    detail::put32(out,0x58,0xffffffffu);                        // shape tag / destruction tag 0xffff; +0x5c..+0x7f zero (+0x60 == 0: a live instance)
    // 0xae11a0 against the identity at 0x23ccdd0 with eps 0.001 (0x1ab3b04): rotated when any column element differs by more; translated when
    // any of x, y, z is not exactly 0 (cmpeqps). Compared on the stored floats, as the engine does.
    bool rotated=false;
    for(unsigned c=0;c<3;++c) for(unsigned r=0;r<3;++r) {
        float v;std::memcpy(&v,out+c*16+r*4,4);
        if(!(std::fabs(v-(c==r?1.f:0.f))<=.001f)) rotated=true;
    }
    bool translated=false;
    for(unsigned r=0;r<3;++r) {float v;std::memcpy(&v,out+0x30+r*4,4);if(v!=0.f) translated=true;}
    detail::put32(out,0x0c,(instance_w0_default&instance_w0_keep)|(translated?instance_w0_translated:0)|(rotated?instance_w0_rotated:0)|instance_w_tag);
    detail::put32(out,0x3c,(0x3f800000u&0xc0ffffffu)|instance_w_tag);   // col3.w: 1.0 masked and tagged (= 0x3f800000)
}
inline void write_mass_config(std::byte* out,double mass_kg,double inertia_factor) {
    detail::put32(out,0,mass_type_children);detail::putf(out,4,static_cast<float>(inertia_factor));detail::putf(out,8,static_cast<float>(mass_kg));
}
// hknpCompoundShapeCinfo as 0xc96dc0 builds it: instances, count, capacity 0, u16 flags 0 (not mutable), mass config (0xc985b0 then builds the
// mass property through 0xc969b0), no instance-id output.
inline void write_compound_cinfo(std::byte* out,const void* instances,unsigned count,const void* mass_config) {
    std::memset(out,0,compound_cinfo_size);
    const auto i=reinterpret_cast<std::uintptr_t>(instances),m=reinterpret_cast<std::uintptr_t>(mass_config);
    std::memcpy(out,&i,8);detail::put32(out,8,count);std::memcpy(out+0x18,&m,8);
}

// ---- filter: both hands on DEBRIS with DEBRIS in the mask collide with each other (0x992c0 mutual test; 0x93a40 then rejects only a disabled
// pair or, for equal owners, a userdata collision matrix: the base userdata vtable's +0x20 returns 0, so same-owner hands DO collide). The
// same word also meets loose debris and a mod-held prop on DEBRIS: the integration must disable (hand, held prop) with record 0x3a, or keep the
// B16 stripped word during such holds (the runtime does the latter).
inline constexpr std::uint32_t pair_filter=hand_body::hand_filter_word(true);
static_assert(pair_filter==0x000887e4u,"the RE doc's original recommendation");
static_assert(hand_body::layers_collide(pair_filter,pair_filter),"two hands collide");
inline constexpr bool filter_allowed(std::uint32_t word) {   // DEBRIS layer, mask inside the pair mask, every world layer kept, never a player layer
    constexpr std::uint32_t world=hand_body::layer_bit(hand_body::layer_world_low)|hand_body::layer_bit(hand_body::layer_world_low_high)|
        hand_body::layer_bit(hand_body::layer_world_high)|hand_body::layer_bit(hand_body::layer_mover);
    return hand_body::word_layer(word)==hand_body::layer_debris && (hand_body::word_mask(word)&~hand_body::word_mask(pair_filter))==0 &&
           (hand_body::word_mask(word)&world)==world;
}
// The word a compound hand carries for what the B16 keeper asks: its R1 default becomes the pair word (hand-hand on); a stripped hold word is
// kept as it is (no hand-hand during a coupled hold: the held thing may be on DEBRIS).
inline constexpr std::uint32_t compound_word_for(std::uint32_t keeper_word,std::uint32_t r1_default) {
    return keeper_word==r1_default?pair_filter:keeper_word;
}

// ---- the drive (PlayerLink-style stable PD, velocity form; one write per game frame)
struct DriveConfig {
    double linear_hz=10,angular_hz=12;       // strength: the critically damped natural frequency (Hz) of each loop
    double max_force=400,max_torque=40;      // N, N m (the body yields beyond these: contacts win, Bonelab 2.2)
    double max_speed=10,max_spin=20;         // m/s, rad/s (the native guard refuses above kHandWriteMaxSpeed/Spin)
    double hand_kg=1.8,inertia=.02;          // effective mass and a scalar inertia (kg m^2) for the caps
    double dt_max=1./30;
};
// Phase 2 separation (the body far from the controller): stiffer and less capped while it glides back.
inline DriveConfig glide_config(DriveConfig c=DriveConfig{}) {c.linear_hz=20;c.angular_hz=20;c.max_force=1200;c.max_torque=120;return c;}
namespace detail {
// Stable PD (implicit in the next step's position, Tan et al.): a = (kp (e - dt v) - kd v) / (1 + kd dt + kp dt^2), kd = 2 wn (critical).
// Unconditionally stable for any dt; with no cap it closes a step without overshoot.
inline Vec3 stable_pd(Vec3 e,Vec3 v_rel,double hz,double dt) {
    const double wn=2*3.14159265358979323846*hz,kp=wn*wn,kd=2*wn;
    return (e*kp-v_rel*(kp*dt)-v_rel*kd)*(1./(1+kd*dt+kp*dt*dt));
}
}
struct AngularOutput {Vec3 angular{};bool torque_capped{};double angle{};bool valid{};};
// The world spin to command: body basis toward target basis, w = the body's world spin (rotate(motion q, motion +0x50), not the raw local).
// target_spin (phase 2): the target's own world spin, the feed-forward (the PD runs on the spin relative to it: no steady lag in a wrist turn).
inline AngularOutput angular_step(const WorldTrackedPose& target,const WorldTrackedPose& body,Vec3 w,double dt,const DriveConfig& c,Vec3 target_spin={}) {
    AngularOutput out;
    if(!(dt>0) || !std::isfinite(dt) || !hand_servo_detail::finite_pose(target) || !hand_servo_detail::finite_pose(body) || !finite(w)) return out;
    if(!finite(target_spin)) target_spin={};
    dt=std::min(dt,c.dt_max);
    const Vec3 rot=hand_servo_detail::rotation_error(body,target);out.angle=length(rot);
    Vec3 alpha=detail::stable_pd(rot,w-target_spin,c.angular_hz,dt);
    if(length(alpha)*c.inertia>c.max_torque) {alpha=alpha*(c.max_torque/(length(alpha)*c.inertia));out.torque_capped=true;}
    out.angular=hand_servo_detail::limited(w+alpha*dt,c.max_spin);
    out.valid=finite(out.angular);
    return out;
}
// The velocity setBodyVelocity takes is the centre of mass's (motion +0x40); a drive aims the body ORIGIN (record +0x30). r = com - origin.
inline Vec3 origin_velocity(Vec3 v_com,Vec3 w,Vec3 r) {return v_com-cross(w,r);}
inline Vec3 com_velocity(Vec3 v_origin,Vec3 w,Vec3 r) {return v_origin+cross(w,r);}

struct DriveOutput {Vec3 linear{},angular{};bool force_capped{},torque_capped{};double gap{},angle{};bool valid{};};
// The whole PlayerLink law (linear and angular with their own strength and caps). The production drive keeps B9's linear servo (feedforward,
// blocked handling, snaps: user-accepted) and takes only angular_step; this is the reference the lab checks and the integration may adopt.
// body: the origin pose (record transform); com: the motion's centre of mass (world); v_com, w: read-back velocity at the COM and world spin.
inline DriveOutput drive_step(const WorldTrackedPose& target,Vec3 target_velocity,const WorldTrackedPose& body,Vec3 com,Vec3 v_com,Vec3 w,
                              double dt,const DriveConfig& c,double held_kg=0,Vec3 target_spin={}) {
    DriveOutput out;
    if(!(dt>0) || !std::isfinite(dt) || !hand_servo_detail::finite_pose(target) || !hand_servo_detail::finite_pose(body) || !finite(com) ||
       !finite(v_com) || !finite(w) || !finite(target_velocity)) return out;
    dt=std::min(dt,c.dt_max);
    const Vec3 r=com-body.position,v=origin_velocity(v_com,w,r);
    const Vec3 e=target.position-body.position;out.gap=length(e);
    Vec3 a=detail::stable_pd(e,v-target_velocity,c.linear_hz,dt);
    const double m=c.hand_kg+std::max(held_kg,0.);
    if(length(a)*m>c.max_force) {a=a*(c.max_force/(length(a)*m));out.force_capped=true;}
    const Vec3 v_cmd=hand_servo_detail::limited(v+a*dt,c.max_speed);
    const auto ang=angular_step(target,body,w,dt,c,target_spin);
    out.angular=ang.angular;out.torque_capped=ang.torque_capped;out.angle=ang.angle;
    out.linear=com_velocity(v_cmd,out.angular,r);
    out.valid=ang.valid && finite(out.linear);
    return out;
}

} // namespace d2vr::hand_compound
