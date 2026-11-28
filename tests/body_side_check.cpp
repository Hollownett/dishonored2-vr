// 2026-11-28 pure check of the placement's body side (src/weapon_draw_place.hpp Place::stage_body, Sides::body): the things worn on the body
// (hip gun, parked copies, belt items) are placed at their own targets on the drawn body every render, whatever the hands hold:
//  - with BOTH hands published, a body item's draw goes to its own target * its place on the item, and the hands' draws are untouched;
//  - each item has its own target: one item gone (culled, taken) changes nothing for the others;
//  - a draw composed one tick out of step (the item moved 4 cm, or turned 3 degrees, since the frame that was read) still lands on the target;
//  - previous rows: the item's own previous target through the previous view (paired passes: the views of a hand's slot, see prev_request);
//    an item back after a render without it shows no motion of its own (never the jump from its target before the gap);
//  - a body draw reports a hand index in Result::side (the callers' per-hand tables) and the true side in Result::place;
//  - not staged (build/legacy-hip-place-draw): nothing of the body is placed;
//  - more frames than the side holds are dropped, not written past the end.
#include <cmath>
#include <cstdio>
#include <map>
#include "../src/weapon_draw_place.hpp"
using namespace d2vr::weapon_draw;
static int failures=0;
#define CHECK(x) do {if(!(x)) {std::printf("FAIL %s:%d %s\n",__FILE__,__LINE__,#x);++failures;}} while(0)
static Mat rigid(double yaw,double x,double y,double z) {Mat m=identity();const double c=std::cos(yaw),s=std::sin(yaw);m[0]=c;m[1]=-s;m[4]=s;m[5]=c;m[3]=x;m[7]=y;m[11]=z;return m;}
static std::array<float,15> raw_of(const Mat& m) { // model_of's layout: origin, three axis columns, three scales
    std::array<float,15> r{};for(int i=0;i<3;++i) r[static_cast<std::size_t>(i)]=static_cast<float>(m[static_cast<std::size_t>(i*4+3)]);
    for(int c=0;c<3;++c) for(int k=0;k<3;++k) r[static_cast<std::size_t>(3+c*3+k)]=static_cast<float>(m[static_cast<std::size_t>(k*4+c)]);
    r[12]=r[13]=r[14]=1;return r;
}
static double worst(const float* a,const Mat& b) {double w=0;for(int i=0;i<16;++i) w=std::max(w,std::abs(a[i]-b[static_cast<std::size_t>(i)]));return w;}
static std::array<float,16> floats(const Mat& m) {std::array<float,16> f{};for(std::size_t i=0;i<16;++i) f[i]=static_cast<float>(m[i]);return f;}
// a camera at the head looking along +y, moved with the player (rows of a projection * view, column vectors)
static Mat camera(double x) {Mat vp=identity();vp[0]=1.2;vp[5]=0;vp[6]=1.2;vp[9]=0;vp[10]=0;vp[11]=0.01;vp[12]=0;vp[13]=1;vp[14]=0;vp[15]=0.9;vp[3]=-1.2*x;return vp;}
static std::map<std::uint32_t,Mat> vps;   // per published frame (both eyes the same view: the check is about the sides)
static Views built;
static const Views* provider(std::uint32_t frame,std::uint32_t previous0,std::uint32_t previous1) {
    built=Views{};
    const auto it=vps.find(frame);if(it==vps.end()) return nullptr;
    for(unsigned e=0;e<2;++e) {built.vp[e]=it->second;built.ok[e]=inverse(built.vp[e],built.inv[e]);}
    const std::uint32_t previous[2]={previous0,previous1};
    for(unsigned s=0;s<2;++s) if(const auto p=vps.find(previous[s]);previous[s] && p!=vps.end()) {
        built.prev_frame[s]=previous[s];
        for(unsigned e=0;e<2;++e) {built.prev_vp[s][e]=p->second;built.prev_ok[s][e]=inverse(p->second,built.prev_inv[s][e]);}
    }
    return &built;
}
int main() {
    constexpr std::uint64_t key_gun=0xb0d1a,key_belt=0xb0d1b;
    const Mat part=rigid(0,0.03,0.01,-0.02);   // a mesh's place on its item (parts share the item's orientation, as every placement requires)
    // the walk: the player moves 4 cm a render along +x; an item's tick frame E trails the drawn body by `lag`, its target T is on the body
    const auto pelvis_x=[](unsigned n) {return 0.04*n;};
    struct Item {double side,up,yaw,lag;std::uintptr_t id;};
    const Item items[3]={{.21,-.05,.3,.085,0x1001},{-.21,-.05,-.3,.06,0x1002},{.09,0,1.1,.11,0x1003}};   // left hip, right hip, pouch
    const auto target=[&](const Item& i,unsigned n) {return rigid(i.yaw,pelvis_x(n)+.02,i.side,1.0+i.up);};
    const auto tick=[&](const Item& i,unsigned n) {return rigid(i.yaw,pelvis_x(n)+.02-i.lag,i.side,1.0+i.up);};
    // the hands: two weapons published every render (no free hand side)
    const auto hand_f=[&](unsigned h,unsigned n) {return rigid(.2+h,pelvis_x(n)+.1,h?-.3:.3,1.3);};
    const auto hand_b=[&](unsigned h,unsigned n) {return rigid(.2+h,pelvis_x(n)+.13,h?-.3:.3,1.31);};
    const auto publish=[&](unsigned n,unsigned mask,bool body,bool hands=true) {
        const std::uint32_t frame=200u+n;vps[frame]=camera(pelvis_x(n));
        std::array<Mat,3> f{},t{};std::array<std::uintptr_t,3> ids{};unsigned c=0;
        for(unsigned i=0;i<3;++i) if(mask&(1u<<i)) {f[c]=tick(items[i],n);t[c]=target(items[i],n);ids[c]=items[i].id;++c;}
        const double at[3]={pelvis_x(n),0,1.0};
        if(body) CHECK(Place::stage_body(at,f.data(),t.data(),ids.data(),c)==c);
        const auto r0=raw_of(hand_f(0,n)),r1=raw_of(hand_f(1,n));const Mat b0=hand_b(0,n),b1=hand_b(1,n);
        Place::stage(0,Place::kind_weapon);Place::stage(1,Place::kind_weapon);
        Place::publish_bound(frame,{hands?r0.data():nullptr,hands?r1.data():nullptr},{hands?&b0:nullptr,hands?&b1:nullptr},{0.,0.},{0x51,0x52});
        return frame;
    };
    const auto draw_one=[&](unsigned n,const Mat& model,std::uint64_t key,Result& r,const Mat& want,const Mat* want_prev=nullptr,bool* own_out=nullptr) {
        const Mat vp=camera(pelvis_x(n)),prev_vp=camera(pelvis_x(n?n-1:0));
        const auto cur=floats(mul(vp,model));float now[16],before[16];bool own=false;
        r=Place::place_one_view(vp,prev_vp,cur.data(),now,before,own,nullptr,key,n?200u+n-1:0u);
        if(own_out) *own_out=own;
        double e=r.side>=0?worst(now,mul(vp,want)):1e9;
        if(r.side>=0 && want_prev) e=std::max(e,worst(before,mul(prev_vp,*want_prev)));
        return e;
    };
    // --- 1: both hands published, three body items; every render in step
    double worst_body=0,worst_hand=0,worst_prev=0;unsigned own_prev=0,body_draws=0;
    for(unsigned n=0;n<8;++n) {
        publish(n,7,true);
        for(unsigned i=0;i<3;++i) {
            Result r;bool own=false;const Mat tp=mul(target(items[i],n?n-1:0),part);
            const double e=draw_one(n,mul(tick(items[i],n),part),i==2?key_belt:key_gun,r,mul(target(items[i],n),part),n?&tp:nullptr,&own);
            CHECK(r.side==static_cast<int>(Sides::hands)-1 && r.body && r.place==static_cast<int>(Sides::body) && r.extra);
            worst_body=std::max(worst_body,e);if(n) {++body_draws;own_prev+=own;worst_prev=std::max(worst_prev,e);}
        }
        for(unsigned h=0;h<2;++h) {Result r;const double e=draw_one(n,mul(hand_f(h,n),part),0x77,r,mul(hand_b(h,n),part));
            CHECK(r.side==static_cast<int>(h) && !r.body && r.place==static_cast<int>(h));worst_hand=std::max(worst_hand,e);}
    }
    std::printf("both hands published: body draws on their own targets, worst %.2e (previous rows on the own previous target: %u/%u); hands worst %.2e\n",worst_body,own_prev,body_draws,worst_hand);
    CHECK(worst_body<2e-5 && worst_hand<2e-5 && own_prev==body_draws);
    CHECK(Place::kind(Sides::body)==Place::kind_body && Place::published(Sides::body)==8);
    // --- 2: out of step. The draw was composed from the item's frame of the tick before (4 cm back), or after a 3 degree turn of the item
    {
        const unsigned n=8;publish(n,7,true);
        Result r;double e=draw_one(n,mul(tick(items[0],n-1),part),key_gun,r,mul(target(items[0],n),part));
        std::printf("a draw one tick behind the read frame (4 cm): side %d err %.2e\n",r.place,e);
        CHECK(r.place==static_cast<int>(Sides::body) && e<2e-5);
        Mat turned=tick(items[2],n);{const Mat t=rigid(items[2].yaw+3./57.29577951308232,turned[3]-.03,turned[7],turned[11]);turned=t;}
        e=draw_one(n,mul(turned,part),key_belt,r,mul(target(items[2],n),part));
        std::printf("a draw 3 deg and 3 cm from the read frame (predicted): side %d predicted %d err %.2e\n",r.place,int(r.predicted),e);
        CHECK(r.place==static_cast<int>(Sides::body) && r.predicted && e<2e-5);
    }
    // --- 3: the first item gone (culled or taken): the others stay on their targets, at once
    {
        const unsigned n=9;publish(n,6,true);
        double e=0;for(unsigned i=1;i<3;++i) {Result r;e=std::max(e,draw_one(n,mul(tick(items[i],n),part),i==2?key_belt:key_gun,r,mul(target(items[i],n),part)));CHECK(r.place==static_cast<int>(Sides::body));}
        Result gone;draw_one(n,mul(tick(items[0],n),part),key_gun,gone,identity());
        std::printf("first item gone: the others err %.2e; its own old pose placed %d (want 0)\n",e,int(gone.side>=0));
        CHECK(e<2e-5 && gone.side<0);
    }
    // --- 4: paired passes (Place::place): previous views. Hands published: the body's previous render is the hands' (one slot holds it)
    {
        double e_now=0,e_prev=0,e_back=1;unsigned placed=0;
        for(unsigned n=10;n<13;++n) {
            const std::uint32_t frame=publish(n,7,true);
            for(unsigned i=0;i<3;++i) for(int eye=0;eye<2;++eye) {
                const auto cur=floats(mul(vps[frame],mul(tick(items[i],n),part)));std::array<float,16> o{},q{};
                const Result r=Place::place(frame,provider,cur.data(),cur.data(),o.data(),q.data(),-1,eye,nullptr,i==2?key_belt:key_gun);
                CHECK(r.place==static_cast<int>(Sides::body) && r.side==1 && r.stage==placed_pass && r.eye==eye);
                if(r.side<0) continue;
                ++placed;e_now=std::max(e_now,worst(o.data(),mul(vps[frame],mul(target(items[i],n),part))));
                // the item that was gone in the render before has no previous target: its own motion is none (the camera's only)
                const bool back=i==0 && n==10;if(back) e_back=worst(q.data(),mul(vps[frame-1],mul(target(items[i],n),part)));
                else e_prev=std::max(e_prev,worst(q.data(),mul(vps[frame-1],mul(target(items[i],n-1),part))));
            }
            for(unsigned h=0;h<2;++h) {const auto cur=floats(mul(vps[frame],mul(hand_f(h,n),part)));std::array<float,16> o{},q{};
                CHECK(Place::place(frame,provider,cur.data(),cur.data(),o.data(),q.data(),-1,0).side==static_cast<int>(h));}
        }
        std::printf("paired passes, hands published: %u body draws, now %.2e, previous (own previous target, previous view) %.2e\n",placed,e_now,e_prev);
        CHECK(placed==18 && e_now<2e-5 && e_prev<2e-5 && e_back<2e-5);
        // no hand published: the body's previous render is asked for in a free hand slot
        e_now=e_prev=0;placed=0;
        for(unsigned n=13;n<16;++n) {
            const std::uint32_t frame=publish(n,7,true,false);
            for(unsigned i=0;i<3;++i) {
                const auto cur=floats(mul(vps[frame],mul(tick(items[i],n),part)));std::array<float,16> o{},q{};
                const Result r=Place::place(frame,provider,cur.data(),cur.data(),o.data(),q.data(),-1,1,nullptr,i==2?key_belt:key_gun);
                if(r.place!=static_cast<int>(Sides::body)) continue;
                ++placed;e_now=std::max(e_now,worst(o.data(),mul(vps[frame],mul(target(items[i],n),part))));
                e_prev=std::max(e_prev,worst(q.data(),mul(vps[frame-1],mul(target(items[i],n-1),part))));
            }
        }
        std::printf("paired passes, empty hands: %u body draws, now %.2e, previous %.2e\n",placed,e_now,e_prev);
        CHECK(placed==9 && e_now<2e-5 && e_prev<2e-5);
    }
    // --- 5: not staged (the off switch): nothing of the body is placed, the hands are
    {
        const unsigned n=16;publish(n,7,false);
        Result r;draw_one(n,mul(tick(items[0],n),part),key_gun,r,identity());CHECK(r.side<0 && r.place<0);
        const double e=draw_one(n,mul(hand_f(0,n),part),0x77,r,mul(hand_b(0,n),part));CHECK(r.side==0 && e<2e-5);
        CHECK(Place::kind(Sides::body)==Place::kind_none);
    }
    // --- 6: more frames than the side holds
    {
        std::array<Mat,40> f{},t{};std::array<std::uintptr_t,40> ids{};
        for(unsigned i=0;i<40;++i) {f[i]=rigid(.01*i,.005*i,.2,1.);t[i]=rigid(.01*i,.005*i+.05,.2,1.);ids[i]=0x2000+i;}
        const double at[3]={0,0,1};
        CHECK(Place::stage_body(at,f.data(),t.data(),ids.data(),40)==Side::body_extra);
        Place::publish_bound(300,{nullptr,nullptr},{nullptr,nullptr});
        const Slot* s=Place::slot_of(300);
        CHECK(s && s->side[Sides::body].valid && s->side[Sides::body].extras==Side::body_extra && !s->side[0].valid && !s->side[1].valid);
    }
    std::printf("%s\n",RigidLocal::json().c_str());
    if(failures) {std::printf("body_side_check: %d failure(s)\n",failures);return 1;}
    std::printf("PASS: body_side_check\n");
    return 0;
}
