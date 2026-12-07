#include "../src/voltaic_first_mount.hpp"
#include <cstdio>
using namespace d2vr;
static int bad=0;
#define CHK(c) do{if(!(c)){std::printf("FAIL %s:%d %s\n",__FILE__,__LINE__,#c);++bad;}}while(0)
int main() {
    VoltaicMountFacts f{true,true,false,false,true,true,true,true,"Empty"};
    CHK(voltaic_first_mount(f));                                  // Empty + mounted gun entity -> Voltaic
    { auto g=f;g.pose="";CHK(voltaic_first_mount(g)); }
    { auto g=f;g.gun_entity=false;CHK(!voltaic_first_mount(g)); } // Empty, no entity
    { auto g=f;g.shown=false;CHK(!voltaic_first_mount(g)); }      // hidden = holstered
    { auto g=f;g.bound=false;CHK(!voltaic_first_mount(g)); }
    { auto g=f;g.alive=false;CHK(!voltaic_first_mount(g)); }
    { auto g=f;g.stow=true;CHK(!voltaic_first_mount(g)); }        // v1521 stow
    { auto g=f;g.slot1_item=true;CHK(!voltaic_first_mount(g)); }
    { auto g=f;g.knob_on=false;CHK(!voltaic_first_mount(g)); }
    { auto g=f;g.voltaic_build=false;CHK(!voltaic_first_mount(g)); }
    for(const char* n:{"Mine","HookMine","Blink","Grenade","Heart","Possession"}) {auto g=f;g.pose=n;CHK(!voltaic_first_mount(g));}   // v1519: never a mine or power
    { auto g=f;g.pose="GaussGun";CHK(!voltaic_first_mount(g)); }  // handled by the pose-name path as before
    CHK(is_voltaic_spawn_name("ply_billie_gaussgun01_4"));CHK(!is_voltaic_spawn_name("ply_billie_assassinsword01_3"));CHK(!is_voltaic_spawn_name("hook_mine_equipment_7"));
    std::puts(bad?"FAILED":"ok");return bad;
}
