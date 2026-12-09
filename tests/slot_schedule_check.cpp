// Lab: reserved-slot pacing (src/slot_schedule.hpp, docs/research/SLOT-PACING-DESIGN.md stage 1). An event simulation of one game thread and one
// frame thread on a strict runtime: the frame thread ends one frame per slot (wakes at the slot's opening, waits for the frame reserved for it up to the
// cutoff), the game never waits for a slot, only for its own GPU (one frame in flight), for the eye chain (one image held, released by the frame
// thread) and its faster-than-display sleep. Generated frames go to two pool pairs (one held image each). Fails (non-zero exit) on any assert.
// Run from the repository root: build\check-one.cmd slot_schedule_check
#include "slot_schedule.hpp"
#include <cstdio>
#include <cmath>
#include <functional>
#include <random>
#include <vector>
#include <fstream>
#include <sstream>
#include <string>
#include <algorithm>
#include <memory>
using namespace d2vr::slot_schedule;
using std::int64_t;
static int failures=0;
static void require(bool ok,const char* what,double a=0,double b=0) {if(!ok) {++failures;std::printf("FAIL %s (%.3f %.3f)\n",what,a,b);}}
static int64_t ms(double v) {return static_cast<int64_t>(std::llround(v*1e6));}

struct Cfg {
    double hz{90},seconds{20};
    std::function<double(double,std::uint64_t)> work;   // ms of game + mod CPU from one Present start to the next (t seconds, frame)
    std::function<double(double)> lag;                   // ms from a Present start to its images finished
    double gen_ms{3.5};                                  // a generated frame is finished this long after the previous image on the GPU
    double open_frac{-1.0};                              // slot opening relative to its display time, periods
    int cutoff_pct{50},guard_pct{95};
    std::function<double(double)> hz_at;                 // refresh-rate change (0: none)
    std::vector<double> skip_at;                         // the runtime skips the slot opening after these times (s)
    double grid_jitter_ms{0};                            // display times off the grid
    bool quiet{true};
};
struct Res {
    std::uint64_t posted{},shown{},on_time{},late{},dropped{},gen_shown{},gen_off_plan{},holes{},slots{},pool_skips{},h_unready{},h_unposted{},h_unplanned{},h_other{},backwards{},double_reserved{},stuck{};
    double fps{},free_fps{},sleep_ms{},chain_wait_ms{},max_end_after_open{};std::vector<int> steps;std::vector<std::uint64_t> late_frames,dropped_frames;double seconds{};
    double hole_pct() const {return slots?100.*static_cast<double>(holes)/static_cast<double>(slots):0;}
    double late_pct() const {return posted?100.*static_cast<double>(late+dropped)/static_cast<double>(posted):0;}
};

struct Frame {Posted p;std::uint64_t frame{};bool gen{},planned{};int pair{-1};};

