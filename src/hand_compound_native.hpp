#pragma once
// Compound hand body, phase 1: the engine calls (knob build/hand-body-compound; off: nothing here is ever called). One hknp dynamic body
// per hand whose shape is an hknpCompoundShape built in mod memory: capsules (0xcb4830, in place) and boxes (factory 0xca15b0, Havok heap,
// kept forever), instances written by hand_compound::write_instance, the compound by its own ctor 0xc985b0. docs/native-hand-body-re.md
// "Compound hand body" is the authority for every RVA, layout and calling convention used here.
// Same rules as hand_body_native.hpp: the 0x89fb0 G1 point only, 0x8a7820 re-read false right before every call that touches the world,
// every call through guarded_call, every RVA byte-pinned (verify()), mod shapes with memSize 0 (refcount ops are no-ops, never freed).
#include <algorithm>
#include "hand_body_native.hpp"
#include "hand_compound.hpp"

namespace d2vr {

// Mod memory for one compound body (in HandBodySlot next to its R1BodyStorage, which keeps the userdata and the body cinfo). It must outlive
// the body exactly as R1BodyStorage does. Compounds rotate through a ring so a shape swapped out by setBodyShape is never rebuilt while the
// engine may still hold it (setBodyShape runs synchronously at the G1 point; the ring is a margin, not a proof).
struct CompoundBodyStorage {
    static constexpr unsigned capsules=8,ring=4;
    alignas(16) std::array<std::array<std::byte,0x1c0>,capsules> capsule{};   // 0x1b0 each (0xcb16a0), padded
    alignas(16) std::array<std::array<std::byte,hand_compound::compound_size>,ring> compound{};
    alignas(16) std::array<std::byte,hand_compound::instance_size*hand_compound::max_children> instances{};
    alignas(16) std::array<std::byte,0x10> mass_config{};
    alignas(16) std::array<std::byte,0x30> cinfo{};
    unsigned capsule_count{},next{};std::uintptr_t current{};   // current: the compound the body was created with / last set
    std::array<std::uintptr_t,hand_compound::max_children> hand_shapes{};unsigned hand_count{};   // the hand's own children (built once per body)
};

class HandCompoundNative {
public:
    using Pin=HandBodyNative::Pin;
    static constexpr std::array<Pin,9> pins{{
        {0xcb4830,{0x48,0x8b,0xc4,0x48,0x89,0x58,0x08,0x48,0x89,0x68,0x10,0xf3,0x0f,0x11,0x58,0x20}},   // hknpCapsuleShape ctor (in place)
        {0xca15b0,{0x48,0x8b,0xc4,0x55,0x53,0x48,0x8d,0x68,0x88,0x48,0x81,0xec,0x68,0x01,0x00,0x00}},   // convex box factory
        {0xca0d50,{0xc7,0x41,0x1c,0x00,0x00,0x7a,0xc4,0xc7,0x41,0x18,0x00,0x00,0xc0,0x3f,0xc7,0x41}},   // its BuildConfig ctor
        {0xc985b0,{0x48,0x89,0x5c,0x24,0x08,0x57,0x48,0x83,0xec,0x20,0x48,0x8b,0xfa,0x4c,0x8b,0xc2}},   // hknpCompoundShape ctor
        {0xc874e0,{0x48,0x89,0x5c,0x24,0x18,0x48,0x89,0x74,0x24,0x20,0x89,0x54,0x24,0x10,0x57,0x48}},   // setBodyShape
        {0xc90a90,{0x4c,0x8b,0xdc,0x55,0x57,0x41,0x56,0x41,0x57,0x49,0x8d,0xab,0x78,0xfd,0xff,0xff}},   // rebuildMotionMassProperties
        {0xc96b60,{0x48,0x89,0x5c,0x24,0x10,0x48,0x89,0x74,0x24,0x18,0x57,0x48,0x83,0xec,0x20,0x0f}},   // instance setTransform (layout pin only: not called)
        {0x806f70,{0x48,0x89,0x4c,0x24,0x08,0x53,0x48,0x83,0xec,0x30,0x48,0xc7,0x44,0x24,0x20,0xfe}},   // instance ctor (layout pin only: not called)
        {0xca6810,{0x48,0x89,0x5c,0x24,0x08,0x57,0x48,0x83,0xec,0x60,0x48,0xc7,0x41,0x58,0x00,0x00}},   // body init from cinfo (+0x16 quality, +0x40 quat)
    }};
    static constexpr std::uintptr_t capsule_rva=0xcb4830,box_rva=0xca15b0,box_config_rva=0xca0d50,compound_rva=0xc985b0,set_shape_rva=0xc874e0,
        rebuild_mass_rva=0xc90a90,capsule_vtable_rva=0x1ec1c98,box_vtable_rva=0x1ec1ba8,compound_vtable_rva=0x1ec1328;
    struct Counters {std::atomic<std::uint64_t> shape_builds{},capsules{},boxes{},box_reuses{},children{},compound_builds{},set_shapes{},set_shape_refused{},
                                              creates{},held_sets{},held_refused{},build_failures{},mass_rebuild_skipped{},box_cache_full{};std::atomic<unsigned> last_children{};};
    static Counters counters;

