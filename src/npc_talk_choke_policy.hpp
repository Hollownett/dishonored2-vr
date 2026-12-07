#pragma once
// v1652 (user, headset v1651: "faced an NPC, pressed Y to talk, the prompt showed GRIP and grip choked him"): the pure decisions.
// Talk is Y whenever the game's offer is Talk (strict receipt OR the raw native descriptor, hand ray OR gaze preview); grip and trigger
// never talk. A choke press needs the game's own choke prompt (HUD offer), or the choke hand at the NPC's neck while the game's choke
// sensor allows it; a Talk offer vetoes the choke unless the hand is at the neck. build/legacy-choke-sensor = the sensor alone offers.
namespace d2vr {
struct ChokeOfferIn {bool hud_offer{},sensor_offer{},running{},talk_offer{},hand_at_neck{},legacy{};};
struct ChokeOfferOut {bool hud{},sensor{};};
inline constexpr ChokeOfferOut choke_offers_allowed(const ChokeOfferIn& in) noexcept {
    if(in.legacy) return {in.hud_offer,in.sensor_offer};
    return {in.hud_offer && (!in.talk_offer || in.hand_at_neck),
            in.sensor_offer && (in.hand_at_neck || in.running)};   // a choke already running keeps its sensor while the hand moves
}
// Y performs Talk when either source of the offer says Talk; the grip and trigger never do.
inline constexpr bool y_talks(bool strict_talk,bool raw_talk,bool preview_talk) noexcept {return strict_talk || raw_talk || preview_talk;}
inline constexpr bool grip_talks() noexcept {return false;}
// The choke hand's palm is within `gap` of the surface of the NPC's neck (bone 3) or head (bone 4) sphere (centre distance minus radius).
inline constexpr bool hand_at_npc_neck(double neck_dist,double neck_radius,double head_dist,double head_radius,double gap=.12) noexcept {
    return (neck_dist>=0 && neck_dist-neck_radius<=gap) || (head_dist>=0 && head_dist-head_radius<=gap);   // NaN / unread (-1) fail both
}
}
