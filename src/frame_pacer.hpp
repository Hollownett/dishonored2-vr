#pragma once
#include <algorithm>
#include <array>
#include <cstdint>

namespace d2vr {
// Paired pacing. SteamVR's xrWaitFrame never blocks this Present hook (v835 headset: p50 0.01 ms), so the hook's own cadence
// picks the display slot. GPU-bound near two refresh periods, the slot step flip-flopped 1/2/3 periods (15/71/13% of frames) and
// views located at D + 2 x the reported period missed by up to two periods (the hands are not reprojected: they shook).
//
// v984: the lock is decided by the frame's own work, not by a miss score with a growing probe backoff. v844-v983 counted misses
// and retried the full rate only every 10 s, doubling to 2 min while the retries failed; one heavy stretch therefore held the app
// at half rate for a minute or more after the scene had recovered (2026-11-03 headset: 22.2 ms holds of 20-60 s, the user's
// "fps drops to 45 and stays"). Now:
//   - every frame measures its work: present-to-present minus the time spent inside xrWaitFrame and the pacing sleep;
//   - the median work of the last 32 frames picks the cadence (k=1 free, k=2 half rate);
//   - k=2 is entered only when that median exceeds 1.4 periods (below ~2/3 of the refresh rate; locking costs no fps there,
//     because such frames miss every slot anyway) and left as soon as it falls under 1.1 periods (~82% of the refresh rate);
//   - the cadence is therefore back to the full rate within ~0.4 s of the scene recovering, with no probe timer to expire.
// The wakes still sit on one grid while pacing, and the grid shift rule (a runtime that ignores the wake time) is unchanged.
// miss_lock (knob build/pacer-miss-lock, v844) keeps the old miss-rate lock: a steady half rate when more than ~15% of frames
// miss their slot, which v863 showed is too eager (its ~63 fps became 45).
//
// Plan 1.6 (docs/PERF-PLAN-90HZ-2026-11-19.md): each cadence change is held for at least min_hold_ns. A scene whose work hovers
// around the thresholds locked and unlocked 37 times in a 6-minute headset session (E2), and every switch is a visible judder; the
// thresholds are unchanged, only the earliest time the next switch may happen moves. 2 s is several 32-frame windows (0.35-0.7 s
// each), so a real scene change still switches within ~2 s, while a switch cannot repeat faster than that.
struct FramePacer {
    static constexpr std::int64_t default_min_hold_ns=2'000'000'000;
    std::int64_t min_hold_ns{default_min_hold_ns}; // the lab sets 0 to reproduce the pre-hold behaviour
    // v1419: the hold before a LOCK (half rate) that follows a change; -1 = min_hold_ns. Spacewarp sets it short (user, headset v1418: "the
    // interpolation kicks in a little late"): the generated frames come back as soon as the full rate is lost, and only leaving half rate
    // waits min_hold_ns, so the cadence still cannot flip-flop faster than that pair of holds.
    std::int64_t lock_hold_ns{-1};
    // v1420 (user, headset v1419: "when a heavy moment starts I still see low fps for some seconds; it should start right away"):
    // fast_lock (spacewarp) locks as soon as two of the last three frames missed their slot (work above one period), without waiting for
    // the percentile of the window; and a frame longer than two periods is kept (clamped) instead of restarting the window. The v985 restart
    // keeps a menu from locking the plain cadence in gameplay; with spacewarp, half rate in a heavy moment is the point, and in gameplay
    // after a menu half rate costs nothing (the frames in between are generated).
    bool fast_lock{};
    std::int64_t base{};                 // refresh period: the shortest runtime period seen
    int k{1};
    std::int64_t target{},prev_ret{},prev_display{},shifted_at{},changed_at{}; // changed_at: ret of the last cadence change (0: none)
    int score{};bool active{},miss_lock{};
    // 2026-12-06 (SV round 4): a render size / FSR mode change. The frames that follow carry the upscaler rebuild, shader compiles and new-size warm-up: they are not the scene's work.
    // begin_resize drops the work window and discards frames whose work is over two periods (or non-positive) until 3 calm frames in a row (at most 1 s); then the window refills
    // from the new steady state and the cadence's hold is released (changed_at=0), so a lock the spike alone caused is left at once. Everything is in the runtime's period.
    // 2026-12-06 (SV round 4, user v1657: 14 locks / 13 unlocks in 18 min): at half rate the measured work is the CPU work only (the waits are idle), so a game that is GPU-bound at the full rate
    // looks light at half rate, unlocks, misses, and locks again. An unlock followed by a lock within 3 x min_hold doubles the hold before the next unlock (up to 20 x min_hold); a full-rate stretch
    // of 8 x min_hold clears it. Off with backoff_enabled=false (build/legacy-steamvr-pacing).
    int pinned_k{};   // 2026-12-06 (SV round 5, user decision): SteamVR with Spacewarp is locked to this cadence, no lock or unlock decision at all (0: automatic)
    // 2026-12-07 (user, SteamVR at its 120 Hz: k=2 asked for 60 real fps, the ~19 ms game frames gave 56 % missed slots): the pinned cadence follows the
    // runtime's period, not a fixed 2. The smallest k >= 2 whose k periods cover a ~20 ms real frame (19.5 ms: 100 Hz keeps 2): 60/72/80/90/100 Hz -> 2 (30-50 fps),
    // 120/144 -> 3 (40/48 fps), 240 -> 5. A function of the runtime period alone, so it is as steady as the old fixed 2 (a rate switch re-bases the period, see rebase).
    static constexpr std::int64_t pinned_budget_ns=19'500'000;
    static int pinned_cadence(std::int64_t period) noexcept {if(!pin_auto_v1) return 2;   /* v1720 (user): the start is 2 at any refresh rate; the miss rule moves it */
        return period>0?static_cast<int>(std::max<std::int64_t>(2,(pinned_budget_ns+period-1)/period)):2;}
    // 2026-12-07 (user): the pinned cadence follows the GAME's sustained frame time too (a 30 fps area at 120 Hz must not break a k=3 rhythm). pin_auto: pinned_k is chosen here and stays
    // perfectly fixed within one k. Cross-review rule (PLAN-pacing-crossreview-2026-12-07 item 3), asymmetric so a work time on a boundary cannot flap:
    //   samples: one per real frame, focused gameplay only (pin_sample; the selector freezes otherwise), measured at this k only; work = present-to-present minus every pacing wait and every
    //            runtime frame call (the caller's idle); cost = max(work, the GPU-inclusive cost pin_gpu_cost) for the down rule. Percentiles interpolated, never the maximum of a few.
    //   UP   (0.5 s dwell; tests on disjoint windows, once per window): in a 0.75 s window the real frame missed its k-th slot (display step > k + 1/2 periods) on >= 50 % of
    //        the window's frames, or on >= 25 % (and at least 3 times) in three windows in a row (a frame exactly one budget long with 4 % noise misses ~9 % at 120 Hz, in clusters); or two 1.5 s windows in a row (>= 12 non-hitch samples each, a hitch = over 2 budgets) do not fit: median over 1.02 x the budget (a mean overrun: the lateness adds
    //        up until it misses) or 95th percentile over the budget + 0.4 T (a real frame up to that late still takes its held slot: the hold keeps it 3/5 T). Every-frame tests of
    //        overlapping windows would cross any tail threshold sooner or later (4 % noise on a frame exactly one budget long: the lab). New k = the smallest that fits the median and
    //        95th percentile of all the last 0.75 s's work, at least k + 1. Step test (2026-12-07): the 3 s before within 0.9 x the budget (median), the last 0.75 s missed on >= 25 % (>= 3) and its median work is >= 1.2 x (k by its 75th percentile)
    //        the median of the 3 s before it (at any k): up at once (D2 v1668: 2.7 s of uneven frames before the window rules fired; the replay lab: 0.4 s).
    //   DOWN (dwell 4 s, doubled up to 60 s by a down that an up undid within 10 s, a step up excepted; >= 24 samples over 3 s; with no backoff running an up may come down after
    //        1.5 s, the same test): the lower k fits the work AND, where known, the GPU-inclusive cost (90th percentile 0.15 T before the slot, 95th by it):
    //        90th percentile within 0.9 x the lower budget (the plan), or median within 1.01 x it and 95th percentile within it + 0.3 T (1 % under the up test's median; a 22.3 ms D2 frame at 90 Hz is k=2) (so 22 ms at 90 Hz comes back to k=2 after a
    //        heavy moment). Down to the smallest k that passes, in one change. k=1 (the native rate) only with pin_k1 (default off) and the GPU-inclusive cost known for the last 10 s, 95th percentile <= 0.8 T.
    //   k_max = max(2, floor(50 ms / T)): a 20 fps floor. For the first 1.5 s (>= 12 samples) k is pinned_cadence(base); then that first window picks it (by the cost), either way, without a dwell.
    /* v1720 (headset v1719: 2 -> 3 on a 5 s heavy stretch of 11-13 % misses, then 23.7 s at 3 because the GPU-inclusive cost gate blocked the way down): the Auto rule goes up on misses only
       (>= 50 % in 0.75 s, >= 25 % in three 1.5 s windows; the fit and step tests need >= 25 % misses too) and comes down on the CPU work alone (p90 <= 0.9 x the lower budget over 3 s) plus
       the fill rule: the game's GPU tail after its Present plus the generation pass (pin_fill_ns, set before update()) <= the lower k's budget - 2 ms. build/pin-auto-v1 (pin_auto_v1) = the rule before. */
    inline static bool pin_auto_v1{},pin_forbid_k1{};   /* pin_forbid_k1 (build/steamvr-no-pin-k1): the new rule never goes to k=1 */
    std::int64_t pin_tail_p95_ns{};   /* set before update(): the game's GPU tail after its Present, 95th percentile (0: unknown) */
    std::int64_t pin_fill_ns{};
    bool pin_auto{},pin_k1{};
    int pin_auto_max_k{};             // v1776: cap Auto's pin (0 = no cap). E at k>=3 needs two generated passes per real;
                                      // the single-pass E path only has one, so Auto must not park there (D2 target is k=2, 45 fps).
    bool pin_frozen{};                // lab (LAB_PIN_K): pin_auto measures (status, cost) but never changes pinned_k
    bool pin_sample{true};            // set before update(): this frame is focused gameplay (false: the selector freezes; the miss/display tracking goes on)
    std::int64_t pin_work_override{}; /* set before update(): v2 cost (build/pin-cost-v2): the game's own CPU work, Present arrival - previous return - runtime calls; 0: the usual work */
    std::int64_t pin_gpu_cost{};      // set before update(): GPU-inclusive cost of the previous real frame (0: unknown; pin_gpu_cost_of)
    // 2026-12-07 (D2 v1668 headset, SteamVR 90 Hz, one thread): at k=3 the cost read p50/p95 25.5/28.3 ms while the work read 18.1/24.9, and the game ran k=2 cleanly at that work
    // elsewhere in the session, so k never came down. The spread gives it away: cost p95 - p50 = 2.8 ms against the work's 6.8: `done` sat at release + 2 T + ~3 ms on most frames,
    // an anchor in our pipeline, most likely (unproven: no GPU timestamps in the session) the frame's GPU work queued behind the mod's own tail of the Present before: its eye passes, the generation pass and the waits on the own
    // device's copies, xr_own_device.hpp waited(); not the game. done = max(arrival + 3.4, release + 2 T + 3.3) fits both percentiles; a constant tail cannot.
    // The GPU-inclusive cost, the same at any k: release: the slot return the game was let go at; arrival: its Present; done: the GPU finished everything queued before that Present
    // (the frame fence); calls: the runtime's Begin/End queue time in between; ours_end/ours_done: when the mod's tail before this frame was queued / finished on the GPU (a second fence).
    // Our stall (ours_done - ours_end) comes off `done`; the game's own GPU tail after its Present, hidden under the stall, is the one measured on frames our tail did not
    // hold (ours_done <= arrival), a running estimate. A GPU-bound game's queued work is measured exactly (it starts when ours finishes); a game first seen stalled reads its
    // CPU arrival until a frame shows its tail (a lower bound until then).
    std::int64_t pin_gpu_tail_{};bool pin_gpu_tail_known_{};
    std::int64_t pin_gpu_cost_of(std::int64_t release,std::int64_t arrival,std::int64_t done,std::int64_t calls,std::int64_t ours_end,std::int64_t ours_done) noexcept {
        const std::int64_t raw=std::max(arrival,done);
        if(ours_end<=0 || ours_done<=std::max(ours_end,arrival)) {   // our tail was done by the Present: it held nothing; this frame shows the game's own GPU tail (an EMA, 1/16)
            const auto t=std::clamp<std::int64_t>(done-arrival,0,2*std::max<std::int64_t>(base,1));
            pin_gpu_tail_=pin_gpu_tail_known_?pin_gpu_tail_+(t-pin_gpu_tail_)/16:t;pin_gpu_tail_known_=true;
            return raw-release-calls;}
        // our tail ran past the Present: the game's done is ours_done - ours_end later than it would have been, but never before its arrival + its own tail, never more than measured
        const std::int64_t est=std::max(arrival+std::min(pin_gpu_tail_,std::max<std::int64_t>(done-arrival,0)),done-(ours_done-ours_end));
        return std::min(raw,est)-release-calls;}
    std::int64_t pin_rt_stall{};      // set before update(): the longest runtime Begin/End call since the last real frame (0: unknown). A runtime hitch is the runtime's cost, not the
                                      // game's: that sample and the next (its miss lands there) stay out of the windows, unless the stalls are the norm (> 1/3 of the last 3 s: then they are cost)
    static constexpr std::int64_t pin_up_window_ns=750'000'000,pin_fit_window_ns=1'500'000'000,pin_up_dwell_ns=500'000'000,pin_down_window_ns=3'000'000'000,pin_down_dwell_min_ns=4'000'000'000,pin_down_dwell_max_ns=60'000'000'000,
        pin_flap_ns=10'000'000'000,pin_k1_window_ns=10'000'000'000,pin_floor_ns=50'000'000,
        pin_step_base_ns=3'000'000'000,pin_quick_ns=1'500'000'000,
        pin_miss_window_ns=10'000'000'000,pin_miss_span_ns=9'000'000'000;   /* v1724: the Auto up rule's direct miss window (~10 s) and the evidence span before it may fire */
    /* v1720 Auto: down after 2 s (window 2 s), the flap doubling capped at 10 s; the old rule 4 s / 3 s / 60 s */
    static std::int64_t dmin_() noexcept {return pin_auto_v1?pin_down_dwell_min_ns:2'000'000'000;}
    static std::int64_t dmax_() noexcept {return pin_auto_v1?pin_down_dwell_max_ns:10'000'000'000;}
    std::int64_t dwin_() const noexcept {return pin_auto_v1?pin_down_window_ns:(pinned_k==2 && !pin_forbid_k1)?3'000'000'000:2'000'000'000;}   /* 2 -> 1 reads 3 s */
    std::int64_t dwell_() const noexcept {return std::max(pin_down_dwell_ns_,dmin_());}
    static int pin_k_max(std::int64_t period) noexcept {return period>0?std::max<int>(2,static_cast<int>(pin_floor_ns/period)):2;}
    static constexpr unsigned pin_ring=1024;
    struct PinSample {std::int64_t at,work,cost;bool miss,gpu,rt;};
    std::array<PinSample,pin_ring> pin_{};unsigned pin_next_{},pin_count_{};std::int64_t pin_changed_at_{},pin_prev_display_{},pin_last_down_{},pin_last_up_{},pin_down_dwell_ns_{0};
    unsigned pin_changes{},pin_flaps{},pin_misses{};int pin_why{};   // pin_why: the last up's reason (status): 1 half the window missed, 2 a quarter missed three windows running, 3 two windows did not fit, 4 the load stepped up (the step test)
   std::array<std::array<unsigned,2>,7> pin_mw_{};unsigned pin_mw_i_{};   /* v1722b: last 7 windows (misses, frames) */
   int pin_last_dir_{},pin_strikes_{},pin_miss_strikes_{},pin_rt_left_{};unsigned pin_rt_skips{};std::int64_t pin_last_change_{},pin_win_from_{},pin_fit_from_{},pin_miss_from_{};bool pin_init_{};std::int64_t pin_init_at_{};bool pin_quick_down_{};unsigned pin_steps{},pin_quick_downs{};   /* pin_miss_from_: first sample of the up rule's evidence (not reset by a window/pin bookkeeping restart) */
    static std::int64_t pin_pct(std::int64_t* v,unsigned n,unsigned pct) noexcept {   // interpolated percentile (0: no samples)
        if(!n) return 0;
        std::sort(v,v+n);const double pos=static_cast<double>(n-1)*pct/100.;const auto i=static_cast<unsigned>(pos);
        return i+1<n?v[i]+static_cast<std::int64_t>((pos-i)*static_cast<double>(v[i+1]-v[i])):v[i];}
    // step: an up by the step test (the load itself rose): not a sign that the last down was wrong
    void pin_set_(int nk,std::int64_t now,bool step=false) noexcept {
        const int dir=nk>pinned_k?1:-1;
        if(dir>0 && !step && pin_last_down_ && now-pin_last_down_<pin_flap_ns) {++pin_flaps;pin_down_dwell_ns_=std::min(dwell_()*2,dmax_());}   // a flap: a down that an up (not a step of the load) undid within 10 s was wrong: wait longer next time
        // 2026-12-07 (D2 v1668: a 4 s spike held k=3 for 18 s): a short spike must not cost a long dwell. With no backoff running, an up may come down after a 1.5 s dwell (not 4 s) when the
        // 3 s window since the up fits the lower k by the usual test; a down an up then undoes doubles the dwell as before
        pin_quick_down_=dir>0 && pin_auto_v1 && dwell_()==pin_down_dwell_min_ns;   /* v1720: no quick down in the new rule */
        if(dir<0) pin_last_down_=now;else pin_last_up_=now;
        pin_last_dir_=dir;pin_last_change_=now;pinned_k=nk;pin_changed_at_=pin_win_from_=pin_fit_from_=pin_miss_from_=now;pin_strikes_=pin_miss_strikes_=0;pin_mw_={};pin_mw_i_=0;++pin_changes;
    }
    // work <= 0: no sample (frozen); miss: this real frame did not take its k-th slot
    void pin_update(std::int64_t now,std::int64_t work,bool miss) noexcept {
        if(!base) return;
        int kmax=pin_k_max(base);if(pin_auto_max_k>0) kmax=std::min(kmax,pin_auto_max_k);   /* v1776: keep single-pass E Auto at k=2 */
        const int kmin=pin_auto_v1?(pin_k1?1:2):(pin_forbid_k1?2:1);   /* v1720: k=1 is in the new rule by default */
        if(pinned_k<kmin || pinned_k>kmax) {pinned_k=std::clamp(pinned_cadence(base),kmin,kmax);pin_changed_at_=pin_win_from_=pin_fit_from_=now;pin_strikes_=pin_miss_strikes_=0;pin_mw_={};pin_mw_i_=0;}
        if(!pin_miss_from_) pin_miss_from_=now;
        if(work<=0) return;
        if(pin_rt_stall>std::max<std::int64_t>(4'000'000,base/3)) pin_rt_left_=2;
        const bool rt=pin_rt_left_>0;if(rt) {--pin_rt_left_;++pin_rt_skips;}
        if(miss) ++pin_misses;
        work=std::min<std::int64_t>(work,(kmax+1)*base);   // a hitch counts (as a miss), but a load screen's second does not outweigh the window
        pin_[pin_next_]={now,work,std::max(work,pin_gpu_cost),miss,pin_gpu_cost>0,rt};pin_next_=(pin_next_+1)%pin_ring;if(pin_count_<pin_ring) ++pin_count_;
        if(pin_frozen) return;
        if(pin_down_dwell_ns_>0 && now-pin_last_change_>dmax_()) pin_down_dwell_ns_=0;   // a minute on one k: the scene really is steady
        const auto budget=[&](int kk) {return static_cast<std::int64_t>(kk)*base;};
        const auto fits=[&](std::int64_t p50,std::int64_t p95,int kk) {return p50*50<=budget(kk)*51 && p95<=budget(kk)+base*2/5;};
        unsigned rt_n=0,rt_all=0;for(unsigned i=1;i<=pin_count_;++i) {const auto& q=pin_[(pin_next_+pin_ring-i)%pin_ring];if(now-q.at>dwin_()) break;++rt_all;rt_n+=q.rt;}
        const bool rt_norm=rt_n*3>rt_all;   // stalls on a third of the frames: the runtime's steady cost, measured like the game's
        std::array<std::int64_t,pin_ring> all{},win{},cost{};unsigned up_n=0,win_n=0,win_all=0,fit_n=0,fit_miss=0,misses=0,down_n=0;std::array<std::int64_t,pin_ring> fit{};std::int64_t oldest=now;
        std::array<std::int64_t,pin_ring> before{};unsigned before_n=0,recent_all=0,recent_miss=0;   // the step test: the last 0.75 s against the 3 s before it
        std::array<std::int64_t,pin_ring> wk{},gc{};unsigned gpu_n=0;   // the down test: the work, and the GPU-inclusive cost where it is known
        for(unsigned i=1;i<=pin_count_;++i) {const auto& q=pin_[(pin_next_+pin_ring-i)%pin_ring];
            if(now-q.at>pin_up_window_ns+pin_step_base_ns) break;
            if(q.rt && !rt_norm) continue;
            if(now-q.at>pin_up_window_ns) before[before_n++]=q.work;   // the step test's base: the work at any k (the game's own, the same at any k)
            if(q.at<pin_changed_at_ || now-q.at>dwin_()) continue;   // the rest: only samples taken at this k
            if(now-q.at<=pin_up_window_ns) {++recent_all;recent_miss+=q.miss;}
            wk[down_n++]=q.work;if(q.gpu) gc[gpu_n++]=q.cost>q.work+base*3/20?q.cost:0;oldest=q.at;   // the GPU test: frames whose GPU finished > 0.15 T after their CPU (else the CPU test covers them)
            if(now-q.at<=pin_up_window_ns) all[up_n++]=q.work;
            if(q.at>=pin_win_from_) {++win_all;misses+=q.miss;if(q.work<=2*budget(pinned_k)) win[win_n++]=pin_init_?q.work:q.cost;}
            if(q.at>=pin_fit_from_ && q.work<=2*budget(pinned_k)) {fit[fit_n++]=q.work;fit_miss+=q.miss;}}
        if(!pin_init_) {   // the first window picks the k (either way, by the cost), the rule takes over from there
            if(win_n<12 || now-pin_win_from_<pin_fit_window_ns) return;
            pin_init_=true;pin_init_at_=now;const auto p50=pin_pct(win.data(),win_n,50),p95=pin_pct(win.data(),win_n,95);int nk=kmin;
            if(pin_auto_v1) while(nk<kmax && !fits(p50,p95,nk)) ++nk;else nk=std::clamp(pinned_k,kmin,kmax);   /* v1720: the first window keeps the start; the miss rule goes up */
            if(nk!=pinned_k) {pinned_k=nk;++pin_changes;}
            pin_changed_at_=pin_win_from_=pin_fit_from_=now;pin_strikes_=pin_miss_strikes_=0;pin_mw_={};pin_mw_i_=0;return;}
        if(pinned_k<kmax && now-pin_changed_at_>=pin_up_dwell_ns) {
            bool up=false;
            if(!pin_auto_v1) {   /* v1724: the miss share is read straight from the pin ring over the last 10 s instead of a run of seven
                    1.5 s windows. The window run can break on its own bookkeeping resets (pin_changed_at_/pin_win_from_) and it drops
                    rt-marked samples; on the headset it never reached seven windows while most real frames missed their k=2 slot
                    (status: changes 0, misses 3122). A real frame shown late is a miss whatever the runtime call timing and whatever
                    resets the window bookkeeping; the rt filter stays on the work/cost windows only. */
                std::uint64_t miss_n=0,miss_all=0;std::int64_t miss_oldest=now;
                for(unsigned i=1;i<=pin_count_;++i) {const auto& q=pin_[(pin_next_+pin_ring-i)%pin_ring];
                    if(q.at<pin_miss_from_ || now-q.at>(pinned_k==1?pin_fit_window_ns:pin_miss_window_ns)) break;   /* k=1: every miss is a repeat, judge 1.5 s (1024 samples cannot hold 10 s at 120 fps) */
                    ++miss_all;miss_n+=q.miss?1u:0u;miss_oldest=q.at;}
                if(miss_all>=(pinned_k==1?8u:32u) && now-miss_oldest>=(pinned_k==1?pin_fit_window_ns*9/10:pin_miss_span_ns)) {
                    up=pinned_k==1?miss_n*10>=miss_all:miss_n*100>=miss_all*15;
                    if(up) pin_why=1;
                }
            } else
            if(win_all>=8 && now-pin_win_from_>=pin_up_window_ns) {   // a disjoint miss window is complete
                pin_miss_strikes_=misses>=3 && misses*4>=win_all?pin_miss_strikes_+1:0;
                up=misses*2>=win_all || pin_miss_strikes_>=3;if(up) pin_why=misses*2>=win_all?1:2;pin_win_from_=now;}
            // 2026-12-07 (D2 v1668: the game's CPU stepped from ~9 to ~18 ms; a quarter to half the slots missed for 2.7 s before the window rules went up): the last 0.75 s missed
            // on >= 25 % (>= 3) of its frames and its median work is >= 1.2 x the median of the 3 s before it (at any k: the work is the game's): the load stepped up, the misses are it (not a boundary's noise,
            // whose median does not move): up now. Any k, checked every frame.
            if(pin_auto_v1 && !up && now-pin_init_at_>=pin_up_window_ns+pin_step_base_ns && recent_all>=8 && recent_miss>=3 && recent_miss*4>=recent_all && before_n>=12) {   // (its base all past the start-up)
                std::array<std::int64_t,pin_ring> recent{};unsigned n=0;for(unsigned i=0;i<up_n;++i) recent[n++]=all[i];
                const auto b50=pin_pct(before.data(),before_n,50);   // from a load that fit with room (90 % of the budget): a load at the boundary is the window rules' (its noise is not a step)
                const auto r50=n?pin_pct(recent.data(),n,50):0;   // and by >= 0.25 T (a light game's noise is no step)
                if(n && b50*10<=budget(pinned_k)*9 && r50*100>=b50*120 && r50-b50>=base/4) {up=true;pin_why=4;++pin_steps;}}
            if(pin_auto_v1 && !up && fit_n>=12 && now-pin_fit_from_>=pin_fit_window_ns) {   // a disjoint fit window is complete
                pin_strikes_=(fits(pin_pct(fit.data(),fit_n,50),pin_pct(fit.data(),fit_n,95),pinned_k) || (!pin_auto_v1 && fit_miss*4<fit_n))?0:pin_strikes_+1;   /* v1720: a non-fit without 25 % misses is no reason to go up */
                up=pin_strikes_>=2;if(up) pin_why=3;pin_fit_from_=now;}
            if(up) {
                int nk=pinned_k+1;   /* at least one step; without enough recent work samples (all of them rt-skipped) that is all */
                if(up_n>=8) {
                    const auto p50=pin_pct(all.data(),up_n,50),p95=pin_pct(all.data(),up_n,95);
                    const auto p75=pin_why==4?pin_pct(all.data(),up_n,75):0;
                    while(nk<kmax && !(pin_why==4?fits(p75,p75,nk):fits(p50,p95,nk))) ++nk;   // a step: by its 75th percentile (the new level once a quarter of the 0.75 s is past the step; one hitch in it must not jump k)
                }
                pin_set_(nk,now,pin_why==4);return;}
        }
        const bool quick=pin_quick_down_ && now-pin_changed_at_<dwell_();   // inside the normal dwell: a quick down (status count)
        if(pinned_k>kmin && down_n>=24 && now-pin_changed_at_>=(pin_quick_down_?pin_quick_ns:dwell_()) && now-oldest>=dwin_()*9/10) {
            // the CPU work: as the up test, with its slack (a real frame up to 0.4 T late still takes its held slot). The GPU-inclusive cost (known on >= 24 samples of the window): its
            // frames whose GPU finished after the Present (the others count as 0: the CPU test covers them): 90th percentile done 0.15 T before the lower k's slot opens and its 95th by the opening (D2 v1668 at k=2, with the fitted tail above: no misses at a GPU-inclusive p90 of ~19 ms, ~4 % at ~21, 14 % at ~25: the real frame's
            // End and the compositor need the GPU done before the slot, there is no hold slack on that side). Quick downs (after a short spike: 1.5 s dwell) take the same test.
            const auto p50=pin_pct(wk.data(),down_n,50),p90=pin_pct(wk.data(),down_n,90),p95=pin_pct(wk.data(),down_n,95);
            const auto g90=gpu_n>=24?pin_pct(gc.data(),gpu_n,90):0,g95=gpu_n>=24?pin_pct(gc.data(),gpu_n,95):0;
            const auto down_fits=[&](int kk) {
                if(pin_auto_v1) return (p90*10<=budget(kk)*9 || (p50*100<=budget(kk)*101 && p95<=budget(kk)+base*3/10)) && g90<=budget(kk)-base*3/20 && g95<=budget(kk);
                if(kk==1) return p90*10<=budget(1)*9 && pin_tail_p95_ns*10<=budget(1)*8;   /* 2 -> 1: 3 s of work p90 <= 0.9 T and the GPU tail p95 <= 0.8 T */
                return p90*10<=budget(kk)*9 && pin_fill_ns<=budget(kk)-2'000'000;};   /* v1720: the work, and the fill rule instead of the GPU-inclusive cost */
            int lower=pinned_k-1;while(lower-1>=(pin_auto_v1?std::max(kmin,2):kmin) && down_fits(lower-1)) --lower;   // the smallest that passes (a first pick made in a heavy moment comes down at once)
            bool ok=down_fits(lower);
            if(ok && lower==1 && pin_auto_v1) {   // k=1: the GPU-inclusive cost, known for 10 s, p95 <= 0.8 T
                unsigned n=0;bool known=true;std::int64_t first=now;
                for(unsigned i=1;i<=pin_count_ && known;++i) {const auto& q=pin_[(pin_next_+pin_ring-i)%pin_ring];
                    if(q.at<pin_changed_at_ || now-q.at>pin_k1_window_ns) break;
                    if(q.rt && !rt_norm) continue;known=q.gpu;cost[n++]=q.cost;first=q.at;}
                ok=known && n>=24 && now-first>=pin_k1_window_ns*9/10 && pin_pct(cost.data(),n,95)*10<=base*8;
            }
            if(ok) {if(quick) ++pin_quick_downs;pin_set_(lower,now);}
        }
    }
    void pin_restart() noexcept {pin_init_=false;pin_count_=pin_next_=0;pin_changed_at_=pin_win_from_=pin_fit_from_=pin_miss_from_=0;pinned_k=0;}   // a fresh first pick (VD entering the k >= 3 rule)
    bool pin_settled() const noexcept {return pin_init_;}
    // status: a percentile of the last 3 s of pin samples (work or cost; 0: none)
    std::int64_t pin_recent(unsigned pct,bool of_cost) const noexcept {
        std::array<std::int64_t,pin_ring> v{};unsigned n=0;const std::int64_t now=pin_count_?pin_[(pin_next_+pin_ring-1)%pin_ring].at:0;
        for(unsigned i=1;i<=pin_count_;++i) {const auto& q=pin_[(pin_next_+pin_ring-i)%pin_ring];if(now-q.at>pin_down_window_ns) break;v[n++]=of_cost?q.cost:q.work;}
        return n?pin_pct(v.data(),n,pct):0;}
    // status: the Auto up rule's direct miss window {misses, samples, span ns} over the last ~10 s (telemetry only)
    std::array<std::int64_t,3> pin_miss_window() const noexcept {
        if(!pin_count_) return {0,0,0};
        const std::int64_t now=pin_[(pin_next_+pin_ring-1)%pin_ring].at;
        std::int64_t misses=0,samples=0,span=0;
        for(unsigned i=1;i<=pin_count_;++i) {const auto& q=pin_[(pin_next_+pin_ring-i)%pin_ring];
            if(q.at<pin_miss_from_ || now-q.at>pin_miss_window_ns) break;++samples;misses+=q.miss;span=now-q.at;}
        return {misses,samples,span};}
    // The pin state survives a disabled-pacer frame (alternate-eye mode, a menu): only the measuring restarts there
    void pin_keep_(const FramePacer& o) noexcept {
        pin_auto=o.pin_auto;pin_k1=o.pin_k1;pin_frozen=o.pin_frozen;pin_gpu_tail_=o.pin_gpu_tail_;pin_gpu_tail_known_=o.pin_gpu_tail_known_;pinned_k=o.pinned_k;pin_=o.pin_;pin_next_=o.pin_next_;pin_count_=o.pin_count_;pin_changed_at_=o.pin_changed_at_;pin_prev_display_=o.pin_prev_display_;
        pin_last_down_=o.pin_last_down_;pin_last_up_=o.pin_last_up_;pin_down_dwell_ns_=o.pin_down_dwell_ns_;pin_changes=o.pin_changes;pin_flaps=o.pin_flaps;pin_misses=o.pin_misses;
        pin_last_dir_=o.pin_last_dir_;pin_last_change_=o.pin_last_change_;pin_init_=o.pin_init_;pin_init_at_=o.pin_init_at_;pin_strikes_=o.pin_strikes_;pin_rt_left_=o.pin_rt_left_;pin_rt_skips=o.pin_rt_skips;pin_miss_strikes_=o.pin_miss_strikes_;pin_mw_=o.pin_mw_;pin_mw_i_=o.pin_mw_i_;pin_win_from_=o.pin_win_from_;pin_fit_from_=o.pin_fit_from_;pin_miss_from_=o.pin_miss_from_;pin_quick_down_=o.pin_quick_down_;pin_steps=o.pin_steps;pin_quick_downs=o.pin_quick_downs;thread_paced=o.thread_paced;
    }
    bool backoff_enabled{false};std::int64_t last_unlock_at{},unlock_backoff_ns{};unsigned backoffs{};
    bool discarding{};std::int64_t discard_ref{},discard_from{},last_recover_ns{};unsigned discard_calm{},spike_frames{},resizes{};
    void begin_resize(std::int64_t now) noexcept {if(!discarding) {discard_from=now;discard_ref=std::max<std::int64_t>(base*2,work_median()*3/2);}discarding=true;discard_calm=0;work_next_=work_count_=0;pin_count_=pin_next_=0;++resizes;}   // plan item 3: the pin window too (pre-resize samples)
    bool thread_paced{};   // 2026-12-07 (plan item 1): the runtime's or the frame thread's slot is the only clock (SteamVR's one thread): no pacing sleep
    bool variable{};  // spacewarp_variable.hpp: k still says whether frames are generated, but no wake is paced and poses are predicted one slot ahead
    // Work samples (ns) of the last 32 frames. Work, not the interval, is what a scene costs: while pacing, the interval is the
    // locked two periods and says nothing about how much headroom there is.
    static constexpr unsigned work_window=32;
    std::array<std::int64_t,work_window> work_{};unsigned work_next_{},work_count_{};
    // Enter/leave thresholds in tenths of a period, integers so the comparison cannot round: enter at >1.4, leave at <1.1.
    // Spacewarp (docs/SPACEWARP-PLAN-2026-11-19.md section 10) sets its own: half rate as soon as the full rate cannot be held, because
    // the frames in between are then generated instead of missed; 0/0 holds half rate.
    static constexpr std::int64_t tenths=10,default_lock_tenths=14,default_unlock_tenths=11;
    std::int64_t lock_tenths{default_lock_tenths},unlock_tenths{default_unlock_tenths};
    // Before xrWaitFrame: the time to sleep until (0: none).
    std::int64_t wake(std::int64_t now) const noexcept {return active && k>1 && !variable && !thread_paced && target>now && target-now<=k*base?target:0;}
    // The display period poses are predicted with: the locked cadence while pacing, else the runtime's.
    std::int64_t period(std::int64_t runtime_period) const noexcept {return active && base?(variable?1:k)*base:runtime_period;}
    void add_work(std::int64_t ns) noexcept {work_[work_next_]=ns;work_next_=(work_next_+1)%work_window;if(work_count_<work_window) ++work_count_;}
    // Median of the samples collected so far (0 when none). A copy of at most 32 numbers: once per frame.
    std::int64_t work_median() const noexcept {return work_percentile(50);}
    std::int64_t work_percentile(unsigned percent) const noexcept {
        if(!work_count_) return 0;
        std::array<std::int64_t,work_window> copy=work_;
        const unsigned at=std::min(work_count_-1,work_count_*std::min(percent,100u)/100u);
        std::nth_element(copy.begin(),copy.begin()+at,copy.begin()+work_count_);
        return copy[at];
    }
    // Which percentile of the work window the lock/unlock rule reads: the median by default; spacewarp reads the 80th (the frames
    // that miss their slot are the slow ones, and a half-rate lock there costs no real frames).
    unsigned decide_percent{50};
    unsigned locks{},unlocks{},paced_frames{},frames{}; // status: how often the cadence moved, and how much of the session it paced
    unsigned held_frames{}; // status: frames whose rule asked for a change the hold deferred
    // The display refresh rate changed (refresh_rate_policy.hpp): the shortest period seen no longer applies. Restart the period at the
    // new rate's (0: the next runtime period), the work window and the cadence; the status counters stay. A runtime period more than
    // 5 % shorter than the new rate's is a frame predicted before the switch and is ignored from then on.
    std::int64_t min_period{};
    std::int64_t candidate{};int candidate_run{};unsigned period_changes{};   // v1584: a new period's run (above)
    // v1585 (headset v1584: the journal menu made the pacer take SteamVR's throttled 33.3 ms for the refresh period; its half rate then kept SteamVR
    // throttling: 15 fps until the session ended): a rate switched to mid-session is 70-150 Hz (SteamVR's throttled 16.7 ms at 120 Hz must not pass), and SteamVR's throttling reports 2, 3 or 4 of the
    // current one. Neither is a rate switch. ponytail: a switch between 60 and 120 Hz looks like throttling; Steam Link offers 72/80/90/120.
    static bool refresh_like(std::int64_t period,std::int64_t base) noexcept {
        if(period<6'600'000 || period>14'300'000) return false;   // a switch mid-session: 70-150 Hz (a 60 Hz headset keeps its first period)
        if(base>=6'600'000 && base<=16'800'000) for(std::int64_t m=2;m<=4;++m) if(std::llabs(period-m*base)*25<=m*base) return false;
        return true;
    }
    void rebase(std::int64_t period=0) noexcept {
        base=period>0?period:0;min_period=period>0?period-period/20:0;k=1;
        target=prev_ret=prev_display=shifted_at=changed_at=0;score=0;work_next_=work_count_=0;
        if(pin_auto) {pinned_k=0;pin_count_=pin_next_=0;pin_changed_at_=0;pin_miss_from_=0;pin_init_=false;}   // a new refresh rate: the cadence starts from its own period again
    }
    // After xrWaitFrame: ret = its return time; idle = this frame's pacing sleep + xrWaitFrame wait.
    void update(std::int64_t ret,std::int64_t idle,std::int64_t display,std::int64_t runtime_period,bool enabled) noexcept {
        // v1584 (SteamVR 2026-12-02: one 8.33 ms period at its 72 -> 90 Hz start-up switch made a 90 Hz session run as 120 Hz: pacing, pose
        // prediction and spacewarp's slots all a third short): a period more than 5 % off the base counts only after 16 frames in a row agree
        // on it (either way: a wrong first period is left too); small differences (rounding) keep the shortest, as before.
        // The user switching the headset's rate in the middle of a session (SteamVR sends no rate event): the cadence restarts at the new rate.
        if(runtime_period>0) {
            if(!base) {if(runtime_period>min_period) base=runtime_period;}
            else if(std::llabs(runtime_period-base)*20>base) {
                if(!refresh_like(runtime_period,base)) {candidate=0;candidate_run=0;}   // v1585: SteamVR throttling the app, not a new refresh rate
                else if(candidate && std::llabs(runtime_period-candidate)*50<=candidate) ++candidate_run;else {candidate=runtime_period;candidate_run=1;}
                if(candidate_run>=16) {const auto now=candidate;candidate=0;candidate_run=0;++period_changes;rebase(now);return;}
            } else {candidate=0;candidate_run=0;if(runtime_period<base && runtime_period>min_period) base=runtime_period;}
        }
        if(!enabled || !base) {const auto b=base;const auto hold=min_hold_ns,lock_hold=lock_hold_ns;const auto floor=min_period;const auto lt=lock_tenths,ut=unlock_tenths;const auto dp=decide_percent;const bool fl=fast_lock,va=variable;const FramePacer kept=*this;
            *this=FramePacer{};pin_keep_(kept);pin_prev_display_=0;base=b;min_hold_ns=hold;lock_hold_ns=lock_hold;min_period=floor;lock_tenths=lt;unlock_tenths=ut;decide_percent=dp;fast_lock=fl;variable=va;return;}
        active=true;++frames;
        if(pinned_k && k!=pinned_k) {k=pinned_k;changed_at=ret;}
        if(discarding) {   // see begin_resize
            const auto spike_work=prev_ret?ret-prev_ret-idle:0;
            if(prev_ret && (spike_work>std::max<std::int64_t>(base*2,discard_ref) || spike_work<=0)) {++spike_frames;discard_calm=0;} else ++discard_calm;
            if(discard_calm>=3 || ret-discard_from>1'000'000'000) {discarding=false;last_recover_ns=ret-discard_from;work_next_=work_count_=0;changed_at=0;}
            target=ret+k*base;prev_ret=ret;prev_display=display;pin_prev_display_=display;if(k>1) ++paced_frames;return;
        }
        if(backoff_enabled && unlock_backoff_ns && k==1 && last_unlock_at && ret-last_unlock_at>min_hold_ns*8) unlock_backoff_ns=0;   // a long stretch at the full rate: the scene really is light
        const bool held_unlock=changed_at && ret-changed_at<std::max(min_hold_ns,unlock_backoff_ns);
        const bool held_lock=changed_at && ret-changed_at<(lock_hold_ns>=0?lock_hold_ns:min_hold_ns);
        const int k_before=k;
        const bool on_grid=k>1 && target && ret>=target && ret-target<base/2;
        std::int64_t pin_work=0;
        if(prev_ret) {
            const auto work=pin_work_override>0?pin_work_override:ret-prev_ret-idle;pin_work=work;
            // Only a gameplay frame's work describes the scene: at most one skipped slot (two periods). A menu, a loading screen
            // or a hitch runs far past that, and on 2026-11-04 such frames (30-60 ms) filled the window and locked the cadence to
            // half rate during play. Reject them and restart the estimate, so the cadence follows the scene, not the last menu.
            if(work>0 && work<=base*2) add_work(work);
            else if(fast_lock && work>0) add_work(base*2);  // v1420: a slow frame is the heavy moment itself
            else work_count_=work_next_=0;
        }
        bool want_lock=false,want_unlock=false;
        if(miss_lock) { // v844: the miss-rate lock, opt-in
            if(prev_ret) {
                const bool miss=ret-prev_ret-idle>base || (prev_display && display-prev_display>k*base+base/2);
                score=std::clamp(score+(miss?6:-1),0,120);
                want_lock=k==1 && score>=60;want_unlock=k>=2 && score<=12;
            }
        } else if(work_count_>=work_window/2) { // half a window is enough to judge a scene change (16 frames = 0.35 s at 45 Hz)
            const auto median=work_percentile(decide_percent);
            want_lock=k==1 && median*tenths>base*lock_tenths;
            want_unlock=k>=2 && (work_count_>=work_window || !backoff_enabled) && median*tenths<base*unlock_tenths;   // SV round 4: a full window (32 frames), not half
        }
        if(fast_lock && !miss_lock && k==1 && !want_lock && work_count_>=3) {  // v1420: two of the last three frames missed their slot
            unsigned missed=0;
            for(unsigned i=1;i<=3;++i) missed+=work_[(work_next_+work_window-i)%work_window]>base;
            want_lock=missed>=2;
        }
        if(pin_auto) {   // a miss: this real frame's slot is more than k + 1/2 periods after the last real frame's (by display time, the truth)
            const bool miss=pin_prev_display_>0 && display-pin_prev_display_>k_before*base+base/2;
            pin_update(ret,pin_sample?pin_work:0,miss);if(pinned_k!=k) {k=pinned_k;changed_at=ret;}
        }
        if(display>0) pin_prev_display_=display;
        if(pinned_k) want_lock=want_unlock=false;
        if((want_lock && held_lock) || (want_unlock && held_unlock)) ++held_frames;
        else if(want_lock) {k=2;++locks;if(backoff_enabled && last_unlock_at && ret-last_unlock_at<min_hold_ns*3) {unlock_backoff_ns=std::min<std::int64_t>(std::max(unlock_backoff_ns,min_hold_ns)*2,min_hold_ns*20);++backoffs;}}
        else if(want_unlock) {k=1;++unlocks;last_unlock_at=ret;if(miss_lock) score=0;}
        if(k!=k_before) changed_at=ret;
        if(k>1) ++paced_frames;
        // Next wake k periods after this one on the same grid; an overrun restarts the grid. A step other than k while on the grid
        // means the wakes sit at the runtime's slot boundary: move the grid half a period, at most once a second (a runtime whose
        // predicted times ignore the wake time must not stretch every frame).
        target=on_grid?target+k*base:ret+k*base;
        if(on_grid && prev_display && ret-shifted_at>1'000'000'000 && (display-prev_display>k*base+base/4 || display-prev_display<k*base-base/4)) {target+=base/2;shifted_at=ret;}
        prev_ret=ret;prev_display=display;
    }
};
// v890: how far ahead the image of this locate is displayed (it is submitted `hooks` Presents later). Unlocked, D + 2 x period missed
// that slot on 26% of frames, p99 22 ms (v863 headset log: ~63 fps on 90 Hz, steps of 1 or 2 periods at random); the median of the
// last 31 measured two-Present display steps misses on 20%, p99 11 ms. Nobody can know the slot two Presents ahead at such a rate (the
// OpenXR runtime's time is for a frame submitted now); only a steady cadence (FramePacer::k = 2) makes it exact.
struct DisplayHorizon {
    std::array<std::int64_t,33> d{};unsigned n{};
    void add(std::int64_t display) noexcept {d[n++%d.size()]=display;}
    // The median `hooks`-Present step of the ring (oldest at n % size), or `fallback` until it is full or for a non-increasing time.
    std::int64_t ahead(unsigned hooks,std::int64_t fallback) const noexcept {
        if(n<d.size() || hooks<1 || hooks>2) return fallback;
        std::array<std::int64_t,32> steps{};unsigned count=0;
        for(unsigned i=hooks;i<d.size();++i) steps[count++]=d[(n+i)%d.size()]-d[(n+i-hooks)%d.size()];
        std::nth_element(steps.begin(),steps.begin()+count/2,steps.begin()+count);
        return steps[count/2]>0?steps[count/2]:fallback;
    }
};
} // namespace d2vr
