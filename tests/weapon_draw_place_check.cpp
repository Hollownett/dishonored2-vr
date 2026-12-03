// v1106 (round 6): the held weapon's draw-time RIGID BINDING. A writer (or the copy service) states the weapon frame F and the exact hand
// frame H_read it composed it from; G = inverse(H_read) * F is learned once per (weapon, hand, grip), validated, and kept. Every draw of
// the weapon then becomes H_image * G, where H_image is the hand THIS render draws, in every eye pass, with the previous rows from the
// previous render's drawn hand. The lab covers native, crossed and copied weapons, a G that is never re-learned, a G refreshed on a
// regrip/weapon swap, true previous rows, identical depth/colour rows, two weapons that never swap, and an invalid G that leaves the
// engine's rows in place (counted) until a valid one exists.
#include "../src/weapon_draw_place.hpp"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>

using namespace d2vr::weapon_draw;
static int failures=0;
#define CHECK(c) do{if(!(c)){std::printf("FAIL %s:%d %s\n",__FILE__,__LINE__,#c);++failures;}}while(0)

static Mat rot(double ax,double ay,double az,double angle) {
    const double n=std::sqrt(ax*ax+ay*ay+az*az);ax/=n;ay/=n;az/=n;
    const double c=std::cos(angle),s=std::sin(angle),t=1-c;
    Mat m=identity();
    m[0]=t*ax*ax+c;m[1]=t*ax*ay-s*az;m[2]=t*ax*az+s*ay;
    m[4]=t*ax*ay+s*az;m[5]=t*ay*ay+c;m[6]=t*ay*az-s*ax;
    m[8]=t*ax*az-s*ay;m[9]=t*ay*az+s*ax;m[10]=t*az*az+c;
    return m;
}
static Mat rigid(Mat r,double x,double y,double z) {r[3]=x;r[7]=y;r[11]=z;return r;}
static Mat inv(const Mat& m) {Mat o{};CHECK(inverse(m,o));return o;}
static std::array<float,15> raw_of(const Mat& m) {
    std::array<float,15> f{};
    for(int r=0;r<3;++r) f[static_cast<std::size_t>(r)]=float(m[static_cast<std::size_t>(r*4+3)]);
    for(int c=0;c<3;++c) for(int r=0;r<3;++r) f[static_cast<std::size_t>(3+c*3+r)]=float(m[static_cast<std::size_t>(r*4+c)]);
    f[12]=f[13]=f[14]=1;
    return f;
}
static std::array<float,16> floats(const Mat& m) {std::array<float,16> f{};for(std::size_t i=0;i<16;++i) f[i]=float(m[i]);return f;}
static double dist(const Mat& a,const Mat& b) {return std::hypot(a[3]-b[3],std::hypot(a[7]-b[7],a[11]-b[11]));}
static bool same_rows(const float* a,const float* b,double tolerance=0) {
    for(int i=0;i<16;++i) if(!(std::abs(double(a[i])-double(b[i]))<=tolerance)) return false;
    return true;
}
static double worst_rows(const float* a,const float* b) {
    double w=0;for(int i=0;i<16;++i) w=std::max(w,std::abs(double(a[i])-double(b[i])));return w;
}
static Mat y180() {Mat m=identity();m[0]=-1;m[10]=-1;return m;}
static Mat mirror_grip(const Mat& m) {   // held_copy::mirror in matrix form: diag(1,-1,1) * R * diag(1,-1,1), y negated
    Mat s=identity();s[5]=-1;
    Mat out=mul(mul(s,m),s);
    out[7]=-m[7];
    return out;
}

// Reverse-Z infinite projection with jitter, times the eye view (the float VP is what the engine stores).
static Mat vp_of(const Mat& eye_pose,int frame) {
    Mat p{};p[0]=1.2;p[2]=.1+.0007*std::sin(frame*1.7);p[5]=1.6;p[6]=-.05+.0007*std::cos(frame*2.3);
    p[10]=1;p[11]=.05;p[15]=1;   // invertible, constant clip w=1: the lab checks the placement algebra, not a perspective
    return mul(p,inv(eye_pose));
}
struct Wp {Mat vp[2]{},inv[2]{};};
static std::map<std::uint32_t,Wp> frames_seen;
static const Views* provider(std::uint32_t frame,std::uint32_t previous0,std::uint32_t previous1) {
    static Views v;
    v=Views{};v.prev_frame[0]=previous0;v.prev_frame[1]=previous1;
    const auto it=frames_seen.find(frame);if(it==frames_seen.end()) return nullptr;
    for(unsigned e=0;e<2;++e) {v.ok[e]=true;v.vp[e]=it->second.vp[e];v.inv[e]=it->second.inv[e];}
    const std::uint32_t previous[2]={previous0,previous1};
    for(unsigned s=0;s<2;++s) if(previous[s]) if(const auto p=frames_seen.find(previous[s]);p!=frames_seen.end())
        for(unsigned e=0;e<2;++e) {v.prev_ok[s][e]=true;v.prev_vp[s][e]=p->second.vp[e];v.prev_inv[s][e]=p->second.inv[e];}
    return &v;
}
static Mat hand_at(int t,unsigned side) {
    return rigid(rot(0,0,1,.45+.8*t/90.0),-91.8,-92.5+.55*side,4.9+.02*std::sin(t*.3));
}
static Mat eye_pose(int t,unsigned eye) {
    Mat looking=identity();looking[0]=0;looking[2]=-1;looking[4]=-1;looking[5]=0;looking[6]=0;looking[9]=1;looking[10]=0; // forward = -Z
    const Mat head=mul(rigid(rot(0,0,1,.8*t/90.0),-91.8,-92.1,5.0),looking);   // 0.4 m beside the hand: every draw is in front
    return mul(head,mul(rigid(identity(),eye?.032:-.032,0,0),rot(0,0,1,eye?-.105:.105)));
}
// Publish one frame and return the bound per side plus the expected view rows of one part under each eye.
struct Published {std::uint32_t frame{};Mat raw[2]{};Mat bound[2]{};bool have[2]{};};
static Published publish_frame(std::uint32_t frame,const Mat& f0,bool have0,const Mat& b0,const Mat& f1,bool have1,const Mat& b1,int view_t) {
    Published p;p.frame=frame;p.raw[0]=f0;p.raw[1]=f1;p.have[0]=have0;p.have[1]=have1;p.bound[0]=b0;p.bound[1]=b1;
    Wp w;for(unsigned e=0;e<2;++e) {w.vp[e]=vp_of(eye_pose(view_t,e),view_t);w.inv[e]=inv(w.vp[e]);}
    frames_seen[frame]=w;
    std::array<std::array<float,15>,2> raw{};
    std::array<Mat,2> bound{};
    std::array<const float*,2> raw_ptr{};
    std::array<const Mat*,2> bound_ptr{};
    if(have0) {raw[0]=raw_of(f0);raw_ptr[0]=raw[0].data();bound[0]=b0;bound_ptr[0]=&bound[0];}
    if(have1) {raw[1]=raw_of(f1);raw_ptr[1]=raw[1].data();bound[1]=b1;bound_ptr[1]=&bound[1];}
    Place::publish_bound(frame,raw_ptr,bound_ptr);
    return p;
}
static void check_placed(const Published& p,unsigned side,const Mat& part,const char* tag) {
    const Wp& w=frames_seen.at(p.frame);
    const unsigned e=1;
    const Mat f=p.raw[side],b=p.bound[side];
    const Mat model=mul(f,part);
    const auto c=floats(mul(w.vp[e],model));
    std::array<float,16> o{},q{};
    const Result r=Place::place(p.frame,provider,c.data(),nullptr,o.data(),q.data(),-1,int(e));
    const Mat want=mul(mul(w.vp[e],b),part);
    const double err=worst_rows(o.data(),floats(want).data());
    if(!(r.side==int(side) && r.stage==placed_pass && err<2e-4)) {
        const auto* sl=Place::slot_of(p.frame);
        std::printf("FAIL %s side=%u got side=%d stage=%u err=%.2e w=%.4f slot=[%d/%d %d/%d]\n",tag,side,r.side,unsigned(r.stage),err,double(c[15]),
            int(sl&&sl->side[0].valid),int(sl&&sl->side[0].bound),int(sl&&sl->side[1].valid),int(sl&&sl->side[1].bound));
        ++failures;
    }
}

