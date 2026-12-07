// v1653 (helper S) reaction lab: armed hand displacement, bare hand overreaction ratio, rest jitter, steps, penetration. Run: build\check-one.cmd hand_reaction_lab (HR_LEGACY=1: legacy_contact_mass)
#include "../src/hand_pair_collision.hpp"
#include "../src/full_body_driver.hpp"
#include "../src/hand_bind.hpp"
#include "../src/weapon_profile.hpp"
#include "../src/weapon_solid.hpp"
#include "../src/hand_weapon_contact.hpp"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
namespace r=d2vr::rig;
using d2vr::Vec3;using d2vr::dot;using d2vr::length;using d2vr::cross;using d2vr::unit;
namespace {
struct Hand {r::HandGeometry geometry{};d2vr::WorldTrackedPose palm{};};
Hand real_hand(bool right) {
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
constexpr double dt=1./90;
struct Frame {Vec3 o;Vec3 b[3];Vec3 to_world(Vec3 l) const {return o+b[0]*l.x+b[1]*l.y+b[2]*l.z;}};
Frame make_frame(Vec3 o,double yaw,double pitch) {
    const Vec3 f{std::cos(yaw)*std::cos(pitch),std::sin(yaw)*std::cos(pitch),std::sin(pitch)};
    const Vec3 y=unit(cross({0,0,1},f));const Vec3 z=cross(f,y);return {o,{f,y,z}};
}
Vec3 rotz(Vec3 v,double a) {const double c=std::cos(a),s=std::sin(a);return {v.x*c-v.y*s,v.x*s+v.y*c,v.z};}
double depth_in(const d2vr::WeaponSolid& F,Vec3 a,Vec3 b,double rad) {
    const double len=length(b-a);const int m=std::max(2,static_cast<int>(std::ceil(len/.005)));double fm=1e9;
    for(int i=0;i<=m;++i) fm=std::min(fm,F.field(a+(b-a)*(static_cast<double>(i)/m)));
    return rad-fm;
}
double seg_dist(Vec3 p1,Vec3 q1,Vec3 p2,Vec3 q2) {
    const Vec3 d1=q1-p1,d2=q2-p2,rr=p1-p2;const double a=dot(d1,d1),e=dot(d2,d2),f=dot(d2,rr);double s=0,t=0;
    if(a<=1e-12&&e<=1e-12) return length(rr);
    if(a<=1e-12) t=std::clamp(f/e,0.,1.);
    else {const double c=dot(d1,rr);
        if(e<=1e-12) s=std::clamp(-c/a,0.,1.);
        else {const double b=dot(d1,d2),den=a*e-b*b;s=den>1e-12?std::clamp((b*f-c*e)/den,0.,1.):0.;t=(b*s+f)/e;
            if(t<0) {t=0;s=std::clamp(-c/a,0.,1.);} else if(t>1) {t=1;s=std::clamp((b-c)/a,0.,1.);}}}
    return length((p1+d1*s)-(p2+d2*t));
}

struct Rs {double armed_disp{},bare_disp{},need{},resp{},jit{},step{},pen{};int jumps{};};
double pen_of(int kind,double t) {   // mm the TRACKED free hand is pushed into the other side
    switch(kind) {
    case 0: return t<.2?0.:1.5;                                     // graze
    case 1: return t<.2?0.:t<.4?(t-.2)/.2*8.:8.;                    // rest 8 mm
    case 2: return t<.2?0.:std::min(22.,(t-.2)*10.);                // slow press 10 mm/s to 22 mm (past that the hands are inside each other)
    case 3: {const double u=t-.2;return u<0?0.:u<.1?u/.1*15.:u<.2?(.2-u)/.1*15.:0.;}   // quick tap 15 mm
    case 5: return t<.2?0.:std::min(40.,(t-.2)*10.);                // slow press to 40 mm: reported only (the hands end up inside each other; v1652: 104 mm, 28 mm pen, 77 mm step)
    case 4: return t<.2?0.:6.;                                      // rub (slides along)
    }
    return 0;
}
struct Cap {Vec3 a,b;double r;bool fore;};
unsigned caps_of(const d2vr::HwcSide& h,Vec3 off,Cap* o) {unsigned n=0;for(unsigned q=0;q<h.solid_n;++q) o[n++]={h.solid[q].a+off,h.solid[q].b+off,h.solid[q].radius,false};
    if(h.has_forearm) o[n++]={h.forearm.a+off,h.forearm.b+off,.035,true};return n;}
// depth of the free side's capsules (offset cf) against the armed side: its palm/forearm capsules (offset cw) and, for a bare free hand, its weapon solid
double depth_pair(const d2vr::HwcSide& f,Vec3 cf,const d2vr::HwcSide& w,Vec3 cw,const d2vr::WeaponSolid& sol,const d2vr::WeaponSolid& solf,bool both) {
    Cap fc[24],wc[24];const unsigned nf=caps_of(f,cf,fc),nw=caps_of(w,cw,wc);double d=-1;
    for(unsigned q=0;q<nf;++q) {
        for(unsigned p=0;p<nw;++p) if(!(fc[q].fore&&wc[p].fore)) d=std::max(d,fc[q].r+wc[p].r-seg_dist(fc[q].a,fc[q].b,wc[p].a,wc[p].b));
        {d2vr::WeaponSolid Fw=sol;Fw.origin=Fw.origin+cw;d=std::max(d,depth_in(Fw,fc[q].a,fc[q].b,fc[q].r));}}
    if(both) for(unsigned p=0;p<nw;++p) {d2vr::WeaponSolid Fw=solf;Fw.origin=Fw.origin+cf;d=std::max(d,depth_in(Fw,wc[p].a,wc[p].b,wc[p].r));}
    return d;
}
// both false: bare free hand against an armed hand. both true: two armed hands (dual wield), palms and forearms against each other.
Rs run(const Hand& left,const Hand& right,int kind,bool both,bool wl,double nk) {
    const auto prof=d2vr::weapon_profile_for("sword");const double tip=prof.st[prof.n-1].x;
    const unsigned W=wl?0u:1u,Fi=1u-W;const Hand& wh=wl?left:right;const Hand& fh=wl?right:left;
    d2vr::HandWeaponContact hwc;Rs res{};const int n=static_cast<int>(2.6/dt);
    unsigned seed=12345;const auto rnd=[&]{seed=seed*1664525u+1013904223u;return (static_cast<double>(seed>>8)/16777216.-.5)*3.4;};   // +-1.7 mm uniform: ~1 mm rms
    const Frame wf=make_frame({0,0,1.15},.35,.25);
    const double side=wl?-1.:1.;const double xc=both?0.:.6*tip;
    const auto build=[&](double dy,double xs,Vec3 nz,Vec3 nw,d2vr::HwcSide (&hs)[2],d2vr::WorldTrackedPose& gW,d2vr::WorldTrackedPose& gF,d2vr::WeaponSolid& sW,d2vr::WeaponSolid& sF) {
        gW=wh.palm;gW.position=wf.o+nw;gF=fh.palm;gF.position=wf.to_world(Vec3{xc+xs,side*dy,0})+nz;hs[0]=hs[1]=d2vr::HwcSide{};
        for(unsigned s=0;s<2;++s) {hs[s].tracked=true;const auto& g=s==W?gW:gF;hs[s].part[0]={g.position,g.position,.045};
            const auto& hg=s==W?wh:fh;d2vr::HwcCapsule t2[d2vr::HwcSide::solid_max];r::FingerAngles z0{};r::solid_hand_capsules(hg.geometry,g,&z0,t2);
            const Vec3 fd=unit(t2[10].b-g.position);hs[s].has_forearm=true;hs[s].forearm={g.position-fd*.08,g.position-fd*.30+Vec3{0,0,-.10},.045};}
        sW=d2vr::weapon_solid({gW.position,{wf.b[0],wf.b[1],wf.b[2]}},prof.st,prof.n,1.);
        hs[W].has_weapon=true;hs[W].weapon_is_blade=true;hs[W].heavy=true;hs[W].part[1]={gW.position,gW.position+wf.b[0]*tip,.02};hs[W].weapon_solid=&sW;
        hs[W].forearm={gW.position-wf.b[0]*.08,gW.position-wf.b[0]*.30+Vec3{0,0,-.10},.045};
        if(both) {const Vec3 fo=gF.position;sF=d2vr::weapon_solid({fo,{wf.b[0],wf.b[1],wf.b[2]}},prof.st,prof.n,1.);
            hs[Fi].has_weapon=true;hs[Fi].weapon_is_blade=true;hs[Fi].heavy=true;hs[Fi].part[1]={fo,fo+wf.b[0]*tip,.02};hs[Fi].weapon_solid=&sF;hs[Fi].forearm={fo-wf.b[0]*.08,fo-wf.b[0]*.30+Vec3{0,0,-.10},.045};}
        hs[W].solid_n=r::solid_hand_capsules(wh.geometry,gW,nullptr,hs[W].solid);hs[Fi].solid_n=r::solid_hand_capsules(fh.geometry,gF,nullptr,hs[Fi].solid);
    };
    // dy giving a tracked depth of pen at slide position xs (bisect; the depth falls as dy grows)
    const auto dy_for=[&](double pen,double xs){double lo=-.1,hi=.5;for(int q=0;q<28;++q){const double m=(lo+hi)/2;d2vr::HwcSide hs[2];d2vr::WorldTrackedPose a,b;d2vr::WeaponSolid s1,s2;build(m,xs,{},{},hs,a,b,s1,s2);
        if(depth_pair(hs[Fi],{},hs[W],{},s1,s2,both)>pen) lo=m;else hi=m;}return hi;};
    Vec3 prev_c{},prev_d{},prev_T{},prev_pos[2]{};double jsum=0;int jn=0,pn=0;bool have=false;double prev_gap=0;
    for(int i=0;i<n;++i) {
        const double t=i*dt;const double pen=pen_of(kind,t)*.001;const double xs=kind==4?std::min(.1,.2*std::max(0.,t-.2))-.05:0.;
        const Vec3 nz{rnd()*.001*nk,rnd()*.001*nk,rnd()*.001*nk},nw{};   // tracker noise (~1 mm rms) on the free hand; the armed hand is held still (its own noise moves its surface, which no filter hides)
        d2vr::HwcSide hs[2];d2vr::WorldTrackedPose gW,gF;d2vr::WeaponSolid sW,sF;
        build(dy_for(pen,xs),xs,nz,nw,hs,gW,gF,sW,sF);const Vec3 cn=nz*-1.;   // cn: the noiseless tracked pose minus the noisy one
        if(i) for(unsigned q=0;q<2;++q) hs[q].vel[0]=hs[q].vel[1]=(hs[q].part[0].a-prev_pos[q])*(1/dt);
        for(unsigned q=0;q<2;++q) prev_pos[q]=hs[q].part[0].a;
        const auto out=hwc.update_solid(hs,dt,true);
        const Vec3 cF=out.correction[Fi],cW=out.correction[W];
        if(std::getenv("HR_TRACE")&&!both&&kind==4&&!wl&&nk==1.&&i>140&&i<190) std::printf("f%d pen %.1f cF %.1f %.1f %.1f cW %.1f %.1f %.1f weap %d fo %d\n",i,pen*1000,cF.x*1000,cF.y*1000,cF.z*1000,cW.x*1000,cW.y*1000,cW.z*1000,(int)out.weapons,(int)out.forearm);
        if(std::getenv("HR_TR")&&nk==0.&&both&&kind==std::atoi(std::getenv("HR_TR"))&&!wl&&(i%8==0||(i>215&&i<240))) std::printf("f%d pen %.1f cF %.1f %.1f %.1f cW %.1f %.1f %.1f weap %d fo %d depth %.1f\n",i,pen*1000,cF.x*1000,cF.y*1000,cF.z*1000,cW.x*1000,cW.y*1000,cW.z*1000,(int)out.weapons,(int)out.forearm,out.depth*1000);
        d2vr::HwcSide hc[2];d2vr::WorldTrackedPose a0,b0;d2vr::WeaponSolid c1,c2;build(dy_for(pen,xs),xs,{},{},hc,a0,b0,c1,c2);const double needd=std::max(0.,depth_pair(hc[Fi],{},hc[W],{},c1,c2,both));   // the overlap of the noiseless TRACKED poses
        const double pd=depth_pair(hs[Fi],cF,hs[W],cW,sW,sF,both);
        if(i>3) res.pen=std::max(res.pen,pd*1000);
        if(t>.3) {res.need=std::max(res.need,needd*1000);res.resp=std::max(res.resp,both?length(cF+cn-cW)*1000:length(cF+cn)*1000);}
        res.armed_disp=std::max(res.armed_disp,length(cW)*1000);if(both) res.armed_disp=std::max(res.armed_disp,length(cF)*1000);else res.bare_disp=std::max(res.bare_disp,length(cF+cn)*1000);
        if(have&&i>3){const double st=(length((hs[Fi].part[0].a+cF)-prev_d)-length(hs[Fi].part[0].a-prev_T))*1000;/*beyond the tracked hand's own motion*/res.step=std::max(res.step,st);if(st>4.) ++res.jumps;}   // drawn minus the noiseless tracked pose: the frame-to-frame change of the offset the player sees
        if(t>.8){const double g=pd*1000;if(pn++) {jsum+=(g-prev_gap)*(g-prev_gap);++jn;}prev_gap=g;}
        prev_c=cF+cn;prev_d=hs[Fi].part[0].a+cF;prev_T=hs[Fi].part[0].a;have=true;
    }
    res.jit=jn?std::sqrt(jsum/jn):0;return res;
}
}  // namespace
int main() {
    const Hand left=real_hand(false),right=real_hand(true);
    d2vr::HandWeaponContact::legacy_contact_mass=std::getenv("HR_LEGACY")!=nullptr;
    if(std::getenv("HR_SPRING")) d2vr::HandWeaponContact::react_armed_s=std::atof(std::getenv("HR_SPRING"));if(std::getenv("HR_DEAD")) d2vr::HandWeaponContact::react_dead=std::atof(std::getenv("HR_DEAD"));if(std::getenv("HR_MAX")) d2vr::HandWeaponContact::react_armed_max=std::atof(std::getenv("HR_MAX"));
    const char* names[]={"graze1.5","rest8","press22","tap15","rub6","press40"};int fail=0;
    double amax=0,rmax=0,jmax=0,smax=0,pmax=0;int jumps=0;
    for(int both=0;both<2;++both) for(int k=0;k<6;++k) for(int wl=0;wl<2;++wl) {
        const Rs r=run(left,right,k,both==1,wl==1,0.);      // clean tracked poses: displacement, ratio, penetration
        const Rs rn=run(left,right,k,both==1,wl==1,1.);     // ~1 mm rms tracker noise on the free hand: jitter, steps, jumps
        // ratio: the response (bare: drawn minus tracked; armed pair: relative separation) over the overlap the tracked poses need undone
        const double ratio=r.need>3.?r.resp/r.need:0.;const bool gz=k==0,rest=k==1;
        const bool ok=(k==5&&both)||(r.armed_disp<=(both?19.:1.5) && ((k>=4&&both)||r.resp<=1.1*r.need+2.5) && (r.need>3.||r.resp<=3.1) && (!(gz||rest)||both||rn.jit<=.5) && rn.jumps==0 && r.pen<=(gz?4.7:5.3) && rn.pen<=(gz?4.7:5.3+1.));
        if(!ok) ++fail;amax=std::max(amax,r.armed_disp);rmax=std::max(rmax,ratio);if(gz||rest) jmax=std::max(jmax,rn.jit);smax=std::max(smax,rn.step);pmax=std::max(pmax,std::max(r.pen,rn.pen));jumps+=rn.jumps;
        std::printf("%s %-10s %s %-8s armed_disp %6.2f resp %6.2f need %5.1f ratio %5.2f | pen %5.2f | noisy: jit %5.2f step %5.2f pen %5.2f jumps %d\n",ok?"ok  ":"FAIL",both?"armed2":"armed+bare",wl?"L":"R",names[k],r.armed_disp,r.resp,r.need,ratio,r.pen,rn.jit,rn.step,rn.pen,rn.jumps);
    }
    std::printf("REACTION (%s): fail %d | armed disp max %.2f mm | ratio max %.2f (<=1.1) | rest jitter max %.2f mm (<=.5) | step max %.2f | pen max %.2f | jumps %d\n",d2vr::HandWeaponContact::legacy_contact_mass?"legacy":"new",fail,amax,rmax,jmax,smax,pmax,jumps);
    std::puts(fail?"FAIL":"PASS");return fail?1:0;
}
