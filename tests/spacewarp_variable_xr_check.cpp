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
#include <d3d11_4.h>
#include <dxgi.h>
#include <timeapi.h>
#include "../src/game_xr.hpp"
#include "../src/simulated_xr.hpp"
#include <cstdio>
#include <cstring>
#include <atomic>
#include <map>
#include <set>
#include <initializer_list>
#include <mutex>
#include <random>
#include <thread>

using Microsoft::WRL::ComPtr;
namespace sim=d2vr::simxr;
namespace {
const double turn_rate=std::getenv("LAB_TURN_RATE")?std::atof(std::getenv("LAB_TURN_RATE")):120;   // degrees a second (LAB_TURN_RATE: slower for low-fps traces; markers are 15 deg apart, so ages past 7.5/rate s alias)
std::int64_t now_ns() {return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();}
int failures=0;
void require(bool ok,const std::string& what) {if(!ok) {std::printf("FAIL %s\n",what.c_str());++failures;}}
struct Case {double end_block{},hz{72},work{12},jitter{1},gen{1.5},safe_gap{2},grace{0},deadline{.75},far_m{100},walk{0},clock_jitter{.0003};int depth{1};bool resize{},ramp{},switching{},variable{},retarget{true},steamvr{},stalls{},always{true},stress{},authored{},latch{},free{},free_gpu{},free_cpu{},free_spike{};double seconds{5},warm_s{0},hitch_at{-1},hitch_ms{40},step_ms{0},step_from{-1},step_to{-1},ms_lo{18},ms_hi{24},ms2_lo{8};const char* name="";};
struct Result {double real_end_p50{-1},real_end_p95{-1},modal_pct{},mismatch_pct{},late_gen_pct{},after_hitch_ok{-1};int k_end{},modal_step{},flaps{},k_changes{};double recover_s{-1},cost_p50{},cost_p95{},stall_pct{};int excused{};std::uint64_t late_src{},misses{};std::string pin;double real_fps{},shown_fps{},yaw_rms{},yaw_p99{},pos_rms{},pos_p99{},worst_ms{},holes{},late_end{};
    std::array<std::uint64_t,6> block{};double latch_off{-1},latch_back{-1},passes_per_real{};std::array<std::uint64_t,5> src{};std::uint64_t q_queued{},q_cancel{},q_press{},q_pdt{},q_same{},overlap_other{};std::array<std::uint64_t,5> q_wait{};std::string overlap_text;std::uint64_t generated{},submitted{},claimed{},late{},errors{},failures{},stuck{},finish_us{};std::size_t backwards{};std::uint64_t owner_violations{},ends_close{},ends_close_counted{},overlap_frame{};std::string gt;std::string real_warp;std::string presenter;std::string failures_json;std::string skip,slots;
    std::uint64_t shown_real{},shown_gen{},ends_n{},q_gen_drop{};std::size_t adjacent{},content_backwards{};std::string presenter0;double run_s{};
    double regularity{-1},gen_coverage{-1};int modal_real_step{};std::uint64_t real_steps{};std::string pattern;double p1_snapped{-1},p1_repeat{-1},p1_regularity{-1},p2_repeat{-1},phase_up_s{-1},phase_down_s{-1},tail_real_fps{-1};};
double dbg_w_sum=0,dbg_w_min=1e9,dbg_w_max=0,dbg_over_sum=0,dbg_over_max=0,dbg_gap_sum=0,dbg_pres_sum=0,dbg_gap_max=0;std::uint64_t dbg_w_n=0;std::int64_t dbg_prev_post=0;
std::mutex hooks;std::vector<std::pair<XrTime,std::int64_t>> ends;std::map<XrTime,std::pair<int,XrTime>> choice_at;std::vector<char> end_main,end_real;std::vector<std::int64_t> wait_rets;std::thread::id main_thread;struct Call {char what;std::int64_t at;XrTime display;bool main;};std::vector<Call> calls;   // display time, when it was ended
std::vector<std::pair<std::int64_t,std::int64_t>> rt_hitches;   // LAB_STEAM_COST: the injected runtime End hitches (wall from, to)
std::int64_t open_off=INT64_MAX;std::vector<XrTime> waits;           // the earliest wait return before its display time: when a slot opens
struct Shown {double yaw,x,y;bool gen{};};std::map<XrTime,Shown> shown;         // what the frame of a display time shows
double end_block=0;   // SteamVR: the share of xrEndFrame calls that block 5-12 ms (user 2026-12-01: 16 % of due times fell inside the Present hook, calls up to 39 ms)
// SteamVR's rules (v1453 broke the session with each): every frame call from ONE thread for the session's life; never two ends within 3/4 of a
// period (two submits in one compositor frame). Counted per run; each is a protocol error in safe().
bool steamvr=false;std::thread::id frame_owner{},wait_owner{};std::uint64_t owner_violations=0,ends_close=0;std::int64_t last_end_at=0;
void steamvr_rules(bool end,int kind=0) {
    if(!steamvr) return;
    {std::lock_guard<std::mutex> l(hooks);if(calls.size()<4000) calls.push_back({end?'E':'?',now_ns(),0,std::this_thread::get_id()==main_thread});}
    std::lock_guard<std::mutex> l(hooks);const auto me=std::this_thread::get_id();
    if(std::getenv("LAB_GAME_THREAD_END")) {   /* the owner rule per call kind: the Wait owner is fixed (one hand-over), Begin and End may come from either thread */
        if(kind==0) {if(wait_owner==std::thread::id{}) wait_owner=me;else if(wait_owner!=me) {wait_owner=me;++owner_violations;}}}
    else if(frame_owner==std::thread::id{}) frame_owner=me;else if(frame_owner!=me) {frame_owner=me;++owner_violations;}   // a change of thread (one is allowed: the frame thread starts)
    if(end) {const auto now=now_ns();if(last_end_at && now-last_end_at<sim::control.period*3/4) {++ends_close;if(std::getenv("LAB_CLOSE")) std::printf("   close End %.3f s gap %.2f ms kind %d%c",static_cast<double>(now%100000000000)*1e-9,static_cast<double>(now-last_end_at)/1e6,d2vr::GameXr::lab_slot_kind.load(),10);}last_end_at=now;}
}
// LAB_GPU_TAIL=ms: the game's GPU work of a frame finishes that long after its Present is called. The runtime's end of a REAL frame (queued behind it
// in the real mod) blocks until then; the gate (LAB_GATE, the knob build/steamvr-finished-frame) reads the same time instead of a query.
std::atomic<std::int64_t> gpu_done_at{0};double gpu_tail_ms=0;
/* v1733 free_gpu: the simulated compositor. It needs 1.5 ms of GPU in every refresh window; the lab counts all the game and
   our GPU work queued (game frames at LAB_GPU_TAIL, passes at LAB_GEN_MS) and, when that leaves less than lab_comp_gpu_ms in
   a refresh window on average, the runtime stretches its next Wait by one period, as SteamVR does to a starved app. */
bool lab_gpu_model=false;double lab_comp_gpu_ms=1.5;std::atomic<std::int64_t> lab_gpu_work_ns{0};
std::int64_t lab_gpu_win_t0=0,lab_gpu_win_work0=0;bool lab_gpu_starved=false;std::uint64_t lab_gpu_stretches=0;
void lab_gpu_note(double ms) {if(lab_gpu_model && ms>0) lab_gpu_work_ns.fetch_add(static_cast<std::int64_t>(ms*1e6),std::memory_order_relaxed);}
void lab_gpu_window(std::int64_t now) {
    if(!lab_gpu_model) return;
    if(!lab_gpu_win_t0) {lab_gpu_win_t0=now;lab_gpu_win_work0=lab_gpu_work_ns.load(std::memory_order_relaxed);return;}
    const auto dt=now-lab_gpu_win_t0;if(dt<500'000'000) return;
    const auto dw=lab_gpu_work_ns.load(std::memory_order_relaxed)-lab_gpu_win_work0;
    const double per_refresh=static_cast<double>(dw)/static_cast<double>(dt)*static_cast<double>(sim::control.period);
    lab_gpu_starved=per_refresh>static_cast<double>(sim::control.period)-lab_comp_gpu_ms*1e6;
    lab_gpu_win_t0=now;lab_gpu_win_work0=lab_gpu_work_ns.load(std::memory_order_relaxed);
    if(std::getenv("LAB_GPU_TRACE")) std::printf("   gpu window: work/refresh %.2f ms, compositor needs %.2f %s%c",per_refresh/1e6,lab_comp_gpu_ms,lab_gpu_starved?"STARVED":"ok",10);
}
// LAB_PRESENTER + LAB_GEN_MS: delivery F's packet and generated pass GPU completion, on the same serial queue as the game's frame.
// The game's frame is done `gpu_tail_ms` after its Present; a pass starts after it and costs `LAB_GEN_MS`. The presenter must wait for
// these fences (as E waits for its slot's frame), or it repeats and drops generated frames the way the headset v1727 session did.
double pr_gen_ms=0;std::atomic<std::int64_t> pr_gpu_free{0},pr_packet_done_ns{0};
std::uint64_t pr_passes_seen=0;d2vr::GameXr* lab_xr=nullptr;
/* The headset's packet fence: 12 ms of game GPU work, about 4 ms of it before the Present publishes the packet, so the fence passes
   about 8 ms after the publish (the v1727 status: packets 8-16 ms old at End). A pass then costs LAB_GEN_MS after that fence.
   G: the packet fence is the game frame's modelled GPU completion (gpu_done_at), so publishing waits for the prior frame's GPU. */
std::int64_t lab_pr_packet_done() {
    if(lab_xr && lab_xr->delivery_variant==6 && !d2vr::GameXr::lab_pr_legacy_g) {const auto d=std::max<std::int64_t>(gpu_done_at.load(),now_ns());pr_packet_done_ns=d;return d;}
    const auto d=now_ns()+static_cast<std::int64_t>(std::max(1.,gpu_tail_ms-4.)*1e6);pr_packet_done_ns=d;return d;}
std::int64_t lab_pr_gen_done() {
    const auto base=std::max(std::max(now_ns(),pr_packet_done_ns.load()),pr_gpu_free.load());
    const auto d=base+static_cast<std::int64_t>(pr_gen_ms*1e6);
    lab_gpu_note(pr_gen_ms);
    pr_gpu_free=d;return d;
}
// LAB_OURS_ANCHOR=ms (2026-12-07, D2 v1668): the mod's own GPU tail of a Present (its passes and own-device copy waits) is done only at its release + (k-1) T + this, and the
// game's next frame's GPU work, queued behind it, is done no earlier (done = max(Present + tail, that)): the anchor the session's k=3 cost showed.
double ours_anchor_ms=0;std::atomic<std::int64_t> ours_done_at{0};
std::int64_t lab_ours_done() {if(!lab_xr) return 0;const auto t=lab_xr->sw_prev_ret_+static_cast<std::int64_t>(std::max(lab_xr->pacer().k,1)-1)*lab_xr->pacer().base+static_cast<std::int64_t>(ours_anchor_ms*1e6);ours_done_at=t;return t;}
// LAB_GEN_MS: the mod's own tail of a Present is done LAB_GEN_MS per posted pass after the real frame's GPU done (a serial queue), so the budget's measured pass cost is LAB_GEN_MS
std::int64_t lab_ours_done_gen() {static std::uint64_t pp=0;if(!lab_xr) return 0;const auto pn=lab_xr->spacewarp_extra_frames+lab_xr->sl_retargeted_;const auto d=pn-pp;   /* a retargeted real frame is a pass too (the mod counts it) */pp=pn;
    return gpu_done_at.load()+static_cast<std::int64_t>(std::atof(std::getenv("LAB_GEN_MS"))*1e6*static_cast<double>(d));}
bool lab_gpu_done() {return now_ns()>=gpu_done_at.load();}
double gm_total=0,gm_delay=0;std::uint64_t gm_n=0;   // LAB_GEN_MS report
std::atomic<std::int64_t> slot_gpu_done{0};std::atomic<std::int64_t> lab_period_ns{11'111'111};   // slots rows: the last real frame's GPU done (a serial GPU queue; the game waits for it before its next Present: one frame in flight)
void wait_gpu() {if(d2vr::GameXr::lab_real_end.load()) while(!lab_gpu_done()) YieldProcessor();}
// LAB_REAL_LATE_WARP_CHECK (with LAB_REAL_LATE_WARP=1 and LAB_OWN_DEVICE=1): at a real frame's End, with a still head, the late warp
// must submit the unwarped layer pose (delta ~ identity) and the same image as its source. The source is a smooth gradient, so a
// half-texel geometry error would show in the pixel compare.
bool lab_real_warp_check=false;
struct RealWarpLab {std::uint64_t frames{},pixels{},bad_pose{},bad_delta{},bad_pixel{},max_pixel{},canted{};double max_pose{},max_delta{};};
RealWarpLab rw_lab;
std::array<ComPtr<ID3D11Texture2D>,2> rw_stage_source{},rw_stage_target{};
void rw_lab_check(const XrFrameEndInfo* end) {
    if(!lab_real_warp_check || !lab_xr || !end || end->layerCount<=0 || !end->layers || !end->layers[0]) return;
    if(end->layers[0]->type!=XR_TYPE_COMPOSITION_LAYER_PROJECTION || !d2vr::GameXr::lab_real_end.load()) return;
    auto& xr=*lab_xr;
    if(!xr.real_warp_lab_ready_ || rw_lab.frames>=40) return;
    const auto* pl=reinterpret_cast<const XrCompositionLayerProjection*>(end->layers[0]);
    if(pl->viewCount!=2 || !pl->views) return;
    xr.real_warp_lab_ready_=false;++rw_lab.frames;
    for(UINT e=0;e<2;++e) {
        const auto& got=pl->views[e].pose;const auto& want=xr.real_warp_source_pose_[e];
        const double dp=std::hypot(std::hypot(static_cast<double>(got.position.x-want.position.x),
            static_cast<double>(got.position.y-want.position.y)),static_cast<double>(got.position.z-want.position.z));
        const double dq=std::hypot(std::hypot(static_cast<double>(got.orientation.x-want.orientation.x),
            static_cast<double>(got.orientation.y-want.orientation.y)),
            std::hypot(static_cast<double>(got.orientation.z-want.orientation.z),static_cast<double>(got.orientation.w-want.orientation.w)));
        const double err=std::max(dp,dq);rw_lab.max_pose=std::max(rw_lab.max_pose,err);if(err>1e-4) ++rw_lab.bad_pose;
        rw_lab.max_delta=std::max(rw_lab.max_delta,xr.real_warp_delta_deg_[e]);if(xr.real_warp_delta_deg_[e]>0.05) ++rw_lab.bad_delta;
        auto* source=xr.real_warp_lab_source_[e];auto* target=xr.real_warp_lab_target_[e];
        if(!source || !target || rw_lab.frames>20) continue;
        ComPtr<ID3D11Device> device;target->GetDevice(&device);auto* ctx=xr.own_.context();
        if(!device || !ctx) continue;
        D3D11_TEXTURE2D_DESC sd{};source->GetDesc(&sd);D3D11_TEXTURE2D_DESC td{};target->GetDesc(&td);
        if(sd.Width!=td.Width || sd.Height!=td.Height || sd.Format!=td.Format) {++rw_lab.bad_pixel;continue;}
        const auto stage=[&](ComPtr<ID3D11Texture2D>& slot) -> ID3D11Texture2D* {
            D3D11_TEXTURE2D_DESC d=td;d.Usage=D3D11_USAGE_STAGING;d.BindFlags=0;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;d.MiscFlags=0;
            if(slot) {D3D11_TEXTURE2D_DESC h{};slot->GetDesc(&h);if(h.Width==d.Width && h.Height==d.Height && h.Format==d.Format) return slot.Get();}
            slot.Reset();return SUCCEEDED(device->CreateTexture2D(&d,nullptr,&slot))?slot.Get():nullptr;};
        auto* ss=stage(rw_stage_source[e]);auto* ts=stage(rw_stage_target[e]);
        if(!ss || !ts) {++rw_lab.bad_pixel;continue;}
        ctx->CopyResource(ss,source);ctx->CopyResource(ts,target);
        D3D11_MAPPED_SUBRESOURCE sm{},tm{};
        if(FAILED(ctx->Map(ss,0,D3D11_MAP_READ,0,&sm)) || FAILED(ctx->Map(ts,0,D3D11_MAP_READ,0,&tm))) {
            if(sm.pData) ctx->Unmap(ss,0);if(tm.pData) ctx->Unmap(ts,0);++rw_lab.bad_pixel;continue;}
        int worst=0;
        for(UINT y=0;y<td.Height;y+=3) for(UINT x=0;x<td.Width;x+=3) {
            const auto* a=static_cast<const unsigned char*>(sm.pData)+static_cast<std::size_t>(y)*sm.RowPitch+x*4;
            const auto* b=static_cast<const unsigned char*>(tm.pData)+static_cast<std::size_t>(y)*tm.RowPitch+x*4;
            for(int c=0;c<4;++c) worst=std::max(worst,std::abs(static_cast<int>(a[c])-static_cast<int>(b[c])));++rw_lab.pixels;}
        ctx->Unmap(ss,0);ctx->Unmap(ts,0);
        rw_lab.max_pixel=std::max(rw_lab.max_pixel,static_cast<std::uint64_t>(worst));if(worst>3) ++rw_lab.bad_pixel;
    }
}
// 2026-12-05 (step 2): which runtime calls overlap in time on different threads (SteamVR runs only; the v1421/v1583 invariant: the frame thread is idle
// for a whole Present, bar its xrWaitFrame). kinds: wait begin end locate acquire image-wait release
constexpr const char* ov_names[]={"wait","begin","end","locate","acquire","image-wait","release"};
struct ActiveCall {int kind;std::thread::id who;};
std::vector<ActiveCall> active_calls;std::array<std::array<std::uint64_t,7>,7> overlaps{};std::mutex ov_mutex;
struct Track {
    int kind;Track(int k):kind(k) {if(!steamvr) return;std::lock_guard<std::mutex> l(ov_mutex);const auto me=std::this_thread::get_id();
        for(const auto& a:active_calls) if(a.who!=me) ++overlaps[static_cast<std::size_t>(std::min(a.kind,kind))][static_cast<std::size_t>(std::max(a.kind,kind))];
        active_calls.push_back({kind,me});}
    ~Track() {if(!steamvr) return;std::lock_guard<std::mutex> l(ov_mutex);const auto me=std::this_thread::get_id();
        for(auto a=active_calls.begin();a!=active_calls.end();++a) if(a->kind==kind && a->who==me) {active_calls.erase(a);break;}}
};
PFN_xrLocateViews real_locate{};PFN_xrAcquireSwapchainImage real_acquire{};PFN_xrWaitSwapchainImage real_image_wait{};PFN_xrReleaseSwapchainImage real_release{};
XrResult XRAPI_CALL locate_hook(XrSession s,const XrViewLocateInfo* i,XrViewState* st,uint32_t c,uint32_t* o,XrView* v) {Track t(3);return real_locate(s,i,st,c,o,v);}
XrResult XRAPI_CALL acquire_hook(XrSwapchain c,const XrSwapchainImageAcquireInfo* i,uint32_t* x) {Track t(4);return real_acquire(c,i,x);}
XrResult XRAPI_CALL image_wait_hook(XrSwapchain c,const XrSwapchainImageWaitInfo* i) {Track t(5);return real_image_wait(c,i);}
XrResult XRAPI_CALL release_hook(XrSwapchain c,const XrSwapchainImageReleaseInfo* i) {Track t(6);return real_release(c,i);}
/* LAB_STALE_RENEW: a Wait while a frame is begun abandons that frame (real runtimes: the next Begin answers XR_FRAME_DISCARDED, a success code) */
std::atomic<bool> renew_discard{false};std::uint64_t stale_ends=0;   /* LAB_STALE_MODEL: Ends whose cycle was a period old */
XrResult XRAPI_CALL begin_hook(XrSession s,const XrFrameBeginInfo* i) {Track t(1);steamvr_rules(false,1);const auto r=sim::begin_frame(s,i);if(XR_SUCCEEDED(r) && renew_discard.exchange(false)) return XR_FRAME_DISCARDED;return r;}
/* LAB_VSYNC_GRID: the fake runtime's own clock - an edge at every refresh of the SteamVR slot grid (steamvr_t0 + n x period) */
bool lab_vsync_fn(float* sec,std::uint64_t* ctr);
void truth_capture(XrTime d);
std::map<XrTime,std::int64_t> wait_ret_at;std::vector<double> end_sub_ms;std::string steamvr_metric_line;   // LAB_SUBMIT_RULE: wait return per display time; per End: submit delay (ms)
bool steamvr_last_late=false,steamvr_skip=false;std::uint64_t steamvr_late_ends=0,steamvr_late0=0;std::string deadline_line;double deadline_per_k=0;std::vector<double> steamvr_end_phase;
std::int64_t steamvr_t0=0;
int last_chain_class=-1;std::uint64_t chain_switches=0,chain_switches0=0;   /* LAB_END_SWITCH_MS */
XrResult XRAPI_CALL end_hook(XrSession s,const XrFrameEndInfo* i) {
    Track t(2);const auto entry_ns=now_ns();steamvr_rules(true,2);
    /* LAB_GEN_MS without reserved slots: a generated image's End waits for its pass on the one GPU queue (the runtime's own wait). */
    if(steamvr && pr_gen_ms>0 && gpu_tail_ms>0 && lab_xr && lab_xr->delivery_variant<5 && !d2vr::GameXr::lab_real_end.load()) {
        const auto until=std::max<std::int64_t>(pr_gpu_free.load(),entry_ns);
        while(now_ns()<until) YieldProcessor();
    }
    if(gpu_tail_ms>0 && i) {   /* v1738: G's real packet is published only after the game frame's GPU fence (lab_pr_packet_done), so its
                                   End must not also wait for gpu_done_at: by then the next game frame may have started and raised it a
                                   whole tail, which made the real End miss the following refresh (120 Hz, GPU 16 ms: 95/s). */
        if(!(lab_xr && lab_xr->delivery_variant==6 && d2vr::GameXr::lab_real_end.load())) wait_gpu();}
    // LAB_STEAM_COST: SteamVR's measured xrEndFrame cost (headset v1582, 2026-12-02: 1.6 ms mean, 71 ms max): 1-2 ms each, 2 % of them 10-60 ms
    if(steamvr && std::getenv("LAB_STEAM_COST")) {static std::mt19937 rng(5);std::uniform_real_distribution<double> u(0.,1.);double ms;{std::lock_guard<std::mutex> l(hooks);ms=(u(rng)<.02 && !std::getenv("LAB_STEAM_NO_STALLS"))?10+50*u(rng):(std::getenv("LAB_STEAM_END_MS")?std::atof(std::getenv("LAB_STEAM_END_MS"))*(.75+.5*u(rng)):1+u(rng));
            const int kind=d2vr::GameXr::lab_slot_kind.load();if(std::getenv("LAB_END_NEW_MS") && (kind==1 || kind>=20) && ms<10) ms=std::atof(std::getenv("LAB_END_NEW_MS"))*(.75+.5*u(rng));}
            /* LAB_END_SWITCH_MS=m (headset v1712: 4 ms when the projection layer names another swapchain than the last End, 1 ms for the same): the chain class is the right eye's image offset (a double-wide gen_out_ names x > 0, the game's eye chains 0) */
            if(i && i->layerCount>0 && i->layers[0]->type==XR_TYPE_COMPOSITION_LAYER_PROJECTION) {const auto* pl=reinterpret_cast<const XrCompositionLayerProjection*>(i->layers[0]);const int cls=pl->views[1].subImage.imageRect.offset.x>0?1:0;
                if(last_chain_class>=0 && cls!=last_chain_class) {++chain_switches;if(std::getenv("LAB_END_SWITCH_MS") && ms<10) ms=std::atof(std::getenv("LAB_END_SWITCH_MS"))*(.75+.5*u(rng));}last_chain_class=cls;}   /* LAB_END_NEW_MS: a new image's End (real or generated; headset A: 3.5-3.9 ms); a repeat keeps the cost below */   // LAB_STEAM_END_MS: the mean (headset v1687: 3.6 ms)
        const auto from=now_ns(),until=from+static_cast<std::int64_t>(ms*1e6);while(now_ns()<until) {if(until-now_ns()>2'000'000) Sleep(1);else YieldProcessor();}
        if(ms>=10) {std::lock_guard<std::mutex> l(hooks);rt_hitches.push_back({from,until});if(std::getenv("LAB_TRUTH_LIST") && i) std::printf("   STALL %.1f ms at End for d %.4f s%c",ms,static_cast<double>(i->displayTime)*1e-9,10);}}
    /* LAB_END_GPU=1: a new image's End also waits for the GPU work in flight (a generation pass, the game's tail) in the lab's serial GPU model */
    if(steamvr && std::getenv("LAB_END_GPU") && i) {const int kind=d2vr::GameXr::lab_slot_kind.load();if(kind==1 || kind>=20) while(now_ns()<slot_gpu_done.load()) YieldProcessor();}
    // LAB_PRE_END_MS=m: an exponentially distributed delay (mean m ms) before the End, standing in for what the lab lacks (the headset's own-device copies / GPU waits before xrEndFrame)
    if(steamvr && std::getenv("LAB_PRE_END_MS")) {static std::mt19937 rng(9);std::uniform_real_distribution<double> u(1e-6,1.);double ms;{std::lock_guard<std::mutex> l(hooks);ms=-std::log(u(rng))*std::atof(std::getenv("LAB_PRE_END_MS"));}
        const auto until=now_ns()+static_cast<std::int64_t>(ms*1e6);while(now_ns()<until) {if(until-now_ns()>2'000'000) Sleep(1);else YieldProcessor();}}
    if(end_block>0) {static std::mt19937 rng(21);std::uniform_real_distribution<double> u(0.,1.);if(u(rng)<end_block) {const auto until=now_ns()+static_cast<std::int64_t>((5+7*u(rng))*1e6);while(now_ns()<until) YieldProcessor();}}
    steamvr_last_late=false;
    /* LAB_STALE_MODEL (headset: SteamVR shows an End whose cycle is a period old as a repeat): the cycle opened at the slot's opening (wait_ret_at); judged at the End call */
    if(steamvr && i && (std::getenv("LAB_STALE_MODEL") || std::getenv("LAB_STALE_RENEW") || std::getenv("LAB_VSYNC_GRID") || std::getenv("LAB_LATE_GEN_SKIP"))) {std::lock_guard<std::mutex> l(hooks);const auto w=wait_ret_at.find(i->displayTime);
        if(w!=wait_ret_at.end() && entry_ns-w->second>=sim::control.period) {steamvr_last_late=true;steamvr_skip=true;++steamvr_late_ends;++stale_ends;}}
    if(steamvr && i && steamvr_t0) {const auto per=sim::control.period;const double ph=static_cast<double>(now_ns()-(steamvr_t0+(i->displayTime-1'000'000'000)))/static_cast<double>(per);
        {std::lock_guard<std::mutex> l(hooks);steamvr_end_phase.push_back(ph);}
        if(std::getenv("LAB_DEADLINE") && ph>std::atof(std::getenv("LAB_DEADLINE"))) {steamvr_last_late=true;steamvr_skip=true;++steamvr_late_ends;}}
    const auto r=sim::end_frame(s,i);
    if(XR_SUCCEEDED(r)) rw_lab_check(i);
    // SteamVR's "App Submit" is taken as the xrEndFrame RETURN time (SteamVR's own End cost is inside the delay). submit delay = return - the slot's opening (steamvr_wait's grid; equal to the wait's return unless the caller came late).
    double sub_ms=-1;if(steamvr && i) {const auto ret=now_ns();std::lock_guard<std::mutex> l(hooks);const auto w=wait_ret_at.find(i->displayTime);if(w!=wait_ret_at.end()) {sub_ms=static_cast<double>(ret-w->second)*1e-6;
        if(std::getenv("LAB_SUBMIT_RULE") && sub_ms*1e6>std::atof(std::getenv("LAB_SUBMIT_RULE"))*static_cast<double>(sim::control.period)) {steamvr_last_late=true;steamvr_skip=true;++steamvr_late_ends;}}}
    if(XR_SUCCEEDED(r) && i && std::getenv("LAB_TRUTH")) truth_capture(i->displayTime+(steamvr_last_late?sim::control.period:0));if(XR_SUCCEEDED(r) && i) {std::lock_guard<std::mutex> l(hooks);ends.push_back({i->displayTime,now_ns()});end_sub_ms.push_back(sub_ms);end_main.push_back(std::this_thread::get_id()==main_thread);end_real.push_back(d2vr::GameXr::lab_real_end.load()?1:0);}return r;}
// LAB_DEADLINE=f (v1688, headset v1687 slot trace: an End completing later than ~47 ms before its display time is shown a refresh later and the
// next wait skips that refresh, 25 % of Ends): an End completing more than f periods after its slot opened is late.
bool lab_vsync_fn(float* sec,std::uint64_t* ctr) {if(!steamvr_t0 || sim::control.period<=0) return false;const auto per=sim::control.period;const auto d=now_ns()-steamvr_t0;if(d<0) return false;*ctr=static_cast<std::uint64_t>(d/per);*sec=static_cast<float>(static_cast<double>(d%per)*1e-9);return true;}
constexpr double open_for=.68;std::int64_t steamvr_stall_at=0;std::uint64_t steamvr_late=0;
// SteamVR (docs/research/STEAMVR-SAFE-SUBMIT.md): display times lie on the grid; a call after a slot's threshold gets the next slot
XrResult XRAPI_CALL steamvr_wait(XrSession,const XrFrameWaitInfo*,XrFrameState* f) {
    if(!sim::running) return XR_ERROR_SESSION_NOT_RUNNING;
    if(sim::begun && !sim::waited && (std::getenv("LAB_STALE_RENEW") || std::getenv("LAB_LATE_GEN_SKIP"))) {sim::begun=false;renew_discard=true;}
    if(sim::waited || sim::begun) return sim::invalid();
    const auto per=sim::control.period;auto now=now_ns();
    lab_gpu_window(now);
    if(steamvr_stall_at && now>steamvr_stall_at) {steamvr_stall_at=now+3'000'000'000;while(now_ns()<now+35'000'000) YieldProcessor();now=now_ns();}
    if(!steamvr_t0) steamvr_t0=now-per;
    std::int64_t slot=(sim::display_time-1'000'000'000)/per+1;                        // the next slot after the last one given
    if(steamvr_skip) {steamvr_skip=false;++slot;}   // LAB_DEADLINE: the refresh a late End took
    if(lab_gpu_starved) {++slot;++lab_gpu_stretches;}   /* v1733 free_gpu: the GPU work leaves under 1.5 ms a refresh: the app's Wait is stretched one period, as SteamVR throttles */
    while(now>steamvr_t0+slot*per+static_cast<std::int64_t>(open_for*static_cast<double>(per))) ++slot;   // closed already
    const auto open=steamvr_t0+slot*per;
    while(now_ns()<open) {if(std::getenv("LAB_SLEEPWAIT") && open-now_ns()>2'000'000) Sleep(1);else SwitchToThread();}
    sim::waited=true;++sim::summary.waits;sim::display_time=1'000'000'000+slot*per;
    f->predictedDisplayTime=sim::display_time;f->predictedDisplayPeriod=per;f->shouldRender=XR_TRUE;
    {std::lock_guard<std::mutex> l(hooks);open_off=std::min(open_off,open-f->predictedDisplayTime);}
    return XR_SUCCESS;
}
XrResult XRAPI_CALL wait_hook(XrSession s,const XrFrameWaitInfo* i,XrFrameState* f) {
    Track t(0);
    if(steamvr) {steamvr_rules(false);const auto from=now_ns();const auto w=steamvr_wait(s,i,f);{std::lock_guard<std::mutex> l(hooks);wait_ret_at[f->predictedDisplayTime]=f->predictedDisplayTime-1'000'000'000+steamvr_t0;   /* SteamVR times the submit from when IT opened the frame (WGP release), not from when a late caller's wait returned */if(wait_ret_at.size()>64) wait_ret_at.erase(wait_ret_at.begin());wait_rets.push_back(now_ns()-(open_off+f->predictedDisplayTime));
        if(calls.size()<4000) {calls.push_back({'w',from,f->predictedDisplayTime,std::this_thread::get_id()==main_thread});calls.push_back({'W',now_ns(),f->predictedDisplayTime,std::this_thread::get_id()==main_thread});}}return w;}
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
    if(XR_SUCCEEDED(r) && n=="xrLocateViews") {real_locate=reinterpret_cast<PFN_xrLocateViews>(*out);*out=reinterpret_cast<PFN_xrVoidFunction>(&locate_hook);}
    if(XR_SUCCEEDED(r) && n=="xrAcquireSwapchainImage") {real_acquire=reinterpret_cast<PFN_xrAcquireSwapchainImage>(*out);*out=reinterpret_cast<PFN_xrVoidFunction>(&acquire_hook);}
    if(XR_SUCCEEDED(r) && n=="xrWaitSwapchainImage") {real_image_wait=reinterpret_cast<PFN_xrWaitSwapchainImage>(*out);*out=reinterpret_cast<PFN_xrVoidFunction>(&image_wait_hook);}
    if(XR_SUCCEEDED(r) && n=="xrReleaseSwapchainImage") {real_release=reinterpret_cast<PFN_xrReleaseSwapchainImage>(*out);*out=reinterpret_cast<PFN_xrVoidFunction>(&release_hook);}
    return r;
}
std::vector<std::pair<XrTime,XrTime>> real_rd;   // SV round 5: per real frame (rendered-for, displayed-at)
void observe_real(XrTime rendered,XrTime displayed) {std::lock_guard<std::mutex> l(hooks);real_rd.push_back({rendered,displayed});}
void observe(XrTime at,const d2vr::SwRigid& O,bool gen) {
    const auto p=O.apply({0.,1.65,0.});   // the player's head (still in the play space), in the world
    std::lock_guard<std::mutex> l(hooks);shown[at]={std::atan2(O.r[3],O.r[0])*180/3.14159265358979,p[0],p[1],gen};
}
/* The presenter's content order, checked independently of its own counter: the content time of every shown real packet / generated
   frame, in display order. A repeat carries no new content and is not reported. */
std::atomic<XrTime> content_last{0};std::atomic<std::uint64_t> content_back{0};
void observe_choice_lab(XrTime display,int kind,XrTime content) {std::lock_guard<std::mutex> l(hooks);choice_at[display]={kind,content};}
void observe_content_lab(XrTime content,XrTime) {
    const auto prev=content_last.load(std::memory_order_relaxed);
    if(prev>0 && content<prev) ++content_back;
    content_last.store(content,std::memory_order_relaxed);
}

// LAB_TRUTH (2026-12-08, headset v1685: "bad frames are still rendered" while every pose metric passed - those metrics read the mod's own
// claims): the frames are checked as a headset shows them. A world-fixed scene, a sphere of radius truth_r around the path's middle with 24
// markers on it, is drawn into each eye image with its true depth. At each End the runtime copies the shown left-eye image and keeps the
// submitted pose. After the run, each frame's marker nearest the image centre is turned back into a direction in the play space (the
// submitted pose and fov, as a compositor does) and compared with where that marker truly is at the frame's display time.
std::atomic<bool> truth_on{false};std::int64_t truth_t0=0;double truth_walk=0,truth_far=0;d2vr::Vec3 truth_c{};constexpr double truth_r=30;
struct TruthEnd {XrTime d{};XrPosef pose{};XrFovf fov{};ComPtr<ID3D11Texture2D> img;int kind{};XrPosef pose1{};XrFovf fov1{};ComPtr<ID3D11Texture2D> img1;};std::vector<TruthEnd> truth_ends;
d2vr::Vec3 truth_marker(int i) {const double az=i*15*3.14159265358979/180,el=(i%2?6:-6)*3.14159265358979/180;
    return {truth_c.x+truth_r*std::cos(el)*std::cos(az),truth_c.y+truth_r*std::cos(el)*std::sin(az),truth_c.z+truth_r*std::sin(el)};}
// One eye image of the scene from camera c (forward, left, up rows; depth = m11 / view z).
void truth_draw(ID3D11DeviceContext* cx,ID3D11Texture2D* color,ID3D11Texture2D* depth,const d2vr::WarpCamera& c,const XrFovf& fov,unsigned n) {
    const double tl=std::tan(fov.angleLeft),tr=std::tan(fov.angleRight),tu=std::tan(fov.angleUp),td=std::tan(fov.angleDown);
    const auto& E=c.pose.position;const auto& f=c.pose.basis[0];const auto& l=c.pose.basis[1];const auto& u=c.pose.basis[2];
    const auto dot=[](const d2vr::Vec3& a,const d2vr::Vec3& b) {return a.x*b.x+a.y*b.y+a.z*b.z;};
    std::vector<double> lum(n*n,120.);std::vector<float> dep(n*n,.01f);
    for(int m=0;m<24;++m) {const auto W=truth_marker(m);const d2vr::Vec3 d{W.x-E.x,W.y-E.y,W.z-E.z};const double z=dot(d,f);if(z<=.1) continue;
        const double tx=-dot(d,l)/z,ty=dot(d,u)/z,px=(tx-tl)/(tr-tl)*n-.5,py=(tu-ty)/(tu-td)*n-.5;
        for(int y=static_cast<int>(py)-4;y<=static_cast<int>(py)+5;++y) for(int x=static_cast<int>(px)-4;x<=static_cast<int>(px)+5;++x) {
            if(x<0 || y<0 || x>=static_cast<int>(n) || y>=static_cast<int>(n)) continue;const double r2=(x-px)*(x-px)+(y-py)*(y-py);if(r2>16) continue;
            lum[y*n+x]=std::max(lum[y*n+x],120+135*std::exp(-r2/(2*1.2*1.2)));}}
    for(unsigned y=0;y<n;++y) for(unsigned x=0;x<n;++x) {   // the sphere's depth along each pixel's ray (view z)
        const double tx=tl+(x+.5)/n*(tr-tl),ty=tu-(y+.5)/n*(tu-td);const d2vr::Vec3 dir{f.x-l.x*tx+u.x*ty,f.y-l.y*tx+u.y*ty,f.z-l.z*tx+u.z*ty};
        const d2vr::Vec3 o{E.x-truth_c.x,E.y-truth_c.y,E.z-truth_c.z};const double a=dot(dir,dir),b=2*dot(o,dir),cc=dot(o,o)-truth_r*truth_r,disc=b*b-4*a*cc;
        if(disc>0) {const double t=(-b+std::sqrt(disc))/(2*a);if(t>.1) dep[y*n+x]=static_cast<float>(.1/t);}}
    std::vector<unsigned char> rgba(n*n*4,255);for(unsigned i=0;i<n*n;++i) rgba[i*4]=rgba[i*4+1]=rgba[i*4+2]=static_cast<unsigned char>(lum[i]);
    cx->UpdateSubresource(color,0,nullptr,rgba.data(),n*4,0);cx->UpdateSubresource(depth,0,nullptr,dep.data(),n*4,0);
}
void truth_capture(XrTime d) {
    const auto& img=sim::summary.images[0];if(!truth_on.load() || sim::summary.layer_type!=XR_TYPE_COMPOSITION_LAYER_PROJECTION || !img) return;
    ComPtr<ID3D11Device> dev;img->GetDevice(&dev);ComPtr<ID3D11DeviceContext> cx;dev->GetImmediateContext(&cx);
    D3D11_TEXTURE2D_DESC sd{};img->GetDesc(&sd);const auto& rc=sim::summary.eyes[0].subImage.imageRect;
    sd.Width=static_cast<UINT>(rc.extent.width);sd.Height=static_cast<UINT>(rc.extent.height);sd.MipLevels=sd.ArraySize=1;sd.Usage=D3D11_USAGE_STAGING;sd.BindFlags=0;
    sd.CPUAccessFlags=D3D11_CPU_ACCESS_READ;sd.MiscFlags=0;sd.SampleDesc={1,0};
    const auto grab=[&](unsigned e) -> ComPtr<ID3D11Texture2D> {   // v1688: both eyes (a frame whose eyes disagree is a double image)
        const auto& im=sim::summary.images[e];if(!im) return {};const auto& r=sim::summary.eyes[e].subImage.imageRect;
        ComPtr<ID3D11Texture2D> st;if(FAILED(dev->CreateTexture2D(&sd,nullptr,&st))) return {};
        const D3D11_BOX box{static_cast<UINT>(r.offset.x),static_cast<UINT>(r.offset.y),0,static_cast<UINT>(r.offset.x+r.extent.width),static_cast<UINT>(r.offset.y+r.extent.height),1};
        cx->CopySubresourceRegion(st.Get(),0,0,0,0,im.Get(),sim::summary.eyes[e].subImage.imageArrayIndex,&box);return st;};
    auto st=grab(0);if(!st) return;auto st1=grab(1);
    std::lock_guard<std::mutex> l(hooks);truth_ends.push_back({d,sim::summary.eyes[0].pose,sim::summary.eyes[0].fov,st,d2vr::GameXr::lab_slot_kind.load(),sim::summary.eyes[1].pose,sim::summary.eyes[1].fov,st1});
}
// After the run: per shown frame the angular error (az, el, degrees) of its marker against the truth at its display time.
struct Truth {double abs_med{};std::size_t frames{},found{},gross{},bino_gross{};double bino_p99{};double az_p99{},az_jump_p99{},el_p99{};std::array<double,8> mean{},p99{};std::array<std::size_t,8> n{};double age_p50{},age_p99{},age_step_p99{};};
Truth truth_report(std::int64_t steam_t0) {
    Truth t;std::vector<std::tuple<XrTime,double,double,int>> e;constexpr double deg=180/3.14159265358979;
    // v1699: the marker nearest a shown direction (az, el), against the truth at d - lag (lag: the run's usual turn latency, seconds)
    const auto nearest=[&](double az,double el,XrTime d,double lag,double& bd,double& baz,double& bel) {
        const double real=static_cast<double>(steam_t0+(d-1'000'000'000)-truth_t0)*1e-9-lag,yaw=turn_rate*real/deg,cs=std::cos(yaw),sn=std::sin(yaw);
        const double px=truth_far+truth_walk*real,py=truth_far*.4;bd=1e9;baz=0;bel=0;
        for(int k=0;k<24;++k) {const auto W=truth_marker(k);const double ddx=W.x-px,ddy=W.y-py,lx=cs*ddx+sn*ddy,ly=-sn*ddx+cs*ddy;
            const double tpx=-ly,tpy=W.z-1.65,tpz=-lx,paz=std::atan2(tpx,-tpz)*deg,pel=std::atan2(tpy,std::hypot(tpx,tpz))*deg;
            double daz=az-paz;while(daz>180) daz-=360;while(daz<-180) daz+=360;const double dd=std::hypot(daz,el-pel);if(dd<bd) {bd=dd;baz=daz;bel=el-pel;}}
    };
    double m_az=0,m_el=0;
    // One eye's shown image: the marker nearest the centre, as a play-space direction, against the truth at d (bd: degrees to the nearest).
    const auto measure=[&](ComPtr<ID3D11Texture2D>& img,const XrPosef& pose,const XrFovf& fov,XrTime d,double& bd,double& baz,double& bel,std::vector<double>& v,unsigned& w,unsigned& h) {
ComPtr<ID3D11Device> dev;img->GetDevice(&dev);ComPtr<ID3D11DeviceContext> cx;dev->GetImmediateContext(&cx);
        D3D11_TEXTURE2D_DESC sd{};img->GetDesc(&sd);D3D11_MAPPED_SUBRESOURCE m{};if(FAILED(cx->Map(img.Get(),0,D3D11_MAP_READ,0,&m))) return false;
        w=sd.Width;h=sd.Height;v.assign(w*h,0.);
        for(unsigned y=0;y<h;++y) for(unsigned x=0;x<w;++x) v[y*w+x]=static_cast<const unsigned char*>(m.pData)[y*m.RowPitch+x*4];
        cx->Unmap(img.Get(),0);img.Reset();
        const double base=*std::min_element(v.begin(),v.end())+8;std::vector<char> seen(w*h,0);double best_r=1e9,bx=0,by=0;bool any=false;
        for(unsigned i=0;i<w*h;++i) if(v[i]>base+20 && !seen[i]) {   // one blob: flood fill, weighted centroid
            std::vector<unsigned> st{i};seen[i]=1;double sw=0,sx=0,sy=0;
            while(!st.empty()) {const auto j=st.back();st.pop_back();const double wt=v[j]-base;sw+=wt;sx+=wt*(j%w);sy+=wt*(j/w);
                const int jx=static_cast<int>(j%w),jy=static_cast<int>(j/w);
                for(const auto& [ox,oy]:{std::pair{1,0},{-1,0},{0,1},{0,-1}}) {const int nx=jx+ox,ny=jy+oy;if(nx<0 || ny<0 || nx>=static_cast<int>(w) || ny>=static_cast<int>(h)) continue;
                    const auto k2=static_cast<unsigned>(ny)*w+static_cast<unsigned>(nx);if(!seen[k2] && v[k2]>base) {seen[k2]=1;st.push_back(k2);}}}
            const double cxp=sx/sw,cyp=sy/sw,r=std::hypot(cxp-(w-1)/2.,cyp-(h-1)/2.);
            if(cxp>3 && cyp>3 && cxp<w-4 && cyp<h-4 && r<best_r) {best_r=r;bx=cxp;by=cyp;any=true;}}
        if(!any) return false;
        const double tx=std::tan(fov.angleLeft)+(bx+.5)/w*(std::tan(fov.angleRight)-std::tan(fov.angleLeft)),ty=std::tan(fov.angleUp)-(by+.5)/h*(std::tan(fov.angleUp)-std::tan(fov.angleDown));
        const auto& q=pose.orientation;const double vx=tx,vy=ty,vz=-1;   // rotate the view ray by the submitted orientation
        const double ix=q.w*vx+q.y*vz-q.z*vy,iy=q.w*vy+q.z*vx-q.x*vz,iz=q.w*vz+q.x*vy-q.y*vx,iw=-q.x*vx-q.y*vy-q.z*vz;
        const double dx=ix*q.w+iw*-q.x+iy*-q.z-iz*-q.y,dy=iy*q.w+iw*-q.y+iz*-q.x-ix*-q.z,dz=iz*q.w+iw*-q.z+ix*-q.y-iy*-q.x;
        const double az=std::atan2(dx,-dz)*deg,el=std::atan2(dy,std::hypot(dx,dz))*deg;
        m_az=az;m_el=el;nearest(az,el,d,0,bd,baz,bel);
        return true;};
    std::vector<double> bino,all_az;std::size_t bino_gross=0;struct Rec {XrTime d;int kind;double az,el;};std::vector<Rec> recs;
    for(auto& f:truth_ends) {
        ++t.frames;std::vector<double> v;unsigned w=0,h=0;double bd=1e9,baz=0,bel=0;
        const bool ok0=f.img && measure(f.img,f.pose,f.fov,f.d,bd,baz,bel,v,w,h);const double az0=m_az,el0=m_el;
        if(f.img1) {std::vector<double> v1;unsigned w1=0,h1=0;double bd1=1e9,baz1=0,bel1=0;
            if(measure(f.img1,f.pose1,f.fov1,f.d,bd1,baz1,bel1,v1,w1,h1) && ok0 && bd1<7 && bd<7) {
                const double dd=std::hypot(baz1-baz,bel1-bel);bino.push_back(dd);if(dd>1.) {++bino_gross;if(std::getenv("LAB_TRUTH_LIST")) std::printf("   truth EYES kind %d d %.4f s left %+.2f right %+.2f%c",f.kind,static_cast<double>(f.d)*1e-9,baz,baz1,10);}}
            else if(ok0 && std::getenv("LAB_TRUTH_LIST")) std::printf("   truth EYE-MISS kind %d d %.4f s right nearest %.1f%c",f.kind,static_cast<double>(f.d)*1e-9,bd1,10);}
        if(!ok0) continue;all_az.push_back(baz);recs.push_back({f.d,f.kind,az0,el0});   /* v1699: every shown frame's absolute error, gross ones too (the game's own turn latency is in it) */
        if(bd>7 && std::getenv("LAB_TRUTH_DUMP")) {static int dumped=0;if(dumped<6) {   // the shown image as a PGM, for a look
            char name[260];std::snprintf(name,sizeof name,"%s/gross-%d-kind%d.pgm",std::getenv("LAB_TRUTH_DUMP"),dumped++,f.kind);
            if(FILE* o=std::fopen(name,"wb")) {std::fprintf(o,"P5 %u %u 255%c",w,h,10);for(const double x:v) std::fputc(static_cast<int>(x),o);std::fclose(o);}}}
        /* v1699: scored after the loop, against the run's usual lag */
    }
    if(all_az.size()>1) {std::vector<double> age,st;for(double z:all_az) age.push_back(-z/turn_rate*1000);for(std::size_t i=1;i<age.size();++i) st.push_back(std::fabs(age[i]-age[i-1]));   /* content age (ms) of each shown frame, display order */
        auto pc=[](std::vector<double> v,double p){std::sort(v.begin(),v.end());return v[static_cast<std::size_t>(p*(v.size()-1))];};t.age_p50=pc(age,.5);t.age_p99=pc(age,.99);t.age_step_p99=pc(st,.99);}
    if(!all_az.empty()) {std::sort(all_az.begin(),all_az.end());t.abs_med=all_az[all_az.size()/2];}
    // v1699: gross = more than 7 deg off the run's usual lag (the game's own turn latency, ~2.5 of its frames, is not the mod's to remove: at 28+ ms
    // frames it alone passed 7 deg and every frame counted as gross). The absolute lag is reported as abs med.
    {const double lag=-t.abs_med/turn_rate;for(const auto& r:recs) {double bd=1e9,baz=0,bel=0;nearest(r.az,r.el,r.d,lag,bd,baz,bel);
        if(bd>7) {++t.gross;if(std::getenv("LAB_TRUTH_LIST")) std::printf("   truth GROSS kind %d d %.4f s nearest %.1f deg (az %+.1f el %+.1f)%c",r.kind,static_cast<double>(r.d)*1e-9,bd,baz,bel,10);continue;}
        ++t.found;e.emplace_back(r.d,baz,bel,r.kind);}}
    truth_ends.clear();if(!bino.empty()) {std::sort(bino.begin(),bino.end());t.bino_p99=bino[bino.size()*99/100];t.bino_gross=bino_gross;}
    if(e.size()<30) return t;
    std::vector<double> a;for(const auto& x:e) a.push_back(std::get<1>(x));std::sort(a.begin(),a.end());const double med=a[a.size()/2];
    std::vector<double> dev,jump,el;std::vector<double> el_all;for(const auto& x:e) el_all.push_back(std::get<2>(x));std::sort(el_all.begin(),el_all.end());const double emed=el_all[el_all.size()/2];
    const auto period=lab_period_ns.load();
    std::array<std::vector<double>,8> byk;
    for(std::size_t i=0;i<e.size();++i) {const auto& [d,az,elv,kind]=e[i];dev.push_back(std::abs(az-med));el.push_back(std::abs(elv-emed));
        const auto kk=static_cast<std::size_t>(std::clamp(kind>=20?2:kind,0,7));t.mean[kk]+=az-med;++t.n[kk];byk[kk].push_back(std::abs(az-med));
        if(i && d-std::get<0>(e[i-1])<period*3/2) jump.push_back(std::abs(az-std::get<1>(e[i-1])));
        if(std::getenv("LAB_TRUTH_ALL") || (std::getenv("LAB_TRUTH_LIST") && std::abs(az-med)>1.5)) std::printf("   truth kind %d d %.4f s az err %+.2f el %+.2f%c",kind,static_cast<double>(d)*1e-9,az-med,elv-emed,10);}
    if(std::getenv("LAB_TRUTH") && recs.size()>2) {   // v1707 holds: what each slot showed (kind 1 real, 2 generated, 3/5 repeat of a real/generated frame), runs of repeats, late reals
        std::map<XrTime,double> err;for(std::size_t i=0;i<e.size();++i) err[std::get<0>(e[i])]=std::abs(std::get<1>(e[i])-med);
        std::vector<XrTime> late;{std::lock_guard<std::mutex> l(hooks);for(const auto& [rd,dp]:real_rd) if(dp-rd>period/2) late.push_back(dp);}std::sort(late.begin(),late.end());
        const auto is_late=[&](XrTime d) {const auto it=std::lower_bound(late.begin(),late.end(),d-1'000'000);return it!=late.end() && *it<=d+1'000'000;};
        const double secs=static_cast<double>(recs.back().d-recs.front().d)*1e-9;std::size_t kn[5]{};std::size_t runs[4]{},late_n=0,late_after=0,real_n=0;std::vector<double> perr[3];
        for(std::size_t i=0;i<recs.size();++i) {const int kd=recs[i].kind,rep=(kd==3||kd==5);++kn[kd==1?0:kd>=20||kd==2?2:rep?3:4];
            if(kd==1) {++real_n;if(is_late(recs[i].d)) {++late_n;if(i && (recs[i-1].kind==3||recs[i-1].kind==5)) ++late_after;}else ++kn[1];}
            if(rep && (!i || !(recs[i-1].kind==3||recs[i-1].kind==5))) {std::size_t n=0;while(i+n<recs.size() && (recs[i+n].kind==3||recs[i+n].kind==5)) {const auto it=err.find(recs[i+n].d);if(it!=err.end()) perr[std::min<std::size_t>(n,2)].push_back(it->second);++n;}++runs[std::min<std::size_t>(n,4)-1];}}
        const auto mean=[](const std::vector<double>& v) {double s=0;for(double x:v) s+=x;return v.empty()?0.:s/static_cast<double>(v.size());};
        const auto pp=[](std::vector<double> v) {if(v.empty()) return 0.;std::sort(v.begin(),v.end());return v[v.size()*99/100];};
        std::printf("holds per s: real on time %.1f late %.1f generated %.1f repeat %.1f | runs 1:%.2f 2:%.2f 3:%.2f 4+:%.2f 2+:%.2f /s | late reals %zu, %.0f%% right after a repeat | repeat err mean/p99 deg by run position: 1st %.2f/%.2f (%zu) 2nd %.2f/%.2f (%zu) 3rd+ %.2f/%.2f (%zu) | span %.1f s%c",
            static_cast<double>(kn[1])/secs,static_cast<double>(late_n)/secs,static_cast<double>(kn[2])/secs,static_cast<double>(kn[3])/secs,runs[0]/secs,runs[1]/secs,runs[2]/secs,runs[3]/secs,(runs[1]+runs[2]+runs[3])/secs,late_n,late_n?100.*static_cast<double>(late_after)/static_cast<double>(late_n):0.,
            mean(perr[0]),pp(perr[0]),perr[0].size(),mean(perr[1]),pp(perr[1]),perr[1].size(),mean(perr[2]),pp(perr[2]),perr[2].size(),secs,10);}
    const auto p99=[](std::vector<double> v) {if(v.empty()) return 0.;std::sort(v.begin(),v.end());return v[v.size()*99/100];};
    t.az_p99=p99(dev);t.az_jump_p99=p99(jump);t.el_p99=p99(el);for(std::size_t kk=0;kk<8;++kk) {if(t.n[kk]) t.mean[kk]/=static_cast<double>(t.n[kk]);t.p99[kk]=p99(byk[kk]);}
    return t;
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
    lab_real_warp_check=std::getenv("LAB_REAL_LATE_WARP_CHECK")!=nullptr;
    /* the simulator's runtime FOV: the check's asymmetric one makes canted_fov turn the view (an identity turn would not test the
       uncant or the depth mapping); every other row keeps the symmetric test FOV */
    if(lab_real_warp_check) {sim::optical_fov[0]=-.95f;sim::optical_fov[1]=.75f;sim::optical_fov[2]=.72f;sim::optical_fov[3]=-.88f;}
    else {sim::optical_fov[0]=-.8f;sim::optical_fov[1]=.8f;sim::optical_fov[2]=.8f;sim::optical_fov[3]=-.8f;}
    rw_lab={};rw_stage_source={};rw_stage_target={};
    const auto period=static_cast<XrDuration>(1e9/k.hz);lab_period_ns=period;
    if(std::getenv("LAB_TRUTH")) {ComPtr<ID3D11Multithread> mt;if(SUCCEEDED(context.As(&mt))) mt->SetMultithreadProtected(TRUE);   // the End's copy runs on the frame thread
        truth_walk=k.walk;truth_far=k.far_m;truth_c={k.far_m+k.walk*(k.warm_s+k.seconds/2),k.far_m*.4,1.65};truth_ends.clear();truth_on=false;}
    // OpenXR lets a swapchain go with an image acquired (the inline path holds the next generated one); the simulator keeps it: start clean
    sim::chains.clear();sim::spaces.clear();sim::instantiated=sim::session_created=false;
    if(std::getenv("LAB_GPU_TAIL")) gpu_tail_ms=std::atof(std::getenv("LAB_GPU_TAIL"));gpu_done_at=0;
    lab_gpu_work_ns=0;lab_gpu_win_t0=0;lab_gpu_win_work0=0;lab_gpu_starved=false;lab_gpu_stretches=0;
    pr_gen_ms=std::getenv("LAB_GEN_MS")?std::atof(std::getenv("LAB_GEN_MS")):0;pr_gpu_free=0;pr_passes_seen=0;pr_packet_done_ns=0;
    sim::configure(device.Get());sim::control.paced=true;sim::control.period=sim::control.advance=period;ends.clear();shown.clear();rt_hitches.clear();open_off=INT64_MAX;
    steamvr=k.steamvr;end_block=k.end_block;steamvr_t0=0;steamvr_stall_at=0;frame_owner=wait_owner={};owner_violations=ends_close=0;last_end_at=0;end_main.clear();end_real.clear();end_sub_ms.clear();wait_ret_at.clear();steamvr_metric_line.clear();wait_rets.clear();calls.clear();main_thread=std::this_thread::get_id();
    sim::keep_last_released=((k.steamvr && std::getenv("LAB_ONE_THREAD")) || std::getenv("LAB_TRUTH")) && !std::getenv("LAB_SHOW_ACQUIRED");   /* LAB_SHOW_ACQUIRED: a runtime that shows the last ACQUIRED image (SteamVR unverified, 2026-12-08) */   /* truth: a real runtime shows the last RELEASED image */{std::lock_guard<std::mutex> l(ov_mutex);active_calls.clear();overlaps={};}   // step 2: xrEndFrame shows the last released image
    sim::control.head.position={0,1.65f,0};d2vr::GameXr::slot_space_from_start=std::getenv("LAB_OLD_SPACING")==nullptr;d2vr::GameXr::slot_far_first=std::getenv("LAB_FAR_FIRST")!=nullptr;d2vr::GameXr::slot_retarget=std::getenv("LAB_SLOT_RETARGET")!=nullptr;d2vr::GameXr::slot_legacy_send=std::getenv("LAB_LEGACY_SEND")!=nullptr;d2vr::GameXr::slot_real_via_out=std::getenv("LAB_OLD_CHAINS")==nullptr;   /* v1698: the v1697 send thread (in-slot wait + spacing sleep + fresh repeats) */steamvr_late_ends=0;steamvr_skip=false;steamvr_end_phase.clear();
    // LAB_HEAD=deg: the head yaws +-deg at 0.7 Hz (headset play: the head is never still); the truth check is head-independent (each frame's
    // marker goes through its own submitted pose), so any error it shows is an image drawn for a pose other than the one it is sent with.
    static double head_amp=0;head_amp=std::getenv("LAB_HEAD")?std::atof(std::getenv("LAB_HEAD"))*3.14159265358979/180:0;
    sim::control.head_at=head_amp>0?+[](XrTime t) -> XrPosef {const double a=head_amp*std::sin(2*3.14159265358979*.7*static_cast<double>(t)*1e-9)*.5;
        return XrPosef{{0,static_cast<float>(std::sin(a)),0,static_cast<float>(std::cos(a))},{0,1.65f,0}};}:nullptr;
    d2vr::GameXr::observe_shown=&observe;d2vr::GameXr::observe_real=&observe_real;d2vr::GameXr::observe_content=&observe_content_lab;d2vr::GameXr::observe_choice=&observe_choice_lab;choice_at.clear();content_last=0;content_back=0;real_rd.clear();
    const unsigned size=64;
    const auto texture=[&](DXGI_FORMAT format,UINT bind,const void* data) {
        D3D11_TEXTURE2D_DESC d{};d.Width=d.Height=size;d.MipLevels=d.ArraySize=1;d.Format=format;d.SampleDesc.Count=1;d.BindFlags=bind;
        D3D11_SUBRESOURCE_DATA s{data,size*4,0};ComPtr<ID3D11Texture2D> t;require(SUCCEEDED(device->CreateTexture2D(&d,&s,&t)),"texture");return t;};
    const std::vector<unsigned char> grey=[&] {
        std::vector<unsigned char> v(size*size*4,120);
        if(lab_real_warp_check) for(UINT y=0;y<size;++y) for(UINT x=0;x<size;++x) {
            auto* p=v.data()+(static_cast<std::size_t>(y)*size+x)*4;
            p[0]=static_cast<unsigned char>(x*4);p[1]=static_cast<unsigned char>(y*4);
            p[2]=static_cast<unsigned char>((x+y)*2);p[3]=255;
        }
        return v;}();const std::vector<float> far_depth(size*size,.01f);
    const auto left=texture(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,0,grey.data()),right=texture(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,0,grey.data());
    const auto dl=texture(DXGI_FORMAT_R32_FLOAT,D3D11_BIND_SHADER_RESOURCE,far_depth.data()),dr=texture(DXGI_FORMAT_R32_FLOAT,D3D11_BIND_SHADER_RESOURCE,far_depth.data());
    Result out;
    {
        std::mt19937 rng(11);std::uniform_real_distribution<double> uni(0.,1.);
        d2vr::GameXr::steamvr_stale_renew=std::getenv("LAB_STALE_RENEW")!=nullptr;d2vr::GameXr::steamvr_vsync_grid=std::getenv("LAB_VSYNC_GRID")!=nullptr;d2vr::GameXr::steamvr_late_gen_skip=std::getenv("LAB_LATE_GEN_SKIP")!=nullptr;d2vr::FramePacer::pin_auto_v1=std::getenv("LAB_PIN_V1")!=nullptr;d2vr::GameXr::steamvr_frame_meter=std::getenv("LAB_METER_OFFLINE")!=nullptr;   /* v1720: never the real OpenVR in the lab */
        d2vr::SteamVrMeter::lab_vsync=std::getenv("LAB_VSYNC_GRID")?&lab_vsync_fn:nullptr;d2vr::SteamVrMeter::lab_dll_override=std::getenv("LAB_METER_OFFLINE")?L"Z:/no/such/openvr_api.dll":L"";
        d2vr::GameXr::steamvr_game_thread_end=std::getenv("LAB_GAME_THREAD_END")!=nullptr;d2vr::GameXr::gt_tripped_=false;d2vr::GameXr::own_device_wanted=std::getenv("LAB_OWN_DEVICE")?2:0;   /* the product's SteamVR path: session on the mod's own device, 8 gen stores (2 = even without a runtime name) */
        d2vr::GameXr::real_late_warp=std::getenv("LAB_REAL_LATE_WARP")!=nullptr;   /* step a: the lab has no own device (LAB_OWN_DEVICE off), so the fallback is the expected path and is counted */
        d2vr::GameXr xr(device.Get(),size,size,DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,nullptr,true,true,true,true,1,{}, {},true,&dispatch);
        xr.canted_views=lab_real_warp_check;   /* the check renders (records) a canted symmetric frustum, as the game does */
        xr.delivery_variant=std::getenv("LAB_PRESENTER")?(std::atoi(std::getenv("LAB_PRESENTER"))==2?6:5):std::getenv("LAB_GAME_THREAD_END")?4:3;   /* v1721 defaults to E (End on the game thread); the one-thread rows keep the pinned D End unless the game-thread End is asked for; LAB_PRESENTER=1 delivery F, =2 delivery G */
        if(xr.delivery_variant>=5) xr.gpu_queue_limit=false;   /* F/G: the pass runs on the mod's own device in production, so the game's GPU fence never includes it; the lab has no own device and its pass would otherwise stall the free-running game by the pass cost every frame */
        if(std::getenv("LAB_FREE_UNPACED")) xr.free_run_unpaced=true;
        if(const char* g=std::getenv("LAB_GUARD")) xr.slot_guard_pct=std::atoi(g);xr.spacewarp_force_inline=k.steamvr;xr.spacewarp_force_one_thread=xr.spacewarp_one_thread=k.steamvr && std::getenv("LAB_ONE_THREAD");d2vr::safe_mid::mask=d2vr::safe_mid::mask_all;d2vr::safe_mid::hooks_ok=true;d2vr::safe_mid::waits_ok=true;
        xr.spacewarp_per_slot=std::getenv("LAB_PER_SLOT")!=nullptr;xr.vd_pin_k3=std::getenv("LAB_VD_K3")!=nullptr;xr.steamvr_pinned_k_force=std::getenv("LAB_PIN_K")?std::atoi(std::getenv("LAB_PIN_K")):0;xr.steamvr_half_pinned=!std::getenv("LAB_AUTO_RATE");xr.steamvr_pacing=std::getenv("LAB_FLOW")!=nullptr;xr.steamvr_resize_recover=!std::getenv("LAB_LEGACY_RESIZE");xr.steamvr_queue_half_horizon=!std::getenv("LAB_QH_OLD_HORIZON");xr.steamvr_queue_half=std::getenv("LAB_QUEUE_HALF") && std::atoi(std::getenv("LAB_QUEUE_HALF"))==1;xr.steamvr_queued_real=!(std::getenv("LAB_QUEUED") && std::atoi(std::getenv("LAB_QUEUED"))==0);   // 2026-12-05 (step 2): LAB_QUEUED=0 the real frame waits for its slot, 1 (default) it is queued
        xr.slot_pacing=std::getenv("LAB_SLOTS")!=nullptr;d2vr::GameXr::slot_hold_move_from=std::getenv("LAB_HOLD_FROM")?std::atoi(std::getenv("LAB_HOLD_FROM")):1;d2vr::GameXr::slot_late_bind=std::getenv("LAB_LATE_BIND")!=nullptr;d2vr::GameXr::slot_gen_flush=std::getenv("LAB_NO_FLUSH")==nullptr;d2vr::GameXr::slot_gen_cover=std::getenv("LAB_NO_GEN_COVER")==nullptr;d2vr::GameXr::slot_gen_full=std::getenv("LAB_GEN_FULL")!=nullptr;if(const char* cp=std::getenv("LAB_COVER_PCT")) d2vr::GameXr::slot_gen_cover_pct=std::atoi(cp);if(const char* cp=std::getenv("LAB_CUTOFF")) xr.slot_cutoff_pct=std::atoi(cp);   /* v1698: the reservation grid cutoff (0 = the slot opening) */d2vr::simxr::control.strict=std::getenv("LAB_STRICT")!=nullptr;d2vr::simxr::control.throttle_report=std::getenv("LAB_THROTTLE")!=nullptr;xr.slot_late_move=std::getenv("LAB_NO_LATE_MOVE")==nullptr;d2vr::GameXr::slot_early_real=std::getenv("LAB_NO_EARLY_REAL")==nullptr;d2vr::GameXr::slot_hold_move=std::getenv("LAB_NO_HOLD_MOVE")==nullptr;if(std::getenv("LAB_REACH")) d2vr::GameXr::slot_late_reach=std::atof(std::getenv("LAB_REACH"));d2vr::simxr::summary.call_order_errors=0;   /* a real runtime's call rules (stage 2): out-of-order swapchain calls counted */if(const char* n=std::getenv("LAB_FAIL_CHAINS_AFTER")) {d2vr::simxr::control.fail_chains_after=static_cast<unsigned>(std::atoi(n));d2vr::simxr::control.chains_created=0;}if(const char* dir=std::getenv("LAB_SLOT_TRACE")) {xr.spacewarp_trace=true;std::string d(dir);xr.afw_capture_dir=std::wstring(d.begin(),d.end());}   /* slot-trace.csv for tools/slot_trace.py */xr.slot_replace=std::getenv("LAB_SLOT_NO_REPLACE")==nullptr;slot_gpu_done=0;d2vr::GameXr::lab_slot_done_ns=gpu_tail_ms>0?+[](std::int64_t posted) -> std::int64_t {static unsigned n=0;static const int every=std::getenv("LAB_LATE_EVERY")?std::atoi(std::getenv("LAB_LATE_EVERY")):0;   /* every Nth real frame 1.5 periods later than forecast (headset v1684: 28 % late) */
            const auto spike=(every>0 && ++n%static_cast<unsigned>(every)==0)?static_cast<std::int64_t>(lab_period_ns.load()*(std::getenv("LAB_LATE_PERIODS")?std::atof(std::getenv("LAB_LATE_PERIODS")):1.5)):0;const auto d=std::max(posted,slot_gpu_done.load())+static_cast<std::int64_t>(gpu_tail_ms*1e6)+spike;slot_gpu_done=d-spike;return d;}:nullptr;   // slots: one GPU queue   // 2026-12-08 reserved slots
        xr.steamvr_finished_gate=k.steamvr && std::getenv("LAB_GATE");d2vr::GameXr::lab_gpu_done=gpu_tail_ms>0?&lab_gpu_done:nullptr;d2vr::GameXr::lab_gpu_done_ns=gpu_tail_ms>0?+[]() -> std::int64_t {return gpu_done_at.load();}:nullptr;d2vr::GameXr::lab_pr_packet_ns=gpu_tail_ms>0 && xr.delivery_variant>=5?&lab_pr_packet_done:nullptr;d2vr::GameXr::lab_pr_gen_ns=pr_gen_ms>0 && xr.delivery_variant>=5?&lab_pr_gen_done:nullptr;d2vr::GameXr::lab_pr_game_gpu_us=xr.delivery_variant>=5 && !d2vr::GameXr::lab_pr_legacy_g?+[]() -> std::int64_t {return static_cast<std::int64_t>(gpu_tail_ms*1000.);}:nullptr;d2vr::GameXr::lab_pr_pass_gpu_us=xr.delivery_variant>=5 && !d2vr::GameXr::lab_pr_legacy_g?+[]() -> std::int64_t {return static_cast<std::int64_t>(pr_gen_ms*1000.);}:nullptr;ours_anchor_ms=std::getenv("LAB_OURS_ANCHOR")?std::atof(std::getenv("LAB_OURS_ANCHOR")):0;ours_done_at=0;lab_xr=&xr;d2vr::GameXr::lab_gpu_ours_done_ns=ours_anchor_ms>0 && gpu_tail_ms>0 && !std::getenv("LAB_NO_OURS_FENCE")?&lab_ours_done:(std::getenv("LAB_GEN_MS") && std::getenv("LAB_SLOTS") && gpu_tail_ms>0?&lab_ours_done_gen:nullptr);if(const char* gm=std::getenv("LAB_GEN_MAX")) d2vr::GameXr::gen_max_per_real=std::atoi(gm);if(const char* bp=std::getenv("LAB_BUDGET_PCT")) d2vr::GameXr::gen_budget_pct=std::atoi(bp);   /* LAB_NO_OURS_FENCE: the anchor without the second mark (v1668's cost) */xr.spacewarp_enabled=true;xr.spacewarp_variable=k.variable;xr.spacewarp_variable_auto=k.latch || !std::getenv("LAB_VARIABLE_ALWAYS");   /* 2026-12-05: variable stays on unless auto */ xr.spacewarp_retarget=k.retarget;xr.spacewarp_variable_grace_ns=static_cast<std::int64_t>(k.grace*1e6);
        std::vector<std::int64_t> rt;std::int64_t resize_t=0;int resize_spike=0;std::array<double,6> ph{};double phn=0;std::int64_t hitch_ns=0;std::uint64_t pin_changes0=0;
        std::uint64_t ends_close0=0;std::int64_t start=now_ns();const auto t0=start;truth_t0=t0;std::uint64_t reals=0,frame=0,warm_generated=0,passes_before=0;bool counting=false;std::size_t ends0=0;
        std::uint64_t g0=0,s0=0,c0=0,l0=0,e0=0,qgd0=0;double game=0;
        std::array<std::uint64_t,6> block0{};std::array<std::uint64_t,5> src0{},qw0{};std::uint64_t q0=0,qc0=0,qp0=0,qd0=0,qs0=0,pass0=0;bool latch_off_seen=false,latch_back_seen=false;
        std::size_t phase1_ends=0;bool phase1_seen=false,up_seen=false,down_seen=false;std::int64_t tail_from=0;std::uint64_t tail_reals0=0;   /* v1735 free_cpu */
        struct Sample {double yaw{},x{},y{};d2vr::GameClock clock{};};std::array<Sample,4> samples{};
        while(!counting || now_ns()-start<static_cast<std::int64_t>(k.seconds*1e9)) {
            const bool authored=k.authored && counting && ((now_ns()-start)/400'000'000)%3==2;   // an execution's camera comes and goes
            /* free_cpu (v1735): the game's own CPU is uniform in ms_a +/- 2 ms for the first 10 s of the counted run and
               ms_b +/- 1 ms for the next 10 s; the GPU is the cell's flat 3 ms, the generation pass 6.3 ms. */
            double w=k.free_spike?(uni(rng)<1./7.?k.ms_hi:k.ms_lo):k.free_cpu?(counting && now_ns()-start>=10'000'000'000?k.ms2_lo+2.*uni(rng)-1.:k.ms_lo+4.*uni(rng)-2.):k.free?k.ms_lo+(k.ms_hi-k.ms_lo)*uni(rng):k.work+k.jitter*(2*uni(rng)-1);   /* free_spike: p50 at ms_lo with a 1-in-7 ms_hi overrun (p90 at ms_hi) and a rarer 1.5 % 4.5 ms hitch past the presenter's deadline, the real overrun the backup covers */
            if(counting) {dbg_w_sum+=w;++dbg_w_n;dbg_w_min=std::min(dbg_w_min,w);dbg_w_max=std::max(dbg_w_max,w);}
            const auto passes=xr.spacewarp_generated+xr.spacewarp_retargeted;w+=k.gen*static_cast<double>(passes-passes_before);passes_before=passes;
            if(k.latch && counting) {   // 2026-12-05 (Fable 5.2 latch row): 3 s of heavy work, then light; variable must come back
                const double t=static_cast<double>(now_ns()-start)*1e-9;w+=(t<3?24.:std::getenv("LAB_LATCH_LIGHT")?std::atof(std::getenv("LAB_LATCH_LIGHT")):8.)-k.work;   // a light room: the game could run at the full rate   // the generation passes' cost stays in w
                const auto brief=xr.spacewarp_brief_json();const bool variable_on=brief.find("\"variable\":{\"on\":true")!=std::string::npos;   // the pacer is the GameXr's own
                if(std::getenv("LAB_TRACE")) {static int last_half=-1;const int half=static_cast<int>(t*2);if(half!=last_half) {last_half=half;
                    const auto num=[&](const char* key) {const auto at=brief.find(key);return at==std::string::npos?std::string("?"):brief.substr(at+std::strlen(key),brief.find_first_of(",}",at+std::strlen(key))-at-std::strlen(key));};
                    std::printf("   latch t=%.1f variable %d k %s work_p50 %s ms\n",t,variable_on?1:0,num("\"k\":").c_str(),num("\"work_ms_p50\":").c_str());}}
                if(t<3 && !variable_on && !latch_off_seen) {latch_off_seen=true;out.latch_off=t;}
                if(t>=3 && latch_off_seen && !latch_back_seen && variable_on) {latch_back_seen=true;out.latch_back=t-3;}
            }
            if(k.step_from>=0 && counting) {const double t=static_cast<double>(now_ns()-start)*1e-9;if(t>=k.step_from && t<k.step_to) w+=k.step_ms-k.work;}   // a heavy stretch
            if(const char* np=std::getenv("LAB_NOISE_PCT")) {static std::mt19937 nr(77);static std::uniform_real_distribution<double> nu(-1.,1.);w*=1+nu(nr)*std::atof(np)/100.;}   /* v1720: the game's own frame-time noise */
            if(k.hitch_at>=0 && counting && !hitch_ns && static_cast<double>(now_ns()-start)*1e-9>=k.hitch_at) {hitch_ns=now_ns();w=k.hitch_ms;}   // one long game frame
            if(k.resize && counting) {   // SV round 4: at 30% of the run a render change: 4 spike frames (60 ms), then a steadier but 4 ms heavier game
                const double t=static_cast<double>(now_ns()-start)*1e-9;
                if(!resize_t && t>=k.seconds*.3) {resize_t=now_ns();resize_spike=4;xr.note_render_change();}
                if(resize_spike>0) {w=60;--resize_spike;} else if(resize_t) w+=4;}
            if(k.ramp && counting) {const double t=static_cast<double>(now_ns()-start)*1e-9,f=1-std::abs(2*t/k.seconds-1);w+=12+12*std::clamp(f,0.,1.)-k.work;}   // SV round 3: work 12 -> 24 -> 12 ms over the run
            if(const char* fa=std::getenv("LAB_FAST_AT")) {const double at=std::atof(fa),ts=static_cast<double>(now_ns()-start)*1e-9;if(ts>=at && ts<at+3) w=4;}   /* v1701 (headset v1700): the game outruns the refresh for 3 s (after a load) */
            if(const char* gt=std::getenv("LAB_GAME_TRACE")) {static std::vector<std::pair<double,double>> tr;static std::vector<double> cum;static bool loaded=false;   /* recorded headset game timing: "interval_ms gpu_lag_ms" per line */
                if(!loaded) {loaded=true;if(std::FILE* f=std::fopen(gt,"r")) {char ln[256];while(std::fgets(ln,sizeof ln,f)) {double a,b;if(ln[0]!='#' && std::sscanf(ln,"%lf %lf",&a,&b)==2) tr.emplace_back(a,b);}std::fclose(f);}}
                if(cum.empty()) {double t=0;for(const auto& x:tr) cum.push_back(t+=x.first);}
                if(!tr.empty()) {const double at=std::fmod(static_cast<double>(now_ns()-start)*1e-6,cum.back());const auto& e=tr[static_cast<std::size_t>(std::upper_bound(cum.begin(),cum.end(),at)-cum.begin())%tr.size()];w=e.first;gpu_tail_ms=std::max(0.,e.second-e.first);}}   /* indexed by elapsed time: a slow replay still sweeps the whole trace */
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
            if(counting) {const double over=static_cast<double>(now_ns()-until)*1e-6;dbg_over_sum+=over;dbg_over_max=std::max(dbg_over_max,over);}
            ++frame;xr.alternate_frame=frame;xr.spacewarp_always=k.always || frame<120;  // the pass compiles its shaders (~10 s without the mod's cache) at its first frame: in the warm-up
            if(frame==120) warm_generated=xr.spacewarp_generated;
            if(xr.tracking_views()) {
                const auto& v=*xr.tracking_views();const auto& q=samples[static_cast<std::size_t>(k.depth)];
                for(UINT eye=0;eye<2;++eye) {
                    if(lab_real_warp_check) {
                        /* A canted render record, as the game writes it: the runtime's asymmetric FOV turned into its symmetric
                           canted frustum, so the late warp's uncant and depth mapping are exercised (not an identity turn). */
                        const auto& f=v[eye].fov;
                        if(const auto cant=d2vr::canted_fov(f.angleLeft,f.angleRight,f.angleUp,f.angleDown)) {
                            const auto& o=v[eye].pose.orientation;
                            const auto q2=d2vr::normalized(d2vr::multiplied(d2vr::Quaternion{o.x,o.y,o.z,o.w},
                                d2vr::Quaternion{cant->rotation[0],cant->rotation[1],cant->rotation[2],cant->rotation[3]}));
                            const XrQuaternionf recorded{static_cast<float>(q2.x),static_cast<float>(q2.y),static_cast<float>(q2.z),static_cast<float>(q2.w)};
                            xr.record_rendered_eye(eye,{-cant->half_x,cant->half_x,cant->half_y,-cant->half_y},&recorded);
                        } else xr.record_rendered_eye(eye,f);
                    } else xr.record_rendered_eye(eye,v[eye].fov);
                    d2vr::WarpCamera c{};
                    // the game camera: the tracked view in a play space turned by `yaw` about the world's up (z), at the player
                    const double cs=std::cos(q.yaw),sn=std::sin(q.yaw);const auto& p=v[eye].pose.position;
                    const double lx=-p.z,ly=-p.x;c.pose.position={q.x+cs*lx-sn*ly,q.y+sn*lx+cs*ly,p.y};
                    {   // the head's orientation too (v1688: LAB_HEAD; OpenXR -Z forward, -X left, +Y up -> play forward, left, up; then the play yaw)
                        const auto& o=v[eye].pose.orientation;
                        const auto rot=[&](double x,double y,double z) {const double qx=o.x,qy=o.y,qz=o.z,qw=o.w;
                            const double tx=2*(qy*z-qz*y),ty=2*(qz*x-qx*z),tz=2*(qx*y-qy*x);
                            const double rx=x+qw*tx+(qy*tz-qz*ty),ry=y+qw*ty+(qz*tx-qx*tz),rz=z+qw*tz+(qx*ty-qy*tx);
                            const double a0=-rz,a1=-rx,a2=ry;return d2vr::Vec3{cs*a0-sn*a1,sn*a0+cs*a1,a2};};
                        c.pose.basis={rot(0,0,-1),rot(-1,0,0),rot(0,1,0)};}
                    c.m10=0;c.m11=.1;c.clock=q.clock;
                    if(std::getenv("LAB_TRUTH")) truth_draw(context.Get(),eye?right.Get():left.Get(),eye?dr.Get():dl.Get(),c,v[eye].fov,size);
                    xr.record_rendered_camera(eye,c,frame);xr.stale_eye_depth(eye,eye?dr.Get():dl.Get(),size,size,frame);
                }
            }
            {static const double gen_ms=std::getenv("LAB_GEN_MS")?std::atof(std::getenv("LAB_GEN_MS")):0;static std::uint64_t pp=0;   /* LAB_GEN_MS: one GPU queue; each generated pass the Present queued behind the real frame costs this much and delays the next real frame (the wait below) */
                if(gen_ms>0 && std::getenv("LAB_SLOTS") && gpu_tail_ms>0) {const auto pn=xr.spacewarp_extra_frames+(std::getenv("LAB_RETARGET_FREE")?0:xr.sl_retargeted_);   /* one per posted slot pass (spacewarp_generated undercounts them) */const auto d=pn-pp;pp=pn;if(d>0) {slot_gpu_done=std::max<std::int64_t>(slot_gpu_done.load(),now_ns())+static_cast<std::int64_t>(gen_ms*1e6*static_cast<double>(d));if(counting) gm_total+=gen_ms*static_cast<double>(d);}}
                if(gen_ms>0 && counting) {gm_delay+=std::max(0.,static_cast<double>(slot_gpu_done.load()-now_ns())*1e-6);++gm_n;}}
            if(std::getenv("LAB_SLOTS") && gpu_tail_ms>0) while(now_ns()<slot_gpu_done.load()) YieldProcessor();   // one frame in flight (gpu_queue_limit's fence)
            const auto p0=now_ns();gpu_done_at=std::max<std::int64_t>(p0+static_cast<std::int64_t>(gpu_tail_ms*1e6),ours_anchor_ms>0?ours_done_at.load():0);if(xr.delivery_variant>=5 && gpu_tail_ms>0) gpu_done_at=std::max<std::int64_t>(gpu_done_at.load(),pr_gpu_free.load());pr_gpu_free=gpu_done_at.load();lab_gpu_note(gpu_tail_ms);const bool lab_menu=std::getenv("LAB_MENU") && (now_ns()-t0)%2'000'000'000>1'600'000'000;   /* a menu (the wheel) 0.4 s in every 2 s: slot mode leaves and comes back (headset v1683: the leave held the Present > 250 ms) */
            const auto pre_present=now_ns();
            xr.present(left.Get(),right.Get(),1.6f,1.6f,!lab_menu,authored,true);++reals;if(ours_anchor_ms>0) lab_ours_done();   /* the anchor holds with or without the second mark */
            const auto post_present=now_ns();
            if(counting) {if(dbg_prev_post>0) {const double gap=static_cast<double>(pre_present-dbg_prev_post)*1e-6;dbg_gap_sum+=gap;dbg_gap_max=std::max(dbg_gap_max,gap);}dbg_pres_sum+=static_cast<double>(post_present-pre_present)*1e-6;}dbg_prev_post=post_present;
            if(pr_gen_ms>0 && gpu_tail_ms>0 && !std::getenv("LAB_SLOTS") && xr.delivery_variant<5) {   /* E/D: passes queued behind this frame on the one GPU queue; a generated End waits for them (above) */
                const auto pn=xr.spacewarp_generated+xr.spacewarp_extra_frames+(std::getenv("LAB_RETARGET_FREE")?0:xr.spacewarp_retargeted);const auto d=pn-pr_passes_seen;pr_passes_seen=pn;
                if(d>0) pr_gpu_free=std::max<std::int64_t>(pr_gpu_free.load(),gpu_done_at.load())+static_cast<std::int64_t>(pr_gen_ms*1e6*static_cast<double>(d));
            }
            if(counting) {const auto& tm=xr.timing;ph[0]+=tm.wait_ns;ph[1]+=tm.begin_ns;ph[2]+=tm.locate_input_ns;ph[3]+=tm.transfer_ns;ph[4]+=tm.submit_ns;ph[5]+=tm.end_ns-tm.start_ns;++phn;}
            if(counting && k.free_cpu) {   /* v1735 free_cpu: the phase A boundary and the governor's own up/down times */
                const double t=static_cast<double>(now_ns()-start)*1e-9;
                if(!phase1_seen && t>=10.) {std::lock_guard<std::mutex> pl(hooks);phase1_seen=true;phase1_ends=ends.size();out.p1_snapped=xr.pr_snapped_rate_;}
                if(phase1_seen) {
                    if(!up_seen && xr.pr_snapped_rate_>=k.hz-0.5) {up_seen=true;out.phase_up_s=t-10.;}
                    if(!down_seen && xr.pr_snapped_rate_<=k.hz*.5+.5) {down_seen=true;out.phase_down_s=t-10.;}
                    if(!tail_from && t>=15.) {tail_from=now_ns();tail_reals0=reals;}
                }
            }
            if(std::getenv("LAB_CLASS") && (frame%9)==0) {static bool lm=false;const bool m=xr.spacewarp_brief_json().find("\"mode\":true")!=std::string::npos;if(m!=lm) {lm=m;std::printf("   slot mode %d at %.2f s (counting %d)%c",m?1:0,static_cast<double>(now_ns()-t0)*1e-9,counting?1:0,10);}}
            if(std::getenv("LAB_INTERVAL") && (frame%30)==0) {const auto j=xr.spacewarp_brief_json();const auto at=j.find("\"interval_ms\":");if(at!=std::string::npos) std::printf("   interval %.2f s %.2f ms%c",static_cast<double>(now_ns()-t0)*1e-9,std::atof(j.c_str()+at+14),10);}
            if(std::getenv("LAB_KPATH")) {static int lk=-1;if(xr.pacer().k!=lk) {lk=xr.pacer().k;std::printf("   k -> %d at %.2f s (counting %d) why %d misses %u%c",lk,static_cast<double>(now_ns()-t0)*1e-9,counting?1:0,xr.pacer().pin_why,xr.pacer().pin_misses,10);}}
            if(std::getenv("LAB_MENU")) {static std::array<std::uint64_t,8> was{};if(xr.input_skips!=was) {std::printf("   input skipped at %.3f s menu %d: [%llu %llu %llu %llu %llu %llu]%c",static_cast<double>(now_ns()-t0)*1e-9,lab_menu?1:0,(unsigned long long)xr.input_skips[0],(unsigned long long)xr.input_skips[1],(unsigned long long)xr.input_skips[2],(unsigned long long)xr.input_skips[3],(unsigned long long)xr.input_skips[4],(unsigned long long)xr.input_skips[5],10);was=xr.input_skips;}}
            if(std::getenv("LAB_MENU") && now_ns()-p0>30'000'000) std::printf("   long present %.1f ms at %.2f s menu %d mode %d (wait %.1f begin %.1f locate %.1f transfer %.1f submit %.1f)%c",static_cast<double>(now_ns()-p0)/1e6,static_cast<double>(now_ns()-t0)*1e-9,lab_menu?1:0,xr.spacewarp_brief_json().find("\"mode\":true")!=std::string::npos?1:0,xr.timing.wait_ns/1e6,xr.timing.begin_ns/1e6,xr.timing.locate_input_ns/1e6,xr.timing.transfer_ns/1e6,xr.timing.submit_ns/1e6,10);
            if(counting) {out.worst_ms=std::max(out.worst_ms,static_cast<double>(now_ns()-p0)/1e6);if(k.resize) rt.push_back(now_ns());}
            if(!counting && (k.warm_s>0?frame>=120 && now_ns()-t0>=static_cast<std::int64_t>(k.warm_s*1e9):frame>=(k.always?300u:900u))) {  // auto leaves half rate 5 s after a lock
                require(warm_generated>0,"the warm-up generated frames");
                std::lock_guard<std::mutex> l(hooks);
                counting=true;dbg_w_sum=0;dbg_w_n=0;dbg_w_min=1e9;dbg_w_max=0;dbg_over_sum=0;dbg_over_max=0;dbg_gap_sum=0;dbg_pres_sum=0;dbg_gap_max=0;dbg_prev_post=0;truth_on=std::getenv("LAB_TRUTH")!=nullptr;ends_close0=ends_close;pin_changes0=xr.pacer().pin_changes;if(!k.steamvr) open_off=INT64_MAX;if(k.steamvr && k.stalls) steamvr_stall_at=now_ns()+1'000'000'000;steamvr_late0=steamvr_late_ends;stale_ends=0;chain_switches0=chain_switches;gm_total=gm_delay=0;gm_n=0;start=now_ns();reals=0;ends0=ends.size();g0=xr.spacewarp_generated;s0=xr.spacewarp_submitted;c0=xr.spacewarp_claimed;l0=xr.spacewarp_late;e0=sim::summary.protocol_errors;
                real_rd.clear();xr.sw_hold_n_=xr.sw_hold_ns_sum_=xr.sw_hold_ns_max_=xr.sw_direct_n_=0;block0=xr.spacewarp_block_hist;src0=xr.spacewarp_slot_src;qw0=xr.spacewarp_q_wait_hist;q0=xr.spacewarp_q_queued;qc0=xr.spacewarp_q_cancelled;qp0=xr.spacewarp_q_backpressure;qd0=xr.spacewarp_q_pdt_miss;qs0=xr.spacewarp_q_same_slot;pass0=xr.spacewarp_generated+xr.spacewarp_retargeted;out.presenter0=xr.presenter_json_();qgd0=xr.spacewarp_q_gen_dropped;
                {std::lock_guard<std::mutex> ol(ov_mutex);overlaps={};}
            }
        }
        const double s=static_cast<double>(now_ns()-start)/1e9;std::lock_guard<std::mutex> l(hooks);
        out.run_s=s;
        out.real_fps=static_cast<double>(reals)/s;out.generated=xr.spacewarp_generated-g0;out.submitted=xr.spacewarp_submitted-s0;out.claimed=xr.spacewarp_claimed-c0;out.late=xr.spacewarp_late-l0;
        out.errors=sim::summary.protocol_errors-e0;out.q_gen_drop=xr.spacewarp_q_gen_dropped-qgd0;
        if(k.free_cpu) {   /* v1735 free_cpu: phase A's repeat share and real cadence regularity, and phase B's settled real rate */
            std::uint64_t nreal=0,ngen=0,nrep=0;XrTime prev=0;std::map<long,int> steps;
            for(std::size_t i=ends0;i<phase1_ends && i<ends.size();++i) {
                if(i<end_real.size() && end_real[i]) {++nreal;if(prev>0) ++steps[static_cast<long>((ends[i].first-prev+period/2)/period)];prev=ends[i].first;}
                else {const auto it=choice_at.find(ends[i].first);const int kind=it==choice_at.end()?-1:it->second.first;if(kind==1) ++ngen;else if(kind==2) ++nrep;}
            }
            const double shown_n=static_cast<double>(nreal+ngen+nrep);
            out.p1_repeat=shown_n>0?100.*static_cast<double>(nrep)/shown_n:-1.;
            std::uint64_t n2=0,nrep2=0;for(std::size_t i=phase1_ends;i<ends.size();++i) {++n2;const auto it=choice_at.find(ends[i].first);if(it!=choice_at.end() && it->second.first==2) ++nrep2;}
            out.p2_repeat=n2?100.*static_cast<double>(nrep2)/static_cast<double>(n2):-1.;
            int tot=0,best=0;for(const auto& [d,c]:steps) {tot+=c;if(c>best) best=c;}
            out.p1_regularity=tot?100.*static_cast<double>(best)/static_cast<double>(tot):-1.;
            if(tail_from>0) out.tail_real_fps=static_cast<double>(reals-tail_reals0)/(static_cast<double>(now_ns()-tail_from)*1e-9);
        }
        if(std::getenv("LAB_GEN_MS")) std::printf("   gpu_model: gen_ms %s total_gen_gpu_ms %.0f mean_real_gpu_done_delay_ms %.2f real_fps %.1f passes_per_real %.2f%c",std::getenv("LAB_GEN_MS"),gm_total,gm_n?gm_delay/static_cast<double>(gm_n):0.,out.real_fps,gm_total/std::atof(std::getenv("LAB_GEN_MS"))/std::max<double>(1,static_cast<double>(reals)),10);
        if(k.steamvr && (std::getenv("LAB_STALE_MODEL") || std::getenv("LAB_STALE_RENEW") || std::getenv("LAB_VSYNC_GRID") || std::getenv("LAB_LATE_GEN_SKIP") || std::getenv("LAB_METER_OFFLINE"))) {const auto b=xr.spacewarp_brief_json();const auto a=b.find("\"steamvr_meter\""),e=b.find("\"steamvr_game_thread_end\"");
            std::printf("   modes: stale_ends %llu late_ends %llu | %s%c",(unsigned long long)stale_ends,(unsigned long long)(steamvr_late_ends-steamvr_late0),a==std::string::npos?"?":b.substr(a,e-a).c_str(),10);
            if(std::getenv("LAB_METER_OFFLINE")) {Sleep(300);const auto b2=xr.spacewarp_brief_json();require(b2.find("\"steamvr_meter\":{\"ok\":0")!=std::string::npos,"meter stays off when openvr_api.dll cannot load");}}
        if(std::getenv("LAB_OWN_DEVICE")) {const auto b=xr.spacewarp_brief_json();const auto i=b.find("\"own_device\"");std::printf("   %s%c",i==std::string::npos?"own_device ?":b.substr(i,160).c_str(),10);}
        if(k.steamvr) {std::vector<double> v;std::size_t skipped=0;for(std::size_t j=ends0;j<ends.size() && j<end_sub_ms.size();++j) {if(end_sub_ms[j]>=0) v.push_back(end_sub_ms[j]);if(j>ends0 && ends[j].first-ends[j-1].first>=sim::control.period*3/2) ++skipped;}
            std::sort(v.begin(),v.end());const auto q=[&](double f) {return v.empty()?0.:v[std::min(v.size()-1,static_cast<std::size_t>(f*static_cast<double>(v.size())))];};const std::size_t n=ends.size()>ends0?ends.size()-ends0:0;
            char b[300];std::snprintf(b,sizeof b,"steamvr-metric: n %zu submit_ms p50 %.1f p90 %.1f p99 %.1f p995 %.1f max %.1f | skipped_per_k %.0f",n,q(.5),q(.9),q(.99),q(.995),v.empty()?0.:v.back(),n>1?1000.*static_cast<double>(skipped)/static_cast<double>(n-1):0.);steamvr_metric_line=b;{const std::uint64_t late=steamvr_late_ends-steamvr_late0;deadline_per_k=n?1000.*static_cast<double>(late)/static_cast<double>(n):0.;char d[200];std::snprintf(d,sizeof d,"deadline late_ends %llu per_k %.2f p99_submit_after_open_ms %.2f",(unsigned long long)late,deadline_per_k,q(.99));deadline_line=d;}}out.owner_violations=owner_violations;out.ends_close=ends_close;out.ends_close_counted=ends_close-ends_close0;out.failures=xr.spacewarp_failures;out.skip=xr.spacewarp_skip;out.stuck=xr.spacewarp_stuck;{const auto b=xr.spacewarp_brief_json();const auto i=b.find("\"slots\":");if(i!=std::string::npos) {int depth=0;std::size_t z=i+8;for(;z<b.size();++z) {if(b[z]=='{') ++depth;else if(b[z]=='}' && --depth==0) break;}out.slots=b.substr(i+8,z-i-7);}}
        for(std::size_t i=0;i<6;++i) out.block[i]=xr.spacewarp_block_hist[i]-block0[i];
        for(std::size_t i=0;i<5;++i) {out.src[i]=xr.spacewarp_slot_src[i]-src0[i];out.q_wait[i]=xr.spacewarp_q_wait_hist[i]-qw0[i];}
        out.q_queued=xr.spacewarp_q_queued-q0;out.q_cancel=xr.spacewarp_q_cancelled-qc0;out.q_press=xr.spacewarp_q_backpressure-qp0;out.q_pdt=xr.spacewarp_q_pdt_miss-qd0;out.q_same=xr.spacewarp_q_same_slot-qs0;
        out.passes_per_real=reals?static_cast<double>(xr.spacewarp_generated+xr.spacewarp_retargeted-pass0)/static_cast<double>(reals):0;
        {std::lock_guard<std::mutex> ol(ov_mutex);for(std::size_t a=0;a<7;++a) for(std::size_t b=a;b<7;++b) if(overlaps[a][b]) {
            out.overlap_text+=std::string(" ")+ov_names[a]+"x"+ov_names[b]+"="+std::to_string(overlaps[a][b]);if(a!=0 && b!=0) out.overlap_other+=overlaps[a][b];if(a!=0 && b!=0 && b<=2) out.overlap_frame+=overlaps[a][b];}}   /* begin/end against begin/end on another thread */
        out.gt=xr.gt_json_();out.real_warp=xr.real_warp_json_();
        {   /* delivery F: the presenter's own counters and the two block/age percentiles */
            const auto b=xr.spacewarp_brief_json();const auto i=b.find("\"presenter\":");out.presenter.clear();
            if(i!=std::string::npos) {int depth=0;std::size_t z=i+12;for(;z<b.size();++z) {if(b[z]=='{') ++depth;else if(b[z]=='}' && --depth==0) break;}
                if(z<b.size()) out.presenter=b.substr(i+12,z-i-11);}
            const auto fa=b.find("\"failures\":");const auto fb=b.find("\"gameplay_presents\":");out.failures_json.clear();
            if(fa!=std::string::npos && fb!=std::string::npos && fb>fa) out.failures_json=b.substr(fa,fb-fa);
        }
        if(lab_real_warp_check) rw_lab.canted=xr.uncanted_eyes;
        if(std::getenv("LAB_COUNTERS")) {const auto b=xr.spacewarp_brief_json();const auto i=b.find("\"pacing\"");std::printf("   pacer: %s | %.160s\n",i==std::string::npos?"?":b.substr(i,b.find('}',i)-i+1).c_str(),xr.pacer_status_json().c_str());}
        if(std::getenv("LAB_COUNTERS")) std::printf("   counters: late_slot %llu late_wait %llu steam aimed %llu gone %llu resets %llu inline_late %llu gen %llu sent %llu\n",
            (unsigned long long)xr.spacewarp_late_slot,(unsigned long long)xr.spacewarp_late_wait,(unsigned long long)xr.spacewarp_steam_aimed,(unsigned long long)xr.spacewarp_steam_gone,
            (unsigned long long)xr.spacewarp_steam_resets,(unsigned long long)xr.spacewarp_inline_late,(unsigned long long)xr.spacewarp_generated,(unsigned long long)xr.spacewarp_submitted);
        if(k.steamvr) {   // SV round 5: the cadence metrics, from the lab's own per-frame records
            std::vector<std::pair<XrTime,XrTime>> rd;rd=real_rd;   // hooks is held from the end of the run loop
            const XrDuration per=static_cast<XrDuration>(1e9/k.hz);std::size_t st[4]{},mis=0;for(std::size_t i=0;i<rd.size();++i) {if(std::llabs(rd[i].second-rd[i].first)>per/2) ++mis;
                if(i) {const auto d=(rd[i].second-rd[i-1].second+per/2)/per;if(d>=1) ++st[std::min<std::int64_t>(d,4)-1];}}
            const std::size_t tot=st[0]+st[1]+st[2]+st[3];const auto mode=*std::max_element(st,st+4);const double all=static_cast<double>(xr.sw_hold_n_+xr.sw_direct_n_);
            {std::map<long,int> off;for(const auto& q:rd) ++off[static_cast<long>(std::llround(static_cast<double>(q.second-q.first)/static_cast<double>(per)))];std::printf("   display-rendered (periods):");for(const auto& [d,n]:off) std::printf(" %+ld:%d",d,n);std::printf("%c",10);}
            std::printf("   cadence: steps 1:%zu 2:%zu 3:%zu 4+:%zu modal %.1f%% | mismatch %.1f%% of %zu | hold mean %.2f ms%c",st[0],st[1],st[2],st[3],tot?100.*static_cast<double>(mode)/static_cast<double>(tot):0.,rd.empty()?0.:100.*static_cast<double>(mis)/static_cast<double>(rd.size()),rd.size(),all>0?static_cast<double>(xr.sw_hold_ns_sum_)/1e6/all:0.,10);}
        if(k.resize && resize_t) {   // real-frame rate in 250 ms buckets: recovered when the rate is back within 15 % of the last 3 s's and stays there for 0.5 s
            const auto end=rt.back();std::size_t tail=0;for(const auto t:rt) if(t>end-3'000'000'000) ++tail;const double steady=static_cast<double>(tail)/3.*.25;   // frames per 250 ms
            double recover=-1;for(std::int64_t b=resize_t;b+750'000'000<=end;b+=50'000'000) {bool ok=true;for(int q=0;q<2&&ok;++q) {std::size_t n=0;for(const auto t:rt) if(t>=b+q*250'000'000 && t<b+(q+1)*250'000'000) ++n;ok=std::abs(static_cast<double>(n)-steady)<=steady*.15+.5;}if(ok) {recover=static_cast<double>(b-resize_t)/1e6;break;}}
            const auto bj=xr.spacewarp_brief_json();const auto i=bj.find("\"resize_pacing\"");std::printf("   resize: real-rate recovered %.0f ms after the change (steady %.1f per 250 ms) | %s%c",recover,steady,i==std::string::npos?"?":bj.substr(i,bj.find('}',i)-i+1).c_str(),10);}
        if(k.ramp) {const auto b=xr.spacewarp_brief_json()+xr.pacer_status_json();const auto at=[&](const char* key) {const auto i=b.find(key);return i==std::string::npos?std::string("?"):b.substr(i,b.find_first_of("}",i)-i);};std::printf("   ramp: %s | %s | %s | switches(variable) %llu,%llu\n",at("\"pacing\"").c_str(),at("\"locks\"").c_str(),at("\"real_hold\"").c_str(),(unsigned long long)xr.spacewarp_variable_switches[0],(unsigned long long)xr.spacewarp_variable_switches[1]);}
        if(std::getenv("LAB_COUNTERS")) {const auto j=xr.pacer_status_json();const auto i=j.find("\"pin\"");std::printf("   %s | work_p50 %.2f ms p90 %.2f%c",i==std::string::npos?"":j.substr(i,j.find('}',i)-i+1).c_str(),static_cast<double>(xr.pacer().work_percentile(50))/1e6,static_cast<double>(xr.pacer().work_percentile(90))/1e6,10);}
        if(std::getenv("LAB_COUNTERS")) std::printf("   per slot: extra frames %llu shown %llu%c",(unsigned long long)xr.spacewarp_extra_frames,(unsigned long long)xr.spacewarp_extra_shown,10);
        if(std::getenv("LAB_COUNTERS") && phn>0) std::printf("   present phases (ms mean): wait %.2f begin %.2f locate+input %.2f transfer %.2f submit %.2f whole %.2f%c",ph[0]/phn/1e6,ph[1]/phn/1e6,ph[2]/phn/1e6,ph[3]/phn/1e6,ph[4]/phn/1e6,ph[5]/phn/1e6,10);
        if(std::getenv("LAB_COUNTERS")) std::printf("   real hold: held %llu mean %.2f ms max %.2f ms direct %llu\n",(unsigned long long)xr.sw_hold_n_,xr.sw_hold_n_?double(xr.sw_hold_ns_sum_)/1e6/double(xr.sw_hold_n_):0.,double(xr.sw_hold_ns_max_)/1e6,(unsigned long long)xr.sw_direct_n_);
        if(std::getenv("LAB_COUNTERS")) std::printf("   one thread: why=%s real_calls %llu gen_ends %llu taken %llu repeats %llu stuck %llu gate: waits %llu us[mean,max] %llu,%llu timeouts %llu repeats_in %llu%c",xr.spacewarp_thread_why,(unsigned long long)xr.spacewarp_one_thread_calls,(unsigned long long)xr.spacewarp_one_thread_ends,(unsigned long long)xr.spacewarp_one_thread_taken,(unsigned long long)xr.spacewarp_one_thread_repeats,(unsigned long long)xr.spacewarp_stuck,(unsigned long long)xr.ready_waits,(unsigned long long)(xr.ready_wait_us_sum/std::max<std::uint64_t>(1,xr.ready_waits)),(unsigned long long)xr.ready_wait_us_max,(unsigned long long)xr.ready_timeouts,(unsigned long long)xr.repeats_in_gate,10);
        if(std::getenv("LAB_TRACE")) {for(std::size_t i=2000;i<std::min<std::size_t>(calls.size(),2040);++i) std::printf("   call %c %s %+.2f ms since-open(display) %.2f%c",calls[i].what,calls[i].main?"main  ":"thread",static_cast<double>(calls[i].at-calls[i-1].at)/1e6,calls[i].display?static_cast<double>(calls[i].at-open_off-calls[i].display)/static_cast<double>(period):0.,10);}
        if(std::getenv("LAB_TRACE")) {std::printf("   wait returns (periods after open):");for(std::size_t i=std::min<std::size_t>(wait_rets.size(),400);i<std::min<std::size_t>(wait_rets.size(),424);++i) std::printf(" %.2f",static_cast<double>(wait_rets[i])/static_cast<double>(period));std::printf("%c",10);}
        if(std::getenv("LAB_TRACE")) {   // the ends: display time step (periods), wall time step (ms), opened-relative wall time (periods), thread
            for(std::size_t i=ends0+(std::getenv("LAB_TRACE_ALL")?1:200);i<std::min(ends.size(),ends0+(std::getenv("LAB_TRACE_ALL")?100000:240));++i) std::printf("   end display %+.2f wall %+.2f ms since-open %.2f %s\n",
                static_cast<double>(ends[i].first-ends[i-1].first)/static_cast<double>(period),static_cast<double>(ends[i].second-ends[i-1].second)/1e6,
                static_cast<double>(ends[i].second-open_off-ends[i].first)/static_cast<double>(period),i<end_main.size() && end_main[i]?"main":i<end_real.size() && end_real[i]?"thread REAL":"thread");
        }
        // what the compositor displayed in each slot: the last frame that made that slot's deadline; a late frame goes to the next slot it can make
        std::map<XrTime,const Shown*> slots;std::size_t late=0,n=0;
        std::vector<double> real_since;std::vector<std::pair<XrTime,std::int64_t>> real_ends;
        for(std::size_t i=ends0;i<ends.size();++i) {
            auto [at,when]=ends[i];++n;if(i>ends0 && at<=ends[i-1].first) ++out.backwards;
            if(i<end_real.size() && end_real[i]) real_ends.push_back(ends[i]);
            if(i<end_real.size() && end_real[i] && open_off!=INT64_MAX) real_since.push_back(static_cast<double>(when-open_off-at)/static_cast<double>(period));
            XrTime slot=at;while(when>open_off+slot+static_cast<std::int64_t>(k.deadline*static_cast<double>(period))) slot+=period;
            if(slot!=at) ++late;
            const auto what=shown.find(at);slots[slot]=what==shown.end()?nullptr:&what->second;
        }
        out.late_end=n?static_cast<double>(late)/static_cast<double>(n):0;out.ends_n=n;
        {   /* v1734: the shown choice sequence and the real-to-real display step. The share of real steps equal to the
               modal step is the pattern regularity: an even real/generated mix can hide an irregular sequence otherwise. */
            std::vector<std::pair<XrTime,int>> seq;
            for(std::size_t i=ends0;i<ends.size();++i) {
                const auto at=ends[i].first;int kind=-1;
                if(i<end_real.size() && end_real[i]) kind=0;
                else {const auto it=choice_at.find(at);if(it!=choice_at.end()) kind=it->second.first;}
                seq.push_back({at,kind});
            }
            std::uint64_t ngen=0,nrepeat=0;XrTime prev=0;std::map<long,int> steps;
            const std::size_t from=seq.size()>static_cast<std::size_t>(std::llround(k.hz))?seq.size()-static_cast<std::size_t>(std::llround(k.hz)):0;
            for(std::size_t i=0;i<seq.size();++i) {
                const int kind=seq[i].second;
                if(i>=from) out.pattern+=kind==0?'R':kind==1?'g':kind==2?'.':'?';
                if(kind==0) {if(prev>0) {const long step=static_cast<long>((seq[i].first-prev+period/2)/period);++steps[step];++out.real_steps;}prev=seq[i].first;}
                else if(kind==1) ++ngen;else if(kind==2) ++nrepeat;
            }
            int tot=0,best=0;for(const auto& [stepv,c]:steps) {tot+=c;if(c>best) {best=c;out.modal_real_step=static_cast<int>(stepv);}}
            out.regularity=tot?100.*static_cast<double>(best)/static_cast<double>(tot):-1.;
            out.gen_coverage=(ngen+nrepeat)>0?100.*static_cast<double>(ngen)/static_cast<double>(ngen+nrepeat):-1.;
        }
        {   // the display step between real frames (periods): modal step, its share, and after a hitch the last wall time a step was not the modal one
            // a step whose span (from a k-step before the previous real End to this one) holds an injected runtime hitch is the runtime's: excused from modal and recovery
            const auto excused=[&](std::size_t i) {const std::int64_t a=real_ends[i-1].second-static_cast<std::int64_t>(xr.pacer().k)*period,b=real_ends[i].second;
                for(const auto& h:rt_hitches) if(h.first<b && h.second>a) return true;return false;};
            std::map<long,int> st;for(std::size_t i=1;i<real_ends.size();++i) if(!excused(i)) ++st[static_cast<long>((real_ends[i].first-real_ends[i-1].first+period/2)/period)];else ++out.excused;
            int tot=0,best=0;for(const auto& [d,c]:st) {tot+=c;if(c>best) {best=c;out.modal_step=static_cast<int>(d);}}out.modal_pct=tot?100.*best/tot:0;
            // recovered: the first real End after the hitch from which a whole second of steps is modal (excused runtime hitches aside); -1: never
            if(hitch_ns) {const auto bad=[&](std::size_t i) {return !excused(i) && (real_ends[i].first-real_ends[i-1].first+period/2)/period!=out.modal_step;};
                for(std::size_t i=1;i<real_ends.size() && out.recover_s<0;++i) {if(real_ends[i].second<hitch_ns) continue;bool ok=true;std::size_t j=i;
                    for(;j<real_ends.size() && real_ends[j].second<real_ends[i].second+1'000'000'000;++j) if(bad(j)) {ok=false;break;}
                    if(ok && j<real_ends.size()) out.recover_s=static_cast<double>(real_ends[i].second-hitch_ns)/1e9;}}
        }
        if(!real_since.empty()) {std::sort(real_since.begin(),real_since.end());out.real_end_p50=real_since[real_since.size()/2];out.real_end_p95=real_since[std::min(real_since.size()-1,real_since.size()*95/100)];}
        out.k_end=xr.pacer().k;out.k_changes=static_cast<int>(xr.pacer().pin_changes-pin_changes0);out.cost_p50=static_cast<double>(xr.pacer().pin_recent(50,true))/1e6;out.cost_p95=static_cast<double>(xr.pacer().pin_recent(95,true))/1e6;out.flaps=static_cast<int>(xr.pacer().pin_flaps);out.misses=xr.pacer().pin_misses;out.late_gen_pct=100.*static_cast<double>(out.late)/std::max<double>(1,static_cast<double>(out.generated));out.late_src=out.src[3];if(std::getenv("LAB_COST_PARTS")) std::printf("   cost_parts %s%c",xr.pin_cost_parts_json_().c_str(),10);
        {const auto j=xr.pacer_status_json();const auto i=j.find("\"pin\"");out.pin=i==std::string::npos?"":j.substr(i,j.find('}',i)-i+1);}
        if(slots.size()>30) {
            const XrTime first=slots.begin()->first,last=slots.rbegin()->first;const double all=static_cast<double>((last-first+period/2)/period+1);
            out.holes=1-static_cast<double>(slots.size())/all;out.shown_fps=static_cast<double>(slots.size())/(static_cast<double>(last-first)*1e-9);
            std::vector<std::pair<double,double>> yaw,x,y;std::vector<bool> gens;std::vector<int> kinds;std::vector<XrTime> ctimes,disps;double prev=0,turns=0;bool any=false;
            for(const auto& [at,q]:slots) {
                if(!q) continue;
                if(any && q->yaw-prev>180) turns-=360;else if(any && q->yaw-prev<-180) turns+=360;
                prev=q->yaw;any=true;const double t=static_cast<double>(at-first)*1e-9;yaw.push_back({t,q->yaw+turns});gens.push_back(q->gen);x.push_back({t,q->x});y.push_back({t,q->y});kinds.push_back(choice_at.count(at)?choice_at[at].first:-1);ctimes.push_back(choice_at.count(at)?choice_at[at].second:0);disps.push_back(at);
            }
            {out.shown_real=static_cast<std::uint64_t>(std::count(gens.begin(),gens.end(),false));out.shown_gen=static_cast<std::uint64_t>(std::count(gens.begin(),gens.end(),true));
             std::size_t adj=0,stall=0;int stall_shown=0;for(std::size_t i=1;i<x.size();++i) if(x[i].first-x[i-1].first<1.5*static_cast<double>(period)*1e-9) {if(kinds[i]==2) continue;   /* v1738: a repeat is the fixed pattern's held slot, not a frozen generated frame */
                 ++adj;if(x[i].second<=x[i-1].second+1e-6) {++stall;if(std::getenv("LAB_STALLS") && stall_shown<24) {++stall_shown;static const char* const kn[]{"real","gen","repeat","?"};const char* a=kinds[i]>=0?kn[std::min(kinds[i],3)]:"?";const char* b=kinds[i-1]>=0?kn[std::min(kinds[i-1],3)]:"?";std::printf("   stall %.3f s x %.4f <= %.4f class %s d %.4f c %.4f after %s d %.4f c %.4f%c",x[i].first,x[i].second,x[i-1].second,a,static_cast<double>(disps[i])*1e-9,static_cast<double>(ctimes[i])*1e-9,b,static_cast<double>(disps[i-1])*1e-9,static_cast<double>(ctimes[i-1])*1e-9,10);}}}
             out.adjacent=adj;out.stall_pct=adj?100.*static_cast<double>(stall)/static_cast<double>(adj):0;}   /* per-slot motion: the walk does not advance between adjacent shown real/generated slots */
            if(yaw.size()>30 && std::getenv("LAB_CLASS")) {   // the turn's distance to the line by class: real / generated (signed means show an offset between them)
                double sx=0,sy=0,sxx=0,sxy=0;for(const auto& [t,v]:yaw) {sx+=t;sy+=v;sxx+=t*t;sxy+=t*v;}const double nn=static_cast<double>(yaw.size()),b=(nn*sxy-sx*sy)/(nn*sxx-sx*sx),a=(sy-b*sx)/nn;
                double m[2]{},q2[2]{};int c[2]{};for(std::size_t i=0;i<yaw.size();++i) {const double e=yaw[i].second-a-b*yaw[i].first;const int g=gens[i]?1:0;m[g]+=e;q2[g]+=e*e;++c[g];}
                std::printf("   class: real n %d mean %+.3f rms %.3f | gen n %d mean %+.3f rms %.3f deg%c",c[0],c[0]?m[0]/c[0]:0,c[0]?std::sqrt(q2[0]/c[0]):0,c[1],c[1]?m[1]/c[1]:0,c[1]?std::sqrt(q2[1]/c[1]):0,10);
                for(std::size_t i=1;i<yaw.size();++i) {const double e=yaw[i].second-a-b*yaw[i].first;if(std::abs(e)>1.5) std::printf("%s%.2fs:%+.1f(step %+.2f) ",gens[i]?"g":"r",yaw[i].first,e,yaw[i].second-yaw[i-1].second);}std::printf("%c",10);
            }
            if(yaw.size()>30) {std::tie(out.yaw_rms,out.yaw_p99)=off_line(yaw);const auto a=off_line(x),b=off_line(y);out.pos_rms=std::hypot(a.first,b.first)*1000;out.pos_p99=std::max(a.second,b.second)*1000;}
        }
    }
    d2vr::GameXr::observe_shown=nullptr;d2vr::GameXr::observe_real=nullptr;d2vr::GameXr::observe_content=nullptr;d2vr::GameXr::observe_choice=nullptr;
    out.content_backwards=static_cast<std::size_t>(content_back.load());
    truth_on=false;
    if(std::getenv("LAB_TRUTH")) {const auto t=truth_report(steamvr_t0);
        std::printf("truth %-16s abs med %+.2f | age p50 %.1f p99 %.1f step p99 %.1f ms | frames %zu found %zu gross %zu | az err p99 %.2f jump p99 %.2f deg | el p99 %.2f | real %+.2f p99 %.2f (%zu) gen %+.2f p99 %.2f (%zu) repeat %+.2f p99 %.2f (%zu) deg | eyes >1deg %zu p99 %.2f | late Ends %llu%c",
            k.name,t.abs_med,t.age_p50,t.age_p99,t.age_step_p99,t.frames,t.found,t.gross,t.az_p99,t.az_jump_p99,t.el_p99,t.mean[1],t.p99[1],t.n[1],t.mean[2],t.p99[2],t.n[2],t.mean[3],t.p99[3],t.n[3],t.bino_gross,t.bino_p99,static_cast<unsigned long long>(steamvr_late_ends),10);{auto v=steamvr_end_phase;std::sort(v.begin(),v.end());if(!v.empty()) std::printf("   End after its slot opened (periods): p10 %.2f p50 %.2f p90 %.2f p99 %.2f; late %llu of %zu%c",v[v.size()/10],v[v.size()/2],v[v.size()*9/10],v[v.size()*99/100],static_cast<unsigned long long>(steamvr_late_ends),v.size(),10);}}
    return out;
}
void print(const Case& k,const Result& r) {
    if(d2vr::simxr::control.strict) std::printf("strict: call_order_errors %llu protocol_errors %llu\n",static_cast<unsigned long long>(d2vr::simxr::summary.call_order_errors),static_cast<unsigned long long>(d2vr::simxr::summary.protocol_errors));
    std::printf("%-22s %3.0f Hz work %4.1f: real %5.1f shown %5.1f holes %4.1f%% late %4.1f%% | turn off %.2f p99 %.2f deg | place off %5.1f p99 %5.1f mm | claims %3.0f%% gen/real %.2f | late gen %.1f%% finish p90 %.1f ms | back %zu err %llu fail %llu stuck %llu worst %.0f ms %s\n",
        k.name,k.hz,k.work,r.real_fps,r.shown_fps,100*r.holes,100*r.late_end,r.yaw_rms,r.yaw_p99,r.pos_rms,r.pos_p99,100.*static_cast<double>(r.claimed)/std::max(1.,r.real_fps*k.seconds),
        static_cast<double>(r.generated)/std::max(1.,r.real_fps*k.seconds),100.*static_cast<double>(r.late)/std::max<double>(1,static_cast<double>(r.generated)),static_cast<double>(r.finish_us)/1000,r.backwards,static_cast<unsigned long long>(r.errors),static_cast<unsigned long long>(r.failures),static_cast<unsigned long long>(r.stuck),r.worst_ms,r.skip.c_str());
    if(k.steamvr && std::getenv("LAB_COUNTERS")) {
        std::uint64_t all=0;for(const auto v:r.block) all+=v;std::uint64_t acc=0;std::size_t p50=0;for(;p50<6;++p50) {acc+=r.block[p50];if(acc*2>=all) break;}
        static const char* const buckets[]={"<0.5","<2","<4","<8","<12",">=12"};
        std::printf("   Present block hist %llu,%llu,%llu,%llu,%llu,%llu p50 %s ms | slot src [own %llu claimed %llu hold %llu late %llu queued %llu] | queue queued %llu same %llu cancelled %llu backpressure %llu pdt_miss %llu wait[%llu,%llu,%llu,%llu,%llu] | passes/real %.2f | overlaps:%s\n",
            (unsigned long long)r.block[0],(unsigned long long)r.block[1],(unsigned long long)r.block[2],(unsigned long long)r.block[3],(unsigned long long)r.block[4],(unsigned long long)r.block[5],all?buckets[std::min<std::size_t>(p50,5)]:"-",
            (unsigned long long)r.src[0],(unsigned long long)r.src[1],(unsigned long long)r.src[2],(unsigned long long)r.src[3],(unsigned long long)r.src[4],(unsigned long long)r.q_queued,(unsigned long long)r.q_same,(unsigned long long)r.q_cancel,(unsigned long long)r.q_press,(unsigned long long)r.q_pdt,
            (unsigned long long)r.q_wait[0],(unsigned long long)r.q_wait[1],(unsigned long long)r.q_wait[2],(unsigned long long)r.q_wait[3],(unsigned long long)r.q_wait[4],r.passes_per_real,r.overlap_text.empty()?" none":r.overlap_text.c_str());
    }
    if(k.latch) std::printf("   latch: variable off at %.1f s, back %.1f s after the work fell (-1: never)\n",r.latch_off,r.latch_back);
    if(std::getenv("LAB_PRESENTER")) std::printf("   presenter: %s%c",r.presenter.empty()?"?":r.presenter.c_str(),10);
    if(std::getenv("LAB_REAL_LATE_WARP")) std::printf("   real_warp: %s%c",r.real_warp.c_str(),10);
    std::fflush(stdout);
}
double pj(const std::string& j,const char* key) {const auto at=j.find(std::string("\"")+key+"\":");if(at==std::string::npos) return -1.;return std::atof(j.c_str()+at+std::strlen(key)+3);}
/* The governor's own rules (game_xr.hpp presenter_fill_interval_ns_), from the cell's CPU p90 and its GPU costs: the expected
   snap is the highest even cadence (R, R/2, R/3, R/4) both can hold. v1738: k=4 and the 5 % CPU margin. */
double g_cpu_snap(double hz,double p90_ms) {const double T=1000./hz;int k=1;while(k<4 && p90_ms*1.05>static_cast<double>(k)*T) ++k;return hz/static_cast<double>(k);}
double g_gpu_snap(double hz,double g,double p) {const double R=hz;const double raw=g>p?(.8*1000.-R*p)/(g-p):R;const double fill=std::clamp(raw,R/4.,R);
    double snapped=R;if(fill<.9*R) {const double third=R*(g+2.*p)/30.;
        if(raw>=R/2.) snapped=R/2.;else if(raw>=R/3.) {const double half=.5*R*(g+p)/10.;snapped=half<=85.?R/2.:third<=85.?R/3.:R/4.;}
        else if(raw>=R/4.) snapped=third<=85.?R/3.:R/4.;else snapped=R/4.;}return snapped;}
double g_snap(double hz,double cpu_p90,double g,double p) {return std::min(g_cpu_snap(hz,cpu_p90),g_gpu_snap(hz,g,p));}
/* the fixed fill pattern: R then fill g, then the repeating dots; the one-second sample may start mid-cycle. */
/* the fixed fill pattern: the share of real-to-real steps of exactly m refreshes whose slots are the wanted block. A late
   real (or a backup shown at the real slot) can add one odd step; the gate is 90 %, the same margin as regularity. */
double g_pattern_share(const std::string& pat,int m,const std::string& want) {
    if(m<2) return 1.;
    std::size_t total=0,ok=0;const std::size_t ms=static_cast<std::size_t>(m);
    for(std::size_t i=0;i+ms<pat.size();++i) if(pat[i]=='R' && pat[i+ms]=='R') {++total;if(pat.compare(i,ms,want)==0) ++ok;}
    return total?static_cast<double>(ok)/static_cast<double>(total):0.;
}
struct GM {double real{},snap{},real_pct{},gen_pct{},repeat_pct{},stall{},reg{},throttled{},backup_shown{};};
GM g_metrics(const Result& r) {GM m;m.real=r.real_fps;m.snap=pj(r.presenter,"snapped_rate");m.stall=r.stall_pct;m.reg=r.regularity;
    m.throttled=std::max(0.,pj(r.presenter,"throttled_ms")-pj(r.presenter0,"throttled_ms"));m.backup_shown=std::max(0.,pj(r.presenter,"backup_shown")-pj(r.presenter0,"backup_shown"));
    double sr=std::max(0.,pj(r.presenter,"shown_real")-pj(r.presenter0,"shown_real")),sg=std::max(0.,pj(r.presenter,"shown_generated")-pj(r.presenter0,"shown_generated")),
        sp=std::max(0.,pj(r.presenter,"shown_repeat")-pj(r.presenter0,"shown_repeat"));const double n=sr+sg+sp;
    if(n>0) {m.real_pct=100.*sr/n;m.gen_pct=100.*sg/n;m.repeat_pct=100.*sp/n;}return m;}
void g_line(const char* label,double hz,double expect,const GM& m,double repeat_max,const std::string& pattern=std::string(),double g=4.,double p=6.3,double cpu_p90=-1.) {
    const int mult=expect>0?std::clamp(static_cast<int>(std::llround(hz/expect)),1,4):1;
    const double T=1000./hz;int fill=mult>1?std::clamp(static_cast<int>(std::floor((.8*static_cast<double>(mult)*T-g)/p+1e-6)),0,mult-1):0;
    /* v1738: a CPU p90 that cannot hold the cadence interval (a spike cell) also cannot generate the first gap after the
       real: its slot opens while the real's own Present is still running. Fill the later gaps; the first is the pattern's
       held repeat. */
    if(mult>1 && cpu_p90>0 && cpu_p90*1.05>static_cast<double>(mult)*T) fill=std::max(0,std::min(fill,mult-2));
    const double rep_expect=mult>1?100.*static_cast<double>(mult-1-fill)/static_cast<double>(mult):0.;
    std::printf("G-MATRIX %-22s %3.0f Hz real %5.1f snap %5.1f exp %5.1f real%% %5.1f gen%% %5.1f rep%% %4.1f stall %4.1f reg %5.1f thr %6.2f backup %llu%c",
        label,hz,m.real,m.snap,expect,m.real_pct,m.gen_pct,m.repeat_pct,m.stall,m.reg,m.throttled,static_cast<unsigned long long>(m.backup_shown),10);
    const std::string n=std::string("G-MATRIX ")+label+": ";
    if(fill<mult-1) require(m.repeat_pct<=rep_expect+2.,n+"repeat is the fixed pattern's "+std::to_string(rep_expect)+" % ("+std::to_string(m.repeat_pct)+" %)");
    else require(m.repeat_pct<=repeat_max,n+"repeat <= "+std::to_string(repeat_max)+" % ("+std::to_string(m.repeat_pct)+" %)");
    require(m.stall<=2.,n+"stall <= 2 % outside the pattern's repeats ("+std::to_string(m.stall)+" %)");
    require(m.reg>=90.,n+"regularity >= 90 % ("+std::to_string(m.reg)+" %)");
    require(m.throttled<=1e-6,n+"throttled 0 ("+std::to_string(m.throttled)+" ms)");
    require(m.snap>0 && std::abs(m.real-m.snap)<=1.,n+"real fps within 1 of snapped ("+std::to_string(m.real)+" vs "+std::to_string(m.snap)+")");
    require(expect>0 && std::abs(m.snap-expect)<=.6,n+"snapped is the highest even cadence CPU and GPU hold ("+std::to_string(m.snap)+" vs "+std::to_string(expect)+")");
    if(fill<mult-1) {
        const bool early=T*3>=p*5;
        std::string want="R"+(early?std::string(static_cast<std::size_t>(fill),'g')+std::string(static_cast<std::size_t>(mult-1-fill),'.'):
            std::string(static_cast<std::size_t>(mult-1-fill),'.')+std::string(static_cast<std::size_t>(fill),'g'));
        const std::string want_full="R"+std::string(static_cast<std::size_t>(mult-1),'g');   /* a cycle where the budget did admit every gap */
        std::printf("G-PATTERN %-21s %s (one second; fixed %s)%c",label,pattern.c_str(),want.c_str(),10);
        const double share=std::min(1.,g_pattern_share(pattern,mult,want)+g_pattern_share(pattern,mult,want_full));   /* the two cycle kinds are disjoint */
        require(share>=.8,n+"one second is the fixed "+want+" pattern (or a fully filled cycle) for >= 80 % of real steps ("+std::to_string(100.*share)+" %: "+pattern+")");
    }
}
void safe(const Case& k,const Result& r) {
    const std::string n=k.name;
    require(r.errors==0,n+": no frame call out of order");
    if(std::getenv("LAB_GAME_THREAD_END") && k.steamvr) {std::printf("   %s: steamvr_game_thread_end %s overlap begin/end %llu%c",n.c_str(),r.gt.c_str(),static_cast<unsigned long long>(r.overlap_frame),10);
        require(r.overlap_frame==0,n+": no Begin/End overlapping another Begin/End");require(r.gt.find("\"tripped\":0")!=std::string::npos,n+": the latch did not trip: "+r.gt);}
    require(r.owner_violations<=1,n+": every frame call from one thread (SteamVR; one hand-over to the frame thread): "+std::to_string(r.owner_violations)+" changes");
    if(r.ends_close) std::printf("   %s: %llu frame ends closer than 3/4 period (SteamVR: two submits in one compositor frame)\n",n.c_str(),static_cast<unsigned long long>(r.ends_close));require(r.failures==0,n+": no spacewarp failure");require(r.stuck==0,n+": never stuck");require(r.backwards==0,n+": display times go forward");
    if(std::getenv("LAB_PRESENTER")) {   /* delivery F gate: the presenter owns every frame call and the game never waits for it */
        const auto num=[&](const char* key) {const auto at=r.presenter.find(std::string("\"")+key+"\":");
            return at==std::string::npos?-1.:std::atof(r.presenter.c_str()+at+std::strlen(key)+3);};
        require(r.presenter.find("\"on\":1")!=std::string::npos,n+": presenter on");
        require(num("packets_published")>0,n+": frames published as packets");
        require(num("shown_real")>0,n+": a real packet shown");
        require(r.shown_real>0 && r.shown_gen>0,n+": the shown map holds real and generated frames ("+std::to_string(r.shown_real)+" / "+std::to_string(r.shown_gen)+")");
        require(r.stall_pct<=2,n+": generated slots advance the walk (stall <= 2 %; "+std::to_string(r.stall_pct)+" %)");
        require(num("pair_check")==0,n+": pair_check 0");
        require(num("order_errors")==0,n+": presenter order errors 0");
        require(num("content_backwards")==0 && r.content_backwards==0,n+": content never goes backwards (presenter "+std::to_string(static_cast<unsigned long long>(num("content_backwards")))+", lab "+std::to_string(r.content_backwards)+")");
        double p50=-1,p90=-1;const auto at=r.presenter.find("\"game_present_block_ms\":[");
        if(at!=std::string::npos) std::sscanf(std::strchr(r.presenter.c_str()+at,'[')+1,"%lf,%lf",&p50,&p90);
        require(p90>=0 && p90<1.,n+": game Present block p90 < 1 ms ("+std::to_string(p90)+")");
        if(k.hz==90 && !k.free) require(r.real_fps>=43. && r.real_fps<=47.,n+": real fps about 45 ("+std::to_string(r.real_fps)+")");
        {   /* v1729: every dropped / repeated refresh has exactly one reason in its object (the counters sum back to the totals) */
            const auto object=[&](const char* key) -> std::string {
                const std::string pat=std::string("\"")+key+"\":{";
                const auto at=r.presenter.find(pat);
                if(at==std::string::npos) return {};
                int depth=0;std::size_t z=at+pat.size()-1;
                for(;z<r.presenter.size();++z) {if(r.presenter[z]=='{') ++depth;else if(r.presenter[z]=='}' && --depth==0) {++z;break;}}
                return r.presenter.substr(at,z-at);
            };
            const auto value=[](const std::string& o,const char* key) -> double {
                const std::string pat=std::string("\"")+key+"\":";
                const auto at=o.find(pat);if(at==std::string::npos) return -1.;
                return std::atof(o.c_str()+at+pat.size());
            };
            const auto sums=[&](const char* key,std::initializer_list<const char*> names,double total,bool& ok) -> double {
                const auto o=object(key);ok=!o.empty() && total>=0.;double sum=0.;
                for(const char* name:names) {const double v=value(o,name);if(v<0) ok=false;else sum+=v;}
                return sum;
            };
            bool dok=false,rok=false;
            const double dsum=sums("dropped_reasons",{"ring_ready","ring_late","real_ready","real_late","slot_ended","store_failed"},num("dropped"),dok);
            const double rsum=sums("repeat_reasons",{"nothing_shown","gen_store_busy","gen_not_finished","gen_wrong_slot","no_real_complete","no_real_yet","no_packet","no_gen"},num("shown_repeat"),rok);
            require(dok && std::llround(dsum)==std::llround(num("dropped")),n+": dropped = sum of dropped reasons ("+std::to_string(dsum)+" vs "+std::to_string(num("dropped"))+")");
            require(rok && std::llround(rsum)==std::llround(num("shown_repeat")),n+": repeat = sum of repeat reasons ("+std::to_string(rsum)+" vs "+std::to_string(num("shown_repeat"))+")");
        }
    }
    if(lab_real_warp_check) {
        std::printf("   real-warp check: %llu frames (%llu canted), pose err max %.2e (%llu over 1e-4), delta max %.3f deg (%llu over 0.05), image max %llu (%llu bad, %llu pixels)%c",
            static_cast<unsigned long long>(rw_lab.frames),static_cast<unsigned long long>(rw_lab.canted),rw_lab.max_pose,static_cast<unsigned long long>(rw_lab.bad_pose),
            rw_lab.max_delta,static_cast<unsigned long long>(rw_lab.bad_delta),
            static_cast<unsigned long long>(rw_lab.max_pixel),static_cast<unsigned long long>(rw_lab.bad_pixel),
            static_cast<unsigned long long>(rw_lab.pixels),10);
        require(rw_lab.frames>0,n+": the late warp ran on a real frame with the own device on");
        require(rw_lab.canted>0,n+": the check ran with the canted render path (uncanted frames)");
        require(rw_lab.bad_pose==0,n+": a still head submits the unwarped layer pose (within 1e-4)");
        require(rw_lab.bad_delta==0,n+": a still head has delta ~ identity");
        require(rw_lab.bad_pixel==0,n+": the warped image equals its source (within 3/255)");
    }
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
    if(mode=="cadk") {   // 2026-12-07 (D2 v1668): the GPU-inclusive cost of one game at a pinned k=2 and k=3 must read the same (within 1 ms), with our own GPU tail anchored to the slots
        // (LAB_OURS_ANCHOR, default 3.3 ms) and the game's own GPU tail (LAB_GPU_TAIL, default 0.1 ms). One-thread SteamVR path. LAB_NO_OURS_FENCE=1: v1668's cost (reported, not asserted).
        const double work=only_work>0?only_work:13,hz=only_hz>0?only_hz:90;std::array<double,2> c{};
        if(!std::getenv("LAB_OURS_ANCHOR")) _putenv_s("LAB_OURS_ANCHOR","3.3");if(!std::getenv("LAB_GPU_TAIL")) _putenv_s("LAB_GPU_TAIL",".1");_putenv_s("LAB_ONE_THREAD","1");
        for(const int pk:{2,3}) {_putenv_s("LAB_PIN_K",pk==2?"2":"3");Case cs;cs.name="cadk";cs.steamvr=true;cs.hz=hz;cs.work=work-.4;cs.gen=0;cs.jitter=.5;cs.walk=2;cs.deadline=1.;cs.seconds=8;cs.warm_s=6;
            const auto r=run(cs);c[pk-2]=r.cost_p50;std::printf("cadk %.0f Hz game %.1f ms, our tail anchored %.1f ms after (k-1) T: pinned k=%d -> k %d, cost p50/p95 %.2f/%.2f ms, real fps %.1f%c",hz,work,std::atof(std::getenv("LAB_OURS_ANCHOR")),pk,r.k_end,r.cost_p50,r.cost_p95,r.real_fps,10);}
        _putenv_s("LAB_PIN_K","");
        std::printf("cadk: k=2 vs k=3 cost p50 differ by %.2f ms%c",std::abs(c[0]-c[1]),10);
        if(!std::getenv("LAB_NO_OURS_FENCE")) require(c[0]>0 && std::abs(c[0]-c[1])<=1.,"cadk: the same game reads the same cost at k=2 and k=3 (within 1 ms)");
        gpu_tail_ms=0;std::puts(failures?"FAILED":"PASS");return failures?1:0;
    }
    if(mode=="cad" || mode=="cadtable" || mode=="cadrows") {   // 2026-12-07 (PLAN-pacing-crossreview item 6): the pinned cadence k at any refresh rate, asserted. Path by env: LAB_ONE_THREAD=1 SteamVR's
        // one-thread path, none: the inline path, LAB_VD=1 Virtual Desktop's waiting thread; LAB_STEAM_COST=1 SteamVR's End cost (incl. its injected 10-60 ms hitches); LAB_PIN_K=k a fixed k.
        // `cad <hz> <ms>`: one cell (ms: the game's whole frame, generation passes included); `cadtable`: 60-144 Hz x 25-60 fps; `cadrows`: hitch recovery, 90 Hz / 22 ms, GPU-bound
        const bool vd=std::getenv("LAB_VD")!=nullptr,cost=std::getenv("LAB_STEAM_COST")!=nullptr;
        const char* path=vd?"VD":std::getenv("LAB_ONE_THREAD")?"one-thread":"inline";
        std::printf("path       Hz   fps  cost p50/p95 ms | k  real fps | late gen %% | real End since-open p95 (T) | modal step %% | k changes | recover s | yaw rms deg%c",10);
        const auto cell=[&](double hz,double ms,double hitch_at,double gpu_tail,const char* what,double step_ms=0) {
            gpu_tail_ms=gpu_tail;
            Case c;c.name=what;c.steamvr=!vd;c.hz=hz;c.work=std::max(1.,ms-.4-(gpu_tail>0?0:0));c.gen=0;c.jitter=.5;c.walk=2;c.deadline=1.;c.seconds=hitch_at>=0?8:10;c.warm_s=8;c.hitch_at=hitch_at;if(step_ms>0) {c.step_ms=step_ms-.4;c.step_from=2;c.step_to=8;c.seconds=18;}
            const auto r=run(c);
            const double T=1000./hz;const int kmax=std::max(2,static_cast<int>(50./T));const auto want=[&](double m) {int k=2;while(k<kmax && k*T*1.02<m) ++k;return k;};
            std::printf("%-10s %4.0f %5.1f  %5.1f/%5.1f      | %d %6.1f   | %5.1f      | %5.2f                       | %d: %5.1f    | %d         | %5.2f     | %.2f  stall %4.1f%% holes %4.1f%%  %s%c",path,hz,1000./ms,r.cost_p50,r.cost_p95,r.k_end,r.real_fps,r.late_gen_pct,r.real_end_p95,r.modal_step,r.modal_pct,r.k_changes,r.recover_s,r.yaw_rms,r.stall_pct,100*r.holes,what,10);
            if(std::getenv("LAB_REAL_LATE_WARP")) std::printf("   real_warp: %s%c",r.real_warp.c_str(),10);
            if(std::getenv("LAB_PRESENTER")) std::printf("   presenter: %s%c",r.presenter.empty()?"?":r.presenter.c_str(),10);
            if(r.failures) std::printf("   failures: %s skip %s%c",r.failures_json.c_str(),r.skip.c_str(),10);
            safe(c,r);const std::string n=std::string(path)+" "+std::to_string(static_cast<int>(hz))+" Hz "+std::to_string(ms)+" ms "+what+": ";
            if(std::getenv("LAB_GAME_THREAD_END") && !vd) require(r.gt.find("\"ends\":0,")==std::string::npos,n+"the game thread ended real frames");
            require(r.late_src==0,n+"no slot source late");
            if(vd && !std::getenv("LAB_VD_K3")) {if(ms<=2*T) require(r.late_gen_pct<=5,n+"late generated frames <= 5 % (VD, a game that fits k=2)");return r;}   // VD without its k >= 3 rule: k stays 2
            if(vd) {   // VD with the k >= 3 rule (LAB_VD_K3): no late generated frame, the k of the cost (k 1<->2 is VD's own: a game that fits 2T is checked for lateness only)
                require(r.late_gen_pct<=5,n+"VD: late generated frames <= 5 %");
                if(r.cost_p50>0 && r.k_end>=3) {const bool room=r.cost_p95<=r.k_end*T*.95;require(r.k_end==want(r.cost_p50) || (r.k_end==want(r.cost_p50)+1 && r.cost_p95>want(r.cost_p50)*T+.4*T),n+"VD: settled k is the smallest fitting one");
                    if(room) require(r.modal_pct>=95.,n+"VD: modal step share >= 95 %");if(step_ms<=0) require(r.k_changes==0,n+"VD: k steady over the counted run");
                    require(r.holes<=static_cast<double>(r.k_end-2)/r.k_end+.05,n+"VD: no slot empty beyond the k-2 in-between slots VD reprojects itself");}
                else if(ms>2.2*T && hitch_at<0 && step_ms<=0) require(false,n+"VD: a game over 2.2 T gets k >= 3");
                return r;}
            require(r.late_gen_pct<=5,n+"late generated frames <= 5 %");
            // headroom: a game whose frame sits on a budget (k*T within 5 %, e.g. 45 fps at 90 Hz, kept k=2 by the hard requirements) ends late in its slot by construction
            const bool room=r.cost_p95<=r.k_end*T*.95;
            if(room && std::getenv("LAB_ONE_THREAD")) require(r.real_end_p95>=0 && r.real_end_p95<.7,n+"real End since-open p95 < 0.7 T");   // Virtual Desktop: the pinned k is SteamVR's (k>=3 there is plan item 4/5, off): reported only
            if(step_ms>0) {require(r.k_end==want(r.cost_p50) && r.k_changes>=2 && r.k_changes<=3,n+"k goes up for the heavy stretch and back, no flap ("+std::to_string(r.k_changes)+" changes)");return r;}
            const int pin=std::getenv("LAB_PIN_K")?std::atoi(std::getenv("LAB_PIN_K")):0;
            const int w=pin?pin:want(r.cost_p50);
            require(r.k_end==w || (!pin && r.k_end==w+1 && r.cost_p95>w*T+.4*T),n+"settled k is the smallest fitting one ("+std::to_string(r.k_end)+" vs "+std::to_string(w)+")");
            require(r.modal_step==r.k_end,n+"the real frames step k periods");
            if(room) require(r.modal_pct>=95.,n+"modal step share >= 95 % (steps spanning an injected runtime hitch excused)");
            require(r.k_changes==0,n+"k steady over the counted run");
            if(r.k_end==3 && !cost) require(r.yaw_rms<1.,n+"a smooth turn at k=3 (yaw rms < 1 deg)");
            if(std::getenv("LAB_PER_SLOT") && std::getenv("LAB_ONE_THREAD") && r.k_end>=3 && !cost) {   // plan item 4: every in-between slot its own frame
                require(r.yaw_rms<.3,n+"per slot: a smooth turn at k>=3 (yaw rms < 0.3 deg)");require(r.stall_pct<=2,n+"per slot: the walk advances in every adjacent slot (<= 2 % stalls)");}
            if(hitch_at>=0) require(r.recover_s>=0 && r.recover_s<=2,n+"cadence back within 2 s of a 40 ms hitch");
            return r;};
        if(mode=="cad") cell(only_hz>0?only_hz:90,only_work>0?only_work:22,std::getenv("LAB_HITCH")?3.:-1.,std::getenv("LAB_GPU_TAIL")?std::atof(std::getenv("LAB_GPU_TAIL")):0,"cell");
        if(mode=="cadtable") for(double hz:{60.,72.,90.,120.,144.}) for(double fps:{25.,30.,40.,45.,60.}) cell(hz,1000./fps,-1,0,"grid");
        if(mode=="cadrows") {
            cell(120,16,3,0,"40 ms hitch at 3 s");cell(90,22,3,0,"40 ms hitch at 3 s");
            if(!vd) {const auto r=cell(90,22,-1,0,"90 Hz / 22 ms");require(r.k_end==2 && r.real_fps>=43,std::string(path)+" 90 Hz / 22 ms: k=2 at 45 real fps");}
            cell(120,8,-1,20,"GPU-bound: CPU 8 ms, GPU 20 ms after the Present");
            cell(120,15,-1,0,"k transition: 15 ms, 33 ms from 2 s to 8 s, 15 ms",33);
            cell(120,24,-1,0,"k=3 turn (yaw rms)");cell(120,33,-1,0,"k=4 turn (yaw rms)");
        }
        gpu_tail_ms=0;std::puts(failures?"FAILED":"PASS");return failures?1:0;
    }
    if(mode=="autoheavy") {   /* v1720: Auto (no LAB_PIN_K), 90 Hz, ~10 ms game with a 5 s stretch (2-7 s): `autoheavy <ms of the stretch>` - 19.5: stays at k=2 (misses <= 20 %); 33: goes up and is back at k=2 within 6 s of the stretch's end */
        _putenv_s("LAB_ONE_THREAD","1");_putenv_s("LAB_STRICT","1");gpu_tail_ms=0;d2vr::GameXr::lab_fill_ns=11'700'000;   /* the headset v1719 session: game GPU tail 3.1 + generation 8.5 ms */
        const double heavy=only_work>0?only_work:19.5;
        Case c;c.name="auto heavy";c.steamvr=true;c.hz=90;c.work=10-.4;c.gen=0;c.jitter=.5;c.walk=2;c.deadline=1.;c.warm_s=8;c.step_ms=heavy-.4;c.step_from=2;c.step_to=7;c.seconds=13;
        const auto r=run(c);print(c,r);
        std::printf("autoheavy %.1f ms: k_end %d, k changes %d, real fps %.1f, misses %llu, late gen %.1f %%%c",heavy,r.k_end,r.k_changes,r.real_fps,static_cast<unsigned long long>(r.misses),r.late_gen_pct,10);
        if(heavy<25) require(r.k_end==2 && r.k_changes==0,"auto heavy 19.5: stays at k=2");else require(r.k_end==2 && r.k_changes==0,"auto heavy 33 ms for 5 s: stays at k=2 (up only after 10 s of >= 50 % misses)");
        std::puts(failures?"FAILED":"PASS");return failures?1:0;
    }
    if(mode=="autohz") {   /* v1720: Auto from the start at any refresh rate: `autohz <hz> <game ms>`; the cadence starts at 2, goes up only on the miss rule (the k timeline is LAB_KPATH) */
        _putenv_s("LAB_ONE_THREAD","1");_putenv_s("LAB_STRICT","1");_putenv_s("LAB_KPATH","1");gpu_tail_ms=0;d2vr::GameXr::lab_fill_ns=11'700'000;
        const double hz=only_hz>0?only_hz:120,ms=only_work>0?only_work:14;
        Case c;c.name="auto hz";c.steamvr=true;c.hz=hz;c.work=ms-.4;c.gen=0;c.jitter=.5;c.walk=2;c.deadline=1.;c.warm_s=8;c.seconds=20;if(argc>4) {c.step_ms=std::atof(argv[4])-.4;c.step_from=5;c.step_to=8;}   /* a 3 s stretch at <ms>, 5-8 s into the run */
        const auto r=run(c);print(c,r);
        std::printf("autohz %.0f Hz game %.1f ms: k_end %d, k changes %d, real fps %.1f, miss share %.1f %% (%llu misses), pin_why %d, stall %.1f %%\n",hz,ms,r.k_end,r.k_changes,r.real_fps,100.*static_cast<double>(r.misses)/std::max(1.,r.real_fps*20),static_cast<unsigned long long>(r.misses),0,r.stall_pct);
        if(ms>=13 && ms<=14.5) require(r.k_end==2 && r.k_changes==0,"auto: a 14 ms game at 120 Hz holds k=2");
        if(std::getenv("LAB_PRESENTER")) require(r.stall_pct<=2,"auto hz: generated slots advance the walk (stall <= 2 %; "+std::to_string(r.stall_pct)+" %)");
        if(ms<=8.5 && argc<=4) require(r.k_end==1 && r.real_fps>=hz*.95,"auto: an 8 ms game at 90 Hz settles at k=1");
        if(ms>=29 && hz<=90) require(r.k_end==3 && r.k_changes==1,"auto: a sustained 30 ms game at 90 Hz reaches k=3");
        std::puts(failures?"FAILED":"PASS");return failures?1:0;
    }
    if(mode=="slots") {   // 2026-12-08 reserved slots (docs/research/SLOT-PACING-DESIGN.md stage 3): SteamVR's one thread with the mode on (Spacewarp Auto). `slots <hz> <ms>`: one cell
        _putenv_s("LAB_ONE_THREAD","1");_putenv_s("LAB_SLOTS","1");
        const auto num=[](const std::string& j,const char* key) {const auto at=j.find(std::string("\"")+key+"\":");if(at==std::string::npos) return -1.;return std::atof(j.c_str()+at+std::strlen(key)+3);};
        const auto cell=[&](double hz,double ms,double gpu_tail,const char* what) {
            gpu_tail_ms=gpu_tail;Case c;c.name=what;c.steamvr=true;c.always=false;c.hz=hz;c.work=std::max(1.,ms-.4);c.gen=0;c.jitter=.5;c.walk=2;c.deadline=1.;c.seconds=10;c.warm_s=4.0;   /* the mode enters about 4.3 s in; its first 8 real frames, drawn for the old pacer, wait for the display-time line (a one-time entry blip, not steady state) */
            const auto r=run(c);print(c,r);std::printf("   slots %s%c",r.slots.c_str(),10);std::printf("%s%c",steamvr_metric_line.c_str(),10);{const double rl=num(r.slots,"real"),ot=num(r.slots,"on_time");std::printf("   chain switches %llu, late real %.2f %%, late_ends %llu%c",static_cast<unsigned long long>(chain_switches-chain_switches0),rl>0?100*(1-ot/rl):0.,static_cast<unsigned long long>(steamvr_late_ends-steamvr_late0),10);}if(!deadline_line.empty()) std::printf("   %s%c",deadline_line.c_str(),10);require(!(std::getenv("LAB_END_GPU") && deadline_per_k>1.0),"deadline per_k > 1.0 with LAB_END_GPU");safe(c,r);
            const std::string n=std::string("slots ")+std::to_string(static_cast<int>(hz))+" Hz "+std::to_string(ms)+" ms "+what+": ";
            const double T=1000./hz,slots=num(r.slots,"slots"),real=num(r.slots,"real"),on_time=num(r.slots,"on_time");
            const double gen_per_real=real>0?num(r.slots,"shown")/real:0;   // generated frames shown per real one ("generated":{.."shown"}; the first "shown" key in slots{})
            const double want=std::min(hz,1000./(std::max(ms,gpu_tail)+1.5*gen_per_real));   // as the SteamVR rows: 1.5 ms of the game thread per generated pass
            require(num(r.slots,"mode")!=-1 && r.slots.find("\"mode\":true")!=std::string::npos,n+"the mode is on");
            require(r.slots.find("\"off\":\"\"")!=std::string::npos,n+"no safety net taken");
            if(!std::getenv("LAB_SLOT_NO_REPLACE")) {require(r.yaw_rms<.6,n+"a smooth turn (as the SteamVR rows)");require(r.pos_rms<25,n+"the player does not shake (as the SteamVR rows)");}
            require(r.ends_close_counted==0,n+"no two Ends within 3/4 period (counted run)");
            require(slots>0 && real/slots*hz>=.95*want,n+"shown real fps >= 0.95 x min(Hz, 1000/work) ("+std::to_string(slots>0?real/slots*hz:0)+" vs "+std::to_string(want)+")");
            require(real>0 && on_time/real>=.97,n+"shown in the reserved slot >= 97 % ("+std::to_string(real>0?100*on_time/real:0)+" %)");
            require(num(r.slots,"end_after_open_us_max")<T*1000*.9,n+"every End within 0.9 T of its slot's opening");
            (void)T;return r;};
        if(only_hz>0) cell(only_hz,only_work>0?only_work:16,std::getenv("LAB_GPU_TAIL")?std::atof(std::getenv("LAB_GPU_TAIL")):0,"cell");
        else {
            for(double hz:{72.,90.,120.}) for(double ms:{8.,12.,16.,22.,30.}) cell(hz,ms,0,"cpu");
            cell(90,8,14,"CPU 8 + GPU 14");cell(90,8,20,"CPU 8 + GPU 20");
        }
        gpu_tail_ms=0;std::puts(failures?"FAILED":"PASS");return failures?1:0;
    }
    if(mode=="unpaced") {   /* v1769: unpaced G must cap the publish interval at one refresh, not add a whole refresh after
        publishing (the v1744 sleep-after-publish made a light frame 8-9 ms take ~20 ms). Light work must stay near the refresh. */
        _putenv_s("LAB_ONE_THREAD","1");_putenv_s("LAB_STRICT","1");_putenv_s("LAB_GPU_TAIL","4");_putenv_s("LAB_GEN_MS","6.3");
        _putenv_s("LAB_PRESENTER","2");_putenv_s("LAB_FREE_UNPACED","1");
        const double hz=only_hz>0?only_hz:90,lo=only_work>0?only_work:8,hi=argc>4?std::atof(argv[4]):9;
        Case c;c.name="unpaced G";c.steamvr=true;c.hz=hz;c.free=true;c.ms_lo=lo;c.ms_hi=hi;c.gen=0;c.jitter=0;c.walk=2;c.deadline=1.;c.seconds=8;c.warm_s=2.0;
        const auto r=run(c);print(c,r);
        const auto num=[&](const char* key) {const auto at=r.presenter.find(std::string("\"")+key+"\":");if(at==std::string::npos) return -1.;return std::atof(r.presenter.c_str()+at+std::strlen(key)+3);};
        const std::string n="unpaced G";
        std::printf("unpaced %.0f Hz work %.0f-%.0f ms: real %.1f fps, ring overwrites %.0f, pair_check %.0f, repeat %.1f%%%c",hz,lo,hi,r.real_fps,num("ring_overwrites"),num("pair_check"),r.presenter.find("\"shown_repeat\":")!=std::string::npos?100.*num("shown_repeat")/std::max(1.,num("shown_real")+num("shown_generated")+num("shown_repeat")):0.,10);
        require(r.errors==0,n+": no frame call out of order");
        require(r.failures==0 && r.stuck==0 && r.backwards==0,n+": no spacewarp failure, stuck or backward display");
        require(r.owner_violations<=1,n+": every frame call from one thread");
        require(num("pair_check")==0,n+": pair_check 0");
        require(num("order_errors")==0,n+": presenter order errors 0");
        require(num("content_backwards")==0 && r.content_backwards==0,n+": content never goes backwards");
        require(num("ring_overwrites")==0,n+": ring_overwrites 0");
        require(r.real_fps>=0.90*hz,n+": a light unpaced frame keeps at least 90 % of the refresh rate ("+std::to_string(r.real_fps)+")");
        _putenv_s("LAB_PRESENTER","");_putenv_s("LAB_GPU_TAIL","");_putenv_s("LAB_GEN_MS","");_putenv_s("LAB_ONE_THREAD","");_putenv_s("LAB_STRICT","");_putenv_s("LAB_FREE_UNPACED","");
        std::puts(failures?"FAILED":"PASS");return failures?1:0;
    }
    if(mode=="free") {   /* v1732 delivery G: the game free-runs at a uniform random frame time in [ms_min, ms_max]; the headset level's
        GPU costs (game 4 ms, pass 6.3 ms) on one serial queue. E, F and G are printed; only G is gated. `free <hz> <ms_min> <ms_max>` */
        _putenv_s("LAB_ONE_THREAD","1");_putenv_s("LAB_STRICT","1");_putenv_s("LAB_GPU_TAIL","4");_putenv_s("LAB_GEN_MS","6.3");
        const double hz=only_hz>0?only_hz:90,lo=only_work>0?only_work:18,hi=argc>4?std::atof(argv[4]):24;
        const auto num=[](const std::string& j,const char* key) {const auto at=j.find(std::string("\"")+key+"\":");if(at==std::string::npos) return -1.;return std::atof(j.c_str()+at+std::strlen(key)+3);};
        struct Row {double real_fps{},real_pct{},gen_pct{},repeat_pct{};std::uint64_t stale{},budget_skip{};};
        std::array<Row,3> rows{};
        const char* const labels[3]{"E","F","G"};
        for(int i=0;i<3;++i) {
            if(const char* only=std::getenv("LAB_FREE_ROW")) if(i!=std::atoi(only)) continue;   /* debugging one delivery of the cell */
            _putenv_s("LAB_PRESENTER",i==2?"2":i==1?"1":"");
            _putenv_s("LAB_GAME_THREAD_END",i==0?"1":"");
            if(i==2) _putenv_s("LAB_SLOT_TRACE","build");   /* G's presenter-trace.csv, for the stall rows */
            Case c;c.name=i==2?"free G":i==1?"free F":"free E";c.steamvr=true;c.hz=hz;c.free=true;c.ms_lo=lo;c.ms_hi=hi;c.gen=0;c.jitter=0;c.walk=2;c.deadline=1.;c.seconds=10;c.warm_s=4.0;
            const auto r=run(c);print(c,r);
            auto& row=rows[static_cast<std::size_t>(i)];row.real_fps=r.real_fps;
            if(i>0) {
                const auto delta=[&](const char* key) {return std::max(0.,num(r.presenter,key)-num(r.presenter0,key));};
                const double shown_n=std::max(1.,delta("shown_real")+delta("shown_generated")+delta("shown_repeat"));
                row.real_pct=100.*delta("shown_real")/shown_n;row.gen_pct=100.*delta("shown_generated")/shown_n;row.repeat_pct=100.*delta("shown_repeat")/shown_n;
                row.stale=static_cast<std::uint64_t>(delta("stale_real"));row.budget_skip=static_cast<std::uint64_t>(delta("gen_budget_skip"));
            } else {
                const double n=static_cast<double>(std::max<std::uint64_t>(1,r.ends_n));
                row.real_pct=100.*static_cast<double>(r.shown_real)/n;row.gen_pct=100.*static_cast<double>(r.shown_gen)/n;
                row.repeat_pct=std::max(0.,100.-row.real_pct-row.gen_pct);
            }
            if(i==2) {
                safe(c,r);
                const GM gm=g_metrics(r);row.real_pct=gm.real_pct;row.gen_pct=gm.gen_pct;row.repeat_pct=gm.repeat_pct;
                const std::string n="free "+std::to_string(static_cast<int>(hz))+" Hz "+std::to_string(static_cast<int>(lo))+"-"+std::to_string(static_cast<int>(hi))+" ms: ";
                const double expect=g_snap(hz,lo+.9*(hi-lo),4.,6.3);
                g_line(("free "+std::to_string(static_cast<int>(hz))+" "+std::to_string(static_cast<int>(lo))+"-"+std::to_string(static_cast<int>(hi))).c_str(),hz,expect,gm,1.,r.pattern,4.,6.3,lo+.9*(hi-lo));
                require(r.errors==0,n+"G order errors 0");
                require(num(r.presenter,"pair_check")==0,n+"G pair_check 0");
                require(num(r.presenter,"content_backwards")==0 && r.content_backwards==0,n+"G content never goes backwards");
                require(num(r.presenter,"pinned_k")==0,n+"G trace pinned_k 0");
            }
        }
        const auto& e=rows[0];const auto& f=rows[1];const auto& g=rows[2];
        std::printf("free %3.0f Hz game %.0f-%.0f ms | E real %5.1f fps real %5.1f%% gen %5.1f%% repeat %5.1f%% | F real %5.1f fps real %5.1f%% gen %5.1f%% repeat %5.1f%% | G real %5.1f fps real %5.1f%% gen %5.1f%% repeat %5.1f%% stale %llu budget_skip %llu%c",
            hz,lo,hi,e.real_fps,e.real_pct,e.gen_pct,e.repeat_pct,f.real_fps,f.real_pct,f.gen_pct,f.repeat_pct,g.real_fps,g.real_pct,g.gen_pct,g.repeat_pct,
            static_cast<unsigned long long>(g.stale),static_cast<unsigned long long>(g.budget_skip),10);
        std::printf("   free G game work: n %llu mean %.2f min %.2f max %.2f ms; loop over %.2f/%.2f; pre-present gap mean %.2f max %.2f; present mean %.2f ms%c",static_cast<unsigned long long>(dbg_w_n),
            dbg_w_n?dbg_w_sum/static_cast<double>(dbg_w_n):0.,dbg_w_min,dbg_w_max,dbg_w_n?dbg_over_sum/static_cast<double>(dbg_w_n):0.,dbg_over_max,
            static_cast<double>(dbg_w_n)>1?dbg_gap_sum/static_cast<double>(dbg_w_n-1):0.,dbg_gap_max,dbg_w_n?dbg_pres_sum/static_cast<double>(dbg_w_n):0.,10);
        _putenv_s("LAB_PRESENTER","");_putenv_s("LAB_GAME_THREAD_END","");_putenv_s("LAB_GPU_TAIL","");_putenv_s("LAB_GEN_MS","");_putenv_s("LAB_ONE_THREAD","");_putenv_s("LAB_STRICT","");_putenv_s("LAB_SLOT_TRACE","");
        std::puts(failures?"FAILED":"PASS");return failures?1:0;
    }
    if(mode=="free_hitch") {   /* G on a load screen: one 300 ms game frame (no packet can be published), then normal frames.
        G must come back to its cadence within 0.5 s of the hitch and never show older content. `free_hitch <hz> <ms_min> <ms_max>` */
        _putenv_s("LAB_ONE_THREAD","1");_putenv_s("LAB_STRICT","1");_putenv_s("LAB_GPU_TAIL","4");_putenv_s("LAB_GEN_MS","6.3");_putenv_s("LAB_PRESENTER","2");_putenv_s("LAB_SLOT_TRACE","build");
        const double hz=only_hz>0?only_hz:90,lo=only_work>0?only_work:12,hi=argc>4?std::atof(argv[4]):16;
        Case c;c.name="free_hitch G";c.steamvr=true;c.hz=hz;c.free=true;c.ms_lo=lo;c.ms_hi=hi;c.gen=0;c.jitter=0;c.walk=2;c.deadline=1.;c.seconds=20;c.warm_s=4.0;
        c.hitch_at=3;c.hitch_ms=300;
        const auto r=run(c);print(c,r);safe(c,r);
        const GM gm=g_metrics(r);const double expect=g_snap(hz,lo+.9*(hi-lo),4.,6.3);
        std::printf("   free_hitch G recover %.2f s after the hitch started (limit 0.50); content_backwards %llu%c",r.recover_s,
            static_cast<unsigned long long>(r.content_backwards),10);
        g_line(("hitch "+std::to_string(static_cast<int>(hz))).c_str(),hz,expect,gm,3.,r.pattern,4.,6.3,lo+.9*(hi-lo));
        require(r.recover_s>=0 && r.recover_s<=.5,"free_hitch: cadence back within 0.5 s of the hitch ("+std::to_string(r.recover_s)+" s)");
        require(r.content_backwards==0 && pj(r.presenter,"content_backwards")==0,"free_hitch: no backwards content");
        _putenv_s("LAB_PRESENTER","");_putenv_s("LAB_GPU_TAIL","");_putenv_s("LAB_GEN_MS","");_putenv_s("LAB_ONE_THREAD","");_putenv_s("LAB_STRICT","");_putenv_s("LAB_SLOT_TRACE","");
        std::puts(failures?"FAILED":"PASS");return failures?1:0;
    }
    if(mode=="free_spike") {   /* v1736 backup generation, headset level 2: the game's CPU per frame is ms_lo most of the time
        with a 1-in-7 overrun at ms_hi (so p50 = ms_lo, p90 = ms_hi), game GPU 3 ms, pass 5.2 ms. E, F and G are printed; F and
        G must fill the missed real refresh with the backup instead of repeating. `free_spike <hz> <p50> <p90>` */
        _putenv_s("LAB_ONE_THREAD","1");_putenv_s("LAB_STRICT","1");_putenv_s("LAB_PIN_K","2");   /* the headset level 2 case runs the pinned half rate: the isolated spikes must not auto-pin the comparison delivery to a third */
        d2vr::GameXr::lab_pr_deadline_frac=0.8;   /* the paced sim opens a slot at its display; the headset's slot is open a period earlier, so its real frame has 0.2 T, not 0.8 T, of slack */
        const double hz=only_hz>0?only_hz:90,p50=only_work>0?only_work:18,p90=argc>4?std::atof(argv[4]):25.5;
        _putenv_s("LAB_GPU_TAIL","3");_putenv_s("LAB_GEN_MS","5.2");
        const auto num=[](const std::string& j,const char* key) {const auto at=j.find(std::string("\"")+key+"\":");if(at==std::string::npos) return -1.;return std::atof(j.c_str()+at+std::strlen(key)+3);};
        struct Row {double real_fps{},real_pct{},gen_pct{},repeat_pct{},snapped{},regularity{};int modal_step{};std::string pattern;std::uint64_t backup_shown{},backup_unused{},backup_posted{},backup_skip{};};
        std::array<Row,3> rows{};
        for(int i=0;i<3;++i) {
            if(const char* only=std::getenv("LAB_SPIKE_ROW")) if(i!=std::atoi(only)) continue;   /* debugging one delivery of the cell */
            _putenv_s("LAB_PRESENTER",i==2?"2":i==1?"1":"");
            _putenv_s("LAB_GAME_THREAD_END",i==0?"1":"");
            if(i==2) _putenv_s("LAB_SLOT_TRACE","build");   /* G's presenter-trace.csv: the backup's choice/reason row */
            Case c;c.name=i==2?"free_spike G":i==1?"free_spike F":"free_spike E";c.steamvr=true;c.hz=hz;c.free=true;c.free_spike=true;c.ms_lo=p50;c.ms_hi=p90;c.gen=0;c.jitter=0;c.walk=2;c.deadline=1.;c.seconds=10;c.warm_s=4.0;
            const auto r=run(c);print(c,r);
            std::printf("   free_spike %s loop: work mean %.2f max %.2f ms; pre-present gap mean %.2f max %.2f; present mean %.2f max %.2f ms%c",i==2?"G":i==1?"F":"E",
                dbg_w_n?dbg_w_sum/static_cast<double>(dbg_w_n):0.,dbg_w_max,static_cast<double>(dbg_w_n)>1?dbg_gap_sum/static_cast<double>(dbg_w_n-1):0.,dbg_gap_max,
                dbg_w_n?dbg_pres_sum/static_cast<double>(dbg_w_n):0.,dbg_over_max,10);
            auto& row=rows[static_cast<std::size_t>(i)];row.real_fps=r.real_fps;
            if(i>0) {
                const auto delta=[&](const char* key) {return std::max(0.,num(r.presenter,key)-num(r.presenter0,key));};
                const double shown_n=std::max(1.,delta("shown_real")+delta("shown_generated")+delta("shown_repeat"));
                row.real_pct=100.*delta("shown_real")/shown_n;row.gen_pct=100.*delta("shown_generated")/shown_n;row.repeat_pct=100.*delta("shown_repeat")/shown_n;
                row.snapped=num(r.presenter,"snapped_rate");
                /* the backup counters are session status: the gate asks that a backup was shown at all, not that one fell in the
                   10 s window (the presenter's counters start with the session, before the counted run) */
                row.backup_shown=static_cast<std::uint64_t>(num(r.presenter,"backup_shown"));row.backup_unused=static_cast<std::uint64_t>(num(r.presenter,"backup_unused"));
                row.backup_posted=static_cast<std::uint64_t>(num(r.presenter,"backup_posted"));row.backup_skip=static_cast<std::uint64_t>(num(r.presenter,"backup_budget_skip"));
                row.pattern=r.pattern;row.modal_step=r.modal_real_step;row.regularity=r.regularity;
                safe(c,r);
                const std::string n=std::string("free_spike ")+(i==2?"G":"F")+" "+std::to_string(static_cast<int>(hz))+" Hz "+std::to_string(p50)+"/"+std::to_string(p90)+" ms: ";
                /* F is the pinned half-rate comparison; it can only be held when its median fits half an interval. A cell whose
                   CPU exceeds that (120 Hz 28-38 ms) is G's, and the backup is only expected when the p90 can overrun half an
                   interval (v1738 change 4: a p90 with 15 % margin skips the backup). */
                const double halfT=1000./(hz*.5);const bool f_fits=p50*1.05<=halfT,f_needs_backup=p90*1.15>halfT;
                if(i==1 && f_fits) require(row.repeat_pct<=1.,n+"repeat <= 1 % ("+std::to_string(row.repeat_pct)+" %)");   /* G's pattern gate is g_line */
                if(i==1 && f_fits && f_needs_backup) require(row.backup_shown>0,n+"backup_shown > 0 ("+std::to_string(row.backup_shown)+")");
                require(num(r.presenter,"content_backwards")==0 && r.content_backwards==0,n+"content never goes backwards");
                require(r.stall_pct<=2.,n+"stall <= 2 % ("+std::to_string(r.stall_pct)+" %)");
                require(num(r.presenter,"pair_check")==0,n+"pair_check 0");
                require(num(r.presenter,"order_errors")==0,n+"order errors 0");
                if(i==2) {
                    GM gm=g_metrics(r);gm.backup_shown=static_cast<double>(row.backup_shown);   /* the presenter's backup counters are session status */
                    const double expect=g_snap(hz,p90,3.,5.2);
                    g_line(("spike "+std::to_string(static_cast<int>(hz))+" "+std::to_string(static_cast<int>(p50))+"-"+std::to_string(static_cast<int>(p90))).c_str(),hz,expect,gm,1.,row.pattern,3.,5.2,p90);
                }
                else if(f_fits) require(std::abs(row.real_fps-hz*.5)<=1.,n+"real fps within 1 of the pinned half rate ("+std::to_string(row.real_fps)+" vs "+std::to_string(hz*.5)+")");
            } else {
                const double n=static_cast<double>(std::max<std::uint64_t>(1,r.ends_n));
                row.real_pct=100.*static_cast<double>(r.shown_real)/n;row.gen_pct=100.*static_cast<double>(r.shown_gen)/n;
                row.repeat_pct=std::max(0.,100.-row.real_pct-row.gen_pct);
            }
        }
        const auto& e=rows[0];const auto& f=rows[1];const auto& g=rows[2];
        std::printf("free_spike %3.0f Hz game CPU p50 %.1f p90 %.1f ms, GPU 3.0 ms, pass 5.2 ms | E real %5.1f fps real %5.1f%% gen %5.1f%% repeat %5.1f%% | F real %5.1f fps real %5.1f%% gen %5.1f%% repeat %5.1f%% backup %llu shown/%llu unused (posted %llu, budget skip %llu) | G real %5.1f fps real %5.1f%% gen %5.1f%% repeat %5.1f%% backup %llu shown/%llu unused (posted %llu, budget skip %llu) snapped %5.1f%c",
            hz,p50,p90,e.real_fps,e.real_pct,e.gen_pct,e.repeat_pct,f.real_fps,f.real_pct,f.gen_pct,f.repeat_pct,
            static_cast<unsigned long long>(f.backup_shown),static_cast<unsigned long long>(f.backup_unused),static_cast<unsigned long long>(f.backup_posted),static_cast<unsigned long long>(f.backup_skip),
            g.real_fps,g.real_pct,g.gen_pct,g.repeat_pct,static_cast<unsigned long long>(g.backup_shown),static_cast<unsigned long long>(g.backup_unused),
            static_cast<unsigned long long>(g.backup_posted),static_cast<unsigned long long>(g.backup_skip),g.snapped,10);
        std::printf("   free_spike G pattern (one second): %s | modal real step %d, regularity %.1f %%%c",g.pattern.c_str(),g.modal_step,g.regularity,10);
        d2vr::GameXr::lab_pr_deadline_frac=0.8;
        _putenv_s("LAB_PRESENTER","");_putenv_s("LAB_GAME_THREAD_END","");_putenv_s("LAB_GPU_TAIL","");_putenv_s("LAB_GEN_MS","");_putenv_s("LAB_ONE_THREAD","");_putenv_s("LAB_STRICT","");_putenv_s("LAB_SLOT_TRACE","");_putenv_s("LAB_PIN_K","");
        std::puts(failures?"FAILED":"PASS");return failures?1:0;
    }
    if(mode=="free_cpu") {   /* v1735 level 2 (headset: game CPU 18 ms, game GPU 3.2 ms, r_fill says 90, an uneven 50 fps): the
        game's own CPU is uniform ms_a +/- 2 ms for 10 s, then ms_b +/- 1 ms for 10 s; GPU 3 ms, pass 6.3 ms.
        `free_cpu <hz> <ms_a> <ms_b>`; 19 8: 45 in phase A and back to R; 8 19: down to 45 at once. */
        _putenv_s("LAB_ONE_THREAD","1");_putenv_s("LAB_STRICT","1");_putenv_s("LAB_GAME_THREAD_END","");
        const double hz=only_hz>0?only_hz:90,a=only_work>0?only_work:19,b=argc>4?std::atof(argv[4]):8;
        _putenv_s("LAB_GPU_TAIL","3");_putenv_s("LAB_GEN_MS","6.3");_putenv_s("LAB_PRESENTER","2");
        d2vr::GameXr::lab_pr_legacy_g=false;
        Case c;c.name="free_cpu";c.steamvr=true;c.hz=hz;c.free=true;c.free_cpu=true;c.ms_lo=a;c.ms2_lo=b;c.gen=0;c.jitter=0;c.walk=2;c.deadline=1.;c.seconds=20;c.warm_s=5.5;
        const auto r=run(c);print(c,r);
        std::printf("free_cpu %3.0f Hz CPU %.0f+/-2 -> %.0f+/-1 ms, GPU 3.0 ms, pass 6.3 ms | phase A snapped %5.1f fps repeat %4.1f %% regularity %5.1f %% | up %5.2f s down %5.2f s | tail real %5.1f fps%c",
            hz,a,b,r.p1_snapped,r.p1_repeat,r.p1_regularity,r.phase_up_s,r.phase_down_s,r.tail_real_fps,10);
        std::printf("   free_cpu pattern %s | modal real step %d | gen coverage %.1f %% | stall %.1f %% | phase B repeat %.1f %% | real fps %.1f%c",r.pattern.c_str(),r.modal_real_step,r.gen_coverage,r.stall_pct,r.p2_repeat,r.real_fps,10);
        const double thr=std::max(0.,pj(r.presenter,"throttled_ms")-pj(r.presenter0,"throttled_ms"));
        const double backup=std::max(0.,pj(r.presenter,"backup_shown")-pj(r.presenter0,"backup_shown"));
        std::printf("   free_cpu throttled %.2f ms, backup shown %llu%c",thr,static_cast<unsigned long long>(backup),10);
        safe(c,r);
        const std::string n="free_cpu "+std::to_string(static_cast<int>(a))+"->"+std::to_string(static_cast<int>(b))+": ";
        require(thr<=1e-6,n+"throttled 0 ("+std::to_string(thr)+" ms)");
        require(r.stall_pct<=2.,n+"stall <= 2 % ("+std::to_string(r.stall_pct)+" %)");
        if(a>b) {   /* 19 -> 8: G must choose the even half cadence, then come back once the CPU holds R with the 10 % margin */
            require(std::abs(r.p1_snapped-hz*.5)<=1.,n+"phase A snaps to "+std::to_string(static_cast<int>(hz*.5))+" ("+std::to_string(r.p1_snapped)+")");
            require(r.p1_repeat>=0 && r.p1_repeat<=1.,n+"phase A repeat <= 1 % ("+std::to_string(r.p1_repeat)+" %)");
            require(r.p1_regularity>=90.,n+"phase A regularity >= 90 % ("+std::to_string(r.p1_regularity)+" %)");
            require(r.phase_up_s>=0 && r.phase_up_s<=3.,n+"back to "+std::to_string(static_cast<int>(hz))+" within 3 s of phase B ("+std::to_string(r.phase_up_s)+" s)");
            require(r.tail_real_fps>=hz-2.,n+"90 real fps in the last 5 s ("+std::to_string(r.tail_real_fps)+" fps)");
        } else {   /* 8 -> 19: down to R/2 within 1 s */
            require(r.p1_snapped>=hz-1.,n+"phase A holds "+std::to_string(static_cast<int>(hz))+" ("+std::to_string(r.p1_snapped)+")");
            require(r.phase_down_s>=0 && r.phase_down_s<=1.,n+"down to "+std::to_string(static_cast<int>(hz*.5))+" within 1 s of phase B ("+std::to_string(r.phase_down_s)+" s)");
        }
        _putenv_s("LAB_PRESENTER","");_putenv_s("LAB_GPU_TAIL","");_putenv_s("LAB_GEN_MS","");_putenv_s("LAB_ONE_THREAD","");_putenv_s("LAB_STRICT","");
        std::puts(failures?"FAILED":"PASS");return failures?1:0;
    }
    if(mode=="free_gpu") {   /* v1733 delivery G under the headset's GPU contention: the game free-runs at a uniform 12-16 ms of CPU
        with 9 ms of GPU a frame, our passes cost 6.3 ms, and the simulated compositor needs 1.5 ms of every 90 Hz refresh. When
        the game plus our work leaves less, the runtime stretches the app's Wait by a period. The v1732 G (p90 forecast, a pass per
        gap slot with no budget reading, no GPU fence wait) saturates the GPU and is throttled; the fixed G stays in the 80 % budget.
        `free_gpu <hz> <ms_min> <ms_max> <game_gpu_ms>` */
        _putenv_s("LAB_ONE_THREAD","1");_putenv_s("LAB_STRICT","1");_putenv_s("LAB_GAME_THREAD_END","");
        const double hz=only_hz>0?only_hz:90,lo=only_work>0?only_work:12,hi=argc>4?std::atof(argv[4]):16;
        const double game_gpu=argc>5?std::atof(argv[5]):9,pass_gpu=6.3;
        char tail[32];std::snprintf(tail,sizeof tail,"%.3f",game_gpu);_putenv_s("LAB_GPU_TAIL",tail);_putenv_s("LAB_GEN_MS","6.3");
        lab_gpu_model=true;lab_comp_gpu_ms=1.5;
        const auto num=[](const std::string& j,const char* key) {const auto at=j.find(std::string("\"")+key+"\":");if(at==std::string::npos) return -1.;return std::atof(j.c_str()+at+std::strlen(key)+3);};
        const auto first=[](const std::string& j,const char* key) {const auto at=j.find(std::string("\"")+key+"\":[");if(at==std::string::npos) return -1.;return std::atof(j.c_str()+at+std::strlen(key)+4);};
        struct Row {double refresh{},real_fps{},real_pct{},gen_pct{},repeat_pct{},throttled_ms{},busy{},sleep_p50{},wait_p50{},skip{},run_s{},r_fill{},snapped{},gen_cov{},regularity{};int modal_step{};std::uint64_t refreshes{};std::string pattern;};
        std::array<Row,2> rows{};GM gm_new;
        const char* const labels[2]{"v1732 G","new G"};
        for(int i=0;i<2;++i) {
            if(const char* only=std::getenv("LAB_GPU_ROW")) if(i!=std::atoi(only)) continue;   /* debugging one G of the cell */
            d2vr::GameXr::lab_pr_legacy_g=i==0;
            _putenv_s("LAB_PRESENTER","2");
            Case c;c.name=labels[i];c.steamvr=true;c.hz=hz;c.free=true;c.free_gpu=true;c.ms_lo=lo;c.ms_hi=hi;c.gen=0;c.jitter=0;c.walk=2;c.deadline=1.;c.seconds=10;c.warm_s=4.0;
            const auto r=run(c);print(c,r);
            auto& row=rows[static_cast<std::size_t>(i)];
            row.refreshes=r.ends_n;row.run_s=r.run_s;row.refresh=r.run_s>0?static_cast<double>(r.ends_n)/r.run_s:0.;row.real_fps=r.real_fps;
            const auto delta=[&](const char* key) {return std::max(0.,num(r.presenter,key)-num(r.presenter0,key));};
            const double shown_n=std::max(1.,delta("shown_real")+delta("shown_generated")+delta("shown_repeat"));
            row.real_pct=100.*delta("shown_real")/shown_n;row.gen_pct=100.*delta("shown_generated")/shown_n;row.repeat_pct=100.*delta("shown_repeat")/shown_n;
            row.throttled_ms=delta("throttled_ms");row.busy=num(r.presenter,"gpu_busy_pct");
            row.sleep_p50=first(r.presenter,"headroom_sleep_ms");row.wait_p50=first(r.presenter,"game_gpu_wait_ms");row.skip=delta("gen_budget_skip");
            row.r_fill=num(r.presenter,"r_fill");row.snapped=num(r.presenter,"snapped_rate");
            row.gen_cov=r.gen_coverage;row.regularity=r.regularity;row.modal_step=r.modal_real_step;row.pattern=r.pattern;
            if(i==1) {safe(c,r);gm_new=g_metrics(r);}
        }
        const auto& old=rows[0];const auto& g=rows[1];
        const auto pct_of_run=[](const Row& r) {return r.run_s>0?100.*r.throttled_ms/(r.run_s*1e3):0.;};
        std::printf("free_gpu %3.0f Hz game CPU %.0f-%.0f ms GPU %.1f ms, pass %.1f ms, compositor %.1f ms/refresh | v1732 G refresh %5.1f/s real %5.1f fps real %5.1f%% gen %5.1f%% repeat %5.1f%% throttled %6.1f ms (%4.1f%%) busy %5.1f%% | new G refresh %5.1f/s real %5.1f fps real %5.1f%% gen %5.1f%% repeat %5.1f%% throttled %5.1f ms (%4.1f%%) busy %5.1f%% r_fill %5.2f snapped %5.1f gen_cov %5.1f%% sleep p50 %.2f wait p50 %.2f budget_skip %llu%c",
            hz,lo,hi,game_gpu,pass_gpu,lab_comp_gpu_ms,old.refresh,old.real_fps,old.real_pct,old.gen_pct,old.repeat_pct,old.throttled_ms,
            pct_of_run(old),old.busy,
            g.refresh,g.real_fps,g.real_pct,g.gen_pct,g.repeat_pct,g.throttled_ms,
            pct_of_run(g),g.busy,g.r_fill,g.snapped,g.gen_cov,g.sleep_p50,g.wait_p50,
            static_cast<unsigned long long>(g.skip),10);
        std::printf("   free_gpu pattern (one second): %s | modal real step %d, regularity %.1f %%%c",g.pattern.c_str(),g.modal_step,g.regularity,10);
        const std::string n="free_gpu: ";
        const double own=1000./((lo+hi)/2.);
        const double fill=game_gpu>pass_gpu?(.8*1000.-hz*pass_gpu)/(game_gpu-pass_gpu):hz;
        std::printf("   free_gpu budget: 80 %% fill %.1f fps, game's own CPU %.1f fps, snapped %.1f fps; stretches %llu%c",fill,own,g.snapped,
            static_cast<unsigned long long>(lab_gpu_stretches),10);
        /* the game is slower than r_fill on its own: nothing to pace, no cadence to check (the generation forecast still
           fills its gaps, but the fill governor's coverage/cadence rules do not apply) */
        const bool paced=own>g.snapped+2.;
        require(g.refresh>=hz*.95,n+"presenter refreshes/s >= "+std::to_string(hz*.95)+" ("+std::to_string(g.refresh)+")");   /* v1738: a skipped Wait at one tight 120 Hz slot is the runtime's; 95 % still catches a collapsed presenter */
        const double expect=g_snap(hz,lo+.9*(hi-lo),game_gpu,pass_gpu);
        g_line(("gpu "+std::to_string(static_cast<int>(hz))+" g"+std::to_string(static_cast<int>(game_gpu))).c_str(),hz,expect,gm_new,1.,g.pattern,game_gpu,pass_gpu,lo+.9*(hi-lo));
        if(g.snapped>0) std::printf("   free_gpu G snaps to %.1f fps (r_fill %.2f); %s%c",g.snapped,g.r_fill,paced?"paced":"the game's own CPU rate is lower, unchanged",10);
        d2vr::GameXr::lab_pr_legacy_g=false;lab_gpu_model=false;
        _putenv_s("LAB_PRESENTER","");_putenv_s("LAB_GPU_TAIL","");_putenv_s("LAB_GEN_MS","");_putenv_s("LAB_ONE_THREAD","");_putenv_s("LAB_STRICT","");
        std::puts(failures?"FAILED":"PASS");return failures?1:0;
    }
    if(mode=="presenter_gpu") {   /* v1728: delivery E and F under the headset's GPU cost: game 12 ms, one generated pass 6.3 ms.
        F's presenter decides just after Begin and used to give up at T/4, so it repeated and dropped the passes E waited for. */
        _putenv_s("LAB_ONE_THREAD","1");_putenv_s("LAB_STRICT","1");_putenv_s("LAB_GPU_TAIL","12");_putenv_s("LAB_GEN_MS","6.3");
        const double hz=only_hz>0?only_hz:90,work=only_work>0?only_work:9.5;
        const auto num=[](const std::string& j,const char* key) {const auto at=j.find(std::string("\"")+key+"\":");if(at==std::string::npos) return -1.;return std::atof(j.c_str()+at+std::strlen(key)+3);};
        struct Row {double real_fps{},real_pct{},gen_pct{},repeat_pct{},drop_pct{},stall{};};
        std::array<Row,2> rows{};
        for(const bool f:{false,true}) {
            _putenv_s("LAB_PRESENTER",f?"1":"");_putenv_s("LAB_GAME_THREAD_END",f?"":"1");
            Case c;c.name=f?"presenter F":"delivery E";c.steamvr=true;c.hz=hz;c.work=work-.4;c.gen=0;c.jitter=.5;c.walk=2;c.deadline=1.;c.seconds=10;c.warm_s=4.0;
            const auto r=run(c);print(c,r);safe(c,r);
            auto& row=rows[f?1:0];row.real_fps=r.real_fps;row.stall=r.stall_pct;
            const double n=static_cast<double>(std::max<std::uint64_t>(1,r.ends_n));
            if(f) {
                const auto delta=[&](const char* key) {return std::max(0.,num(r.presenter,key)-num(r.presenter0,key));};
                const double shown_n=std::max(1.,delta("shown_real")+delta("shown_generated")+delta("shown_repeat"));
                row.real_pct=100.*delta("shown_real")/shown_n;row.gen_pct=100.*delta("shown_generated")/shown_n;row.repeat_pct=100.*delta("shown_repeat")/shown_n;
                const double p0=num(r.presenter0,"posted"),p1=num(r.presenter,"posted"),d0=num(r.presenter0,"late_dropped"),d1=num(r.presenter,"late_dropped");
                row.drop_pct=p1>p0?100.*std::max(0.,d1-d0)/(p1-p0):0.;
            } else {
                row.real_pct=100.*static_cast<double>(r.shown_real)/n;row.gen_pct=100.*static_cast<double>(r.shown_gen)/n;
                row.repeat_pct=std::max(0.,100.-row.real_pct-row.gen_pct);
                row.drop_pct=100.*static_cast<double>(r.late+r.q_gen_drop)/std::max<double>(1.,static_cast<double>(r.generated));
            }
        }
        const auto& e=rows[0];const auto& f=rows[1];
        std::printf("presenter_gpu %3.0f Hz game GPU 12 ms, pass 6.3 ms | F real %5.1f fps real %5.1f%% gen %5.1f%% repeat %5.1f%% dropped gen %5.1f%% stall %4.1f%% | E real %5.1f fps real %5.1f%% gen %5.1f%% repeat %5.1f%% dropped gen %5.1f%% stall %4.1f%%%c",
            hz,f.real_fps,f.real_pct,f.gen_pct,f.repeat_pct,f.drop_pct,f.stall,e.real_fps,e.real_pct,e.gen_pct,e.repeat_pct,e.drop_pct,e.stall,10);
        const std::string n="presenter_gpu: ";
        require(f.real_fps>=e.real_fps-1.,n+"F real fps >= E - 1 ("+std::to_string(f.real_fps)+" vs "+std::to_string(e.real_fps)+")");
        require(f.repeat_pct<=e.repeat_pct+2.,n+"F repeat share <= E + 2 % ("+std::to_string(f.repeat_pct)+" vs "+std::to_string(e.repeat_pct)+")");
        require(f.drop_pct<=e.drop_pct+2.,n+"F dropped generated share <= E + 2 % ("+std::to_string(f.drop_pct)+" vs "+std::to_string(e.drop_pct)+")");
        require(f.stall<=2.,n+"F stall <= 2 % ("+std::to_string(f.stall)+" %)");
        _putenv_s("LAB_PRESENTER","");_putenv_s("LAB_GAME_THREAD_END","");_putenv_s("LAB_GPU_TAIL","");_putenv_s("LAB_GEN_MS","");
        std::puts(failures?"FAILED":"PASS");return failures?1:0;
    }
    if(mode=="pin") {   // SV round 5: auto rate (v1656, LAB_AUTO_RATE=1) against the pinned half rate, the cadence metrics printed per cell
        Case c;c.name=std::getenv("LAB_AUTO_RATE")?"SteamVR auto":"SteamVR pinned";c.steamvr=true;c.variable=true;c.always=false;c.hz=only_hz>0?only_hz:90;c.work=only_work>0?only_work:14;c.walk=2;c.deadline=1.;c.seconds=12;
        const auto r=run(c);print(c,r);return 0;
    }
    if(mode=="resize") {   // SV round 4: pacing after a render size / FSR mode change
        Case c;c.name="SteamVR resize";c.steamvr=true;c.variable=true;c.always=false;c.resize=true;c.hz=only_hz>0?only_hz:90;c.work=only_work>0?only_work:14;c.walk=2;c.deadline=1.;c.seconds=30;
        const auto r=run(c);print(c,r);return 0;
    }
    if(mode=="ramp") {   // SV round 3: work ramps 12 -> 24 -> 12 ms; count the mode switches
        Case c;c.name="SteamVR ramp";c.steamvr=true;c.variable=true;c.always=false;c.ramp=true;c.hz=only_hz>0?only_hz:90;c.work=12;c.walk=2;c.deadline=1.;c.seconds=48;
        const auto r=run(c);print(c,r);return 0;
    }
    if(mode=="latch") {   // 2026-12-05 (Fable 5.2 latch): after 3 s of heavy work, variable must come back once the work is light (needs LAB_ONE_THREAD=1)
        Case c;c.name="SteamVR latch";c.steamvr=true;c.variable=true;c.always=false;c.latch=true;c.hz=90;c.work=12;c.walk=2;c.deadline=1.;c.seconds=12;
        const auto r=run(c);print(c,r);safe(c,r);
        require(r.latch_off>=0,"latch: variable goes off under heavy work");require(r.latch_back>=0 && r.latch_back<3.2,"latch: variable is back as soon as its 5 s hold is over (about 2.5 s after the work fell; spec: within about 6 s)");
        std::puts(failures?"FAILED":"PASS");return failures?1:0;
    }
    if(mode!="stress" && mode!="sstress") {
        struct Row {double hz,work,jitter=1,block=0;};
        const std::vector<Row> rows=only_hz>0 && only_work>0?std::vector<Row>{Row{only_hz,only_work}}:std::vector<Row>{Row{72,11},Row{72,17},Row{90,11},Row{90,14},Row{90,17,4},Row{90,19,5},Row{90,12,3,.15},Row{72,16,3,.15},Row{120,8},Row{120,14},Row{90,21,5},Row{90,25,3},Row{72,25,4},Row{120,20,2}};
        if(mode!="vd") for(const Row row:rows) {
            if(!wanted(row.hz,row.work)) continue;
            Case h;h.name="SteamVR half";h.jitter=row.jitter;h.end_block=row.block;h.steamvr=true;h.hz=row.hz;h.work=row.work;h.walk=2;h.deadline=1.;const auto a=run(h);print(h,a);safe(h,a);
            Case v=h;v.name="SteamVR variable";v.variable=true;const auto b=run(v);print(v,b);safe(v,b);
            const std::string n="SteamVR "+std::to_string(static_cast<int>(row.hz))+" Hz, "+std::to_string(static_cast<int>(row.work))+" ms: ";
            if(mode!="table" && row.jitter<1.5 && row.block==0) {
                require(a.holes<.05,n+"half rate leaves few slots empty");require(b.holes<.05,n+"variable leaves few slots empty");
                require(b.real_fps>a.real_fps*.95,n+"no fewer real frames than half rate");require(b.yaw_rms<.6,n+"a smooth turn");require(b.pos_rms<25,n+"the player does not shake");
            }
            // 2026-12-05 (step 2): the queued real frame lifts the half-rate pin where T + grace < W < 2T: real fps >= 0.95 x min(Hz, 1000/W), the Present does not block
            if(mode!="table" && std::getenv("LAB_ONE_THREAD") && !(std::getenv("LAB_QUEUED") && std::atoi(std::getenv("LAB_QUEUED"))==0) && row.jitter<1.5 && row.block==0) {
                require(b.overlap_other==0,n+"owner check: only the thread's xrWaitFrame overlaps a render-thread call ("+b.overlap_text+")");
                const double T=1000./row.hz;
                if(row.work>T*1.2 && row.work<T*2) {
                    const double weff=row.work+1.5*b.passes_per_real;
                    require(b.real_fps>=.95*std::min(row.hz,1000./weff),n+"queued: real fps within 5 % of the game's own limit ("+std::to_string(b.real_fps)+" vs "+std::to_string(std::min(row.hz,1000./weff))+")");
                    std::uint64_t all=0;for(const auto bv:b.block) all+=bv;require(all>0 && b.block[0]*2>=all,n+"queued: the Present block p50 is under 0.5 ms");
                }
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
    if(only_hz<=0 && (mode=="steamvr" || mode=="stress" || mode=="sstress" || mode.empty())) {
        Case x;x.name="SteamVR stress";x.steamvr=true;x.stalls=true;x.variable=true;x.always=false;x.stress=true;x.authored=true;x.seconds=20;x.hz=90;x.deadline=1;const auto r=run(x);print(x,r);safe(x,r);
    }
    if(only_hz<=0 && mode!="table" && mode!="steamvr" && mode!="sstress") {
        Case x;x.name="stress";x.variable=true;x.always=false;x.stress=true;x.authored=true;x.seconds=20;x.hz=72;const auto r=run(x);print(x,r);safe(x,r);
        require(r.worst_ms<60,"stress: no long present");require(r.claimed>0,"stress: slots are claimed");
        Case l;l.name="light";l.hz=90;l.work=5;l.gen=1;l.variable=true;l.always=false;const auto light=run(l);print(l,light);safe(l,light);require(light.real_fps>80,"a light game runs at the full rate");
    }
    timeEndPeriod(1);
    std::puts(failures?"FAILED":"PASS");return failures?1:0;
}
