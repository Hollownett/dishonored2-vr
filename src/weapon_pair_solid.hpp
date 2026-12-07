#pragma once
// 2026-12-06 (v1651, workstream B; user, headset v1650: "my crossbow or gun in a right hand doesn't collide with a gun in a left hand; same with a
// sword in a left hand"): weapon against weapon through the REAL shapes. Until now two held weapons met only through the capsule pair rule of
// hand_weapon_contact.hpp (weapon_pair_frames). Here both weapons are WeaponSolid (the composed grid with its upgrade parts, or the station / capsule
// fallback), the surface points of each are tested against the OTHER's field both ways, and the separation is shared between the two weapons'
// hands (the lighter / faster one yields more).
//
// Strength rules (plan v1651, user correction: NO pass-through): the weapons block each other rigidly at any push; only past `release` (0.45 m) the
// pair lets go; the correction moves at most `rise` / `fall` mm per frame (4 / 3 at 90 Hz; a side lagging > 4 mm behind its target catches up at
// <= 12 mm per frame so the block holds); it acts along the contact normal only (zero friction: no carry along
// the surface); the contact normal is kept while the contact lasts, so a thin blade the other weapon is pushed deep into does not flip it out the
// far side (the push is then measured by marching along the kept normal).
//
// The target is computed from the UNCORRECTED poses every frame (stateless), the applied correction chases it under the rate caps: when the tracked
// weapons part the target is zero and the correction relaxes by itself. Pure: no engine access, no allocation after warm-up.
#include "weapon_solid.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <unordered_set>
#include <memory>
#include <vector>

