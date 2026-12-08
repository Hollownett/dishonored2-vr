// spacewarp_variable::Line: a stall's frames keep the usual delay and get their whole deviation; a clock break restarts the line.
#include "../src/spacewarp_variable.hpp"
#include <cmath>
#include <cstdio>
int main() {
    using d2vr::spacewarp_variable::Line;const double T=1/120.;Line l;bool ok=true;
    for(int i=0;i<40;++i) l.add(i*.02,i*.02+.03,T);                   // usual: displayed 30 ms after its content
    ok=ok && std::abs(l.off)<1e-9 && std::abs(l.mean-.03)<1e-6;
    l.add(40*.02,40*.02+.03+.05,T);ok=ok && std::abs(l.off-.05)<1e-6;  // a 50 ms stall: the whole 50 ms (6 periods)
    l.add(41*.02,41*.02+.03+.04,T);ok=ok && std::abs(l.off-.04)<1e-6 && std::abs(l.mean-.03)<1e-6;   // the usual delay stays
    l.add(42*.02,42*.02+.03+.2,T);ok=ok && std::abs(l.off-8*T)<1e-9;   // capped at 8 periods
    l.add(43*.02,43*.02+5,T);ok=ok && l.off==0 && l.n==1;               // a clock break: a new line
    Line m;for(int i=0;i<40;++i) m.add(i*.02,i*.02+.03,T);
    for(int i=40;i<60;++i) m.add(i*.02,i*.02+.07,T);ok=ok && std::abs(m.off)<1e-6 && std::abs(m.mean-.07)<1e-6;   // a delay that stays: a new line
    std::printf("spacewarp_line_check: %s\n",ok?"all passed":"FAILED");return ok?0:1;
}
