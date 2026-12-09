#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

// Variable-rate ("adaptive") spacewarp (experimental, knob build/spacewarp-variable, off by default). Half-rate spacewarp holds the game to
// every second display slot while its work exceeds ~0.9 periods. Here the game is never held: the next real frame claims the slot the waiting
// thread opened if it comes before the generated frame went out, and a generated frame is made only when the next real frame is not expected in time.
// The real frames then come at uneven slots, so every displayed frame, real or generated, is moved to the moment it is displayed at: the world by
// the line below, the head and hands by the poses located for that moment (v1576, without it: turns 0.4-0.7 degrees off a smooth turn at 120 deg/s).
// ponytail: one generated frame at most per real one (a game slower than two slots leaves slots empty); make a second if the headset asks for it.
namespace d2vr::spacewarp_variable {
// May the generated frame go out at `now`? due_at = the slot's opening + the grace.
constexpr bool due_now(std::int64_t now,std::int64_t due_at) noexcept {return now>=due_at;}
// The next real frame (ready at `real`) takes the slot unless the generated frame went out before it (at `generated`).
template<class T> constexpr bool real_claims(T real,T generated) noexcept {return real<=generated;}
// How long a real frame may still claim an open slot: a fifth of it at any refresh rate (2.8 ms at 72 Hz, 1.7 ms at 120 Hz), or the knob's.
constexpr std::int64_t grace(std::int64_t period,std::int64_t asked) noexcept {return asked>0?asked:period/5;}
// May a real frame that is here now still take the slot that opened at `open`? Past half of it the compositor may already have let it go.
constexpr bool claims(std::int64_t now,std::int64_t open,std::int64_t period) noexcept {return now-open<period/2;}
// Is the generated frame held back for the grace? Only for a real frame expected within it (1 ms more): otherwise it goes out as soon as it can.
constexpr bool worth_waiting(std::int64_t ready,std::int64_t open,std::int64_t grace_ns) noexcept {return open<=0 || ready<open+grace_ns+1'000'000;}
// A game slower than about two slots leaves slots empty here (one generated frame per real one at most): the half-rate rule serves it better.
constexpr bool fits(bool on,std::int64_t work,std::int64_t period) noexcept {return period<=0 || work*100<period*(on?190:170);}
// Is a generated frame needed for the next slot? `work`: how long the next real frame is expected to take from `now`; the slot opens at `open`.
constexpr bool needed(std::int64_t now,std::int64_t work,std::int64_t open,std::int64_t grace_ns) noexcept {return open<=0 || now+work>open+grace_ns-1'000'000;}
// When the runtime opens a slot, learned from the waits: the earliest a wait came back before its frame's display time over the last waits.
struct SlotOpening {
    std::array<std::int64_t,32> at{};unsigned n{};
    // SteamVR (v1581): the third earliest of the last 32 (one or two early outliers must not make every wait block the render thread)
    std::int64_t open3(std::int64_t display) const noexcept {   // 0: not known yet
        if(n<8) return 0;
        auto copy=at;std::nth_element(copy.begin(),copy.begin()+2,copy.begin()+std::min<unsigned>(n,static_cast<unsigned>(at.size())));
        return display+copy[2];
    }
    // SteamVR waits only for a slot that has not opened: a call aimed at the learned opening never sees an earlier one. Every 8th call is
    // aimed 0.4 ms before it: the wait then either returns at once (it opens earlier than known) or blocks those 0.4 ms.
    std::int64_t aim(std::int64_t opening) const noexcept {return opening+(n%8==0?-400'000:300'000);}
    void add(std::int64_t wait_return,std::int64_t display) noexcept {at[n++%at.size()]=wait_return-display;}
    std::int64_t open(std::int64_t display) const noexcept {   // 0: not known yet
        if(n<8) return 0;
        std::int64_t best=at[0];for(unsigned i=1;i<std::min<unsigned>(n,static_cast<unsigned>(at.size()));++i) best=std::min(best,at[i]);
        return display+best;
    }
};
// The line through the real frames: how long after its content's time (seconds) a frame is usually displayed. off(): this frame's display is that
// much later than usual (its content is older than the line by it), so a displayed frame must show its world that much further on.
// 2026-12-08 (headset v1685 "offset frames"; lab LAB_TRUTH, SteamVR End stalls of 10-60 ms): a stall makes the next frames many periods older
// than usual. The line used to cap off at 1.5 periods and to start again (off 0 for 8 frames) past 3 periods: exactly those frames were shown
// 8-13 degrees behind in a turn. The usual delay (mean) is now kept through such frames (they do not move it) and off is their whole
// deviation, up to 8 periods. A delay that stays (6 frames in a row off the line: pacing changed) or a clock break (a second or more: a load,
// a pause) starts the line again.
struct Line {
    double mean{},off{};unsigned n{},outliers{};int side{};std::uint64_t resets{};
    void reset() noexcept {const auto r=resets;*this={};resets=r;}
    void add(double content,double display,double period) noexcept {
        const double y=display-content;
        if(n && std::abs(y-mean)>1.) reset();
        const bool outlier=n>=8 && std::abs(y-mean)>3*period;
        if(outlier) {const int sd=y>mean?1:-1;if(sd!=side) {side=sd;outliers=0;}}   /* V1704 (lab v1702 trace, frames 8-90 ms): outliers on both sides are an uneven game, not a pacing change; only 6 on the same side restart the line */
        if(outlier && ++outliers>=6) {const auto r=resets+1;reset();resets=r;}
        if(!outlier || !n) {outliers=0;++n;mean+=(y-mean)/std::min(n,64u);}
        off=std::clamp(y-mean,-8*period,8*period);
        if(n<8) off=0;   // not enough frames to know the line
    }
};
}