static Res simulate(const Cfg& c) {
    Res r;
    const int64_t start=1'000'000'000;
    auto period_at=[&](int64_t t) {const double hz=c.hz_at?c.hz_at(static_cast<double>(t-start)*1e-9):c.hz;return static_cast<int64_t>(1e9/(hz>0?hz:c.hz));};
    // the runtime's slots: display times; a period change moves the grid from that time on
    int64_t next_disp=start+period_at(start)*2;
    Grid grid;grid.display=next_disp;grid.period=period_at(start);grid.open_off=static_cast<int64_t>(c.open_frac*static_cast<double>(grid.period));grid.cutoff_pct=c.cutoff_pct;
    Forecast f;f.guard_pct=c.guard_pct;Table table;
    std::mt19937 rng(7);std::uniform_real_distribution<double> jit(-1,1);
    // game state
    std::uint64_t frame=1;int64_t S=start;   // next Present start
    int64_t prev_S=0,prev_ready=0,prev_present_end=0;std::uint64_t prev_frame=0;int64_t last_reserved=0;
    bool eye_held=false;   // one real frame's eye image held
    std::vector<Frame> ring;std::uint64_t seq=0;
    int pair_held[2]={0,0};
    int64_t gpu_free=start;
    // frame thread state
    int64_t shown_slot=0;std::uint64_t shown_seq=0;bool any_shown=false;
    int64_t slot_disp=next_disp;int64_t slot_open=grid.opens(slot_disp);
    std::vector<int64_t> reserved_slots;
    int64_t last_shown_real_slot=0;
    const int64_t end=start+static_cast<int64_t>(c.seconds*1e9);
    double free_sum=0;std::uint64_t free_n=0;
    bool game_blocked=false;
    auto skip_due=[&](int64_t t) {for(double s:c.skip_at) {const int64_t at=start+static_cast<int64_t>(s*1e9);if(t>=at && t<at+grid.period) return true;}return false;};
    int64_t ft_time=slot_open;   // when the frame thread next decides
    while(S<end || ft_time<end) {
        if(S>=end && ft_time>=end) break;
        const bool game_first=!game_blocked && S<=ft_time;
        if(game_first) {
            const int64_t now=S;
            // this frame's slot: its reservation, or the first it can reach
            const auto* e=table.get(frame);
            int64_t slot=e?e->slot:0;
            if(slot && slot<=last_reserved && frame>2 && slot!=last_reserved) {}   // kept
            const int64_t lagv=ms(c.lag(static_cast<double>(now-start)*1e-9));
            if(!slot) slot=grid.first_slot(now+lagv,last_shown_real_slot?last_shown_real_slot:0);
            // faster than the display: sleep the excess
            const int64_t z=present_sleep(f,grid,now,slot);r.sleep_ms+=static_cast<double>(z)*1e-6;
            const int64_t t1=now+z;
            // the images: finished `lag` after the Present start (the GPU queue in order)
            const int64_t ready=std::max(t1+lagv,gpu_free+ms(1));gpu_free=ready;
            if(prev_S) {f.interval.add(now-prev_S);}
            if(prev_ready) {f.lag.add(prev_ready-prev_present_end);if(const auto* pe=table.get(prev_frame)) if(pe->forecast) f.miss.add(prev_ready-pe->forecast);}
            prev_S=now;prev_ready=ready;prev_present_end=t1;prev_frame=frame;
            // post the real frame
            Frame fr;fr.frame=frame;fr.p.slot=slot;fr.p.seq=++seq;fr.p.ready_at=ready;fr.p.chains=1u;fr.p.rank=1;fr.p.real=true;ring.push_back(fr);eye_held=true;++r.posted;
            if(slot<=last_reserved && last_reserved) ++r.double_reserved;
            last_reserved=std::max(last_reserved,slot);
            // planned generated frames for the slots up to the next frame's reservation (already made: located one Present ago)
            if(const auto* n=table.get(frame+1)) {
                int64_t gs[kMaxGen];const int k=plan(slot,n->slot,grid.period,gs);
                int64_t g_ready=ready;
                for(int j=0;j<k;++j) {
                    const int pr=free_pool(pair_held[0]!=0,pair_held[1]!=0);
                    if(pr<0) {++r.pool_skips;continue;}
                    g_ready=std::max(g_ready,gpu_free)+ms(c.gen_ms);gpu_free=g_ready;
                    Frame g;g.frame=frame;g.gen=true;g.planned=true;g.pair=pr;g.p.slot=gs[j];g.p.seq=++seq;g.p.ready_at=g_ready;g.p.chains=2u<<pr;g.p.rank=0;ring.push_back(g);pair_held[pr]=1;
                }
            }
            // reserve for the frame located now (two Presents later)
            if(frame>=2) {
                const int64_t fc=f.ready(t1);const int64_t s2=reserve(f,grid,t1,std::max(last_reserved,table.get(frame+1)?table.get(frame+1)->slot:0));
                table.put(frame+2,s2,fc);reserved_slots.push_back(s2);
            }
            // the next Present: the game's work after this one, the GPU gate (one frame in flight), the eye chain (one held image)
            const double w=c.work(static_cast<double>(now-start)*1e-9,frame);free_sum+=w;++free_n;
            S=std::max(t1+ms(w),ready);
            ++frame;
            if(eye_held) game_blocked=false;   // checked below at the next Present
        } else {
            // the frame thread: is a frame reserved for this slot still unfinished before the cutoff?
            const int64_t now=ft_time;const int64_t cutoff=grid.closes(slot_disp);
            bool wait=false;int64_t wake=cutoff;
            const auto* rs=[&]()->const Table::E* {for(std::uint64_t q=frame>3?frame-3:1;q<frame+3;++q) if(const auto* e=table.get(q)) if(std::llabs(e->slot-slot_disp)<=grid.period/2) return e;return nullptr;}();
            if(rs && now<cutoff) {
                bool done=false;for(const auto& x:ring) if(!x.gen && std::llabs(x.p.slot-slot_disp)<=grid.period/2 && x.p.ready_at && x.p.ready_at<=now) done=true;
                if(!done) {wait=true;for(const auto& x:ring) if(!x.gen && std::llabs(x.p.slot-slot_disp)<=grid.period/2 && x.p.ready_at>now) wake=std::min(wake,x.p.ready_at);}
            }
            if(wait && (wake<S || game_blocked) && wake>now) {ft_time=wake;continue;}
            if(wait && wake>now && !game_blocked) {ft_time=std::min(wake,cutoff);if(ft_time>S) {ft_time=std::max(now,std::min(wake,cutoff));} if(S<ft_time) {continue;}}
            // End this slot
            std::vector<Posted> v;for(const auto& x:ring) v.push_back(x.p);
            const int i=pick(v,static_cast<int>(v.size()),slot_disp,grid.period,now,any_shown?shown_slot:0);
            ++r.slots;r.max_end_after_open=std::max(r.max_end_after_open,static_cast<double>(now-slot_open)/static_cast<double>(grid.period));
            std::uint32_t shown_chains=0;
            if(i<0) {++r.holes;bool posted_here=false,unready=false;for(const auto& x:ring) if(std::llabs(x.p.slot-slot_disp)<=grid.period/2) {posted_here=true;if(x.p.ready_at>now) unready=true;}
                bool reserved_here=rs!=nullptr;
                if(unready) ++r.h_unready;else if(posted_here) ++r.h_other;else if(reserved_here) ++r.h_unposted;else ++r.h_unplanned;}
            else {
                Frame& x=ring[static_cast<std::size_t>(i)];
                if(any_shown && x.p.slot<shown_slot) ++r.backwards;
                shown_slot=x.p.slot;shown_seq=x.p.seq;any_shown=true;shown_chains=x.p.chains;
                if(x.gen) {++r.gen_shown;if(!x.planned) ++r.gen_off_plan;if(std::llabs(x.p.slot-slot_disp)>grid.period/2) ++r.late;}
                else {
                    ++r.shown;if(std::llabs(x.p.slot-slot_disp)<=grid.period/2) ++r.on_time;else {++r.late;r.late_frames.push_back(x.frame);}
                    if(last_shown_real_slot) r.steps.push_back(static_cast<int>((x.p.slot-last_shown_real_slot+grid.period/2)/grid.period));
                    last_shown_real_slot=x.p.slot;
                }
                if(x.gen) pair_held[x.pair]=0;else eye_held=false;
                x.p.chains=0;   // released: the chain's current image
            }
            // drop frames older than the shown one: release held images unseen when this End does not show their chain
            for(auto it=ring.begin();it!=ring.end();) {
                const bool older=any_shown && it->p.slot<=shown_slot+grid.period/2 && it->p.seq!=shown_seq;
                const bool released=it->p.chains==0 && it->p.seq!=shown_seq;
                if(older && it->p.chains && release_unseen(it->p.chains,shown_chains)) {if(it->gen) pair_held[it->pair]=0;else {eye_held=false;++r.dropped;r.dropped_frames.push_back(it->frame);}it->p.chains=0;}
                if((older && it->p.chains==0) || released) it=ring.erase(it);else ++it;
            }
            // next slot (a skipped one costs one slot), a period change moves the grid
            const int64_t T2=period_at(now);
            if(T2!=grid.period) {grid.display=slot_disp;grid.period=T2;grid.open_off=static_cast<int64_t>(c.open_frac*static_cast<double>(T2));}
            slot_disp+=grid.period;if(skip_due(now)) {slot_disp+=grid.period;}
            const int64_t jit_ns=c.grid_jitter_ms>0?ms(c.grid_jitter_ms*jit(rng)):0;
            grid.display=slot_disp;   // the frame thread's newest wait
            slot_open=grid.opens(slot_disp)+jit_ns;slot_disp+=jit_ns;
            ft_time=std::max(now+1,slot_open);
        }
    }
    for(std::size_t i=1;i<reserved_slots.size();++i) if(reserved_slots[i]<=reserved_slots[i-1]) ++r.double_reserved;
    r.seconds=c.seconds;r.fps=static_cast<double>(r.shown)/c.seconds;
    const double mean=free_n?free_sum/static_cast<double>(free_n):1;r.free_fps=std::min(1000./mean,c.hz);
    return r;
}
static void report(const char* name,const Res& r) {
    if(r.holes) std::printf("   holes: unready %llu, reserved not posted %llu, unplanned %llu, other %llu\n",static_cast<unsigned long long>(r.h_unready),static_cast<unsigned long long>(r.h_unposted),static_cast<unsigned long long>(r.h_unplanned),static_cast<unsigned long long>(r.h_other));
    std::printf("%-34s real %5.1f fps (free %5.1f) on time %5.1f%% late+dropped %4.1f%% holes %4.1f%% gen %llu pool skips %llu sleep %.0f ms End<=%.2f T\n",name,r.fps,r.free_fps,
        r.posted?100.*static_cast<double>(r.on_time)/static_cast<double>(r.posted):0,r.late_pct(),r.hole_pct(),static_cast<unsigned long long>(r.gen_shown),static_cast<unsigned long long>(r.pool_skips),r.sleep_ms,r.max_end_after_open);
}
static Cfg steady(double hz,double mult,double lag_ms=4) {Cfg c;c.hz=hz;const double T=1000./hz;c.work=[=](double,std::uint64_t){return mult*T;};c.lag=[=](double){return lag_ms;};return c;}

