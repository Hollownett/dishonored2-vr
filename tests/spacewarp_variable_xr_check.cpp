// Lab: the real GameXr, its waiting thread and its generation pass against the paced OpenXR simulator (WARP device, no game): half-rate and
// variable-rate spacewarp (src/spacewarp_variable.hpp) at any refresh rate. The game works `work` ms per frame, plus `gen` ms for every pass it ran
// since the last frame (GPU time), with safe points at random intervals. The player stands `far_m` from the map's origin, turns at 120 degrees a second
// (real time, as native_turning.hpp) and walks at `walk` m/s by the game's clock (whole 1/120 s ticks); the image shown at a Present was sampled a frame
// before (`depth`), the sampled clock jitters, and so does the runtime's wait. The compositor has a deadline: a frame ended later than `deadline` slots
// after its slot opened is displayed one slot later. The simulator refuses a frame call out of order and an xrEndFrame whose display time is not its wait's.
// `steamvr`: no waiting thread (frame calls on the render thread only, at main-thread waits that now and then are far apart) and SteamVR's wait: it gives the
// first slot still open at the call (`open_for` of it), waits only for a slot that has not opened, and every few seconds one frame call takes 35 ms.
// Measured on what is really displayed: the yaw and the player's position of every displayed frame against the line through all of them, slots with nothing new.
// Arguments: none = the checks; `table` = the table only; `stress` = the stress only.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <timeapi.h>
#include "../src/game_xr.hpp"
#include "../src/simulated_xr.hpp"
#include <cstdio>
#include <map>
#include <mutex>
#include <random>
#include <thread>

