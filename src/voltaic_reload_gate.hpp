#pragma once
#include <array>
#include <cstdint>
// DOTO (user, DOTO v145951: "the Voltaic flickers on the right or left hand right after I reload a checkpoint"). The forearm Voltaic is drawn on
// the drawn forearm only while the engine's own frame of the gun agrees (0.3 m / 29 deg); otherwise on the hand joint. After a load the engine
// gun is a new entity still binding (status voltaic_place.exact_refused, native_place.n[5]), so that test passed and failed frame by frame and the
// gun alternated forearm / hand. The side now holds: a new entity starts on the forearm (reload_resets), and a failing test only moves the gun to
// the hand after `hold` consecutive failures (a gun the engine truly keeps elsewhere still goes there). Render thread. build/no-voltaic-reload-latch = the old per-frame test.
struct VoltaicReloadGate {
    static constexpr unsigned hold=30;
    struct Side {std::uintptr_t ent{};bool exact{};unsigned fails{};};
    std::array<Side,2> side{};std::uint64_t resets{},kept{};bool latch{true};
    // agrees: this frame's engine-vs-forearm test. Returns true = draw on the forearm. *reset set when the entity changed (caller drops stale caches).
    bool decide(unsigned hand,std::uintptr_t ent,bool agrees,bool* reset=nullptr) noexcept {
        if(!latch) return agrees;
        Side& s=side[hand&1u];
        if(reset) *reset=false;
        if(s.ent!=ent) {if(s.ent) {++resets;if(reset) *reset=true;}s.ent=ent;s.exact=true;s.fails=0;}
        if(agrees) {s.exact=true;s.fails=0;return true;}
        if(s.exact && ++s.fails<=hold) {++kept;return true;}
        s.exact=false;return false;
    }
};
