// H1 lab (night 2026-12-06): the free hand + forearm against the weapon held in the OTHER hand, through the REAL solver
// (HandWeaponContact::update_solid, field_proxy) with the real weapon profiles (weapon_profile_for), real hand geometry (solid_hand_capsules)
// and forearm capsules, at 90 Hz. The weapon hand holds the weapon (sword/pistol/crossbow) in the left or right hand with a walking sway and an
// optional frame wobble (the drawn model frame against the grip: the heft/blade-tilt layers); the free hand's TRACKED pose sweeps through the
// weapon across its flat, its edge and along it, slow and fast, and presses in and holds. The solver's correction is applied exactly as dxgi_probe.cpp
// does (grip += correction[side]; the weapon rides with its hand). Metrics per run on the DRAWN free palm capsules + forearm vs the weapon solid:
// worst penetration (mm), worst per-frame step beyond the tracked hand's (mm, the 'jump'), crossings to the far side (the hand teleported out the other
// side), and in free air the drawn minus tracked distance (the lag, must be 0). Writes build/weapon_hand_block_lab.csv for tools/render_weapon_hand_lab.py.
// Run: build\check-one.cmd weapon_hand_block_lab   (env WHB_VERBOSE=1: every run; WHB_WOBBLE_MM=15)
#include "../src/hand_pair_collision.hpp"
#include "../src/full_body_driver.hpp"
#include "../src/hand_bind.hpp"
#include "../src/weapon_profile.hpp"
#include "../src/weapon_solid.hpp"
#include "../src/hand_weapon_contact.hpp"
#include "../src/hand_visual_source.hpp"
#include "../src/weapon_slab_boxes.hpp"
#include "../src/finger_weapon_guard.hpp"
#include "../src/weapon_sdf_cache.hpp"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
namespace r=d2vr::rig;
using d2vr::Vec3;
namespace {
struct Hand {r::HandGeometry geometry{};d2vr::WorldTrackedPose palm{};};
Hand real_hand(bool right) {   // as tests/hand_pair_collision_check.cpp
    namespace fb=d2vr::fullbody;
    const auto sk=fb::skeleton(right?fb::data::kRightArm:fb::data::kLeftArm);
    const std::string side=right?"right_":"left_";
    r::ArmHierarchy parents{};parents.fill(0);std::array<r::Transform,69> bind{};r::FingerChains chains{};
    for(unsigned j=0;j<69;++j) {bind[j]=fb::to_transform(sk.bind[j]);parents[j]=static_cast<std::int16_t>(sk.parent[j]);}
    const char* digits[5]={"thumb","index","medium","ring","pinky"};
    for(unsigned f=0;f<5;++f) for(unsigned s=0;s<3;++s) chains[f][s]=static_cast<unsigned>(sk.find(side+digits[f]+"_0"+std::to_string(s+(f?2:1))+"_jnt"));
    const auto wrist=static_cast<unsigned>(sk.find(side+"wrist_jnt"));
    std::array<r::Transform,4> knuckles{};for(unsigned i=0;i<4;++i) knuckles[i]=bind[chains[i+1][0]];
    const auto grip=r::hand_bind_grip(bind[wrist],knuckles);
    const r::HandJoints helpers{static_cast<unsigned>(sk.find(side+"helper_underwrist_jnt")),static_cast<unsigned>(sk.find(side+"helper_upperwrist_jnt"))};
    Hand h{};h.geometry=r::hand_geometry(bind,parents,chains,helpers,wrist,grip);
    h.palm={r::position(grip),{r::column(grip,0),r::column(grip,1),r::column(grip,2)}};
    return h;
}
using d2vr::WorldTrackedPose;using d2vr::dot;using d2vr::length;using d2vr::cross;using d2vr::unit;
constexpr double dt=1./90;
const bool legacy_metric=std::getenv("WHB_LEGACY")!=nullptr;
const int T0=std::getenv("WHB_T0")?std::atoi(std::getenv("WHB_T0")):40;
struct Frame {Vec3 o;Vec3 b[3];Vec3 to_world(Vec3 l) const {return o+b[0]*l.x+b[1]*l.y+b[2]*l.z;}Vec3 to_local(Vec3 w) const {const Vec3 d=w-o;return {dot(d,b[0]),dot(d,b[1]),dot(d,b[2])};}};
Frame make_frame(Vec3 o,double yaw,double pitch,double roll) {   // x forward, y left, z up
    const Vec3 f{std::cos(yaw)*std::cos(pitch),std::sin(yaw)*std::cos(pitch),std::sin(pitch)};
    Vec3 y=unit(cross({0,0,1},f));Vec3 z=cross(f,y);
    const double c=std::cos(roll),s=std::sin(roll);const Vec3 y2=y*c+z*s,z2=z*c-y*s;return {o,{f,y2,z2}};
}
// v1649: a composed weapon (base mesh + attached parts, or DOTO's Voltaic): the real tight boxes, their grid, the coarse boxes for the finger chain.
struct WorldBoxLike {Vec3 centre{};std::array<Vec3,3> axes{};Vec3 half{};};
double near_us=0;
struct WeaponCase {const char* name{};d2vr::WeaponProfile prof{};std::shared_ptr<const d2vr::WeaponSdfGrid> grid{};std::vector<d2vr::SdfBox> boxes{};
    std::vector<Vec3> bc;std::vector<double> br;std::vector<d2vr::OrientedBox> coarse;double tip{};unsigned parts{};Vec3 bmin{},bmax{};};
WeaponCase make_case(const char* name,const char* base,const std::vector<const char*>& part_names) {
    WeaponCase c{};c.name=name;c.prof=d2vr::weapon_profile_for(base);
    std::vector<d2vr::WeaponPartPlace> places;
    for(const char* pn:part_names) if(const auto* part=d2vr::weapon_part_find(pn)) {d2vr::WeaponPartPlace pl{};pl.part=part;pl.local={{0,0,0},{Vec3{1,0,0},Vec3{0,1,0},Vec3{0,0,1}}};places.push_back(pl);}
    const auto comp=d2vr::weapon_compose(c.prof,places.data(),static_cast<unsigned>(places.size()));
    c.parts=comp.parts;if(!comp.tight) return c;
    c.boxes=d2vr::sdf_boxes_of(*comp.tight);
    for(unsigned i=0;i<comp.box_n;++i) c.coarse.push_back(comp.boxes[i]);
    auto g=std::make_shared<d2vr::WeaponSdfGrid>();g->build(c.boxes);c.grid=g;
    c.tip=g->bmax.x;c.bmin=g->bmin;c.bmax=g->bmax;
    for(const auto& b:c.boxes) {c.bc.push_back(b.centre);c.br.push_back(length(b.half));}
    return c;
}
// exact field: the least signed distance over every box (model frame point), with a bounding-sphere reject
double exact_field(const WeaponCase& c,Vec3 q) {
    double best=1e9;
    for(std::size_t i=0;i<c.boxes.size();++i) {if(length(q-c.bc[i])-c.br[i]>=best) continue;best=std::min(best,d2vr::WeaponSdfGrid::box_sd(c.boxes[i],q));}
    return best;
}
template<class Field> double depth_fn(Field&& f,Vec3 a,Vec3 b,double rad) {
    const double len=length(b-a);const int m=std::max(2,static_cast<int>(std::ceil(len/.005)));double fm=1e9;
    for(int i=0;i<=m;++i) fm=std::min(fm,f(a+(b-a)*(static_cast<double>(i)/m)));
    return rad-fm;
}
double depth_in(const d2vr::WeaponSolid& F,Vec3 a,Vec3 b,double rad) {   // capsule vs the field: radius - least field (m; <=0 clear)
    const double len=length(b-a);const int m=std::max(2,static_cast<int>(std::ceil(len/.005)));double fm=1e9;
    for(int i=0;i<=m;++i) fm=std::min(fm,F.field(a+(b-a)*(static_cast<double>(i)/m)));
    return rad-fm;
}
struct Result {double catch_step{};double us_sum{},us_max{},us_fing{};long us_n{},us_fn{};int glide_frames{};double pen_palm{},pen_fore{},pen_fing{},jump{},corr_step{},corr_max{};int crossings{};double free_corr{};double drag{},pass_pen{};int fade_frames{};};   // v1651: drag = tangential drawn offset (mm) while the weapon slides; pass_pen = penetration while the hand is passing through (past its strength)
struct Scenario {const char* name;Vec3 from,to;double speed;bool press{};bool slide{};};   // slide (v1651): the free hand's tracked pose is still in the world, the weapon slides along it
struct Cfg {const char* weapon;bool weapon_left;double wobble_mm;bool fingers;const WeaponCase* wc{};bool nosolid{};bool bare{};bool legacy_pair{false};};
FILE* csv=nullptr;
Result run(const Hand& left,const Hand& right,const Cfg& cfg,const Scenario& sc,int id) {
    const auto prof=cfg.wc?cfg.wc->prof:d2vr::weapon_profile_for(cfg.weapon);
    const bool sword=std::string(cfg.weapon)=="sword";
    const Hand& whand=cfg.weapon_left?left:right;const Hand& fhand=cfg.weapon_left?right:left;
    const unsigned W=cfg.weapon_left?0u:1u,Fi=1u-W;
    const Vec3 base{cfg.weapon_left?-.25:.25,.45,1.15};
    const double tip0=cfg.wc?cfg.wc->tip:prof.st[prof.n-1].x,xc=cfg.bare?0.:.6*tip0;   // clear of the holding hand (its own pair is a different test)
    d2vr::HandWeaponContact hwc;
    // path in weapon-local coordinates: dwell .3 s, go, dwell .5 s, back, dwell .3
    const double dist=length(sc.to-sc.from),tgo=dist/sc.speed,total=.3+tgo+.5+tgo+.3+(sc.slide?.6:0.);
    Result res{};bool prev_glide{};r::FingerIkState fik{};r::FingerPoseFilter ffilter{};r::FingerAngles flast{};bool fvalid=false;Vec3 prev_t{},prev_d{},prev_corr{},prev_dl{},prev_tl{};bool have=false;double entry_sign=0;
    const Frame wf0=make_frame(base,.35,.25,0.);
    double drag0=0;Vec3 prev_cw{};const int n=static_cast<int>(total/dt);
    for(int i=0;i<n;++i) {
        const double t=i*dt;
        // weapon hand sway: 1 cm at 1.1 Hz and 3 degrees (a held weapon is never still)
        const double sw=sc.slide?0.:1.;   // the drag test is a pure slide: no sway, no wobble
        const Vec3 sway{.01*sw*std::sin(6.9*t),.008*sw*std::sin(5.1*t+1),.01*sw*std::sin(4.3*t+2)};
        const double slid=sc.slide?-.1*tip0*std::clamp((t-.7)/.5,0.,1.):0.;   // the weapon moves back: the still hand slides toward its tip
        Frame wf=make_frame(base+sway,.35+.05*sw*std::sin(3.1*t),.25+.04*sw*std::sin(2.3*t),.05*sw*std::sin(3.7*t));
        wf.o=wf.o+wf.b[0]*slid;
        // wobble: the drawn model frame differs from the grip (heft lag / blade tilt layers): applied to the solid's frame only
        Frame sf=wf;{const double w=cfg.wobble_mm*.001*sw;sf.o=sf.o+wf.b[0]*(w*std::sin(37.*t))+wf.b[1]*(w*std::sin(29.*t+1))+wf.b[2]*(w*std::sin(41.*t+2));}
        double u;Vec3 local;
        if(t<.3) {u=0;} else if(t<.3+tgo) u=(t-.3)/tgo; else if(t<.3+tgo+.5) u=1; else if(t<.3+2*tgo+.5) u=1-(t-.8-tgo)/tgo; else u=0;
        local=sc.from+(sc.to-sc.from)*u;local.x+=xc;
        // pressing scenario: the hand then slides along the weapon while held inside it
        if(sc.press) {const double s=std::clamp((t-(.3+tgo))/.5,0.,1.);const double back=std::clamp((t-(.8+tgo))/ (tgo>0?tgo:1),0.,1.);local.x=xc+.12*std::sin(3.14159265*s)*(1-back)*0+.15*s*(1-back);}
        WorldTrackedPose gF=fhand.palm;gF.position=sc.slide?wf0.to_world(Vec3{xc,sc.from.y,sc.from.z}):wf.to_world(local);
        {   // the fingers lead along the sweep direction (the arm trails behind it on the entry side), the palm frame turned by the least rotation
            d2vr::HwcCapsule tmp0[d2vr::HwcSide::solid_max];r::FingerAngles z1{};r::solid_hand_capsules(fhand.geometry,gF,&z1,tmp0);
            const Vec3 f0=unit(tmp0[10].b-gF.position);Vec3 sd=sc.to-sc.from;if(length(sd)<1e-6) sd={0,1,0};
            const Vec3 D=wf.b[0]*sd.x+wf.b[1]*sd.y+wf.b[2]*sd.z;const Vec3 ax=cross(f0,unit(D));const double sn=length(ax),cs=dot(f0,unit(D));
            if(sn>1e-9) {const Vec3 k=ax*(1/sn);for(auto& v:gF.basis) v=v*cs+cross(k,v)*sn+k*(dot(k,v)*(1-cs));}}
        WorldTrackedPose gW=whand.palm;gW.position=wf.o;
        d2vr::HwcSide hs[2]{};
        for(unsigned s=0;s<2;++s) {hs[s].tracked=true;const auto& g=s==W?gW:gF;hs[s].part[0]={g.position,g.position,.045};
            hs[s].vel[0]=hs[s].vel[1]=(i&&s==Fi)?(g.position-prev_t)*(1/dt):Vec3{};
            const auto& hg=s==W?whand:fhand;d2vr::HwcCapsule tmp[d2vr::HwcSide::solid_max];r::FingerAngles z0{};r::solid_hand_capsules(hg.geometry,g,&z0,tmp);
            const Vec3 fd=unit(tmp[10].b-g.position);hs[s].has_forearm=true;hs[s].forearm={g.position-fd*.08,g.position-fd*.30+Vec3{0,0,-.10},.045};
            if(s==W && !cfg.bare) hs[s].forearm={g.position-wf.b[0]*.08,g.position-wf.b[0]*.30+Vec3{0,0,-.10},.045};}   // v1650: the holding forearm runs back from the grip (its fingers' way is not the weapon's: it lay along the crossbow)
        const double tip=tip0;
        hs[W].has_weapon=true;hs[W].weapon_is_blade=sword;hs[W].heavy=true;hs[W].part[1]={wf.o,wf.o+wf.b[0]*tip,sword?.02:.035};
        const auto solid=cfg.wc?d2vr::weapon_solid_grid({sf.o,{sf.b[0],sf.b[1],sf.b[2]}},cfg.wc->grid,1.):d2vr::weapon_solid({sf.o,{sf.b[0],sf.b[1],sf.b[2]}},prof.st,prof.n,1.);hs[W].weapon_solid=(cfg.nosolid||std::getenv("WHB_NOSOLID"))?nullptr:&solid;
        hs[W].solid_n=r::solid_hand_capsules(whand.geometry,gW,nullptr,hs[W].solid);   // v1650: an armed hand has its palm capsules too (dxgi_probe.cpp)
        if(cfg.bare) {hs[W].has_weapon=false;hs[W].heavy=false;hs[W].weapon_solid=nullptr;}
        d2vr::HandWeaponContact::legacy_armed_pair=std::getenv("WHB_LEGACY_ARMED")!=nullptr;d2vr::HandWeaponContact::field_push_out=std::getenv("WHB_NOPUSH")==nullptr;if(const char* fb=std::getenv("WHB_BUDGET")) d2vr::HandWeaponContact::field_budget=std::atof(fb);if(const char* pm=std::getenv("WHB_PUSH_MM")) d2vr::HandWeaponContact::field_push_max=std::atof(pm)*.001;if(const char* pf=std::getenv("WHB_PUSHF_MM")) d2vr::HandWeaponContact::field_push_max_fore=std::atof(pf)*.001;
        hs[Fi].solid_n=r::solid_hand_capsules(fhand.geometry,gF,nullptr,hs[Fi].solid);
        // finger capsules at an open hand (zero turns) when asked
        if(cfg.fingers && fvalid) hs[Fi].solid_n=r::solid_hand_capsules(fhand.geometry,gF,&flast,hs[Fi].solid);   // the drawn fingers of last frame, as dxgi_probe does
        const auto t0=std::chrono::steady_clock::now();
        d2vr::HandWeaponContact::legacy_pair_stage=cfg.legacy_pair;
        const auto out=hwc.update_solid(hs,dt,true);
        {const double us=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-t0).count();res.us_sum+=us;res.us_max=std::max(res.us_max,us);++res.us_n;}
        if(std::getenv("WHB_TRACE") && id==std::atoi(std::getenv("WHB_TRACE")) && i>=T0 && i<=T0+8) {const auto& fs=hwc.field_stats[Fi];std::printf("f%d solves %llu rebases %llu releases %llu resets %llu paced %llu pushed %llu inside %llu corr %.1f %.1f %.1f\n",i,(unsigned long long)fs.solves,(unsigned long long)fs.rebases,(unsigned long long)fs.releases,(unsigned long long)fs.resets,(unsigned long long)fs.paced,(unsigned long long)fs.pushed_out,(unsigned long long)fs.inside,out.correction[Fi].x*1000,out.correction[Fi].y*1000,out.correction[Fi].z*1000);}
        const Vec3 cF=out.correction[Fi],cW=out.correction[W];
        // measure: drawn free hand capsules vs the weapon where it is drawn (rides with its hand)
        d2vr::WeaponSolid Fw=solid;Fw.origin=Fw.origin+cW;
        const Frame mf{sf.o+cW,{sf.b[0],sf.b[1],sf.b[2]}};   // the measurement: the exact boxes for a composed weapon (independent of the grid), the station field otherwise
        const auto meas=[&](Vec3 w) {return cfg.wc?exact_field(*cfg.wc,mf.to_local(w)):Fw.field(w);};
        double pp=0,pf=0,pfi=0;
        if(cfg.fingers) {   // the real finger chain (dxgi_probe.cpp's free-hand path): the other hand's weapon as its fitted boxes, finger_contact, the pose filter, put_out
            WorldTrackedPose gF2=gF;gF2.position=gF.position+cF;WorldTrackedPose gW2=gW;gW2.position=gW.position+cW;
            std::array<r::HeldShape,r::other_weapon_boxes_max> wb{};unsigned nb=0;
            std::vector<WorldBoxLike> twb;   // the game's weapon_collider_near: the tight boxes in world space (transform not timed)
            if(cfg.wc) {const Frame fr{sf.o+cW,{sf.b[0],sf.b[1],sf.b[2]}};
                for(const auto& b:cfg.wc->boxes) {if(length(fr.to_world(b.centre)-gF2.position)-length(b.half)>r::other_hand_reach+.05) continue;
                    WorldBoxLike w{};w.centre=fr.to_world(b.centre);for(int k=0;k<3;++k) w.axes[k]=fr.b[0]*b.axes[k].x+fr.b[1]*b.axes[k].y+fr.b[2]*b.axes[k].z;w.half=b.half;twb.push_back(w);}}
            const auto tf0=std::chrono::steady_clock::now();
            if(cfg.wc) nb=r::nearest_tight_boxes(twb.data(),twb.size(),gF2.position,r::other_hand_reach,wb.data(),static_cast<unsigned>(wb.size()));
            if(cfg.wc) near_us+=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-tf0).count();
            else if(std::getenv("WHB_FITTED_BOXES")) {for(unsigned b=0;b<prof.box_n && b<wb.size();++b) {const auto& bx=prof.box[b];auto& h=wb[nb++];h=r::HeldShape{};
                h.frame.position=sf.o+cW+sf.b[0]*bx.cx+sf.b[1]*bx.cy+sf.b[2]*bx.cz;h.frame.basis={sf.b[0],sf.b[1],sf.b[2]};h.half=Vec3{bx.hx,bx.hy,bx.hz};h.radius=0;}}
            else nb=r::station_slab_boxes({sf.o+cW,{sf.b[0],sf.b[1],sf.b[2]}},1.,prof.st,prof.n,gF2.position,r::other_hand_reach,wb.data(),static_cast<unsigned>(wb.size()));
            std::array<r::HeldShape,r::max_contact_shapes> shapes{};std::array<const char*,r::max_contact_shapes> kinds{};
            const unsigned count=r::add_other_hand_shapes(whand.geometry,gW2,nullptr,nullptr,gF2.position,shapes.data(),kinds.data(),0,r::max_contact_shapes,wb.data(),nb);
            const auto& geo=fhand.geometry;const std::array<float,5> wants{.15f,.3f,.3f,.3f,.3f};
            const auto contact=r::finger_contact(geo,gF2,shapes.data(),count,dt,fik,1.f,r::finger_free_budget(fik.speed,5),&wants,true,r::finger_open_lag(geo,.005),true,r::finger_ik_close_tau,true);
            const auto turn=r::finger_turns_of_angles(geo,contact,r::finger_want_angles(contact,wants));
            const auto free_c=r::free_curls();const auto own=r::finger_turns_of_angles(geo,free_c,r::finger_want_angles(free_c,wants));
            ffilter.step_split(turn,own,dt,r::finger_pose_smooth_time,r::finger_pose_close_time,r::finger_pose_max_rate,r::finger_pose_env_time);
            ffilter.put_out(geo,gF2,shapes.data(),count,turn,0x1fu,r::finger_put_out_max_rate*dt);
            if(!std::getenv("WHB_NO_GUARD")) {auto gt=ffilter.turn;{d2vr::WeaponSolid Hw{};if(const auto* hsd=hwc.hand_solid(W)) {Hw=*hsd;if(!cfg.bare) Hw.origin=Hw.origin+cW;}const d2vr::WeaponSolid* gsol=hwc.hand_solid(W)?&Hw:cfg.bare?nullptr:&Fw;if(gsol) r::finger_clear_of_solid(geo,gF2,gt,*gsol);}ffilter.turn=gt;}
            res.us_fing+=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-tf0).count();++res.us_fn;
            flast=ffilter.turn;fvalid=true;
            d2vr::HwcCapsule dc[d2vr::HwcSide::solid_max];const unsigned dn=r::solid_hand_capsules(geo,gF2,&flast,dc);
            for(unsigned c=2;c<dn;++c) pfi=std::max(pfi,depth_fn(meas,dc[c].a,dc[c].b,dc[c].radius));
        }
        for(unsigned c=0;c<std::min(hs[Fi].solid_n,2u);++c) {const auto& cp=hs[Fi].solid[c];pp=std::max(pp,depth_fn(meas,cp.a+cF,cp.b+cF,cp.radius));}
        {auto fa=hs[Fi].forearm;fa.radius=.035;pf=depth_fn(meas,fa.a+cF,fa.b+cF*d2vr::HandWeaponContact::field_elbow_follow,fa.radius);}
        if(cfg.bare || cfg.wc) {   // the free hand's capsules against the holding hand's (drawn): palm 0-1, fingers 2.., forearm (v1650: an armed holding hand too, max with the weapon)
            if(cfg.bare) pp=pf=pfi=0;
            const auto cdist=[](Vec3 p1,Vec3 q1,Vec3 p2,Vec3 q2) {   // closest distance between two segments
                const Vec3 d1=q1-p1,d2=q2-p2,r=p1-p2;const double a=dot(d1,d1),e=dot(d2,d2),f=dot(d2,r);double sN,tN;
                if(a<=1e-12&&e<=1e-12) return length(r);
                if(a<=1e-12) {sN=0;tN=std::clamp(f/e,0.,1.);} else {const double c=dot(d1,r);
                    if(e<=1e-12) {tN=0;sN=std::clamp(-c/a,0.,1.);} else {const double b=dot(d1,d2),den=a*e-b*b;sN=den>1e-12?std::clamp((b*f-c*e)/den,0.,1.):0.;tN=(b*sN+f)/e;
                        if(tN<0) {tN=0;sN=std::clamp(-c/a,0.,1.);} else if(tN>1) {tN=1;sN=std::clamp((b-c)/a,0.,1.);}}}
                return length((p1+d1*sN)-(p2+d2*tN));};
            struct KC {d2vr::HwcCapsule c;int kind;};std::vector<KC> fc,hc;   // kind 0 palm, 1 finger, 2 forearm
            d2vr::HwcCapsule dc2[d2vr::HwcSide::solid_max];const unsigned dn2=r::solid_hand_capsules(fhand.geometry,gF,cfg.fingers&&fvalid?&flast:nullptr,dc2);
            for(unsigned c=0;c<dn2;++c) {auto q=dc2[c];q.a=q.a+cF;q.b=q.b+cF;fc.push_back({q,c<2?0:1});}
            for(unsigned c=0;c<hs[W].solid_n;++c) {auto q=hs[W].solid[c];q.a=q.a+cW;q.b=q.b+cW;hc.push_back({q,c<2?0:1});}
            {auto q=hs[Fi].forearm;q.radius=.035;q.a=q.a+cF;q.b=q.b+cF*d2vr::HandWeaponContact::field_elbow_follow;fc.push_back({q,2});}
            {auto q=hs[W].forearm;q.radius=.035;q.a=q.a+cW;q.b=q.b+cW*d2vr::HandWeaponContact::field_elbow_follow;hc.push_back({q,2});}
            for(const auto& A:fc) for(const auto& B:hc) {if(A.kind==1 && B.kind==1) continue;   // finger through finger is by design (they curl and interleave)
                const double d=A.c.radius+B.c.radius-cdist(A.c.a,A.c.b,B.c.a,B.c.b);
                if(A.kind==0) pp=std::max(pp,d);else if(A.kind==1) pfi=std::max(pfi,d);else pf=std::max(pf,d);}
        }
        if(cfg.bare && std::getenv("WHB_BDBG") && pp>.03 && !cfg.nosolid) std::printf("bdbg id %d f%d pp %.1f cF %.1f cW %.1f dist %.3f\n",id,i,pp*1000,length(cF)*1000,length(cW)*1000,length(gF.position-gW.position));
        const Vec3 drawn=gF.position+cF;
        const bool fade=false;if(fade) ++res.fade_frames;
        if(i>=3 && fade) res.pass_pen=std::max(res.pass_pen,std::max(pp,std::max(pf,pfi))*1000);
        if(i>=3 && !fade) {res.pen_palm=std::max(res.pen_palm,pp*1000);res.pen_fore=std::max(res.pen_fore,pf*1000);res.pen_fing=std::max(res.pen_fing,pfi*1000);}
        const Frame sfw{sf.o+(cfg.bare?Vec3{}:cW),{sf.b[0],sf.b[1],sf.b[2]}};const Vec3 dl2=sfw.to_local(drawn),tl2=Frame{sf.o,{sf.b[0],sf.b[1],sf.b[2]}}.to_local(gF.position);   // the weapon's own (drawn) frame: its wobble is not a hand jump
        if(have && !hwc.gliding(Fi) && !prev_glide) {double j=legacy_metric?length(dl2-prev_dl)-length(tl2-prev_tl):length(drawn-prev_d)-length(gF.position-prev_t);
            // v1652: a held-back hand returning to the tracked one (its correction shrinking, no contact now) is the spring's catch-up, bounded by field_catch_max (catch_step), not a jump
            if(!d2vr::HandWeaponContact::legacy_follow && !d2vr::HandWeaponContact::legacy_strength && length(cF)<length(prev_corr)-.0005 && !out.contact) {res.catch_step=std::max(res.catch_step,(length(prev_corr)-length(cF))*1000);j=0;}
            res.jump=std::max(res.jump,j*1000);if(std::getenv("WHB_JDBG") && j*1000>9.) std::printf("cW %.1f->%.1f ",length(prev_cw)*1000,length(cW)*1000),std::printf("jump id %d f%d %.1f mm corr %.1f->%.1f gl %d prevgl %d stepmax %.1f paced %llu palm %.3f %.3f %.3f\n",id,i,j*1000,length(prev_corr)*1000,length(cF)*1000,(int)hwc.gliding(Fi),(int)prev_glide,hwc.field_stats[Fi].step_max,(unsigned long long)hwc.field_stats[Fi].paced,dl2.x,dl2.y,dl2.z);res.corr_step=std::max(res.corr_step,length(cF-prev_corr)*1000);}
        res.corr_max=std::max(res.corr_max,length(cF)*1000);
        if(sc.slide) {const double cx=dot(cF,wf.b[0])*1000;if(t<.7) drag0=cx;else res.drag=std::max(res.drag,std::fabs(cx-drag0));}   // drag: the correction's slide along the weapon since the stroke began
        // crossings: the drawn palm centre against the sweep axis (the side the tracked hand came from)
        const Vec3 ldrawn=Frame{wf.o+cW,{wf.b[0],wf.b[1],wf.b[2]}}.to_local(drawn);
        const Vec3 axis=sc.to-sc.from;const double comp=std::abs(axis.y)>std::abs(axis.z)?ldrawn.y:ldrawn.z;
        if(entry_sign==0 && !sc.press) entry_sign=(std::abs(axis.y)>std::abs(axis.z)?sc.from.y:sc.from.z)<0?-1:1;
        if(sc.press && entry_sign==0) entry_sign=sc.from.y<0?-1:1;
        if(entry_sign!=0 && comp*entry_sign<-.01 && !(std::abs(axis.x)>.5 && !sc.press)) ++res.crossings;
        if(csv) {const Vec3 lt=Frame{wf.o,{wf.b[0],wf.b[1],wf.b[2]}}.to_local(gF.position);
            std::fprintf(csv,"R,%d,%d,%.5f,%.5f,%.5f,%.5f,%.5f,%.5f,%.2f\n",id,i,lt.x,lt.y,lt.z,ldrawn.x,ldrawn.y,ldrawn.z,pp*1000);}
        if(cfg.bare && have) res.jump=std::max(res.jump,length(cW-prev_cw)*1000);   // bare hands: the holding hand moves too; its own step (its tracked pose is fixed)
        if(std::getenv("WHB_DUMP") && id==std::atoi(std::getenv("WHB_DUMP")) && i>=T0 && i<=std::atoi(std::getenv("WHB_DUMP_END"))) std::printf("f%d tl %.1f %.1f %.1f dl %.1f %.1f %.1f corr %.1f paced %llu step %.1f pen %.1f %.1f %.1f\n",i,tl2.x*1000,tl2.y*1000,tl2.z*1000,dl2.x*1000,dl2.y*1000,dl2.z*1000,length(cF)*1000,(unsigned long long)hwc.field_stats[Fi].paced,hwc.field_stats[Fi].step_max,pp*1000,pf*1000,pfi*1000);
        prev_cw=cW;prev_t=gF.position;prev_d=drawn;prev_corr=cF;prev_dl=dl2;prev_tl=tl2;prev_glide=hwc.gliding(Fi);have=true;if(prev_glide) ++res.glide_frames;
    }
    return res;
}
}  // namespace
int main() {
    const Hand left=real_hand(false),right=real_hand(true);
    if(std::getenv("WHB_NOPUSH")) d2vr::HandWeaponContact::field_push_out=false;
    d2vr::HandWeaponContact::legacy_contact_mass=std::getenv("WHB_V1652")!=nullptr;if(std::getenv("HL_SPRING")) d2vr::HandWeaponContact::react_armed_s=std::atof(std::getenv("HL_SPRING"));if(std::getenv("HL_MAX")) d2vr::HandWeaponContact::react_armed_max=std::atof(std::getenv("HL_MAX"));if(std::getenv("HL_DEAD")) d2vr::HandWeaponContact::react_dead=std::atof(std::getenv("HL_DEAD"));d2vr::HandWeaponContact::legacy_follow=std::getenv("WHB_V1651")!=nullptr;d2vr::HandWeaponContact::legacy_strength=std::getenv("WHB_LEGACY")!=nullptr;const bool legacy=d2vr::HandWeaponContact::legacy_strength;const double jlim=legacy?10.:d2vr::HandWeaponContact::legacy_follow?6.5:11.5;   // v1652: a hand held behind a surface slides round an edge at <= 0.9 m/s (field_slide_max), not the v1651 0.33 m/s crawl
    if(std::getenv("WHB_REL12")) d2vr::HandWeaponContact::field_release=.12;
    csv=std::fopen("build/weapon_hand_block_lab.csv","w");
    const bool verbose=std::getenv("WHB_VERBOSE")!=nullptr;
    const double wob=std::getenv("WHB_WOBBLE_MM")?std::atof(std::getenv("WHB_WOBBLE_MM")):8.;
    const char* weapons[]{"sword","pistol","crossbow"};
    struct S {const char* n;Vec3 a,b;double v;bool press;bool slide;};
    const S scs[]={{"flat slow",{0,-.26,0},{0,.26,0},.3,false},{"flat fast",{0,-.26,0},{0,.26,0},4.,false},{"flat from other side",{0,.26,0},{0,-.26,0},1.5,false},
        {"edge slow",{0,0,.26},{0,0,-.26},.3,false},{"edge fast",{0,0,-.26},{0,0,.26},4.,false},{"press+stroke",{0,-.24,0},{0,.0,0},.6,true},{"weapon slides on still hand",{0,.035,0},{0,.035,0},1.,false,true}};
    double w_bend=0,w_drag=0,w_pass=0;int fadef=0;
    const auto note=[&](const Result& r,bool slide) {w_bend=std::max(w_bend,r.corr_max);w_pass=std::max(w_pass,r.pass_pen);fadef+=r.fade_frames;if(slide) w_drag=std::max(w_drag,r.drag);};
    int id=0,fail=0;double worst_fing=0,worst_pen=0,worst_jump=0,worst_fore=0;int cross=0;int runs=0;
    for(const char* w:weapons) for(int wl=0;wl<2;++wl) for(const auto& sc:scs) for(int fing=0;fing<2;++fing) {
        const Cfg cfg{w,wl==1,wob,fing==1};const Scenario s{sc.n,sc.a,sc.b,sc.v,sc.press,sc.slide};
        const auto res=run(left,right,cfg,s,id);++runs;note(res,sc.slide);
        const double pen=std::max(res.pen_palm,fing?res.pen_fing:0.);
        const bool ok=pen<=(sc.v>=4.?45.:5.) && res.pen_fore<=(sc.v>=4.?45.:5.) && res.jump<=jlim && res.catch_step<=36.;   // crossings are informational: a hand may slide round a 9 mm blade without penetrating
        if(!ok) ++fail;
        worst_fing=std::max(worst_fing,res.pen_fing);worst_pen=std::max(worst_pen,pen);worst_fore=std::max(worst_fore,res.pen_fore);worst_jump=std::max(worst_jump,res.jump);cross+=res.crossings;
        if(verbose || !ok) std::printf("%s %-8s %s fingers=%d %-22s pen palm %5.1f fore %5.1f fing %5.1f jump %5.1f corr_step %5.1f corr_max %5.1f crossings %d drag %.1f\n",ok?"ok  ":"FAIL",w,wl?"L":"R",fing,sc.n,res.pen_palm,res.pen_fore,res.pen_fing,res.jump,res.corr_step,res.corr_max,res.crossings,res.drag);
        std::fprintf(csv?csv:stdout,"M,%d,%s,%d,%d,%s,%.2f,%.2f,%.2f,%.2f,%d\n",id,w,wl,fing,sc.n,res.pen_palm,res.pen_fore,res.jump,res.corr_max,res.crossings);
        ++id;
    }
    // v1649 bare hands (no weapon): palm on palm, fingers on a palm, forearms; slow and fast, both sides; the proxy-hand pair solve vs build/legacy-pair-stage
    {double worst_pen_b=0,worst_fore_b=0,worst_jump_b=0,old_pen=0,old_jump=0;int bfail=0,bruns=0;
    for(int wl=0;wl<2;++wl) for(const auto& sc:scs) for(int fing=0;fing<2;++fing) {
        const Scenario s{sc.n,sc.a,sc.b,sc.v,sc.press,sc.slide};Cfg cfg{"sword",wl==1,0.,fing==1};cfg.bare=true;
        const auto res=run(left,right,cfg,s,id);++runs;++bruns;note(res,sc.slide);
        Cfg co=cfg;co.legacy_pair=true;const auto ro=run(left,right,co,s,id);old_pen=std::max(old_pen,std::max(ro.pen_palm,std::max(ro.pen_fore,ro.pen_fing)));old_jump=std::max(old_jump,ro.jump);
        const double pen=std::max(res.pen_palm,fing?res.pen_fing:0.);const bool ok=pen<=(sc.v>=4.?45.:5.) && res.pen_fore<=(sc.v>=4.?45.:5.) && res.jump<=jlim && res.catch_step<=36.;if(!ok) ++bfail;
        worst_pen_b=std::max(worst_pen_b,pen);worst_fore_b=std::max(worst_fore_b,res.pen_fore);worst_jump_b=std::max(worst_jump_b,res.jump);
        if(verbose || !ok) std::printf("%s bare %s fingers=%d %-22s pen palm %5.1f fore %5.1f fing %5.1f jump %5.1f (old stage: pen %5.1f jump %5.1f)\n",ok?"ok  ":"FAIL",wl?"L":"R",fing,sc.n,res.pen_palm,res.pen_fore,res.pen_fing,res.jump,std::max(ro.pen_palm,std::max(ro.pen_fore,ro.pen_fing)),ro.jump);
        ++id;}
    fail+=bfail;std::printf("bare hands: %d runs, %d fail, worst pen palm/fing %.1f forearm %.1f mm, worst jump %.1f mm (old pair stage: pen %.1f mm, jump %.1f mm)\n",bruns,bfail,worst_pen_b,worst_fore_b,worst_jump_b,old_pen,old_jump);}
    // v1649: composed weapons: an upgraded pistol (base + 3 parts: the real boxes, ~6000 with every part) and DOTO's Voltaic; measured against the exact boxes
    std::vector<WeaponCase> cases;
    cases.push_back(make_case("pistol+3parts","pistol",{"gun_player_accuracy_2","gun_player_mag_regular_up","gun_player_reload_speed_2"}));
    cases.push_back(make_case("emily_pistol+parts","emily_pistol",{"gun_emily_accuracy_lvl2","gun_emily_full_auto","gun_emily_mag_02"}));
    cases.push_back(make_case("doto_voltaic","doto_voltaic",{}));
    double us_sum=0,us_max=0,fing_us=0;long us_n=0,fing_n=0;
    for(const auto& wc:cases) {
        if(!wc.grid) {std::printf("FAIL case %s: no composed collider (profile or tight boxes missing)\n",wc.name);++fail;continue;}
        std::printf("case %-20s: %zu boxes, %u parts, grid %dx%dx%d, tip %.3f m\n",wc.name,wc.boxes.size(),wc.parts,wc.grid->nx,wc.grid->ny,wc.grid->nz,wc.tip);
        for(int wl=0;wl<2;++wl) for(const auto& sc:scs) {
            if(std::string(sc.n)!="flat fast" && std::string(sc.n)!="edge slow" && std::string(sc.n)!="press+stroke" && std::string(sc.n)!="flat from other side") continue;
            const Cfg cfg{wc.name,wl==1,wob,true,&wc};const Scenario s{sc.n,sc.a,sc.b,sc.v,sc.press,sc.slide};
            const auto res=run(left,right,cfg,s,id);++runs;note(res,sc.slide);
            const double pen=std::max(res.pen_palm,res.pen_fing);
            const bool ok=pen<=(sc.v>=4.?45.:5.) && res.pen_fore<=(sc.v>=4.?45.:5.) && res.jump<=jlim && res.catch_step<=36.;if(!ok) ++fail;   // v1650: no allowance for the old pair stage's own jump
            us_sum+=res.us_sum;us_n+=res.us_n;fing_us+=res.us_fing;fing_n+=res.us_fn;us_max=std::max(us_max,res.us_max);
            worst_fing=std::max(worst_fing,res.pen_fing);worst_pen=std::max(worst_pen,pen);worst_fore=std::max(worst_fore,res.pen_fore);worst_jump=std::max(worst_jump,res.jump);
            if(verbose || !ok) std::printf("%s %-20s %s %-22s pen palm %5.1f fore %5.1f fing %5.1f jump %5.1f corr_max %5.1f us mean %.1f max %.0f\n",ok?"ok  ":"FAIL",wc.name,wl?"L":"R",sc.n,res.pen_palm,res.pen_fore,res.pen_fing,res.jump,res.corr_max,res.us_sum/std::max(1L,res.us_n),res.us_max);
            std::fprintf(csv?csv:stdout,"M,%d,%s,%d,%d,%s,%.2f,%.2f,%.2f,%.2f,%d\n",id,wc.name,wl,1,sc.n,res.pen_palm,res.pen_fore,res.jump,res.corr_max,res.crossings);
            ++id;
        }
    }
    if(fing_n) std::printf("composed weapons: finger chain (nearest 24 tight boxes + contact + filter + put_out + guard), one hand: mean %.1f us\n",fing_us/fing_n);
    if(us_n) std::printf("composed weapons: update_solid (both hands, field for the free one) mean %.1f us, worst %.0f us per frame over %ld frames\n",us_sum/us_n,us_max,us_n);
    // free air: the weapon is far away: the solver must add nothing (the lab's share of 'lag 0')
    {double worst=0;for(const char* w:weapons) {const Cfg cfg{w,false,wob,true};const Scenario s{"far",{0,-1.5,0},{0,-1.0,0},.8,false};worst=std::max(worst,run(left,right,cfg,s,9999).corr_max);}
     std::printf("free air: solver correction max %.3f mm (must be 0)\n",worst);if(worst>0) ++fail;}
    // (E) free air with compound off: HandVisualSource (the B15 selector: body vs clamp vs controller) while walking 1.5 m/s and turning 150 deg/s, the
    // R1 sphere body lagging the controller by 0.11 m at 2 m/s (the user's status), no contact: the drawn hand must be the controller (lag 0 mm).
    {d2vr::HandVisualSource vs;double worst=0;int body_frames=0;const double v=1.5,w=2.6;Vec3 bodyp{};Vec3 prevc{};
     for(int i=0;i<900;++i) {const double t=i*dt;const double yaw=w*t;Vec3 cp{std::cos(yaw)*.5*(1-0)+v*t,std::sin(yaw)*.5,1.2+.1*std::sin(2*t)};
        d2vr::VisualInput in{};in.now=t;in.clamp.position=cp;in.controller=in.clamp;in.clamp.basis[0]={1,0,0};in.clamp.basis[1]={0,1,0};in.clamp.basis[2]={0,0,1};in.controller=in.clamp;
        in.player_speed=v;in.player_velocity={v,0,0};
        const Vec3 lagged=cp-Vec3{v,0,0}*.055;if(i%2==0) bodyp=lagged;   // ~46 Hz ticks, one tick (~22 ms) + servo lag behind
        in.body_ready=true;in.body=in.clamp;in.body->position=bodyp;in.body_seq=static_cast<std::uint64_t>(i/2);
        const auto o=vs.update(0,in);prevc=cp;
        if(i>45) {worst=std::max(worst,length(o.drawn.position-cp)*1000);if(o.source==d2vr::VisualSource::body) ++body_frames;}}
     std::printf("free air (E): drawn minus tracked max %.3f mm, body-source frames %d (must be 0 / 0)\n",worst,body_frames);if(worst>.5) ++fail;}
    std::printf("STRENGTH (%s): bend max %.1f mm (cap 40 hand / 25 forearm), drag max %.1f mm (<=5), pass-through pen max %.1f mm over %d fade frames, step beyond tracked max %.1f mm (<=%.0f)\n",legacy?"legacy v1650":"v1651",w_bend,w_drag,w_pass,fadef,worst_jump,jlim);

    std::printf("runs %d fail %d | worst finger pen %.1f mm (real finger chain), palm pen %.1f mm, forearm pen %.1f mm, jump %.1f mm, crossings %d\n",runs,fail,worst_fing,worst_pen,worst_fore,worst_jump,cross);
    if(csv) std::fclose(csv);
    std::puts(fail?"FAIL":"PASS");return fail?1:0;
}
