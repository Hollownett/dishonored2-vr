#pragma once
// 2026-11-29 (spacewarp locomotion; truth runs, DOTO sim: walking straight at a steady speed, the play space's step per real frame read
// 3.6 / 6.0 / 9.0 cm, so the generated frames' "newest step" put the world up to 14 px off). The engine's time manager
// (idGameTimeManager at game+0x2e7428; AdvanceFrame 0x59990, in DOTO 0x5a790 with identical code) advances the GAME clock once a frame by
// n = floor((GLOBAL - GAME) * 120 + 0.5) whole ticks of 1/120 s (n at +0x198, at most 12; GAME's dt +0xc8 = n / 120; GAME +0xb8 =
// previous + dt), and the frame's world (the player, so the camera; NPCs; animation) is the state at GAME. GLOBAL (+0x68) is the real
// time the frame was sampled at, so GLOBAL - GAME is how far the frame's world is behind the smooth timeline (within half a tick).
// At 90 Hz the tick counts run 1,2,1 and at 45 Hz 3,2,3: the world's steps are uneven by a whole tick (3.6 cm at a 4.3 m/s walk) while
// its speed per GAME second is steady. Clocks: k = REAL, GLOBAL, GAME, WORLD, UNBENT at 0x08 + 0x50 k (previous, then current at +0x10,
// scale pair at +0x18 / +0x1c, dt at +0x20). A slowed clock (the power wheel's bent time, Bend Time) is not valid here: its world runs
// at another rate than the display.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
namespace d2vr {
struct GameClock {double game{},global{};int ticks{-1};bool valid{};};
// read(address, out, size) -> bool; image_base: the game's image
template<class Read> GameClock read_game_clock(std::uintptr_t image_base,Read&& read) noexcept {
    GameClock c{};std::uintptr_t game{};
    if(!image_base || !read(image_base+0x39a5290,&game,sizeof game) || !game) return c;
    // one read of the block GLOBAL current (+0x68) .. the tick count (+0x198): field offsets below are from +0x68
    unsigned char b[0x134]{};
    if(!read(game+0x2e7428+0x68,b,sizeof b)) return c;
    const auto f64=[&](unsigned o) {double v;std::memcpy(&v,b+o,sizeof v);return v;};
    const auto f32=[&](unsigned o) {float v;std::memcpy(&v,b+o,sizeof v);return v;};
    const double global=f64(0x00),now=f64(0x50);   // GLOBAL +0x68, GAME +0xb8
    const float global_scale=f32(0x0c),game_scale=f32(0x58),world_scale=f32(0xa8),unbent_scale=f32(0xf8);   // +0x74, +0xc0, +0x110, +0x160
    int ticks;std::memcpy(&ticks,b+0x130,sizeof ticks);   // +0x198
    const auto one=[](float s) {return std::isfinite(s) && std::abs(s-1.f)<1e-3f;};
    c.game=now;c.global=global;c.ticks=ticks;
    c.valid=std::isfinite(now) && std::isfinite(global) && ticks>=0 && ticks<=12 && std::abs(global-now)<.5 &&
        one(global_scale) && one(game_scale) && std::isfinite(world_scale) && std::isfinite(unbent_scale) && one(std::max(world_scale,unbent_scale));
    return c;
}
// The game time a frame's world advances to reach the display `lead` seconds after that frame: the smooth timeline (production:
// the generated slot shows the world at the real time of its display), or the whole ticks the next real frame will take (truth runs:
// that frame IS the truth). Seconds from the frame's own GAME time. latency_off: how much later than usual this frame was sampled
// before its display (its display time minus GLOBAL, less the running mean of that; the sim: +-2.4 ms on regular frames), so the
// generated slot lands on the line through all the real frames rather than on this frame's own sampling jitter.
inline double game_clock_ahead(const GameClock& c,double lead,bool whole_ticks,double latency_off=0) noexcept {
    const double smooth=lead+(c.global-c.game)+(whole_ticks?0.:latency_off);
    return std::max(0.,whole_ticks?std::floor(smooth*120+.5)/120:smooth);
}
}