// ---- v1239: a held thing drawn from another engine tick than the publisher read. Ticks are 11 ms; the publisher reads tick n at render n,
// a draw is composed from tick n-lag (lag > 0: an older tick, matched by the read ring; lag < 0: a newer one, only the predicted match).
static const double tick_s=.011;
static Mat held_pose(double t,double v,double w_deg,const Mat& start) {   // translates along (0.8,0.6,0) at v, turns about (.3,.2,1) at w
    Mat m=mul(rot(.3,.2,1,w_deg/57.29577951308232*t),start);
    m[3]=start[3]+.8*v*t;m[7]=start[7]+.6*v*t;m[11]=start[11];return m;
}
static void publish_held(std::uint32_t frame,const Mat& f,const Mat& b,std::uintptr_t id,int render) {
    Wp w;for(unsigned e=0;e<2;++e) {w.vp[e]=vp_of(eye_pose(render,e),render);w.inv[e]=inv(w.vp[e]);}
    frames_seen[frame]=w;
    const auto raw=raw_of(f);std::array<const float*,2> rp{raw.data(),nullptr};std::array<const Mat*,2> bp{&b,nullptr};
    Place::stage(0,Place::kind_prop);
    Place::publish_bound(frame,rp,bp,{.5,0.},{id,0},render*tick_s);
}
// One draw of model m in eye e; true when placed, with the world error of the placement against `want` (B * part) and of the previous rows.
static Result draw_held(std::uint32_t frame,const Mat& m,unsigned e,const Mat* want,double& err,const Mat* want_prev=nullptr,double* err_prev=nullptr) {
    const Wp& w=frames_seen.at(frame);
    const auto c=floats(mul(w.vp[e],m));std::array<float,16> o{},q{};
    const Result r=Place::place(frame,provider,c.data(),nullptr,o.data(),q.data(),-1,int(e),nullptr,0x1239);
    err=0;
    if(r.side>=0 && want) {
        const auto got=Place::model_rows(w.inv[e].data(),o.data());
        for(std::size_t i=0;i<12;++i) err=std::max(err,std::abs(got[i]-(*want)[i]));
        if(want_prev && err_prev) {const auto it=frames_seen.find(frame-1);if(it!=frames_seen.end()) *err_prev=std::max(*err_prev,worst_rows(q.data(),floats(mul(it->second.vp[e],*want_prev)).data()));}
    }
    return r;
}
// v1320: a held thing's draw the engine composed with this eye's PREVIOUS view-projection (the head turning) is matched through that view
// and placed at B * part under the current one; with the match off it is not placed (it stayed at the game's pose)
static void v1320_stale_view_lab(const Mat& part) {
    const Mat hold=rigid(rot(1,0,0,.2),.03,-.02,.01),start=rigid(rot(0,0,1,.4),-91.7,-92.4,4.9);
    int placed[2]{},draws=0;double worst=0,worst_off=0;
    for(int pass=0;pass<2;++pass) {
        Place::clear();Place::stale_view_match.store(pass==0);
        std::uint32_t frame=36000+static_cast<std::uint32_t>(pass)*100;
        for(int n=0;n<30;++n,++frame) {
            const Mat f=held_pose(n*tick_s,2.,120.,start),b=mul(f,hold);
            publish_held(frame,f,b,0xb000+static_cast<std::uintptr_t>(pass),n*6);   // the head turns 4.8 deg a render
            if(n<3) continue;
            const Mat m=mul(f,part),want=mul(b,part);
            const bool stale=n>=12 && n%4!=0;   // current-view draws settle L (the engine's exact draws), then 3 in 4 composed with the stale view
            for(unsigned e=0;e<2;++e) {
                const Wp& w=frames_seen.at(frame);const Wp& before=frames_seen.at(frame-1);
                if(!stale) {const auto c=floats(mul(w.vp[e],m));std::array<float,16> o{},q{};Place::place(frame,provider,c.data(),nullptr,o.data(),q.data(),-1,int(e),nullptr,0x1239);continue;}
                const auto c=floats(mul(before.vp[e],m));std::array<float,16> o{},q{};
                const Result r=Place::place(frame,provider,c.data(),nullptr,o.data(),q.data(),-1,int(e),nullptr,0x1239);
                if(!pass) ++draws;
                if(r.side!=0) continue;
                ++placed[pass];
                {const auto got=Place::model_rows(w.inv[e].data(),o.data());double& wr=pass?worst_off:worst;for(std::size_t i=0;i<12;++i) wr=std::max(wr,std::abs(got[i]-want[i]));}
            }
        }
    }
    Place::stale_view_match.store(true);
    std::printf("v1320 stale-view held draws: placed %d of %d, worst %.2e (match off: %d placed by prediction, worst %.2e); %llu stale matches\n",placed[0],draws,worst,placed[1],worst_off,
        static_cast<unsigned long long>(Place::stale_view_matches_.load()));
    CHECK(placed[0]==draws && worst<2e-4 && Place::stale_view_matches_.load()>=static_cast<std::uint64_t>(draws));
}
static bool old_match(const Mat& m,const Mat& f_now,const Mat& f_prev) {   // what v1238 could match: F or the previous read, axes within 0.004
    Place::Rows r{};for(std::size_t i=0;i<12;++i) r[i]=m[i];
    return Place::same_orientation(r,f_now,.004) || Place::same_orientation(r,f_prev,.004);
}
static void v1239_lab(const Mat& part) {
    const Mat hold=rigid(rot(1,0,0,.2),.03,-.02,.01);   // B = F * hold: the drawn hand is not the engine's frame
    const Mat start=rigid(rot(0,0,1,.4),-91.7,-92.4,4.9);
    std::uint32_t frame=30000;
    const int lags[5]={0,1,2,-1,-2};
    // A. speeds 0.5-6 m/s, turns 30-400 deg/s: every draw after the first three renders placed at B * part in both eyes
    {
        long draws=0,placed=0,old_unplaced=0,predicted=0,history=0;double worst=0,worst_prev=0,one_view_worst=0;long one_view=0;
        std::uintptr_t id=0xa000;
        for(const double v:{.5,2.,6.}) for(const double w_deg:{30.,120.,400.}) {
            Place::clear();++id;frame+=100;
            for(int n=0;n<45;++n,++frame) {
                const Mat f=held_pose(n*tick_s,v,w_deg,start),b=mul(f,hold);
                publish_held(frame,f,b,id,n);
                const int lag=n<3?0:lags[n%5];
                const Mat m=mul(held_pose((n-lag)*tick_s,v,w_deg,start),part),want=mul(b,part);
                const Mat want_prev=mul(mul(held_pose((n-1)*tick_s,v,w_deg,start),hold),part);
                for(unsigned e=0;e<2;++e) {
                    double err=0;
                    const Result r=draw_held(frame,m,e,&want,err,n>3?&want_prev:nullptr,&worst_prev);
                    if(n<3) continue;
                    ++draws;placed+=r.side==0;worst=std::max(worst,err);predicted+=r.predicted;history+=r.side==0 && !r.predicted && r.age>=2;
                    if(!old_match(m,f,held_pose((n-1)*tick_s,v,w_deg,start))) ++old_unplaced;
                }
                if(n>=3) {   // performance mode: the same draw in one view
                    const Wp& wp=frames_seen.at(frame);const auto c=floats(mul(wp.vp[1],m));std::array<float,16> o{},q{};bool own=false;
                    const Result r=Place::place_one_view(wp.vp[1],wp.vp[1],c.data(),o.data(),q.data(),own,nullptr,0x1239);
                    if(r.side==0) {++one_view;const auto got=Place::model_rows(wp.inv[1].data(),o.data());for(std::size_t i=0;i<12;++i) one_view_worst=std::max(one_view_worst,std::abs(got[i]-want[i]));}
                }
            }
        }
        std::printf("v1239 moving held thing: draws=%ld before(v1238 unmatched)=%ld after placed=%ld (history %ld, predicted %ld) worst=%.2e m prev worst=%.2e one-view %ld/%ld worst=%.2e\n",
            draws,old_unplaced,placed,history,predicted,worst,worst_prev,one_view,draws/2,one_view_worst);
        CHECK(placed==draws && worst<1e-4 && worst_prev<2e-4 && old_unplaced>draws/2 && one_view==draws/2 && one_view_worst<1e-4);
    }
    // B. the first renders of a hold: a newer-tick draw stays unplaced until L settled from exact draws (as v1238), then is predicted
    {
        Place::clear();frame+=100;bool early_unplaced=true,exact_ok=true,late_ok=true;
        for(int n=0;n<12;++n,++frame) {
            const Mat f=held_pose(n*tick_s,2,120,start),b=mul(f,hold);publish_held(frame,f,b,0xb001,n);
            const int lag=n<3?-1:n<6?0:-1;const Mat m=mul(held_pose((n-lag)*tick_s,2,120,start),part),want=mul(b,part);
            for(unsigned e=0;e<2;++e) {
                double err=0;const Result r=draw_held(frame,m,e,&want,err);
                if(n<3) early_unplaced=early_unplaced && r.side<0;
                else if(n<6) exact_ok=exact_ok && r.side==0 && !r.predicted && err<1e-4;
                else late_ok=late_ok && r.side==0 && r.predicted && err<1e-4;
            }
        }
        std::printf("v1239 hold start: renders 0-2 newer-tick unplaced=%d, 3-5 exact=%d, 6+ predicted=%d\n",int(early_unplaced),int(exact_ok),int(late_ok));
        CHECK(early_unplaced && exact_ok && late_ok);
    }
    // C/D/E. other objects of the same key, drawn BEFORE the held one in every eye pass: never placed; the held one always placed after settle
    const auto twins=[&](const char* tag,double v,double w_deg,const Mat& held_start,auto&& other_of,int renders) {
        Place::clear();frame+=100;long other_placed=0,held_placed=0,held_draws=0;
        for(int n=0;n<renders;++n,++frame) {
            const Mat f=held_pose(n*tick_s,v,w_deg,held_start),b=mul(f,hold);publish_held(frame,f,b,0xc000+static_cast<std::uintptr_t>(renders),n);
            const int lag=n<3?0:lags[n%5];const Mat m=mul(held_pose((n-lag)*tick_s,v,w_deg,held_start),part),want=mul(b,part);
            const Mat o=other_of(n);
            for(unsigned e=0;e<2;++e) {
                double err=0;
                other_placed+=draw_held(frame,mul(o,part),e,nullptr,err).side>=0;
                const Result r=draw_held(frame,m,e,&want,err);
                if(n>=3) {++held_draws;held_placed+=r.side==0 && err<1e-4;}
            }
        }
        std::printf("v1239 %s: other placed %ld, held placed %ld/%ld\n",tag,other_placed,held_placed,held_draws);
        CHECK(other_placed==0 && held_placed==held_draws);
    };
    {   // C: a resting twin 12 cm from a held plate moving on a 4 cm circle (1 m/s, 120 deg/s), its axes 5 degrees off the held one's start
        const Mat rest=rigid(mul(rot(1,0,0,5/57.29577951308232),start),start[3]+.12,start[7],start[11]);
        Place::clear();frame+=100;long other_placed=0,held_placed=0,held_draws=0;
        for(int n=0;n<60;++n,++frame) {
            const auto circle=[&](int k) {const double a=k*tick_s*25.;Mat m=mul(rot(.3,.2,1,120/57.29577951308232*k*tick_s),start);m[3]=start[3]+.04*std::cos(a);m[7]=start[7]+.04*std::sin(a);m[11]=start[11];return m;};
            const Mat f=circle(n),b=mul(f,hold);publish_held(frame,f,b,0xc001,n);
            const int lag=n<3?0:lags[n%5];const Mat m=mul(circle(n-lag),part),want=mul(b,part);
            for(unsigned e=0;e<2;++e) {
                double err=0;other_placed+=draw_held(frame,mul(rest,part),e,nullptr,err).side>=0;
                const Result r=draw_held(frame,m,e,&want,err);if(n>=3) {++held_draws;held_placed+=r.side==0 && err<1e-4;}
            }
        }
        std::printf("v1239 resting twin 12 cm: other placed %ld, held placed %ld/%ld\n",other_placed,held_placed,held_draws);
        CHECK(other_placed==0 && held_placed==held_draws);
    }
    {   // D: the held plate (2 m/s, 120 deg/s) passes a resting twin at 5 cm; the twin's axes are the held one's at the closest pass, 3 degrees off
        const double pass_t=14*tick_s;const Mat at=held_pose(pass_t,2,120,start);
        const Mat rest=rigid(mul(rot(1,0,0,3/57.29577951308232),at),at[3]-.6*.05,at[7]+.8*.05,at[11]);
        twins("twin passed at 5 cm",2,120,start,[&](int) {return rest;},30);
    }
    {   // E: an object of the same key 0.3 m away moving with the held one but turning differently (about x, 200 deg/s, 90 degrees off)
        twins("turning object 0.3 m away",2,120,start,[&](int n) {
            Mat m=mul(rot(1,0,0,(90+200*n*tick_s)/57.29577951308232),start);const Mat f=held_pose(n*tick_s,2,120,start);
            m[3]=f[3]-.18;m[7]=f[7]+.24;m[11]=f[11];return m;},45);
    }
    std::printf("v1239 status: %s\n",Place::census_json().c_str());
}

