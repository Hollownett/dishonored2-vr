#pragma once
// Track T item B: the left hand's aim pose for the mine / spring razor placement ray and the grenade throw-preview sensor.
// Pure: a pose with a freshness window, and a scoped value swap over raw float3 fields (write the hand's values, run the native
// sensor, restore exactly what was there). The native hooks live in native_gadget_aim.hpp.
#include "tracked_pose.hpp"
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <optional>

namespace d2vr {
struct GadgetAimPose {
    std::array<float,3> origin{},forward{};
    std::uint64_t tick{};
    bool trigger{};   // the left trigger was held when this pose was published (the throw preview re-aims only then; placement does not need it)
    bool placement_valid{};
    std::array<float,3> place_origin{},place_dir{};float place_length{}; // the mine placement ray when set (place_length > 0): out of the palm
    bool throw_free_z{};   // Task 7: a throw override: the ThrowHit sensor gets the direction's z too (it is otherwise horizontal)
    bool place_eye_line{};std::array<float,3> place_at{};   // 2026-11-28: a thrown mine's ray runs on the line from the engine's eye through place_at
    bool valid() const noexcept {
        for(unsigned i=0;i<3;++i) if(!std::isfinite(origin[i]) || !std::isfinite(forward[i])) return false;
        const float n=forward[0]*forward[0]+forward[1]*forward[1]+forward[2]*forward[2];
        return n>.98f && n<1.02f;
    }
};
inline constexpr std::uint64_t gadget_aim_fresh_ms=100;
// The palm placement ray starts this far behind the palm (a hand pressed a little into a wall still finds its face) and reaches this far.
// v779 (user, headset v778: "make placing a mine a bit easier, more forgiving"): 50 cm in front of the palm (was 25).
inline constexpr double mine_palm_back_m=.10,mine_palm_reach_m=.60;
// The placement ray out of the palm of `side` (0 left, 1 right) whose grip frame is `hand`. v776 (headset v775: a mine could never be placed with the right
// hand): the frame's left axis points out of the back of the left hand and out of the right palm (selection_policy.hpp palm_probe: the palm faces -left on
// side 0 and +left on side 1), so the ray's sign follows the hand that holds the mine.
inline void gadget_palm_ray(GadgetAimPose& pose,unsigned side,const WorldTrackedPose& hand) noexcept {
    const Vec3 palm=side&1u?hand.basis[1]:hand.basis[1]*-1.,from=hand.position-palm*mine_palm_back_m;
    pose.place_origin={static_cast<float>(from.x),static_cast<float>(from.y),static_cast<float>(from.z)};
    pose.place_dir={static_cast<float>(palm.x),static_cast<float>(palm.y),static_cast<float>(palm.z)};
    pose.place_length=static_cast<float>(mine_palm_reach_m);
}
// Task 7 (user: "mine throw should attach mine"): a mine let go with a moving hand is placed by the engine along the throw. For 250 ms the
// placement sensor (and the ThrowHit sensor, with its z) takes the hand's position and the hand's velocity direction (pitch held to +-85 deg,
// like blink_aim_axis_from_hand) instead of the palm ray.
// 2026-11-27: held up to 1.5 s (the probe clears it as soon as the mine is used): the 250 ms aim could lapse before the game set the mine down.
inline constexpr std::uint64_t throw_override_ms=1500;
inline constexpr double throw_place_reach_m=6.0,throw_override_max_pitch_deg=85;
struct ThrowAimOverride {
    std::array<float,3> origin{},dir{};std::uint64_t until_ms{};
    bool hit_set{};std::array<float,3> hit_origin{},hit_dir{};   // v1515: the ThrowHit sensor's own ray (from the throwing hand at the landing), else origin/dir
    bool eye_line{};std::array<float,3> at{};   // 2026-11-28: the placement ray on the eye -> at line (throw_eye_line), whatever start the sensor reads
    bool active(std::uint64_t now) const noexcept {return until_ms && now<until_ms && now+throw_override_ms>=until_ms;}
};
// 2026-11-27: the placement ray follows the throw's ARC, not its first direction: the chord from the hand to where the arc has come down half a
// metre (or 0.6 s), with the throw's launch speed (the grenades' gain 1.5 on the hand's speed), gravity 9.81. A level throw at 3 m/s aims about
// 30 deg down at the floor ~1.6 m ahead, where a straight ray along the hand's motion met nothing.
inline std::array<double,3> throw_arc_chord(const std::array<double,3>& velocity,double gain=1.5) noexcept {
    const double vx=velocity[0]*gain,vy=velocity[1]*gain,vz=velocity[2]*gain;
    double t=.6;
    for(double s=.02;s<=.6;s+=.02) if(vz*s-4.905*s*s<=-.5) {t=s;break;}
    return {vx*t,vy*t,vz*t-4.905*t*t};
}
inline std::optional<ThrowAimOverride> make_throw_override(const std::array<float,3>& origin,const std::array<double,3>& velocity,std::uint64_t now) noexcept {
    for(unsigned i=0;i<3;++i) if(!std::isfinite(origin[i]) || !std::isfinite(velocity[i])) return {};
    if(std::sqrt(velocity[0]*velocity[0]+velocity[1]*velocity[1]+velocity[2]*velocity[2])<1e-6) return {};
    const auto chord=throw_arc_chord(velocity);
    const double n=std::sqrt(chord[0]*chord[0]+chord[1]*chord[1]+chord[2]*chord[2]);
    if(!(n>1e-6)) return {};
    double d[3]{chord[0]/n,chord[1]/n,chord[2]/n};
    const double limit=std::sin(throw_override_max_pitch_deg*3.14159265358979323846/180.);
    if(std::fabs(d[2])>limit) {
        const double xy=std::hypot(d[0],d[1]);
        if(xy<1e-6) return {};
        const double scale=std::sqrt(1-limit*limit)/xy;
        d[0]*=scale;d[1]*=scale;d[2]=d[2]<0?-limit:limit;
    }
    ThrowAimOverride o;o.origin=origin;o.dir={static_cast<float>(d[0]),static_cast<float>(d[1]),static_cast<float>(d[2])};o.until_ms=now+throw_override_ms;
    return o;
}
// The pose the sensors see while the override is active: a fresh placement ray along the throw, the trigger held, ThrowHit free in z.
inline GadgetAimPose throw_override_pose(const ThrowAimOverride& o,std::uint64_t now) noexcept {
    GadgetAimPose p;p.origin=p.place_origin=o.origin;p.forward=p.place_dir=o.dir;p.place_length=static_cast<float>(throw_place_reach_m);
    if(o.hit_set) {p.origin=o.hit_origin;p.forward=o.hit_dir;}
    p.place_eye_line=o.eye_line;p.place_at=o.at;
    p.placement_valid=p.trigger=p.throw_free_z=true;p.tick=now;return p;
}
// 2026-11-28 (user, DOTO headset v145820: "my latest mine throw put the mine pretty far from its intended position"): when the Hook Mine spawned,
// the sensor's hit lay on the landing's plane 0.4-2.2 m off it, our direction from another start (inferred: the engine's eye). On the eye ->
// landing line, either start meets the landing. `eye`: the start field's live value (the engine's) in the hook.
inline void throw_eye_line(GadgetAimPose& pose,const std::array<float,3>& eye) noexcept {
    if(!pose.place_eye_line) return;
    const float d[3]{pose.place_at[0]-eye[0],pose.place_at[1]-eye[1],pose.place_at[2]-eye[2]};
    const float l=std::sqrt(d[0]*d[0]+d[1]*d[1]+d[2]*d[2]);
    if(!std::isfinite(l) || !(l>.05f) || !(l<static_cast<float>(throw_place_reach_m))) return;   // keeps the caller's ray
    for(unsigned i=0;i<3;++i) {pose.place_dir[i]=d[i]/l;pose.place_origin[i]=pose.place_at[i]-pose.place_dir[i]*.15f;}
    pose.place_length=l+.3f;   // the eye's own ray reaches the landing too
}
// Placement follows a valid palm without the trigger; ThrowHit runs even when idle and still needs the trigger.
inline bool gadget_aim_wanted(const GadgetAimPose& pose,bool placement) noexcept {return placement?pose.placement_valid:pose.trigger;}
inline bool gadget_aim_fresh(const GadgetAimPose& pose,std::uint64_t now) noexcept {return pose.tick && now>=pose.tick && now-pose.tick<=gadget_aim_fresh_ms && pose.valid();}

// Overwrites up to three float3 fields (null = skipped) and puts them back on destruction. `xy_only` fields (the throw-hit sensor builds a
// horizontal direction from x,y only) take the hand's x,y and keep their own z.
class FieldSwap {
    struct Slot {float* at{};float saved[3]{};float written[3]{};bool xy_only{};};
    std::array<Slot,3> slots_{};unsigned count_{},skipped_{};
public:
    FieldSwap() = default;
    FieldSwap(const FieldSwap&) = delete;FieldSwap& operator=(const FieldSwap&) = delete;
    void put(float* at,const std::array<float,3>& value,bool xy_only=false) noexcept {
        if(!at || count_>=slots_.size()) return;
        auto& s=slots_[count_++];s.at=at;s.xy_only=xy_only;std::memcpy(s.saved,at,12);
        at[0]=value[0];at[1]=value[1];if(!xy_only) at[2]=value[2];
        std::memcpy(s.written,at,12);
    }
    // Puts a field back only when it still holds exactly what put() wrote: if the engine wrote the field during the native call, that
    // write is kept (and counted in skipped()). An xy_only field only ever owned x,y; its z is never touched.
    void restore() noexcept {
        for(unsigned i=0;i<count_;++i) {
            auto& s=slots_[i];const std::size_t bytes=s.xy_only?8:12;
            if(std::memcmp(s.at,s.written,bytes)==0) std::memcpy(s.at,s.saved,bytes);else ++skipped_;
        }
        count_=0;
    }
    unsigned size() const noexcept {return count_;}
    unsigned skipped() const noexcept {return skipped_;}
    ~FieldSwap() {restore();}
};
} // namespace d2vr
