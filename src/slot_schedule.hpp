#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>

// Reserved-slot pacing (docs/research/SLOT-PACING-DESIGN.md): every runtime but Virtual Desktop. A real frame's display slot is reserved when its
// poses are located (two Presents before it is submitted) and kept; one frame thread ends exactly one frame per slot and never waits for the game;
// the game waits only for its own GPU and, when it outruns the display, for the display. Pure: no D3D, no OpenXR. Times in ns.
namespace d2vr::slot_schedule {

// The last N samples; percentiles by copy and nth_element (N <= 64, a few per frame).
template<unsigned N> struct Ring {
    std::array<std::int64_t,N> v{};unsigned n{};
    void add(std::int64_t x) noexcept {v[n++%N]=x;}
    unsigned size() const noexcept {return std::min(n,N);}
    void clear() noexcept {n=0;}
    std::int64_t back(unsigned i=0) const noexcept {return v[(n-1-i)%N];}   // i-th newest; size() > i
    std::int64_t pct(int p) const noexcept {   // 0: empty
        const unsigned s=size();if(!s) return 0;
        auto c=v;const unsigned k=std::min(s-1,static_cast<unsigned>(static_cast<std::int64_t>(s-1)*std::clamp(p,0,100)/100));
        std::nth_element(c.begin(),c.begin()+k,c.begin()+s);return c[k];
    }
};

// The forecast of when a frame located now will be finished: rule 7, learned from the last frames, nothing tuned to a headset.
struct Forecast {
    Ring<8> interval;   // Present start to Present start
    Ring<32> lag;       // the frame's images finished on the GPU - its Present start
    Ring<64> miss;      // actual finished - forecast finished (without the guard)
    int guard_pct{95};
    std::uint64_t stall_misses{};
    // v1698 (lab 72 Hz truth): a frame finished more than a period after its forecast was held up by a stall (the runtime's End, a hitch),
    // which no guard (at most one period) covers; learning it pinned the guard at a full period for seconds and every frame was reserved a
    // slot too far out (real and generated frames 8 deg off while turning). Such samples are counted, not learned.
    void note_miss(std::int64_t x,std::int64_t period) noexcept {if(period>0 && x>period) {++stall_misses;return;}miss.add(x);}
    void reset() noexcept {interval.clear();lag.clear();miss.clear();}
    // The median of the last 8; a slowdown is followed in two frames (both newest slower: the smaller of them), a single hitch is ignored.
    std::int64_t frame_interval() const noexcept {
        if(!interval.size()) return 0;
        const std::int64_t m=interval.pct(50);
        if(interval.size()>=2 && interval.back(0)>m && interval.back(1)>m) return std::min(interval.back(0),interval.back(1));
        return m;
    }
    std::int64_t gpu_lag() const noexcept {return lag.pct(90);}
    // Between 1 ms and one period; half a period until 8 frames are known.
    std::int64_t guard(std::int64_t period) const noexcept {
        if(miss.size()<8) return period/2;
        return std::clamp<std::int64_t>(miss.pct(guard_pct),1'000'000,std::max<std::int64_t>(period,1'000'000));
    }
    // Finished time of a frame located at `now` and submitted `depth` Presents later (no guard). The game: 2 (located, rendered in the next interval,
    // submitted at the Present after); measured per frame by the caller, never assumed.
    std::int64_t ready(std::int64_t now,int depth=2) const noexcept {return now+depth*frame_interval()+gpu_lag();}
};

// The runtime's slot grid, from the frame thread's last xrWaitFrame: a slot is named by its display time. `open_off`: when the runtime opens a slot
// (its xrWaitFrame returns), relative to its display time (SlotOpening, negative); the frame thread takes a frame up to `cutoff_pct` of a period later.
// The display's refresh period from what xrWaitFrame reports (2026-12-08, headset v1683 on SteamVR: predictedDisplayPeriod is not the
// refresh period but how far this one frame is throttled: 8.33 and 16.67 ms on alternate frames at 120 Hz, up to 41.7 ms).
// Display times lie on a lattice d = d0 + k*T0. T0: the shortest reported period (a longer one is a throttle, a whole multiple);
// a new rate (the user switching it) only after `confirm` frames in a row report the same shorter-or-different non-multiple.
// Then each display step is rounded to whole periods m and T0 follows step/m (phase-locked, 1/32 gain), so a drifting clock stays on the grid.
struct RefreshClock {
    std::int64_t period{},last_display{},candidate{};int run{};int confirm{16};
    static bool multiple(std::int64_t p,std::int64_t base) noexcept {   // p is about m*base, m >= 2
        for(std::int64_t m=2;m<=8;++m) if(std::llabs(p-m*base)*25<=base) return true;
        return false;}
    std::int64_t update(std::int64_t display,std::int64_t reported) noexcept {
        if(reported>0) {
            if(!period) period=reported;
            else if(std::llabs(reported-period)*25<=period) {run=0;candidate=0;}   // the same rate (rounding)
            else if(reported<period || !multiple(reported,period)) {   // shorter, or not a throttle of the current rate: a rate change if it persists
                if(candidate && std::llabs(reported-candidate)*50<=candidate) ++run;else {candidate=reported;run=1;}
                if(reported<period && multiple(period,reported)) run=confirm;   // the current one was itself a throttle of this rate: at once
                if(run>=confirm) {period=candidate;run=0;candidate=0;last_display=0;}
            } else {run=0;candidate=0;}   // a throttled frame: same refresh
        }
        if(period && last_display && display>last_display) {   // phase lock on the display lattice
            const std::int64_t step=display-last_display,m=(step+period/2)/period;
            if(m>=1 && m<=16 && std::llabs(step-m*period)*10<=period) period+=(step/m-period)/32;
        }
        if(display) last_display=display;
        return period;
    }
};

struct Grid {
    std::int64_t display{},period{},open_off{};int cutoff_pct{50};
    bool known() const noexcept {return period>0 && display!=0;}
    // The slot that holds display time t: the grid point within half a period (display times drift 0.1 ms off the grid).
    std::int64_t snap(std::int64_t t) const noexcept {
        const std::int64_t d=t-display;const std::int64_t k=(d>=0?d+period/2:d-period/2+1)/period;return display+k*period;
    }
    std::int64_t opens(std::int64_t slot) const noexcept {return slot+open_off;}
    std::int64_t closes(std::int64_t slot) const noexcept {return slot+open_off+period*cutoff_pct/100;}
    // The first slot that closes at or after `ready` and lies after `after` (0: none).
    std::int64_t first_slot(std::int64_t ready,std::int64_t after) const noexcept {
        std::int64_t s=snap(ready-open_off-period*cutoff_pct/100);
        while(closes(s)<ready) s+=period;
        if(after) while(s<after+period/2) s+=period;
        return s;
    }
};

// Rule 2: the slot for the frame located now. `previous`: the last reservation (0: none).
inline std::int64_t reserve(const Forecast& f,const Grid& g,std::int64_t now,std::int64_t previous,int depth=2) noexcept {
    return g.first_slot(f.ready(now,depth)+f.guard(g.period),previous);
}

// Step 3: faster than the display, the Present sleeps the excess: the frame would be finished more than a period plus the guard before its slot closes.
inline std::int64_t present_sleep(const Forecast& f,const Grid& g,std::int64_t now,std::int64_t slot) noexcept {
    if(!slot || !g.known()) return 0;
    const std::int64_t spare=g.closes(slot)-(now+f.gpu_lag())-(g.period+f.guard(g.period));
    return std::max<std::int64_t>(spare,0);
}

// Rule 4: the slots between two reservations get generated frames, at most `max_gen` (then the last one shown repeats). Returns the count written.
constexpr int kMaxGen=11;   // = kPools-1 (game_xr.hpp). // V1704 (lab v1702 trace: 129 of 132 freezes were slots with no generated frame planned; game frames to 90 ms = 8 slots at 90 Hz): 7 = the 8 stores less the shown one. // headset v1680: 30 fps at 120 Hz leaves 3 slots between real frames; v1696 (headset v1695: 'G G G H' = 7 % of gaps, dips to ~25 fps): 5, with the v1694 stores
inline int plan(std::int64_t slot,std::int64_t next,std::int64_t period,std::int64_t (&out)[kMaxGen],int max_gen=kMaxGen) noexcept {
    if(period<=0 || next<=slot) return 0;
    const std::int64_t between=(next-slot+period/2)/period-1;int n=0;
    for(std::int64_t i=1;i<=between && n<std::min(max_gen,kMaxGen);++i) out[n++]=slot+i*period;
    return n;
}

// One posted frame (real or generated) as the frame thread sees it.
struct Posted {
    std::int64_t slot{};      // its display time
    std::uint64_t seq{};      // posting order, 1..
    std::int64_t ready_at{};  // when its images were finished (0: not yet); the frame thread reads its device fence for this
    std::uint32_t chains{};   // the swapchains it holds an image of (bit per chain)
    int rank{};               // same slot: the higher is shown (real re-placed 2 > real 1 > generated 0)
    bool real{};
};

// Rule 3 and the slot loop's pick: of the finished frames whose slot is not after this one and is after the last shown frame's slot (0: none shown),
// the latest slot; the same slot: the higher rank, then the newer. Returns its index or -1 (show the last one again: a hole).
template<class C> int pick(const C& ring,int count,std::int64_t slot,std::int64_t period,std::int64_t now,std::int64_t shown_slot) noexcept {
    int best=-1;
    for(int i=0;i<count;++i) {
        const Posted& p=ring[i];
        if(!p.ready_at || p.ready_at>now || p.slot>slot+period/2 || (shown_slot && p.slot<=shown_slot+period/2)) continue;
        if(best<0) {best=i;continue;}
        const Posted& b=ring[best];
        if(p.slot>b.slot+period/2 || (std::llabs(p.slot-b.slot)<=period/2 && (p.rank>b.rank || (p.rank==b.rank && p.seq>b.seq)))) best=i;
    }
    return best;
}
// Should the frame thread keep waiting in this slot? A frame reserved for it is posted but not finished, and the cutoff has not passed.
template<class C> bool wait_for_reserved(const C& ring,int count,std::int64_t slot,std::int64_t period,std::int64_t now,std::int64_t cutoff) noexcept {
    if(now>=cutoff) return false;
    for(int i=0;i<count;++i) {const Posted& p=ring[i];if(std::llabs(p.slot-slot)<=period/2 && (!p.ready_at || p.ready_at>now)) return true;}
    return false;
}

// The chain rule: an image held by a frame that is not shown may be released, unseen, only when this End does not show that chain (OpenXR shows a
// chain's last released image). `shown_chains`: the chains of the frame this End submits.
constexpr bool release_unseen(std::uint32_t chains,std::uint32_t shown_chains) noexcept {return (chains&shown_chains)==0;}
// May the Present draw into a chain now? Only one image per chain may be waited and not released (OpenXR call order).
constexpr bool chain_free(std::uint32_t held_chains,std::uint32_t chain_bits) noexcept {return (held_chains&chain_bits)==0;}
// A generated frame takes any free pool pair: a game ahead of its slots still holds the last gap's frame in one (replay: fixed pairs per gap index
// skipped 600 generated frames of 3700 at 120 Hz). -1: none free, the slot repeats (counted).
constexpr int free_pool(bool held0,bool held1) noexcept {return !held0?0:!held1?1:-1;}
inline int free_pool(const bool* held,int n) noexcept {for(int i=0;i<n;++i) if(!held[i]) return i;return -1;}   // any count of pools (the game: 3)

// Reservations by frame number, so the Present that submits a frame finds the slot it was located for.
struct Table {
    struct E {std::uint64_t frame{};std::int64_t slot{},forecast{};};
    std::array<E,8> e{};
    void put(std::uint64_t frame,std::int64_t slot,std::int64_t forecast) noexcept {e[frame%e.size()]={frame,slot,forecast};}
    const E* get(std::uint64_t frame) const noexcept {const E& x=e[frame%e.size()];return x.frame==frame && x.slot?&x:nullptr;}
    void clear() noexcept {e={};}
};

// What the status block slots{} reports.
struct Counters {
    std::uint64_t slots{},real_shown{},on_time{},late{},dropped{},generated_shown{},holes{},pool_skips{},present_sleeps{},reserved{};
};
}
