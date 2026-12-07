#ifndef D2VR_TESTING
#define D2VR_TESTING 1
#endif
#include "../src/native_live_pose.hpp"
#include <cassert>
#include <cstdio>
#include <iostream>
#include <random>
using namespace d2vr;
using namespace d2vr::live;
namespace {
// ASSUMED fixture (not yet an RPM read of comp+0x198): a guard facing +X, left = +Y, hanging bent arms; lengths of a guard-sized skeleton.
// Rows stay identity (the solver only needs positions + a rigid frame per joint).
LiveChain fixture() {
    LiveChain c;
    const auto put=[&](int k,Vec3 p) {c.j[static_cast<std::size_t>(k)].p=p;};
    put(0,{0,0,0});put(1,{0,0,0});put(2,{0,0,.95});put(3,{0,0,1.05});put(4,{0,0,1.2});put(5,{0,0,1.35});put(11,{0,0,1.5});put(12,{0,0,1.58});put(18,{0,0,.95});
    for(int side=0;side<2;++side) {
        const double y=side?-1:1;const int o=side?7:0;
        const Vec3 sh{0,y*.07,1.43},arm{0,y*.2,1.42};
        const Vec3 el=arm+Vec3{.03,y*.02,-.255},wr=el+Vec3{.2,0,-.07};   // elbow bent forward: forearm points forward and a little down
        put(6+o,sh);put(7+o,arm);put(8+o,el);put(9+o,wr);put(10+o,wr+Vec3{.07,0,-.02});
    }
    for(int side=0;side<2;++side) {   // G5 legs: femur / tibia / ankle / toes, knee slightly forward (+X), 0.42 m thigh and 0.42 m calf
        const double y=side?-.09:.09;const int o=side?4:0;
        put(19+o,{0,y,.92});put(20+o,{.03,y,.50});put(21+o,{0,y,.08});put(22+o,{.12,y,.02});
    }
    return c;
}
double len(const LiveChain& c,int a,int b) {return length(c.j[static_cast<std::size_t>(a)].p-c.j[static_cast<std::size_t>(b)].p);}
double row_dev(const LiveChain& a,const LiveChain& b,int k) {
    double d=length(a.j[static_cast<std::size_t>(k)].p-b.j[static_cast<std::size_t>(k)].p);
    for(int r=0;r<3;++r) d=std::max(d,length(a.j[static_cast<std::size_t>(k)].rows[static_cast<std::size_t>(r)]-b.j[static_cast<std::size_t>(k)].rows[static_cast<std::size_t>(r)]));
    return d;
}
Quaternion qof(const LiveChain& c,int k) {const auto& r=c.j[static_cast<std::size_t>(k)].rows;return body::from_axes(r[0],r[1],r[2]);}
// angle between the LOCAL rotations (joint vs parent) of two chains
double local_dev(const LiveChain& a,const LiveChain& b,int k) {
    const int p=parent_of[static_cast<std::size_t>(k)];
    const auto la=body::mul(body::conj(qof(a,p)),qof(a,k)),lb=body::mul(body::conj(qof(b,p)),qof(b,k));
    return angle_of(body::mul(la,body::conj(lb)));
}
bool orthonormal(const LiveJoint& j) {
    for(int r=0;r<3;++r) {if(std::abs(length(j.rows[static_cast<std::size_t>(r)])-1)>1e-6) return false;for(int s=r+1;s<3;++s) if(std::abs(dot(j.rows[static_cast<std::size_t>(r)],j.rows[static_cast<std::size_t>(s)]))>1e-6) return false;}
    return true;
}
Vec3 G_of(const LiveChain& c,LivePart p,bool right,Vec3 anchor) {const auto l=capture_grip(c,p,right,anchor);assert(l);return grip_of(c,joints_of(p,right).held,*l);}
struct Case {LivePart part;bool right;Vec3 anchor;};
std::array<Case,5> cases() {
    const auto c=fixture();
    return {{{LivePart::forearm,false,(c.j[8].p+c.j[9].p)*.5},{LivePart::forearm,true,(c.j[15].p+c.j[16].p)*.5},{LivePart::upper_arm,false,(c.j[7].p+c.j[8].p)*.5},
             {LivePart::head,false,c.j[12].p+Vec3{.1,0,.02}},{LivePart::chest,false,c.j[5].p+Vec3{.1,0,0}}}};
}
}
int main() {
    const auto anim=fixture();
    {   // 1 identity: target = G gives no changed record
        for(const auto& k:cases()) {
            const auto l=capture_grip(anim,k.part,k.right,k.anchor);assert(l);
            const auto o=solve_live(anim,k.part,k.right,*l,grip_of(anim,joints_of(k.part,k.right).held,*l));
            assert(o.valid && o.count==0 && o.miss<1e-9);
            for(int j=0;j<19;++j) assert(row_dev(o.solved,anim,j)<1e-9);
        }
        std::puts("ok 1 identity");
    }
    {   // 2 reach: forearm hold, targets inside reach reach to < 1 mm, no spine / clavicle record
        const auto l=*capture_grip(anim,LivePart::forearm,false,(anim.j[8].p+anim.j[9].p)*.5);
        const Vec3 S=anim.j[7].p;int n=0;
        for(const Vec3 d:{Vec3{.2,.1,-.15},Vec3{.1,-.1,-.2},Vec3{.25,.05,.05},Vec3{.05,.2,-.1},Vec3{.15,0,-.25}}) {
            const auto o=solve_live(anim,LivePart::forearm,false,l,S+d);assert(o.valid);
            assert(o.miss<1e-3);
            for(int i=0;i<o.count;++i) assert(o.rec[static_cast<std::size_t>(i)].joint>=7);
            ++n;
        }
        std::printf("ok 2 reach (%d targets)\n",n);
    }
    {   // 3 lengths: 1000 random targets within 1 m: parent-child distances and orthonormality kept; the records' FK reproduces their positions
        std::mt19937 rng(7);std::uniform_real_distribution<double> u(-1,1);
        for(const auto& k:cases()) for(int i=0;i<250;++i) {
            const Vec3 t=grip_of(anim,joints_of(k.part,k.right).held,*capture_grip(anim,k.part,k.right,k.anchor))+Vec3{u(rng),u(rng),u(rng)}*.58;
            const auto o=solve_live(anim,k.part,k.right,*capture_grip(anim,k.part,k.right,k.anchor),t);assert(o.valid);
            for(int j=3;j<18;++j) {assert(std::abs(len(o.solved,j,parent_of[static_cast<std::size_t>(j)])-len(anim,j,parent_of[static_cast<std::size_t>(j)]))<1e-6);assert(orthonormal(o.solved.j[static_cast<std::size_t>(j)]));}
            for(int r=0;r<o.count;++r) {   // record position = parent position + the animated local offset carried by the parent's rows (FK from the rows alone)
                const int j=o.rec[static_cast<std::size_t>(r)].joint,p=parent_of[static_cast<std::size_t>(j)];
                const auto& pj=o.solved.j[static_cast<std::size_t>(p)];const auto& pa=anim.j[static_cast<std::size_t>(p)];
                const Vec3 d=anim.j[static_cast<std::size_t>(j)].p-pa.p;const Vec3 lo{dot(d,pa.rows[0]),dot(d,pa.rows[1]),dot(d,pa.rows[2])};
                const Vec3 fk=pj.p+pj.rows[0]*lo.x+pj.rows[1]*lo.y+pj.rows[2]*lo.z;
                assert(length(fk-o.rec[static_cast<std::size_t>(r)].p)<1e-6);
            }
            for(int j:{0,1,2,18}) assert(row_dev(o.solved,anim,j)==0);   // root, pelvis, legs never move
            std::array<int,8> set{};const int n=record_joints(k.part,k.right,set);
            for(int r=0;r<o.count;++r) {bool in=false;for(int s=0;s<n;++s) in|=set[static_cast<std::size_t>(s)]==o.rec[static_cast<std::size_t>(r)].joint;assert(in);}
        }
        std::puts("ok 3 lengths + FK + untouched root/pelvis (1000 random targets)");
    }
    {   // 4 limits: a target 2 m away: each assist joint's local deviation <= its cap, shoulder <= 1.9, miss > 0
        const auto l=*capture_grip(anim,LivePart::forearm,false,(anim.j[8].p+anim.j[9].p)*.5);
        for(const Vec3 d:{Vec3{2,0,0},Vec3{0,2,0},Vec3{0,-2,0},Vec3{0,0,2},Vec3{-1.4,1.4,0}}) {
            const auto o=solve_live(anim,LivePart::forearm,false,l,anim.j[7].p+d);assert(o.valid && o.miss>.5);
            assert(local_dev(o.solved,anim,3)<=.12+1e-6 && local_dev(o.solved,anim,4)<=.15+1e-6 && local_dev(o.solved,anim,5)<=.20+1e-6 && local_dev(o.solved,anim,6)<=.45+1e-6);
            assert(local_dev(o.solved,anim,7)<=shoulder_cone_rad+arm_twist_rad+1e-6);   // G5: swing cone + the hinge twist (checked separately in test 11)
            for(int j:{0,1,2,18}) assert(row_dev(o.solved,anim,j)==0);
        }
        std::puts("ok 4 limits");
    }
    {   // 5 assist order: 5 cm beyond reach moves the spine/clavicle chain (root to leaf, within the shares); inside reach moves neither
        const auto l=*capture_grip(anim,LivePart::forearm,false,(anim.j[8].p+anim.j[9].p)*.5);
        const double la=len(anim,7,8),lb=length(grip_of(anim,8,l)-anim.j[8].p),R=reach_share*(la+lb),R_eff=std::max(R,length(grip_of(anim,8,l)-anim.j[7].p));
        const Vec3 dir=unit(Vec3{.3,.9,-.3});
        const auto out=solve_live(anim,LivePart::forearm,false,l,anim.j[7].p+dir*(R_eff+.05));
        assert(out.valid && std::max({local_dev(out.solved,anim,3),local_dev(out.solved,anim,4),local_dev(out.solved,anim,5),local_dev(out.solved,anim,6)})>1e-4);
        assert(local_dev(out.solved,anim,3)<=.12+1e-6 && local_dev(out.solved,anim,6)<=.45+1e-6);
        assert(out.miss<.05+1e-3);   // shoulder + stretched arm absorbed what they could
        const auto in=solve_live(anim,LivePart::forearm,false,l,anim.j[7].p+dir*(R_eff-.05));
        for(int j:{3,4,5,6}) assert(local_dev(in.solved,anim,j)<1e-9);
        std::puts("ok 5 assist order");
    }
    {   // 6 head: target 90 deg to the side: head yaw (past the spine's share) == 0.8; chest: bend <= caps; neck-head distance unchanged
        const Vec3 g{.1,0,1.5};const auto l=*capture_grip(anim,LivePart::head,false,g);
        const Vec3 N=anim.j[11].p;const Vec3 off=grip_of(anim,12,l)-N;
        const Vec3 t=N+Vec3{-off.y,off.x,off.z};   // +90 deg about Z
        const auto o=solve_live(anim,LivePart::head,false,l,t);assert(o.valid);
        const double head_yaw=body::twist_angle(body::mul(qof(o.solved,12),body::conj(qof(anim,12))),{0,0,1});
        const double spine_yaw=body::twist_angle(body::mul(qof(o.solved,5),body::conj(qof(anim,5))),{0,0,1});
        assert(std::abs(head_yaw-spine_yaw-head_yaw_rad)<1e-6 && spine_yaw>0 && spine_yaw<=.07+1e-9);
        assert(std::abs(len(o.solved,11,12)-len(anim,11,12))<1e-9);
        const auto lc=*capture_grip(anim,LivePart::chest,false,anim.j[5].p+Vec3{.1,0,0});
        const auto c=solve_live(anim,LivePart::chest,false,lc,anim.j[5].p+Vec3{.1,0,0}+Vec3{.6,.6,-.3});
        assert(local_dev(c.solved,anim,3)<=.30+1e-6 && local_dev(c.solved,anim,4)<=.35+1e-6 && local_dev(c.solved,anim,5)<=.40+1e-6);
        assert(angle_of(body::mul(qof(c.solved,11),body::conj(qof(anim,11))))<=1.05+1e-6 && std::abs(len(c.solved,11,12)-len(anim,11,12))<1e-9);
        std::puts("ok 6 head yaw + chest caps");
    }
    {   // 7 elbow: the bend side follows the animated side across the straight line; interior angle stays 35..178 deg inside reach
        const auto l=*capture_grip(anim,LivePart::forearm,false,(anim.j[8].p+anim.j[9].p)*.5);
        const Vec3 S=anim.j[7].p;const Vec3 side0=anim.j[8].p-S;
        const double la=len(anim,7,8),lb=length(grip_of(anim,8,l)-anim.j[8].p);
        for(double a=-1.2;a<=1.2;a+=.1) {   // sweep the target across the straight S->G line
            const Vec3 t=S+Vec3{.28*std::cos(a),.12,.28*std::sin(a)-.1};
            const auto o=solve_live(anim,LivePart::forearm,false,l,t);assert(o.valid);
            const Vec3 S2=o.solved.j[7].p,E2=o.solved.j[8].p,G2=o.grip;
            const Vec3 bend=(E2-S2)-unit(G2-S2)*dot(E2-S2,unit(G2-S2));   // elbow offset off the S-G line
            const Vec3 bend0=side0-unit(G2-S2)*dot(side0,unit(G2-S2));   // the animated side, seen from the new line
            assert(dot(bend,bend0)>0 || length(bend)<1e-3);
            const double cos_t=dot(S2-E2,G2-E2)/(la*lb);const double deg=std::acos(std::clamp(cos_t,-1.,1.))*180/3.14159265358979323846;
            assert(deg>=35-1e-6 && deg<=178+1e-6);
        }
        std::puts("ok 7 elbow side + hinge range");
    }
    {   // 8 blend: weights monotone toward the hand, blend-out reaches identity at 150 ms, a 1 m jump moves the offset <= 6 m/s * dt
        LiveBlend b;bool done=false;const Vec3 g{0,0,1};const Vec3 hand{.3,0,1};double prev=1e9;const double dt=1./90;double t=0;
        for(int i=0;i<30;++i,t+=dt) {const Vec3 off=b.step(t,true,g,hand,done);const double dist=length(g+off-hand);assert(dist<=prev+1e-12);prev=dist;}
        assert(prev<1e-6);
        const Vec3 settled=b.offset;const Vec3 hand2{1.3,0,1};
        const Vec3 off=b.step(t,true,g,hand2,done);assert(length(off-settled)<=slew_mps*dt+1e-9);
        Vec3 last=off;double tr=t;
        for(int i=0;i<8;++i) {tr+=dt;last=b.step(tr,false,g,hand2,done);}
        const double t_end=tr;(void)t_end;
        double over=tr-t;for(;!done && over<.5;over+=dt) {tr+=dt;last=b.step(tr,false,g,hand2,done);}
        assert(done && length(last)<1e-9 && over<.2);
        LiveBlend w0;assert(LiveBlend::weight(0)==0 && std::abs(LiveBlend::weight(.075)-.5)<1e-12 && LiveBlend::weight(.15)==1);(void)w0;
        std::puts("ok 8 blend");
    }
    {   // 9 continuity: a target sweeping a 0.5 m circle at 90 Hz changes no joint by more than 12 deg per frame
        for(const auto& k:cases()) {
            const auto l=*capture_grip(anim,k.part,k.right,k.anchor);const Vec3 g0=grip_of(anim,joints_of(k.part,k.right).held,l);
            LiveChain prev=anim;double worst=0;
            for(int i=0;i<=180;++i) {
                const double a=i*2*3.14159265358979323846/180*(.5);   // half a turn in 2 s of 90 Hz frames
                const Vec3 t=g0+Vec3{0,.25*std::cos(a)-.25,.25*std::sin(a)};
                const auto o=solve_live(anim,k.part,k.right,l,t);assert(o.valid);
                if(i) for(int j=3;j<18;++j) {const double dd=local_dev(o.solved,prev,j)*180/3.14159265358979323846;if(dd>8) std::printf("   frame %d joint %d step %.1f  |T-S| %.3f miss %.3f\n",i,j,dd,length(t-anim.j[static_cast<std::size_t>(joints_of(k.part,k.right).arm)].p),o.miss);worst=std::max(worst,dd);}
                prev=o.solved;
            }
            std::printf("  part %d right %d worst frame step %.2f deg\n",static_cast<int>(k.part),k.right?1:0,worst);std::fflush(stdout);
            assert(worst<12);
        }
        std::puts("ok 9 continuity");
    }
    {   // 10 the hook-side class without a hook: nothing installed, begin refuses, status JSON is well formed, a grip answer needs a hold
        assert(!NativeLivePose::installed() && !NativeLivePose::grip(0));
        NativeLivePose::release(0,true);NativeLivePose::publish(1,{});
        {   // v1655 hand-off: a hold start with no hook is refused WITH a reason (the status counter), never silently
            auto none=[](std::uintptr_t,void*,std::size_t) {return false;};
            assert(!NativeLivePose::begin(none,0,0,0x1000,7,6,Vec3{},Vec3{}) && std::string(NativeLivePose::last_refusal())=="no_hook");
            const auto r=NativeLivePose::json();assert(r.find("\"no_hook\":1")!=std::string::npos && r.find("\"last_start\":\"no_hook\"")!=std::string::npos);
        }
        const auto j=NativeLivePose::json();assert(j.find("\"installed\":false")!=std::string::npos && j.find("\"refusals\":{")!=std::string::npos && j.front()=='{' && j.back()=='}');
        std::puts("ok 10 native_live_pose idle");
    }
    {   // 11 G5 limits: 2000 random targets (up to 1.4 m out) on every arm/leg part: finite, lengths and orthonormality kept, hinge 35..178 deg (knee 30..178),
        // swing cone + twist cap respected, a leg never moves the spine/pelvis/arms, an arm never moves the legs
        std::mt19937 rng(11);std::uniform_real_distribution<double> u(-1,1);const double pi=3.14159265358979323846;int n=0;
        struct K {LivePart part;bool right;};
        for(const K k:{K{LivePart::forearm,false},K{LivePart::forearm,true},K{LivePart::upper_arm,false},K{LivePart::shin,false},K{LivePart::shin,true},K{LivePart::thigh,false},K{LivePart::thigh,true}}) {
            const auto jn=joints_of(k.part,k.right);const bool leg=k.part==LivePart::shin || k.part==LivePart::thigh;
            const auto anchor=leg?(anim.j[static_cast<std::size_t>(jn.held)].p+anim.j[static_cast<std::size_t>(jn.held+1)].p)*.5:(anim.j[static_cast<std::size_t>(jn.held)].p+anim.j[static_cast<std::size_t>(jn.held+1)].p)*.5;
            const auto l=capture_grip(anim,k.part,k.right,anchor);assert(l);
            const Vec3 base=anim.j[static_cast<std::size_t>(jn.arm)].p;
            for(int i=0;i<286;++i,++n) {
                const Vec3 t=base+Vec3{u(rng),u(rng),u(rng)}*1.4;
                const auto o=solve_live(anim,k.part,k.right,*l,t);assert(o.valid && std::isfinite(o.miss));
                for(int j=3;j<26;++j) {const int p=parent_of[static_cast<std::size_t>(j)];
                    if(j>=19 && j<=25 && j!=jn.arm && j!=jn.elbow && (j!=jn.wrist) && !(j==jn.wrist+1)) {}   // untouched legs are checked below
                    if(j<=10 || (j>=11&&j<=18) || (j>=19&&j<=22+4)) assert(std::abs(len(o.solved,j,p)-len(anim,j,p))<1e-6 && orthonormal(o.solved.j[static_cast<std::size_t>(j)]));}
                if(k.part==LivePart::forearm || k.part==LivePart::shin) {
                    const Vec3 S=o.solved.j[static_cast<std::size_t>(jn.arm)].p,E=o.solved.j[static_cast<std::size_t>(jn.elbow)].p,Gp=o.grip;
                    const double la=length(S-E),lb=length(Gp-E);const double deg=std::acos(std::clamp(dot(S-E,Gp-E)/(la*lb),-1.,1.))*180/pi;
                    assert(deg>=(leg?30:35)-1e-4 && deg<=178+1e-6);
                }
                const double cone=leg?hip_cone_rad+leg_twist_rad:shoulder_cone_rad+arm_twist_rad;
                assert(local_dev(o.solved,anim,jn.arm)<=cone+1e-6);
                if(leg) for(int j=0;j<=18;++j) assert(row_dev(o.solved,anim,j)==0);
                else for(int j=18;j<27;++j) assert(row_dev(o.solved,anim,j)==0);
                if(leg) {const int other=jn.arm==19?23:19;for(int j=other;j<other+4;++j) assert(row_dev(o.solved,anim,j)==0);}
                if(leg) {   // the knee keeps its animated bend side (forward, +X) while the limb is not straight
                    const Vec3 S=o.solved.j[static_cast<std::size_t>(jn.arm)].p,E=o.solved.j[static_cast<std::size_t>(jn.elbow)].p,Gp=o.grip;
                    if(k.part==LivePart::shin && length(Gp-S)<.95*(length(S-E)+length(Gp-E))) {
                        const Vec3 d=unit(Gp-S);const Vec3 bend=(E-S)-d*dot(E-S,d);
                        const Vec3 bend0=(anim.j[static_cast<std::size_t>(jn.elbow)].p-anim.j[static_cast<std::size_t>(jn.arm)].p)-d*dot(anim.j[static_cast<std::size_t>(jn.elbow)].p-anim.j[static_cast<std::size_t>(jn.arm)].p,d);
                        assert(dot(bend,bend0)>-1e-9 || length(bend)<1e-3);
                    }
                }
            }
        }
        std::printf("ok 11 limits: hinge, cone, twist, side, untouched joints (%d targets, arms + legs)\n",n);
    }
    {   // 12 over-reach: the spine falloff engages (root to leaf, under its caps), the part gives at most give_m past its reach and never past a near-straight limb,
        // the give grows smoothly (no jump), and the solved held point misses the target by the over-reach minus what the spine and give absorbed
        const auto l=*capture_grip(anim,LivePart::forearm,false,(anim.j[8].p+anim.j[9].p)*.5);
        const double la=len(anim,7,8),lb=length(grip_of(anim,8,l)-anim.j[8].p),R=std::max(reach_share*(la+lb),length(grip_of(anim,8,l)-anim.j[7].p));
        const Vec3 dir=unit(Vec3{.3,.9,-.3});double prev_ext=-1,worst_jump=0;
        for(double over=0;over<=.6;over+=.01) {
            const auto o=solve_live(anim,LivePart::forearm,false,l,anim.j[7].p+dir*(R+over));assert(o.valid);
            const double ext=length(o.grip-o.solved.j[7].p);   // the held point's reach from his (possibly moved) shoulder joint
            assert(ext<=R+give_m+1e-6 && ext<=la+lb+1e-9);
            if(over>.1) assert(o.miss<over-.001);   // something (spine / give) absorbed part of the over-reach
            if(prev_ext>=0) worst_jump=std::max(worst_jump,std::abs(ext-prev_ext));prev_ext=ext;
            if(over>=.15) assert(std::max({local_dev(o.solved,anim,3),local_dev(o.solved,anim,4),local_dev(o.solved,anim,5),local_dev(o.solved,anim,6)})>1e-3);
            assert(local_dev(o.solved,anim,3)<=.12+1e-6 && local_dev(o.solved,anim,4)<=.15+1e-6 && local_dev(o.solved,anim,5)<=.20+1e-6 && local_dev(o.solved,anim,6)<=.45+1e-6);
        }
        assert(worst_jump<.012);   // 1 cm of over-reach never moves the held point by more than 1.2 cm (give slope <= 1, the spine adds a little)
        const auto far=solve_live(anim,LivePart::forearm,false,l,anim.j[7].p+dir*(R+.5));
        assert(length(far.grip-far.solved.j[7].p)>R+.005);   // the give is really there at a large over-reach (this short fixture arm tops out at its 168 deg stretch)
        std::printf("ok 12 over-reach: spine falloff + give (worst 1 cm step -> %.1f mm)\n",worst_jump*1000);
    }
    {   // 13 blend timing: in = smoothstep over 150 ms (half at 75 ms, full at 150 ms), out = same length, done in 150 ms (+ one 90 Hz frame), no output before the hold starts
        LiveBlend b;bool done=false;const Vec3 g{0,0,1},hand{.1,0,1};const double dt=1./600;
        double t=0;Vec3 off{};double half_at=-1,full_at=-1;
        for(;t<.4;t+=dt) {off=b.step(t,true,g,hand,done);const double f=length(off)/.1;if(half_at<0 && f>=.5) half_at=t;if(full_at<0 && f>=.999) full_at=t;}
        assert(std::abs(half_at-.075)<.01 && std::abs(full_at-.15)<.012);
        double rel=0;for(;!done && rel<.5;rel+=dt) b.step(t+rel,false,g,hand,done);
        assert(done && std::abs(rel-blend_s)<.012);
        std::printf("ok 13 blend timing (half %.3f s, full %.3f s, out %.3f s)\n",half_at,full_at,rel);
    }
    std::puts("live_npc_pose_check: all passed");
}
