#pragma once
// v1649 (H1): one WeaponSdfGrid per held weapon composition (weapon_parts.hpp ComposedWeapon::tight, the pointer is the key: a new shared buffer = a
// new composition), built on a background thread. get() returns the grid once it is ready, else null (the caller keeps the station solid); it never
// blocks. Render thread only.
#include "weapon_parts.hpp"
#include "weapon_sdf.hpp"
#include <memory>
#include <thread>

namespace d2vr {
inline std::vector<SdfBox> sdf_boxes_of(const TightBoxes& t) {
    std::vector<SdfBox> out;out.reserve(t.size());
    for(const auto& b:t) out.push_back({b.centre,{b.axes[0],b.axes[1],b.axes[2]},b.half});
    return out;
}
class WeaponSdfCache {
public:
    // tight: ComposedWeapon::tight of this side's weapon (null: nothing). Returns the ready grid or null.
    std::shared_ptr<const WeaponSdfGrid> get(unsigned side,const std::shared_ptr<const TightBoxes>& tight) {
        if(side>1) return nullptr;
        Slot& s=slot_[side];
        if(!tight || tight->empty()) {s=Slot{};return nullptr;}
        if(s.key!=tight) {
            s.key=tight;s.grid=std::make_shared<WeaponSdfGrid>();++builds_;
            auto g=s.grid;auto keep=tight;
            std::thread([g,keep]() {try {g->build(sdf_boxes_of(*keep));} catch(...) {}}).detach();
        }
        return s.grid && s.grid->is_ready()?s.grid:nullptr;
    }
    std::uint64_t builds() const {return builds_;}
private:
    struct Slot {std::shared_ptr<const TightBoxes> key;std::shared_ptr<WeaponSdfGrid> grid;};
    Slot slot_[2];std::uint64_t builds_{};
};
}  // namespace d2vr