    static bool verify(std::uintptr_t base,HandBodyNative::Read read,std::string& why) {
        for(const auto& pin:pins) {
            std::array<unsigned char,16> got{};
            if(!read(base+pin.rva,got.data(),got.size())) {std::ostringstream o;o<<"cannot read 0x"<<std::hex<<pin.rva;why=o.str();return false;}
            // v1645: bodyless_motion_guard.hpp MinHooks 0xc90a90 first (v1644 refused every compound: "pin mismatch at 0xc90a90"),
            // so a 5-byte E9 jump there is accepted when the bytes after it still match
            const bool hooked=got[0]==0xe9 && std::equal(got.begin()+5,got.end(),pin.code.begin()+5);
            if(got!=pin.code && !hooked) {std::ostringstream o;o<<"compound pin mismatch at 0x"<<std::hex<<pin.rva;why=o.str();return false;}
        }
        // the three shape vtables' first slot (a type getter, lea rax/ret), so a vtable compare after each ctor means the class the doc names
        for(const auto& [vt,slot0]:{std::pair{capsule_vtable_rva,std::uintptr_t{0xc7e5c0}},std::pair{box_vtable_rva,std::uintptr_t{0xc7e580}},std::pair{compound_vtable_rva,std::uintptr_t{0xc7e250}}}) {
            std::uint64_t got{};
            if(!read(base+vt,&got,8) || got!=base+slot0) {std::ostringstream o;o<<"compound vtable mismatch at 0x"<<std::hex<<vt;why=o.str();return false;}
        }
        return true;
    }

    // Builds the compound for `children` (hand frame) into the storage's next ring entry. The first `reuse` children take the body's own hand
    // shapes (s.hand_shapes: a capsule the live compound references is never rebuilt); reuse 0 builds them and records them. Boxes come from
    // the process-wide cache. 0 on refusal (counted). G1 point, dispatcher thread.
    static std::uintptr_t build(CompoundBodyStorage& s,const hand_compound::Children& children,double mass_kg,unsigned reuse) {
        const auto base=HandBodyNative::base();
        if(!base || children.n<1 || children.n>hand_compound::max_children || !(mass_kg>.1 && mass_kg<20)) {counters.build_failures.fetch_add(1);return 0;}
        std::array<std::uintptr_t,hand_compound::max_children> shapes{};
        for(unsigned i=0;i<children.n;++i) {
            const auto& c=children.c[i];
            shapes[i]=i<reuse?s.hand_shapes[i]:c.kind==hand_compound::Child::capsule?capsule(s,c):box(c);
            if(!shapes[i]) {counters.build_failures.fetch_add(1);return 0;}
        }
        for(unsigned i=0;i<children.n;++i) {
            const auto& c=children.c[i];
            auto* at=s.instances.data()+i*hand_compound::instance_size;
            if(c.kind==hand_compound::Child::box) hand_compound::write_instance(at,c.axes,c.centre,reinterpret_cast<const void*>(shapes[i]));
            else hand_compound::write_instance(at,{{{1,0,0},{0,1,0},{0,0,1}}},{0,0,0},reinterpret_cast<const void*>(shapes[i]));   // endpoints in the hand frame
        }
        hand_compound::write_mass_config(s.mass_config.data(),mass_kg,hand_compound::HandGeometry{}.inertia_factor);
        hand_compound::write_compound_cinfo(s.cinfo.data(),s.instances.data(),children.n,s.mass_config.data());
        auto& storage=s.compound[s.next%CompoundBodyStorage::ring];
        // ponytail: the previous occupant of this ring entry (4 swaps ago) is overwritten without its dtor: its instance array, mass property and
        // 0x1232e80 object (~0.1 + n*0x80 bytes of Havok heap) leak once per held-item change. Fine for a session; the dtor was not located.
        std::memset(storage.data(),0,storage.size());
        using Ctor=void* (__fastcall*)(void*,const void*);
        const auto ctor=reinterpret_cast<Ctor>(base+compound_rva);
        bool done=false;
        auto call=[&] {ctor(storage.data(),s.cinfo.data());done=true;};
        CrashOperation operation("hand compound ctor");
        if(!guarded_call(call) || !done) throw HandBodyEngineFault("compound ctor faulted");
        std::uintptr_t vt{};std::memcpy(&vt,storage.data(),8);
        std::uint32_t count{};std::memcpy(&count,storage.data()+0x88,4);
        if(vt!=base+compound_vtable_rva || count!=children.n) {counters.build_failures.fetch_add(1);return 0;}
        const std::uint16_t mem_size=0;std::memcpy(storage.data()+0x10,&mem_size,2);   // memSize 0: the body's refcount ops become no-ops
        ++s.next;
        if(!reuse) {s.hand_shapes=shapes;s.hand_count=children.n;}
        counters.compound_builds.fetch_add(1);counters.children.fetch_add(children.n);counters.last_children.store(children.n);
        return reinterpret_cast<std::uintptr_t>(storage.data());
    }
    // A new body's storage: its capsule slots are free again (the previous body is destroyed before the slot is reused).
    static void reset_hand(CompoundBodyStorage& s) {s.capsule_count=0;s.current=0;s.hand_count=0;}

