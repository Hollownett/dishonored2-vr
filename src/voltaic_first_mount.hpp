#pragma once
// DOTO: after a checkpoint load the game draws the Voltaic Gun on the left forearm while the left equip pose reads "Empty" and slot 1 holds no
// item, so the pose-name test (GaussGun) never saw it and the gun flickered unowned. The engine's own gun entity (spawn name ply_billie_gaussgun*)
// that is alive, shown and bound to an arm joint then stands for the equipped Voltaic. Never for a named pose (Hook Mine, powers: v1519), never
// during a stow (v1521: Empty is what a holstered gun reads too), never with a slot-1 item.
#include <string_view>
namespace d2vr {
struct VoltaicMountFacts {bool voltaic_build{},knob_on{},slot1_item{},stow{},gun_entity{},alive{},shown{},bound{};std::string_view pose;};
inline bool voltaic_first_mount(const VoltaicMountFacts& f) noexcept {
    return f.voltaic_build && f.knob_on && !f.slot1_item && !f.stow && (f.pose.empty() || f.pose=="Empty") && f.gun_entity && f.alive && f.shown && f.bound;
}
inline bool is_voltaic_spawn_name(std::string_view n) noexcept {return n.substr(0,18)=="ply_billie_gaussgu" && n.size()>=19 && n[18]=='n';}
}
