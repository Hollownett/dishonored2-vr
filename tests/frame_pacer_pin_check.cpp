// Lab: the pinned cadence (FramePacer::pin_auto) against the game's frame time at 60-144 Hz. Pure pacer, simulated clock, the one-thread hold modelled: the real frame's
// slot opens k periods after the last real frame's; a frame that arrives before it waits (idle), one that arrives up to 0.4 T after it still takes it (the hold keeps the slot
// for 3/5 T; the Present's own tail is the rest), a later one takes the first slot it can still make (a miss). Optional GPU work runs one frame behind the CPU (the frame
// fence makes the next Present wait for it: that wait is work) and gives the GPU-inclusive cost of the frame. Fails (non-zero exit) on: a settled k that is not the smallest
// fitting one, a flap, the hard requirements of PLAN-pacing-crossreview-2026-12-07 item 3, a 40 ms hitch that moves k, a GPU-bound game that flaps.
#include "frame_pacer.hpp"
#include <cstdio>
#include <cmath>
#include <random>
#include <functional>
#include <vector>
#include <fstream>
#include <sstream>
#include <string>
using namespace d2vr;
static int failures=0;
static void require(bool ok,const char* what,double a=0,double b=0) {if(!ok) {++failures;std::printf("FAIL %s (%.2f %.2f)\n",what,a,b);}}
struct Out {int k_end{},changes{},flaps{},why{};double fps{},miss{};std::vector<int> ks;std::vector<double> at;};
// work(t_seconds) -> ms; gpu(t) -> ms of GPU work per frame (0: none)
static Out run(double hz,double seconds,const std::function<double(double)>& work_ms,unsigned seed=1,const std::function<double(double)>& gpu_ms=nullptr,double noise_pct=4) {
    FramePacer p;p.fast_lock=true;p.pin_auto=true;p.thread_paced=true;const std::int64_t T=static_cast<std::int64_t>(1e9/hz);
    std::mt19937 rng(seed);std::normal_distribution<double> noise(0,1);
    std::int64_t ret=1'000'000'000,slot=ret;   // slot: the open time of the last real frame's slot (= its display time here)
    p.update(ret,0,slot,T,true);
    Out o;int prev_k=p.k;double last_change=-100;int last_dir=0;std::int64_t frames=0,missed=0;const std::int64_t start=ret;std::int64_t gpu_free=ret,gpu_done_prev=0,prev_cost=0;
    while(ret-start<static_cast<std::int64_t>(seconds*1e9)) {
        const double t=static_cast<double>(ret-start)*1e-9;
        const std::int64_t work=static_cast<std::int64_t>(std::max(1.0,work_ms(t)*(1+noise_pct/100*noise(rng)))*1e6);
        std::int64_t arrive=ret+work;
        if(gpu_ms) {   // this frame's GPU work starts when the CPU starts submitting and the GPU is free; the next Present waits for the previous frame's (the fence)
            arrive=std::max(arrive,gpu_done_prev);
            const std::int64_t g=static_cast<std::int64_t>(gpu_ms(t)*1e6),gs=std::max(ret,gpu_free);gpu_free=gs+g;
            p.pin_gpu_cost=prev_cost;prev_cost=std::max(arrive,gpu_free)-ret;gpu_done_prev=gpu_free;   // the cost of a frame (max(arrival, its GPU done) - the slot before) is known a frame later
        }
        const int k=std::max(p.k,1);std::int64_t next=slot+k*T;
        ++frames;
        if(arrive>next+T*2/5) {++missed;next+=((arrive-next-T*2/5)+T-1)/T*T;}   // the hold gave the slot away: the first slot it can still make
        const std::int64_t taken=std::max(arrive,next);
        p.update(taken,taken-arrive,next,T,true);   // idle = the wait for the slot (work = arrive - previous taken)
        ret=taken;slot=next;
        if(p.k!=prev_k) {const int dir=p.k>prev_k?1:-1;++o.changes;if(last_dir && dir!=last_dir && t-last_change<8) ++o.flaps;if(t>=2) {last_dir=dir;last_change=t;}   /* the first pick is not a flap */ prev_k=p.k;o.ks.push_back(p.k);o.at.push_back(t);}
    }
    o.why=p.pin_why;o.k_end=p.k;o.fps=static_cast<double>(frames)/seconds;o.miss=static_cast<double>(missed)/static_cast<double>(frames);return o;
}
// the smallest k >= 2 whose k periods hold a frame of `ms` (2 % tolerance, as the rule), at most the 50 ms floor
static int want_k(double hz,double ms) {const double T=1000./hz;const int kmax=std::max(2,static_cast<int>(50./T));int k=2;while(k<kmax && k*T*1.02<ms) ++k;return k;}

