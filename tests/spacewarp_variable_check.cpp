// Lab for variable-rate spacewarp (src/spacewarp_variable.hpp): does letting a real frame claim the slot the waiting thread already opened
// (instead of locking the game to every second slot) raise the real frame rate without leaving slots empty? Model: slots every `base`;
// the runtime's wait returns when the next unused slot opens, or at once for a late caller (then the first slot not yet opened past is used);
// a frame submitted more than `late` after its slot opened misses it (the headset repeats). The game needs `work` per frame, plus `gen` for a
// generated frame (made after every real one, as the shipped path does). Safe points where a generated frame can go out come every `safe`.
#include "../src/frame_pacer.hpp"
#include "../src/spacewarp_variable.hpp"
#include <cstdio>
#include <cstdlib>
#include <random>
#include <set>
namespace {
constexpr double base=11.1111;
struct Out {double real_fps{},gen_shown{},empty{},claimed{};};
// half: today's lock (real, generated, real, ...). Otherwise variable with the given grace.
Out run(double work_ms,double jitter,double gen,bool half,double grace,double safe,double late) {
    std::mt19937 rng(5);std::uniform_real_distribution<double> j(-jitter,jitter),u(0.,1.);
    double t=0;long next=1;long reals=0,claims=0,gens=0;std::set<long> shown;
    const double end=60000;
    // the runtime's wait called at `at`: the slot it opens and when it returns
    const auto wait=[&](double at,double& ret) {long s=next;const long now=static_cast<long>(at/base);if(now>s) s=now;next=s+1;ret=std::max(at,s*base);return s;};
    double ret;long slot=wait(0,ret);t=ret;
    while(t<end) {
        ++reals;if(t-slot*base<=late) shown.insert(slot);
        double tw;const long gs=wait(t,tw);                             // the thread waits for the following slot
        const double ready=t+std::max(1.,work_ms+j(rng))+gen;           // the next Present
        if(half) {
            double out=tw+u(rng)*safe;if(out>ready) out=ready;
            if(out-gs*base<=late) {shown.insert(gs);++gens;}
            slot=wait(std::max(ready,t+2*base-1),t);                    // the pacer sleeps to the second slot
        } else {
            const double at=std::max(tw+u(rng)*safe,tw+grace+u(rng)*safe);
            if(d2vr::spacewarp_variable::real_claims(ready,at)) {slot=gs;t=std::max(ready,tw);++claims;}
            else {if(at-gs*base<=late) {shown.insert(gs);++gens;}slot=wait(ready,t);}
        }
    }
    const double slots=end/base;
    return {reals/(end/1000),gens/(end/1000),1-static_cast<double>(shown.size())/slots,reals?static_cast<double>(claims)/reals:0};
}
void require(bool ok,const char* w) {if(!ok) {std::printf("FAIL %s\n",w);std::exit(1);}}
}
int main() {
    using namespace d2vr::spacewarp_variable;
    require(!due_now(99,100),"not before the grace ends");require(due_now(100,100),"at the grace end");
    d2vr::FramePacer p;p.active=true;p.k=2;p.base=11'111'111;p.target=1000;
    require(p.wake(0)==1000,"locked pacer sleeps to its slot");require(p.period(p.base)==2*p.base,"locked period");
    p.variable=true;require(p.wake(0)==0,"variable never sleeps");require(p.period(p.base)==p.base,"variable predicts one slot");
    p.update(5'000'000'000,0,0,p.base,false);require(p.variable,"kept through a disabled update");
    {   // v1581 SteamVR: the third earliest opening (one or two early outliers must not make every wait block the render thread)
        d2vr::spacewarp_variable::SlotOpening s;for(unsigned i=0;i<32;++i) s.add(1000+(i==5?-900:0)+(i==9?-800:0),1000);
        require(s.open3(0)==0,"two early outliers do not move the opening");require(s.open(0)==-900,"open() keeps v1577's earliest");
        require(s.aim(10'000)==10'000-400'000 || s.aim(10'000)==10'000+300'000,"aim just after the opening (or a probe before it)");
    }
    std::printf("game+gen ms | half: real gen empty%% | variable grace 0/3/5: real gen empty%% claimed%%\n");
    for(double gen:{1.5,3.0}) for(double w:{7.,9.,10.,11.,12.,14.,16.,19.}) {
        const Out h=run(w,1.0,gen,true,0,2,7);std::printf("%4.1f+%.1f | %4.1f %4.1f %4.1f |",w,gen,h.real_fps,h.gen_shown,100*h.empty);
        for(double g:{0.,3.,5.}) {const Out v=run(w,1.0,gen,false,g,2,7);std::printf("  %4.1f %4.1f %4.1f %3.0f%% |",v.real_fps,v.gen_shown,100*v.empty,100*v.claimed);}
        std::printf("\n");
        const Out v=run(w,1.0,gen,false,3,2,7);
        if(w<=12) require(v.real_fps>h.real_fps*1.1,"more real frames than the half-rate lock");
        require(v.empty<=h.empty+.03,"no more empty slots than the half-rate lock");
    }
    std::puts("PASS");
}
