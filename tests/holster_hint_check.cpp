// Host check of src/holster_hint.hpp (2026-11-27: a pouch glyph at the body place a hand can use).
// cl /nologo /std:c++17 /EHsc /W4 /WX /I. tests\holster_hint_check.cpp && holster_hint_check.exe
#include "src/holster_hint.hpp"
#include <cstdio>

using namespace d2vr;
static int failures=0;
#define EXPECT(c) do{if(!(c)){std::printf("FAIL %s:%d %s\n",__FILE__,__LINE__,#c);++failures;}}while(0)

int main() {
    {   // v1548: the empty hand's pocket hint waits until the hand settles in the pocket (user: "the Heart icon sometimes appears by itself")
        using holster_hint::Settle;const std::optional<Vec3> c=Vec3{0,0,1.4};
        Settle pass;bool any=false;   // swinging through the pocket at 1.5 m/s: never
        for(int k=0;k<40;++k) any=pass.update(Vec3{-.3+.015*k,0,1.4},c,.13,1000+10*k) || any;
        EXPECT(!any);
        Settle rest;bool early=false,late=false;   // resting 8 cm from the centre: after the dwell, not before
        for(int k=0;k<30;++k) {const bool on=rest.update(Vec3{.08,0,1.4},c,.13,2000+10*k);if(k*10<150) early=early || on;else late=on;}
        EXPECT(!early);EXPECT(late);
        Settle hover;bool far=false;   // resting 20 cm away (inside the old 29 cm approach ring): never
        for(int k=0;k<40;++k) far=hover.update(Vec3{.2,0,1.4},c,.13,3000+10*k) || far;
        EXPECT(!far);
        EXPECT(!rest.update(Vec3{.5,0,1.4},c,.13,2300) && !rest.update(Vec3{.08,0,1.4},c,.13,2310));   // leaving resets the dwell
    }
    BodyFrames f{};f.pelvis={0,0,1};f.pelvis_forward={1,0,0};f.pelvis_left={0,1,0};f.pelvis_valid=true;
    f.chest={0,0,1.4};f.chest_forward={1,0,0};f.chest_left={0,1,0};f.chest_valid=true;
    HolsterRig rig;const HolsterConfig cfg;
    const auto centre=[&](HolsterPlace p){return rig.centre(p,f);};
    const auto radius=[&](HolsterPlace p){return cfg.places[static_cast<std::size_t>(p)].radius;};
    const auto for_kind=[&](HeldKind k,bool pouch_item=true){return [=](HolsterPlace p){return holster_hint::usable(k,p,true,true,true,pouch_item);};};
    const Vec3 hip_l=*centre(HolsterPlace::hip_left),pouch_l=*centre(HolsterPlace::pouch_left);
    {   // gun: only the left hip; inside = full strength, approach = faint, far = nothing (v1788: general approach ring)
        const auto in=holster_hint::pick(hip_l+Vec3{0,0,.05},centre,radius,for_kind(HeldKind::gun));
        EXPECT(in && in->place==HolsterPlace::hip_left && in->inside && in->strength==1.f);
        const auto edge=holster_hint::pick(hip_l+Vec3{.16,0,0},centre,radius,for_kind(HeldKind::gun));   // just inside the 0.17 m place
        EXPECT(edge && edge->place==HolsterPlace::hip_left && edge->inside && edge->strength==1.f);
        const auto near=holster_hint::pick(hip_l+Vec3{.25,0,0},centre,radius,for_kind(HeldKind::gun));   // .25 m: between .17 and .374
        EXPECT(near && near->place==HolsterPlace::hip_left && !near->inside && near->strength>.35f && near->strength<.7f);
        EXPECT(!holster_hint::pick(hip_l+Vec3{.5,0,0},centre,radius,for_kind(HeldKind::gun)));
        EXPECT(!holster_hint::pick(*centre(HolsterPlace::hip_right),centre,radius,for_kind(HeldKind::gun)));
        const auto right=[](HolsterPlace p){return holster_hint::usable(HeldKind::gun,p,true,true,true,true,1);};   // a right-hand gun: the right hip
        const auto r=holster_hint::pick(*centre(HolsterPlace::hip_right),centre,radius,right);
        EXPECT(r && r->place==HolsterPlace::hip_right && r->inside);
        EXPECT(!holster_hint::pick(hip_l,centre,radius,right));
        EXPECT(!holster_hint::usable(HeldKind::gun,HolsterPlace::hip_left,true,true,true,true,2));   // its hip already carries a gun
    }
    {   // Pouch, Heart and hip places all keep the general approach ring; hip and pouch share the same band.
        const auto pouch_approach=holster_hint::pick(pouch_l+Vec3{.20,0,0},centre,radius,for_kind(HeldKind::gadget));
        EXPECT(pouch_approach && pouch_approach->place==HolsterPlace::pouch_left && !pouch_approach->inside &&
               pouch_approach->strength>.35f && pouch_approach->strength<.7f);
        const auto heart_approach=holster_hint::pick(*centre(HolsterPlace::heart_pocket)+Vec3{.20,0,0},centre,radius,for_kind(HeldKind::heart));
        EXPECT(heart_approach && heart_approach->place==HolsterPlace::heart_pocket && !heart_approach->inside);
        const auto gadget_hip_approach=holster_hint::pick(hip_l+Vec3{-.25,0,0},centre,radius,for_kind(HeldKind::gadget));   // behind the hip, outside the pouch ring
        EXPECT(gadget_hip_approach && gadget_hip_approach->place==HolsterPlace::hip_left && !gadget_hip_approach->inside);
        const auto gadget_hip_inside=holster_hint::pick(hip_l+Vec3{0,0,.05},centre,radius,for_kind(HeldKind::gadget));
        EXPECT(gadget_hip_inside && gadget_hip_inside->place==HolsterPlace::hip_left && gadget_hip_inside->inside);
        const auto hb=holster_hint::hint_place_band(HolsterPlace::hip_left),pb=holster_hint::hint_place_band(HolsterPlace::pouch_left);
        EXPECT(hb.min_drop==pb.min_drop && hb.max_drop==pb.max_drop && hb.max_horizontal==pb.max_horizontal &&
               hb.max_hand==pb.max_hand && hb.max_vertical==pb.max_vertical &&
               hb.max_hand_inside==pb.max_hand_inside && hb.max_vertical_inside==pb.max_vertical_inside);   // no hip special guard
    }
    {   // a mine in the hand at the pouch: the pouch (nearest), not the hip
        const auto h=holster_hint::pick(pouch_l,centre,radius,for_kind(HeldKind::gadget));
        EXPECT(h && h->place==HolsterPlace::pouch_left && h->inside);
        EXPECT(!holster_hint::pick(pouch_l,centre,radius,[](HolsterPlace p){return holster_hint::usable(HeldKind::gadget,p,false,true,true,true);}));   // stow off
    }
    {   // v1789: empty-hand loaded-hip draw hint uses the Heart-style Settle gate; gun-in-hand stow is not settle-gated
        using holster_hint::Settle;
        Settle hip_settle;bool early=false,late=false;
        for(int k=0;k<30;++k) {const bool on=hip_settle.update(hip_l+Vec3{.05,0,0},hip_l,.17,4000+10*k);if(k*10<150) early=early||on;else late=late||on;}
        EXPECT(!early);EXPECT(late);
        EXPECT(holster_hint::empty_hip_draw_ready(true,true));
        EXPECT(!holster_hint::empty_hip_draw_ready(false,true));   // hip is not loaded
        EXPECT(!holster_hint::empty_hip_draw_ready(true,false));   // hand not settled
        const auto hip_only=[&](bool settled){return [&,settled](HolsterPlace p){return p==HolsterPlace::hip_left && holster_hint::empty_hip_draw_ready(true,settled);};};
        const auto settled_hint=holster_hint::pick(hip_l+Vec3{.05,0,0},centre,radius,hip_only(true));
        EXPECT(settled_hint && settled_hint->place==HolsterPlace::hip_left && settled_hint->inside);
        EXPECT(!holster_hint::pick(hip_l+Vec3{.05,0,0},centre,radius,hip_only(false)));   // resting/approaching empty hand: no hip hint
        const auto gun_in_hand=holster_hint::pick(hip_l+Vec3{.25,0,0},centre,radius,for_kind(HeldKind::gun));
        EXPECT(gun_in_hand && gun_in_hand->place==HolsterPlace::hip_left && !gun_in_hand->inside);   // stow cue still approach
    }
    {   // empty hand: a pouch only when it has something to give; swords never get a hint
        EXPECT(holster_hint::pick(pouch_l,centre,radius,for_kind(HeldKind::empty,true)));
        EXPECT(!holster_hint::pick(pouch_l,centre,radius,for_kind(HeldKind::empty,false)));
        EXPECT(!holster_hint::pick(*centre(HolsterPlace::shoulder_left),centre,radius,for_kind(HeldKind::sword)));
        EXPECT(!holster_hint::pick(Vec3{NAN,0,0},centre,radius,for_kind(HeldKind::gun)));
    }
    {   // 2026-11-28 slot icons: what goes in for a hand putting back, what the place holds for an empty hand
        using P=HolsterPlace;using K=HeldKind;using I=HintIcon;
        EXPECT(holster_hint::icon_for(P::hip_left,K::gun)==I::gun && holster_hint::icon_for(P::hip_right,K::empty)==I::gun);
        EXPECT(holster_hint::icon_for(P::heart_pocket,K::empty)==I::heart && holster_hint::icon_for(P::pouch_left,K::heart)==I::heart);
        EXPECT(holster_hint::icon_for(P::pouch_right,K::empty)==I::gadget && holster_hint::icon_for(P::hip_left,K::gadget)==I::gadget);
    }
    {   // A hint place is a body-sized distance from the eye; a bad pelvis/mapping frame must not put the icon on the face.
        const Vec3 eye{0,0,1.6},hip{0,.2,.95};
        EXPECT(holster_hint::hint_in_view_range(hip,eye));
        EXPECT(!holster_hint::hint_in_view_range(eye,eye));
        EXPECT(!holster_hint::hint_in_view_range(eye+Vec3{0,0,.12},eye));
        EXPECT(!holster_hint::hint_in_view_range(eye+Vec3{0,0,.25},eye));
        EXPECT(holster_hint::hint_in_view_range(eye+Vec3{0,0,.30},eye));
        EXPECT(!holster_hint::hint_in_view_range(eye+Vec3{0,0,3},eye));
        EXPECT(!holster_hint::hint_in_view_range(Vec3{NAN,0,1},eye));
        EXPECT(!holster_hint::hint_in_view_range(hip,Vec3{NAN,0,0}));
    }
    {   // XR-local place guard: +Y up. The eye-level 0.72 m-forward point passes the old distance-only band (0.722 m), so the old
        // guard would draw an icon in the middle of the view while the hand is down at the hip; the place/hand checks reject it.
        const Vec3 eye{0,1.6,0},hip_place{0.20,0.95,0.05},hand{0.24,0.98,0.08};
        HolsterHint h{};h.place=HolsterPlace::hip_left;h.icon=HintIcon::gun;h.centre=hip_place;
        EXPECT(holster_hint::hint_in_view_range(h.centre,eye) && holster_hint::hint_in_body_zone(h,eye) && holster_hint::hint_near_hand(h,hand));
        auto front=h;front.centre={0,1.58,-0.72};
        EXPECT(holster_hint::hint_in_view_range(front.centre,eye));   // old guard: 0.722 m, accepted
        EXPECT(!holster_hint::hint_in_body_zone(front,eye));
        EXPECT(!holster_hint::hint_near_hand(front,hand));
        auto lifted=h;lifted.centre={0.20,1.60,0.05};   // a stale body frame lifting the hip to eye level fails both checks
        EXPECT(!holster_hint::hint_in_body_zone(lifted,eye) && !holster_hint::hint_near_hand(lifted,hand));
        HolsterHint heart{};heart.place=HolsterPlace::heart_pocket;heart.icon=HintIcon::heart;heart.centre={0.07,1.24,-0.12};
        const Vec3 chest_hand{0.05,1.22,-0.10};
        EXPECT(holster_hint::hint_in_body_zone(heart,eye) && holster_hint::hint_near_hand(heart,chest_hand));
        auto heart_front=heart;heart_front.centre={0,1.58,-0.72};
        EXPECT(!holster_hint::hint_in_body_zone(heart_front,eye));
    }
    {   // v1784b residual: a gold "inside" hip icon lifted 0.36 m off the hand/hip (the v1783 root-step magnitude) passed the
        // old loose bands (hand radius .48, hand height .40, hip min drop .12) and was drawn at chest height (0.43 m from the eye).
        const Vec3 eye{0,1.65,0},hand{0.20,1.00,-0.25};
        HolsterHint h{};h.place=HolsterPlace::hip_left;h.icon=HintIcon::gun;h.inside=true;h.strength=1.f;h.centre={0.20,1.00,-0.25};
        EXPECT(holster_hint::hint_in_view_range(h.centre,eye) && holster_hint::hint_in_body_zone(h,eye) && holster_hint::hint_near_hand(h,hand));   // real inside hip icon
        HolsterHint raised=h;raised.centre={0.20,1.36,-0.25};
        EXPECT(holster_hint::hint_in_view_range(raised.centre,eye));      // 0.43 m from the eye: the old range band accepted it
        EXPECT(!holster_hint::hint_in_body_zone(raised,eye));            // 0.29 m below the eye is chest height, not a hip
        EXPECT(!holster_hint::hint_near_hand(raised,hand));              // 0.36 m above the hand; inside bound is 0.18 m
        // v1788: the hip uses the same general guard as the other hints. Inside: 0.17 m hand / 0.15 m vertical; approach:
        // 0.32 m / 0.28 m (same as pouch); horizontal 0.95 m and min drop 0.35 m (same as pouch).
        EXPECT(holster_hint::hint_near_hand(h,{0.36,1.00,-0.25}));    // 0.16 m sideways: inside margin
        EXPECT(!holster_hint::hint_near_hand(h,{0.38,1.00,-0.25}));   // 0.18 m: rejected
        EXPECT(holster_hint::hint_near_hand(h,{0.20,1.15,-0.25}));    // 0.15 m above: inside vertical margin
        EXPECT(!holster_hint::hint_near_hand(h,{0.20,1.16,-0.25}));   // 0.16 m: rejected
        HolsterHint approach=h;approach.inside=false;approach.strength=.5f;
        EXPECT(holster_hint::hint_near_hand(approach,{0.50,1.00,-0.25}));   // 0.30 m sideways: approach margin
        EXPECT(!holster_hint::hint_near_hand(approach,{0.53,1.00,-0.25}));  // 0.33 m: rejected (same as pouch)
        EXPECT(holster_hint::hint_near_hand(approach,{0.20,1.27,-0.25}));   // 0.27 m above: approach margin
        EXPECT(!holster_hint::hint_near_hand(approach,{0.20,1.29,-0.25}));  // 0.29 m above: rejected (same as pouch)
        HolsterHint forward=h;forward.centre={0.20,1.00,-0.61};       // +0.36 m forward (the v1783 root-step size): 0.36 m from hand
        EXPECT(holster_hint::hint_in_view_range(forward.centre,eye) && holster_hint::hint_in_body_zone(forward,eye));
        EXPECT(!holster_hint::hint_near_hand(forward,hand));          // 0.36 m from the hand > 0.32 m approach hand margin
        HolsterHint pouch{};pouch.place=HolsterPlace::pouch_left;pouch.icon=HintIcon::gadget;pouch.inside=true;pouch.strength=1.f;pouch.centre={0.20,1.00,-0.25};
        EXPECT(holster_hint::hint_in_body_zone(pouch,eye) && holster_hint::hint_near_hand(pouch,hand));   // real inside pouch icon
        HolsterHint pouch_approach=pouch;pouch_approach.inside=false;pouch_approach.strength=.5f;
        EXPECT(holster_hint::hint_near_hand(pouch_approach,{0.20,1.26,-0.25}));   // 0.26 m above: pouch approach margin
        EXPECT(!holster_hint::hint_near_hand(pouch_approach,{0.20,1.30,-0.25}));  // 0.30 m above: rejected
        HolsterHint pouch_raised=pouch;pouch_raised.centre={0.20,1.36,-0.25};
        EXPECT(!holster_hint::hint_in_body_zone(pouch_raised,eye) && !holster_hint::hint_near_hand(pouch_raised,hand));
        HolsterHint heart{};heart.place=HolsterPlace::heart_pocket;heart.icon=HintIcon::heart;heart.inside=true;heart.strength=1.f;heart.centre={0.07,1.32,-0.12};
        const Vec3 heart_hand{0.07,1.32,-0.12};
        EXPECT(holster_hint::hint_in_view_range(heart.centre,eye) && holster_hint::hint_in_body_zone(heart,eye) && holster_hint::hint_near_hand(heart,heart_hand));   // real inside Heart icon
    }
    if(failures) return 1;
    std::printf("holster_hint_check: ok\n");return 0;
}
