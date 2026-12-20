#pragma once
// Live grab of a living guard (design: physical-play-notes/live-grab-design.md). A detour on the anim component's apply 0x53bcd0(comp, askerMask): for
// the held guard's component, after the engine's own AIM_AT pass (mask 0x10) the hook solves his held limb toward the hand (live_npc_pose.hpp), adds
// MODEL-space joint records through AddJointMod_Full 0x53fbe0 with a private asker bit (default 0x80) and applies them with a second call. The records
// are per frame (the engine clears the list in stage 3), so releasing = adding nothing. Worker thread; every native read is SEH-guarded; any fault latches
// the feature off for the session (the hold is then today's read-only one).
// Milestone 1 dev knob (build/live-pose-head-test): joint 12 of the nearest living guard tilts toward the hand (<= 0.5 rad), and the engine's own records
// on that component are logged, which proves the adder / mask 0x80 / second apply on a live guard before any hold code runs.
#ifndef D2VR_TESTING
#include <windows.h>
#include <MinHook.h>
#endif
#include "arm_tracking.hpp"
#include "game_profile.hpp"
#include "game_rig.hpp"
#include "live_npc_pose.hpp"
#include "seh_copy.hpp"
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <string>

namespace d2vr {
class NativeLivePose {
public:
    inline static std::atomic<bool> enabled{true};      // build/no-live-pose: the hook is not installed
    inline static std::atomic<bool> head_test{false};   // build/live-pose-head-test (dev, M1)
    // G5 legs (default OFF): thigh/shin holds need model joints 19-25 at comp+0x198 to be evaluated at the 0x10 pass and unmasked (his FootIK may own them). No live read
    // proves either yet; with it on, resolve_comp checks the leg joint names and every frame refuses (counted) a leg row that is not a finite rigid frame.
    inline static std::atomic<bool> legs{false};
    inline static std::atomic<unsigned> asker{0x80};    // build/live-pose-asker-10: the fallback mask (design section 2)
    inline static std::filesystem::path records_path;   // artifacts/live-pose-records.csv (head test only)
    enum Refusal : unsigned {dead,gate,unread,invalid,masked,far_grip,rejected,unresolved,no_hook,latched_off,bad_part,refusals};   // v1655: no_hook/latched_off/bad_part = a hold start that got no live pose
    static bool installed() noexcept {return target_!=nullptr;}
    static const char* last_refusal() noexcept {static constexpr const char* n[]{"dead","gate","unread","invalid","masked","far","rejected","unresolved","no_hook","latched","bad_part","none"};const auto r=last_start_refusal_.load();return n[r<refusals?r:refusals];}
    static std::uint64_t applies() noexcept {return applies_.load(std::memory_order_relaxed);}   // v1655: limb_follow_frames
    // ---- dispatcher side (NativeGrab::living_tick, its mutex held; takes only mutex_) --------------------------------------------------------------
    // Hold start: resolve the component, validate the skeleton by joint NAMES, remember the anchor. false = no live pose, today's hold.
    template<class Read> static bool begin(Read& read,std::uintptr_t base,unsigned side,std::uintptr_t entity,std::uint32_t id,int bone,Vec3 anchor_world,Vec3 controller_world) {
        live::LivePart part{};bool right=false;
        if(side>=2) return false;
        if(!target_) {start_refused(no_hook);return false;}
        if(latched_.load()) {start_refused(latched_off);return false;}
        if(!part_of(bone,part,right)) {start_refused(bad_part);return false;}
        const auto comp=resolve_comp(read,base,entity,part==live::LivePart::thigh || part==live::LivePart::shin);
        if(!comp) {start_refused(unresolved);return false;}
        std::lock_guard<std::mutex> lock(m_);
        Slot s;s.active=true;s.comp=*comp;s.entity=entity;s.entity_id=id;s.part=part;s.right=right;s.anchor_world=anchor_world;s.controller_world=controller_world;
        s.published_at=std::chrono::steady_clock::now();slots_[side]=s;comp_[side].store(*comp,std::memory_order_release);holds_.fetch_add(1,std::memory_order_relaxed);return true;
    }
    static void publish(unsigned side,Vec3 controller_world) {
        if(side>=2 || !comp_[side].load(std::memory_order_acquire)) return;
        std::lock_guard<std::mutex> lock(m_);
        if(!slots_[side].comp) return;
        slots_[side].controller_world=controller_world;slots_[side].published_at=std::chrono::steady_clock::now();slots_[side].active=true;
    }
    // The hold ended. stop_now (hard pull, death, ragdoll): records stop this frame; otherwise the hook blends out over 150 ms.
    static void release(unsigned side,bool stop_now) {
        if(side>=2) return;
        std::lock_guard<std::mutex> lock(m_);
        slots_[side].active=false;
        if(stop_now) {comp_[side].store(0,std::memory_order_release);slots_[side]=Slot{};}
    }
    // Where the hook left the held point (world) while its answer is fresh (< 100 ms): the hold's anchor and tether use it instead of the body read.
    static std::optional<Vec3> grip(unsigned side) {
        if(side>=2 || !comp_[side].load(std::memory_order_acquire)) return {};
        std::lock_guard<std::mutex> lock(m_);
        const auto& s=slots_[side];
        if(!s.solved || std::chrono::steady_clock::now()-s.solved_at>std::chrono::milliseconds(100)) return {};
        return s.grip_world;
    }
    // Dev knob: a guard within reach of the hand; the nearest wins, an answer older than 500 ms is replaced by any.
    template<class Read> static void offer_head_test(Read& read,std::uintptr_t base,std::uintptr_t entity,double distance,Vec3 hand_world) {
        if(!head_test.load(std::memory_order_relaxed) || !target_) return;
        const auto now=std::chrono::steady_clock::now();
        {
            std::lock_guard<std::mutex> lock(m_);
            const bool stale=now-head_.at>std::chrono::milliseconds(500);
            if(!stale && head_.entity!=entity && distance>=head_.distance) return;
            if(head_.entity==entity && head_.comp) {head_.distance=distance;head_.hand=hand_world;head_.at=now;return;}
        }
        const auto comp=resolve_comp(read,base,entity);
        if(!comp) return;
        std::lock_guard<std::mutex> lock(m_);
        head_={entity,*comp,distance,hand_world,now};head_comp_.store(*comp,std::memory_order_release);
    }
    static std::string json() {
        auto n=[](const std::atomic<std::uint64_t>& a) {return std::to_string(a.load());};
        std::string r="{\"installed\":"+std::string(installed()?"true":"false")+",\"latched\":"+(latched_.load()?"true":"false")+",\"holds\":"+n(holds_)+",\"applies\":"+n(applies_)+
            ",\"records_added\":"+n(records_)+",\"refusals\":{\"dead\":"+n(refused_[dead])+",\"gate\":"+n(refused_[gate])+",\"unread\":"+n(refused_[unread])+",\"invalid\":"+n(refused_[invalid])+
            ",\"masked\":"+n(refused_[masked])+",\"far\":"+n(refused_[far_grip])+",\"rejected\":"+n(refused_[rejected])+",\"unresolved\":"+n(refused_[unresolved])+",\"no_hook\":"+n(refused_[no_hook])+",\"latched\":"+n(refused_[latched_off])+",\"bad_part\":"+n(refused_[bad_part])+",\"last_start\":\""+last_refusal()+"\""+
            "},\"faults\":"+n(faults_)+",\"miss_mm\":"+std::to_string(miss_mm_.load())+",\"head_test\":{\"on\":"+(head_test.load()?"true":"false")+",\"applies\":"+n(head_applies_)+
            ",\"rejected\":"+n(head_rejected_)+",\"engine_records_seen\":"+n(engine_seen_)+"}}";
        return r;
    }
#ifndef D2VR_TESTING
    // Pins the prologue of the apply and of the adder: a wrong map or a patched build refuses (the hold stays today's).
    static bool install(std::uintptr_t base) noexcept {
        namespace gt=game_traits;
        if(!base || target_) return target_!=nullptr;
        if(!gt::live_pose_apply_rva || !gt::live_pose_adder_rva || !same(base+gt::live_pose_apply_rva,apply_code.data(),apply_code.size()) ||
           !(same(base+gt::live_pose_adder_rva,adder_code.data(),adder_code.size()) ||   // the adder may already carry this mod's own MinHook jump
             (*reinterpret_cast<const unsigned char*>(base+gt::live_pose_adder_rva)==0xe9 && same(base+gt::live_pose_adder_rva+5,adder_code.data()+5,adder_code.size()-5)))) return false;   // (held_render_pose.hpp hooks 0x53fbe0): pin the bytes after it
        void* t=reinterpret_cast<void*>(base+gt::live_pose_apply_rva);
        if(MH_CreateHook(t,reinterpret_cast<void*>(&detour),reinterpret_cast<void**>(&original_))!=MH_OK) return false;
        adder_=reinterpret_cast<Adder>(base+gt::live_pose_adder_rva);
        const auto s=MH_EnableHook(t);
        if(s!=MH_OK && s!=MH_ERROR_ENABLED) return false;
        target_=t;return true;
    }
#endif
private:
    static constexpr std::uintptr_t k_owner=0x10,k_flags=0x1c,k_list_count=0x30,k_model=0x198,k_skip=0x1b8,k_special=0x1e0,k_skeleton_model=0x38;   // arkCpntAnimEvolved (D2)
    static constexpr double stale_s=.1;
    inline static constexpr std::array<unsigned char,16> apply_code{0x89,0x54,0x24,0x10,0x55,0x53,0x56,0x57,0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57},
        adder_code{0x48,0x89,0x5c,0x24,0x10,0x48,0x89,0x74,0x24,0x20,0x66,0x44,0x89,0x44,0x24,0x18};
    struct Slot {
        bool active{},captured{},refused{},solved{};std::uintptr_t comp{},entity{};std::uint32_t entity_id{};live::LivePart part{};bool right{};
        Vec3 anchor_world{},controller_world{},grip_local{},grip_world{};live::LiveBlend blend{};
        std::chrono::steady_clock::time_point published_at{},solved_at{};
    };
    struct Head {std::uintptr_t entity{},comp{};double distance{};Vec3 hand{};std::chrono::steady_clock::time_point at{};};
    struct Rec {short joint;float pos[3];float rot[9];};
    using Apply=std::uintptr_t(__fastcall*)(void*,unsigned);
    using Adder=void(__fastcall*)(void*,unsigned,short,unsigned,char,const float*,const float*);
    inline static void* target_{};inline static Apply original_{};inline static Adder adder_{};
    inline static std::mutex m_;static std::array<Slot,2> slots_;static Head head_;
    inline static std::array<std::atomic<std::uintptr_t>,2> comp_{};inline static std::atomic<std::uintptr_t> head_comp_{};
    inline static std::atomic<bool> latched_{};inline static std::atomic<unsigned> last_start_refusal_{refusals};
    static void start_refused(Refusal r) {refused_[r].fetch_add(1,std::memory_order_relaxed);last_start_refusal_.store(r,std::memory_order_relaxed);}
    inline static std::atomic<std::uint64_t> holds_{},applies_{},records_{},faults_{},head_applies_{},head_rejected_{},engine_seen_{};
    inline static std::array<std::atomic<std::uint64_t>,refusals> refused_{};inline static std::atomic<long> miss_mm_{};
    inline static std::mutex log_m_;inline static unsigned log_rows_{};
    inline static thread_local bool busy_{},fault_{};

