#pragma once
// The live read behind weapon_parts.hpp (READ ONLY; every access goes through the caller's reader, which is SEH-guarded in the game).
// A weapon entity's equipment component (entity+0x268 list: arkCpntWeaponGun 0x1b53f58 / arkCpntWeaponCrossbow 0x1b9cbf8) keeps its upgrades at
// comp+0x50 (idList<upgrade_t>, 0x28 each: [0] the item, +0x10 the static part entity, +0x18 the part-def entity; src/native_weapon_hands.hpp
// native_upgrades reads the same list for the dual-wield copy). The item's first qword is the upgrade decl; its own name (decl+0x8, the stem of
// the equipmentupgrade .decl, e.g. gun_accuracy_1_corvo) selects the part meshes (weapon_part_data.hpp upgrade_map), and each part entity's frame
// (entity+0x300: origin, then three rows) against the weapon model's frame (model+0x1860, model = entity+0xf0) is where the mesh sits.
// ABI sources: docs/upgrade-attach ABI memory note (AttachUpgrade 0x61a2b0 binds, +0xd4 |= 0x10) and native_weapon_hands.hpp:2327. NOT yet verified live
// in this build (no game running while this was written): the status "weapon_parts" counters say whether the read finds anything.
// FAIL SAFE (v1649): every access goes through `read`, which in the game is read_self = native_readable_range_cached (a committed readable region) under SEH,
// and dxgi_probe wraps it once more in the same range check; every pointer must pass rig::pointer; list sizes are capped; the weapon frame and each part
// frame must be orthonormal, right handed, within 0.5 m of the weapon; an upgrade decl name must read as a plausible identifier. Anything off -> that part
// is skipped; implausible NAMES (wrong decl offset) -> verdict 2 and NO parts at all (the base mesh alone). It never writes.
// WeaponPartsRead::verdict tells the status whether the offsets look right: 0 nothing to judge (no weapon / no upgrades), 1 right, 2 wrong.
#include "game_rig.hpp"
#include "held_copy.hpp"
#include "weapon_parts.hpp"
#include <array>
#include <cctype>
#include <string>

