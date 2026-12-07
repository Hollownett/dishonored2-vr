#pragma once
// Hand/weapon vs hand/weapon contact (dual wield, blade vs other hand, gun vs sword, hand vs hand). Pure maths, no engine queries.
// Each side = up to 3 capsules in world space: [0] the hand/fist, [1] the held weapon, and the forearm (has_forearm), which
// only the OTHER side's hand/weapon collide with. Cost per update: up to 8 capsule pairs
// (segment-segment closest point, ~60 flops each), no allocation, noexcept. Only the deepest cross-side pair is resolved.
// FEED UNCORRECTED POSES every frame (raw/clamped hands, not the previous output): the correction is a pure display offset,
// so the hysteresis below holds a resting crossed pair steady instead of chasing its own output.
#include "tracked_pose.hpp"
#include "weapon_solid.hpp"
#include <algorithm>
#include <bitset>
#include <cmath>
#include <optional>

namespace d2vr {
struct HwcCapsule { Vec3 a,b; double radius{}; double bw{1.}; };   // bw (field solve only): how much of the hand's offset the b end follows (the forearm's elbow end swivels: < 1)
struct HwcSide {
    bool tracked{};                 // false: untracked / not drawn -> no contact, no correction
    HwcCapsule part[2]{};           // [0] hand (a==b is fine), [1] weapon
    bool has_weapon{};
    bool weapon_is_blade{};         // sword/knife: eligible for a clash
    Vec3 vel[2]{};                  // m/s of each part
    bool has_forearm{};             // the other side's hand/weapon must not pass through this forearm
    HwcCapsule forearm{};           // taken as still (no velocity): a forearm pair moves only the hand/weapon side
    bool has_upper_arm{};HwcCapsule upper_arm{};   // v1642 (H5, update_solid only): the upper arm by the elbow, solid against the other hand's weapon field
    // 2026-12-05 (v1603, update_solid only): the hand as palm + finger capsules (hand_pair_collision.hpp solid_hand_capsules); solid_n 0 = the
    // part[0] sphere. heavy: this hand holds a weapon, a held thing or a carry - it never yields to a bare hand (the aim never moves).
    static constexpr unsigned solid_max=17;
    HwcCapsule solid[solid_max]{};unsigned solid_n{};bool heavy{};
    bool legacy{};   // an authored hand (choke, takedown, cutscene): every pair that involves it keeps the v1065 rule
    bool forearm_weapon{};          // 2026-11-28: a gun worn on this forearm (DOTO's Voltaic): the forearm capsule is that gun, a weapon for clashes
    // 2026-12-05 (H5, update_solid only): the held weapon's measured solid (weapon_solid.hpp). Set (and valid), the OTHER side's bare hand (not
    // heavy, not authored) meets this instead of the part[1] capsule: latched per hand capsule, the weapon never yields. part[1] stays for
    // weapon vs weapon, forearms and the clash. The pointee must outlive the call.
    const WeaponSolid* weapon_solid{};
};
struct HwcEvent { Vec3 point; Vec3 normal; double rel_speed{}; bool clash{}; };   // normal points side 0 -> side 1
struct HwcResult {
    Vec3 correction[2]{};           // add to side 0 / side 1 hand (and its weapon); each <= max_correction
    bool contact{};
    bool forearm{};                 // the resolved pair involved a forearm (the hand/weapon side takes the whole correction)
    bool weapons{};                 // the resolved pair is weapon against weapon (diagnostics)
    double depth{};
    std::optional<HwcEvent> event;  // first frame of a contact only (re-armed after rearm_seconds)
};

class HandWeaponContact {
public:
    static constexpr double max_correction=.05, rearm_seconds=.08, hysteresis=.001, clash_speed=1.5;
    // weapon_pairs false (build/no-weapon-pair-collision): two weapons pass through each other (hands and forearms still meet them)
    HwcResult update(const HwcSide (&s)[2],double dt,bool weapon_pairs=true) noexcept {
        HwcResult out;
        if(!finite_side(s[0]) || !finite_side(s[1]) || !std::isfinite(dt)) return out;   // NaN frame: ignored, state kept
        cooldown_=std::max(0.,cooldown_-std::max(0.,dt));
        if(!s[0].tracked || !s[1].tracked) {in_contact_=false;return out;}
        double best=0;int bi=-1,bj=-1;Vec3 p0{},p1{};HwcCapsule ca{},cb{};
        // part index: 0 hand, 1 weapon, 2 forearm. Forearm-vs-forearm is not a pair; every other side-0 x side-1 combo is.
        for(int i=0;i<3;++i) for(int j=0;j<3;++j) {
            if((i==2&&j==2) || !has_part(s[0],i) || !has_part(s[1],j)) continue;
            if(!weapon_pairs && is_weapon(s[0],i) && is_weapon(s[1],j)) continue;
            const HwcCapsule& A=part_of(s[0],i);const HwcCapsule& B=part_of(s[1],j);
            Vec3 c0,c1;closest(A,B,c0,c1);
            const double pen=A.radius+B.radius-length(c1-c0);
            if(pen>best) {best=pen;bi=i;bj=j;p0=c0;p1=c1;ca=A;cb=B;}
        }
        if(bi<0) {in_contact_=false;return out;}
        const bool fa=bi==2||bj==2;   // a forearm pair
        out.weapons=is_weapon(s[0],bi) && is_weapon(s[1],bj);
        if(in_contact_ && std::fabs(best-last_depth_)<hysteresis) {   // resting: keep last correction
            out.correction[0]=last_[0];out.correction[1]=last_[1];out.contact=true;out.forearm=last_forearm_;out.depth=last_depth_;return out;
        }
        Vec3 n=p1-p0;const double d=length(n);
        n=d>1e-9?n*(1./d):fallback_normal(ca,cb);
        // The faster (swinging) side yields less; both still -> 50/50. A forearm pair: the hand/weapon side takes all of it.
        const double v0=length(vel_of(s[0],bi)),v1=length(vel_of(s[1],bj));
        const double w0=bj==2?1.:bi==2?0.:(v1+.5)/(v0+v1+1.);
        out.correction[0]=cap(n*(-best*w0));out.correction[1]=cap(n*(best*(1.-w0)));
        out.contact=true;out.forearm=fa;out.depth=best;
        last_[0]=out.correction[0];last_[1]=out.correction[1];last_depth_=best;last_forearm_=fa;
        if(!in_contact_ && cooldown_<=0) {
            const double rel=length(vel_of(s[0],bi)-vel_of(s[1],bj));
            // 2026-11-28: a clash is a blade meeting any weapon (a sword on a pistol, a crossbow, a worn Voltaic), not only another blade
            const bool blade=(bi==1 && s[0].weapon_is_blade) || (bj==1 && s[1].weapon_is_blade);
            out.event=HwcEvent{(p0+p1)*.5,n,rel,is_weapon(s[0],bi) && is_weapon(s[1],bj) && blade && rel>=clash_speed};
            cooldown_=rearm_seconds;
        }
        in_contact_=true;
        return out;
    }
    // ---- 2026-12-05 (v1603, review fixes v1603) solid hands (docs/hand-pair-collision.md): palm + finger capsules, forearm vs forearm, every overlapping
    // pair per frame in a fixed Gauss-Seidel order. Position only; feed UNCORRECTED poses (forearms too: the caller subtracts last frame's correction).
    // Pair classes: finger vs finger is skipped (the curl solver owns it); weapon slots, an authored (legacy) side and a heavy hand against a bare
    // forearm keep the v1065 rule (deepest pair, speed split, 5 cm); the rest is solid: palm/forearm pairs latch their normal, finger pairs have none.
    static constexpr double solid_cap=.12,legacy_cap=.05,solid_release=.005,solid_deadband=.001,solid_vel_s=.1,solid_finger_s=.03;
    // 2026-12-05 (H5): legacy_weapon_solid (build/legacy-weapon-solid): the bare hand meets the weapon capsule by the v1065 rule as before.
    // solid_rise_rate (opt-in, build/solid-rise-rate: 2.5): the pair-stage correction grows at most this fast (m/s), so a contact that appears
    // deep slides out over a few frames. 0 (default): instant - a fast blade swept through a forearm must be put back on its entry side in one
    // frame (tests/hand_weapon_contact_check.cpp); the bare hand against the other hand's weapon has its own block (field_rate).
    inline static bool legacy_weapon_solid=false;inline static double solid_rise_rate=0.;
    // The weapon solid's pace: the drawn hand moves at most as far as the tracked hand did plus field_budget (m/s) * dt (build/legacy-weapon-solid-rate:
    // 0, no pace). field_forearm (build/no-weapon-solid-forearm: off): the forearm is solid against the other hand's weapon too.
    inline static double field_budget=.12;// v1649 (H1): two bare hands: the one that yields (the faster, the empty one against a heavy hand) slides on the other as on a weapon (capsule solid, build/legacy-pair-stage: the old pair rules)
    inline static bool legacy_armed_pair=false;   // v1650: build/legacy-armed-pair (hand_solids)
    inline static bool legacy_pair_stage=false;inline static bool field_forearm=true;
    // v1648 (H1): the proxy lets go of the weapon only when held this far from the tracked hand (was solid_cap .12: a hand pushed 12 cm in popped
    // through the blade). A hand held back stays at the surface (a ghost hand: Boneworks/Bonelab, HL:Alyx); build/legacy-field-release restores .12.
    inline static double field_release=.45;static constexpr double field_glide_s=.15;   // the ghost hand: held back at most this far (m) from the tracked hand, then glides home in this long
    // v1648 (H1): the post-pace push-out (build/legacy-field-no-push-out: off); field_inside: the depth (m) it leaves alone
    inline static double field_elbow_follow=.6;   // v1648: the forearm capsule's elbow end follows this share of the hand offset (swivel about the elbow; 1 = rigid, build/legacy-forearm-rigid)
    inline static bool field_push_out=true;static constexpr double field_inside=.001;
    inline static double field_push_max_fore=.006;   // v1650: the forearm's (it follows the hand by field_elbow_follow at its elbow end)
    inline static double field_push_max=.003;   // v1650: most the push-out moves a hand in one frame (m)
    // v1651 (user: "glued to my arm", "hands jump", "no pass through objects"): the hand stays blocked at the surface, steady. The weapon carries
    // a proxy in contact only along the contact normal (zero friction; the v1650 carry took the weapon's whole motion, a rotating weapon dragged
    // the hand up to 1.5 m). The drawn hand moves at most field_rate (m/s) beyond the tracked hand, push-out and upper-arm yield included. A hand
    // held more than field_release from the tracked one lets go and returns at field_return (m/s), not at the pace (v1650 crawled home at
    // 0.12 m/s: the 1.5 m status). legacy_strength (build/legacy-hand-strength): the v1650 carry / pace.
    inline static bool legacy_strength=false;
    // v1652 (user, headset v1651: "the hand lags behind while I move, then snaps to the controller", "hand contact teleports"): v1651 kept the
    // proxy in WORLD place (from = pc.drawn + carry - T) and walked it toward the goal at <= 4 mm x 8 per frame, then paced it at field_rate:
    // when the rig moved (walking 3 m/s = 33 mm/frame) the drawn hand fell behind by the tracked step each frame until the 0.45 m let-go snapped it
    // (status: 2100 releases, corr_max 450 mm). v1652: the proxy keeps its OFFSET from the tracked hand (free air = the tracked hand exactly), the
    // offset relaxes toward the goal with a spring (field_relax_s), a step may be as long as the capsules' clearance (sphere tracing: it cannot
    // cross a surface), the pace applies only in contact, and a hand held back past field_release lets go along the v1648 glide (0.15 s), not a snap.
    // legacy_follow (build/legacy-hand-follow): the v1651 follow / pace / let-go.
    inline static double react_dead=.002,react_still=.01,react_hold_max=.02,react_armed_max=.015,react_knee=.008,react_armed_s=.03,react_free_s=.04,react_idle_s=.12;
    inline static bool legacy_contact_mass=false;   // v1653 (build/legacy-contact-mass): v1652 contact response (no armed-hand mass, no deadzone)
    inline static bool legacy_follow=false;inline static double field_push_rate=.66,field_release_clear=.45,field_glide_new=.2;   // v1652: the let-go distance (m) with the tracked hand clear of the weapon, and the glide's length (s, eased at both ends)
    inline static double field_relax_s=.04,field_catch_max=2.5,field_slide_max=.9;   // the spring's smooth time (s) and its most speed (m/s: a hand held back leaves a surface in ~0.15 s, from rest)
    inline static double field_rate=.33,field_return=.8;
    // field_upper_arm (build/no-weapon-solid-upper-arm: off): the upper arm by the elbow stops the other hand's weapon (that hand gives way).
    // field_armed (build/no-weapon-solid-armed-hand: off): a hand that holds a weapon itself meets the other weapon too (dual wield).
    inline static bool field_upper_arm=true,field_armed=true;
    // Per side (the hand that meets the other side's weapon), for the status: frames solved, let-gos, solid changes, frame jumps not followed,
    // frames the pace held the hand back, frames the drawn hand was > 1 mm inside; the largest field offset, per-frame step beyond the
    // tracked hand's, and depth (mm).
    struct FieldStats {std::uint64_t glides{},pushed_out{},solves{},releases{},resets{},rebases{},paced{},inside{},weapon_stops{};double corr_max{},step_max{},depth_max{};
        std::uint64_t off[6]{};};   // 2026-12-05 (headset v1643: solves 0 on both sides): why side k met no weapon field: knob, other side unarmed, no solid, own side authored, heavy, untracked
    std::uint64_t early_returns[2]{};   // update_solid left before the field pass: [0] a non-finite side or dt, [1] a side untracked
    FieldStats field_stats[2]{};std::uint64_t solid_held_frames[2]{};   // [k]: frames side k's weapon solid was held over (missing that frame)
    // field_fingers: the 15 finger capsules join the palm's in the solve (build/weapon-solid-palm-only: the palm alone; the fingers then stop
    // on the weapon only through the curl solver's weapon capsule).
    inline static bool field_fingers=true;
    static constexpr double solid_fall_rate=.4,solid_turn_rate=.5;   // m/s: how fast the correction shrinks / turns (a rate, not a step per frame); 2026-12-05 turn 1.5 -> .5: palms sliding on each other turned it 11 mm in one frame (tests/hand_smooth_lab.cpp (A))
    const WeaponSolid* hand_solid(unsigned k) const noexcept {return k<2 && (hand_field_[k] || (armed_yield_ && yield_==1-static_cast<int>(k)))?&hsol_[k]:nullptr;}   // v1650: an armed hand = weapon + hand   // v1649: side k as the solid the other hand slides on (finger guard)
    bool gliding(unsigned k) const noexcept {return k<2 && glide_now_[k];}
    HwcResult update_solid(const HwcSide (&s)[2],double dt,bool weapon_pairs=true) noexcept {
        HwcResult out;
        if(!finite_side(s[0]) || !finite_side(s[1]) || !std::isfinite(dt)) {++early_returns[0];return out;}
        dt=std::max(0.,dt);cooldown_=std::max(0.,cooldown_-dt);
        if(!s[0].tracked || !s[1].tracked) {++early_returns[1];release_solid();return out;}
        hold_solids(s);
        const unsigned sg0=side_sig(s[0]),sg1=side_sig(s[1]);   // a slot that appears, disappears or changes meaning: nothing engaged survives it
        if(sg0!=sig_[0] || sg1!=sig_[1]) {engaged_.reset();seen_.reset();sig_[0]=sg0;sig_[1]=sg1;}
        const double dtc=dt>0?std::min(dt,.1):1./90;
        const double va=dt>0?1-std::exp(-dt/solid_vel_s):1.;
        for(int k=0;k<2;++k) vlp_[k]=vlp_[k]+(s[k].vel[0]-vlp_[k])*va;
        hand_solids(s);
        struct Ev {double depth;int idx;};
        static constexpr int cands=128;Ev top[cands]{};int nt=0;
        double best=0;int bi=-1,bj=-1;Vec3 bn{},bp{};
        double leg_best=0;int li=-1,lj=-1;Vec3 ln{},lsw{};
        std::bitset<slots*slots> seen_now;
        for(int i=0;i<slots;++i) {
            HwcCapsule A;if(!slot_cap(s[0],i,A)) continue;
            for(int j=0;j<slots;++j) {
                HwcCapsule B;if(!slot_cap(s[1],j,B)) continue;
                const int idx=i*slots+j;const int cls=classify(s,i,j,weapon_pairs);
                if(cls==0) {engaged_[idx]=false;continue;}
                if(length((A.a+A.b)-(B.a+B.b))*.5>.5*(length(A.b-A.a)+length(B.b-B.a))+A.radius+B.radius+solid_release) {engaged_[idx]=false;continue;}   // bounding spheres apart
                seen_now[idx]=true;
                Vec3 c0,c1;
                if(cls==1) {   // legacy pair: current normal, deepest only (B, v1603b: a pair that switched rule drops its engaged bit)
                    engaged_[idx]=false;
                    closest(A,B,c0,c1);Vec3 n=c1-c0;const double d=length(n);n=d>1e-9?n*(1./d):fallback_normal(A,B);double pen=A.radius+B.radius-d;Vec3 sw{};
                    // 2026-12-05 swept: a fast swing crosses a 4.5 cm forearm / hand in one frame, so the pair is also read at the pose half a frame back
                    // (the side it came from); that normal, measured at the current pose, pushes the weapon back out the way it entered (up to solid_cap).
                    if((i==17||j==17) && dt>0) {
                        HwcCapsule A2=A,B2=B;const Vec3 sa=vel_of(s[0],kind_of(i))*(-.5*dtc),sb=vel_of(s[1],kind_of(j))*(-.5*dtc);
                        A2.a=A.a+sa;A2.b=A.b+sa;B2.a=B.a+sb;B2.b=B.b+sb;
                        Vec3 m0,m1;closest(A2,B2,m0,m1);Vec3 mn=m1-m0;const double md=length(mn);
                        if(A.radius+B.radius-md>0 && md>1e-9) {
                            mn=mn*(1./md);const double pm=A.radius+B.radius-dot(c1-c0,mn);
                            if(pm>pen) {pen=pm;n=mn;sw=mn;}
                        }
                    }
                    if(pen>leg_best) {leg_best=pen;li=i;lj=j;ln=n;lsw=sw;}
                    if(pen>best) {best=pen;bi=i;bj=j;bn=n;bp=(c0+c1)*.5;}
                    continue;
                }
                const bool lat=latched(i,j);Vec3 n,cur;const double depth=eval(idx,lat,A,B,n,cur,c0,c1);
                if(lat) {
                    if(engaged_[idx]) {
                        const Vec3 dn=c1-c0;
                        if(depth<-solid_release || -dot(dn,pn_[idx])>solid_cap) engaged_[idx]=false;   // cleared, or more than the cap past crossing: let go
                        else if(dot(cur,pn_[idx])>0) {   // centres on the entry side: far enough apart the normal is well defined and followed at once
                            // D (v1603b): the latch follows the true normal by the same fade eval() uses (0 below rs/4, 1 from rs/2): no snap, so the depth stays continuous
                            const double rs2=A.radius+B.radius,wf=std::clamp((length(dn)-.25*rs2)/(.25*rs2),0.,1.);
                            pn_[idx]=unit(pn_[idx]*(1-wf)+cur*wf);
                        }
                    } else if(depth>0) {
                        engaged_[idx]=true;pn_[idx]=cur;pw_[idx]=split(s,i,j,false);
                        // first seen already deep, after being seen clear: the hands moved along the normal's way, the centres have crossed - latch the way it came
                        if(seen_[idx] && depth>.5*(A.radius+B.radius) && dot(cur,vlp_[1]-vlp_[0])>.3) pn_[idx]=cur*-1;
                    }
                }
                if(depth>0) {
                    if(depth>best) {best=depth;bi=i;bj=j;bn=n;bp=(c0+c1)*.5;}
                    if(nt<cands) top[nt++]={depth,idx};   // scan order, not depth order: a fixed Gauss-Seidel order keeps the sum continuous in the poses
                }
            }
        }
        seen_=seen_now;
        // Gauss-Seidel: palm/forearm pairs first, then the finger pairs (whose RISE is eased below), each measured with the offsets of the ones before.
        Vec3 acc[2]{},accf[2]{};
        for(int pass=0;pass<2;++pass) for(int e=0;e<nt;++e) {
            const int i=top[e].idx/slots,j=top[e].idx%slots;const bool fing=(i>=2&&i<17)||(j>=2&&j<17);
            if(fing!=(pass==1)) continue;
            HwcCapsule A,B;slot_cap(s[0],i,A);slot_cap(s[1],j,B);
            A.a=A.a+acc[0];A.b=A.b+acc[0];B.a=B.a+acc[1];B.b=B.b+acc[1];
            Vec3 n,cur,c0,c1;const bool lat=latched(i,j);const double depth=eval(top[e].idx,lat,A,B,n,cur,c0,c1);
            if(depth<=0) continue;
            const double w0=lat?(s[0].heavy!=s[1].heavy?(s[0].heavy?0.:1.):pw_[top[e].idx]):split(s,i,j,true);
            const Vec3 d0=n*(-depth*w0),d1=n*(depth*(1.-w0));acc[0]=acc[0]+d0;acc[1]=acc[1]+d1;
            if(fing) {accf[0]=accf[0]+d0;accf[1]=accf[1]+d1;}
        }
        Vec3 legc[2]{};
        if(li>=0) {   // the v1065 rule: forearm pair -> the hand/weapon side takes all, else the faster side yields less; 5 cm
            // A (v1603b): measured AFTER the solid offsets (a support hand under a pistol must not be pushed twice for one contact); skipped once they cleared it
            HwcCapsule LA,LB;slot_cap(s[0],li,LA);slot_cap(s[1],lj,LB);LA.a=LA.a+acc[0];LA.b=LA.b+acc[0];LB.a=LB.a+acc[1];LB.b=LB.b+acc[1];
            Vec3 q0,q1;closest(LA,LB,q0,q1);Vec3 qn=q1-q0;const double qd=length(qn);qn=qd>1e-9?qn*(1./qd):fallback_normal(LA,LB);
            leg_best=LA.radius+LB.radius-qd;ln=qn;
            if(length(lsw)>0) {const double ps=LA.radius+LB.radius-dot(q1-q0,lsw);if(ps>leg_best) {leg_best=ps;ln=lsw;}}
            if(leg_best>0) {
            const double v0=length(vel_of(s[0],kind_of(li))),v1=length(vel_of(s[1],kind_of(lj)));
            const bool hh=!legacy_contact_mass && s[0].heavy && s[1].heavy && !s[0].legacy && !s[1].legacy;   // v1653: two armed hands: the side that moves into the other yields, the still one is heavy
            const double w0=hh?(v0+react_still)/(v0+v1+2*react_still):lj==18?1.:li==18?0.:(v1+.5)/(v0+v1+1.);
            const double lc=(li>=17||lj>=17)?solid_cap:legacy_cap;double m0=leg_best*w0,m1=leg_best*(1.-w0);
            if(hh) {const double c0=react_soft(m0),c1=react_soft(m1);const double ex0=m0-c0,ex1=m1-c1;m0=c0+ex1;m1=c1+ex0;}   // each armed side moves at most the soft cap; the surplus goes to the other side
            legc[0]=capn(ln*(-m0),lc);legc[1]=capn(ln*m1,lc);   // 12 cm (was 5): a blade or barrel in a forearm is pushed all the way out
            }
        }
        if(!legacy_contact_mass && s[0].heavy && s[1].heavy && !s[0].legacy && !s[1].legacy) {   // v1653: two armed hands: each side moves at most the soft cap; the surplus goes to the other (the hand that moved into it)
            const double m0=length(acc[0]),m1=length(acc[1]);
            if(m0>react_knee && m0>=m1) {const double c=react_soft(m0);const Vec3 u=acc[0]*(1./m0);acc[0]=u*c;acc[1]=acc[1]-u*(m0-c);}
            else if(m1>react_knee) {const double c=react_soft(m1);const Vec3 u=acc[1]*(1./m1);acc[1]=u*c;acc[0]=acc[0]-u*(m1-c);}
        }
        const double kf=dt>0?1-std::exp(-dt/solid_finger_s):1.;
        for(int k=0;k<2;++k) {
            // finger contacts rise through a one-pole (the curl solver folds the fingers over the next frames); palm, forearm and legacy are immediate
            if(length(accf[k])<=length(fil_[k])) fil_[k]=accf[k];else fil_[k]=fil_[k]+(accf[k]-fil_[k])*kf;
            Vec3 t=acc[k]-accf[k]+fil_[k]+legc[k];const double m=length(t);
            if(m>solid_cap) t=t*(solid_cap/m);   // a hard cap
            // backlash, not a staircase: a fall or a turn follows the target at a 1 mm distance (a push INTO the contact follows exactly, and a
            // vanished contact is not held)
            Vec3 e=t-out_[k];const double el=length(e);const double lo0=length(out_[k]);
            if(length(t)>1e-6 && lo0>=1e-9 && dot(e,out_[k])<=0) t=el>solid_deadband?out_[k]+e*((el-solid_deadband)/el):out_[k];
            // rise at once only along the current correction (and from nothing); a shrink or a turn is rate limited (rates, not frame steps)
            e=t-out_[k];const double lo=length(out_[k]);
            if(lo<1e-9) {const double tl=length(t),mr=solid_rise_rate>0?solid_rise_rate*dtc:1e9;out_[k]=tl>mr?t*(mr/tl):t;}
            else {
                const Vec3 u=out_[k]*(1./lo);const double dp=dot(e,u);Vec3 perp=e-u*dp;const double pl=length(perp),mt=solid_turn_rate*dtc,mf=solid_fall_rate*dtc;
                if(pl>mt) perp=perp*(mt/pl);
                const double mr=solid_rise_rate>0?solid_rise_rate*dtc:1e9;
                out_[k]=out_[k]+u*(dp>0?std::min(dp,mr):-std::min(-dp,mf))+perp;
            }
            out.correction[k]=out_[k];
        }
        fnew_=false;{Vec3 add[2]{};field_proxy(s,out_,dtc,add);for(int k=0;k<2;++k) out.correction[k]=out.correction[k]+(legacy_contact_mass?add[k]:react_yield_[k]+react_filter(k,s,out.correction[k],add[k]-react_yield_[k],dtc));}   // v1653: the field's share (slide, push-out, upper-arm yield) goes through the reaction filter; the pair stage's own correction (a blade put back out of a forearm) does not
        const bool any=engaged_.any() || fs_[0].touching || fs_[1].touching;
        out.contact=best>0 || any;out.depth=best;
        if(bi>=0) {
            out.forearm=kind_of(bi)==2||kind_of(bj)==2;out.weapons=is_weapon(s[0],kind_of(bi)) && is_weapon(s[1],kind_of(bj));
            if(!in_contact_ && cooldown_<=0) {
                const double rel=length(vel_of(s[0],kind_of(bi))-vel_of(s[1],kind_of(bj)));
                const bool blade=(kind_of(bi)==1 && s[0].weapon_is_blade) || (kind_of(bj)==1 && s[1].weapon_is_blade);
                out.event=HwcEvent{bp,bn,rel,out.weapons && blade && rel>=clash_speed};cooldown_=rearm_seconds;
            }
        } else if(fnew_ && !in_contact_ && cooldown_<=0) {out.event=HwcEvent{fnew_p_,fnew_n_,fnew_v_,false};cooldown_=rearm_seconds;}
        in_contact_=any||best>0;
        return out;
    }
    // v1645: the counters survive (v1644's status showed only the ~27 s after the last reset: "0 solves" was unreadable)
    void reset() noexcept {HandWeaponContact n{};std::copy(std::begin(field_stats),std::end(field_stats),n.field_stats);std::copy(std::begin(solid_held_frames),std::end(solid_held_frames),n.solid_held_frames);
        std::copy(std::begin(early_returns),std::end(early_returns),n.early_returns);*this=n;}
private:
    static constexpr int slots=19;   // 0..16 hand (palm, fingers), 17 weapon, 18 forearm
    std::bitset<slots*slots> engaged_{};Vec3 pn_[slots*slots]{};double pw_[slots*slots]{};Vec3 vlp_[2]{},out_[2]{},fil_[2]{};std::bitset<slots*slots> seen_{};unsigned sig_[2]{};
    bool in_contact_{},last_forearm_{};double cooldown_{},last_depth_{};Vec3 last_[2]{};
    static int kind_of(int slot) noexcept {return slot<17?0:slot==17?1:2;}
    static bool slot_cap(const HwcSide& s,int slot,HwcCapsule& c) noexcept {
        if(slot<17) {if(s.solid_n?static_cast<unsigned>(slot)>=s.solid_n:slot>0) return false;c=s.solid_n?s.solid[slot]:s.part[0];return true;}
        if(slot==17) {if(!s.has_weapon) return false;c=s.part[1];return true;}
        if(!s.has_forearm) return false;c=s.forearm;return true;
    }
    static unsigned side_sig(const HwcSide& s) noexcept {return s.solid_n|(s.has_weapon?1u<<8:0)|(s.has_forearm?1u<<9:0)|(s.legacy?1u<<10:0);}
    static bool latched(int i,int j) noexcept {return (i<2||i==18) && (j<2||j==18);}   // palm and forearm slots only
    // 0 skip, 1 v1065 rule, 2 solid
    int classify(const HwcSide (&s)[2],int i,int j,bool weapon_pairs) const noexcept {
        const bool fi=i>=2&&i<17,fj=j>=2&&j<17;
        if(fi&&fj) return 0;
        if(yield_>=0 && (i<17||i==18) && (j<17||j==18)) return 0;   // v1649: the hands meet through the hand solid (hand_solids)
        if(((i<17 || (i==18 && field_forearm)) && j==17 && field_on(s,0)) || ((j<17 || (j==18 && field_forearm)) && i==17 && field_on(s,1))) return 0;   // H5: the weapon field pass owns it
        if(!weapon_pairs && is_weapon(s[0],kind_of(i)) && is_weapon(s[1],kind_of(j))) return 0;
        // C (v1603b): v1065 had no forearm pair, so an authored side, a worn Voltaic or two heavy hands skip it (a one-sided push is wrong)
        if(i==18&&j==18) return (s[0].legacy||s[1].legacy||s[0].forearm_weapon||s[1].forearm_weapon||(s[0].heavy&&s[1].heavy))?0:2;
        if(s[0].legacy||s[1].legacy||i==17||j==17||(i==18&&s[0].forearm_weapon)||(j==18&&s[1].forearm_weapon)) return 1;
        if((i<17&&j==18&&s[0].heavy&&!s[1].heavy)||(j<17&&i==18&&s[1].heavy&&!s[0].heavy)) return 1;
        return 2;
    }
    void release_solid() noexcept {engaged_.reset();seen_.reset();in_contact_=false;out_[0]=out_[1]={};fil_[0]=fil_[1]={};field_clear(0);field_clear(1);hold_[0]=hold_[1]=SolidHold{};yield_=-1;solid_[0]=solid_[1]=nullptr;}
    // ---- the weapon field (H5): side k's hand and forearm capsules against side 1-k's WeaponSolid ----
    // The drawn hand is a proxy that keeps the side it is on (the haptics "god object"): each frame it starts where it was drawn last frame -
    // kept in the weapon's frame, so a moving weapon carries it - and moves toward the goal (the tracked hand plus the pair stage) in steps of
    // at most field_step, each step the least-squares point between the goal and every capsule's contact (Gauss-Newton on |q - goal|^2 +
    // k * sum(phi(depth)^2), phi a smooth hinge: no on/off chatter; the hand rests ~1.5 mm off the surface). A capsule's normal may not reverse
    // between steps, so the proxy cannot pass a 9 mm blade however far the real hand goes; a Gauss-Seidel projection then pushes any capsule
    // still inside straight out. The forearm (wrist to elbow) is one more capsule moved with the hand. Held more than solid_cap from the goal
    // the proxy lets go and the weapon is ignored until the hand is clear of it.
    // v1642 (user, headset: "arms still jump quite a lot when I stroke a weapon"): the PACE. The drawn point moves, against where last frame's
    // drawn point was carried, at most as far as the tracked hand moved (against the weapon) plus field_budget * dt - the surface's corners, a
    // let-go, a weapon whose frame or solid comes and goes all ease out at that pace instead of stepping the hand (a real teleport > 25 cm
    // snaps). The pair stage's own change passes through unpaced. A held-back hand can sit inside the surface for a few frames (lab: mm).
    static constexpr double field_step=.004,field_teleport=.25,field_rebase=.01,field_k=1e6,field_soft=.0015,field_forearm_r=.035;
    static constexpr int field_iterations=8;
    static constexpr unsigned field_caps_max=HwcSide::solid_max+1;
    struct FieldSide {Vec3 rv{};bool have{},released{},touching{},in_near{};Vec3 cn{};double glide_t{-1};Vec3 glide_from{},glide_ctl{};Vec3 ref_local{};Vec3 last_origin{},last_rel{},last_grip{};const void* id{};WeaponSolid lastF{};};
    struct FieldYield {Vec3 q{},latch{};};   // side k's upper arm against side 1-k's weapon: that weapon's offset, the arm capsule's latched normal
    FieldYield fy_[2]{};
    struct FieldPace {bool have{};Vec3 drawn{},tracked{},goal{};};   // last frame's drawn and tracked reference point (world) and pair-stage offset
    FieldSide fs_[2]{};FieldPace fp_[2]{};
    bool fnew_{};Vec3 fnew_p_{},fnew_n_{};double fnew_v_{};   // this frame's first touch of a weapon field (the contact pulse)
    bool field_on(const HwcSide (&s)[2],int k) const noexcept {   // side k's hand meets side 1-k's weapon field (an armed hand too: dual wield)
        const HwcSide& o=s[1-k];
        return !legacy_weapon_solid && s[k].tracked && o.tracked && (o.has_weapon || hand_field_[1-k]) && solid_[1-k] && !s[k].legacy && (field_armed || !s[k].heavy);
    }
    // Each side's weapon solid this frame. A weapon still held whose solid is missing for a frame or a few (its drawn frame not read this
    // frame) keeps the last one, moved with the hand that holds it, for field_hold_frames: else the hand would fall to the capsule rule and
    // back (lab: a 16-25 mm step each time).
    static constexpr int field_hold_frames=12;
    struct SolidHold {bool have{};int age{};WeaponSolid solid{};Vec3 grip{};};
    SolidHold hold_[2]{};const WeaponSolid* solid_[2]{};
    void hold_solids(const HwcSide (&s)[2]) noexcept {
        for(int k=0;k<2;++k) {
            SolidHold& h=hold_[k];solid_[k]=nullptr;
            if(!s[k].has_weapon) {h=SolidHold{};continue;}
            if(s[k].weapon_solid && s[k].weapon_solid->valid()) {h.have=true;h.age=0;h.solid=*s[k].weapon_solid;h.grip=s[k].part[0].a;solid_[k]=s[k].weapon_solid;continue;}
            if(h.have && h.age<field_hold_frames) {++h.age;h.solid.origin=h.solid.origin+(s[k].part[0].a-h.grip);h.grip=s[k].part[0].a;solid_[k]=&h.solid;++solid_held_frames[k];}
            else h=SolidHold{};
        }
    }
    // v1649: two bare hands. A latch (while the hands are within .5 m) picks the side that yields: the non-heavy one against a heavy hand, else the faster one at the latch;
    // the other hand (palm, fingers, forearm at its tracked pose) becomes a capsule solid for it: the weapon field's keep-last-valid, slide, push-out, ghost cap and glide.
    int yield_{-1};bool hand_field_[2]{};bool armed_yield_{};WeaponSolid hsol_[2]{};
    // v1650 (user: "no weapon jumps"): one hand holds a weapon (or wears the Voltaic), the other is bare: the bare hand always yields and the
    // armed hand's palm, fingers and forearm join the weapon's own solid (same frame, same id: the field's latches survive the hands nearing),
    // so the bare hand slides on weapon + hand as one surface instead of the old capsule pair rules (lab: their 10-13 mm jumps by the Voltaic).
    // build/legacy-armed-pair: the old pair rules for this case (legacy_armed_pair, public).
    void hand_solids(const HwcSide (&s)[2]) noexcept {
        hand_field_[0]=hand_field_[1]=false;
        if(legacy_pair_stage || legacy_weapon_solid || s[0].legacy || s[1].legacy) {yield_=-1;armed_yield_=false;return;}
        const bool a0=s[0].has_weapon||s[0].forearm_weapon,a1=s[1].has_weapon||s[1].forearm_weapon;int W=-1;
        if(a0||a1||solid_[0]||solid_[1]) {
            if(legacy_armed_pair || a0==a1) {yield_=-1;armed_yield_=false;return;}
            W=a0?0:1;
            if(!solid_[W] || solid_[1-W] || s[1-W].heavy) {yield_=-1;armed_yield_=false;return;}
        } else if(armed_yield_) {yield_=-1;armed_yield_=false;}
        if(length(hand_ref(s[0])-hand_ref(s[1]))>.5) {yield_=-1;armed_yield_=false;return;}
        if(W>=0) {yield_=1-W;armed_yield_=true;}
        else if(yield_<0) {
            const double v0=length(vlp_[0]),v1=length(vlp_[1]);
            if(s[0].heavy!=s[1].heavy) yield_=s[0].heavy?1:0;
            else if(std::max(v0,v1)>=.05 || length(hand_ref(s[0])-hand_ref(s[1]))<.12) yield_=v0>=v1?0:1;   // both still and apart: undecided (the old pair rules stay)
            else return;
        }
        const int imm=1-yield_;WeaponSolid& h=hsol_[imm];
        if(W>=0) {h=*solid_[W];h.tag=solid_[W]->id();}
        else {h=WeaponSolid{};h.origin=s[imm].part[0].a;h.ax[0]={1,0,0};h.ax[1]={0,1,0};h.ax[2]={0,0,1};h.scale=1;h.tag=&hsol_[imm];}
        const auto add=[&](Vec3 a,Vec3 b,double r) {if(h.ncap<WeaponSolid::cap_max) {h.ca[h.ncap]=h.local(a);h.cb[h.ncap]=h.local(b);h.cr[h.ncap]=static_cast<float>(r/h.scale);++h.ncap;}};
        for(unsigned c=0;c<hand_slots(s[imm]);++c) {HwcCapsule cp;if(slot_cap(s[imm],static_cast<int>(c),cp)) add(cp.a,cp.b,cp.radius);}
        if(field_forearm && s[imm].has_forearm) add(s[imm].forearm.a,s[imm].forearm.b,std::min(s[imm].forearm.radius,field_forearm_r));
        if(!h.valid()) {yield_=-1;armed_yield_=false;return;}
        solid_[imm]=&h;hand_field_[imm]=W<0;
    }
    void field_clear(int k) noexcept {fs_[k]=FieldSide{};fp_[k]=FieldPace{};fy_[k]=FieldYield{};}
    static unsigned hand_slots(const HwcSide& s) noexcept {return s.solid_n?std::min(s.solid_n,field_fingers?17u:2u):1u;}
    static Vec3 hand_ref(const HwcSide& s) noexcept {return s.solid_n?s.solid[0].a:s.part[0].a;}
    // The capsules that meet the other weapon: the hand's, then the forearm's (thinner than the pair stage's 4.5 cm: the drawn forearm).
    static unsigned field_caps(const HwcSide& h,HwcCapsule* out) noexcept {
        unsigned n=0;for(unsigned c=0;c<hand_slots(h);++c) slot_cap(h,static_cast<int>(c),out[n++]);
        if(field_forearm && h.has_forearm) {out[n]=h.forearm;out[n].radius=std::min(h.forearm.radius,field_forearm_r);out[n].bw=field_elbow_follow;++n;}
        return n;
    }
    // One capsule against the field: its depth (radius - least field over samples every 6 mm) and its way out, the field's normal averaged
    // over the samples inside radius + 4 mm, each weighted by how far inside (continuous as the capsule rolls from one face onto another).
    static bool capsule_contact(const WeaponSolid& F,Vec3 a,Vec3 b,double r,double& depth,Vec3& n,Vec3& at) noexcept {
        constexpr double margin=.004;const double len=length(b-a);
        if(F.field((a+b)*.5)>.5*len+r+.03) return false;   // far (the field is about a distance)
        const int m=std::clamp(static_cast<int>(std::ceil(len/.006)),2,48);Vec3 sum{};double fmin=1e9;
        for(int i=0;i<=m;++i) {
            const Vec3 p=a+(b-a)*(static_cast<double>(i)/m);Vec3 g;const double f=F.eval(p,g);
            if(f<fmin) {fmin=f;at=p;}
            const double w=r+margin-f;if(w>0) sum=sum+g*w;
        }
        depth=r-fmin;const double l=length(sum);
        if(!(l>1e-12)) return false;
        n=sum*(1./l);return true;
    }
    // Moves offset q (of the whole hand) toward goal; true if any capsule was in contact. latch: each capsule's last normal (0: none).
    static bool field_solve(const WeaponSolid& F,const HwcCapsule* caps,unsigned nc,Vec3& q,Vec3 goal,Vec3 (&latch)[field_caps_max],Vec3* pt,Vec3* pn) noexcept {
        bool any=false;
        for(int it=0;it<field_iterations;++it) {
            double A[3][3]{{1,0,0},{0,1,0},{0,0,1}};Vec3 rhs=goal-q;bool act=false;double clr=1e9;   // clr: the least clearance of any capsule (m)
            for(unsigned c=0;c<nc;++c) {
                const HwcCapsule& C=caps[c];double depth=0;Vec3 n{},at{};
                if(!capsule_contact(F,C.a+q,C.b+q*C.bw,C.radius,depth,n,at)) {
                    latch[c]={};const Vec3 a2=C.a+q,b2=C.b+q*C.bw;const double ln2=length(b2-a2),fm=F.field((a2+b2)*.5);
                    clr=std::min(clr,fm>.5*ln2+C.radius+.03?fm-.5*ln2-C.radius:.004);continue;}
                clr=std::min(clr,-depth);
                if(length(latch[c])>.5 && dot(n,latch[c])<0) n=latch[c];   // past the middle within one step: keep the side it came from
                latch[c]=n;
                if(depth<=-field_soft) continue;
                const double phi=depth>=field_soft?depth:(depth+field_soft)*(depth+field_soft)/(4*field_soft),dphi=depth>=field_soft?1.:(depth+field_soft)/(2*field_soft);
                // the contact point moves by (1 - t + bw t) of the hand's offset (t: its place on the capsule; a swivelling elbow end follows less)
                const Vec3 ab=C.b*0+(C.b-C.a);const double abl=dot(ab,ab);const double tt=abl>1e-12?std::clamp(dot(at-(C.a+q),ab)/abl,0.,1.):0.;
                const double wgt=1-tt+C.bw*tt;
                const double nv[3]{n.x*wgt,n.y*wgt,n.z*wgt};
                for(int r=0;r<3;++r) for(int s2=0;s2<3;++s2) A[r][s2]+=field_k*dphi*dphi*nv[r]*nv[s2];
                rhs=rhs+n*(wgt*field_k*dphi*phi);act=act||depth>0;
                if(!any && pt) {*pt=at;*pn=n;}
            }
            any=any||act;
            Vec3 d=solve3(A,rhs);const double l=length(d);
            if(!finite(d)) break;
            const double stp=legacy_follow?field_step:std::max(field_step,std::min(.8*clr,.5));   // v1652: a step the clearance allows cannot cross a surface
            if(l>stp) d=d*(stp/l);
            q=q+d;
            if(l<1e-5) break;
        }
        // whatever is still inside is pushed straight out (up to ten sweeps: a hand wedged in a corner, the crossbow's stock by the bow)
        for(int sw=0;sw<10;++sw) {bool pushed=false;
            for(unsigned c=0;c<nc;++c) {double d=0;Vec3 n,at;
                if(capsule_contact(F,caps[c].a+q,caps[c].b+q*caps[c].bw,caps[c].radius,d,n,at) && d>1e-5) {
                    if(length(latch[c])>.5 && dot(n,latch[c])<0) n=latch[c];
                    q=q+n*d;pushed=true;}}
            if(!pushed) break;}
        return any;
    }
    // v1650: the capsule (offset q) is inside the weapon's own shape (grid / stations), not only inside the hand capsules joined to it
    static bool weapon_hit(const WeaponSolid& F,const HwcCapsule& c,Vec3 q) noexcept {
        if(!F.grid && !(F.st && F.n>=2)) return false;
        WeaponSolid B=F;B.ncap=0;double d=0;Vec3 n,at;return capsule_contact(B,c.a+q,c.b+q*c.bw,c.radius,d,n,at) && d>field_inside;
    }
    static double deepest(const WeaponSolid& F,const HwcCapsule* caps,unsigned nc,Vec3 q,Vec3& n,unsigned& ci) noexcept {   // v1651: the deepest capsule's depth, normal, index
        double worst=-1;n={};ci=0;for(unsigned c=0;c<nc;++c) {double d=0;Vec3 nn,at;if(capsule_contact(F,caps[c].a+q,caps[c].b+q*caps[c].bw,caps[c].radius,d,nn,at) && d>worst) {worst=d;n=nn;ci=c;}}
        return worst;
    }
    static double field_depth(const WeaponSolid& F,const HwcCapsule* caps,unsigned nc,Vec3 q) noexcept {   // the deepest capsule (m; <= 0 clear)
        double worst=-1;for(unsigned c=0;c<nc;++c) {double d=0;Vec3 n,at;if(capsule_contact(F,caps[c].a+q,caps[c].b+q*caps[c].bw,caps[c].radius,d,n,at)) worst=std::max(worst,d);}
        return worst;
    }
    static Vec3 solve3(const double (&A)[3][3],Vec3 b) noexcept {   // Cramer: A is symmetric positive definite (identity + rank ones)
        const double det=A[0][0]*(A[1][1]*A[2][2]-A[1][2]*A[2][1])-A[0][1]*(A[1][0]*A[2][2]-A[1][2]*A[2][0])+A[0][2]*(A[1][0]*A[2][1]-A[1][1]*A[2][0]);
        if(!(std::abs(det)>1e-300)) return {};
        const auto d=[&](int col) {double M[3][3];for(int r=0;r<3;++r) for(int c=0;c<3;++c) M[r][c]=A[r][c];const double v[3]{b.x,b.y,b.z};for(int r=0;r<3;++r) M[r][col]=v[r];
            return M[0][0]*(M[1][1]*M[2][2]-M[1][2]*M[2][1])-M[0][1]*(M[1][0]*M[2][2]-M[1][2]*M[2][0])+M[0][2]*(M[1][0]*M[2][1]-M[1][1]*M[2][0]);};
        return Vec3{d(0),d(1),d(2)}*(1./det);
    }
    // v1653 (user, headset v1652: "the arm/hand overreacts to contact, can be moved easily by anything; more stable, in place"). The display filter on each
    // hand's TOTAL correction (every path: pair stage, field, upper-arm yield, push-out): (1) two armed hands share a contact (each takes half: before, each
    // retreated the whole depth: ratio 2-3x); (2) an armed / holding hand is heavy: its displacement saturates at react_armed_max (soft knee from react_knee)
    // and arrives through a critically damped spring (react_armed_s); (3) a backlash dead band (react_dead, 3 mm) ignores grazes and tracker noise on a
    // contact: the drawn hand lags the target by at most that, so a resting hand does not jitter and contact does not flicker; (4) contact gone -> the
    // offset spring-relaxes to 0 (free air = the tracked hand). Saturation and dead band leave <= ~3 mm + the saturated excess visual overlap.
    // legacy_contact_mass (build/legacy-contact-mass) skips it all (v1652).
    Vec3 rf_hold_[2]{},rf_vel_[2]{},rf_sm_[2]{};
    Vec3 react_filter(int k,const HwcSide (&s)[2],Vec3 base,Vec3 c,double dt) noexcept {
        Vec3& h=rf_hold_[k];Vec3& v=rf_vel_[k];Vec3& sm=rf_sm_[k];   // h: the held offset from the (pair-stage corrected) tracked hand
        const Vec3 T=hand_ref(s[k])+base;
        const bool heavy=s[k].heavy||s[k].has_weapon;
        const bool eng=fs_[k].touching||fs_[k].in_near||length(c)>react_dead;   // a surface is on the hand; else the field's own spring (the relax after a contact) passes through
        // (no saturation of the field's share: an armed hand blocked by its own stroke must never sink into the weapon - weapon_stroke_lab 17.5 mm)
        if(eng && length(c)<react_hold_max) {   // dead band on the DRAWN point (held in the world while engaged: the tracker's noise along or across the surface is ignored; the walking rig is followed within the band)
            const Vec3 hw=rf_on_[k]?rf_pos_[k]-T:c-c*std::min(1.,react_dead/std::max(1e-9,length(c)));
            const Vec3 e=c-hw;const double el=length(e);
            // never add penetration: a field offset that GROWS past the dead band (the hand pressed deeper) is followed exactly; the band only holds a graze, a shrinking or a sliding offset
            if(length(c)>react_dead && length(c)>length(hw)) h=c;
            else if(!rf_on_[k]) h=Vec3{};
            else h=el>react_dead?c-e*(react_dead/el):hw;
            rf_on_[k]=true;rf_pos_[k]=T+h;}
        else {   // no contact:
            const Vec3 d=c-h;h=length(d)<=1.5*react_dead?c-d*std::exp(-dt/react_free_s):c;if(length(c-h)<1e-5) h=c;rf_on_[k]=false;}   // a hold's residual (<= the dead band) eases out; anything bigger is the field's own step   // the field's own offset: a let-go or a glide is its call, not ours (a lagging filter held a hand inside a weapon swung into it)
        Vec3 o=h;
        if(heavy && react_armed_s>0 && length(h)<length(sm)) {   // release only: SmoothDamp, no overshoot (a rise is immediate: a heavy hand pushed into something must not sink into it while it lags)
            const double om=2./react_armed_s,x=om*dt,ex=1./(1+x+.48*x*x+.235*x*x*x);const Vec3 ch=sm-h,tmp=(v+ch*om)*dt;v=(v-tmp*om)*ex;sm=h+(ch+tmp)*ex;o=sm;}
        else {sm=h;v={};}
        return o;
    }
    static double react_soft(double x) noexcept {if(x<=react_knee) return x;const double w=react_armed_max-react_knee;return react_knee+w*std::tanh((x-react_knee)/w);}
    Vec3 react_yield_[2]{};   // the weapon's yield to the other arm (a weapon is never pushed through an arm): not filtered
    Vec3 rf_pos_[2]{};bool rf_on_[2]{};double rf_idle_[2]{};
    Vec3 flatch_[2][field_caps_max]{};bool glide_now_[2]{};
    // After the pair stage: off[k] is side k's correction so far (out_); returns the field's addition for each side.
    // Pass 1, per side k against side 1-k's weapon: the hand and forearm slide on it (the hand moves); the upper arm by the elbow stops it (the
    // weapon side moves: the weapon cannot be pushed through an arm the player holds still). Pass 2: each side's total paced.
    void field_proxy(const HwcSide (&s)[2],const Vec3 (&off)[2],double dt,Vec3 (&add)[2]) noexcept {
        glide_now_[0]=glide_now_[1]=false;Vec3 want[2]{off[0],off[1]},carry[2]{},yield[2]{};double allow[2]{};bool on[2]{};
        for(int k=0;k<2;++k) {
            FieldSide& st=fs_[k];FieldPace& pc=fp_[k];FieldStats& fst=field_stats[k];
            if(!s[k].tracked) {st=FieldSide{};pc=FieldPace{};continue;}
            const Vec3 T=hand_ref(s[k]);const Vec3 goal=off[k];   // offsets are of the whole hand from its tracked pose
            Vec3 q=goal;const bool was=st.touching;st.touching=false;
            on[k]=field_on(s,k);
            if(!on[k]) {const HwcSide& o=s[1-k];++fst.off[legacy_weapon_solid?0:!o.tracked?5:!o.has_weapon?1:!solid_[1-k]?2:s[k].legacy?3:4];}
            if(!on[k]) {st=FieldSide{};continue;}
            WeaponSolid F=*solid_[1-k];F.origin=F.origin+off[1-k];   // the weapon where it is drawn (pair stage)
            const Vec3 grip=s[1-k].part[0].a+off[1-k],rel=F.origin-grip;
            HwcCapsule caps[field_caps_max];const unsigned nc=field_caps(s[k],caps);
            if(st.id!=F.id()) {if(st.id) ++fst.resets;st=FieldSide{};for(auto& lv:flatch_[k]) lv={};}
            if(st.id && pc.have) {
                // the weapon's motion at last frame's drawn point: it carries a proxy in contact; out of contact it widens the pace (a weapon
                // swung into the arm shoves it as fast as it comes). A frame that jumped against the hand holding it (a frame source switch) or
                // teleported moves it with that hand alone: the hand never follows a frame jump.
                const bool jump=length(rel-st.last_rel)>field_rebase || length(F.origin-st.last_origin)>field_teleport;
                if(jump) ++fst.rebases;
                const Vec3 moved=jump?pc.drawn+(grip-st.last_grip):F.origin+F.world_dir(st.lastF.local(pc.drawn))*F.scale;
                if(!legacy_strength && !legacy_follow) {if(st.in_near) allow[k]=std::min(field_push_rate*dt,std::max(0.,dot((moved-pc.drawn)-(T-pc.tracked),st.cn)));}   // v1652: the offset from the tracked hand persists, no carry; the pace only allows the weapon's own motion into the hand (relative to the tracked hand: walking with it adds nothing)
                else if(!legacy_strength) {const Vec3 m=moved-pc.drawn;carry[k]=st.in_near?capn(st.cn*std::max(0.,dot(m,st.cn)),field_rate*dt):Vec3{};}   // v1651: zero friction - only the push along the contact normal, none out of contact
                else if(st.have) carry[k]=moved-pc.drawn;else allow[k]=length(moved-pc.drawn);
            }
            st.id=F.id();st.last_origin=F.origin;st.last_rel=rel;st.last_grip=grip;st.lastF=F;
            if(st.released && field_depth(F,caps,nc,goal)<=0) {st.released=false;st.have=!legacy_strength && pc.have;for(auto& lv:flatch_[k]) lv={};}   // v1651: re-armed from where the hand was   // let go until clear
            const bool nm=!legacy_strength && !legacy_follow;   // v1652
            const bool gl=nm && st.glide_t>=0;   // on the glide home: the loop below places the hand, the solve stays out of it
            if(gl) {st.have=false;st.in_near=false;q=goal;}
            if(!st.released && !gl) {
                // v1648: a hand held back > 25 cm is not a teleport (only the tracked hand's own jump is)
                Vec3 g2=goal,from0=q;
                if(!nm) {if(st.have && pc.have) {const Vec3 from=pc.drawn+carry[k]-T;if(length(T-pc.tracked)<=field_teleport && length(goal-from)<=solid_cap*8.) q=from;}}
                else if(st.have && pc.have && length(T-pc.tracked)<=field_teleport) {   // the offset from the tracked hand persists and relaxes toward the goal (free air: the tracked hand exactly)
                    const Vec3 from=pc.drawn+carry[k]-pc.tracked;q=from;from0=from;
                    if(field_relax_s>0&&dt>0) {   // critically damped (Unity's SmoothDamp): no speed jump when a held-back hand is let off
                        const double om=2./field_relax_s,xx=om*dt,ex=1./(1+xx+.48*xx*xx+.235*xx*xx*xx);Vec3 ch=from-goal;const double mx=((st.in_near||st.touching)?field_slide_max:field_catch_max)*field_relax_s,cl=length(ch);   // on a surface the hand catches up slower: it slides round an edge, not past it
                        Vec3 cc=cl>mx?ch*(mx/cl):ch;const Vec3 tmp=(st.rv+cc*om)*dt;st.rv=capn((st.rv-tmp*om)*ex,mx/field_relax_s);g2=goal+(ch-cc)+(cc+tmp)*ex;}
                    else g2=goal;}
                st.touching=field_solve(F,caps,nc,q,g2,flatch_[k],&fnew_p_,&fnew_n_);
                ++fst.solves;
                if(!legacy_strength && legacy_follow) {   // v1651: no glide (it ignored the pace); a hand held too far lets go and returns at field_return
                    if(length(q-goal)>field_release) {st.released=true;st.have=false;st.in_near=false;q=goal;++fst.releases;}
                    else {Vec3 dn;unsigned ci=0;st.in_near=deepest(F,caps,nc,q,dn,ci)>-.004;st.cn=dn;}
                } else if((length(q-goal)>(nm?field_release_clear:field_release) && field_depth(F,caps,nc,goal)<=0) || (nm && length(q-goal)>solid_cap*8.)) {   // v1648: held back > 0.45 m with the tracked hand clear of the weapon: glide home (v1652: also when lost)
                    const Vec3 A=T+q,B=T+goal,c=F.centre();Vec3 ab=B-A;const double abl=length(ab);const Vec3 u=abl>1e-9?ab*(1./abl):Vec3{0,0,1};
                    Vec3 perp=(A+B)*.5-c;perp=perp-u*dot(perp,u);double pl=length(perp);if(!(pl>1e-3)) {perp=cross(u,Vec3{0,0,1});pl=length(perp);if(!(pl>1e-3)) {perp=Vec3{1,0,0};pl=1;}}
                    const Vec3 C=c+perp*((F.reach()+.08)/pl);   // the way round: through a point outside the weapon's bounding sphere
                    st.glide_from=A;st.glide_ctl=C*2.-(A+B)*.5;st.glide_t=0;if(nm) {st.glide_from=st.glide_from-T;st.glide_ctl=st.glide_ctl-T;}   // v1652: relative to the tracked hand (the rig keeps moving while it glides)
                    st.released=true;st.have=false;st.in_near=false;q=goal;++fst.releases;++fst.glides;
                } else if(length(q-goal)>solid_cap*8.) {st.released=true;st.have=false;q=goal;++fst.releases;}   // lost (8 x solid_cap, goal inside the weapon): let go
                else if(nm) {Vec3 dn;unsigned ci=0;st.in_near=deepest(F,caps,nc,q,dn,ci)>-.004;st.cn=dn;}
                if(nm && length(from0-goal)<1e-4) st.rv={};
            }
            want[k]=q;
            // the upper arm (elbow side) against the same weapon: the weapon yields (its offset solved as the arm's, negated)
            FieldYield& fy=fy_[k];
            if(field_upper_arm && s[k].has_upper_arm && !hand_field_[1-k]) {
                const HwcCapsule ua=s[k].upper_arm;Vec3 a=fy.q*-1.;Vec3 lat[field_caps_max]{fy.latch};   // the arm's offset = minus the weapon's
                const bool touch=field_solve(F,&ua,1,a,Vec3{},lat,nullptr,nullptr);
                fy.latch=lat[0];
                Vec3 y=a*-1.;
                if(legacy_strength) {if(length(y)>solid_cap) y=y*(solid_cap/length(y));}
                else {   // v1651: the weapon yields to the arm at most field_rate per frame
                    Vec3 dy=y-fy.q;const double dl=length(dy),mr=field_rate*dt;if(dl>mr) dy=dy*(mr/dl);y=fy.q+dy;}
                fy.q=y;if(touch) ++fst.weapon_stops;
            } else fy=FieldYield{};
            if(st.touching && !was && !fnew_) {fnew_=true;if(k==0) fnew_n_=fnew_n_*-1.;fnew_v_=length(s[k].vel[0]-s[1-k].vel[1]);}   // the event's normal points side 0 -> 1
        }
        for(int k=0;k<2;++k) {yield[1-k]=fy_[k].q;react_yield_[1-k]=fy_[k].q;}   // side k's upper arm moves side 1-k's weapon
        for(int k=0;k<2;++k) {
            FieldSide& st=fs_[k];FieldPace& pc=fp_[k];FieldStats& fst=field_stats[k];
            if(!s[k].tracked) continue;
            const Vec3 T=hand_ref(s[k]);const Vec3 goal=off[k];const bool nw=!legacy_strength;
            Vec3 P=T+want[k]+yield[k];
            // v1648: the glide home (a quadratic Bezier A -> ctl -> the tracked hand, field_glide_s, the end follows the tracked hand); no pace on it
            bool gliding=false;
            if(on[k] && st.glide_t>=0) {
                const double gs=nw?field_glide_new:field_glide_s;double u=std::min(1.,st.glide_t/gs);const bool ends=u>=1;if(nw) u=u*u*(3-2*u);const Vec3 B=T+goal;glide_now_[k]=true;   // v1652: eased, so the hand and its fingers are not thrown into the glide
                P=nw?T+st.glide_from*((1-u)*(1-u))+st.glide_ctl*(2*u*(1-u))+goal*(u*u):st.glide_from*((1-u)*(1-u))+st.glide_ctl*(2*u*(1-u))+B*(u*u);gliding=true;
                st.glide_t+=dt;if(ends) st.glide_t=-1;
            }
            // the pace (every frame, field or not: a weapon solid that goes away eases out too)
            Vec3 Pc{};double lim=0;bool pk=false;
            if(!gliding && pc.have && field_budget>0 && dt>0 && length(T-pc.tracked)<=field_teleport && (legacy_strength || legacy_follow || (on[k] && !st.released && (st.in_near || st.touching)))) {   // v1652: the pace is for a hand in contact only
                Pc=pc.drawn+carry[k]+(goal-pc.goal);   // the pair stage's own change passes through unpaced (a blade swept through a forearm is put back at once)
                const double tracked_step=length((T-pc.tracked)-carry[k]);lim=tracked_step+allow[k]+(nw?std::max(0.,std::max(field_budget,field_rate)*dt-length(carry[k])):field_budget*dt)+(nw&&st.released&&length(P-T-goal)>field_release*.25?field_return*dt:0.);pk=true;
                const Vec3 d=P-Pc;const double dl=length(d);
                if(dl>lim) {P=Pc+d*(lim/dl);++fst.paced;}
                fst.step_max=std::max(fst.step_max,(length(P-Pc)-tracked_step-allow[k])*1000);
            }
            // v1648 (H1): the pace may hold a hand back, never leave it inside: whatever is still deeper than field_inside after the pace is pushed
            // straight out along the surface normal (a bulge of the profile, a weapon swung into the hand: at most the depth, a few mm per frame)
            if(on[k] && !st.released && field_push_out) {
                HwcCapsule pc_caps[field_caps_max];const unsigned pn=field_caps(s[k],pc_caps);Vec3 qq=P-T;
                // v1650 (user: "no weapon jumps"): the palm's push-out is a few mm per frame plus the hand's and the weapon's own motion, never a pop
                // (lab: a palm deep in an armed hand's palm popped 60 mm); the forearm's is not limited (a crossbow swept into it must not stay inside)
                const double relm=pc.have?length((T-pc.tracked)-carry[k])+allow[k]+length(carry[k]):0.;
                double budget=field_push_max>0 && pc.have?field_push_max+relm:1e9,fbudget=field_push_max_fore>0 && pc.have?field_push_max_fore+relm:1e9;
                for(int sw=0;sw<6;++sw) {bool pushed=false;
                    for(unsigned c=0;c<pn;++c) {double d=0;Vec3 n,at;
                        if(c>=2 && c<hand_slots(s[k])) continue;   // the fingers curl away (finger_weapon_guard.hpp): a fingertip never shoves the hand
                        if(capsule_contact(st.lastF,pc_caps[c].a+qq,pc_caps[c].b+qq*pc_caps[c].bw,pc_caps[c].radius,d,n,at) && d>field_inside) {
                            if(length(flatch_[k][c])>.5 && dot(n,flatch_[k][c])<0) n=flatch_[k][c];
                            double m=d-.5*field_inside;
                            if(!weapon_hit(st.lastF,pc_caps[c],qq)) {   // the other hand (bare, or an armed hand's palm and forearm): limited; the weapon itself as v1649
                                double& b=c<hand_slots(s[k])?budget:fbudget;m=std::min(m,b);b-=m;if(m<=0) continue;}
                            qq=qq+n*m;pushed=true;++fst.pushed_out;}}
                    if(!pushed) break;}
                P=T+qq;
            }
            if(nw && pk) {   // the rate also bounds the push-out; a hand deeper than 4 mm may exceed it by half the excess depth (a few frames, never a pop)
                double ex=0;if(on[k] && !st.released) {HwcCapsule fc[field_caps_max];const unsigned nf=field_caps(s[k],fc);ex=std::max(0.,field_depth(st.lastF,fc,nf,P-T)-.004)*.5;}
                const Vec3 d=P-Pc;const double dl=length(d);if(dl>lim+ex) P=Pc+d*((lim+ex)/dl);}   // v1651: the push-out never goes past the pace
            add[k]=P-T-off[k];pc={true,P,T,goal};
            if(on[k]) {
                if(!st.released) {st.have=true;st.ref_local=st.lastF.local(P);}
                HwcCapsule caps[field_caps_max];const unsigned nc=field_caps(s[k],caps);
                const double dep=field_depth(st.lastF,caps,nc,P-T);
                if(dep>.001) {++fst.inside;fst.depth_max=std::max(fst.depth_max,dep*1000);}
            }
            fst.corr_max=std::max(fst.corr_max,length(add[k])*1000);
        }
    }
    // Depth of one pair. Latched (palm/forearm) engaged pairs: crossed centres use the latch, axes that nearly meet (d < rs/2) fade from it to the
    // current normal between d = rs/4 and rs/2 (continuous: depth = rs - dn.dir). Everything else: the current normal, no memory.
    double eval(int idx,bool lat,const HwcCapsule& A,const HwcCapsule& B,Vec3& n,Vec3& cur,Vec3& c0,Vec3& c1) const noexcept {
        closest(A,B,c0,c1);const Vec3 dn=c1-c0;const double d=length(dn),rs=A.radius+B.radius;
        if(!lat || !engaged_[idx]) {cur=n=d>1e-9?dn*(1./d):fallback_normal(A,B);return rs-d;}
        const Vec3 pn=pn_[idx];cur=d>1e-9?dn*(1./d):pn;Vec3 use=cur;double w=std::clamp((d-.25*rs)/(.25*rs),0.,1.);
        if(dot(dn,pn)<0) {use=pn;w=0;} else w*=std::clamp(dot(cur,pn),0.,1.);   // D (v1603b): the fade follows the turn, so the switch at 90 degrees is continuous
        Vec3 dir=pn*(1-w)+use*w;const double dl=length(dir);dir=dl>1e-9?dir*(1./dl):pn;
        n=dir;return rs-dot(dn,dir);
    }
    // Who yields (side 0's share): a heavy hand (weapon, held thing, carry) never; forearm against forearm 50/50; a forearm pair: the hand side
    // takes all; else the faster side yields less (100 ms low-passed speeds). Latched pairs freeze it at entry (heavy is re-read every frame).
    double split(const HwcSide (&s)[2],int i,int j,bool) const noexcept {
        if(s[0].heavy!=s[1].heavy) return s[0].heavy?0.:1.;
        if(!legacy_contact_mass && s[0].heavy && s[1].heavy) {const double v0=length(vlp_[0]),v1=length(vlp_[1]);return (v0+react_still)/(v0+v1+2*react_still);}   // v1653: the hand moving into the other yields, the still armed hand is heavy
        const int ki=kind_of(i),kj=kind_of(j);
        if(ki==2&&kj==2) return .5;
        if(kj==2) return 1.;
        if(ki==2) return 0.;
        const double v0=length(vlp_[0]),v1=length(vlp_[1]);return (v1+.5)/(v0+v1+1.);
    }
    static bool has_part(const HwcSide& s,int k) noexcept {return k==0||(k==1&&s.has_weapon)||(k==2&&s.has_forearm);}
    static bool is_weapon(const HwcSide& s,int k) noexcept {return k==1 || (k==2 && s.forearm_weapon);}
    static const HwcCapsule& part_of(const HwcSide& s,int k) noexcept {return k==2?s.forearm:s.part[k];}
    static Vec3 vel_of(const HwcSide& s,int k) noexcept {return k==2?Vec3{}:s.vel[k];}
    static bool finite_side(const HwcSide& s) noexcept {
        for(unsigned i=0;i<s.solid_n && i<HwcSide::solid_max;++i) if(!finite(s.solid[i].a)||!finite(s.solid[i].b)||!std::isfinite(s.solid[i].radius)) return false;
        for(int i=0;i<2;++i) if(!finite(s.part[i].a)||!finite(s.part[i].b)||!finite(s.vel[i])||!std::isfinite(s.part[i].radius)) return false;
        if(s.has_forearm && (!finite(s.forearm.a)||!finite(s.forearm.b)||!std::isfinite(s.forearm.radius))) return false;
        return true;
    }
    static Vec3 capn(Vec3 v,double m) noexcept {const double l=length(v);return l>m?v*(m/l):v;}
    static Vec3 cap(Vec3 v) noexcept {const double l=length(v);return l>max_correction?v*(max_correction/l):v;}
    static Vec3 fallback_normal(const HwcCapsule& a,const HwcCapsule& b) noexcept {   // exactly intersecting axes
        Vec3 n=cross(a.b-a.a,b.b-b.a);double l=length(n);
        if(l<1e-9) {n=cross(a.b-a.a,Vec3{0,0,1});l=length(n);}
        if(l<1e-9) {n=Vec3{1,0,0};l=1;}
        return n*(1./l);
    }
    // Closest points of two segments (Ericson, Real-Time Collision Detection 5.1.9); parallel-safe.
    static void closest(const HwcCapsule& A,const HwcCapsule& B,Vec3& c1,Vec3& c2) noexcept {
        const Vec3 d1=A.b-A.a,d2=B.b-B.a,r=A.a-B.a;
        const double a=dot(d1,d1),e=dot(d2,d2),f=dot(d2,r);double s=0,t=0;
        if(a<=1e-12 && e<=1e-12) {}
        else if(a<=1e-12) t=std::clamp(f/e,0.,1.);
        else {
            const double c=dot(d1,r);
            if(e<=1e-12) s=std::clamp(-c/a,0.,1.);
            else {
                const double b=dot(d1,d2),den=a*e-b*b;
                s=den>1e-12*a*e?std::clamp((b*f-c*e)/den,0.,1.):0.;   // parallel: any s, pick the start
                t=(b*s+f)/e;
                if(t<0) {t=0;s=std::clamp(-c/a,0.,1.);} else if(t>1) {t=1;s=std::clamp((b-c)/a,0.,1.);}
            }
        }
        c1=A.a+d1*s;c2=B.a+d2*t;
    }
};
}