namespace d2vr {
using PairPoints=std::vector<std::array<float,3>>;   // model-frame surface points (weapon_parts.hpp SurfacePoints is this type)

struct WeaponPairParams {
    double release{.45};       // a separation this large lets the pair go (safety)
    double catch_up{.012};
    double rise{.0040},fall{.0030};   // m per frame at 90 Hz (scaled by dt)
    double skin{.0015};        // the surfaces are kept this far apart
    double march_max{.12};     // the kept-normal exit march
    unsigned keep_frames{8};   // a contact gap shorter than this keeps the normal
    double voxel{.006};        // sample thinning
    // v1653 (plan W): the hand model. The per-side offset from the tracked pose follows the target through a critically damped spring (smooth time
    // `relax_s`), a hard floor keeps the surfaces at most `pen_tol` into each other, the yield share is by STABILITY (the side moving into the other
    // yields; a held weapon is heavy), not by speed. legacy = true restores the v1651/v1652 rate-capped rigid block. build/legacy-weapon-pair.
    bool legacy{false};
    double relax_s{.04},rise_speed{3.5},fall_speed{.9};   // spring smooth time (s); speed caps rising / relaxing (m/s)
    double pen_tol{.0025};     // the most the surfaces may be into each other beyond `skin` while held
    double floor_rise{.006};   // m per frame the floor may rise
    double still_floor{.12};   // m/s of approach below this is "held still" (tracker noise)
    // v1658 (W3; user, headset v1657: "the sword just goes through the gun"): a fast swing moves the weapons further than a thin part is thick in ONE frame
    // (4 m/s = 44 mm at 90 Hz), so the frame's poses see no overlap or only the far side. The relative motion since last frame is swept: the
    // poses a fraction back are tested, the first contact gives the normal and the depth is the entry depth plus the travel since. The floor then rises as fast as the
    // weapons close (it was 6 mm per frame: a 3 m/s stroke sank 60 mm). sweep_min: relative motion per frame below this is not swept.
    double sweep_min{.006},sweep_step{.003};int sweep_max{16};double travel_lat{.03};
    // v1660 (W4; user, headset v1659, third report: "weapons can still go through each other, it should not happen at all"; pair_solid pen_max_mm 51.6): the springs
    // above only CHASE the separation (floor rises 6 mm/frame, a fresh entry 50 mm deep takes 8 frames; a stale-solid frame reset the correction to 0). The final
    // stage is a hard constraint on the DRAWN pair (tracked + the springs' correction): measured by a second solver on the drawn poses (swept from last frame's
    // drawn poses, kept entry normal), and any overlap past `hard_tol` is projected out in full along that normal (split by the stability share), up to `hard_iters` times.
    // hard = false is the v1659 behaviour (lab A/B). stale_hold: frames coast() keeps the correction when a side has no solid, then it relaxes at `fall_speed`.
    bool hard{true};double hard_tol{.001};int hard_iters{8};unsigned stale_hold{12};   // sweep_step: the spacing of the tested poses (a blade is ~4 mm thick)
};

struct WeaponPairSide {const WeaponSolid* solid{};const PairPoints* points{};double weight{1.};Vec3 vel{};};   // weight (legacy): how much this side yields (faster = more); vel: m/s of the tracked weapon relative to the rig (the new split)

struct WeaponPairResult {Vec3 correction[2]{};bool contact{};double depth{};Vec3 normal{};double target_mm[2]{};unsigned samples{};unsigned projections{};double drawn_pen{};bool latched{};Vec3 latch_n{};double latch_h{};};   // projections: hard-stage pushes this frame; drawn_pen (m): the overlap of the DRAWN pair left after them (0 = clear)

class WeaponPairSolver {
public:
    WeaponPairParams p{};
    void reset() {have_prev_=false;ddl_=0;c_[0]=c_[1]={};floor_=0;rv_[0]=rv_[1]={};stale_=0;hn_ok_=false;hprev_ok_=false;hq_=1000;quiet_=1000;have_n_=false;anch_=false;latch_=false;share_=.5;have_share_=false;}
    const Vec3& applied(unsigned s) const {return c_[s];}
    // dt: seconds since the last call. Both solids at their UNCORRECTED poses.
    WeaponPairResult update(const WeaponPairSide& a,const WeaponPairSide& b,double dt) {
        if(!p.legacy) return update_spring(a,b,dt);
        WeaponPairResult out{};
        const double fr=std::clamp(dt*90.,.25,4.);
        const bool ok=a.solid && b.solid && a.solid->valid() && b.solid->valid();
        Vec3 target[2]{};
        if(ok) {
            // yield share of A: the heavier-yielding side moves more; low-passed so a speed change does not twitch the split
            const double wa=std::max(a.weight,1e-3),wb=std::max(b.weight,1e-3),sa=wa/(wa+wb);
            share_=have_share_?share_+(sa-share_)*.2:sa;have_share_=true;
            solve(a,b,out);
            if(out.contact) {
                // v1651 (user: "no pass-through, weapons must block each other"): rigid. The separation is shared by the yield weights and held at the
                // blocking surface however far it grows; only a separation past `release` lets the pair go (the correction then falls back at `fall`).
                if(out.depth<=p.release) {target[0]=out.normal*(out.depth*share_);target[1]=out.normal*(-out.depth*(1-share_));}
                quiet_=0;
            } else if(quiet_<1000) ++quiet_;
        } else if(quiet_<1000) ++quiet_;
        if(quiet_>p.keep_frames) have_n_=false;
        for(unsigned s=0;s<2;++s) {
            Vec3 d=target[s]-c_[s];const double l=length(d);
            const bool rising=length(target[s])>length(c_[s]);
            // a side lagging more than 4 mm behind its target (a fast press) catches up faster, so the block holds (<= 12 mm / frame)
            const double lim=(rising?std::max(p.rise*fr,std::min(l-.004,p.catch_up*fr)):p.fall*fr);
            if(l>lim) d=d*(lim/l);
            c_[s]=c_[s]+d;out.correction[s]=c_[s];out.target_mm[s]=length(target[s])*1000;
        }
        return out;
    }
    // v1653: spring model (see WeaponPairParams)
    WeaponPairResult update_spring(const WeaponPairSide& a,const WeaponPairSide& b,double dt) {
        WeaponPairResult out{};
        const bool ok=a.solid && b.solid && a.solid->valid() && b.solid->valid();
        Vec3 target[2]{};double need_sep=0;
        if(ok) {
            const bool fresh=!have_n_;
            if(p.hard && hn_ok_) latch_release(a.solid->centre()-b.solid->centre());   // v1660: before the measure, so a released latch also drops the measure's own kept contact
            solve(a,b,out);
            if(out.contact) {
                const Vec3 n=out.normal;
                // A leaves along n, B along -n; "moving into the other" = rig-relative velocity against the way it would leave
                const double mva=std::max(0.,dot(a.vel,n*-1.)-p.still_floor),mvb=std::max(0.,dot(b.vel,n)-p.still_floor);
                const double wa=(.05+mva)/(.25+a.solid->reach()),wb=(.05+mvb)/(.25+b.solid->reach()),sa=std::clamp(wa/(wa+wb),.06,.94);
                if(fresh || !have_share_) {share_=sa;have_share_=true;}
                else if(mva+mvb>.02) share_+=(sa-share_)*.15;   // both held still: the split stays as it began
                if(out.depth<=p.release) {
                    target[0]=n*(out.depth*share_);target[1]=n*(-out.depth*(1-share_));
                    need_sep=std::max(0.,out.depth-p.skin-p.pen_tol);
                }
                quiet_=0;
            } else if(quiet_<1000) ++quiet_;
        } else {have_prev_=false;if(quiet_<1000) ++quiet_;}
        if(quiet_>p.keep_frames) {have_n_=false;anch_=false;latch_=false;have_share_=false;}
        if(ok && p.hard && hn_ok_) {   // v1660: a kept entry side decides the target: the correction that holds the tracked pair at the last touching distance along the entry normal (the measure above knows only the tracked poses: after a pass it sees a fresh contact from the far side and would push the weapons through to it)
            const Vec3 relT=a.solid->centre()-b.solid->centre();
            {const double def=std::max(0.,dot(rr_-relT,hn_));target[0]=hn_*(def*share_);target[1]=hn_*(-def*(1-share_));need_sep=0;}
        }
        const double T=std::max(p.relax_s,1e-3),om=2./T,xx=om*dt,ex=1./(1+xx+.48*xx*xx+.235*xx*xx*xx);
        for(unsigned s=0;s<2;++s) {   // critically damped (SmoothDamp), speed-capped
            const bool rising=length(target[s])>length(c_[s]);
            const double mx=(rising?p.rise_speed:p.fall_speed)*T;
            const Vec3 ch=c_[s]-target[s];const double cl=length(ch);
            const Vec3 cc=cl>mx?ch*(mx/cl):ch;const Vec3 tmp=(rv_[s]+cc*om)*dt;
            Vec3 v=(rv_[s]-tmp*om)*ex;const double vl=length(v);if(vl>mx/T) v=v*(mx/T/vl);rv_[s]=v;
            c_[s]=target[s]+(ch-cc)+(cc+tmp)*ex;
        }
        // the floor itself rises at most `floor_rise` per frame (a blade's far side coming into reach is a jump in the measured depth, not in the hands)
        floor_=std::min(need_sep,floor_+std::max(p.floor_rise*std::clamp(dt*90.,.25,4.),1.1*ddl_));if(!out.contact) floor_=0;
        need_sep=floor_;
        if(out.contact && need_sep>0) {   // the floor: never more than pen_tol into the other whatever the spring lags
            const double def=need_sep-dot(c_[0]-c_[1],out.normal);
            if(def>0) {c_[0]=c_[0]+out.normal*(def*share_);c_[1]=c_[1]-out.normal*(def*(1-share_));}
        }
        if(ok) {stale_=0;if(p.hard) hard_stage(a,b,out);} else {hprev_ok_=false;hn_ok_=false;}
        for(unsigned s=0;s<2;++s) {out.correction[s]=c_[s];out.target_mm[s]=length(target[s])*1000;}
        return out;
    }
    // a frame with no solid for a side (the weapon not drawn this frame, a stale read): the weapons did not move apart, so the correction is held for `stale_hold`
    // frames and then relaxed (v1659 reset() it to 0 on the first such frame: a pop of up to 99 mm back into the other weapon).
    const Vec3* coast(double dt) {
        ++stale_;hprev_ok_=false;
        if(stale_>p.stale_hold) for(unsigned s=0;s<2;++s) {const double l=length(c_[s]);const double st=p.fall_speed*dt;c_[s]=l>st?c_[s]*(1.-st/l):Vec3{};}
        return c_;
    }
    unsigned samples_a() const {return static_cast<unsigned>(samp_[0].p.size());}
    unsigned samples_b() const {return static_cast<unsigned>(samp_[1].p.size());}