static void unit_checks() {
    // Grid: snap, first slot, plan
    Grid g;g.display=ms(100);g.period=ms(10);g.open_off=-ms(10);g.cutoff_pct=50;
    require(g.snap(ms(100.1))==ms(100) && g.snap(ms(104.9))==ms(100) && g.snap(ms(105.1))==ms(110) && g.snap(ms(94.9))==ms(90),"grid snap within half a period");
    require(g.closes(ms(110))==ms(105),"close = opening + cutoff");
    require(g.first_slot(ms(105),0)==ms(110) && g.first_slot(ms(105.01),0)==ms(120),"first slot closes at or after ready");
    require(g.first_slot(ms(80),ms(130))==ms(140),"first slot after the previous reservation");
    int64_t out[kMaxGen];
    require(plan(ms(100),ms(120),ms(10),out)==1 && out[0]==ms(110),"plan: one in a 2-slot gap");
    require(plan(ms(100),ms(110),ms(10),out)==0,"plan: none in a 1-slot gap");
    require(plan(ms(100),ms(150),ms(10),out)==4 && out[3]==ms(140),"plan: every slot between (4)");require(plan(ms(100),ms(200),ms(10),out)==9 && out[8]==ms(190),"plan: every slot up to kMaxGen");require(plan(ms(100),ms(300),ms(10),out)==kMaxGen && out[kMaxGen-1]==ms(100+10*kMaxGen),"plan: at most kMaxGen (V1704: 11 = the 12 stores less the shown one)");
    // pick: latest finished slot not after this one, newer than shown; rank on the same slot
    Posted a[4]{};a[0]={ms(100),1,ms(1),1,1,true};a[1]={ms(110),2,ms(1),2,0,false};a[2]={ms(120),3,0,1,1,true};a[3]={ms(110),4,ms(1),1,2,true};
    require(pick(a,4,ms(110),ms(10),ms(5),ms(100))==3,"pick: same slot, higher rank");
    require(pick(a,4,ms(120),ms(10),ms(5),ms(100))==3,"pick: unfinished reserved frame not taken");
    require(pick(a,4,ms(100),ms(10),ms(5),0)==0,"pick: never a frame early");
    require(pick(a,4,ms(130),ms(10),ms(5),ms(110))==-1,"pick: nothing newer -> hole");
    require(wait_for_reserved(a,4,ms(120),ms(10),ms(5),ms(6)) && !wait_for_reserved(a,4,ms(120),ms(10),ms(6),ms(6)),"wait for the reserved frame until the cutoff");
    require(release_unseen(1u,2u) && !release_unseen(3u,2u) && chain_free(2u,1u) && !chain_free(3u,1u),"chain rule");
    // forecast: median, slowdown in two frames, a hitch ignored
    Forecast f;for(int i=0;i<8;++i) f.interval.add(ms(15));
    f.interval.add(ms(60));require(f.frame_interval()==ms(15),"one hitch ignored");
    f.interval.add(ms(25));require(f.frame_interval()==ms(25),"a slowdown followed in two frames",static_cast<double>(f.frame_interval())*1e-6);
    Forecast h;require(h.guard(ms(10))==ms(5),"guard: half a period until known");
    for(int i=0;i<64;++i) h.miss.add(ms(i<56?0.5:30));require(h.guard(ms(10))==ms(10),"guard: at most one period");
    Forecast q;for(int i=0;i<64;++i) q.miss.add(-ms(3));require(q.guard(ms(10))==ms(1),"guard: at least 1 ms");
    {Forecast s;for(int i=0;i<64;++i) s.note_miss(i%8==0?ms(40):ms(2),ms(10));require(s.guard(ms(10))<=ms(2) && s.stall_misses==8,"guard: misses over a period (stalls) are counted, not learned");}
}