    static bool part_of(int bone,live::LivePart& part,bool& right) {
        switch(bone) {
            case 5: part=live::LivePart::upper_arm;right=false;return true;
            case 6: case 7: part=live::LivePart::forearm;right=false;return true;   // 7/10: his hand moves his forearm chain (headset v1639)
            case 8: part=live::LivePart::upper_arm;right=true;return true;
            case 9: case 10: part=live::LivePart::forearm;right=true;return true;
            // ragdoll bones 11-16 = thigh, calf, foot per side (native_rigid_body order; ASSUMED for the sides, verify with a live read before turning `legs` on)
            case 11: case 12: case 13: case 14: case 15: case 16:
                if(!legs.load(std::memory_order_relaxed)) return false;
                part=(bone==11||bone==14)?live::LivePart::thigh:live::LivePart::shin;right=bone>=14;return true;
            case 4: part=live::LivePart::head;right=false;return true;
            case 2: case 3: part=live::LivePart::chest;right=false;return true;
        }
        return false;
    }
    // entity -> its arkCpntAnimEvolved, validated: owner, skeleton joint count and the NAMES of joints 3-16 and 18 (hounds, clockworks, bloodflies fail them).
    template<class Read> static std::optional<std::uintptr_t> resolve_comp(Read& read,std::uintptr_t base,std::uintptr_t entity,bool leg_names=false) {
        namespace gt=game_traits;
        if(!gt::live_pose_comp_vtable) return {};
        const auto entries=rig::list(read,entity+0x268,256);
        if(!entries) return {};
        std::uintptr_t comp{};
        for(unsigned i=0;i<entries->packed_count && !comp;++i) {
            const auto at=rig::value<std::uintptr_t>(read,entries->data+i*8);
            if(at && rig::typed(read,base,*at,gt::live_pose_comp_vtable)) comp=*at;
        }
        if(!comp || rig::value<std::uintptr_t>(read,comp+k_owner)!=entity) return {};
        const auto model=rig::value<std::uintptr_t>(read,comp+k_skeleton_model);
        const auto descriptor=model && rig::pointer(*model)?rig::value<std::uintptr_t>(read,*model+0x1fe8):std::nullopt;
        const auto skeleton=descriptor && rig::pointer(*descriptor)?rig::value<std::uintptr_t>(read,*descriptor+0x50):std::nullopt;
        if(!skeleton || !rig::typed(read,base,*skeleton,0x1b0bd08)) return {};
        const auto count=rig::value<std::uint16_t>(read,*skeleton+0x78);
        const auto names=rig::value<std::uintptr_t>(read,*skeleton+0x70);
        if(!count || *count<19 || !names || !rig::pointer(*names)) return {};
        static constexpr const char* expect[]={"center_spine01_jnt","center_spine02_jnt","center_spine03_jnt","left_shoulder_jnt","left_arm_jnt","left_elbow_jnt","left_wrist_jnt",
            "left_hand_attachment_jnt","center_neck_jnt","center_head_jnt","right_shoulder_jnt","right_arm_jnt","right_elbow_jnt","right_wrist_jnt"};
        for(unsigned j=3;j<=18;++j) {
            if(j==17) continue;
            const char* want=j==18?"center_pelvis_jnt":expect[j-3];
            const auto id=rig::value<std::uint16_t>(read,*names+j*2);
            if(!id || rig::joint_name(read,base,*id)!=std::string(want)) return {};
        }
        if(leg_names) {
            static constexpr const char* legs_expect[]={"left_femur_jnt","left_tibia_jnt","left_ankle_jnt","left_toes_jnt","right_femur_jnt","right_tibia_jnt","right_ankle_jnt"};
            if(*count<27) return {};
            for(unsigned j=19;j<=25;++j) {
                const auto id=rig::value<std::uint16_t>(read,*names+j*2);
                if(!id || rig::joint_name(read,base,*id)!=std::string(legs_expect[j-19])) return {};
            }
        }
        return comp;
    }
    template<class T> static bool rd(std::uintptr_t at,T& v) noexcept {return seh_copy(&v,reinterpret_cast<const void*>(at),sizeof(T));}
    static long long tick_ms() {return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();}
    static double now_s() {return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();}
    static bool same(std::uintptr_t at,const unsigned char* bytes,std::size_t n) noexcept {
#ifndef D2VR_TESTING
        __try {return d2vr::seh_memcmp(reinterpret_cast<const void*>(at),bytes,n)==0;} __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
#else
        (void)at;(void)bytes;(void)n;return false;
#endif
    }
    static std::uintptr_t detour(void* comp,unsigned mask) noexcept {
        const auto result=original_?original_(comp,mask):std::uintptr_t{};
        if(mask!=0x10 || busy_ || !enabled.load(std::memory_order_relaxed) || latched_.load(std::memory_order_relaxed)) return result;
        const auto c=reinterpret_cast<std::uintptr_t>(comp);
        if(c!=comp_[0].load(std::memory_order_acquire) && c!=comp_[1].load(std::memory_order_acquire) && c!=head_comp_.load(std::memory_order_acquire)) return result;
        busy_=true;
        if(!guarded(c)) {faults_.fetch_add(1,std::memory_order_relaxed);latched_.store(true);}
        busy_=false;
        return result;
    }
    static bool guarded(std::uintptr_t comp) noexcept {
#ifndef D2VR_TESTING
        fault_=false;__try {slow(comp);return !fault_;} __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
#else
        fault_=false;slow(comp);return !fault_;
#endif
    }
    // Adds the records and applies them. false = a fault; `rejected` = the list did not grow by exactly n (gate / full / refused): nothing is applied.
    static bool emit(std::uintptr_t comp,const Rec* r,int n,bool& bounced) noexcept {
#ifndef D2VR_TESTING
        __try {
            unsigned before=0,after=0;
            std::memcpy(&before,reinterpret_cast<const void*>(comp+k_list_count),4);
            const unsigned mask=asker.load(std::memory_order_relaxed);
            for(int i=0;i<n;++i) adder_(reinterpret_cast<void*>(comp),mask,r[i].joint,1,0,r[i].pos,r[i].rot);
            std::memcpy(&after,reinterpret_cast<const void*>(comp+k_list_count),4);
            bounced=((after&0xffffff)!=(before&0xffffff)+static_cast<unsigned>(n));
            if(!bounced) original_(reinterpret_cast<void*>(comp),mask);
            return true;
        } __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
#else
        (void)comp;(void)r;(void)n;bounced=true;return true;
#endif
    }
    // The guard's model-space joints 0..18 from comp+0x198 and his entity frame; false = unreadable / invalid (counted by the caller).
    struct Frame {live::LiveChain chain;Vec3 origin;std::array<Vec3,3> axes;std::uintptr_t entity{};};
    static Refusal read_frame(std::uintptr_t comp,Frame& f,live::LivePart part=live::LivePart::forearm,bool right=false) noexcept {
        namespace gt=game_traits;
        unsigned flags=0;std::uintptr_t entity=0,mats=0;
        if(!rd(comp+k_flags,flags) || !rd(comp+k_owner,entity) || !rd(comp+k_model,mats) || !mats) return unread;
        if((flags&0xc)<8 || (flags&0x30)>=0x20) return gate;
        alignas(16) float m[live::chain_joints*16];float o[3]{},a[9]{};
        if(!seh_copy(m,reinterpret_cast<const void*>(mats),sizeof m) || !rd(entity+gt::entity_hub_offset,o) || !rd(entity+gt::entity_axis_offset,a)) return unread;
        const bool leg=part==live::LivePart::thigh || part==live::LivePart::shin;const int lo=right?23:19;
        for(int j=0;j<live::chain_joints;++j) {
            auto& out=f.chain.j[static_cast<std::size_t>(j)];const float* mj=m+j*16;out.p={mj[12],mj[13],mj[14]};
            for(int r=0;r<3;++r) out.rows[static_cast<std::size_t>(r)]={mj[r*4],mj[r*4+1],mj[r*4+2]};
            if(leg?!(j==18 || (j>=lo && j<=lo+2)):(j<3 || j>16 || j==10)) continue;   // the joints the solver reads (the hand attachments are not)
            if(!finite(out.p)) return invalid;
            for(int r=0;r<3;++r) {
                const double l=length(out.rows[static_cast<std::size_t>(r)]);
                if(!(std::abs(l-1)<=.02)) return invalid;   // also refuses a zero / identity-less lazily unevaluated joint
            }
        }
        f.origin={o[0],o[1],o[2]};f.axes={Vec3{a[0],a[1],a[2]},Vec3{a[3],a[4],a[5]},Vec3{a[6],a[7],a[8]}};f.entity=entity;
        for(const auto& r:f.axes) if(!finite(r) || std::abs(length(r)-1)>.02) return invalid;
        if(!finite(f.origin)) return invalid;
        return refusals;   // ok
    }
    // Joints this part will write must not be masked in comp+0x1b8 (bit j of 10 words) nor be the special joint comp+0x1e0.
    static bool masked_joints(std::uintptr_t comp,const std::array<int,8>& set,int n) noexcept {
        unsigned char bits[40]{};unsigned special=0;
        if(!seh_copy(bits,reinterpret_cast<const void*>(comp+k_skip),sizeof bits) || !rd(comp+k_special,special)) return true;
        for(int i=0;i<n;++i) {
            const int j=set[static_cast<std::size_t>(i)];
            if(bits[j>>3]&(1u<<(j&7)) || (special&0xffff)==static_cast<unsigned>(j)) return true;
        }
        return false;
    }
    static void fill(Rec& r,int joint,const live::LiveJoint& j) {
        r.joint=static_cast<short>(joint);r.pos[0]=static_cast<float>(j.p.x);r.pos[1]=static_cast<float>(j.p.y);r.pos[2]=static_cast<float>(j.p.z);
        for(int k=0;k<3;++k) {r.rot[k*3]=static_cast<float>(j.rows[static_cast<std::size_t>(k)].x);r.rot[k*3+1]=static_cast<float>(j.rows[static_cast<std::size_t>(k)].y);r.rot[k*3+2]=static_cast<float>(j.rows[static_cast<std::size_t>(k)].z);}
    }
    static void slow(std::uintptr_t comp) {
        namespace gt=game_traits;
        Slot s;int side=-1;
        {
            std::lock_guard<std::mutex> lock(m_);
            for(int i=0;i<2;++i) if(slots_[i].comp==comp && comp_[i].load()==comp) {s=slots_[i];side=i;}
        }
        if(side<0) {if(comp==head_comp_.load()) head_test_frame(comp);return;}
        const auto stop=[&]{std::lock_guard<std::mutex> lock(m_);if(slots_[side].comp==comp) {slots_[side]=Slot{};comp_[side].store(0,std::memory_order_release);}};
        const auto refuse=[&](Refusal why,bool end) {refused_[why].fetch_add(1,std::memory_order_relaxed);if(end) stop();};
        if(s.refused) return;
        Frame f;
        if(const auto why=read_frame(comp,f,s.part,s.right);why!=refusals) {refuse(why,false);return;}
        std::uint32_t id=0;unsigned char state=0;
        if(f.entity!=s.entity || !rd(f.entity+gt::entity_id_offset,id) || id!=s.entity_id || !rd(f.entity+gt::entity_flags_offset+1,state) || (state&0x28)) {refuse(dead,true);return;}
        std::array<int,8> set{};const int n=live::record_joints(s.part,s.right,set);
        if(masked_joints(comp,set,n)) {refuse(masked,false);return;}
        const auto tm=[&](Vec3 w) {return live::to_model(w,f.origin,f.axes);};
        const auto joints=live::joints_of(s.part,s.right);
        if(s.part==live::LivePart::forearm || s.part==live::LivePart::upper_arm || s.part==live::LivePart::shin || s.part==live::LivePart::thigh) {
            const double a=length(f.chain.j[static_cast<std::size_t>(joints.elbow)].p-f.chain.j[static_cast<std::size_t>(joints.arm)].p),
                b=length(f.chain.j[static_cast<std::size_t>(joints.wrist)].p-f.chain.j[static_cast<std::size_t>(joints.elbow)].p);
            if(a<.1 || a>.6 || b<.1 || b>.6) {refuse(invalid,false);return;}
        } else if(length(f.chain.j[12].p-f.chain.j[11].p)<.03 || length(f.chain.j[5].p-f.chain.j[4].p)<.03) {refuse(invalid,false);return;}
        if(!s.captured) {
            const auto local=live::capture_grip(f.chain,s.part,s.right,tm(s.anchor_world));
            if(!local) {refuse(far_grip,true);return;}
            s.grip_local=*local;s.captured=true;
        }
        const double now=now_s();
        const bool fresh=s.active && std::chrono::steady_clock::now()-s.published_at<=std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(stale_s));
        const Vec3 g_anim=live::grip_of(f.chain,joints.held,s.grip_local);
        bool done=false;
        const Vec3 off=s.blend.step(now,fresh,g_anim,tm(s.controller_world),done);
        if(done) {stop();return;}
        const auto out=live::solve_live(f.chain,s.part,s.right,s.grip_local,g_anim+off);
        if(!out.valid) {refuse(invalid,false);return;}
        bool bounced=false;
        if(out.count>0) {
            Rec recs[8];for(int i=0;i<out.count;++i) fill(recs[i],out.rec[static_cast<std::size_t>(i)].joint,live::LiveJoint{out.rec[static_cast<std::size_t>(i)].p,out.rec[static_cast<std::size_t>(i)].rows});
            if(!emit(comp,recs,out.count,bounced)) {fault_=true;return;}   // SEH fault inside the adder / apply: guarded() latches
            if(bounced) {refused_[rejected].fetch_add(1,std::memory_order_relaxed);s.refused=true;}
            else records_.fetch_add(static_cast<std::uint64_t>(out.count),std::memory_order_relaxed);
        }
        applies_.fetch_add(1,std::memory_order_relaxed);miss_mm_.store(static_cast<long>(out.miss*1000));
        std::lock_guard<std::mutex> lock(m_);
        auto& d=slots_[side];
        if(d.comp!=comp) return;
        d.captured=s.captured;d.grip_local=s.grip_local;d.blend=s.blend;d.refused=s.refused;
        d.grip_world=live::to_world(out.grip,f.origin,f.axes);d.solved=!bounced;d.solved_at=std::chrono::steady_clock::now();
    }
    // M1: rotate joint 12 toward the hand by at most 0.5 rad (one record), and log the engine's own records on this component.
    static void head_test_frame(std::uintptr_t comp) {
        if(!head_test.load()) return;
        Vec3 hand{};
        {std::lock_guard<std::mutex> lock(m_);if(head_.comp!=comp) return;hand=head_.hand;}
        log_engine_records(comp);
        Frame f;if(read_frame(comp,f)!=refusals) return;
        float end[16]{},row[3]{};std::uintptr_t mats=0;
        if(!rd(comp+k_model,mats) || !mats || !seh_copy(end,reinterpret_cast<const void*>(mats+59*64),sizeof end)) return;
        (void)row;
        const auto& h=f.chain.j[12];const Vec3 up=Vec3{end[12],end[13],end[14]}-h.p;
        if(length(up)<1e-4) return;
        const auto q=live::head_test_rotation(h.p,up,live::to_model(hand,f.origin,f.axes));
        live::LiveJoint j=h;for(auto& r:j.rows) r=rotated(q,r);
        Rec rec;fill(rec,12,j);bool bounced=false;
        if(!emit(comp,&rec,1,bounced)) {fault_=true;return;}
        head_applies_.fetch_add(1,std::memory_order_relaxed);if(bounced) head_rejected_.fetch_add(1,std::memory_order_relaxed);
    }
    static void log_engine_records(std::uintptr_t comp) {
        unsigned count=0;std::uintptr_t data=0;
        if(!rd(comp+k_list_count,count) || !rd(comp+0x28,data) || !data) return;
        count&=0xffffff;if(count>32) count=32;
        std::lock_guard<std::mutex> lock(log_m_);
        if(records_path.empty() || log_rows_>4000) return;
        const bool fresh=log_rows_==0;
        std::ofstream out(records_path,std::ios::app);if(!out) return;
        if(fresh) out<<"tick_ms,comp,index,count,joint,mask,space,flags\n";
        static unsigned frame=0;++frame;
        if(count==0 && frame%120) return;   // a quiet component: one row a second or so
        if(count==0) {out<<tick_ms()<<",0x"<<std::hex<<comp<<std::dec<<",-1,0,,,,\n";++log_rows_;return;}
        for(unsigned i=0;i<count;++i) {
            short joint=0;unsigned mask=0,space=0;unsigned char fl=0;const std::uintptr_t rec=data+i*0x50;
            if(!rd(rec+0x40,joint) || !rd(rec+0x44,mask) || !rd(rec+0x48,space) || !rd(rec+0x4c,fl)) break;
            out<<tick_ms()<<",0x"<<std::hex<<comp<<std::dec<<','<<i<<','<<count<<','<<joint<<",0x"<<std::hex<<mask<<std::dec<<','<<space<<','<<static_cast<unsigned>(fl)<<'\n';
            ++log_rows_;engine_seen_.fetch_add(1,std::memory_order_relaxed);
        }
    }
};
inline std::array<NativeLivePose::Slot,2> NativeLivePose::slots_{};
inline NativeLivePose::Head NativeLivePose::head_{};
}
