#include "voltaic_reload_gate.hpp"
#include <cstdio>
#include <cstdlib>
#define REQ(c) do{if(!(c)){std::printf("FAIL line %d: %s\n",__LINE__,#c);std::exit(1);}}while(0)
int main() {
    { // after a load the engine test alternates pass/fail: the old gate flips the side every frame, the new one never leaves the forearm
        VoltaicReloadGate g;VoltaicReloadGate old;old.latch=false;int old_flips=0,flips=0;bool po=true,pn=true;
        for(int i=0;i<200;++i) {
            const bool agrees=(i%2)==0;bool reset=false;
            const bool o=old.decide(0,0x100,agrees),n=g.decide(0,i<100?0x100:0x200,agrees,&reset);
            if(i&&o!=po) ++old_flips;if(i&&n!=pn) ++flips;po=o;pn=n;
        }
        REQ(old_flips>=190);REQ(flips==0);REQ(g.resets==1);
    }
    { // a new entity starts on the forearm even when the first test fails (stale frame), stale latch from the old gun is dropped
        VoltaicReloadGate g;REQ(g.decide(1,0x10,true));REQ(!g.decide(1,0x10,false)==false);
        bool reset=false;REQ(g.decide(1,0x20,false,&reset));REQ(reset);
    }
    { // a gun the engine truly keeps elsewhere still goes to the hand after `hold` failures, and returns on the first pass
        VoltaicReloadGate g;REQ(g.decide(0,1,true));
        unsigned i=0;for(;i<200 && g.decide(0,1,false);++i) {}
        REQ(i==VoltaicReloadGate::hold);REQ(g.decide(0,1,true));
    }
    { // never agreed on a first sight of the same entity (no reset): refused after hold, as before
        VoltaicReloadGate g;unsigned n=0;while(g.decide(0,5,false)) ++n;REQ(n<=VoltaicReloadGate::hold);
    }
    std::puts("voltaic_reload_gate_check OK");return 0;
}
