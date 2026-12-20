// Host check of src/menu_chain_policy.hpp (2026-12-19, v1784): the menu-chain sleep/give-way policy that removes the
// post-1739 wheel freeze. The v1693 3 s timer woke all three menu-only chains on a wheel open (logic 256 -> menus_idle=false)
// and destroyed them during gameplay 3 s later (~790 ms drain-after-destroy). Default: no timer; on-demand give-way only
// when a create is refused with XR_ERROR_LIMIT_REACHED. build/menu-sleep restores the old timer for A/B.
// cl /nologo /std:c++17 /EHsc /W4 /WX /O2 /MT /I. /Isrc tests\menu_chain_policy_check.cpp
#include "src/menu_chain_policy.hpp"
#include <cstdio>
#include <string>
#include <vector>
using namespace d2vr::menu_chain;
static int failures=0;
#define EXPECT(c) do{if(!(c)){std::printf("FAIL %s:%d %s\n",__FILE__,__LINE__,#c);++failures;}}while(0)

int main() {
    {   // "needed" follows the surfaces actually drawn, not gameplay/logic-mask state
        const Need gameplay{false,false,false,true,false,true};
        EXPECT(!needed(Kind::settings,gameplay) && !needed(Kind::controls,gameplay) && !needed(Kind::menu_band,gameplay));
        const Need wheel{false,false,false,true,false,true};   // world_scene true during the power wheel: no menu surface is drawn
        EXPECT(!needed(Kind::menu_band,wheel) && !needed(Kind::settings,wheel) && !needed(Kind::controls,wheel));
        const Need pause{false,false,false,false,false,true};  // pause menu/cutscene: the menu band is drawn
        EXPECT(needed(Kind::menu_band,pause) && !needed(Kind::settings,pause) && !needed(Kind::controls,pause));
        Need settings{true,false,false,true,false,true};EXPECT(needed(Kind::settings,settings) && !needed(Kind::menu_band,settings));
        Need guide{false,false,true,true,false,true};EXPECT(needed(Kind::controls,guide) && !needed(Kind::settings,guide));
        Need legacy{false,false,false,true,true,true};EXPECT(needed(Kind::settings,legacy));   // legacy hold-Y gate reads settings_chain_
        Need disabled{false,false,false,true,true,false};EXPECT(!needed(Kind::settings,disabled));
    }
    {   // default: no timer sleep, regardless of idle time or a wheel open
        EXPECT(!timer_sleep_due(false,true,100000,0,0,false));
        EXPECT(!timer_sleep_due(false,true,100000,1,1,false));
        // timer mode (build/menu-sleep): old behavior, due 3 s after max(used,wake), never in flight, only when menus_idle
        EXPECT(timer_sleep_due(true,true,100000,0,0,false));           // never used: sleeps on the first idle frame (old)
        EXPECT(!timer_sleep_due(true,false,100000,0,0,false));         // wheel (menus_idle=false) does not destroy
        EXPECT(!timer_sleep_due(true,true,100000,97001,0,false));      // 2.999 s after use: not yet
        EXPECT(timer_sleep_due(true,true,100000,97000,0,false));       // 3.000 s: due
        EXPECT(!timer_sleep_due(true,true,100000,0,0,true));           // in flight: never
    }
    {   // wake policy: timer mode wakes all when not menus_idle; default wakes a retired chain only when it is needed
        const Need wheel{false,false,false,true,false,true};
        EXPECT(wake_on_frame(true,false,Kind::menu_band,wheel));       // old: wheel wakes the menu band even though unused
        EXPECT(!wake_on_frame(false,false,Kind::menu_band,wheel));     // default: wheel does not wake it
        EXPECT(!wake_on_frame(false,true,Kind::menu_band,Need{false,false,false,true,false,true}));
        EXPECT(wake_on_frame(false,true,Kind::settings,Need{true,false,false,true,false,true}));
        EXPECT(wake_on_frame(false,true,Kind::controls,Need{false,false,true,true,false,true}));
        EXPECT(wake_on_frame(false,true,Kind::menu_band,Need{false,false,false,false,false,true}));
    }
    {   // on-demand give-way: only an idle, unused-by-this-frame menu chain; never needed/in-flight/same/recently used
        const Need gameplay{false,false,false,true,false,true};
        EXPECT(give_way_allowed(Kind::settings,gameplay,false,10000,0,false,false));      // never used, settings closed
        EXPECT(give_way_allowed(Kind::menu_band,gameplay,false,10000,0,false,false));     // menu band not drawn in gameplay
        EXPECT(!give_way_allowed(Kind::settings,Need{true,false,false,true,false,true},false,10000,0,false,false));
        EXPECT(!give_way_allowed(Kind::controls,Need{false,false,true,true,false,true},false,10000,0,false,false));
        EXPECT(!give_way_allowed(Kind::menu_band,Need{false,false,false,false,false,true},false,10000,0,false,false)); // pause: band drawn
        EXPECT(!give_way_allowed(Kind::menu_band,gameplay,true,10000,0,false,false));      // the chain being created
        EXPECT(!give_way_allowed(Kind::menu_band,gameplay,false,10000,0,true,false));      // still in flight
        EXPECT(!give_way_allowed(Kind::menu_band,gameplay,false,10000,0,false,true));      // already asleep
        EXPECT(!give_way_allowed(Kind::menu_band,gameplay,false,10000,9800,false,false));  // acquired 200 ms ago
        EXPECT(give_way_allowed(Kind::menu_band,gameplay,false,10000,9400,false,false));   // acquired 600 ms ago
    }
    {   // wheel simulation, native stereo with own-device stores: 13 live chains (2 eye + 8 overlays + 3 menu), limit 16.
        // Default policy: wheel opens/closes 8x -> 0 creates, 0 destroys, no 3 s fuse. Timer mode reproduces the old churn.
        struct Sim {int live{13},creates{},destroys{},asleep{};};
        auto run=[&](bool timer,int opens) {
            Sim s;std::uint64_t now=0,used=0,woke=0;bool asleep=false;
            auto tick=[&](std::uint64_t dt,bool menus_idle,bool wheel) {
                now+=dt;
                if(asleep && wake_on_frame(timer,menus_idle,Kind::menu_band,Need{false,false,false,!wheel,false,true})) {
                    asleep=false;woke=now;s.creates+=3;s.live+=3;
                }
                if(!asleep && timer_sleep_due(timer,menus_idle,now,used,woke,false)) {
                    asleep=true;s.destroys+=3;s.live-=3;
                }
            };
            for(int k=0;k<opens;++k) {   // gameplay 1 s -> wheel open 1 s -> wheel close/gameplay 4 s (crosses the 3 s fuse)
                tick(1000,true,false);
                tick(1000,false,true);    // wheel: menus_idle=false
                tick(1000,true,false);
                tick(3000,true,false);    // 3 s after the wheel wake
            }
            s.asleep=asleep?1:0;return s;
        };
        const auto def=run(false,8), old=run(true,8);
        EXPECT(def.creates==0 && def.destroys==0 && def.live==13);   // default: nothing woken, nothing torn down
        // Timer mode: first gameplay frame sleeps the three never-used menu chains (old), then each wheel wakes them and the
        // first gameplay frame 3 s later destroys them again -> the create/destroy churn that stalled the session.
        EXPECT(old.destroys>=8*2 && old.creates>=8*2);
    }
    if(failures) return 1;
    std::printf("menu_chain_policy_check: ok\n");return 0;
}