// ---- v1284 (plan C1, section 4.2): G learned while the player MOVES. A writer note is composed on the game tick: read = the arm model's frame of
// that tick * the hand joint; the drawn hand is this render's, one tick of locomotion later (the rig moved, the hand did not move in it). Before
// (world comparison, 3 cm / 0.14 rad): at speed * tick > 3 cm no note ever passes and G is never learned. After (WriteLog::pick carry): the read
// carried by its own arm model's motion to this render's Setup frame is the drawn hand: two agreeing notes, bound at the second render.
static Mat arm_at(double t,double v,double yaw_dps) {   // the arm model frame while walking along (0.8,0.6) at v m/s and turning at yaw_dps
    Mat a=mul(rot(0,0,1,yaw_dps/57.29577951308232*t),rigid(rot(0,0,1,.4),0,0,0));
    a[3]=-91.8+.8*v*t;a[7]=-92.5+.6*v*t;a[11]=4.9;return a;
}
static int learn_renders(double v,double yaw_dps,double tick,bool carry,double hand_step_m,int& picked_carried) {
    Binder::clear();
    const Mat j=rigid(rot(.2,.1,1,.6),.35,-.18,-.42),ge=rigid(rot(.3,.5,.2,.7),.04,-.02,.06);   // the hand joint in the arm frame; the engine's item offset
    const std::uintptr_t arm_model=0xa4a0,weapon=0x5150;picked_carried=0;
    for(int n=0;n<10;++n) {
        const double t_note=n*tick,t_draw=(n+1)*tick;
        Mat jn=j;jn[3]+=hand_step_m*n;Mat jd=j;jd[3]+=hand_step_m*(n+1);   // hand_step_m: the hand moves in the rig between the note and the render
        Write w{};w.serial=static_cast<std::uint64_t>(n+1);w.engine_side=0;w.kind=write_engine;w.frame=static_cast<std::uint64_t>(n);
        w.read=mul(arm_at(t_note,v,yaw_dps),jn);w.arm=arm_model;w.arm_frame=arm_at(t_note,v,yaw_dps);w.arm_ok=true;
        const Mat drawn=mul(arm_at(t_draw,v,yaw_dps),jd),f=mul(w.read,ge);   // F: the composition of that note
        const WriteLog::ArmNow arms[2]={{arm_model,arm_at(t_draw,v,yaw_dps),true},{0xb5b0,arm_at(t_draw,v,yaw_dps),true}};
        const auto p=WriteLog::pick(&w,1,drawn,arms,2,nullptr,carry);
        GripCandidate c{};if(p.index>=0) candidate_from_read(w.read,f,c,weapon,write_engine,space_joint59,w.serial,w.frame);
        if(p.how==2) ++picked_carried;
        if(Binder::observe(0,c,weapon,write_engine,space_joint59)) {
            Mat b{};CHECK(Binder::frame(0,drawn,b) && dist(b,mul(drawn,ge))<1e-9 && angle(b,mul(drawn,ge))<1e-9);   // the true G: the weapon in the drawn hand
            return n+1;
        }
    }
    return -1;
}
static void v1284_note_carry_lab() {
    std::printf("v1284 C1 note carry (renders to bind G; -1 = never in 10; note one tick older than the drawn hand):\n");
    for(const double tick:{1/90.,1/45.}) for(const double v:{1.5,4.,7.}) for(const double yaw:{0.,120.}) {
        int carried=0;
        const int before=learn_renders(v,yaw,tick,false,0,carried),after=learn_renders(v,yaw,tick,true,0,carried);
        const double step_mm=v*tick*1000.;
        std::printf("  tick %.1f ms  %.1f m/s  turn %3.0f deg/s  (%.1f mm/tick): before %2d  after %2d (carried notes %d)\n",tick*1000.,v,yaw,step_mm,before,after,carried);
        CHECK(after>=1 && after<=2);
        if(step_mm>30.) CHECK(before<0);   // the world comparison never passes once a tick of locomotion exceeds 3 cm
    }
    {   // the hand itself moves 5 cm between the note and the render: refused with the carry too (standing and walking)
        int carried=0;
        CHECK(learn_renders(0,0,1/90.,true,.05,carried)<0 && learn_renders(4,0,1/90.,true,.05,carried)<0);
        // a note whose arm model is not one of this render's arms is never carried
        Binder::clear();
        Write w{};w.read=mul(arm_at(0,4,0),rigid(identity(),.3,0,0));w.arm=0xdead;w.arm_frame=arm_at(0,4,0);w.arm_ok=true;
        const WriteLog::ArmNow arms[1]={{0xa4a0,arm_at(1/90.,4,0),true}};
        CHECK(WriteLog::pick(&w,1,mul(arm_at(1/90.,4,0),rigid(identity(),.3,0,0)),arms,1,nullptr,true).index<0);
        // a note written after F was read (serial above the bound) is never carried, though it would match
        Write wn{};wn.serial=50;wn.read=mul(arm_at(0,4,0),rigid(identity(),.3,0,0));wn.arm=0xa4a0;wn.arm_frame=arm_at(0,4,0);wn.arm_ok=true;
        const Mat drawn_n=mul(arm_at(1/90.,4,0),rigid(identity(),.3,0,0));
        CHECK(WriteLog::pick(&wn,1,drawn_n,arms,1,nullptr,true,50).index==0 && WriteLog::pick(&wn,1,drawn_n,arms,1,nullptr,true,49).index<0);
        std::printf("  5 cm hand motion between note and render: refused (standing and walking); unknown arm model: no carry\n");
    }
}
// ---- v1284 (plan C3): a native weapon alternating between its own arm (engine) and the other hand (crossed) 50 times: after the first learn of
// each, no render without G - also with no writer note at all on the way back (the binder keeps or recalls G per physical hand).
static void v1284_cross_recall_lab() {
    Binder::clear();
    const std::uintptr_t x=0x7a00,y=0x7b00;
    const Mat read0=hand_at(10,0),read1=hand_at(10,1),g0=rigid(rot(.2,.6,.3,.4),.04,-.02,.03),g1=mul(y180(),g0);
    int skips_after_first=0,first_skips=0;
    for(int round=0;round<50;++round) {
        for(unsigned hand=0;hand<2;++hand) for(int r=0;r<2;++r) {
            GripCandidate c{};
            if(round==0) candidate_from_read(hand?read1:read0,mul(hand?read1:read0,hand?g1:g0),c,x,hand?write_cross:write_engine,space_joint59,static_cast<std::uint64_t>(round*4+r+1),0);
            const bool b=Binder::observe(hand,c,x,hand?write_cross:write_engine,space_joint59);Binder::idle(hand^1u);
            if(!b) {if(round) ++skips_after_first;else ++first_skips;}
        }
        if(round==25) {   // hand 0 holds another weapon for a while (its G replaced), then X comes back with no note: recalled
            GripCandidate c{};candidate_from_read(read0,mul(read0,g1),c,y,write_engine,space_joint59,900,0);
            Binder::observe(0,c,y,write_engine,space_joint59);Binder::observe(0,c,y,write_engine,space_joint59);
        }
    }
    std::printf("v1284 C3 engine<->cross x50: unbound renders while learning %d, after %d (recalls %llu/%llu)\n",first_skips,skips_after_first,
        static_cast<unsigned long long>(Binder::recalls(0)),static_cast<unsigned long long>(Binder::recalls(1)));
    CHECK(first_skips==2 && skips_after_first==0 && Binder::recalls(0)>=1);
}
// ---- v1284 (plan B1): the sphere cull. Every placement in this lab already runs with Place::cull on (default); here: a draw 1 m from a weapon's F
// (reach 0.8, no children) is culled before any inverse, one at 0.75 m is not; the cull off answers as before.
static void v1284_cull_lab(const Mat& part) {
    Binder::clear();Place::clear();
    const Mat f=rigid(rot(0,0,1,.5),-91.7,-92.4,4.9),b=mul(f,rigid(identity(),.01,0,0));
    publish_frame(1500,f,true,b,Mat{},false,Mat{},40);
    // a real projection (the lab's other cases use an affine one): reverse-Z infinite, z row (0,0,0,near), w = depth; the camera 0.5 m behind F
    Mat eye=identity();   // columns: right (-y), up (+z), forward (+x), position
    eye[0]=0;eye[4]=-1;eye[8]=0;eye[1]=0;eye[5]=0;eye[9]=1;eye[2]=1;eye[6]=0;eye[10]=0;eye[3]=f[3]-.5;eye[7]=f[7];eye[11]=f[11]+.1;
    Mat proj{};proj[0]=1.2;proj[5]=1.6;proj[11]=.05;proj[14]=1;
    const Mat vp=mul(proj,inv(eye));
    const auto at=[&](double dx,double dy,double dz) {Mat m=mul(f,part);m[3]=f[3]+dx;m[7]=f[7]+dy;m[11]=f[11]+dz;return floats(mul(vp,m));};
    const auto on=floats(mul(vp,mul(f,part)));
    bool culled=true,kept=true;
    for(const auto& d:{std::array<double,3>{1,0,0},{0,1,0},{0,0,1},{0,0,-1},{0,-1,0}}) culled=culled && !Place::near_any(vp,at(d[0],d[1],d[2]).data());
    for(const auto& d:{std::array<double,3>{.75,0,0},{0,.75,0},{0,0,.75},{.4,-.4,.4},{0,-.75,0}}) kept=kept && Place::near_any(vp,at(d[0],d[1],d[2]).data());
    CHECK(culled && kept && Place::near_any(vp,on.data()));
    const auto far1=at(0,1,0);
    std::array<float,16> o{},q{};bool own=false;
    CHECK(Place::place_one_view(vp,vp,on.data(),o.data(),q.data(),own,nullptr,0).side==0);
    CHECK(Place::place_one_view(vp,vp,far1.data(),o.data(),q.data(),own,nullptr,0).side<0);
    Place::cull.store(false);CHECK(Place::near_any(vp,far1.data()));Place::cull.store(true);
    // the cost of a near draw 1 m from the weapon: culled vs v1283's path (one thread, warm caches; the inverse is not cached in v1283)
    const auto t0=std::chrono::steady_clock::now();int n=0;
    for(int i=0;i<50000;++i) n+=Place::place_one_view(vp,vp,far1.data(),o.data(),q.data(),own,nullptr,0).side<0;
    const double culled_ns=std::chrono::duration<double,std::nano>(std::chrono::steady_clock::now()-t0).count()/50000.;
    Place::cull.store(false);
    const auto t1=std::chrono::steady_clock::now();
    for(int i=0;i<50000;++i) n+=Place::place_one_view(vp,vp,far1.data(),o.data(),q.data(),own,nullptr,0).side<0;
    const double uncull_ns=std::chrono::duration<double,std::nano>(std::chrono::steady_clock::now()-t1).count()/50000.;
    Place::cull.store(true);
    std::printf("v1284 B1 cull: 1 m (5 directions) culled, 0.75 m kept; a near draw 1 m away costs %.1f ns culled vs %.1f ns uncull (%d)\n",culled_ns,uncull_ns,n);
    CHECK(culled_ns<uncull_ns);
}
// ---- v1284 (plan C5): one-view previous rows from THIS eye's previous render at any gap (it was only "exactly two frames back")
static void v1284_own_prev_lab(const Mat& part) {
    Binder::clear();Place::clear();
    const auto f_at=[](int n) {return rigid(rot(0,0,1,.5+.02*n),-91.7+.01*n,-92.4,4.9);};
    const auto b_at=[&](int n) {return mul(f_at(n),rigid(identity(),.02,0,0));};
    for(int n=0;n<5;++n) publish_frame(1600u+static_cast<std::uint32_t>(n),f_at(n),true,b_at(n),Mat{},false,Mat{},50+n);
    const std::uint32_t frame=1604;const Wp& w=frames_seen.at(frame);const Mat prev_vp=frames_seen.at(1601).vp[1];
    const auto cur=floats(mul(w.vp[1],mul(f_at(4),part)));
    std::array<float,16> o{},q{};bool own=false;
    const Result r=Place::place_one_view(w.vp[1],prev_vp,cur.data(),o.data(),q.data(),own,nullptr,0,1601);   // the eye's previous render 3 frames back
    const double err=worst_rows(q.data(),floats(mul(mul(prev_vp,b_at(1)),part)).data());
    bool own_old=false;std::array<float,16> o2{},q2{};
    Place::place_one_view(w.vp[1],prev_vp,cur.data(),o2.data(),q2.data(),own_old,nullptr,0);   // unknown: the v1191 rule (two back = 1602)
    const double err_old=worst_rows(q2.data(),floats(mul(mul(prev_vp,b_at(2)),part)).data());
    std::printf("v1284 C5 own previous by eye: gap 3 placed=%d own=%d err %.2e; unknown eye -> v1191 rule own=%d err %.2e\n",r.side,int(own),err,int(own_old),err_old);
    CHECK(r.side==0 && own && err<2e-4 && own_old && err_old<2e-4);
}

// ---- v1304: a copy weapon's part bound at a fixed offset, moved by the engine from the copy's PREVIOUS frame (E_n = F_(n-1) * L): placed
// at B * L (its place on the weapon), not B * inverse(F_n) * E_n (beside the body by one frame of the hand's motion)
static void v1304_lagged_kid_lab() {
    const Mat l=rigid(rot(.3,.1,.2,.6),.05,.02,-.03),mesh=rigid(identity(),.01,0,.005),g=rigid(identity(),.02,0,0);
    const std::uintptr_t kid=0x5151;
    const auto f_at=[](int n) {return rigid(rot(0,0,1,.5+.03*n),-91.7+.03*n,-92.4+.01*n,4.9+.02*n);};   // ~3.7 cm and 1.7 deg a frame
    double worst_on=0,worst_off=0;int placed=0;
    for(int pass=0;pass<2;++pass) {
        Binder::clear();Place::clear();Place::child_rebase.store(pass==0);
        for(int n=0;n<14;++n) {
            const int at=n<4?0:n-3;   // 4 frames at rest (the place is learned), then moving with the part one frame behind
            const Mat f=f_at(at),e=mul(f_at(n<4?0:at-1),l),b=mul(f,g);
            const std::uint32_t frame=1700u+static_cast<std::uint32_t>(n+20*pass);
            Place::stage(0,Place::kind_weapon,&e,1,false,&kid);
            publish_frame(frame,f,true,b,Mat{},false,Mat{},60+n);
            if(n<5) continue;
            const Wp& w=frames_seen.at(frame);
            const auto cur=floats(mul(w.vp[1],mul(e,mesh)));std::array<float,16> o{},q{};bool own=false;
            const Result r=Place::place_one_view(w.vp[1],w.vp[1],cur.data(),o.data(),q.data(),own,nullptr,0);
            if(r.side!=0) continue;
            const double err=worst_rows(o.data(),floats(mul(w.vp[1],mul(mul(b,l),mesh))).data());
            double& worst=pass==0?worst_on:worst_off;worst=std::max(worst,err);if(pass==0) ++placed;
        }
    }
    Place::child_rebase.store(true);
    std::printf("v1304 lagged copy part: placed %d, row error at B*L %.2e (v1303 rule %.2e); %s\n",placed,worst_on,worst_off,Place::kid_json().c_str());
    CHECK(placed==9 && worst_on<2e-4 && worst_off>1e-2);
}

