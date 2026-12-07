// v1652 (B): which physical hands draw a weapon (arm_state.hpp drawn_bits): base weapon each hand, copy each hand, swapped hand, left sword, DOTO.
#include "arm_state.hpp"
#include <cstdio>
using namespace d2vr::arm;
static int fails=0;
#define CHECK(c) do{if(!(c)){std::printf("FAIL line %d: %s\n",__LINE__,#c);++fails;}}while(0)
int main() {
    const unsigned def=pack_default;   // sword arm 1 (right), slot 1 arm 0 (left)
    CHECK(drawn_bits(def,true,false)==1u);          // base gun, left
    CHECK(drawn_bits(def,false,true)==2u);          // base sword, right
    CHECK(drawn_bits(def,true,true)==3u);
    Plan swapped{};swapped.sword_arm=0;swapped.slot1_arm=1;
    CHECK(drawn_bits(pack(swapped),true,false)==2u);   // gun swapped to the right hand
    CHECK(drawn_bits(pack(swapped),false,true)==1u);   // sword in the LEFT hand (the old fixed map said right: dropped)
    Plan sw_left{};sw_left.sword_arm=0;sw_left.slot1_arm=0;
    CHECK(drawn_bits(pack(sw_left),false,true)==1u);
    Plan copy{};copy.sword_arm=1;copy.slot1_arm=0;copy.copy[1]=Held::pistol;   // gun in the left hand, its copy in the right
    CHECK(drawn_bits(pack(copy),true,false)==3u);
    Plan copy_l{};copy_l.sword_arm=1;copy_l.slot1_arm=1;copy_l.copy[0]=Held::crossbow;   // gun swapped right, copy left
    CHECK(drawn_bits(pack(copy_l),true,false)==3u);
    Plan sword_copy{};sword_copy.sword_arm=1;sword_copy.slot1_arm=0;sword_copy.copy[0]=Held::guard_sword;   // a sword copy alone in the left
    CHECK(drawn_bits(pack(sword_copy),false,false)==1u);
    Plan doto{};doto.sword_arm=0;doto.slot1_arm=0;doto.copy[1]=Held::pistol;   // DOTO: blade left, Voltaic copy right
    CHECK(drawn_bits(pack(doto),false,true)==3u);
    CHECK(drawn_bits(def,false,false)==0u);
    if(fails) return 1;
    std::puts("drawn_bits_check ok");
}
