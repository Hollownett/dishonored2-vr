#pragma once
// Live grab of a living guard: pure math (design: physical-play-notes/live-grab-design.md sections 4 and 5). No Windows, no game calls.
// The guard's animated pose (model-space joints 0..18 after the engine's own AIM_AT pass) goes in; the joints a hold may move come out as
// absolute MODEL-space records (rows + position) that keep every bone length, plus where the held point ended up and the miss to the hand.
// Everything is a sequence of rigid `turn`s on a copy of the animated chain, so lengths and orthonormality hold by construction.
// ponytail: limits are cones around the ANIMATED pose, not anatomical per-axis limits; upgrade path = the reference's Cone{y,z,twist} against the bind pose.
#include "body_ik.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

namespace d2vr::live {
struct LiveJoint {Vec3 p{};std::array<Vec3,3> rows{{{1,0,0},{0,1,0},{0,0,1}}};};   // model space; rows = the joint's axes (row-vector convention)
inline constexpr int chain_joints=27;
struct LiveChain {std::array<LiveJoint,chain_joints> j{};};                            // skeleton joints 0..26 (3-17 arms/spine, 19-25 legs)
enum class LivePart {forearm,upper_arm,head,chest,shin,thigh};   // shin/thigh (legs): hold the tibia / femur; the pelvis and spine are his own animation
struct LiveRecord {int joint{};Vec3 p{};std::array<Vec3,3> rows{};};
struct LiveOut {int count{};std::array<LiveRecord,8> rec{};Vec3 grip{};double miss{};LiveChain solved{};bool valid{};};

inline constexpr std::array<int,chain_joints> parent_of{-1,0,0,2,3,4,5,6,7,8,9,5,11,5,13,14,15,16,2,18,19,20,21,18,23,24,25};   // 19-22 left femur/tibia/ankle/toes, 23-26 right
inline constexpr double shoulder_cone_rad=1.9,head_yaw_rad=.8,head_rest_rad=.45,reach_share=.97,min_elbow_rad=35*3.14159265358979323846/180;
// G5 limits (a published reference design, reimplemented): hinge interior angle min 35 deg (arm, 145 flexion) / 30 deg (knee, 150); the swing cone is rotationally
// symmetric (his joint local axes are not read; ponytail: use the tighter of the reference's y/z cones, upgrade = local-axis cones); the twist the hinge needs is capped at
// 80 deg (arm) / 3 deg (leg). give: how far past its reach the held part gives toward the controller (limbs only, never past a straight limb).
constexpr double deg_rad=3.14159265358979323846/180;
inline constexpr double min_knee_rad=30*deg_rad,hip_cone_rad=65*deg_rad,arm_twist_rad=80*deg_rad,leg_twist_rad=3*deg_rad,twist_share=.5,give_m=.04,give_max_rad=168*deg_rad;
inline constexpr double blend_s=.15,slew_mps=6.,raw_offset_max_m=.8;
inline bool below(int joint,int ancestor) {for(int k=joint;k>=0;k=parent_of[static_cast<std::size_t>(k)]) if(k==ancestor) return true;return false;}

inline double angle_of(Quaternion q) {return 2*std::atan2(std::sqrt(q.x*q.x+q.y*q.y+q.z*q.z),std::abs(q.w));}
inline Quaternion scaled(Quaternion q,double f) {   // q^f along the short way
    if(q.w<0) q={-q.x,-q.y,-q.z,-q.w};
    const double s=std::sqrt(q.x*q.x+q.y*q.y+q.z*q.z);
    if(s<1e-12) return {};
    return body::axis_angle({q.x,q.y,q.z},2*std::atan2(s,q.w)*f);
}
inline Quaternion capped(Quaternion q,double max_rad) {const double a=angle_of(q);return a<=max_rad?q:scaled(q,max_rad/a);}
inline Quaternion between_safe(Vec3 a,Vec3 b) {return length(a)<1e-6 || length(b)<1e-6?Quaternion{}:body::between(a,b);}
// Rotate `joint` about its own position, and every chain descendant with it.
inline void turn(LiveChain& c,int joint,Quaternion q) {
    if(std::abs(q.w)>=1-1e-15) return;
    const Vec3 pivot=c.j[static_cast<std::size_t>(joint)].p;
    for(int k=joint;k<chain_joints;++k) {
        if(!below(k,joint)) continue;
        auto& jk=c.j[static_cast<std::size_t>(k)];
        for(auto& r:jk.rows) r=rotated(q,r);
        if(k!=joint) jk.p=pivot+rotated(q,jk.p-pivot);
    }
}
inline Vec3 grip_of(const LiveChain& c,int held,Vec3 local) {
    const auto& j=c.j[static_cast<std::size_t>(held)];return j.p+j.rows[0]*local.x+j.rows[1]*local.y+j.rows[2]*local.z;
}
inline Vec3 local_of(const LiveChain& c,int held,Vec3 point) {
    const auto& j=c.j[static_cast<std::size_t>(held)];const Vec3 d=point-j.p;return {dot(d,j.rows[0]),dot(d,j.rows[1]),dot(d,j.rows[2])};
}
inline Vec3 to_model(Vec3 world,Vec3 origin,const std::array<Vec3,3>& axes) {const Vec3 d=world-origin;return {dot(d,axes[0]),dot(d,axes[1]),dot(d,axes[2])};}
inline Vec3 to_world(Vec3 model,Vec3 origin,const std::array<Vec3,3>& axes) {return origin+axes[0]*model.x+axes[1]*model.y+axes[2]*model.z;}

struct PartJoints {int shoulder{},arm{},elbow{},wrist{},held{};};
inline PartJoints joints_of(LivePart part,bool right) {
    const int o=right?7:0;
    switch(part) {
        case LivePart::forearm: return {6+o,7+o,8+o,9+o,8+o};
        case LivePart::upper_arm: return {6+o,7+o,8+o,9+o,7+o};
        case LivePart::head: return {0,0,11,12,12};
        case LivePart::chest: return {0,0,0,0,5};
        case LivePart::shin: case LivePart::thigh: {const int l=right?4:0;return {18,19+l,20+l,21+l,part==LivePart::shin?20+l:19+l};}   // pelvis, femur, tibia, ankle
    }
    return {};
}
// The joints a record may be sent for (everything else follows its parent in the engine's own recompute).
inline int record_joints(LivePart part,bool right,std::array<int,8>& out) {
    int n=0;const auto j=joints_of(part,right);
    if(part==LivePart::forearm || part==LivePart::upper_arm) {for(int k:{3,4,5,j.shoulder,j.arm,j.elbow}) out[static_cast<std::size_t>(n++)]=k;}
    else if(part==LivePart::shin || part==LivePart::thigh) {for(int k:{j.arm,j.elbow}) out[static_cast<std::size_t>(n++)]=k;}
    else if(part==LivePart::head) {for(int k:{5,11,12}) out[static_cast<std::size_t>(n++)]=k;}
    else {for(int k:{3,4,5}) out[static_cast<std::size_t>(n++)]=k;}
    return n;
}

struct Stage {int joint;double share,cap;};
// Root-to-leaf, three passes: each stage turns toward `target` by the SMALLEST angle that brings point(chain) within `reach` of it, at most a share of
// the full angle and its own accumulated turn under its cap (the smallest angle keeps the assist continuous as the target crosses the reach).
// `point` is the thing that must reach the target (arm: the shoulder; chest: the held point).
template<class Point> void assist(LiveChain& c,std::array<double,chain_joints>& dev,const Stage* stages,int n,Vec3 target,Point point,double reach) {
    for(int pass=0;pass<3;++pass) for(int i=0;i<n;++i) {
        if(length(target-point(c))<=reach) return;
        const auto& s=stages[i];const Vec3 pivot=c.j[static_cast<std::size_t>(s.joint)].p;
        const auto q=between_safe(point(c)-pivot,target-pivot);const double full=angle_of(q);
        const double amax=std::min(full*s.share,s.cap-dev[static_cast<std::size_t>(s.joint)]);
        if(!(amax>1e-9) || !(full>1e-9)) continue;
        const auto gap=[&](double a) {LiveChain t=c;turn(t,s.joint,scaled(q,a/full));return length(target-point(t));};
        double a=amax;
        if(gap(amax)<=reach) {double lo=0,hi=amax;for(int k=0;k<30;++k) {const double m=.5*(lo+hi);(gap(m)<=reach?hi:lo)=m;}a=hi;}
        turn(c,s.joint,scaled(q,a/full));dev[static_cast<std::size_t>(s.joint)]+=a;
    }
}

// Snap the hand's anchor (model space) onto the bone being held and return it in the held joint's local frame; nullopt = refuse the pose part.
inline std::optional<Vec3> capture_grip(const LiveChain& c,LivePart part,bool right,Vec3 anchor) {
    const auto j=joints_of(part,right);
    if(!finite(anchor) || length(anchor-c.j[static_cast<std::size_t>(j.held)].p)>raw_offset_max_m) return std::nullopt;
    Vec3 g=anchor;
    const auto along=[&](int a,int b,double lo,double hi) {
        const Vec3 s=c.j[static_cast<std::size_t>(a)].p,e=c.j[static_cast<std::size_t>(b)].p,d=e-s;const double l2=dot(d,d);
        const double t=l2>1e-12?std::clamp(dot(anchor-s,d)/l2,lo,hi):lo;return s+d*t;
    };
    const auto cap=[&](int a,double m) {const Vec3 o=c.j[static_cast<std::size_t>(a)].p,d=anchor-o;const double l=length(d);return l>m?o+d*(m/l):anchor;};
    switch(part) {
        case LivePart::forearm: g=along(j.elbow,j.wrist,.25,.9);break;
        case LivePart::upper_arm: g=along(j.arm,j.elbow,.3,.9);break;
        case LivePart::head: g=cap(12,.14);break;
        case LivePart::chest: g=cap(5,.25);break;
        case LivePart::shin: g=along(j.elbow,j.wrist,.25,.9);break;
        case LivePart::thigh: g=along(j.arm,j.elbow,.3,.9);break;
    }
    const Vec3 local=local_of(c,j.held,g);
    return finite(local)?std::optional<Vec3>(local):std::nullopt;
}

inline LiveOut solve_live(const LiveChain& anim,LivePart part,bool right,Vec3 grip_local,Vec3 target) {
    LiveOut out;LiveChain c=anim;std::array<double,chain_joints> dev{};
    const auto j=joints_of(part,right);
    const auto G=[&] {return grip_of(c,j.held,grip_local);};
    const auto P=[&](int k) {return c.j[static_cast<std::size_t>(k)].p;};
    if(!finite(target) || !finite(grip_local)) return out;
    if(part==LivePart::forearm || part==LivePart::upper_arm || part==LivePart::shin || part==LivePart::thigh) {
        const bool leg=part==LivePart::shin || part==LivePart::thigh,fore=part==LivePart::forearm || part==LivePart::shin;
        const double la=length(P(j.elbow)-P(j.arm)),lb=fore?length(G()-P(j.elbow)):0.,l=fore?0.:length(G()-P(j.arm));
        if(la<.02 || (fore && lb<.02) || (!fore && l<.02)) return out;
        const double d0=length(G()-P(j.arm)),R=std::max(fore?reach_share*(la+lb):l,d0);
        if(!leg) {   // spine falloff: an over-reach bends the torso a little (arms only; a leg's pelvis is his own animation)
            const Stage st[4]={{3,.12,.12},{4,.18,.15},{5,.25,.20},{j.shoulder,.60,.45}};
            assist(c,dev,st,4,target,[&](const LiveChain& ch){return ch.j[static_cast<std::size_t>(j.arm)].p;},R);
        }
        const Vec3 S=P(j.arm);const double cone=leg?hip_cone_rad:shoulder_cone_rad,twist_cap=leg?leg_twist_rad:arm_twist_rad;
        if(fore) {
            const double d=length(target-S),bend=leg?min_knee_rad:min_elbow_rad,dmin=std::min(std::sqrt(la*la+lb*lb-2*la*lb*std::cos(bend)),d0),dreach=std::max(R,d0);
            const double over=std::max(0.,d-dreach),dmax=std::max(dreach,std::min(std::sqrt(la*la+lb*lb-2*la*lb*std::cos(give_max_rad)),dreach+give_m*(1-std::exp(-over/give_m))));   // the part gives a little toward the hand, never past a nearly straight limb (give_max_rad)
            const Vec3 t2=d>1e-9?S+(target-S)*(std::clamp(d,dmin,dmax)/d):S+Vec3{0,0,-dmin};
            const auto pose=solve_arm(S,t2,P(j.elbow)-S,la,lb);
            turn(c,j.arm,capped(between_safe(P(j.elbow)-S,pose.elbow-S),cone));
            {   // hinge plane: twist the upper limb about its own axis so the elbow/knee bends in the plane (S,E,target), within the twist cap
                const Vec3 u=unit(P(j.elbow)-S),n0=cross(P(j.elbow)-S,t2-S);
                if(length(n0)>1e-6 && length(P(j.elbow)-S)>1e-6) {
                    const Vec3 n=unit(n0),v=G()-P(j.elbow),w=t2-P(j.elbow);
                    const double a=dot(v,n),b=dot(cross(u,v),n),amp=std::hypot(a,b);   // w lies in the plane, so the hinge plane needs a cos(phi)+b sin(phi)=0
                    if(amp>1e-9) {   // phi = atan(-a/b), smoothed (b*b+amp*amp) so it fades through zero where b changes sign; twist_share = half the hinge twist, lab-tuned for the 12 deg/frame continuity bar
                        const double phi=std::atan(-a*b/(b*b+amp*amp));
                        turn(c,j.arm,body::axis_angle(u,std::clamp(phi*twist_share,-twist_cap,twist_cap)));
                    }
                }
            }
            turn(c,j.elbow,between_safe(G()-P(j.elbow),t2-P(j.elbow)));
        } else turn(c,j.arm,capped(between_safe(G()-S,target-S),cone));
    } else if(part==LivePart::head) {
        const Vec3 z{0,0,1};
        const auto clamp_split=[&](Quaternion q,bool& clamped,Quaternion& ex) {
            const double yaw=body::twist_angle(q,z);const auto tw=body::axis_angle(z,yaw);const auto swing=body::mul(q,body::conj(tw));
            const double yc=std::clamp(yaw,-head_yaw_rad,head_yaw_rad),a=angle_of(swing),ac=std::min(a,head_rest_rad);
            const auto q2=body::mul(ac<a?scaled(swing,ac/a):swing,body::axis_angle(z,yc));
            clamped=yc!=yaw || ac<a;ex=body::mul(q,body::conj(q2));return q2;
        };
        bool clamped=false;Quaternion ex{};
        auto q=clamp_split(between_safe(G()-P(11),target-P(11)),clamped,ex);
        if(clamped) {   // the small spine share, then the head's own split again from the moved chain
            const double a=std::min(angle_of(ex)*.08,.07);
            if(a>1e-9) {turn(c,5,scaled(ex,a/angle_of(ex)));dev[5]=a;q=clamp_split(between_safe(G()-P(11),target-P(11)),clamped,ex);}
        }
        turn(c,11,scaled(q,.4));turn(c,12,scaled(q,.6));
    } else {
        const Stage st[3]={{3,.30,.30},{4,.50,.35},{5,.70,.40}};
        assist(c,dev,st,3,target,[&](const LiveChain& ch){return grip_of(ch,j.held,grip_local);},1e-4);
    }
    std::array<int,8> set{};const int n=record_joints(part,right,set);
    for(int i=0;i<n;++i) {
        const auto& a=anim.j[static_cast<std::size_t>(set[static_cast<std::size_t>(i)])];const auto& b=c.j[static_cast<std::size_t>(set[static_cast<std::size_t>(i)])];
        double diff=length(a.p-b.p);for(int r=0;r<3;++r) diff=std::max(diff,length(a.rows[static_cast<std::size_t>(r)]-b.rows[static_cast<std::size_t>(r)]));
        if(diff>1e-9) out.rec[static_cast<std::size_t>(out.count++)]={set[static_cast<std::size_t>(i)],b.p,b.rows};
    }
    out.grip=G();out.miss=length(target-out.grip);out.solved=c;out.valid=true;return out;
}

// Section 5. The TARGET is blended (never a quaternion): offset = w * (hand - G_anim), w a smoothstep over 150 ms from the first frame; the offset
// slews at most 6 m/s (a stale or jumped sample cannot snap his arm); released, the frozen offset decays over 150 ms; stop() = no blend-out.
struct LiveBlend {
    bool started{},releasing{};double begun{},last{},rel{};Vec3 offset{},frozen{};
    static double weight(double since) {return rig::smooth01(since/blend_s);}
    // done = the blend-out reached zero (or a stop): the hook may forget the component.
    Vec3 step(double now,bool active,Vec3 g_anim,Vec3 hand,bool& done) {
        done=false;
        if(active) {
            if(!started) {started=true;releasing=false;begun=last=now;offset={};}
            releasing=false;   // a release the hold resumed (one stale publish) continues from the current offset
            const double dt=std::clamp(now-last,0.,.1);last=now;
            Vec3 delta=(hand-g_anim)*weight(now-begun)-offset;const double lim=slew_mps*dt,l=length(delta);
            if(l>lim && l>1e-12) delta=delta*(lim/l);
            offset=offset+delta;return offset;
        }
        if(!started) {done=true;return {};}
        if(!releasing) {releasing=true;rel=now;frozen=offset;}
        const double k=1-rig::smooth01((now-rel)/blend_s);
        offset=frozen*k;done=k<=0;return offset;
    }
    void stop() {*this={};}
};
// Dev knob build/live-pose-head-test: joint 12 tilted toward `target` (model space) by at most 0.5 rad. `up` = head_end - head.
inline Quaternion head_test_rotation(Vec3 head,Vec3 up,Vec3 target) {return capped(between_safe(up,target-head),.5);}
}