// v1317: a tracked hand is never at rest (the sims' scripted hands are): the copy's part (moved by the engine from the previous F) and a
// native's part (on this F) must find their place on the weapon while the hand moves with a changing step, and be drawn at B * L
static void v1317_kid_motion_lab() {
    const Mat l=rigid(rot(.3,.1,.2,.6),.05,.02,-.03),mesh=rigid(identity(),.01,0,.005),g=rigid(identity(),.02,0,0);
    const auto f_at=[](int n) {const double t=n+.35*std::sin(.9*n);   // 1.5-4 cm a frame, the step never the same twice
        return rigid(rot(0,0,1,.5+.02*t),-91.7+.03*t,-92.4+.01*t+.004*std::sin(1.7*n),4.9+.02*t);};
    double worst[2][2]{};int placed[2][2]{};
    for(int lagged=0;lagged<2;++lagged) for(int pass=0;pass<2;++pass) {
        Binder::clear();Place::clear();Place::kid_motion.store(pass==0);
        const std::uintptr_t kid=0x7171+static_cast<std::uintptr_t>(lagged*2+pass);
        for(int n=0;n<14;++n) {
            const Mat f=f_at(n),e=mul(lagged && n>0?f_at(n-1):f,l),b=mul(f,g);
            const std::uint32_t frame=1900u+static_cast<std::uint32_t>(n+20*(lagged*2+pass));
            Place::stage(0,Place::kind_weapon,&e,1,false,&kid);
            publish_frame(frame,f,true,b,Mat{},false,Mat{},80+n);
            if(n<4) continue;   // three publishes to learn
            const Wp& w=frames_seen.at(frame);
            const auto cur=floats(mul(w.vp[1],mul(e,mesh)));std::array<float,16> o{},q{};bool own=false;
            const Result r=Place::place_one_view(w.vp[1],w.vp[1],cur.data(),o.data(),q.data(),own,nullptr,0);
            if(r.side!=0) continue;
            worst[lagged][pass]=std::max(worst[lagged][pass],worst_rows(o.data(),floats(mul(w.vp[1],mul(mul(b,l),mesh))).data()));++placed[lagged][pass];
        }
    }
    Place::kid_motion.store(true);
    std::printf("v1317 parts in motion: copy part (lagging) placed %d err %.2e (v1316 rule %.2e), native part placed %d err %.2e (v1316 %.2e); %s\n",
        placed[1][0],worst[1][0],worst[1][1],placed[0][0],worst[0][0],worst[0][1],Place::kid_json().c_str());
    CHECK(placed[1][0]==10 && placed[0][0]==10 && worst[1][0]<2e-4 && worst[0][0]<2e-4 && worst[1][1]>1e-2);
}

// v1320: the paired (stereo) passes place a part like the one-view and shadow passes do: a lagging copy part at B * L, previous rows B_prev * L
static void v1320_paired_kid_lab() {
    const Mat l=rigid(rot(.3,.1,.2,.6),.05,.02,-.03),mesh=rigid(identity(),.01,0,.005),g=rigid(identity(),.02,0,0);
    const auto f_at=[](int n) {const double t=n+.35*std::sin(.9*n);return rigid(rot(0,0,1,.5+.02*t),-91.7+.03*t,-92.4+.01*t+.004*std::sin(1.7*n),4.9+.02*t);};
    Binder::clear();Place::clear();Place::kid_motion.store(true);
    const std::uintptr_t kid=0x7373;double worst=0,worst_prev=0,worst_v1319=0;int placed=0;
    for(int n=0;n<14;++n) {
        const Mat f=f_at(n),e=mul(n>0?f_at(n-1):f,l),b=mul(f,g);
        const std::uint32_t frame=2100u+static_cast<std::uint32_t>(n);
        Place::stage(0,Place::kind_weapon,&e,1,false,&kid);
        publish_frame(frame,f,true,b,Mat{},false,Mat{},90+n);
        if(n<4) continue;
        const Wp& w=frames_seen.at(frame);
        const auto cur=floats(mul(w.vp[1],mul(e,mesh)));std::array<float,16> o{},q{};
        const Result r=Place::place(frame,provider,cur.data(),nullptr,o.data(),q.data(),-1,1);
        if(r.side!=0) continue;
        ++placed;
        worst=std::max(worst,worst_rows(o.data(),floats(mul(w.vp[1],mul(mul(b,l),mesh))).data()));
        worst_prev=std::max(worst_prev,worst_rows(q.data(),floats(mul(frames_seen.at(frame-1).vp[1],mul(mul(mul(f_at(n-1),g),l),mesh))).data()));
        worst_v1319=std::max(worst_v1319,worst_rows(o.data(),floats(mul(w.vp[1],mul(mul(mul(b,inv(f)),e),mesh))).data()));
    }
    std::printf("v1320 paired lagging part: placed %d, row error at B*L %.2e, previous at B_prev*L %.2e (v1319 rule B*inv(F)*E differs by %.2e)\n",placed,worst,worst_prev,worst_v1319);
    CHECK(placed==10 && worst<2e-4 && worst_prev<2e-4 && worst_v1319>1e-2);
}

// ---- v1308: a held weapon's part drawn with direct instancing: its record's world rows (the part's frame E) are placed at B * inverse(F) * E,
// its previous rows with the previous frame's delta; a record of anything else is left alone
static void v1308_instance_record_lab() {
    Binder::clear();Place::clear();
    const Mat l=rigid(rot(.3,.1,.2,.6),.05,.02,-.03),g=rigid(identity(),.02,0,0);
    const std::uintptr_t kid=0x6161;
    const auto f_at=[](int n) {return rigid(rot(0,0,1,.5+.03*n),-91.7+.03*n,-92.4+.01*n,4.9+.02*n);};
    for(int n=0;n<3;++n) {const Mat f=f_at(n),e=mul(f,l);Place::stage(0,Place::kind_weapon,&e,1,false,&kid);publish_frame(1800u+static_cast<std::uint32_t>(n),f,true,mul(f,g),Mat{},false,Mat{},70+n);}
    const Mat f=f_at(2),b=mul(f,g),e=mul(f,l),e_prev=mul(f_at(1),l);
    Mat m=e,p=e_prev;const int side=Place::place_world(m,p);
    const Mat want=mul(b,l),want_prev=mul(mul(f_at(0),g),l);   // v1313: this eye's previous render = two publishes back
    double err=0,err_prev=0;for(int i=0;i<12;++i) {err=std::max(err,std::abs(m[i]-want[i]));err_prev=std::max(err_prev,std::abs(p[i]-want_prev[i]));}
    Mat other=rigid(rot(1,0,0,.9),-91.0,-92.0,4.9),op=other;const int none=Place::place_world(other,op);
    std::printf("v1308 instance record: side %d, err %.2e, previous err %.2e, unrelated record side %d\n",side,err,err_prev,none);
    CHECK(side==0 && err<1e-4 && err_prev<1e-4 && none<0);   // float frames (raw_of)
}
// v1316: the engine fills its instance buffer before the render's Begin publishes: a record placed at publish 1801 is carried by its hand to the
// draw's publish 1802 and sits where the body's draw-time placement puts it (B_1802 * l), previous rows two publishes back (B_1800 * l); a
// hand that holds another thing at the draw's publish keeps the fill's placement (false)
static void v1316_carry_lab() {
    Binder::clear();Place::clear();
    const Mat l=rigid(rot(.3,.1,.2,.6),.05,.02,-.03),g=rigid(identity(),.02,0,0);
    const std::uintptr_t kid=0x6161;
    const auto f_at=[](int n) {return rigid(rot(0,0,1,.5+.03*n),-91.7+.03*n,-92.4+.01*n,4.9+.02*n);};
    for(int n=0;n<2;++n) {const Mat f=f_at(n),e=mul(f,l);Place::stage(0,Place::kind_weapon,&e,1,false,&kid);publish_frame(1800u+static_cast<std::uint32_t>(n),f,true,mul(f,g),Mat{},false,Mat{},70+n);}
    Mat m=mul(f_at(1),l),p=mul(f_at(0),l);const int side=Place::place_world(m,p,1801u);   // the fill, before 1802 is published
    {const Mat f=f_at(2),e=mul(f,l);Place::stage(0,Place::kind_weapon,&e,1,false,&kid);publish_frame(1802u,f,true,mul(f,g),Mat{},false,Mat{},72);}
    const Mat at_fill=m;
    // v1317: the record's place on its hand taken at the fill, drawn at the later publish (no look-up of the fill's publish)
    Mat b_fill{},model_fill{},inv_b{};const bool have_b=Place::bound_of(1801u,0,b_fill,model_fill) && inverse(b_fill,inv_b);
    Mat m_hand{},p_hand{};const unsigned why=have_b?Place::at_hand(0,1802u,mul(inv_b,at_fill),model_fill,m_hand,p_hand):9u;
    const bool carried=Place::carry(0,1801u,1802u,m,p);
    double hand_err=0;for(int i=0;i<12;++i) hand_err=std::max(hand_err,std::max(std::abs(m_hand[i]-m[i]),std::abs(p_hand[i]-p[i])));
    std::printf("v1317 at_hand: why %u, |at_hand - carry| %.2e\n",why,hand_err);
    CHECK(have_b && why==0 && hand_err<1e-9);
    const Mat want=mul(mul(f_at(2),g),l),want_prev=mul(mul(f_at(0),g),l);
    double err=0,err_prev=0,lag=0;for(int i=0;i<12;++i) {err=std::max(err,std::abs(m[i]-want[i]));err_prev=std::max(err_prev,std::abs(p[i]-want_prev[i]));}
    lag=std::hypot(at_fill[3]-want[3],std::hypot(at_fill[7]-want[7],at_fill[11]-want[11]));
    {const Mat other=rigid(rot(1,0,0,.9),-80.0,-90.0,4.9),e=mul(other,l);Place::stage(0,Place::kind_weapon,&e,1,false,&kid);publish_frame(1803u,other,true,mul(other,g),Mat{},false,Mat{},73);}
    Mat m2=at_fill,p2=at_fill;const bool other_thing=Place::carry(0,1801u,1803u,m2,p2);
    {Mat m3{},p3{};CHECK(Place::at_hand(0,1803u,mul(inv_b,at_fill),model_fill,m3,p3)==3u);}   // v1317: another thing in that hand
    std::printf("v1316 carry: fill side %d, %.1f mm behind the body at the fill, carried %d err %.2e previous err %.2e, other thing carried %d\n",side,lag*1000,carried,err,err_prev,other_thing);
    CHECK(side==0 && lag>.01 && carried && err<1e-4 && err_prev<1e-4 && !other_thing);
}