    // v1660 hard-stage probes (on the hard_ instance: its sample cache and hit buffer). overlap: depth (m, along n, skin included) the pair as posed must move A along n
    // to clear; 0 = clear. keep: n holds the contact's kept normal (a flip past a thin part's middle keeps the entry side).
    double probe(const WeaponPairSide& a,const WeaponPairSide& b,bool keep,Vec3& n,bool turn=true) {
        build_samples(samp_[0],a);build_samples(samp_[1],b);gather_all(*a.solid,*b.solid);
        if(hits_.empty()) return 0.;
        double deepest=0;Vec3 e=estimate_n(deepest);double need=0;
        if(keep && dot(e,n)<.5) need=std::min(march(*a.solid,*b.solid,a,b,n),deepest*3.+.010);   // (the half-space latch holds the rest: a grazing slide of long bodies marched 7 cm for a 3 mm overlap) the far side of a thin part: marched along the kept entry normal
        else {
            if(keep) {if(turn) {const Vec3 m=n*.75+e*.25;if(length(m)>1e-6) e=unit(m);} else e=n;}   // the kept normal turns once per frame (the later passes of the same frame push along it as it is)
            n=e;
            for(const auto& h:hits_) {const double c=dot(h.dir,n);if(c>=.5) need=std::max(need,h.pen/c);}
            need=std::min(std::max(need,march(*a.solid,*b.solid,a,b,n)),need*1.6+.003);
        }
        return std::min(need,p.march_max);
    }
    // the swept entry: A (shifted back along -dd by f) against B, oldest pose first; the first contact gives the entry normal and the depth is its depth plus the travel since.
    // h: the touching distance (rel . n) at that pose, rel = relative centre position now
    bool sweep(const WeaponPairSide& a,const WeaponPairSide& b,const Vec3& dd,const Vec3& rel,Vec3& n,double& depth,Vec3& rref) {
        build_samples(samp_[0],a);build_samples(samp_[1],b);
        const int steps=std::clamp(static_cast<int>(std::ceil(length(dd)/p.sweep_step)),2,p.sweep_max);
        for(int k=0;k<steps;++k) {
            const double f=1.-static_cast<double>(k)/steps;WeaponSolid As=*a.solid;As.origin=As.origin-dd*f;gather_all(As,*b.solid);
            if(!hits_.empty()) {double spen=0;n=estimate_n(spen);depth=std::min(spen+std::max(0.,-dot(dd*f,n)),p.march_max);rref=(rel-dd*f)+n*(spen-p.skin);return true;}
        }
        return false;
    }

private:
    std::unique_ptr<WeaponPairSolver> hard_;unsigned stale_{};
    Vec3 hn_{},hprev_[2]{},htrk_{};Vec3 rr_{};bool hn_ok_{},hprev_ok_{};unsigned hq_{1000};
    // v1660: the hard constraint on the DRAWN pair (see WeaponPairParams::hard). Poses are tracked + c_; the swept entry runs from last frame's final drawn poses. Two parts:
    // (1) the overlap of the drawn shapes along the kept entry normal is pushed out in full, (2) a half-space latch: once a contact has an entry normal n, the drawn pair may
    // not get nearer than the last touching distance along n (a thin part's far side shows no overlap; the pair would be through it). The latch lets go when the tracked pair is
    // back on the entry side, moves sideways by travel_lat, or is `release` away.
    void latch_release(const Vec3& relT) {
        if(!hn_ok_) return;
        const Vec3 d=relT-htrk_;const double al=dot(d,hn_);
        const double def=dot(rr_-relT,hn_);
        if(length(d-hn_*al)>(def>.01?3.*p.travel_lat:p.travel_lat) || def<=0 || def>p.release) {hn_ok_=false;have_n_=false;anch_=false;latch_=false;}   // the measure's kept contact (travel latch) is stale too: after a pass it pulls a retreating weapon back
    }
    void hard_stage(const WeaponPairSide& a,const WeaponPairSide& b,WeaponPairResult& out) {
        if(!hard_) hard_=std::make_unique<WeaponPairSolver>();
        hard_->p=p;hard_->p.hard=false;hard_->p.legacy=false;hard_->p.voxel=std::min(p.voxel,.004);
        const double sh=std::clamp(have_share_?share_:.5,.06,.94);
        const Vec3 relT=a.solid->centre()-b.solid->centre();
        latch_release(relT);
        WeaponSolid da,db;
        const auto drawn=[&]() {da=*a.solid;db=*b.solid;da.origin=da.origin+c_[0];db.origin=db.origin+c_[1];};
        const auto push=[&](double amount) {c_[0]=c_[0]+hn_*(amount*sh);c_[1]=c_[1]-hn_*(amount*(1-sh));++out.projections;drawn();};
        drawn();
        const WeaponPairSide A{&da,a.points,a.weight,a.vel},B{&db,b.points,b.weight,b.vel};
        if(hprev_ok_ && !hn_ok_) {   // a fresh contact: the move since last frame's drawn poses may have crossed a thin part
            const Vec3 relD=da.centre()-db.centre(),dd=(da.origin-db.origin)-(hprev_[0]-hprev_[1]);
            Vec3 n{},rref{};double dep=0;
            if(length(dd)>p.sweep_min && hard_->sweep(A,B,dd,relD,n,dep,rref)) {hn_=n;rr_=rref;htrk_=relT;hn_ok_=true;hq_=0;}
        }
        double over=0;
        for(int it=0;it<=p.hard_iters;++it) {
            Vec3 n=hn_;const double d=hard_->probe(A,B,hn_ok_,n,it==0);
            const Vec3 relD=da.centre()-db.centre();
            over=d>0&&d<=p.release?d-p.skin:0.;
            if(d>0) {if(!hn_ok_ && over>p.hard_tol) {htrk_=relT;rr_=relD+n*(d-p.skin);hn_=n;hn_ok_=true;} else if(hn_ok_) hn_=n;hq_=0;} else if(hq_<1000) ++hq_;
            if(hn_ok_) over=std::max(over,dot(rr_-relD,hn_));   // the latch: nearer than the last touching distance along n
            if(over<=p.hard_tol || it==p.hard_iters) {if(d>0 && over<=p.hard_tol) rr_=relD+hn_*(d-p.skin);break;}   // touching distance follows the surfaces (a rotating pair)
            push(over);
        }
        out.latched=hn_ok_;out.latch_n=hn_;out.latch_h=dot(rr_,hn_);out.drawn_pen=std::max(0.,over);hprev_[0]=da.origin;hprev_[1]=db.origin;hprev_ok_=true;
    }
    struct Samples {const void* key{};std::vector<Vec3> p;};
    struct Hit {double pen;Vec3 dir;Vec3 at;unsigned from;};   // from: 0 = A's point in B, 1 = B's point in A
    double floor_{},ddl_{},anch_depth_{};Vec3 prev_rel_{},anch_rel_{},anch_n_{};bool anch_{},latch_{};bool have_prev_{};Vec3 c_[2]{},rv_[2]{};Samples samp_[2];std::vector<Hit> hits_;Vec3 last_n_{};bool have_n_{};unsigned quiet_{1000};double share_{.5};bool have_share_{};