// Replay (2026-12-07, D2 v1668 SteamVR 90 Hz session, tests/data/d2-v1668-engine-gap.csv): the game's own per-frame CPU time (engine_cpu_gap) through the selector.
// Model, fitted to that session's status at k=3 (work p50/p95 18.1/24.9 ms, cost 25.5/28.3, the trace's gap p50 15.9 over those seconds):
//   the real frame arrives mod = 2.2 ms (our Present tail) + gap after its release; the game's own GPU work is done tail = 3.4 ms after its arrival;
//   our own tail of the Present (eye passes, generation pass, the own device's copy waits) is done on the GPU at release + (k-1) T + 3.3 ms (anchored to the last
//   in-between slot: the fill's End at k=3), and the game's GPU work is queued behind it: done = max(arrival + tail, ours_done). That fits both percentiles:
//   p50 max(18.1 + 3.4, 25.5) = 25.5, p95 max(24.9 + 3.4, 25.5) = 28.3 (a constant tail cannot: it would read 25.5/32.3).
// A frame takes its slot when it arrives by 0.4 T after it opened and the GPU is done by 0.15 T BEFORE it (fitted: at k=2 the session missed ~4 % of slots at a gap p90
// of 15 ms, 14 % at 19-20 ms, none at 13-14); otherwise the first slot both make (a miss).
// `fixed`: the pacer gets FramePacer::pin_gpu_cost_of with our tail's stall (the fix); else max(arrival, done) - release (v1668).
struct Replay {double up_at{-1},first_miss{-1},light_at{-1},down_at{-1};int flaps{},changes{};std::vector<std::pair<double,int>> path;std::vector<int> why;double cost3_p50{},cost3_p95{};};
static Replay replay_d2_v1668(const std::vector<std::array<double,3>>& tr,bool fixed,bool quiet) {
    const double hz=90,mod=2.2,tail=3.4,anchor=3.3;const std::int64_t T=static_cast<std::int64_t>(1e9/hz);
    const auto gap_at=[&](double t,bool* play) {std::size_t lo=0,hi=tr.size();while(hi-lo>1) {const auto m=(lo+hi)/2;if(tr[m][0]<=t) lo=m;else hi=m;}if(play) *play=tr[lo][2]>0;return tr[lo][1];};
    FramePacer p;p.fast_lock=true;p.pin_auto=true;p.thread_paced=true;
    const double t_from=42,t_to=tr.back()[0];std::int64_t ret=static_cast<std::int64_t>(t_from*1e9),slot=ret;p.update(ret,0,slot,T,true);
    Replay r;int prev_k=p.k;std::int64_t prev_cost=0;std::vector<std::int64_t> c3;unsigned qd=0;
    while(static_cast<double>(ret)*1e-9<t_to) {
        const double t=static_cast<double>(ret)*1e-9;bool play=true;const double gap=gap_at(t,&play);const int k=std::max(p.k,1);
        const std::int64_t ours_end=ret+static_cast<std::int64_t>(mod*1e6),arrive=ours_end+static_cast<std::int64_t>(gap*1e6);
        const std::int64_t ours_done=std::max(ours_end,ret+(k-1)*T+static_cast<std::int64_t>(anchor*1e6)),done=std::max(arrive+static_cast<std::int64_t>(tail*1e6),ours_done);
        std::int64_t next=slot+k*T;bool miss=false;
        while(arrive>next+T*2/5 || done>next-T*3/20) {next+=T;miss=true;}
        if(miss && t>55 && t<62 && r.first_miss<0) r.first_miss=t;
        const std::int64_t taken=std::max(arrive,next);
        p.pin_sample=play;p.pin_gpu_cost=prev_cost;
        prev_cost=fixed?p.pin_gpu_cost_of(ret,arrive,done,0,ours_end,ours_done):std::max(arrive,done)-ret;
        if(k==3 && t>145) c3.push_back(prev_cost);
        p.update(taken,taken-arrive,next,T,true);ret=taken;slot=next;
        if(p.k!=prev_k) {const int dir=p.k>prev_k?1:-1;++r.changes;prev_k=p.k;r.path.push_back({t,p.k});r.why.push_back(dir>0?p.pin_why:p.pin_quick_downs!=qd?9:0);qd=p.pin_quick_downs;
            if(dir>0 && t>55 && t<70 && r.up_at<0) r.up_at=t;if(dir<0 && r.up_at>0 && r.down_at<0) r.down_at=t;}
    }
    if(!c3.empty()) {r.cost3_p50=static_cast<double>(FramePacer::pin_pct(c3.data(),static_cast<unsigned>(c3.size()),50))/1e6;r.cost3_p95=static_cast<double>(FramePacer::pin_pct(c3.data(),static_cast<unsigned>(c3.size()),95))/1e6;}
    // light again: after the spike, the first moment from which the next 3 s (the down window) of the trace fit k=2 in this model: the gap's 95th percentile within
    // 2 T - 0.15 T - mod - tail (14.9 ms: >= 95 % of the frames would take their slot)
    const double light=2e3/hz-.15e3/hz-mod-tail;
    for(std::size_t i=0;i<tr.size() && r.light_at<0;++i) if(tr[i][0]>=std::max(60.,r.up_at)) {std::vector<double> v;for(std::size_t j=i;j<tr.size() && tr[j][0]<tr[i][0]+3;++j) v.push_back(tr[j][1]);
        std::sort(v.begin(),v.end());if(v[v.size()*95/100]<=light) r.light_at=tr[i][0];}
    r.flaps=static_cast<int>(p.pin_flaps);   // a down that an up (not a step of the load) undid within 10 s
    if(!quiet) {std::printf("replay D2 v1668 90 Hz (%s): k path",fixed?"fixed cost":"v1668 cost");for(std::size_t i=0;i<r.path.size();++i) std::printf(" %d@%.1fs(%d)",r.path[i].second,r.path[i].first,r.why[i]);
        std::printf("\n   spike: first miss %.1f s, up %.1f s (uneven %.2f s) | light again %.1f s, down %.1f s (%.2f s later) | changes %d flaps %d | cost at k=3 after 145 s p50/p95 %.1f/%.1f ms\n",
            r.first_miss,r.up_at,r.up_at-r.first_miss,r.light_at,r.down_at,r.down_at-r.light_at,r.changes,r.flaps,r.cost3_p50,r.cost3_p95);}
    return r;
}
static void replay_checks() {
    std::ifstream f("tests/data/d2-v1668-engine-gap.csv");std::vector<std::array<double,3>> tr;std::string line;
    while(std::getline(f,line)) {if(line.empty() || line[0]=='#') continue;std::array<double,3> v{};char c;std::istringstream s(line);s>>v[0]>>c>>v[1]>>c>>v[2];tr.push_back(v);}
    require(tr.size()>5000,"replay: the trace tests/data/d2-v1668-engine-gap.csv (run from the repository root)",static_cast<double>(tr.size()));if(tr.size()<=5000) return;
    replay_d2_v1668(tr,false,false);   // v1668's cost: reported (the session's behaviour)
    const auto r=replay_d2_v1668(tr,true,false);
    require(r.up_at>0 && r.up_at-r.first_miss<=1.,"replay: the spike's uneven stretch before the up <= 1 s",r.up_at-r.first_miss);
    require(r.down_at>0 && r.light_at>0 && r.down_at-r.light_at<=3.,"replay: back to k=2 within 3 s of the game being light again",r.down_at-r.light_at);
    require(r.flaps==0,"replay: no flap",r.flaps);
}
int main() {
    replay_checks();
    std::printf("steady game frame rate (fps) x refresh: settled k / real fps / missed %% / k changes\n        ");
    for(double hz:{60.,72.,90.,120.,144.}) std::printf("| %5.0f Hz         ",hz);std::printf("\n");
    for(double fps:{25.,30.,35.,40.,45.,50.,60.,70.,80.}) {
        std::printf("%4.0f fps ",fps);
        for(double hz:{60.,72.,90.,120.,144.}) {
            const auto o=run(hz,20,[&](double){return 1000./fps;});
            std::printf("| k%d %5.1f %4.1f%% %d ",o.k_end,o.fps,100*o.miss,o.changes);
            require(o.k_end==want_k(hz,1000./fps),"settled k (exactly the smallest fitting one)",o.k_end,want_k(hz,1000./fps));
            require(o.flaps==0,"no flap, steady");
        }
        std::printf("\n");
    }
    // hard requirements (plan item 3), with 4 % noise and with 1 %
    struct H {const char* name;double hz,ms;int k;};
    for(const H h:{H{"steady 22 ms at 90 Hz stays k=2",90,22,2},H{"30 fps at 120 Hz settles k=4",120,1000./30,4},H{"45 fps at 90 Hz settles k=2",90,1000./45,2},H{"40 fps at 120 Hz settles k=3",120,25,3}})
        for(double nz:{1.,4.}) for(unsigned seed=1;seed<=4;++seed) {const auto o=run(h.hz,30,[&](double){return h.ms;},seed,nullptr,nz);
            if(seed==1) std::printf("%-34s noise %.0f%%: k %d real %.1f fps missed %.1f%% changes %d\n",h.name,nz,o.k_end,o.fps,100*o.miss,o.changes);
            if(o.k_end!=h.k || o.flaps) {std::printf("   seed %u noise %.0f%% why %d: k path",seed,nz,o.why);for(std::size_t i=0;i<o.ks.size();++i) std::printf(" %d@%.1fs",o.ks[i],o.at[i]);std::puts("");}
            require(o.k_end==h.k && o.flaps==0,h.name,o.k_end,h.k);}
    // 22 ms at 90 Hz after a heavy moment (35 ms for 5 s): back to k=2
    {const auto o=run(90,40,[](double t){return t>5 && t<10?35.:22.;});std::printf("90 Hz 22 ms, 35 ms for 5 s at 5 s: k path");for(int k:o.ks) std::printf(" %d",k);std::printf(" | end k %d\n",o.k_end);
     require(o.k_end==2 && o.changes<=4,"22 ms at 90 Hz returns to k=2 after a heavy moment",o.k_end,o.changes);}
    // boundary cases: the frame time sits right on a budget, with noise, and a slow ramp through it
    struct B {const char* name;double hz;double lo,hi;};
    for(const B b:{B{"90 Hz, 22.2 ms boundary",90,20.5,24.0},B{"120 Hz, 16.7 ms boundary",120,15.0,18.5},B{"120 Hz, 25 ms boundary",120,23.0,27.0},B{"144 Hz, 20.8 ms boundary",144,19.0,22.5},B{"72 Hz, 27.8 ms boundary",72,26.0,29.5}}) {
        int worst=0;for(unsigned seed=1;seed<=8;++seed) {
            const auto ramp=run(b.hz,120,[&](double t){return b.lo+(b.hi-b.lo)*std::min(1.,t/60.);},seed);   // up through the boundary in 60 s, then holding
            const auto hold=run(b.hz,60,[&](double){return (b.lo+b.hi)/2;},seed);
            const auto down=run(b.hz,120,[&](double t){return b.hi-(b.hi-b.lo)*std::min(1.,t/60.);},seed);
            worst=std::max({worst,ramp.flaps,hold.flaps,down.flaps});
            if(seed==1) std::printf("%-26s ramp up: k %d changes %d | holding mid: k %d changes %d | ramp down: k %d changes %d\n",b.name,ramp.k_end,ramp.changes,hold.k_end,hold.changes,down.k_end,down.changes);
            require(ramp.changes<=2 && hold.changes<=2 && down.changes<=2,"boundary: at most the first pick and one change per pass",ramp.changes,down.changes);
        }
        require(worst==0,"boundary: zero flaps");
    }
    // step changes: a heavy area entered and left
    for(double hz:{72.,90.,120.,144.}) {
        const auto o=run(hz,60,[](double t){return t<15?15.:t<35?33.:15.;});
        std::printf("%3.0f Hz  15 ms -> 33 ms at 15 s -> 15 ms at 35 s: k path",hz);for(int k:o.ks) std::printf(" %d",k);std::printf(" | end k %d | flaps %d\n",o.k_end,o.flaps);
        require(o.flaps==0,"step: no flap");require(o.changes<=5,"step: few changes",o.changes);require(o.k_end==want_k(hz,15),"step: back to the light k",o.k_end,want_k(hz,15));
    }
    // a 40 ms hitch (one frame) in a steady game: k never moves
    for(const H h:{H{"120 Hz 16 ms + one 40 ms hitch",120,16,2},H{"90 Hz 22 ms + one 40 ms hitch",90,22,2}}) for(unsigned seed=1;seed<=4;++seed) {
        bool once=false;const auto o=run(h.hz,20,[&](double t){if(t>8 && !once) {once=true;return 40.;}return h.ms;},seed);
        if(seed==1) std::printf("%-34s k %d changes %d\n",h.name,o.k_end,o.changes);
        require(o.k_end==h.k && (o.changes==0 || (o.changes==1 && o.at[0]<2)),h.name,o.k_end,o.changes);}
    // GPU-bound: CPU 8 ms, GPU 20 ms at 120 Hz: k=3 and it stays (the CPU-only work would read 8 ms at k=3 and bring it down to 2, which then misses)
    for(unsigned seed=1;seed<=4;++seed) {const auto o=run(120,40,[](double){return 8.;},seed,[](double){return 20.;});
        if(seed==1) {std::printf("GPU-bound 120 Hz CPU 8 GPU 20 ms: k path");for(int k:o.ks) std::printf(" %d",k);std::printf(" | end k %d flaps %d missed %.1f%%\n",o.k_end,o.flaps,100*o.miss);}
        require(o.k_end==3 && o.flaps==0 && o.changes<=2,"GPU-bound: k=3, no flap",o.k_end,o.changes);}
    // k=1 (knob pin_k1): a light game (6 ms at 90 Hz, GPU-inclusive 6 ms) goes to k=1 after 10 s; without the knob it stays 2
    for(const bool knob:{true,false}) {FramePacer p;p.pin_auto=true;p.pin_k1=knob;p.thread_paced=true;const std::int64_t T=11'111'111;std::int64_t t=1'000'000'000;
     for(int i=0;i<1500;++i) {const int k=std::max(p.k,1);t+=k*T;p.pin_gpu_cost=6'000'000;p.update(t,k*T-6'000'000,t,T,true);}
     std::printf("k=1 knob %s, 6 ms at 90 Hz: k %d\n",knob?"on":"off",p.k);require(p.k==(knob?1:2),"k=1 only with the knob",p.k);}
    std::puts(failures?"FAILED":"PASS");return failures?1:0;
}