// ---- v1361 (headset v1360, stereo, one grabbed prop): native-physical-grab.csv - hand 1 holds it, lets go and regrabs 0.4 s later, then passes it
// 1 -> 0 -> 1 -> 0 -> 1 without a gap. Status: the engine composed most of its draws with the eye's PREVIOUS view-projection (stale_view_match placed
// 7436 of the 9176 placed draws), which only a settled L places; a render is stale or current in both eyes and both passes (depth placed = colour
// placed = 4588, eye_split 0). Here 4 renders in 5 are stale, the head turns 1.5 deg a render (no stale draw decodes onto F through the current view),
// F = the drawn hold one render back (the engine is given the drawn hold), B = this render's hand * the hold.
static Mat prop_hand(unsigned side,int t) {return rigid(rot(.2,.3,1,.4+.006*t+side),-91.75+.0035*t,-92.45+.12*side,4.9+.01*std::sin(t*.2));}   // 0.3 m/s, 30 deg/s
static void publish_side(std::uint32_t frame,int side,const Mat& f,const Mat& b,std::uintptr_t id,int view_t,unsigned kind,double reach) {
    Wp w;for(unsigned e=0;e<2;++e) {w.vp[e]=vp_of(eye_pose(view_t,e),view_t);w.inv[e]=inv(w.vp[e]);}
    frames_seen[frame]=w;
    std::array<float,15> raw{};std::array<const float*,2> rp{};std::array<const Mat*,2> bp{};std::array<double,2> r{};std::array<std::uintptr_t,2> ids{};
    if(side>=0) {const auto s=static_cast<unsigned>(side);raw=raw_of(f);rp[s]=raw.data();bp[s]=&b;r[s]=reach;ids[s]=id;Place::stage(s,kind);}
    Place::publish_bound(frame,rp,bp,r,ids,view_t*tick_s);
}
// The prop's two passes in both eyes, composed with this render's view or the previous one: [depth placed, colour placed] per eye; err vs VP * B * part.
static void draw_prop(std::uint32_t frame,bool stale,const Mat& f,const Mat& b,const Mat& part,std::array<std::array<bool,2>,2>& placed,double& err) {
    const Wp& w=frames_seen.at(frame);const Wp& c=frames_seen.at(stale?frame-1:frame);
    for(unsigned e=0;e<2;++e) for(unsigned k=0;k<2;++k) {
        const auto cur=floats(mul(c.vp[e],mul(f,part)));std::array<float,16> o{},q{};
        const Result r=Place::place(frame,provider,cur.data(),nullptr,o.data(),q.data(),-1,int(e),nullptr,k?0x1361cull:0x1361dull);
        placed[e][k]=r.side>=0;
        if(r.side>=0) err=std::max(err,worst_rows(o.data(),floats(mul(w.vp[e],mul(b,part))).data()));
    }
}
static void v1361_hand_pass_lab(const Mat& part) {
    struct Hold {int side,renders,gap;};
    const Hold holds[]={{1,60,0},{1,40,38},{0,30,0},{1,30,0},{0,40,0},{1,40,0}};
    const Mat hold=rigid(rot(1,0,0,.3),.05,-.02,.03);const std::uintptr_t prop=0x25bfc1e4e90;
    Place::clear();
    std::uint32_t frame=37000;int t=0;long stale_draws=0,stale_unplaced=0,first_hold_unplaced=0,splits=0;double err=0;Mat b_prev{};
    for(const Hold& h:holds) {
        for(int g=0;g<h.gap;++g,++frame,++t) publish_side(frame,-1,Mat{},Mat{},0,3*t,0,0);   // nothing held
        for(int n=0;n<h.renders;++n,++frame,++t) {
            const Mat b=mul(prop_hand(static_cast<unsigned>(h.side),t),hold),f=n?b_prev:b;b_prev=b;
            publish_side(frame,h.side,f,b,prop,3*t,Place::kind_prop,.5);   // the head turns 1.5 deg a render
            const bool stale=t%5!=0;
            std::array<std::array<bool,2>,2> placed{};draw_prop(frame,stale,f,b,part,placed,err);
            for(unsigned e=0;e<2;++e) {
                splits+=placed[e][0]!=placed[e][1];   // a depth pass placed and its colour pass not (or the other way): the colour fails the depth test
                if(!stale || !n) continue;   // a hold's first render has no previous view of its own yet
                for(unsigned k=0;k<2;++k) {if(&h==holds) {first_hold_unplaced+=!placed[e][k];continue;}++stale_draws;stale_unplaced+=!placed[e][k];}
            }
        }
    }
    std::printf("v1361 prop passed hand to hand: stale draws after a regrab/pass unplaced %ld of %ld (first hold of the thing, L unknown: %ld), depth/colour splits %ld, worst %.2e; %s\n",
        stale_unplaced,stale_draws,first_hold_unplaced,splits,err,RigidLocal::json().c_str());
    CHECK(stale_draws>0 && stale_unplaced==0 && splits==0 && err<2e-4);
    // v1362: the kept clusters only for a hold on the same publisher path (a child ref names the hold's kids list): the game's Use takes it next
    const auto takes=[] {const auto j=RigidLocal::json();const auto p=j.find("\"kept_takes\":");return p==std::string::npos?0ull:std::stoull(j.substr(p+13));};
    const auto before=takes();
    publish_side(frame++,-1,Mat{},Mat{},0,3*t++,0,0);RigidLocal::set_path(0,RigidLocal::path_use);
    publish_side(frame++,0,b_prev,b_prev,prop,3*t++,Place::kind_use,.5);
    std::printf("v1362 the same thing held next on another path: kept clusters taken %llu (want 0)\n",takes()-before);
    CHECK(takes()==before);RigidLocal::set_path(0,RigidLocal::path_unknown);
}
// v1361: the LEFT hand of the same session - the native left gun hung holstered on another joint (hidden, no draws; engine_bind refused 'other joint'
// 4435) and was published for hand 0 provisionally at its own frame (provisional [3827, 614]) while the grab held the prop there (742 renders).
// v1360 rule (the weapon first): the hand published the gun, the prop's draws matched nothing and stayed at the engine's pose (held_exact_placed [0, 2434]).
static void v1361_left_hand_lab(const Mat& part) {
    const Mat hold=rigid(rot(1,0,0,.3),.05,-.02,.03),gun=rigid(rot(0,1,0,1.2),-91.7,-92.3,4.3);   // the holster on the hip, 0.6 m below the hand
    const std::uintptr_t prop=0x25bfc1e4e90,gun_model=0x2594a0b0,gun_entity=0x2594f000;long placed[2]{},draws[2]{};double err=0;
    const std::array<std::uintptr_t,4> weapons{gun_entity,0,0,0};   // the hands' weapon entities: the native left gun, no right weapon, no copies
    for(int legacy=1;legacy>=0;--legacy) {
        Place::clear();std::uint32_t frame=38000+static_cast<std::uint32_t>(legacy)*1000;Mat b_prev{};
        for(int n=0;n<80;++n,++frame) {
            const Mat b=mul(prop_hand(0,n),hold),f=n?b_prev:b;b_prev=b;
            if(!hand_yields({prop,0},weapons,legacy!=0)[0]) publish_side(frame,0,gun,gun,gun_model,3*n,Place::kind_weapon,0);
            else publish_side(frame,0,f,b,prop,3*n,Place::kind_prop,.5);
            std::array<std::array<bool,2>,2> p{};draw_prop(frame,n%5!=0,f,b,part,p,err);
            if(n<12) continue;   // the thing's first hold: L settles from the current-view renders 0, 5 and 10
            for(const auto& e:p) for(const bool k:e) {++draws[legacy];placed[legacy]+=k;}
        }
    }
    std::printf("v1361 prop in the hand with a holstered gun: v1360 rule (weapon first) placed %ld of %ld, v1361 placed %ld of %ld, worst %.2e\n",placed[1],draws[1],placed[0],draws[0],err);
    CHECK(placed[1]==0 && placed[0]==draws[0] && draws[0]>0 && err<2e-4);
    // v1362: a two-handed hold stays at the game's frame (the weapons keep both hands); the grab holding a weapon entity itself keeps that weapon's binding
    const auto two=hand_yields({prop,prop},weapons),own=hand_yields({gun_entity,0},weapons),right=hand_yields({0,prop},weapons);
    std::printf("v1362 yields: two-handed [%d %d], weapon entity grabbed [%d], prop in the right hand [%d %d]\n",int(two[0]!=0),int(two[1]!=0),int(own[0]!=0),int(right[0]!=0),int(right[1]!=0));
    CHECK(!two[0] && !two[1] && !own[0] && !right[0] && right[1]==prop);
}

// ---- v1363 (headset v1380, stereo: a grabbed prop "flickers while standing still", fine while walking). Status at rest: 177 of 1393 renders with no
// draw of the prop placed; in 163 of them a draw decodes onto the thing through this eye's PREVIOUS view but misses the exact certificate (2 mm,
// 0.2 deg) against the latest read F * L; the held burst (held-burst-prop-1, the player stopping) shows the whole prop 2 mm off the hand in both
// eyes for one render (frame 12). The stale-view match compared only with the latest read and only with the draw key's own settled L. Standing:
// the head turns 0.6 deg a render (no stale draw decodes onto a read through the current view), the hand turns the prop over (0.15 m/s,
// 43 deg/s); 4 renders in 5 composed with the previous view, every other one of those from the previous read (the pose before the latest read),
// and every third stale render draws the depth pass with a shader variant whose key never settled an L (no current-view render teaches it).
// A resting twin of the same mesh 9 cm away must never be placed; a depth pass placed without its colour pass (or the other way) is a split -
// the colour fails the depth test and the prop vanishes in that eye.
static Mat stand_hand(int t) {return rigid(mul(rot(1,.3,.2,.0075*t),rot(.2,.3,1,.4)),-91.75+.0017*t,-92.45,4.9+.01*std::sin(t*.3));}   // turned over about a level axis
static void v1363_rest_lab(const Mat& part) {
    const Mat hold=rigid(rot(1,0,0,.3),.05,-.02,.03);const std::uintptr_t prop=0x25bfc1e4e90;
    const Mat twin=mul(rigid(mul(rot(0,1,0,.05),rot(.2,.3,1,.4)),-91.75,-92.36,4.9),hold);   // the same mesh resting 9 cm beside the prop's start, tilted 3 deg (beyond the v1239 prediction's gate)
    const auto vp_at=[](int n,unsigned e) {return vp_of(eye_pose(n*12/10,e),n*12/10);};   // 0.6 deg a render on average
    Place::clear();
    std::uint32_t frame=39000;Mat b_prev{},f_prev{};long renders=0,flicker=0,draws=0,unplaced=0,splits=0,twin_placed=0;double err=0;
    for(int n=0;n<90;++n,++frame) {
        const Mat b=mul(stand_hand(n),hold),f=n?b_prev:b,f_prior=n?f_prev:f;b_prev=b;f_prev=f;   // F = the drawn hold one render back (the engine is given it)
        Wp w;for(unsigned e=0;e<2;++e) {w.vp[e]=vp_at(n,e);w.inv[e]=inv(w.vp[e]);}frames_seen[frame]=w;
        std::array<float,15> raw=raw_of(f);std::array<const float*,2> rp{nullptr,raw.data()};std::array<const Mat*,2> bp{nullptr,&b};
        Place::stage(1,Place::kind_prop);Place::publish_bound(frame,rp,bp,{0.,.5},{0,prop},n*tick_s);
        const bool stale=n%5!=0,prior=stale && n%2==0 && n>1,variant=stale && n%3==0;
        Wp composed;for(unsigned e=0;e<2;++e) composed.vp[e]=vp_at(stale?n-1:n,e);   // the view the engine composed with
        const Mat m=mul(prior?f_prior:f,part);bool any_unplaced=false;
        for(unsigned e=0;e<2;++e) {
            {const auto c=floats(mul(composed.vp[e],mul(twin,part)));std::array<float,16> o{},q{};   // the twin first, as the scene draws it
             twin_placed+=Place::place(frame,provider,c.data(),nullptr,o.data(),q.data(),-1,int(e),nullptr,0x1363dull).side>=0;}
            bool placed[2]{};
            for(unsigned k=0;k<2;++k) {
                const auto c=floats(mul(composed.vp[e],m));std::array<float,16> o{},q{};
                const std::uint64_t key=k?0x1363cull:variant?0x1363eull:0x1363dull;
                const Result r=Place::place(frame,provider,c.data(),nullptr,o.data(),q.data(),-1,int(e),nullptr,key);
                placed[k]=r.side==1;
                if(placed[k] && n>=16) err=std::max(err,worst_rows(o.data(),floats(mul(w.vp[e],mul(b,part))).data()));   // after the first renders (L settling)
                if(n>=16) {++draws;unplaced+=!placed[k];any_unplaced=any_unplaced || !placed[k];}
            }
            if(n>=16) splits+=placed[0]!=placed[1];
        }
        if(n>=16) {++renders;flicker+=any_unplaced;}
    }
    std::printf("v1363 standing, head turning, prop turned over in the hand: renders with the prop (partly) at the game's pose %ld of %ld, draws unplaced %ld of %ld, "
        "depth/colour splits %ld, resting twin placed %ld, worst %.2e\n",flicker,renders,unplaced,draws,splits,twin_placed,err);
    CHECK(renders>0 && flicker==0 && unplaced==0 && splits==0 && twin_placed==0 && err<2e-4);
}

