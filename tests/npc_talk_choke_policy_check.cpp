#include "../src/npc_talk_choke_policy.hpp"
#include <cstdio>
#include <cstdlib>
#include <limits>

using namespace d2vr;
static int fails=0;
#define CHECK(c) do{if(!(c)){std::printf("FAIL line %d: %s\n",__LINE__,#c);++fails;}}while(0)

int main() {
    // Talk offer + Y -> talk, whichever source says Talk (strict receipt, raw native prompt, gaze preview); grip never talks.
    CHECK(y_talks(true,false,false));
    CHECK(y_talks(false,true,false));    // misclassified: the strict receipt missed, the raw native prompt says Talk
    CHECK(y_talks(false,false,true));    // faced, not pointed at: the gaze preview's Talk
    CHECK(!y_talks(false,false,false));
    CHECK(!grip_talks());
    {   // Talk offer + sensor choke only (v1651): no choke, even in legacy-off with the hand far away
        ChokeOfferIn in;in.sensor_offer=true;in.talk_offer=true;
        const auto o=choke_offers_allowed(in);CHECK(!o.sensor && !o.hud);
    }
    {   // Talk offer + HUD choke prompt, hand far: Talk wins, no choke
        ChokeOfferIn in;in.hud_offer=true;in.talk_offer=true;
        const auto o=choke_offers_allowed(in);CHECK(!o.hud && !o.sensor);
    }
    {   // choke HUD offer + grip -> choke
        ChokeOfferIn in;in.hud_offer=true;
        CHECK(choke_offers_allowed(in).hud);
    }
    {   // sensor-only, hand far from the neck -> no choke
        ChokeOfferIn in;in.sensor_offer=true;
        CHECK(!choke_offers_allowed(in).sensor);
    }
    {   // sensor + hand at the neck -> choke, also with a Talk offer up
        ChokeOfferIn in;in.sensor_offer=true;in.hand_at_neck=true;
        CHECK(choke_offers_allowed(in).sensor);
        in.talk_offer=true;CHECK(choke_offers_allowed(in).sensor);
        in.hud_offer=true;CHECK(choke_offers_allowed(in).hud);
    }
    {   // a running choke keeps its sensor while the hand moves
        ChokeOfferIn in;in.sensor_offer=true;in.running=true;
        CHECK(choke_offers_allowed(in).sensor);
    }
    {   // no offer at all: hand at the neck chokes nothing (the game has to allow it)
        ChokeOfferIn in;in.hand_at_neck=true;
        const auto o=choke_offers_allowed(in);CHECK(!o.sensor && !o.hud);
    }
    {   // build/legacy-choke-sensor restores v1651: the sensor alone offers, Talk does not veto
        ChokeOfferIn in;in.legacy=true;in.sensor_offer=true;in.talk_offer=true;
        CHECK(choke_offers_allowed(in).sensor);
        in.hud_offer=true;CHECK(choke_offers_allowed(in).hud);
    }
    // neck geometry: within 12 cm of the neck or head sphere surface; unread (-1) or NaN never
    const double nan=std::numeric_limits<double>::quiet_NaN();
    CHECK(hand_at_npc_neck(.20,.10,-1,0));       // 10 cm from the surface
    CHECK(!hand_at_npc_neck(.40,.10,-1,0));
    CHECK(hand_at_npc_neck(.60,.10,.18,.10));    // head close, neck far
    CHECK(!hand_at_npc_neck(-1,0,-1,0));
    CHECK(!hand_at_npc_neck(nan,0,nan,0));
    std::printf(fails?"npc_talk_choke_policy_check FAILED %d\n":"npc_talk_choke_policy_check ok\n",fails);
    return fails?1:0;
}