    void build_samples(Samples& s,const WeaponPairSide& w) {
        const void* key=w.points?static_cast<const void*>(w.points):w.solid->id();
        if(s.key==key && !s.p.empty()) return;
        s.key=key;s.p.clear();
        if(w.points && !w.points->empty()) {   // voxel-thinned surface points: one per `voxel` cell
            std::unordered_set<std::uint64_t> seen;seen.reserve(w.points->size());
            for(const auto& q:*w.points) {
                const auto ix=static_cast<std::int64_t>(std::floor(q[0]/p.voxel)),iy=static_cast<std::int64_t>(std::floor(q[1]/p.voxel)),iz=static_cast<std::int64_t>(std::floor(q[2]/p.voxel));
                const std::uint64_t h=(static_cast<std::uint64_t>(ix&0x1fffff)<<42)|(static_cast<std::uint64_t>(iy&0x1fffff)<<21)|static_cast<std::uint64_t>(iz&0x1fffff);
                if(seen.insert(h).second) s.p.push_back({q[0],q[1],q[2]});
            }
            return;
        }
        const WeaponSolid& so=*w.solid;
        if(so.st && so.n>=2) {   // stations: the 4 corners and the centre of each section, plus the in-between sections
            for(std::size_t i=0;i+1<so.n;++i) for(int k=0;k<2;++k) {
                const double t=k*.5;const auto& a=so.st[i];const auto& c=so.st[i+1];
                const double x=a.x+(c.x-a.x)*t,y=a.y+(c.y-a.y)*t,z=a.z+(c.z-a.z)*t,hy=a.hy+(c.hy-a.hy)*t,hz=a.hz+(c.hz-a.hz)*t;
                for(int sy=-1;sy<=1;sy+=2) for(int sz=-1;sz<=1;sz+=2) s.p.push_back({x,y+sy*hy,z+sz*hz});
                s.p.push_back({x,y,z});
            }
            const auto& e=so.st[so.n-1];s.p.push_back({e.x,e.y,e.z});
        }
        for(unsigned c=0;c<so.ncap;++c) {s.p.push_back(so.ca[c]);s.p.push_back(so.cb[c]);s.p.push_back((so.ca[c]+so.cb[c])*.5);}
    }
    static Vec3 world(const WeaponSolid& s,Vec3 q) noexcept {return s.origin+s.world_dir(q)*s.scale;}
    void gather(const WeaponSolid& src,const Samples& pts,const WeaponSolid& dst,double sign,unsigned from) {
        const Vec3 dc=dst.centre();const double dr=dst.reach()+.02;
        const bool box=dst.grid && dst.grid->is_ready();
        const double pad=(p.skin+.012)/dst.scale;
        for(const auto& q:pts.p) {
            const Vec3 w=world(src,q);
            if(length(w-dc)>dr) continue;
            const Vec3 l=dst.local(w);
            if(box && (l.x<dst.grid->bmin.x-pad || l.x>dst.grid->bmax.x+pad || l.y<dst.grid->bmin.y-pad || l.y>dst.grid->bmax.y+pad || l.z<dst.grid->bmin.z-pad || l.z>dst.grid->bmax.z+pad)) continue;
            Vec3 g;const double d=dst.eval_local(l,&g);
            if(d<p.skin) {const double gl=length(g);hits_.push_back({p.skin-d,(gl>1e-12?dst.world_dir(g*(1./gl)):dst.ax[2])*sign,w,from});}
        }
    }
    // v1658: the depth a kept contact still owes by the travel since it was last measured by the shapes: a thin blade pressed on through a thin part
    // leaves the shapes overlapping by a few mm only, the weapons' hands went on (the shapes alone let it through).
    double travel(const Vec3& rel,const Vec3& n) {   // the pair moving sideways more than travel_lat from where the shapes last measured it is a leave, not a push: released
        if(!anch_) return 0.;
        if(dot(n,anch_n_)<.7) {anch_=false;return 0.;}   // the contact turned: the measure no longer applies
        const Vec3 d=rel-anch_rel_;const double al=dot(d,anch_n_);
        if(length(d-anch_n_*al)>p.travel_lat) {anch_=false;return 0.;}
        return anch_depth_-al;
    }
    void finish(WeaponPairResult& out,const Vec3& rel,const Vec3& n,double local) {
        const double est=0.;(void)rel;   // ponytail: the travel estimate over shapes that still overlap over-pushed sliding blades (lab); only the clear-of-each-other case uses travel()
        if(local>=est) {const double ad=anch_?std::min(local,est+.006+1.5*ddl_):local;anch_=true;anch_n_=n;anch_rel_=rel;anch_depth_=std::min(ad,p.march_max);}
        out.depth=std::min(std::max(local,est),p.march_max);out.normal=n;out.contact=true;
    }
    void gather_all(const WeaponSolid& A,const WeaponSolid& B) {
        hits_.clear();
        gather(A,samp_[0],B,+1.,0);   // A's points inside B: A leaves along B's outward normal
        gather(B,samp_[1],A,-1.,1);   // B's points inside A: A leaves against A's outward normal at them
    }
    Vec3 estimate_n(double& deepest) const {
        Vec3 s{};deepest=0;const Hit* dh=&hits_[0];
        for(const auto& h:hits_) {s=s+h.dir*(h.pen*h.pen);if(h.pen>deepest) {deepest=h.pen;dh=&h;}}
        return length(s)>1e-9?unit(s):dh->dir;
    }
    // fills out.contact / depth (the separation of A relative to B, along out.normal) / normal (the direction A moves relative to B)
    void solve(const WeaponPairSide& a,const WeaponPairSide& b,WeaponPairResult& out) {
        const WeaponSolid& A=*a.solid;const WeaponSolid& B=*b.solid;
        const Vec3 rel=A.centre()-B.centre();const Vec3 dd=have_prev_?rel-prev_rel_:Vec3{};prev_rel_=rel;have_prev_=true;ddl_=p.legacy?0.:length(dd);   // A's motion relative to B since last frame
        if(length(rel)>A.reach()+B.reach()+.03+ddl_) return;
        build_samples(samp_[0],a);build_samples(samp_[1],b);
        out.samples=static_cast<unsigned>(samp_[0].p.size()+samp_[1].p.size());
        gather_all(A,B);
        if(!hits_.empty()) latch_=false;
        if(!p.legacy && have_n_ && hits_.empty() && (ddl_>p.sweep_min || latch_)) {   // a fast step took the shapes clear of each other; the latch keeps the block while they stay put
            latch_=true;   // v1658: a kept contact whose overlap vanished in one big step: the weapons passed through each other. The depth follows the travel along the kept normal.
            const double dt_=travel(rel,last_n_);
            if(dt_>.002) {out.depth=std::min(dt_,p.march_max);out.normal=last_n_;out.contact=true;return;}
        }
        if(!p.legacy && ddl_>p.sweep_min && !have_n_) {   // v1658: swept entry (a fresh contact: the first overlap may be deep or only the far side)
            const auto cur=hits_;bool found=false;Vec3 sn{};double spen=0,sf=0;
            const int steps=std::clamp(static_cast<int>(std::ceil(ddl_/p.sweep_step)),2,p.sweep_max);   // oldest first: the first contact is the entry
            for(int k=0;k<steps;++k) {const double f=1.-static_cast<double>(k)/steps;
                WeaponSolid As=A;As.origin=A.origin-dd*f;gather_all(As,B);
                if(!hits_.empty()) {sn=estimate_n(spen);sf=f;found=true;break;}
            }
            hits_=cur;
            if(found) {
                const Vec3 n=sn;
                const double move=std::max(0.,-dot(dd*sf,n));
                finish(out,rel,n,std::max(spen+move,hits_.empty()?0.:march(A,B,a,b,n)));
                out.normal=n;out.contact=true;last_n_=n;have_n_=true;return;
            }
        }
        if(hits_.empty()) return;
        double deepest=0;Vec3 n=estimate_n(deepest);
        if(!p.legacy && have_n_) {   // v1653: the contact normal turns by at most 25% of the way to each frame's estimate and ignores a lateral outlier (a blade's rim, a thin part's far side): resting / stacking stays on one normal
            if(dot(n,last_n_)<.5) {n=last_n_;finish(out,rel,n,march(A,B,a,b,n));return;}
            const Vec3 m=last_n_*.75+n*.25;if(length(m)>1e-6) n=unit(m);
        } else if(have_n_ && dot(n,last_n_)<0) {   // flipped past the thin part's middle: keep the way the contact began
            n=last_n_;
            finish(out,rel,n,march(A,B,a,b,n));return;
        }
        double need=0;
        for(const auto& h:hits_) {const double c=dot(h.dir,n);if(c>=.5) need=std::max(need,h.pen/c);}   // a grazing hit (normal far from n) is left to the frames after
        need=std::min(std::max(need,march(A,B,a,b,n)),need*1.6+.003);   // a point can leave one part along n into another: the exit march of the deepest ones
        finish(out,rel,n,need);
        last_n_=n;have_n_=true;
    }
    // the shift of A along n (relative to B) that clears the deepest hits, by marching (kept-normal case)
    double march(const WeaponSolid& A,const WeaponSolid& B,const WeaponPairSide&,const WeaponPairSide&,Vec3 n) {
        std::sort(hits_.begin(),hits_.end(),[](const Hit& x,const Hit& y) {return x.pen>y.pen;});
        const std::size_t k=std::min<std::size_t>(hits_.size(),10);double worst=0;
        for(std::size_t i=0;i<k;++i) {
            const Hit& h=hits_[i];double t=0;
            for(;t<=p.march_max;t+=.004) {
                // A's point moved by +t*n against B, or B's point moved by -t*n against A: the same relative shift
                const double d=h.from==0?B.field(h.at+n*t):A.field(h.at-n*t);
                if(d>=p.skin) break;
            }
            worst=std::max(worst,t);
        }
        return std::min(worst,p.march_max);
    }
};
}  // namespace d2vr