// ---- v1365 (user, v1381 stereo: physically held props "render badly", release v1297 fine). Sim on the user's save, teapot held in the right hand:
// v1381's walking burst showed the teapot in 2 of 16 frames (both eyes), v1297 and v1381 + no-stale-view-match in 16 of 16. held-draw-trace: half
// the placed draws were stale-view matches whose draw decodes exactly onto the thing through the eye's previous record (0.2 mm) but 44 deg / 0.35 m
// away through the current one - the placement's current record for the eye was another camera than the image the draw goes into, and the
// v1320 match placed the draw with it. Here: renders whose current record is a camera pitched 44 deg away (the engine composes every draw with
// the image's camera, which the previous record matches); a draw must end either at the engine's pose (unplaced) or at the drawn hold, both
// seen through the image's camera - never elsewhere. Good renders must still be placed. Runs with the shipped default of the stale-view match.
static void v1365_wrong_view_lab(const Mat& part,bool stale_default) {
    const bool was=Place::stale_view_match.load();Place::stale_view_match.store(stale_default);
    Place::clear();
    const Mat hold=rigid(rot(1,0,0,.3),.05,-.02,.03),pitch44=rot(1,0,0,44/57.29577951308232);
    std::uint32_t frame=39500;long renders=0,away=0,bad_renders=0,good_unplaced=0;double worst_good=0;
    for(int n=0;n<60;++n,++frame) {
        const Mat f=rigid(mul(rot(1,.3,.2,.003*n),rot(.2,.3,1,.4)),-91.75,-92.45,4.9),b=mul(f,hold);   // standing: the hand barely turns
        const bool bad=n>=12 && n%3==1;
        Wp image;for(unsigned e=0;e<2;++e) {image.vp[e]=vp_of(eye_pose(0,e),0);image.inv[e]=inv(image.vp[e]);}   // the head still: one image camera
        Wp record=image;
        if(bad) for(unsigned e=0;e<2;++e) {record.vp[e]=vp_of(mul(eye_pose(0,e),pitch44),0);record.inv[e]=inv(record.vp[e]);}
        frames_seen[frame]=record;
        const auto raw=raw_of(f);std::array<const float*,2> rp{nullptr,raw.data()};std::array<const Mat*,2> bp{nullptr,&b};
        Place::stage(1,Place::kind_prop);Place::publish_bound(frame,rp,bp,{0.,.5},{0,0x2d7dc5b2210},n*tick_s);
        if(n<4) continue;
        const Mat m=mul(f,part),want=mul(b,part);
        bool drawn_away=false;
        for(unsigned e=0;e<2;++e) for(unsigned k=0;k<2;++k) {   // depth and colour pass
            const auto c=floats(mul(image.vp[e],m));std::array<float,16> o{},q{};
            const Result r=Place::place(frame,provider,c.data(),nullptr,o.data(),q.data(),-1,int(e),nullptr,k?0x1365cull:0x1365dull);
            const auto seen=r.side>=0?Place::model_rows(image.inv[e].data(),o.data()):Place::model_rows(image.inv[e].data(),c.data());   // what the image shows
            double to_engine=0,to_hold=0;for(std::size_t i=0;i<12;++i) {to_engine=std::max(to_engine,std::abs(seen[i]-m[i]));to_hold=std::max(to_hold,std::abs(seen[i]-want[i]));}
            if(n>=12 && !bad) {if(r.side<0) ++good_unplaced;else worst_good=std::max(worst_good,to_hold);}
            if(to_engine>2e-4 && to_hold>2e-4) drawn_away=true;
        }
        if(n>=12) {++renders;bad_renders+=bad;away+=drawn_away;}
    }
    Place::stale_view_match.store(was);
    std::printf("v1365 current record another camera (44 deg) in %ld of %ld renders: prop drawn away from both the hand and the engine's pose in %ld renders "
        "(stale-view match %s); good renders unplaced %ld draws, worst %.2e\n",bad_renders,renders,away,stale_default?"on":"off",good_unplaced,worst_good);
    CHECK(bad_renders>0 && away==0 && good_unplaced==0 && worst_good<2e-4);
}

// ---- v1367 (user, v1381 stereo: the sticky grenade and the stun mine "render badly"). Sim on the user's save, a gadget in the RIGHT hand (slot 1 on
// the crossed arm): the binding's sanity said 0.01 mm / 152 deg from the engine frame, engine bind vs learned G 107 deg mean; the burst showed the
// mine turned over in the placed renders (f1, f5) and in the engine's pose in the others. The publisher used the engine bind whenever present
// (v1319). Now pick_binding uses a source only while its frame is within 45 deg of the engine frame F; neither: provisional (B = F).
static void v1367_bind_gate_lab() {
    const Mat hand=rigid(mul(rot(0,0,1,.7),rot(1,0,0,-.4)),-91.8,-92.4,5.0);   // the drawn joint 59
    Mat f=mul(hand,rigid(rot(.3,1,.2,.9),.03,-.01,.02));for(int c=0;c<3;++c) for(int r=0;r<3;++r) f[static_cast<std::size_t>(r*4+c)]*=1.02;   // the engine frame (scaled, as a model frame)
    const auto turned=[&](double deg,double ax,double ay,double az) {Mat b=f;for(int c=0;c<3;++c) for(int r=0;r<3;++r) b[static_cast<std::size_t>(r*4+c)]/=1.02;   // a rigid B at F's origin, turned
        const Mat r=rot(ax,ay,az,deg/57.29577951308232);const Mat t=mul(b,r);return rigid(t,f[3],f[7],f[11]);};
    struct Case {const char* name;double engine_deg,learned_deg;bool have_learned,engine_first;BindPick want;};
    const Case cases[]={{"gadget, crossed (engine bind 152 deg, learned 2 deg)",152,2,true,true,pick_learned},
                        {"gadget, both off (152 / 107 deg)",152,107,true,true,pick_provisional},
                        {"gadget, engine bind only (152 deg, nothing learned)",152,0,false,true,pick_provisional},
                        {"pistol (engine bind 1 deg)",1,3,true,true,pick_engine},
                        {"fast flick (engine bind 25 deg behind)",25,30,true,true,pick_engine},
                        {"learned first (learned 90 deg, engine 3 deg)",3,90,true,false,pick_engine},
                        {"learned first (learned 4 deg)",60,4,true,false,pick_learned}};
    int ok=0,legacy_turned=0;
    for(const auto& c:cases) {
        const Mat eb=turned(c.engine_deg,.2,1,.3),lb=turned(c.learned_deg,1,.1,.2);
        const BindPick p=pick_binding(f,&eb,c.have_learned?&lb:nullptr,c.engine_first);
        const Mat& used=p==pick_engine?eb:p==pick_learned?lb:f;
        const double deg=frame_angle(f,used)*57.29577951308232;
        const bool good=p==c.want && deg<=45.;
        ok+=good;if(!good) std::printf("  v1367 %s: pick %u (want %u), %.1f deg from the engine frame\n",c.name,unsigned(p),unsigned(c.want),deg);
        const Mat& legacy=c.engine_first?eb:(c.have_learned?lb:eb);   // v1366: the preferred source whenever present
        legacy_turned+=frame_angle(f,legacy)*57.29577951308232>45.;
    }
    std::printf("v1367 binding gate: %d of %zu cases held within 45 deg of the engine frame (the v1366 choice turned the weapon more than 45 deg in %d)\n",ok,std::size(cases),legacy_turned);
    CHECK(ok==static_cast<int>(std::size(cases)) && legacy_turned==4);
}

// v145817: a child staged with its own target is drawn there (extra_r = inverse(B) * target * inverse(E), so B * extra_r * E == target), whatever
// the lead's motion; an untargeted child keeps the learned place (v1304 L * inverse(E))
static void v145817_child_target_lab() {
    const Mat l=rigid(rot(.3,.1,.2,.6),.05,.02,-.03),g=rigid(identity(),.02,0,0);
    const Mat target=rigid(rot(.2,-.7,.4,.9),-91.3,-92.9,5.1);   // near the hand (alt_max_m), nothing like the lead's place
    const std::uintptr_t ids[2]={0x8181,0x8282};
    const auto f_at=[](int n) {const double t=n+.35*std::sin(.9*n);return rigid(rot(0,0,1,.5+.02*t),-91.7+.03*t,-92.4+.01*t,4.9+.02*t);};
    Binder::clear();Place::clear();Place::child_rebase.store(true);Place::kid_motion.store(true);
    Mat b{},e0{},e1{};
    for(int n=0;n<14;++n) {
        const Mat f=f_at(n);b=mul(f,g);e0=mul(n>0?f_at(n-1):f,l);e1=mul(f,l);   // child 0: targeted (any E); child 1: untargeted, lagging like a copy's part
        const Mat extra[2]={e0,e1},targets[2]={target,Mat{}};const bool has[2]={true,false};
        Place::stage(0,Place::kind_weapon,extra,2,false,ids,targets,has);
        publish_frame(2200u+static_cast<std::uint32_t>(n),f,true,b,Mat{},false,Mat{},100+n);
    }
    const Side& w=Place::slot_of(2200u+13u)->side[0];
    CHECK(w.extras==2 && w.extra_rok[0]);
    const Mat back=mul(mul(b,w.extra_r[0]),e0);double err=0;for(int i=0;i<12;++i) err=std::max(err,std::abs(back[static_cast<std::size_t>(i)]-target[static_cast<std::size_t>(i)]));
    std::printf("v145817 targeted child: B*extra_r*E vs target err %.2e; untargeted child learned %d\n",err,int(w.extra_rok[1]));
    CHECK(err<1e-5);
    // the untargeted child takes the old path: learned (rok) -> extra_r = L * inverse(E), never the target's
    if(w.extra_rok[1]) {const Mat want=mul(l,inv(e1));double d=0;for(int i=0;i<12;++i) d=std::max(d,std::abs(w.extra_r[1][static_cast<std::size_t>(i)]-want[static_cast<std::size_t>(i)]));CHECK(d<1e-4);}
    CHECK(w.extra_rok[1]);
}

// Left hand took the sword and dropped it: cross stays 2, arm 1 (sword) has no model, the gun lives on arm 0 -> hand 0 must draw its own arm.
static void native_route_live_lab() {
    const bool both[2]={true,true},only0[2]={true,false},only1[2]={false,true},none[2]={false,false};
    auto is=[](WriteLog::NativeRoute r,int arm,unsigned kind) {return r.arm==arm && (arm<0 || r.kind==kind);};
    CHECK(is(WriteLog::native_route(0,2,only0),0,write_engine));
    CHECK(is(WriteLog::native_route(0,2,both),1,write_cross));
    CHECK(is(WriteLog::native_route(0,2,only1),1,write_cross));
    CHECK(is(WriteLog::native_route(0,2,none),0,write_engine)==false);   // own arm empty too: nothing to draw, old route kept
    CHECK(is(WriteLog::native_route(1,2,only0),-1,0));                    // cross carries hand 1's own item away: stays unrouted
    CHECK(is(WriteLog::native_route(1,2,both),-1,0));
    for(unsigned h=0;h<2;++h) {
        CHECK(is(WriteLog::native_route(h,0,both),static_cast<int>(h),write_engine));
        CHECK(is(WriteLog::native_route(h,3,both),static_cast<int>(h^1u),write_cross));
        CHECK(is(WriteLog::native_route(h,3,only0),static_cast<int>(h^1u),write_cross));   // unchanged: the cross keeps routing to the other arm
    }
    Write w[2]{};w[0].engine_side=0;w[0].kind=write_engine;w[1].engine_side=1;w[1].kind=write_cross;
    Write out[2]{};int arm=-9;unsigned kind=9;
    CHECK(WriteLog::native_candidates(0,2,only0,w,2,out,0,3,&arm,&kind)==1 && arm==0 && kind==write_engine && out[0].engine_side==0);
    CHECK(WriteLog::native_candidates(0,2,both,w,2,out,0,3,&arm,&kind)==1 && arm==1 && kind==write_cross);
}

