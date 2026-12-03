// Row A: a gun thrown into the world flies like the dropped sword (SwordFlight), the API contracts of NativeWeaponHands' gun copies, and grip offsets.
#define NOMINMAX
#include "../src/native_weapon_hands.hpp"
#include <cassert>
#include <cmath>
#include <cstring>
#include <iostream>
namespace d2vr {
struct GunCopiesFixture {
    static void run() {
        using NWH=NativeWeaponHands;
        // flag, intern and request validation
        assert(!NWH::dual_wield());NWH::dual_wield(true);assert(NWH::dual_wield());
        {
            char name[]="models/weapons/gun_elite/elite_gun.def";
            NWH::Request r{};r.op=NWH::Op::gun_drop;r.decl=name;r.vel={1,2,3};
            assert(NWH::request(r));
            name[0]='X'; // the caller's string may die: the queued name is the interned copy
            const auto q=NWH::queue_.back();
            assert(q.decl && !std::strcmp(q.decl,"models/weapons/gun_elite/elite_gun.def") && q.decl!=name);
            NWH::Request r2=r;r2.decl="models/weapons/gun_elite/elite_gun.def";assert(NWH::request(r2) && NWH::queue_.back().decl==q.decl); // same string, same pointer
            NWH::Request nan{};nan.op=NWH::Op::gun_drop;nan.vel={NAN,0,0};assert(!NWH::request(nan));
            NWH::queue_.clear();
        }
        // held_copy wants: interned, nullptr clears
        NWH::held_copy(1,"models/weapons/gun_elite/elite_gun.def");
        assert(NWH::held_want_[1].load() && !std::strcmp(NWH::held_want_[1].load(),"models/weapons/gun_elite/elite_gun.def") && !NWH::held_want_[0].load());
        NWH::held_copy(1,nullptr);assert(!NWH::held_want_[1].load());
        NWH::held_copy(0,"");assert(!NWH::held_want_[0].load());
        assert(!NWH::held_copy_pose(0) && !NWH::gun_copy().present && !NWH::gun_copy_native().present);
        // grip offsets: a native twin's measured offset (slot 1, measured on the left hand = side 0), mirrored at the right hand; unknown defs get the constant
        {
            const char* gun=NWH::mirror_def_names[1];held_copy::Pose off{{.04,-.02,.05},{Vec3{1,0,0},Vec3{0,1,0},Vec3{0,0,1}}};
            held_copy::Pose got{};bool mirrored{};
            const double pistol_x=held_copy::grip_constant(held_copy::Kind::pistol).offset.position.x;
            assert(!NWH::grip_offset(gun,0,got,mirrored) && !mirrored && got.position.x==pistol_x && pistol_x!=0); // nothing measured yet: the pistol constant (measured on the left)
            assert(!NWH::grip_offset(gun,1,got,mirrored) && mirrored);                                            // ... mirrored at the right hand
            NWH::meas_[1].locked=true;NWH::meas_[1].def=1;NWH::meas_[1].offset.value=off;
            assert(NWH::grip_offset(gun,0,got,mirrored) && !mirrored && got.position.y==-.02);
            assert(NWH::grip_offset(gun,1,got,mirrored) && mirrored);
            assert(!NWH::grip_offset("models/weapons/gun_elite/elite_gun.def",0,got,mirrored) && got.position.x==pistol_x); // another def: its kind's constant
            NWH::meas_[1]=HeldSlot{};
            NWH::mirror_slots_[0].locked=true;NWH::mirror_slots_[0].def=0;NWH::mirror_slots_[0].side=1;NWH::mirror_slots_[0].offset.value=off; // the sword, measured by the mirror on the right hand
            assert(NWH::grip_offset(NWH::mirror_def_names[0],1,got,mirrored) && !mirrored && NWH::grip_offset(NWH::mirror_def_names[0],0,got,mirrored) && mirrored);
            NWH::mirror_slots_[0]=HeldSlot{};
            NWH::meas_[1].locked=true;NWH::meas_[1].def=1;NWH::meas_[1].side=1;NWH::meas_[1].offset.value=off; // v758: the gun crossed to the right hand, measured there
            assert(NWH::grip_offset(gun,1,got,mirrored) && !mirrored && NWH::grip_offset(gun,0,got,mirrored) && mirrored);
            NWH::meas_[1]=HeldSlot{};
        }
        // status is JSON-shaped and carries no raw quotes from a def name
        NWH::held_failed=1;std::snprintf(NWH::held_last_failed_.data(),NWH::held_last_failed_.size(),"bad\"name\\x");
        const auto st=NWH::gun_status();
        assert(st.find("\"lying\":[null,null]")!=std::string::npos && st.find("bad?name?x")!=std::string::npos && st.front()=='{' && st.back()=='}');
        assert(st.find("\"stuns\":[0,0,0],")!=std::string::npos); // v783: thrown gun, gun bash, thrown gadget stuns
        {int fault{};std::vector<std::uintptr_t> struck;auto no_read=[](std::uintptr_t,void*,std::size_t){assert(!"a slow throw reads nothing");return false;};
         assert(!NWH::thrown_stun(0x140000000ull,no_read,{},{1,0,0},{1,0,0},.1,2.9,0,0,struck,fault) && struck.empty());} // under 3 m/s: no stun
        // a lying gun is published with its pose and def, and the hip is told the gun is out
        {
            auto& g=NWH::lying_[1];g.present=true;g.native=true;g.kind=1;g.def=NWH::mirror_def_names[1];g.since=5;g.flight.pos={1,2,3};g.flight.axis={Vec3{0,1,0},Vec3{-1,0,0},Vec3{0,0,1}};
            NWH::gun_native_lying_=true;
            NWH::publish_guns();
            const auto c=NWH::gun_copy(1);
            assert(c.present && c.native && c.kind==1 && c.pos[2]==3 && c.axis[0]==0 && c.axis[1]==1 && c.since==5 && !NWH::gun_copy(0).present);
            assert(NWH::gun_copy_native().present && NWH::gun_status().find("\"lying\":[null,{")!=std::string::npos);
            NWH::guns_forget();NWH::publish_guns();assert(!NWH::gun_copy(1).present && !NWH::gun_native_lying_);
        }
        {   // v1123: the copy's animation component gets the equip's Resume / the holster's Suspend only against the pinned engine code
            const std::uintptr_t base=0x140000000ull;
            auto none=[](std::uintptr_t,void*,std::size_t){return false;};
            NWH::equip_anim(base,none,1,0x5000);   // no game: nothing read past it, nothing called
            assert(NWH::anim_resumes.load()==0 && NWH::anim_faults.load()==0 && NWH::anim_seen_[1].load()==-1 && NWH::anim_pin_.load()==-1);
            struct Code {std::uintptr_t at;std::vector<unsigned char> b;};
            std::vector<Code> image{   // Dishonored2.exe (game sha256 b671f824...): Resume / Suspend thunks, the handle resolver, equip and holster call sites
                {0x7e79a0,{0x48,0x8b,0x15,0xe9,0xd8,0x1b,0x03,0x48,0x8b,0x92,0x60,0x89,0x1e,0x00,0xe9,0x0d,0x00,0x00,0x00}},
                {0x7e77e0,{0x48,0x8b,0x15,0xa9,0xda,0x1b,0x03,0x48,0x8b,0x92,0x60,0x89,0x1e,0x00,0xe9,0x0d,0x00,0x00,0x00}},
                {0x3da910,{0x40,0x53,0x48,0x83,0xec,0x20,0x8b,0x01,0x83,0xf8,0xff,0x74,0x1e,0x48,0x8b,0x59}},
                {0x61af85,{0x8b,0x43,0x1c,0xc1,0xe8,0x1e,0xa8,0x01,0x75,0x1b,0x48,0x8d,0x4b,0x20,0xba,0x01,0x00,0x00,0x00,0xe8,0x73,0xf9,0xdb,0xff,0x48,0x85,0xc0,0x74,0x08,0x48,0x8b,0xc8,0xe8,0xf6,0xc9,0x1c,0x00}},
                {0x61b0c0,{0xe8,0x4b,0xf8,0xdb,0xff,0x48,0x85,0xc0,0x74,0x08,0x48,0x8b,0xc8,0xe8,0x0e,0xc7,0x1c,0x00}}};
            auto exe=[&](std::uintptr_t a,void* out,std::size_t n) {
                for(const auto& c:image) if(a>=base+c.at && a+n<=base+c.at+c.b.size()) {std::memcpy(out,c.b.data()+(a-base-c.at),n);return true;}
                return false;};
            assert(NWH::anim_pinned(base,exe) && NWH::anim_pin_.load()==1);
            NWH::anim_pin_=-1;image[4].b[14]^=1;   // the holster's Suspend call elsewhere: refused
            assert(!NWH::anim_pinned(base,exe) && NWH::anim_pin_.load()==0);
            NWH::anim_pin_=-1;
            assert(NWH::gun_status().find("\"anim\":[-1,-1,0,0,0,-1,-1]")!=std::string::npos);
        }
        {   // v1214 (headset v1209 log, 179922343-179924546): the left hand threw its pistol copy, the right caught it, threw it away. The drop hands
            // the held entity over to the lying gun (gun_drop reuse) without held_hide; the left's draw note named it still, and the draw-time placement
            // (one-view frames, v1198) kept drawing the lying pistol in the left hand, over every weapon the left drew next.
            const std::uintptr_t base=0x140000000ull,game=0x200000000ull,ent=0x300000000ull;const std::uint32_t id=0x00050007u;
            auto alive=[&](std::uintptr_t a,void* out,std::size_t n) {   // just enough engine for alive_entity: game, entity table slot, entity id
                std::uint64_t v{};
                if(a==base+0x39a5290 && n==8) v=game;else if(a==game+0x3130b0+(id>>16)*8ull && n==8) v=ent;else if(a==ent+0xa8 && n==4) v=id;else return false;
                std::memcpy(out,&v,n);return true;};
            const char* def=NWH::intern(NWH::mirror_def_names[3]);
            NWH::pool_[0]=PoolEnt{def,ent,id,true,true};
            const held_copy::Pose hand{{.3,-.6,.4},{Vec3{1,0,0},Vec3{0,1,0},Vec3{0,0,1}}};
            auto& h=NWH::held_[0];h.pe=0;h.shown=true;h.have_cmd=true;h.cmd=hand;NWH::held_bits|=1u;
            NWH::note_copy_draw(0,ent,id,hand,hand,3);   // service_held: the left hand draws its copy
            {std::lock_guard<std::mutex> l(NWH::feed_m_);NWH::held_pub_[0]=HeldPub{true,hand,NWH::steady_ms(),ent,id};}
            assert(NWH::copy_draw(0).valid && NWH::copy_draw(0).entity==ent);
            NWH::Request r{};r.op=NWH::Op::gun_drop;r.side=0;r.decl=def;r.vel={0,0,3};
            assert(NWH::gun_drop(base,alive,r));                                   // let go away from the hip: the held entity becomes the lying gun
            assert(NWH::lying_[0].present && NWH::lying_[0].pe==0 && NWH::held_[0].pe<0);
            assert(!NWH::copy_draw(0).valid);                                     // the fix: the left hand no longer draws it
            assert(!(NWH::held_bits.load()&1u) && !NWH::held_copy_pose(0));
            NWH::note_copy_draw(1,ent,id,hand,hand,3);                            // the right hand caught it (adopt -> its service_held note)
            assert(NWH::copy_draw(1).valid && NWH::copy_draw(1).entity==ent && !NWH::copy_draw(0).valid); // one hand draws it, the one holding it
            NWH::clear_copy_draw();NWH::lying_={};NWH::held_={};NWH::pool_={};NWH::held_bits=0;
            {std::lock_guard<std::mutex> l(NWH::feed_m_);NWH::held_pub_={};}
        }
        // flag off and nothing live: the service does nothing, even with no game at all
        NWH::dual_wield(false);
        auto read=[](std::uintptr_t,void*,std::size_t){return false;};
        NWH::service_guns(0x140000000ull,read);assert(!NWH::guns_live_);
        NWH::dual_wield(true);NWH::service_guns(0x140000000ull,read); // no game: forgets, calls nothing
        NWH::dual_wield(false);NWH::clear_copies();NWH::service_guns(0x140000000ull,read);
        assert(!NWH::clear_guns_req_.load());
    }
};
}
int main() {
    using namespace d2vr;
    // A floor at z=0 and a wall at x=3, as the native sphere sweep reports them.
    auto world=[](Vec3 a,Vec3 b)->std::optional<WorldTraceHit> {
        const double r=SwordFlight::radius;
        if(b.x>3-r && a.x<=3-r) {const double k=(3-r-a.x)/(b.x-a.x);WorldTraceHit h{};h.centre=a+(b-a)*k;h.normal={-1,0,0};h.fraction=k;return h;}
        if(b.z<r && a.z>=r) {const double k=(a.z-r)/(a.z-b.z);WorldTraceHit h{};h.centre=a+(b-a)*k;h.normal={0,0,1};h.fraction=k;return h;}
        return {};
    };
    {   // a pistol let go of at 1.1 m, barrel forward, lands on the floor within a second, upright (up axis = the floor normal), barrel in the floor plane
        SwordFlight f{};f.pos={0,0,1.1};f.axis={Vec3{1,0,0},Vec3{0,1,0},Vec3{0,0,1}};f.flying=true;
        double t=0;while(f.step(.011,world) && t<3) t+=.011;
        assert(!f.flying && t>.4 && t<.7 && std::abs(f.axis[0].z)<1e-9 && f.axis[2].z==1 && std::abs(f.pos.z-(SwordFlight::radius+.01))<1e-6);
    }
    {   // a throw at 6 m/s lands further than a drop, tumbling; it stays orthonormal all the way
        SwordFlight f{};f.pos={0,0,1.4};f.vel={6,0,0};f.axis={Vec3{1,0,0},Vec3{0,1,0},Vec3{0,0,1}};
        f.spin_axis={0,-1,0};f.spin=-9.6;f.flying=true;bool ok=true;double t=0;
        while(f.step(.011,world) && t<5) {t+=.011;for(unsigned i=0;i<3;++i) for(unsigned j=0;j<3;++j) ok=ok && std::abs(dot(f.axis[i],f.axis[j])-(i==j?1.:0.))<1e-6;}
        assert(ok && !f.flying && f.pos.x>2.5 && f.pos.x<3 && f.axis[2].z==1);
    }
    {   // the lying gun is within reach of a hand next to it, and picking the nearer of two chooses the one in the hand
        SwordFlight a{};a.pos={0,0,1.1};a.axis={Vec3{1,0,0},Vec3{0,1,0},Vec3{0,0,1}};a.flying=true;
        double t=0;while(a.step(.011,world) && t<3) t+=.011;
        const Vec3 pos[2]{a.pos,{2,0,0.05}};const bool present[2]{true,true};
        assert(held_copy::in_reach({.2,.1,.4},a.pos) && !held_copy::in_reach({1,0,1.3},a.pos));
        assert(held_copy::nearest(pos,present,2,{.1,0,.3})==0 && held_copy::nearest(pos,present,2,{1.9,0,.3})==1);
    }
    {   // v1593: a held copy bound to the player: the hand target in the player's frame composes back to the target by the engine's rule
        // (origin = master origin + offset x master axis rows, axis = ToMat3(quat x,y,z,w) x master axis rows)
        using NWH=NativeWeaponHands;
        const held_copy::Pose player=held_copy::carry({{10,-20,3},{Vec3{1,0,0},Vec3{0,1,0},Vec3{0,0,1}}},{10,-20,3},{},2.1);   // yawed, as the player entity's axis is
        const double c=std::cos(.7),s=std::sin(.7);
        const held_copy::Pose tilted{{10.3,-19.6,4.2},{Vec3{c,0,-s},Vec3{0,1,0},Vec3{s,0,c}}};
        const held_copy::Pose hand=held_copy::carry(tilted,tilted.position,{},-1.3);
        const auto b=NWH::bind_local(player,hand);
        assert(b.ok && held_copy::valid(hand));
        const float x=b.xyzw[0],y=b.xyzw[1],z=b.xyzw[2],w=b.xyzw[3];
        const float r[9]{1-2*(y*y+z*z),2*(x*y-z*w),2*(x*z+y*w),2*(x*y+z*w),1-2*(x*x+z*z),2*(y*z-x*w),2*(x*z-y*w),2*(y*z+x*w),1-2*(x*x+y*y)};
        for(unsigned i=0;i<9;++i) assert(std::abs(r[i]-b.rows[i])<1e-5f);   // the quat is the rows' rotation
        Vec3 at=player.position;for(unsigned j=0;j<3;++j) at=at+player.basis[j]*static_cast<double>(b.off[j]);
        assert(length(at-hand.position)<1e-5);
        for(unsigned i=0;i<3;++i) {Vec3 row{};for(unsigned j=0;j<3;++j) row=row+player.basis[j]*static_cast<double>(b.rows[i*3+j]);assert(length(row-hand.basis[i])<1e-5);}
        // the player moved and turned by the engine (a slide): the same local frame lands where the hand went with him
        const held_copy::Pose after=held_copy::carry(player,player.position,{6,1,0},.4),hand_after=held_copy::carry(hand,player.position,{6,1,0},.4);
        Vec3 slid=after.position;for(unsigned j=0;j<3;++j) slid=slid+after.basis[j]*static_cast<double>(b.off[j]);
        assert(length(slid-hand_after.position)<1e-5);
        held_copy::Pose distant=hand;distant.position.x+=5;assert(!NWH::bind_local(player,distant).ok);   // never a bind 4 m from the player
        held_copy::Pose bad=hand;bad.basis[0]=bad.basis[0]*2;assert(!NWH::bind_local(player,bad).ok && !NWH::bind_local(bad,hand).ok);
        assert(NWH::player_bind_status().find("\"on\":1,\"counts\":[0,0,0,0]")!=std::string::npos);   // on by default, nothing bound in a lab
        NWH::player_bind(false);assert(NWH::player_bind_status().find("\"on\":0")!=std::string::npos);NWH::player_bind(true);
        // v1594: which held copies get an anchor of their own (held, real copy, forearm copy, knob)
        static_assert(NWH::held_anchor_wanted(true,false,false,true,true));     // a model-only *_midnight copy: anchored, so the bind covers it
        static_assert(!NWH::held_anchor_wanted(true,false,false,true,false));   // a guard's weapon (a full entity): no anchor, the direct teleport as before
        static_assert(!NWH::held_anchor_wanted(true,false,false,false,true));   // knob off: no new anchor, the direct teleport as before
        static_assert(!NWH::held_anchor_wanted(true,true,false,true,true) && !NWH::held_anchor_wanted(true,false,true,true,true));   // service_anchors / service_forearm_anchors own those
        static_assert(!NWH::held_anchor_wanted(false,false,false,true,true));   // a lying, parked or pooled copy gets none
        // v1595: mirror copies (shown, mirror_hands on, real copy, knob, model-only)
        static_assert(NWH::mirror_anchor_wanted(true,true,false,true,true));      // the mirrored blade / a model-only gun: anchored
        static_assert(!NWH::mirror_anchor_wanted(true,false,false,true,true));    // mirror_hands off: as before
        static_assert(!NWH::mirror_anchor_wanted(true,true,false,false,true));    // knob off: as before
        static_assert(!NWH::mirror_anchor_wanted(false,true,false,true,true));    // hidden: none
        static_assert(!NWH::mirror_anchor_wanted(true,true,true,true,true) && !NWH::mirror_anchor_wanted(true,true,false,true,false));   // a real copy has service_anchors'; never a full entity
        assert(NWH::player_bind_status().find("\"held_anchors\":[0,0,0,0]")!=std::string::npos);
    }
    GunCopiesFixture::run();
    std::cout<<"gun_flight_check ok\n";
}