static std::vector<std::array<double,4>> load(const char* path) {
    std::ifstream fi(path);std::vector<std::array<double,4>> tr;std::string line;
    while(std::getline(fi,line)) {if(line.empty() || line[0]=='#') continue;std::array<double,4> v{};char ch;std::istringstream s(line);s>>v[0]>>ch>>v[1]>>ch>>v[2];if(s>>ch) s>>v[3];tr.push_back(v);}
    return tr;
}

static void refresh_clock_checks() {
    using d2vr::slot_schedule::RefreshClock;
    const std::int64_t T=8'333'333;
    {   // headset v1683, SteamVR 120 Hz: the reported period flips 8.33/16.67 (up to 41.7 ms) while display times stay on the 8.33 lattice
        RefreshClock c;std::int64_t d=1'000'000'000;std::uint32_t r=7;
        for(int i=0;i<2000;++i) {r=r*1103515245u+12345u;const int m=1+static_cast<int>((r>>16)%3);d+=m*T+static_cast<std::int64_t>((r>>8)%40000)-20000;
            c.update(d,(i&1)?2*T:(r>>20)%9==0?5*T:T);}
        require(std::llabs(c.period-T)<20'000,"refresh clock: throttled periods leave the 120 Hz refresh",c.period/1e6,T/1e6);
    }
    {   // the first reports throttled (16.67) then the real 8.33: adopted at once
        RefreshClock c;c.update(1'000'000'000,2*T);c.update(1'016'666'666,T);
        require(c.period==T,"refresh clock: a throttled start gives way to the refresh at once",c.period/1e6);
    }
    {   // the user switching 120 -> 90 Hz: after 16 frames of 11.11
        RefreshClock c;std::int64_t d=1'000'000'000;for(int i=0;i<50;++i) c.update(d+=T,T);
        const std::int64_t N=11'111'111;for(int i=0;i<15;++i) c.update(d+=N,N);
        require(std::llabs(c.period-T)<50'000,"refresh clock: 15 frames of a new rate are not yet a switch",c.period/1e6);
        for(int i=0;i<20;++i) c.update(d+=N,N);
        require(std::llabs(c.period-N)<50'000,"refresh clock: a persistent new rate is taken",c.period/1e6);
    }
    {   // a clock 0.1 % slow: followed by the lattice phase lock
        RefreshClock c;const std::int64_t real=T+8'333;std::int64_t d=1'000'000'000;for(int i=0;i<600;++i) c.update(d+=real*(1+i%2),T);
        require(std::llabs(c.period-real)<1'500,"refresh clock: the display lattice is tracked",c.period/1e6,real/1e6);
    }
}

int main(int argc,char**) {
    const bool verbose=argc>1;
    unit_checks();
    refresh_clock_checks();
    // 1.5 T: no late frame, steps 2,1,2,1, one generated frame per 2-slot gap
    for(double hz:{72.,90.,120.}) {
        auto c=steady(hz,1.5);const auto r=simulate(c);char n[64];std::snprintf(n,sizeof n,"1.5 T at %.0f Hz",hz);report(n,r);
        int late_warm=0;for(auto q:r.late_frames) if(q>static_cast<std::uint64_t>(hz/1.5)) ++late_warm;for(auto q:r.dropped_frames) if(q>static_cast<std::uint64_t>(hz/1.5)) ++late_warm;
        require(late_warm==0,"1.5 T: no late frame after the first second",static_cast<double>(r.late),static_cast<double>(r.dropped));
        int bad=0;for(std::size_t i=10;i+1<r.steps.size();++i) if(r.steps[i]+r.steps[i+1]!=3) ++bad;
        require(bad==0,"1.5 T: steps 2,1,2,1",bad);
        require(r.hole_pct()<0.5,"1.5 T: holes",r.hole_pct());
        require(std::fabs(static_cast<double>(r.gen_shown)-static_cast<double>(r.shown)/2)<0.05*static_cast<double>(r.shown)+3,"1.5 T: one generated frame per 2-slot gap",static_cast<double>(r.gen_shown),static_cast<double>(r.shown));
        require(r.fps>=0.97*r.free_fps,"1.5 T: real fps",r.fps,r.free_fps);
    }
    // 0.8 T: every slot real, never early (the sleep throttles to the display)
    for(double hz:{72.,90.,120.}) {
        auto c=steady(hz,0.8);const auto r=simulate(c);char n[64];std::snprintf(n,sizeof n,"0.8 T at %.0f Hz",hz);report(n,r);
        require(static_cast<double>(r.shown)>=0.98*static_cast<double>(r.slots),"0.8 T: every slot real",static_cast<double>(r.shown),static_cast<double>(r.slots));
        require(r.gen_shown==0 && r.backwards==0,"0.8 T: no generated frame, never backwards");
    }
    // 2.5 T and 4 T: planned generated frames, then repeats
    for(double m:{2.5,4.0}) {
        auto c=steady(90,m);const auto r=simulate(c);char n[64];std::snprintf(n,sizeof n,"%.1f T at 90 Hz",m);report(n,r);
        require(r.late+r.dropped<=r.posted/50,"%.1f T: late",static_cast<double>(r.late));
        require(r.gen_off_plan==0 && r.gen_shown>r.shown,"generated frames planned",static_cast<double>(r.gen_shown));
        const double want_holes=m>3?100.*(m-3)/m:0;   // two generated per gap, the rest repeat
        require(r.hole_pct()<=want_holes+2,"holes: only past two generated per gap",r.hole_pct(),want_holes);
    }
    // a 60 ms hitch: no slot reserved twice, no cascade
    {
        auto c=steady(90,1.5);c.work=[](double t,std::uint64_t){return t>10 && t<10.017?60.:16.67;};const auto r=simulate(c);report("60 ms hitch",r);
        require(r.double_reserved==0,"hitch: no slot reserved twice",static_cast<double>(r.double_reserved));
        int after=0;for(auto q:r.late_frames) if(q>660) ++after;   // the hitch is frame ~600: the two frames already reserved and the hitch frame itself may be late
        require(after==0 && r.late+r.dropped<=6,"hitch: no cascade",static_cast<double>(after),static_cast<double>(r.late+r.dropped));
    }
    // 24 -> 12 ms and back: on plan within 8 frames
    {
        auto c=steady(90,1);c.work=[](double t,std::uint64_t){return (t>6 && t<12)?12.:24.;};const auto r=simulate(c);report("24 -> 12 -> 24 ms",r);
        require(r.late+r.dropped<=12,"step load: late frames settle within 8 frames per step",static_cast<double>(r.late+r.dropped));
    }
    // display times off the grid, a skipped slot, a period change: nothing stuck
    {
        auto c=steady(90,1.5);c.grid_jitter_ms=0.1;const auto r=simulate(c);report("display 0.1 ms off the grid",r);
        require(r.late<=2 && r.hole_pct()<1,"off-grid display times",static_cast<double>(r.late),r.hole_pct());
    }
    {
        auto c=steady(90,1.5);c.skip_at={5.,9.,13.};const auto r=simulate(c);report("three skipped slots",r);
        require(r.late+r.dropped<=6 && r.backwards==0,"skipped slot costs a frame",static_cast<double>(r.late+r.dropped));
    }
    {
        auto c=steady(90,1.5);c.work=[](double,std::uint64_t){return 16.67;};c.hz_at=[](double t){return t<8?90.:120.;};const auto r=simulate(c);report("90 -> 120 Hz",r);
        require(r.fps>10 && r.backwards==0 && r.late+r.dropped<=8,"period change: nothing stuck",r.fps,static_cast<double>(r.late+r.dropped));
    }
    // replay of the recorded sessions: the game's own CPU time + 2.7 ms of the mod's Present work, GPU finished 4 ms (+-1) after the Present start
    struct Tr {const char* path;double hz;};
    std::printf("\nreplay (gameplay frames): guard percentile -> real fps / free / late+dropped %% / holes %%\n");
    for(const Tr t:{Tr{"tests/data/d2-v1669-120hz-gap.csv",120},Tr{"tests/data/d2-v1668-engine-gap.csv",90},Tr{"tests/data/d2-v1657-90hz-gap.csv",90},Tr{"tests/data/d2-v1659-90hz-gap.csv",90}}) {
        auto tr=load(t.path);tr.erase(std::remove_if(tr.begin(),tr.end(),[](const std::array<double,4>& v){return v[2]<=0 || v[1]>250;}),tr.end());
        require(tr.size()>1000,"replay trace (run from the repository root)",static_cast<double>(tr.size()));if(tr.size()<=1000) continue;
        std::printf("%-36s",t.path+11);
        for(int gp:{0,50,80,90,95,99}) {
            Cfg c;c.hz=t.hz;c.guard_pct=gp?gp:1;c.seconds=0;double sum=0;for(const auto& v:tr) sum+=v[1]+2.7;c.seconds=sum/1000;
            auto trc=tr;c.work=[trc](double,std::uint64_t i){return trc[std::min<std::size_t>(i,trc.size()-1)][1]+2.7;};
            std::mt19937 rng(3);std::uniform_real_distribution<double> u(-1,1);
            auto noise=std::make_shared<std::vector<double>>();for(int i=0;i<4096;++i) noise->push_back(4+u(rng));
            auto k=std::make_shared<std::size_t>(0);c.lag=[noise,k](double){return (*noise)[(*k)++%noise->size()];};
            if(gp==0) {c.guard_pct=0;}
            const auto r=simulate(c);
            std::printf(" | p%-2d %5.1f/%5.1f %4.1f%% %4.1f%%",gp,r.fps,r.free_fps,r.late_pct(),r.hole_pct());
            if(gp==95) {report("   p95",r);require(r.late_pct()<=4,"replay: late <= 4 %",r.late_pct());require(r.fps>=0.97*r.free_fps,"replay: real fps >= 0.97 x free-running",r.fps,r.free_fps);}
        }
        std::printf("\n");
    }
    if(verbose) std::printf("verbose\n");
    std::printf(failures?"slot_schedule_check: %d FAILED\n":"slot_schedule_check: all passed\n",failures);
    return failures?1:0;
}
