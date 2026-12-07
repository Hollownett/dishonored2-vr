#include "../src/throw_gesture.hpp"
#include "../src/gadget_aim.hpp"
#include "../src/native_grenade_throw.hpp"
#include <cstdio>
static int failures=0;
static void expect(bool ok,const char* what) {if(!ok) {std::printf("FAIL %s\n",what);++failures;}}
using V=std::array<double,3>;
int main() {
    using d2vr::ThrowGesture;using d2vr::gadget_squeeze;
    {   // peak over the last 100 ms x1.5 + player velocity
        ThrowGesture g;g.note_trigger(0,1);
        for(unsigned t=0;t<=400;t+=10) g.note_hand(t,{1,2,3},t==300?V{0,0,-6}:V{0,0,-1});
        g.note_trigger(350,0);   // release; the 6 m/s sample at 300 is within 100 ms
        expect(g.pending(400),"release pending");
        const auto r=g.take(650,{0,0,0});
        expect(r.ok && std::fabs(r.velocity[2]+9)<1e-9 && r.spawn[0]==1,"1.5 x peak, spawn at the hand");
        expect(!g.take(651,{}).ok,"consumed");
    }
    {   // a swing older than the window does not count; player velocity added; cap 17
        ThrowGesture g;g.note_trigger(0,1);
        for(unsigned t=0;t<=300;t+=10) g.note_hand(t,{0,0,0},t==100?V{0,0,-9}:V{.1,0,0});
        g.note_trigger(300,0);
        const auto r=g.take(500,{1,0,0});
        expect(r.ok && std::fabs(r.velocity[0]-1.15)<1e-9 && r.velocity[2]==0,"old swing ignored, player added");
        ThrowGesture h;h.note_trigger(0,1);h.note_hand(10,{0,0,0},{0,0,-12});h.note_trigger(20,0);
        const auto c=h.take(30,{0,0,0});
        expect(c.ok && std::fabs(c.velocity[2]+17)<1e-9,"capped at 17 m/s");
    }
    {   // no release / stale release / no samples / teleport / non-finite -> native fallback
        ThrowGesture g;g.note_hand(0,{0,0,0},{0,0,-3});
        expect(!g.take(10,{}).ok,"no release");
        g.note_trigger(0,1);g.note_trigger(20,0);
        expect(!g.take(1600,{}).ok,"stale release");
        ThrowGesture n;n.note_trigger(0,1);n.note_trigger(5,0);n.note_hand(6,{0,0,0},{0,0,-1});
        expect(!n.take(10,{}).ok,"no sample before the release");
        ThrowGesture t;t.note_trigger(0,1);t.note_hand(5,{0,0,0},{0,0,-20});t.note_trigger(10,0);
        expect(!t.take(20,{}).ok,"teleport speed ignored");
        ThrowGesture f;f.note_trigger(0,1);f.note_hand(5,{0,0,0},{NAN,0,0});f.note_trigger(10,0);
        expect(!f.take(20,{}).ok,"non-finite");
        ThrowGesture s;s.note_trigger(0,1);s.note_hand(5,{0,0,0},{0,0,-3});s.note_trigger(10,0);
        expect(!s.take(900,{}).ok,"hand position older than 250 ms");
    }
    {   // the Throw frame rewrite: velocity at [0..2], launch point `delta` floats from it, nothing else of the frame touched
        using d2vr::NativeGrenadeThrow;using d2vr::ThrowGestureResult;
        ThrowGestureResult r{};r.ok=true;r.velocity={1,2,3};r.spawn={4,5,6};
        {   // D2: velocity [rsp+0x50], launch [rsp+0x70] (+8 floats)
            float f[16];for(float& x:f) x=-1;
            expect(NativeGrenadeThrow::write(f,r,8),"D2 write");
            expect(f[0]==1&&f[1]==2&&f[2]==3&&f[8]==4&&f[9]==5&&f[10]==6,"D2 velocity + launch");
            expect(f[3]==-1&&f[7]==-1&&f[11]==-1,"D2 neighbours intact");
        }
        {   // DOTO: velocity [rsp+0x78], launch [rsp+0x68] (-4 floats), the float between ([rsp+0x74]) is not ours
            float f[16];for(float& x:f) x=-1;float* v=f+4;
            expect(NativeGrenadeThrow::write(v,r,-4),"DOTO write");
            expect(v[0]==1&&v[1]==2&&v[2]==3&&f[0]==4&&f[1]==5&&f[2]==6,"DOTO velocity + launch");
            expect(f[3]==-1&&f[7]==-1&&v[3]==-1,"DOTO neighbours intact");
        }
#if defined(D2VR_GAME_DOTO)
        expect(d2vr::game_traits::grenade_spawn_float_delta==-4,"DOTO profile delta");
#else
        expect(d2vr::game_traits::grenade_spawn_float_delta==8,"D2 profile delta");
#endif
    }
    {   // hysteresis: a trigger wobble between the thresholds is not a release; a new squeeze discards an unused release
        ThrowGesture g;g.note_trigger(0,1);g.note_hand(5,{0,0,0},{0,0,-3});
        g.note_trigger(10,.5f);expect(!g.pending(11),"inside hysteresis");
        g.note_trigger(20,0);g.note_trigger(30,1);expect(!g.pending(31),"re-squeeze discards");
    }
    {   // a fist holds the gadget, opening the hand releases it; the trigger alone still works
        expect(gadget_squeeze(1,1)==1 && gadget_squeeze(1,.2f)==.2f && gadget_squeeze(.2f,1)==1 && gadget_squeeze(0,0)==0,"gadget squeeze");
        ThrowGesture g;g.note_trigger(0,gadget_squeeze(1,1));g.note_hand(5,{0,0,0},{0,0,-3});
        g.note_trigger(10,gadget_squeeze(.1f,.1f));expect(g.pending(11),"an opened fist releases");
    }
    {   // v688: a fist ends when the grip opens even while the index still rests on the trigger; trigger-only holds are unchanged
        d2vr::GadgetFist fist;expect(fist(1,1)==1,"fist held");
        expect(fist(.3f,.9f)<.35f,"grip opening releases the fist at once");
        expect(fist(.3f,.9f)<.35f && fist(.1f,.9f)<.35f,"a resting index does not cook again");
        expect(fist(.1f,.1f)<.35f && fist(1,1)==1,"released index re-arms");
        d2vr::GadgetFist trig;expect(trig(.3f,1)==1 && trig(.3f,.9f)>=.55f,"trigger-only hold with a resting grip stays held");
        expect(trig(.3f,.1f)<.35f,"trigger-only release");
    }
    {   // v771 (user, headset v770): dual wield, the grip holds a grenade or mine like any weapon; the trigger arms it
        d2vr::GadgetGrip g;std::uint64_t t=0;const auto step=[&](bool grenade,float grip,float trig) {t+=11;return g.update(true,grenade,grip,trig,t);};
        auto o=step(true,1,0);expect(o.held && !o.native_trigger && !o.drop,"grip alone holds a grenade, unarmed");
        o=step(true,0,0);expect(o.drop && !o.native_trigger,"letting go unarmed drops it (put down or tossed)");
        o=step(true,1,0);o=step(true,1,1);expect(o.armed && o.native_trigger,"the trigger while gripping arms it: the game's trigger held (aim)");
        o=step(true,1,0);expect(o.armed && o.native_trigger,"armed stays armed when the index lets go");
        o=step(true,0,0);expect(!o.drop && !o.native_trigger && !o.armed,"the grip opening releases the game's trigger: the throw, never a drop");
        o=step(true,0,1);o=step(true,1,1);expect(!o.armed && !o.native_trigger,"a trigger already down at the grab does not arm (a resting index)");
        o=step(true,1,0);o=step(true,1,1);expect(o.armed,"... pressing it again does");
        o=step(true,0,0);
        o=step(false,1,0);o=step(false,1,1);expect(!o.armed && o.native_trigger && !o.drop,"v1517 (the user's spec): a gripped mine's trigger places it at once (a tap at the palm)");
        for(int i=0;i<20;++i) o=step(false,1,0);
        expect(!o.armed && !o.native_trigger,"... a short tap, nothing armed");
        o=step(false,0,0);expect(o.drop && !o.native_trigger,"... opening slowly afterwards: no second placement (it dropped or went back to a holster)");
        {   // build/mine-trigger-arms: the v1512 rule (the trigger arms, a slow opening places)
            d2vr::GadgetGrip m;m.mine_trigger_arms=true;std::uint64_t u=0;const auto st=[&](float grip,float trig) {u+=11;return m.update(true,false,grip,trig,u);};
            auto a=st(1,0);a=st(1,1);expect(a.armed && !a.native_trigger && !a.drop,"knob: a gripped mine: the trigger ARMS it (nothing placed yet)");
            for(int i=0;i<20;++i) a=st(1,0);
            expect(a.armed && !a.native_trigger,"knob: armed while held, still nothing placed");
            a=st(0,0);expect(!a.drop && a.native_trigger,"knob: armed, opened slowly: placed at the palm (a tap)");
            for(int i=0;i<20;++i) a=st(0,0);
            expect(!a.native_trigger,"knob: a short tap");
        }
        o=step(false,1,0);o=step(false,0,0);expect(o.drop,"a mine let go slowly without the trigger drops (or goes back to a holster)");
        o=g.update(false,true,1,1,t+=11);expect(!o.held && !o.native_trigger && !o.drop,"no gadget: nothing");
        // v779 (user, headset v778: a mine from the wheel was placed only after a toss; the journal had 25 trigger presses with the grip open, none placed)
        o=g.update(true,false,0,1,t+=11);expect(!o.native_trigger,"a trigger already down when a mine arrives places nothing");
        o=g.update(true,false,0,0,t+=11);o=g.update(true,false,0,1,t+=11);expect(o.native_trigger && !o.drop,"a mine from the wheel: the trigger alone places it");
        for(int i=0;i<20;++i) o=g.update(true,false,0,0,t+=11);
        o=g.update(true,false,1,1,t+=11);expect(!o.native_trigger,"the frame the grip closes (a catch with a resting index) places nothing");
        o=g.update(true,false,1,0,t+=11);o=g.update(true,false,1,1,t+=11);expect(!o.armed && o.native_trigger,"... a press while gripping places it (v1517)");
        for(int i=0;i<20;++i) o=g.update(true,false,1,0,t+=11);
        o=g.update(true,false,0,0,t+=11);
        o=g.update(true,true,0,0,t+=11);o=g.update(true,true,0,1,t+=11);expect(!o.armed && !o.native_trigger,"a grenade still needs the grip");
    }
    {   // Task 7 (user: "mine throw should attach mine, like in the flat game"): a mine let go while the hand moves fast is placed by the engine along the
        // throw (a native trigger tap + the throw-aim override); slow it is put down as before. Speed is an explicit input (m/s).
        const auto holding=[](d2vr::GadgetGrip& g,std::uint64_t& t,bool grenade) {d2vr::GadgetGrip::Out o{};for(int i=0;i<3;++i) o=g.update(true,grenade,1,0,t+=11,0);return o;};
        {   // fast_open_places
            d2vr::GadgetGrip g;std::uint64_t t=0;holding(g,t,false);
            auto o=g.update(true,false,0,0,t+=11,2.0);
            expect(o.throw_place && !o.drop && !o.native_trigger,"fast open: a throw placement, never a drop; the tap waits for the aim");
            bool tapped=false,second=false;for(int i=0;i<10;++i) {o=g.update(true,false,0,0,t+=11,2.0);tapped=tapped||o.native_trigger;second=second||o.throw_place;}
            expect(!tapped && !second,"v1514: no tap of its own (the caller times it as the throw comes down), one throw_place only");
            g.schedule_tap(t+100);bool early=false,in_window=false;
            for(int i=0;i<8;++i) {o=g.update(true,false,0,0,t+=11,0);early=early||o.native_trigger;}
            for(int i=0;i<6;++i) {o=g.update(true,false,0,0,t+=11,0);in_window=in_window||o.native_trigger;}
            expect(!early && in_window,"the scheduled tap presses at its time, not before");
            for(int i=0;i<20;++i) o=g.update(true,false,0,0,t+=11,0);
            expect(!o.native_trigger && !o.throw_place && !o.drop,"the tap is short");
            d2vr::GadgetGrip a;a.mine_trigger_arms=true;std::uint64_t u=0;holding(a,u,false);o=a.update(true,false,1,1,u+=11,0);   // knob: armed, then thrown
            o=a.update(true,false,0,1,u+=11,3.0);expect(o.throw_place && !o.drop,"an armed mine thrown: a throw placement");
        }
        {   // slow_open_drops
            d2vr::GadgetGrip g;std::uint64_t t=0;holding(g,t,false);
            const auto o=g.update(true,false,0,0,t+=11,.5);
            expect(o.drop && !o.throw_place && !o.native_trigger,"slow open: the old drop");
            d2vr::GadgetGrip e;t=0;holding(e,t,false);
            expect(e.update(true,false,0,0,t+=11,1.5).drop,"exactly 1.5 m/s is still slow");
        }
        {   // grenade_unchanged: fast open of an unarmed grenade drops it, armed one throws; never a throw_place
            d2vr::GadgetGrip g;std::uint64_t t=0;holding(g,t,true);
            auto o=g.update(true,true,0,0,t+=11,3.0);expect(o.drop && !o.throw_place && !o.native_trigger,"grenade, fast open, unarmed: drop as today");
            o=g.update(true,true,1,0,t+=11,0);o=g.update(true,true,1,1,t+=11,0);expect(o.armed && o.native_trigger,"grenade armed as today");
            o=g.update(true,true,0,0,t+=11,3.0);expect(!o.drop && !o.throw_place && !o.native_trigger,"armed grenade opens into the native throw");
        }
        {   // open-hand tap (v779): the trigger with the grip open places at once; opening further inside the tap neither drops nor re-places
            d2vr::GadgetGrip g;std::uint64_t t=0;for(int i=0;i<3;++i) g.update(true,false,0,0,t+=11,0);
            auto o=g.update(true,false,0,1,t+=11,0);expect(o.native_trigger && !o.throw_place,"open-hand trigger places at once");
            o=g.update(true,false,0,1,t+=11,3.0);expect(!o.drop && !o.throw_place && o.native_trigger,"inside the tap: no drop, no second placement");
        }
        {   // the arc chord: a level throw aims down at the floor ahead
            const auto c=d2vr::throw_arc_chord({3,0,0});expect(c[0]>.5 && c[2]<-.4,"a level 3 m/s throw: the chord points forward and down");
        }
    }
    {   // Task 6 (DOTO Hook Mine; flat game, R7: ACTION_POWER_WEAPON down -> ChangeWeaponState, released before its 0.3 s hold -> the throw,
        // held 0.3 s -> lethal <-> non-lethal and the button is consumed). With a mine in hand the game's LT FOLLOWS the trigger from the press,
        // so the game itself tells a tap (throw) from a hold (switch); mode_hold marks the game's 300 ms point for haptics/status.
        const auto hold=[](d2vr::GadgetGrip& g,std::uint64_t& t,bool grenade,bool mode) {d2vr::GadgetGrip::Out o{};for(int i=0;i<3;++i) o=g.update(true,grenade,1,0,t+=11,0,mode);return o;};
        {   // tap_still_throws: a 121 ms press is a 121 ms native LT (the game throws at its release); no mode hold, no switch
            d2vr::GadgetGrip g;std::uint64_t t=0;hold(g,t,false,true);
            bool any_mode=false,all_native=true;
            for(int i=0;i<11;++i) {const auto o=g.update(true,false,1,1,t+=11,0,true);any_mode=any_mode||o.mode_hold;all_native=all_native&&o.native_trigger;}
            expect(all_native && !any_mode,"tap: LT follows the press from its first frame, no mode hold");
            auto o=g.update(true,false,1,0,t+=11,0,true);
            expect(!o.native_trigger && !o.mode_hold && !o.mode_switched && !o.drop && !o.throw_place,"tap: released under 300 ms -> LT released (the game throws), no switch");
        }
        {   // tap_minimum_hold: a one-frame flick still reaches the game as a short press (>= 80 ms), never as a mode hold
            d2vr::GadgetGrip g;std::uint64_t t=0;hold(g,t,false,true);
            auto o=g.update(true,false,1,1,t+=11,0,true);expect(o.native_trigger,"flick: pressed");
            o=g.update(true,false,1,0,t+=11,0,true);expect(o.native_trigger && !o.mode_hold,"flick: held to the 80 ms minimum");
            for(int i=0;i<8;++i) o=g.update(true,false,1,0,t+=11,0,true);
            expect(!o.native_trigger && !o.mode_switched,"flick: released after the minimum");
        }
        {   // long_hold_switches: LT held the whole time; mode_hold from 300 ms; the release is the switched edge (the game consumed the button: no throw)
            d2vr::GadgetGrip g;std::uint64_t t=0;hold(g,t,false,true);
            d2vr::GadgetGrip::Out o{};std::uint64_t down=t+11;bool native_all=true,early=false,late=true,bad=false;
            for(int i=0;i<82;++i) {o=g.update(true,false,1,1,t+=11,0,true);   // ~900 ms
                native_all=native_all&&o.native_trigger;
                if(t-down<290) early=early||o.mode_hold;
                if(t-down>=310) late=late&&o.mode_hold;
                bad=bad||o.mode_switched||o.drop||o.throw_place;}
            expect(native_all,"long hold: the game's LT is held from the press");
            expect(!early && late && !bad,"long hold: mode_hold from the game's 300 ms point, no throw or drop");
            o=g.update(true,false,1,0,t+=11,0,true);
            expect(o.mode_switched && !o.mode_hold && !o.native_trigger && !o.drop && !o.throw_place,"long hold: the release is the switched edge, no tap");
            for(int i=0;i<20;++i) {o=g.update(true,false,1,0,t+=11,0,true);expect(!o.mode_switched && !o.native_trigger && !o.mode_hold,"long hold: nothing after the release");}
        }
        {   // long_hold_then_open_does_not_throw: the grip opening mid-hold releases LT and does nothing else (no mod throw, no drop)
            d2vr::GadgetGrip g;std::uint64_t t=0;hold(g,t,false,true);
            d2vr::GadgetGrip::Out o{};for(int i=0;i<50;++i) o=g.update(true,false,1,1,t+=11,0,true);
            expect(o.mode_hold && o.native_trigger,"mode hold running");
            o=g.update(true,false,0,1,t+=11,3.0,true);
            expect(!o.throw_place && !o.drop && !o.native_trigger && !o.mode_hold,"grip opens fast mid-hold: LT released, no throw, no drop");
            bool bad=false;for(int i=0;i<30;++i) {o=g.update(true,false,0,1,t+=11,3.0,true);bad=bad||o.throw_place||o.drop||o.native_trigger||o.mode_hold;}
            o=g.update(true,false,0,0,t+=11,3.0,true);bad=bad||o.throw_place||o.drop||o.native_trigger||o.mode_hold;
            expect(!bad,"... and nothing after, even with the trigger still down or released");
        }
        {   // short_press_then_open: grip opened while a short press is down: LT released (the game's own throw), never a second mod throw/drop
            d2vr::GadgetGrip g;std::uint64_t t=0;hold(g,t,false,true);
            d2vr::GadgetGrip::Out o{};for(int i=0;i<10;++i) o=g.update(true,false,1,1,t+=11,0,true);
            o=g.update(true,false,0,1,t+=11,3.0,true);
            expect(!o.native_trigger && !o.throw_place && !o.drop,"short press + grip open: one action (the game's release throw)");
        }
        {   // mode_switch_off_trait_unchanged: the same inputs with mode_capable=false equal the default-argument (old) outputs
            d2vr::GadgetGrip a,b;std::uint64_t t=0;bool same=true;
            const auto eq=[](const d2vr::GadgetGrip::Out& x,const d2vr::GadgetGrip::Out& y) {return x.native_trigger==y.native_trigger && x.drop==y.drop && x.held==y.held && x.armed==y.armed && x.throw_place==y.throw_place;};
            for(int i=0;i<200;++i) {
                const float grip=(i<5||(i>120&&i<140))?1.f:(i<125?1.f:0.f);const float trig=(i>=10&&i<100)?1.f:0.f;
                t+=11;const auto x=a.update(true,false,grip,trig,t,i==141?2.0:0);const auto y=b.update(true,false,grip,trig,t,i==141?2.0:0,false);
                same=same&&eq(x,y)&&!y.mode_hold&&!y.mode_switched;}
            expect(same,"trait off: identical outputs, never a mode hold");
            d2vr::GadgetGrip g;t=0;hold(g,t,false,false);auto o=g.update(true,false,1,1,t+=11,0,false);
            expect(!o.armed && o.native_trigger,"trait off: a gripped press places the mine (v1517), a tap");
            for(int i=0;i<80;++i) {o=g.update(true,false,1,1,t+=11,0,false);expect(!o.mode_hold && !o.mode_switched,"trait off: a 900 ms hold is never a mode hold");}
        }
        {   // grenade_unchanged (mode_capable on): a grenade ignores the mode switch
            d2vr::GadgetGrip g;std::uint64_t t=0;hold(g,t,true,true);
            auto o=g.update(true,true,1,1,t+=11,0,true);expect(o.armed && o.native_trigger && !o.mode_hold,"grenade armed as today");
            bool mode=false;for(int i=0;i<80;++i) {o=g.update(true,true,1,1,t+=11,0,true);mode=mode||o.mode_hold||o.mode_switched;}
            expect(!mode && o.native_trigger,"grenade: a long trigger hold is never a mode hold");
            o=g.update(true,true,0,0,t+=11,3.0,true);expect(!o.drop && !o.throw_place && !o.native_trigger,"armed grenade still opens into the native throw");
        }
    }
    {   // v1523: switch_mode holds the game's LT past the switch point (300 ms) and releases it: one mode switch, no trigger needed
        d2vr::GadgetGrip g;std::uint64_t t=1000;d2vr::GadgetGrip::Out o{};
        for(int i=0;i<3;++i) o=g.update(true,false,1,0,t+=11,0,true);
        g.switch_mode(t);bool held_all=true,hold_seen=false;unsigned frames=0;
        while(g.switching() && frames<100) {o=g.update(true,false,1,0,t+=11,0,true);++frames;if(g.switching()) {held_all=held_all && o.native_trigger;hold_seen=hold_seen || o.mode_hold;}}
        expect(held_all && hold_seen,"switch_mode: LT held through the switch point");
        expect(o.mode_switched && !o.native_trigger && frames*11>=300+120 && frames*11<=300+120+22,"switch_mode: released after the hold, the switch reported");
        o=g.update(true,false,1,0,t+=11,0,true);expect(!o.native_trigger && !o.mode_switched,"switch_mode: one switch only");
        g.switch_mode(t);o=g.update(true,false,1,0,t+=11,0,false);expect(!o.native_trigger && !g.switching(),"switch_mode: a mine without modes ignores it");
    }
    std::printf(failures?"throw_gesture_check FAILED\n":"throw_gesture_check ok\n");
    return failures?1:0;
}
