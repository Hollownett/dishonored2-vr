// Host check of src/anchor_smoother.hpp FlightZFilter (2026-11-27: the Foresight spirit's camera bob).
// cl /nologo /std:c++17 /EHsc /W4 /WX /I. tests\flight_z_filter_check.cpp && flight_z_filter_check.exe
#include "src/anchor_smoother.hpp"
#include <cmath>
#include <cstdio>

static int failures=0;
#define EXPECT(c) do{if(!(c)){std::printf("FAIL %s:%d %s\n",__FILE__,__LINE__,#c);++failures;}}while(0)

int main() {
    const double dt=1./90,pi=3.14159265358979323846;
    {   // a steady 5 m/s climb: no lag once settled (AnchorSmoother rode 0.2 m behind)
        d2vr::FlightZFilter f;double out=0;
        for(int i=0;i<180;++i) out=f.update(5*i*dt,dt,1);
        EXPECT(std::fabs(out-5*179*dt)<.01);
    }
    {   // a 4 Hz, 5 cm bob on a hover is reduced to under a third; a 1 Hz drift passes mostly
        d2vr::FlightZFilter f;double peak=0;
        for(int i=0;i<450;++i) {const double out=f.update(.05*std::sin(2*pi*4*i*dt),dt,1);if(i>180) peak=std::fmax(peak,std::fabs(out));}
        EXPECT(peak<.05/3);
        d2vr::FlightZFilter g;double slow=0;
        for(int i=0;i<450;++i) {const double out=g.update(.05*std::sin(2*pi*.5*i*dt),dt,1);if(i>180) slow=std::fmax(slow,std::fabs(out));}
        EXPECT(slow>.035);
    }
    {   // a teleport (Foresight exit) or a new epoch snaps to raw
        d2vr::FlightZFilter f;for(int i=0;i<30;++i) f.update(1.0,dt,1);
        EXPECT(f.update(4.0,dt,1)==4.0 && f.resets()==1);
        EXPECT(f.update(4.0,dt,2)==4.0);
        EXPECT(std::isnan(f.update(NAN,dt,2)));
    }
    if(failures) return 1;
    std::printf("flight_z_filter_check: ok\n");return 0;
}