    // createBody with the compound: the R1 recipe (userdata, owner, flags, motion type, wake) with shape, orientation, quality, filter and mass
    // of the compound. Same contract as HandBodyNative::create.
    static bool create(R1BodyStorage& r1,CompoundBodyStorage& s,std::uintptr_t world,std::uintptr_t owner,const WorldTrackedPose& at,unsigned side,
                       unsigned char quality,std::uint32_t& handle,G2Counts* g2) {
        if(!world || !hand_servo_detail::finite_pose(at) || HandBodyNative::busy_now() || !hand_compound::filter_allowed(hand_compound::pair_filter)) return false;
        reset_hand(s);
        const auto children=hand_compound::hand_children(side);
        const auto shape=build(s,children,hand_compound::HandGeometry{}.mass_kg,0);
        if(!shape) return false;
        const auto q=hand_compound::quat_from_basis(at.basis);
        HandBodyNative::CreateShape extra{shape,{static_cast<float>(q.x),static_cast<float>(q.y),static_cast<float>(q.z),static_cast<float>(q.w)},
                                          quality,hand_compound::pair_filter,static_cast<float>(hand_compound::HandGeometry{}.mass_kg)};
        if(!HandBodyNative::create(r1,world,owner,at.position,R1Recipe::radius,handle,g2,&extra)) return false;
        s.current=shape;
        counters.creates.fetch_add(1);
        return true;
    }
    // setBodyShape 0xc874e0(world, handle, shape) then rebuildMotionMassProperties 0xc90a90(world, record +0x40) on our own body only, busy
    // re-read false before each. false: refused, no call.
    static bool set_shape(const R1BodyStorage& r1,CompoundBodyStorage& s,std::uintptr_t world,std::uintptr_t world_at_create,std::uint32_t handle,std::uintptr_t shape) {
        std::uintptr_t record{};
        if(!world || world!=world_at_create || !shape || HandBodyNative::own_state(world,handle,r1,&record)!=HandBodyNative::Own::present) {counters.set_shape_refused.fetch_add(1);return false;}
        auto read=HandBodyNative::reader();
        const auto motion=rig::value<std::uint32_t>(read,record+0x40);
        if(!motion || (*motion&0xffffffu)==0xffffffu) {counters.set_shape_refused.fetch_add(1);return false;}
        using SetShape=void (__fastcall*)(void*,std::uint32_t,const void*);
        using Rebuild=void (__fastcall*)(void*,std::uint32_t);
        const auto base=HandBodyNative::base();
        const auto set=reinterpret_cast<SetShape>(base+set_shape_rva);const auto rebuild=reinterpret_cast<Rebuild>(base+rebuild_mass_rva);
        CrashOperation operation("hand compound setBodyShape");
        if(HandBodyNative::busy_now()) {counters.set_shape_refused.fetch_add(1);return false;}
        auto a=[&] {set(reinterpret_cast<void*>(world),handle,reinterpret_cast<const void*>(shape));};
        if(!guarded_call(a)) throw HandBodyEngineFault("setBodyShape faulted");
        s.current=shape;
        if(HandBodyNative::busy_now()) {counters.mass_rebuild_skipped.fetch_add(1);return true;}   // the shape is set; its mass stays the old one's
        auto b=[&] {rebuild(reinterpret_cast<void*>(world),*motion);};
        if(!guarded_call(b)) throw HandBodyEngineFault("mass rebuild faulted");
        counters.set_shapes.fetch_add(1);
        return true;
    }
    // The hand plus `held` (hand frame; empty: the bare hand) as this body's new shape. The hand's capsules are reused; boxes come from the cache.
    static bool set_held(const R1BodyStorage& r1,CompoundBodyStorage& s,std::uintptr_t world,std::uintptr_t world_at_create,std::uint32_t handle,unsigned side,
                         const hand_compound::Children& held) {
        auto all=hand_compound::hand_children(side);
        if(s.hand_count!=all.n) {counters.held_refused.fetch_add(1);return false;}   // no body built by create() in this storage
        for(unsigned i=0;i<held.n;++i) if(!all.add(held.c[i])) {counters.held_refused.fetch_add(1);return false;}
        const auto shape=build(s,all,hand_compound::HandGeometry{}.mass_kg,s.hand_count);
        if(!shape) {counters.held_refused.fetch_add(1);return false;}
        if(!set_shape(r1,s,world,world_at_create,handle,shape)) return false;
        counters.held_sets.fetch_add(1);
        return true;
    }
    // The compound body's read-back: origin and basis (record +0x30, columns +0x00/+0x10/+0x20), centre of mass (motion +0x00), COM velocity
    // (motion +0x40) and WORLD spin (motion +0x50 is local: rotated by the motion quaternion +0x10, which is the body rotation times the
    // principal axes, 0xca6f60). nullopt: not our body. Throws HandBodyUnreadable.
    static std::optional<BodyMotion> motion(std::uintptr_t world,std::uint32_t handle,const R1BodyStorage& r1) {
        std::uintptr_t record{};const auto own=HandBodyNative::own_state(world,handle,r1,&record);
        if(own==HandBodyNative::Own::unreadable) throw HandBodyUnreadable{};
        if(own==HandBodyNative::Own::absent) return std::nullopt;
        auto read=HandBodyNative::reader();
        const auto cols=rig::value<std::array<float,16>>(read,record);
        const auto index=rig::value<std::uint32_t>(read,record+0x40);const auto array=rig::value<std::uintptr_t>(read,world+0x120);
        if(!cols || !index || *index>=0x100000 || !array || !rig::pointer(*array)) throw HandBodyUnreadable{};
        const auto m=rig::value<std::array<float,24>>(read,*array+static_cast<std::uintptr_t>(*index)*0x80);   // +0x00 .. +0x5f
        if(!m) throw HandBodyUnreadable{};
        const auto& c=*cols;const auto& v=*m;
        BodyMotion out;
        out.position={c[12],c[13],c[14]};
        out.basis=std::array<Vec3,3>{Vec3{c[0],c[1],c[2]},Vec3{c[4],c[5],c[6]},Vec3{c[8],c[9],c[10]}};
        out.com={v[0],v[1],v[2]};
        out.velocity={v[16],v[17],v[18]};
        out.spin=hand_compound::rotate(hand_compound::Quat{v[4],v[5],v[6],v[7]},Vec3{v[20],v[21],v[22]});
        return out;
    }
    static std::string status_json() {
        const auto& c=counters;std::ostringstream o;
        o<<"{\"compound_builds\":"<<c.compound_builds.load()<<",\"capsules\":"<<c.capsules.load()<<",\"boxes\":"<<c.boxes.load()<<",\"box_reuses\":"<<c.box_reuses.load()
         <<",\"children\":"<<c.children.load()<<",\"last_children\":"<<c.last_children.load()<<",\"creates\":"<<c.creates.load()<<",\"set_shapes\":"<<c.set_shapes.load()
         <<",\"set_shape_refused\":"<<c.set_shape_refused.load()<<",\"held_sets\":"<<c.held_sets.load()<<",\"held_refused\":"<<c.held_refused.load()
         <<",\"build_failures\":"<<c.build_failures.load()<<",\"mass_rebuild_skipped\":"<<c.mass_rebuild_skipped.load()<<",\"box_cache_full\":"<<c.box_cache_full.load()<<",\"hand_hand_contacts\":null}";   // no contact event is hooked: not readable
        return o.str();
    }

private:
    static std::uintptr_t capsule(CompoundBodyStorage& s,const hand_compound::Child& c) {
        if(s.capsule_count>=s.capsule.size() || !(c.radius>.001 && c.radius<.2) || !finite(c.a) || !finite(c.b)) return 0;
        auto& st=s.capsule[s.capsule_count];
        std::memset(st.data(),0,st.size());
        using Ctor=void (__fastcall*)(void*,const float*,const float*,float);
        const auto ctor=reinterpret_cast<Ctor>(HandBodyNative::base()+capsule_rva);
        alignas(16) const std::array<float,4> a{static_cast<float>(c.a.x),static_cast<float>(c.a.y),static_cast<float>(c.a.z),0};
        alignas(16) const std::array<float,4> b{static_cast<float>(c.b.x),static_cast<float>(c.b.y),static_cast<float>(c.b.z),0};
        bool done=false;
        auto call=[&] {ctor(st.data(),a.data(),b.data(),static_cast<float>(c.radius));done=true;};
        if(!guarded_call(call) || !done) throw HandBodyEngineFault("capsule ctor faulted");
        std::uintptr_t vt{};std::memcpy(&vt,st.data(),8);
        if(vt!=HandBodyNative::base()+capsule_vtable_rva) return 0;
        const std::uint16_t mem_size=0;std::memcpy(st.data()+0x10,&mem_size,2);
        ++s.capsule_count;counters.capsules.fetch_add(1);counters.shape_builds.fetch_add(1);
        return reinterpret_cast<std::uintptr_t>(st.data());
    }
    // Boxes: the engine's factory on the Havok heap (refcount 1 held by us forever), cached process-wide by size: a weapon's boxes are built
    // once per session. ponytail: 32 sizes, then refused (counted); a real limit only if many different props become children.
    struct BoxKey {float hx,hy,hz,r;std::uintptr_t shape;};
    // v1646 (user, headset v1646: guns did not collide; status boxes 32, build_failures 4637): 32 boxes were full after one 24-box weapon and a few
    // props, and every later held shape failed. Each box is ~0x1d0 bytes of Havok heap kept for the session: 1024 is ~0.5 MB.
    inline static std::array<BoxKey,1024> boxes_{};inline static unsigned box_count_{};
    alignas(16) inline static std::array<std::byte,0x40> box_config_{};inline static bool box_config_built_{};
    static std::uintptr_t box(const hand_compound::Child& c) {
        const float hx=static_cast<float>(c.half.x),hy=static_cast<float>(c.half.y),hz=static_cast<float>(c.half.z),r=static_cast<float>(c.convex_radius);
        if(!(hx>.001f && hy>.001f && hz>.001f && hx<2 && hy<2 && hz<2 && r>=0 && r<std::min({hx,hy,hz}))) return 0;
        for(unsigned i=0;i<box_count_;++i) if(boxes_[i].hx==hx && boxes_[i].hy==hy && boxes_[i].hz==hz && boxes_[i].r==r) {counters.box_reuses.fetch_add(1);return boxes_[i].shape;}
        if(box_count_>=boxes_.size()) {counters.box_cache_full.fetch_add(1);return 0;}
        const auto base=HandBodyNative::base();
        if(!box_config_built_) {
            using ConfigCtor=void* (__fastcall*)(void*);
            const auto ctor=reinterpret_cast<ConfigCtor>(base+box_config_rva);
            bool done=false;auto call=[&] {ctor(box_config_.data());done=true;};
            if(!guarded_call(call) || !done) throw HandBodyEngineFault("box config ctor faulted");
            box_config_built_=true;
        }
        using Factory=void* (__fastcall*)(const float*,float,const void*);
        const auto factory=reinterpret_cast<Factory>(base+box_rva);
        alignas(16) const std::array<float,8> aabb{-hx,-hy,-hz,0,hx,hy,hz,0};
        void* shape=nullptr;
        auto call=[&] {shape=factory(aabb.data(),r,box_config_.data());};
        CrashOperation operation("hand compound box factory");
        if(!guarded_call(call)) throw HandBodyEngineFault("box factory faulted");
        std::uintptr_t vt{};if(shape) std::memcpy(&vt,shape,8);
        if(!shape || vt!=base+box_vtable_rva) return 0;
        boxes_[box_count_++]={hx,hy,hz,r,reinterpret_cast<std::uintptr_t>(shape)};
        counters.boxes.fetch_add(1);counters.shape_builds.fetch_add(1);
        return reinterpret_cast<std::uintptr_t>(shape);
    }
};
inline HandCompoundNative::Counters HandCompoundNative::counters{};

} // namespace d2vr
