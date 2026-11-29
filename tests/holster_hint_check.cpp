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
    {   // gun: only the left hip; inside = full strength, approach = faint, far = nothing
        const auto in=holster_hint::pick(hip_l+Vec3{0,0,.05},centre,radius,for_kind(HeldKind::gun));
        EXPECT(in && in->place==HolsterPlace::hip_left && in->inside && in->strength==1.f);
        const auto near=holster_hint::pick(hip_l+Vec3{.25,0,0},centre,radius,for_kind(HeldKind::gun));   // .25 m: between .17 and .374
        EXPECT(near && !near->inside && near->strength>.35f && near->strength<.7f);
        EXPECT(!holster_hint::pick(hip_l+Vec3{.5,0,0},centre,radius,for_kind(HeldKind::gun)));
        EXPECT(!holster_hint::pick(*centre(HolsterPlace::hip_right),centre,radius,for_kind(HeldKind::gun)));
        const auto right=[](HolsterPlace p){return holster_hint::usable(HeldKind::gun,p,true,true,true,true,1);};   // a right-hand gun: the right hip
        const auto r=holster_hint::pick(*centre(HolsterPlace::hip_right),centre,radius,right);
        EXPECT(r && r->place==HolsterPlace::hip_right && r->inside);
        EXPECT(!holster_hint::pick(hip_l,centre,radius,right));
        EXPECT(!holster_hint::usable(HeldKind::gun,HolsterPlace::hip_left,true,true,true,true,2));   // its hip already carries a gun
    }
    {   // a mine in the hand at the pouch: the pouch (nearest), not the hip
        const auto h=holster_hint::pick(pouch_l,centre,radius,for_kind(HeldKind::gadget));
        EXPECT(h && h->place==HolsterPlace::pouch_left && h->inside);
        EXPECT(!holster_hint::pick(pouch_l,centre,radius,[](HolsterPlace p){return holster_hint::usable(HeldKind::gadget,p,false,true,true,true);}));   // stow off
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
    if(failures) return 1;
    std::printf("holster_hint_check: ok\n");return 0;
}