using Microsoft::WRL::ComPtr;
namespace sim=d2vr::simxr;
namespace {
constexpr double turn_rate=120;   // degrees a second
std::int64_t now_ns() {return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();}
int failures=0;
void require(bool ok,const std::string& what) {if(!ok) {std::printf("FAIL %s\n",what.c_str());++failures;}}
struct Case {double end_block{},hz{72},work{12},jitter{1},gen{1.5},safe_gap{2},grace{0},deadline{.75},far_m{100},walk{0},clock_jitter{.0003};int depth{1};bool switching{},variable{},retarget{true},steamvr{},stalls{},always{true},stress{},authored{};double seconds{5};const char* name="";};
struct Result {double real_fps{},shown_fps{},yaw_rms{},yaw_p99{},pos_rms{},pos_p99{},worst_ms{},holes{},late_end{};std::uint64_t generated{},submitted{},claimed{},late{},errors{},failures{},stuck{},finish_us{};std::size_t backwards{};std::uint64_t owner_violations{},ends_close{};std::string skip;};
std::mutex hooks;std::vector<std::pair<XrTime,std::int64_t>> ends;std::vector<char> end_main;std::vector<std::int64_t> wait_rets;std::thread::id main_thread;struct Call {char what;std::int64_t at;XrTime display;bool main;};std::vector<Call> calls;   // display time, when it was ended
std::int64_t open_off=INT64_MAX;std::vector<XrTime> waits;           // the earliest wait return before its display time: when a slot opens
struct Shown {double yaw,x,y;};std::map<XrTime,Shown> shown;         // what the frame of a display time shows
double end_block=0;   // SteamVR: the share of xrEndFrame calls that block 5-12 ms (user 2026-12-01: 16 % of due times fell inside the Present hook, calls up to 39 ms)
// SteamVR's rules (v1453 broke the session with each): every frame call from ONE thread for the session's life; never two ends within 3/4 of a
// period (two submits in one compositor frame). Counted per run; each is a protocol error in safe().
bool steamvr=false;std::thread::id frame_owner{};std::uint64_t owner_violations=0,ends_close=0;std::int64_t last_end_at=0;
void steamvr_rules(bool end) {
    if(!steamvr) return;
    {std::lock_guard<std::mutex> l(hooks);if(calls.size()<4000) calls.push_back({end?'E':'?',now_ns(),0,std::this_thread::get_id()==main_thread});}
    std::lock_guard<std::mutex> l(hooks);const auto me=std::this_thread::get_id();
    if(frame_owner==std::thread::id{}) frame_owner=me;else if(frame_owner!=me) {frame_owner=me;++owner_violations;}   // a change of thread (one is allowed: the frame thread starts)
    if(end) {const auto now=now_ns();if(last_end_at && now-last_end_at<sim::control.period*3/4) ++ends_close;last_end_at=now;}
}
XrResult XRAPI_CALL begin_hook(XrSession s,const XrFrameBeginInfo* i) {steamvr_rules(false);return sim::begin_frame(s,i);}
XrResult XRAPI_CALL end_hook(XrSession s,const XrFrameEndInfo* i) {
    steamvr_rules(true);
    // LAB_STEAM_COST: SteamVR's measured xrEndFrame cost (headset v1582, 2026-12-02: 1.6 ms mean, 71 ms max): 1-2 ms each, 2 % of them 10-60 ms
    if(steamvr && std::getenv("LAB_STEAM_COST")) {static std::mt19937 rng(5);std::uniform_real_distribution<double> u(0.,1.);double ms;{std::lock_guard<std::mutex> l(hooks);ms=u(rng)<.02?10+50*u(rng):1+u(rng);}
        const auto until=now_ns()+static_cast<std::int64_t>(ms*1e6);while(now_ns()<until) {if(until-now_ns()>2'000'000) Sleep(1);else YieldProcessor();}}
    if(end_block>0) {static std::mt19937 rng(21);std::uniform_real_distribution<double> u(0.,1.);if(u(rng)<end_block) {const auto until=now_ns()+static_cast<std::int64_t>((5+7*u(rng))*1e6);while(now_ns()<until) YieldProcessor();}}
    const auto r=sim::end_frame(s,i);if(XR_SUCCEEDED(r) && i) {std::lock_guard<std::mutex> l(hooks);ends.push_back({i->displayTime,now_ns()});end_main.push_back(std::this_thread::get_id()==main_thread);}return r;}
std::int64_t steamvr_t0=0;constexpr double open_for=.68;std::int64_t steamvr_stall_at=0;std::uint64_t steamvr_late=0;
// SteamVR (docs/research/STEAMVR-SAFE-SUBMIT.md): display times lie on the grid; a call after a slot's threshold gets the next slot
XrResult XRAPI_CALL steamvr_wait(XrSession,const XrFrameWaitInfo*,XrFrameState* f) {
    if(!sim::running) return XR_ERROR_SESSION_NOT_RUNNING;
    if(sim::waited || sim::begun) return sim::invalid();
    const auto per=sim::control.period;auto now=now_ns();
    if(steamvr_stall_at && now>steamvr_stall_at) {steamvr_stall_at=now+3'000'000'000;while(now_ns()<now+35'000'000) YieldProcessor();now=now_ns();}
    if(!steamvr_t0) steamvr_t0=now-per;
    std::int64_t slot=(sim::display_time-1'000'000'000)/per+1;                        // the next slot after the last one given
    while(now>steamvr_t0+slot*per+static_cast<std::int64_t>(open_for*static_cast<double>(per))) ++slot;   // closed already
    const auto open=steamvr_t0+slot*per;
    while(now_ns()<open) {if(open-now_ns()>2'000'000) Sleep(1);else YieldProcessor();}
    sim::waited=true;++sim::summary.waits;sim::display_time=1'000'000'000+slot*per;
    f->predictedDisplayTime=sim::display_time;f->predictedDisplayPeriod=per;f->shouldRender=XR_TRUE;
    {std::lock_guard<std::mutex> l(hooks);open_off=std::min(open_off,open-f->predictedDisplayTime);}
    return XR_SUCCESS;
}
XrResult XRAPI_CALL wait_hook(XrSession s,const XrFrameWaitInfo* i,XrFrameState* f) {
    if(steamvr) {steamvr_rules(false);const auto w=steamvr_wait(s,i,f);{std::lock_guard<std::mutex> l(hooks);wait_rets.push_back(now_ns()-(open_off+f->predictedDisplayTime));}return w;}
    static std::mt19937 rng(3);static std::uniform_real_distribution<double> late(0.,.4);double ms;{std::lock_guard<std::mutex> l(hooks);ms=late(rng);}
    const auto r=sim::wait_frame(s,i,f);if(XR_FAILED(r)) return r;
    const auto at=now_ns();{std::lock_guard<std::mutex> l(hooks);open_off=std::min(open_off,at-f->predictedDisplayTime);}
    while(now_ns()<at+static_cast<std::int64_t>(ms*1e6)) YieldProcessor();
    return r;
}
XrResult XRAPI_CALL dispatch(XrInstance i,const char* name,PFN_xrVoidFunction* out) {
    const auto r=sim::dispatch(i,name,out);const std::string n=name;
    if(XR_SUCCEEDED(r) && n=="xrEndFrame") *out=reinterpret_cast<PFN_xrVoidFunction>(&end_hook);
    if(XR_SUCCEEDED(r) && n=="xrWaitFrame") *out=reinterpret_cast<PFN_xrVoidFunction>(&wait_hook);
    if(XR_SUCCEEDED(r) && n=="xrBeginFrame") *out=reinterpret_cast<PFN_xrVoidFunction>(&begin_hook);
    return r;
}
void observe(XrTime at,const d2vr::SwRigid& O,bool) {
    const auto p=O.apply({0.,1.65,0.});   // the player's head (still in the play space), in the world
    std::lock_guard<std::mutex> l(hooks);shown[at]={std::atan2(O.r[3],O.r[0])*180/3.14159265358979,p[0],p[1]};
}
// rms and 99th percentile of the distance to the least-squares line
std::pair<double,double> off_line(const std::vector<std::pair<double,double>>& pts) {
    double sx=0,sy=0,sxx=0,sxy=0,ss=0;for(const auto& [x,y]:pts) {sx+=x;sy+=y;sxx+=x*x;sxy+=x*y;}
    const double n=static_cast<double>(pts.size()),b=(n*sxy-sx*sy)/(n*sxx-sx*sx),a=(sy-b*sx)/n;std::vector<double> r;
    for(const auto& [x,y]:pts) {const double e=std::abs(y-a-b*x);r.push_back(e);ss+=e*e;}
    std::sort(r.begin(),r.end());return {std::sqrt(ss/n),r[r.size()*99/100]};
}
Result run(const Case& k) {
    ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> context;D3D_FEATURE_LEVEL level{};
    if(FAILED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,&level,&context))) {require(false,"device");return {};}
    const auto period=static_cast<XrDuration>(1e9/k.hz);
    // OpenXR lets a swapchain go with an image acquired (the inline path holds the next generated one); the simulator keeps it: start clean
    sim::chains.clear();sim::spaces.clear();sim::instantiated=sim::session_created=false;
    sim::configure(device.Get());sim::control.paced=true;sim::control.period=sim::control.advance=period;ends.clear();shown.clear();open_off=INT64_MAX;
    steamvr=k.steamvr;end_block=k.end_block;steamvr_t0=0;steamvr_stall_at=0;frame_owner={};owner_violations=ends_close=0;last_end_at=0;end_main.clear();wait_rets.clear();calls.clear();main_thread=std::this_thread::get_id();
    sim::control.head.position={0,1.65f,0};
    d2vr::GameXr::observe_shown=&observe;
    const unsigned size=64;
    const auto texture=[&](DXGI_FORMAT format,UINT bind,const void* data) {
        D3D11_TEXTURE2D_DESC d{};d.Width=d.Height=size;d.MipLevels=d.ArraySize=1;d.Format=format;d.SampleDesc.Count=1;d.BindFlags=bind;
        D3D11_SUBRESOURCE_DATA s{data,size*4,0};ComPtr<ID3D11Texture2D> t;require(SUCCEEDED(device->CreateTexture2D(&d,&s,&t)),"texture");return t;};
    const std::vector<unsigned char> grey(size*size*4,120);const std::vector<float> far_depth(size*size,.01f);
    const auto left=texture(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,0,grey.data()),right=texture(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,0,grey.data());
    const auto dl=texture(DXGI_FORMAT_R32_FLOAT,D3D11_BIND_SHADER_RESOURCE,far_depth.data()),dr=texture(DXGI_FORMAT_R32_FLOAT,D3D11_BIND_SHADER_RESOURCE,far_depth.data());
    Result out;
    {
        std::mt19937 rng(11);std::uniform_real_distribution<double> uni(0.,1.);
        d2vr::GameXr xr(device.Get(),size,size,DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,nullptr,true,true,true,true,1,{}, {},true,&dispatch);
        xr.spacewarp_force_inline=k.steamvr;xr.spacewarp_force_one_thread=xr.spacewarp_one_thread=k.steamvr && std::getenv("LAB_ONE_THREAD");d2vr::safe_mid::mask=d2vr::safe_mid::mask_all;d2vr::safe_mid::hooks_ok=true;d2vr::safe_mid::waits_ok=true;
        xr.spacewarp_enabled=true;xr.spacewarp_variable=k.variable;xr.spacewarp_retarget=k.retarget;xr.spacewarp_variable_grace_ns=static_cast<std::int64_t>(k.grace*1e6);
        std::int64_t start=now_ns();const auto t0=start;std::uint64_t reals=0,frame=0,warm_generated=0,passes_before=0;bool counting=false;std::size_t ends0=0;
        std::uint64_t g0=0,s0=0,c0=0,l0=0,e0=0;double game=0;
        struct Sample {double yaw{},x{},y{};d2vr::GameClock clock{};};std::array<Sample,4> samples{};
        while(!counting || now_ns()-start<static_cast<std::int64_t>(k.seconds*1e9)) {
            const bool authored=k.authored && counting && ((now_ns()-start)/400'000'000)%3==2;   // an execution's camera comes and goes
            double w=k.work+k.jitter*(2*uni(rng)-1);
            const auto passes=xr.spacewarp_generated+xr.spacewarp_retargeted;w+=k.gen*static_cast<double>(passes-passes_before);passes_before=passes;
            if(k.stress && counting) {w=2+26*uni(rng);if(uni(rng)<.01) w=30+90*uni(rng);xr.spacewarp_variable=((now_ns()-start)/1'500'000'000)%2==0;}
            if(k.switching && counting) {   // v1584: the user switches the headset's rate mid-session: 90 -> 72 -> 120 -> 90 Hz, 2 s each
                static const double rates[4]{90,72,120,90};const auto seg=static_cast<std::size_t>(std::min<std::int64_t>((now_ns()-start)/2'000'000'000,3));
                const auto per=static_cast<XrDuration>(1e9/rates[seg]);if(sim::control.period!=per) {std::lock_guard<std::mutex> l(hooks);sim::control.period=sim::control.advance=per;
                    // the SteamVR model's slot grid continues at the new rate: the next slot after the last one given opens about now
                    if(steamvr_t0) {const std::int64_t next=(sim::display_time-1'000'000'000)/per+1;steamvr_t0=now_ns()-next*per;}}
            }
            const auto sampled=now_ns();
            for(std::size_t i=samples.size()-1;i>0;--i) samples[i]=samples[i-1];
            {   // the engine's frame: the turn by real time, the walk by whole ticks of the game clock
                auto& q=samples[0];const double real=static_cast<double>(sampled-t0)*1e-9;
                q.clock.global=real+k.clock_jitter*(2*uni(rng)-1);q.clock.ticks=static_cast<int>(std::clamp(std::floor((q.clock.global-game)*120+.5),0.,12.));game+=q.clock.ticks/120.;
                q.clock.game=game;q.clock.valid=true;q.yaw=turn_rate*real*3.14159265358979/180;q.x=k.far_m+k.walk*game;q.y=k.far_m*.4;
            }
            auto until=sampled+static_cast<std::int64_t>(w*1e6);   // the game's work: delayed by the time its thread spends in our sends
            auto point=now_ns()+static_cast<std::int64_t>(k.safe_gap*uni(rng)*1e6);
            while(now_ns()<until) {if(now_ns()>=point) {const auto spent_from=now_ns();if(d2vr::GameXr::spacewarp_due.load()) xr.spacewarp_safe_point();
                if(d2vr::GameXr::spacewarp_inline_pending.load() && now_ns()>=d2vr::GameXr::spacewarp_inline_due.load()) xr.spacewarp_wait_point(d2vr::safe_mid::render_wait);
                until+=now_ns()-spent_from;
                point=now_ns()+static_cast<std::int64_t>((k.steamvr?uni(rng)<.04?5.:1.2*uni(rng):k.safe_gap*2*uni(rng))*1e6);}YieldProcessor();}
            ++frame;xr.alternate_frame=frame;xr.spacewarp_always=k.always || frame<120;  // the pass compiles its shaders (~10 s without the mod's cache) at its first frame: in the warm-up
            if(frame==120) warm_generated=xr.spacewarp_generated;
            if(xr.tracking_views()) {
                const auto& v=*xr.tracking_views();const auto& q=samples[static_cast<std::size_t>(k.depth)];
                for(UINT eye=0;eye<2;++eye) {
                    xr.record_rendered_eye(eye,v[eye].fov);d2vr::WarpCamera c{};
                    // the game camera: the tracked view in a play space turned by `yaw` about the world's up (z), at the player
                    const double cs=std::cos(q.yaw),sn=std::sin(q.yaw);const auto& p=v[eye].pose.position;
                    const double lx=-p.z,ly=-p.x;c.pose.position={q.x+cs*lx-sn*ly,q.y+sn*lx+cs*ly,p.y};
                    c.pose.basis={{{cs,sn,0},{-sn,cs,0},{0,0,1}}};c.m10=0;c.m11=.1;c.clock=q.clock;
                    xr.record_rendered_camera(eye,c,frame);xr.stale_eye_depth(eye,eye?dr.Get():dl.Get(),size,size,frame);
                }
            }
            const auto p0=now_ns();xr.present(left.Get(),right.Get(),1.6f,1.6f,true,authored,true);++reals;
            if(counting) out.worst_ms=std::max(out.worst_ms,static_cast<double>(now_ns()-p0)/1e6);
            if(!counting && frame>=(k.always?300u:900u)) {  // auto leaves half rate 5 s after a lock
                require(warm_generated>0,"the warm-up generated frames");
                std::lock_guard<std::mutex> l(hooks);
                counting=true;if(!k.steamvr) open_off=INT64_MAX;if(k.steamvr && k.stalls) steamvr_stall_at=now_ns()+1'000'000'000;start=now_ns();reals=0;ends0=ends.size();g0=xr.spacewarp_generated;s0=xr.spacewarp_submitted;c0=xr.spacewarp_claimed;l0=xr.spacewarp_late;e0=sim::summary.protocol_errors;
            }
        }
        const double s=static_cast<double>(now_ns()-start)/1e9;std::lock_guard<std::mutex> l(hooks);
        out.real_fps=static_cast<double>(reals)/s;out.generated=xr.spacewarp_generated-g0;out.submitted=xr.spacewarp_submitted-s0;out.claimed=xr.spacewarp_claimed-c0;out.late=xr.spacewarp_late-l0;
        out.errors=sim::summary.protocol_errors-e0;out.owner_violations=owner_violations;out.ends_close=ends_close;out.failures=xr.spacewarp_failures;out.skip=xr.spacewarp_skip;out.stuck=xr.spacewarp_stuck;
        if(std::getenv("LAB_COUNTERS")) std::printf("   counters: late_slot %llu late_wait %llu steam aimed %llu gone %llu resets %llu inline_late %llu gen %llu sent %llu\n",
            (unsigned long long)xr.spacewarp_late_slot,(unsigned long long)xr.spacewarp_late_wait,(unsigned long long)xr.spacewarp_steam_aimed,(unsigned long long)xr.spacewarp_steam_gone,
            (unsigned long long)xr.spacewarp_steam_resets,(unsigned long long)xr.spacewarp_inline_late,(unsigned long long)xr.spacewarp_generated,(unsigned long long)xr.spacewarp_submitted);
        if(std::getenv("LAB_COUNTERS")) std::printf("   one thread: why=%s real_calls %llu gen_ends %llu taken %llu repeats %llu stuck %llu%c",xr.spacewarp_thread_why,(unsigned long long)xr.spacewarp_one_thread_calls,(unsigned long long)xr.spacewarp_one_thread_ends,(unsigned long long)xr.spacewarp_one_thread_taken,(unsigned long long)xr.spacewarp_one_thread_repeats,(unsigned long long)xr.spacewarp_stuck,10);
        if(std::getenv("LAB_TRACE")) {for(std::size_t i=2000;i<std::min<std::size_t>(calls.size(),2040);++i) std::printf("   call %c %s %+.2f ms%c",calls[i].what,calls[i].main?"main  ":"thread",static_cast<double>(calls[i].at-calls[i-1].at)/1e6,10);}
        if(std::getenv("LAB_TRACE")) {std::printf("   wait returns (periods after open):");for(std::size_t i=std::min<std::size_t>(wait_rets.size(),400);i<std::min<std::size_t>(wait_rets.size(),424);++i) std::printf(" %.2f",static_cast<double>(wait_rets[i])/static_cast<double>(period));std::printf("%c",10);}
        if(std::getenv("LAB_TRACE")) {   // the ends: display time step (periods), wall time step (ms), opened-relative wall time (periods), thread
            for(std::size_t i=ends0+200;i<std::min(ends.size(),ends0+240);++i) std::printf("   end display %+.2f wall %+.2f ms since-open %.2f %s\n",
                static_cast<double>(ends[i].first-ends[i-1].first)/static_cast<double>(period),static_cast<double>(ends[i].second-ends[i-1].second)/1e6,
                static_cast<double>(ends[i].second-open_off-ends[i].first)/static_cast<double>(period),i<end_main.size() && end_main[i]?"main":"thread");
        }
        // what the compositor displayed in each slot: the last frame that made that slot's deadline; a late frame goes to the next slot it can make
        std::map<XrTime,const Shown*> slots;std::size_t late=0,n=0;
        for(std::size_t i=ends0;i<ends.size();++i) {
            auto [at,when]=ends[i];++n;if(i>ends0 && at<=ends[i-1].first) ++out.backwards;
            XrTime slot=at;while(when>open_off+slot+static_cast<std::int64_t>(k.deadline*static_cast<double>(period))) slot+=period;
            if(slot!=at) ++late;
            const auto what=shown.find(at);slots[slot]=what==shown.end()?nullptr:&what->second;
        }
        out.late_end=n?static_cast<double>(late)/static_cast<double>(n):0;
        if(slots.size()>30) {
            const XrTime first=slots.begin()->first,last=slots.rbegin()->first;const double all=static_cast<double>((last-first+period/2)/period+1);
            out.holes=1-static_cast<double>(slots.size())/all;out.shown_fps=static_cast<double>(slots.size())/(static_cast<double>(last-first)*1e-9);
            std::vector<std::pair<double,double>> yaw,x,y;double prev=0,turns=0;bool any=false;
            for(const auto& [at,q]:slots) {
                if(!q) continue;
                if(any && q->yaw-prev>180) turns-=360;else if(any && q->yaw-prev<-180) turns+=360;
                prev=q->yaw;any=true;const double t=static_cast<double>(at-first)*1e-9;yaw.push_back({t,q->yaw+turns});x.push_back({t,q->x});y.push_back({t,q->y});
            }
            if(yaw.size()>30) {std::tie(out.yaw_rms,out.yaw_p99)=off_line(yaw);const auto a=off_line(x),b=off_line(y);out.pos_rms=std::hypot(a.first,b.first)*1000;out.pos_p99=std::max(a.second,b.second)*1000;}
        }
    }
    d2vr::GameXr::observe_shown=nullptr;
    return out;
}
void print(const Case& k,const Result& r) {
    std::printf("%-22s %3.0f Hz work %4.1f: real %5.1f shown %5.1f holes %4.1f%% late %4.1f%% | turn off %.2f p99 %.2f deg | place off %5.1f p99 %5.1f mm | claims %3.0f%% gen/real %.2f | late gen %.1f%% finish p90 %.1f ms | back %zu err %llu fail %llu stuck %llu worst %.0f ms %s\n",
        k.name,k.hz,k.work,r.real_fps,r.shown_fps,100*r.holes,100*r.late_end,r.yaw_rms,r.yaw_p99,r.pos_rms,r.pos_p99,100.*static_cast<double>(r.claimed)/std::max(1.,r.real_fps*k.seconds),
        static_cast<double>(r.generated)/std::max(1.,r.real_fps*k.seconds),100.*static_cast<double>(r.late)/std::max<double>(1,static_cast<double>(r.generated)),static_cast<double>(r.finish_us)/1000,r.backwards,static_cast<unsigned long long>(r.errors),static_cast<unsigned long long>(r.failures),static_cast<unsigned long long>(r.stuck),r.worst_ms,r.skip.c_str());
    std::fflush(stdout);
}
void safe(const Case& k,const Result& r) {
    const std::string n=k.name;
    require(r.errors==0,n+": no frame call out of order");
    require(r.owner_violations<=1,n+": every frame call from one thread (SteamVR; one hand-over to the frame thread): "+std::to_string(r.owner_violations)+" changes");
    if(r.ends_close) std::printf("   %s: %llu frame ends closer than 3/4 period (SteamVR: two submits in one compositor frame)\n",n.c_str(),static_cast<unsigned long long>(r.ends_close));require(r.failures==0,n+": no spacewarp failure");require(r.stuck==0,n+": never stuck");require(r.backwards==0,n+": display times go forward");
}
}
int lab(int argc,char** argv);
int main(int argc,char** argv) {try {return lab(argc,argv);} catch(const std::exception& e) {std::puts((std::string("EXCEPTION ")+e.what()).c_str());return 2;}}
int lab(int argc,char** argv) {
    timeBeginPeriod(1);const std::string mode=argc>1?argv[1]:"";
    const double only_hz=argc>2?std::atof(argv[2]):0,only_work=argc>3?std::atof(argv[3]):0;   // `steamvr 90 19`: that row only
    const auto wanted=[&](double hz,double work) {return (only_hz<=0 || hz==only_hz) && (only_work<=0 || work==only_work);};
    CreateDirectoryW(L"build\\lab-shader-cache",nullptr);d2vr::shader_cache::dir()=L"build\\lab-shader-cache";   // 10 s of compiling per case otherwise
    if(mode=="switch") {   // v1584: refresh-rate switches mid-run (the period the pacer believes must follow)
        for(const bool sv:{false,true}) {Case c;c.name=sv?"SteamVR switch":"switch";c.steamvr=sv;c.hz=90;c.work=10;c.switching=true;c.seconds=8;c.walk=2;c.deadline=sv?1.:.75;
            const auto a=run(c);print(c,a);safe(c,a);}
        return failures?1:0;
    }
    if(mode!="stress") {
        struct Row {double hz,work,jitter=1,block=0;};
        if(mode!="vd") for(const Row row:{Row{72,11},Row{72,17},Row{90,11},Row{90,14},Row{90,17,4},Row{90,19,5},Row{90,12,3,.15},Row{72,16,3,.15},Row{120,8},Row{120,14},Row{90,21,5},Row{90,25,3},Row{72,25,4},Row{120,20,2}}) {
            if(!wanted(row.hz,row.work)) continue;
            Case h;h.name="SteamVR half";h.jitter=row.jitter;h.end_block=row.block;h.steamvr=true;h.hz=row.hz;h.work=row.work;h.walk=2;h.deadline=1.;const auto a=run(h);print(h,a);safe(h,a);
            Case v=h;v.name="SteamVR variable";v.variable=true;const auto b=run(v);print(v,b);safe(v,b);
            const std::string n="SteamVR "+std::to_string(static_cast<int>(row.hz))+" Hz, "+std::to_string(static_cast<int>(row.work))+" ms: ";
            if(mode!="table" && row.jitter<1.5 && row.block==0) {
                require(a.holes<.05,n+"half rate leaves few slots empty");require(b.holes<.05,n+"variable leaves few slots empty");
                require(b.real_fps>a.real_fps*.95,n+"no fewer real frames than half rate");require(b.yaw_rms<.6,n+"a smooth turn");require(b.pos_rms<25,n+"the player does not shake");
            }
        }
        if(mode!="steamvr") for(const Row row:{Row{72,11},Row{72,17},Row{90,11},Row{120,8},Row{120,14},Row{72,22,4},Row{72,25,4},Row{90,21,5},Row{90,25,3},Row{120,20,2}}) {
            if(!wanted(row.hz,row.work)) continue;
            Case h;h.name="half";h.jitter=row.jitter;h.hz=row.hz;h.work=row.work;h.walk=2;const auto a=run(h);print(h,a);safe(h,a);require(a.claimed==0,"half: nothing claims a slot");
            Case v=h;v.name="variable, as drawn";v.variable=true;v.retarget=false;if(mode=="table") {const auto o=run(v);print(v,o);safe(v,o);}
            v.name="variable";v.retarget=true;const auto b=run(v);print(v,b);safe(v,b);
            const std::string n=std::to_string(static_cast<int>(row.hz))+" Hz, "+std::to_string(static_cast<int>(row.work))+" ms: ";
            if(mode.empty() && row.jitter<2) {
                require(b.real_fps>a.real_fps*.95,n+"no fewer real frames than half rate");require(b.holes<=a.holes+.03,n+"no more holes than half rate");
                require(b.yaw_rms<.2,n+"a smooth turn");require(b.yaw_p99<.6,n+"no jerk in the turn");require(b.pos_rms<std::max(12.,a.pos_rms*1.3),n+"the player does not shake");
                require(a.pos_rms<25,n+"half rate: the player does not shake while turning far from the origin");
            }
        }
    }
    if(only_hz<=0 && (mode=="steamvr" || mode=="stress" || mode.empty())) {
        Case x;x.name="SteamVR stress";x.steamvr=true;x.stalls=true;x.variable=true;x.always=false;x.stress=true;x.authored=true;x.seconds=20;x.hz=90;x.deadline=1;const auto r=run(x);print(x,r);safe(x,r);
    }
    if(only_hz<=0 && mode!="table" && mode!="steamvr") {
        Case x;x.name="stress";x.variable=true;x.always=false;x.stress=true;x.authored=true;x.seconds=20;x.hz=72;const auto r=run(x);print(x,r);safe(x,r);
        require(r.worst_ms<60,"stress: no long present");require(r.claimed>0,"stress: slots are claimed");
        Case l;l.name="light";l.hz=90;l.work=5;l.gen=1;l.variable=true;l.always=false;const auto light=run(l);print(l,light);safe(l,light);require(light.real_fps>80,"a light game runs at the full rate");
    }
    timeEndPeriod(1);
    std::puts(failures?"FAILED":"PASS");return failures?1:0;
}