int main() {
    native_route_live_lab();
    const bool stale_default=Place::stale_view_match.load();   // v1365: the shipped default, before any lab changes it
    const Mat part=rigid(identity(),.11,0,.065);   // a fixed part offset from F; the rig must not change it
    const Mat native_grip=rigid(rot(.2,.6,.3,.4),.04,-.02,.03);
    const Mat cross_grip=mul(y180(),native_grip);
    const Mat copy_offset=rigid(rot(.1,.2,.3,.7),.03,.01,-.02);
    const Mat copy_offset_mirror=mirror_grip(copy_offset);

    // ---- 1. native: G learned once, every frame every eye pass placed from the DRAWN hand --------------------------------
    {
        Binder::clear();Place::clear();
        const std::uintptr_t identity=0x1001;
        int frames=0,passes=0;
        double worst=0;
        // one writer composition is not enough (a note can be newer than F); two consistent ones bind
        {const Mat read=hand_at(0,0),f=mul(read,native_grip);GripCandidate c{};
         candidate_from_read(read,f,c,identity,write_engine,space_joint59,0,100);
         CHECK(!Binder::observe(0,c));CHECK(Binder::observe(0,c));}
        for(int render=0;render<40;++render) {
            const std::uint32_t frame=100u+static_cast<std::uint32_t>(render);
            const int t=render;
            const Mat read=hand_at(t-t%3,0),image=hand_at(t,0);
            const Mat f=mul(read,native_grip),b=mul(image,native_grip);
            GripCandidate c{};
            candidate_from_read(read,f,c,identity,write_engine,space_joint59,render,frame);
            const bool bound=Binder::observe(0,c);
            CHECK(bound);
            Mat got{};
            CHECK(Binder::frame(0,image,got) && dist(got,b)<1e-9);
            const auto p=publish_frame(frame,f,true,b,Mat{},false,Mat{},t);
            for(unsigned e=0;e<2;++e) {
                const Mat model=mul(f,part);
                const auto frame_it=frames_seen.find(frame);
                const auto cur=floats(mul(frame_it->second.vp[e],model));
                std::array<float,16> o{},q{};
                const Result r=Place::place(frame,provider,cur.data(),nullptr,o.data(),q.data(),-1,int(e));
                const Mat want=mul(mul(frames_seen.at(frame).vp[e],b),part);
                worst=std::max(worst,worst_rows(o.data(),floats(want).data()));
                CHECK(r.side==0 && r.eye==int(e) && r.stage==placed_pass);
                ++passes;
            }
            const auto s=Binder::summary(0);
            CHECK(s.bound && s.learns==1 && s.refreshes==0 && s.source==write_engine && s.space==space_joint59);
            (void)p;++frames;
        }
        CHECK(frames==40 && passes==80 && worst<2e-4);
        std::printf("v1106 native: frames=%d eye_passes=%d learns=%llu refreshes=%llu worst=%.2e bound=%d\n",
            frames,passes,Binder::summary(0).learns,Binder::summary(0).refreshes,worst,int(Binder::summary(0).bound));
    }

    // ---- 2. previous rows are the previous render's DRAWN hand: true motion, and depth/colour identical ----------------
    {
        Binder::clear();Place::clear();
        const std::uintptr_t identity=0x2002;
        const Mat g=rigid(rot(.3,.2,.8,.5),.02,.01,-.04);
        Mat b_prev{};
        std::uint32_t p_prev{};
        int checked=0;double worst_prev=0,motion=0;bool have_prev=false;
        {const Mat read=hand_at(-1,0),f=mul(read,g);GripCandidate c{};
         candidate_from_read(read,f,c,identity,write_engine,space_joint59,0,300);
         CHECK(!Binder::observe(0,c));CHECK(Binder::observe(0,c));}
        for(int render=0;render<8;++render) {
            const std::uint32_t frame=300u+static_cast<std::uint32_t>(render);
            const int t=render*2;
            const Mat read=hand_at(t-1,0),image=hand_at(t,0);
            const Mat f=mul(read,g),b=mul(image,g);
            GripCandidate c{};candidate_from_read(read,f,c,identity,write_engine,space_joint59,render,frame);
            CHECK(Binder::observe(0,c));
            const auto p=publish_frame(frame,f,true,b,Mat{},false,Mat{},t);
            const Mat model=mul(f,part);const auto crows=floats(mul(frames_seen.at(frame).vp[1],model));
            const auto prows=floats(mul(frames_seen.at(frame).vp[0],model));
            std::array<float,16> depth_cur{},depth_prev{},colour_cur{},colour_prev{};
            const Result depth=Place::place(frame,provider,crows.data(),prows.data(),depth_cur.data(),depth_prev.data(),-1,1);
            const Result colour=Place::place(frame,provider,crows.data(),nullptr,colour_cur.data(),colour_prev.data(),-1,1);
            CHECK(depth.side==0 && colour.side==0 && depth.stage==placed_pass && colour.stage==placed_pass);
            CHECK(same_rows(depth_cur.data(),colour_cur.data()));   // depth and colour current rows agree bit for bit
            CHECK(same_rows(depth_prev.data(),colour_prev.data())); // and the publisher fills the same previous rows
            if(have_prev) {
                const Mat want_prev=mul(mul(frames_seen.at(p_prev).vp[1],b_prev),part);
                worst_prev=std::max(worst_prev,worst_rows(depth_prev.data(),floats(want_prev).data()));
                for(int i=0;i<16;++i) motion=std::max(motion,std::abs(double(depth_prev[i])-double(depth_cur[i]))/(1.+std::abs(double(depth_cur[i]))));
                ++checked;
            }
            b_prev=b;p_prev=frame;have_prev=true;
            (void)p;
        }
        CHECK(checked==7 && worst_prev<2e-4 && motion>1e-5);
        std::printf("v1106 previous rows: checked=%d worst=%.2e motion=%.2e (the previous drawn hand, not the engine tick)\n",checked,worst_prev,motion);
    }

    // ---- 3. crossed native: G carries the y180 cross correction; the origin hand is the physical hand ------------------
    {
        Binder::clear();Place::clear();
        const std::uintptr_t identity=0x3003;
        const int t=7;
        const Mat read=hand_at(t-1,0),image=hand_at(t,0);
        const Mat f=mul(read,cross_grip),b=mul(image,cross_grip);
        GripCandidate c{};candidate_from_read(read,f,c,identity,write_cross,space_joint59,7,400);
        CHECK(!Binder::observe(0,c));CHECK(Binder::observe(0,c));
        Mat got{};CHECK(Binder::frame(0,image,got) && dist(got,b)<1e-9);
        CHECK(angle(got,image)>2.5);   // the engine's y180 is inside G, so the weapon is the mirrored hold
        const auto p=publish_frame(400,f,true,b,Mat{},false,Mat{},t);
        check_placed(p,0,part,"crossed");
        CHECK(Binder::summary(0).source==write_cross);
        std::printf("v1106 crossed: source=cross space=joint59 G-y180-angle=%.1f deg bound=%d\n",angle(got,image)*57.29577951308232,int(Binder::summary(0).bound));
    }

    // ---- 4. copy: the exact applied offset (and its mirror) is learned at once, and kept with no writer note ------------
    {
        Binder::clear();Place::clear();
        const int t=11;
        const Mat read_grip=hand_at(t-1,1),image_grip=hand_at(t,1);
        const Mat f=mul(read_grip,copy_offset_mirror),b=mul(image_grip,copy_offset_mirror);
        GripCandidate c{};candidate_from_offset(copy_offset_mirror,c,0x4004,write_held,11,500);
        CHECK(Binder::observe(1,c));   // exact: bound on the first placement
        const auto p=publish_frame(500,Mat{},false,Mat{},f,true,b,t);
        check_placed(p,1,part,"copy");
        // no writer note for the next ten renders: the binding is kept and placed from the drawn grip every frame
        int placed=0;
        for(int i=0;i<10;++i) {
            const std::uint32_t frame=501u+static_cast<std::uint32_t>(i);
            const Mat moving=mul(hand_at(t+i,1),copy_offset_mirror);
            GripCandidate none{};
            CHECK(Binder::observe(1,none));
            const auto p2=publish_frame(frame,Mat{},false,Mat{},f,true,moving,t+i);
            check_placed(p2,1,part,"copy-kept");
            ++placed;
        }
        CHECK(placed==10 && Binder::summary(1).learns==1 && Binder::summary(1).refreshes==0 && Binder::summary(1).space==space_grip);
        std::printf("v1106 copy: offset-grip bound=1 kept_frames=%d learns=%llu space=grip\n",placed,Binder::summary(1).learns);
    }

    // ---- 5. two weapons, two hands: each is placed with its OWN drawn hand, never swapped ------------------------------
    {
        Binder::clear();Place::clear();
        const Mat g0=rigid(rot(.2,.1,.7,.6),.03,-.01,.02),g1=rigid(rot(.5,.4,.1,-.4),-.02,.04,.03);
        const int t=20;
        const Mat read0=hand_at(t-1,0),read1=hand_at(t-1,1);
        const Mat image0=hand_at(t,0),image1=hand_at(t,1);
        const Mat f0=mul(read0,g0),f1=mul(read1,g1);
        GripCandidate c0{},c1{};
        candidate_from_read(read0,f0,c0,0x5005,write_engine,space_joint59,20,600);
        candidate_from_read(read1,f1,c1,0x5006,write_engine,space_joint59,20,600);
        for(int i=0;i<2;++i) {Binder::observe(0,c0);Binder::observe(1,c1);}
        const Mat b0=mul(image0,g0),b1=mul(image1,g1);
        const auto p=publish_frame(600,f0,true,b0,f1,true,b1,t);
        check_placed(p,0,part,"two-hand left");
        check_placed(p,1,part,"two-hand right");
        // each draw sits near its own bound origin; the two hands are far enough apart that the side is never a guess
        CHECK(dist(b0,b1)>.4);
        std::printf("v1106 two weapons: left=own right=own separation=%.3f m\n",dist(b0,b1));
    }

    // ---- 6. G refreshed on a REGRIP (three consistent compositions) and on a WEAPON SWAP (new identity) ----------------
    {
        Binder::clear();Place::clear();
        const int t=30;
        const Mat read=hand_at(t-1,0),image=hand_at(t,0);
        const Mat g1=rigid(rot(.1,.2,.3,.2),.02,.01,.01);
        const Mat g2=rigid(rot(.7,.2,.1,.9),.08,-.03,.05);   // >5 cm / >15 deg away: a regrip
        const Mat f1=mul(read,g1);
        GripCandidate c1{};candidate_from_read(read,f1,c1,0x6007,write_engine,space_joint59,30,700);
        CHECK(!Binder::observe(0,c1));CHECK(Binder::observe(0,c1));
        Mat before{};Binder::frame(0,image,before);
        CHECK(dist(before,mul(image,g1))<1e-9);
        // the regrip is observed: the first two do not displace G (no flicker), the third replaces it
        const Mat f2=mul(read,g2);GripCandidate c2{};candidate_from_read(read,f2,c2,0x6007,write_engine,space_joint59,31,701);
        CHECK(Binder::observe(0,c2));CHECK(Binder::observe(0,c2));
        Mat still{};Binder::frame(0,image,still);
        CHECK(dist(still,mul(image,g1))<1e-9);
        CHECK(Binder::observe(0,c2));
        Mat after{};Binder::frame(0,image,after);
        CHECK(dist(after,mul(image,g2))<1e-9);
        CHECK(Binder::summary(0).refreshes==1 && Binder::summary(0).learns==1);
        // a weapon swap is a new identity: the old G is dropped at once, the new native G needs two compositions
        const Mat g3=rigid(rot(.3,.8,.2,-.6),-.01,.02,.04);
        const Mat f3=mul(read,g3);GripCandidate c3{};candidate_from_read(read,f3,c3,0x6008,write_engine,space_joint59,40,710);
        CHECK(!Binder::observe(0,c3));   // no old G is reused for the new weapon
        Mat none{};CHECK(!Binder::frame(0,image,none));
        CHECK(Binder::observe(0,c3));
        Mat swapped{};Binder::frame(0,image,swapped);
        CHECK(dist(swapped,mul(image,g3))<1e-9);
        CHECK(Binder::summary(0).learns==2);
        std::printf("v1106 refresh: regrip_refreshes=%llu swap_learns=%llu\n",Binder::summary(0).refreshes,Binder::summary(0).learns);
        // v1234: a render with NO composition (no fresh note) of the same holder keeps G; of a DIFFERENT holder (the tossed gun came
        // back, a swap, the other arm crossed in) it drops G: the new weapon is never published at the old one's grip
        CHECK(Binder::observe(0,GripCandidate{},0x6008,write_engine,space_joint59));
        Mat kept{};CHECK(Binder::frame(0,image,kept) && dist(kept,mul(image,g3))<1e-9);
        CHECK(!Binder::observe(0,GripCandidate{},0x6009,write_engine,space_joint59));
        Mat dropped{};CHECK(!Binder::frame(0,image,dropped));
        CHECK(Binder::summary(0).learns==2);
        // v1277: the swapped-out weapon comes back: bound at once at its learned G, no relearn; a load forgets it
        CHECK(Binder::observe(0,GripCandidate{},0x6008,write_engine,space_joint59));
        Mat back{};CHECK(Binder::frame(0,image,back) && dist(back,mul(image,g3))<1e-9);
        CHECK(Binder::recalls(0)==1 && Binder::summary(0).learns==2);
        CHECK(!Binder::observe(0,GripCandidate{},0x6008,write_cross,space_joint59));   // another source: not the same composition
        Binder::forget();
        CHECK(!Binder::observe(0,GripCandidate{},0x6008,write_engine,space_joint59));
        std::printf("v1277 recall: returning weapon bound without relearn, forget clears\n");
        // v1234: sanity is per hold: an idle hand's next sample starts fresh numbers
        Binder::observe(0,c3);Binder::observe(0,c3);
        Mat b3{};Binder::frame(0,image,b3);
        Binder::note_sanity(0,mul(image,rigid(rot(0,0,1,0),.5,0,0)),b3);
        CHECK(Binder::summary(0).sanity_max_mm>400);
        Binder::idle(0);Binder::note_sanity(0,b3,b3);
        CHECK(Binder::summary(0).sanity_n==1 && Binder::summary(0).sanity_max_mm<1e-6);
        std::printf("v1234 holder: same keeps G, other drops G, sanity per hold n=%llu\n",Binder::summary(0).sanity_n);
    }

    // ---- 7. an invalid G is rejected; the engine's rows stay (counted) until a valid G exists -------------------------
    {
        Binder::clear();Place::clear();
        const int t=40;
        const Mat read=hand_at(t-1,0),image=hand_at(t,0);
        const Mat good=rigid(rot(.2,.4,.1,.3),.03,.01,-.02);
        const Mat far=rigid(rot(.2,.4,.1,.3),.45,0,0);      // |translation| 0.45 m > 0.3 m: rejected
        const Mat sheared=[] {Mat m=rigid(rot(.1,.1,.1,.2),.02,0,0);m[0]*=1.2;return m;}();
        CHECK(!valid_grip(far) && !valid_grip(sheared) && valid_grip(good));
        const Mat f_far=mul(read,far);GripCandidate bad{};candidate_from_read(read,f_far,bad,0x7009,write_engine,space_joint59,50,800);
        CHECK(!bad.valid && bad.attempted);
        CHECK(!Binder::observe(0,bad));
        CHECK(Binder::summary(0).rejects==1 && Binder::summary(0).fallbacks==1 && !Binder::bound(0));
        // the publisher passes no bound frame: Place leaves the draw's rows untouched (the engine's rows)
        const std::uint32_t frame=800;
        Wp w;for(unsigned e=0;e<2;++e) {w.vp[e]=vp_of(eye_pose(t,e),t);w.inv[e]=inv(w.vp[e]);}
        frames_seen[frame]=w;
        const Mat f= mul(read,good), model=mul(f,part);
        const auto engine_raw=raw_of(f);
        std::array<const float*,2> raw_ptr{engine_raw.data(),nullptr};
        std::array<const Mat*,2> no_bound{nullptr,nullptr};
        Place::publish_bound(frame,raw_ptr,no_bound);
        std::array<float,16> cur=floats(mul(w.vp[1],model)),out{},prev{};
        for(auto& v:out) v=7.f;for(auto& v:prev) v=8.f;
        const Result r=Place::place(frame,provider,cur.data(),nullptr,out.data(),prev.data(),-1,1);
        CHECK(r.side<0 && r.stage==unbound);
        CHECK(out[0]==7.f && prev[0]==8.f);   // untouched: the engine's rows
        // a valid G arrives: two consistent compositions bind it and the same draw is placed
        const Mat f_good=mul(read,good);GripCandidate c{};candidate_from_read(read,f_good,c,0x7009,write_engine,space_joint59,51,801);
        CHECK(!Binder::observe(0,c));CHECK(Binder::observe(0,c));
        const Mat b=mul(image,good);
        const auto p=publish_frame(801,f_good,true,b,Mat{},false,Mat{},t);
        check_placed(p,0,part,"valid-after-reject");
        CHECK(Binder::summary(0).rejects==1 && Binder::summary(0).learns==1);
        std::printf("v1106 invalid G: rejected=1 fallback_frames=1 bound_after_valid=%d\n",int(Binder::summary(0).bound));
    }

    // ---- 8. two-pass colour/depth equivalence and the single-frame cost ----------------------------------------------
    {
        Binder::clear();Place::clear();
        const int t=50;const std::uint32_t frame=900;
        const Mat read=hand_at(t-1,0),image=hand_at(t,0),g=rigid(rot(.1,.4,.2,.3),.02,.02,.01);
        const Mat f=mul(read,g),b=mul(image,g);
        GripCandidate c{};candidate_from_read(read,f,c,0x800a,write_engine,space_joint59,60,frame);
        Binder::observe(0,c);Binder::observe(0,c);
        const auto p=publish_frame(frame,f,true,b,Mat{},false,Mat{},t);
        const Mat model=mul(f,part);const auto cur=floats(mul(frames_seen.at(frame).vp[1],model));
        std::array<float,16> c1{},p1{},c2{},p2{};
        const Result colour=Place::place(frame,provider,cur.data(),nullptr,c1.data(),p1.data(),-1,1);
        const Result depth=Place::place(frame,provider,cur.data(),cur.data(),c2.data(),p2.data(),-1,1);
        CHECK(colour.side==0 && depth.side==0 && same_rows(c1.data(),c2.data()) && same_rows(p1.data(),p2.data()));
        std::array<float,16> o{},q{};
        const auto started=std::chrono::steady_clock::now();
        int hits=0;
        for(int i=0;i<50000;++i) hits+=Place::place(frame,provider,cur.data(),nullptr,o.data(),q.data(),-1,1).side>=0;
        const double ns=std::chrono::duration<double,std::nano>(std::chrono::steady_clock::now()-started).count()/50000.;
        CHECK(hits==50000 && ns<20000.);
        std::printf("v1106 depth/colour identical=1 cost=%.1f ns\n",ns);
    }

    // ---- v1072: the race. The engine composed this render's constants from the PREVIOUS read F (the game wrote the next tick's F before
    // the eye-0 begin). A held thing (2 cm reach) moving 8 cm per render: every such draw is placed at B exactly, from the alt frame,
    // with previous rows from the previous drawn B; a draw of another thing (other id) never takes the alt; the current F still wins.
    {
        Place::clear();
        const Mat g=rigid(rot(.2,.5,.3,.6),.03,-.01,.02);
        const std::array<double,2> reach{.5,0.};   // v1072: a held thing's parts sit at fixed offsets from F like a weapon's (13 cm here)
        std::array<std::uintptr_t,2> ids{0x9001,0};
        Mat f_prev{},b_prev{};std::uint32_t frame_prev{};
        int alt_ok=0,cur_ok=0;double worst=0,worst_prev=0;
        for(int render=0;render<12;++render) {
            const std::uint32_t frame=700u+static_cast<std::uint32_t>(render);
            const Mat f=rigid(rot(0,0,1,.45+.03*render),-91.8+.08*render,-92.5,4.9);   // the physics frame: 8 cm and 1.7 deg a render
            const Mat b=mul(rigid(rot(0,0,1,.45+.03*render),-91.8+.08*render+.15,-92.5,4.9),g);   // the drawn hand 15 cm ahead
            Wp w;for(unsigned e=0;e<2;++e) {w.vp[e]=vp_of(eye_pose(render,e),render);w.inv[e]=inv(w.vp[e]);}
            frames_seen[frame]=w;
            const auto raw=raw_of(f);std::array<const float*,2> raw_ptr{raw.data(),nullptr};std::array<const Mat*,2> bound_ptr{&b,nullptr};
            Place::publish_bound(frame,raw_ptr,bound_ptr,reach,ids);
            if(render>0) {
                // a draw composed from the previous read
                const auto cur=floats(mul(w.vp[1],mul(f_prev,part)));
                std::array<float,16> o{},q{};
                const Result r=Place::place(frame,provider,cur.data(),nullptr,o.data(),q.data(),-1,1);
                const double err=worst_rows(o.data(),floats(mul(mul(w.vp[1],b),part)).data());
                const double err_prev=worst_rows(q.data(),floats(mul(mul(frames_seen.at(frame_prev).vp[1],b_prev),part)).data());
                if(r.side==0 && r.alt && r.stage==placed_pass) ++alt_ok;
                worst=std::max(worst,err);worst_prev=std::max(worst_prev,err_prev);
                // the current read still places without the alt
                const auto now_rows=floats(mul(w.vp[1],mul(f,part)));
                const Result rc=Place::place(frame,provider,now_rows.data(),nullptr,o.data(),q.data(),-1,1);
                if(rc.side==0 && !rc.alt && worst_rows(o.data(),floats(mul(mul(w.vp[1],b),part)).data())<2e-4) ++cur_ok;
            }
            f_prev=f;b_prev=b;frame_prev=frame;
        }
        CHECK(alt_ok==11 && cur_ok==11 && worst<2e-4 && worst_prev<2e-4);
        // another thing in the hand (a new id): the previous thing's frame is no alternative
        {
            ids[0]=0x9002;const std::uint32_t frame=720u;
            const Mat f=rigid(rot(1,0,0,.9),-90.8,-92.5,4.9),b=mul(f,g);   // another orientation (a twin with the same axes is not this check)
            Wp w;for(unsigned e=0;e<2;++e) {w.vp[e]=vp_of(eye_pose(20,e),20);w.inv[e]=inv(w.vp[e]);}
            frames_seen[frame]=w;
            const auto raw=raw_of(f);std::array<const float*,2> raw_ptr{raw.data(),nullptr};std::array<const Mat*,2> bound_ptr{&b,nullptr};
            Place::publish_bound(frame,raw_ptr,bound_ptr,reach,ids);
            const auto cur=floats(mul(w.vp[1],mul(f_prev,part)));
            std::array<float,16> o{},q{};
            CHECK(Place::place(frame,provider,cur.data(),nullptr,o.data(),q.data(),-1,1).side<0);
        }
        std::printf("v1072 race: alt placed %d/11, current placed %d/11, worst %.2e, prev worst %.2e\n",alt_ok,cur_ok,worst,worst_prev);
    }

    // ---- v1237: a child bound to the held thing (own axes) is placed in every eye pass with the thing's delta; an unplaced draw near the
    // thing with nearly its axes is reported near_like (the census counts it as a second image of the thing) ------------------------------
    {
        Place::clear();
        const Mat f=rigid(rot(0,0,1,.7),-91.6,-92.4,4.95),b=rigid(rot(0,0,1,.75),-91.62,-92.38,4.97);
        const Mat child=mul(f,rigid(rot(1,0,0,.8),0,0,.08));   // a helmet: 46 degrees off, 8 cm along the head's z
        const std::uint32_t frame=900;
        int placed_eyes=0;double worst=0;
        for(int pass=0;pass<2;++pass) {   // before / after the child frame is published
            if(pass) Place::stage(0,Place::kind_severed,&child,1);
            const Published p=publish_frame(frame+static_cast<std::uint32_t>(pass),f,true,b,Mat{},false,Mat{},30);
            const Wp& w=frames_seen.at(p.frame);
            for(unsigned e=0;e<2;++e) {
                const auto c=floats(mul(w.vp[e],child));std::array<float,16> o{},q{};
                const Result r=Place::place(p.frame,provider,c.data(),nullptr,o.data(),q.data(),-1,int(e),nullptr,0,true);
                if(!pass) {CHECK(r.side<0 && r.near_side==0 && !r.near_like);continue;}
                if(r.side==0 && r.extra) ++placed_eyes;
                worst=std::max(worst,worst_rows(o.data(),floats(mul(mul(mul(w.vp[e],b),inv(f)),child)).data()));
            }
            if(pass) { // the thing composed at another pose (a few degrees, 3 cm): unplaced, near_like
                const Mat other=rigid(rot(0,0,1,.74),-91.58,-92.42,4.95);
                const auto c=floats(mul(w.vp[1],other));std::array<float,16> o{},q{};
                const Result r=Place::place(p.frame,provider,c.data(),nullptr,o.data(),q.data(),-1,1,nullptr,0,true);
                CHECK(r.side<0 && r.near_side==0 && r.near_like);
            }
        }
        std::printf("v1237 child frame: placed in %d/2 eye passes, worst %.2e\n",placed_eyes,worst);
        CHECK(placed_eyes==2 && worst<2e-4);
    }

    v1239_lab(part);
    v1320_stale_view_lab(part);
    v1284_note_carry_lab();
    v1284_cross_recall_lab();
    v1284_cull_lab(part);
    v1284_own_prev_lab(part);
    v1304_lagged_kid_lab();
    v1308_instance_record_lab();
    v1316_carry_lab();
    v1317_kid_motion_lab();
    v1320_paired_kid_lab();
    v1361_hand_pass_lab(part);
    v1361_left_hand_lab(part);
    v1363_rest_lab(part);
    v1365_wrong_view_lab(part,stale_default);
    v1367_bind_gate_lab();
    v145817_child_target_lab();
    std::printf(failures?"weapon_draw_place_check FAILED\n":"weapon_draw_place_check OK\n");
    return failures?1:0;
}
