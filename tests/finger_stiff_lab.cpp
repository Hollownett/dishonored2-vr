// v1651 finger stiffness lab: a contact (weapon edge / other hand) presses the fingers to several depths at several speeds, or flips between
// two solutions every frame; FingerStiffness is the last stage. Metrics per case: max joint deviation from the controller pose (deg), max
// per-frame step of that deviation (deg), tip-penetration proxy = what the cap let through, sign flips of the deviation's motion at rest.
// "legacy" rows = the raw contact pose (what v1650 drew). Acceptance: deviation <= finger_stiff_cap_degrees (v1652: 18/21/24), step <= 3, no oscillation.
#include "finger_ik.hpp"
#include <cstdio>
#include <cmath>
using namespace d2vr::rig;
using Pose=std::array<std::array<float,3>,5>;
static const double R2D=180/3.14159265358979323846;
int main() {
    const double dt=1./90;int fails=0;
    struct Case {const char* name;double depth_deg,rate_deg_frame;bool flip;};
    const Case cases[]={{"slow shallow 5",5,.5,false},{"slow 15",15,1,false},{"med 40",40,3,false},{"fast 90",90,20,false},{"step 90",90,1000,false},{"flip +-60",60,1000,true}};
    std::printf("%-14s %-7s %9s %9s %9s %6s\n","case","mode","dev_max","step_max","index+","osc");
    for(const Case& c:cases) for(int legacy=0;legacy<2;++legacy) {
        FingerStiffness st;Pose input{};
        for(unsigned f=0;f<5;++f) for(unsigned j=0;j<3;++j) input[f][j]=static_cast<float>((f==1?.9:.3)*(j+1)*.4);   // a trigger / grip pose
        double devmax[3]={},stepmax=0,idxpos=0;int osc=0;Pose prev=input;double lastd=0;
        for(int fr=0;fr<400;++fr) {
            double press=fr<5?0:c.flip?((fr&1)?c.depth_deg:-c.depth_deg):std::min(c.depth_deg,fr*c.rate_deg_frame);
            if(!c.flip && fr>200) press=std::max(0.,c.depth_deg-(fr-200)*c.rate_deg_frame);   // let go again
            Pose t=input;for(unsigned f=0;f<5;++f) for(unsigned j=0;j<3;++j) t[f][j]+=static_cast<float>(press/R2D*(f==1&&press<0?1:1));
            if(!legacy) st.apply(t,input,dt);
            for(unsigned f=0;f<5;++f) for(unsigned j=0;j<3;++j) {
                const double d=(t[f][j]-input[f][j])*R2D;devmax[j]=std::max(devmax[j],std::abs(d));
                stepmax=std::max(stepmax,std::abs((t[f][j]-prev[f][j])*R2D));
                if(f==1) idxpos=std::max(idxpos,d);
            }
            if(!c.flip && fr>100 && fr<200) {const double d=(t[2][0]-prev[2][0])*R2D;if(d*lastd<-1e-6) ++osc;lastd=d;}
            prev=t;
        }
        std::printf("%-14s %-7s %4.1f/%4.1f/%4.1f %9.2f %9.2f %6d\n",c.name,legacy?"legacy":"stiff",devmax[0],devmax[1],devmax[2],stepmax,idxpos,osc);
        if(!legacy) {
            if(devmax[0]>finger_stiff_cap_degrees[0]+.01||devmax[1]>finger_stiff_cap_degrees[1]+.01||devmax[2]>finger_stiff_cap_degrees[2]+.01) {std::printf("FAIL cap\n");++fails;}
            if(stepmax>3.01) {std::printf("FAIL step\n");++fails;}
            if(idxpos>1e-3) {std::printf("FAIL index bends past input\n");++fails;}
            if(osc) {std::printf("FAIL osc\n");++fails;}
        }
    }
    // shallow contact moves a finger less than its raw bend (stiffness)
    {FingerStiffness st;Pose in{},t{};t[2][0]=static_cast<float>(5/R2D);for(int i=0;i<30;++i) {Pose x=t;st.apply(x,in,dt);t=t;if(i==29&&!(x[2][0]<t[2][0]*.95)) {std::printf("FAIL stiffness\n");++fails;}}}
    std::printf(fails?"finger_stiff_lab FAILED\n":"finger_stiff_lab ok\n");
    return fails?1:0;
}