namespace d2vr {

struct WeaponPartsRead {
    unsigned n{};                       // parts placed
    unsigned upgrades{};                // upgrade records seen
    unsigned unmapped{};                // records whose decl name maps to no part mesh (a stat-only upgrade, or a name read that failed)
    unsigned dead{};                    // a mapped part whose entity is gone or whose frame did not read
    bool comp{};                        // an equipment component was found
    bool frame{};                       // the weapon model's frame read
    double scale{1};
    std::string decl;                   // the weapon entity's decl name (lower case; the Emily / Corvo split)
    unsigned names_ok{},names_bad{};    // upgrade decl names that read as identifiers / did not
    unsigned verdict{};                 // 0 nothing to judge, 1 the offsets look right, 2 they look wrong (no parts are placed then)
    std::string first_name;             // the first upgrade decl name read (sanitised, <= 48 chars): one glance tells whether it is a real decl path
};
// a decl name read from memory: lower-case identifier characters only, a letter in it, 3..120 long
inline bool weapon_name_plausible(const std::string& n) noexcept {
    if(n.size()<3 || n.size()>120) return false;
    bool letter=false;
    for(const char c:n) {
        const bool l=(c>='a' && c<='z');
        if(!(l || (c>='0' && c<='9') || c=='_' || c=='/' || c=='.' || c=='-')) return false;
        letter=letter || l;
    }
    return letter;
}

template<class Read> std::string weapon_decl_text(Read& read,std::uintptr_t decl,std::uintptr_t name_at) {
    const auto name=decl?rig::value<std::uintptr_t>(read,decl+name_at):std::nullopt;
    std::array<char,160> text{};
    if(!name || !rig::pointer(*name) || !read(*name,text.data(),text.size()-1)) return {};
    std::string n(text.data());for(auto& c:n) c=static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return n;
}
template<class Read> std::string weapon_entity_decl_name(Read& read,std::uintptr_t entity) {
    const auto decl=rig::value<std::uintptr_t>(read,entity+0x2e8);return decl?weapon_decl_text(read,*decl,0x8)+weapon_decl_text(read,*decl,0x48):std::string{};   // own name + inherit parent's
}

// entity: the drawn weapon's entity (the player's, or the dual-wield copy's). out: the parts' poses in the weapon model frame.
template<class Read,std::size_t N> WeaponPartsRead weapon_parts_read(std::uintptr_t base,Read& read,std::uintptr_t entity,std::array<WeaponPartPlace,N>& out) {
    WeaponPartsRead r{};
    if(!rig::pointer(entity)) return r;
    r.decl=weapon_entity_decl_name(read,entity);
    const auto model=rig::value<std::uintptr_t>(read,entity+0xf0);
    std::array<float,15> mf{};
    if(!model || !rig::pointer(*model) || !read(*model+0x1860,mf.data(),sizeof(mf))) return r;
    const auto weapon=held_copy::from_rows(mf.data(),mf.data()+3);
    r.scale=mf[12];if(!(r.scale>.5 && r.scale<2.) || !held_copy::valid(weapon)) return r;
    r.frame=true;
    if(r.decl.empty() || r.decl.size()>400) {}   // (a decl that did not read is not an error: Emily/Corvo falls back to Corvo's mesh)
    const auto comps=rig::list(read,entity+0x268,4096);if(!comps) return r;
    std::uintptr_t comp=0;
    for(unsigned i=0;i<comps->packed_count && i<64 && !comp;++i) {
        const auto c=rig::value<std::uintptr_t>(read,comps->data+i*8ull);if(!c || !*c) continue;
        if(rig::typed(read,base,*c,0x1b53f58) || rig::typed(read,base,*c,0x1b9cbf8)) comp=*c;
    }
    if(!comp) return r;
    r.comp=true;
    const auto list=rig::list(read,comp+0x50,64);if(!list || list->packed_count>32) return r;
    const auto game=rig::value<std::uintptr_t>(read,base+0x39a5290);
    for(unsigned i=0;i<list->packed_count && i<32;++i) {
        const auto at=list->data+i*0x28ull;
        const auto item=rig::value<std::uintptr_t>(read,at);if(!item || !rig::pointer(*item)) continue;
        const auto decl=rig::value<std::uintptr_t>(read,*item);if(!decl || !rig::pointer(*decl)) continue;
        ++r.upgrades;
        const std::string uname=weapon_decl_text(read,*decl,0x8);
        if(weapon_name_plausible(uname)) {++r.names_ok;if(r.first_name.empty()) r.first_name=uname.substr(uname.size()>48?uname.size()-48:0);} else ++r.names_bad;
        const auto parts=weapon_upgrade_parts(uname);
        if(!parts[0] && !parts[1]) {++r.unmapped;continue;}
        for(unsigned k=0;k<2;++k) {
            if(!parts[k]) continue;
            const auto part=rig::value<std::uintptr_t>(read,at+0x10+8ull*k);if(!part || !rig::pointer(*part)) continue;   // not spawned: no collider
            const auto id=rig::value<std::uint32_t>(read,*part+0xa8);
            const bool alive=game && id && (*id>>16)<0x3fff && rig::value<std::uintptr_t>(read,*game+0x3130b0+(*id>>16)*8ull)==*part;
            std::array<float,12> f{};
            if(!alive || !read(*part+0x300,f.data(),sizeof f)) {++r.dead;continue;}
            const auto pose=held_copy::from_rows(f.data(),f.data()+3);
            if(!held_copy::valid(pose)) {++r.dead;continue;}
            const WorldTrackedPose local=weapon_part_local({weapon.position,weapon.basis},r.scale,{pose.position,pose.basis});
            if(!weapon_part_pose_ok(local)) {++r.dead;continue;}
            if(r.n<N) out[r.n++]={parts[k],local};
        }
    }
    r.verdict=r.upgrades==0?0u:(r.names_bad==0 && r.names_ok>0 && r.dead<=r.n+1)?1u:2u;
    if(r.verdict==2) r.n=0;   // wrong offsets: read nothing, the caller keeps the base mesh
    return r;
}

}  // namespace d2vr
