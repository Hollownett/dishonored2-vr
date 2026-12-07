#pragma once
// Per-eye previous MVP for entity draws in paired stereo (both eyes drawn in one engine frame).
// An entity's motion vector comes from cb_previousmvpmatrix{x,y,z,w} in its per-instance cbuffer (VS b2, layout per
// material). The engine fills it from its cache of that draw's MVP in the LAST RENDERED view: in paired stereo the other
// eye's, so TAA/FSR/DLSS read the stereo disparity as motion and ghost every entity.
// v1103: a shader need not declare the previous rows at all. The held weapon's colour/forward vertex shader declares only
// cb_mvpmatrix{x,y,z,w} (the cache's 1,931 current-only model variants; docs/WEAPON-DRAW-PLACE-TEMPORAL.md "Round 3"); the
// proxy records those with 0xff in every previous byte. Such a draw is placed on its current rows and has no previous rows
// to rewrite: its weapon motion vector comes from the Z prepass, which declares both row sets and is placed too.
// Each draw is fixed when it is made, where the bindings are final (at the cb2 write they usually are not, v824):
// cb2 writes (Map/Unmap, UpdateSubresource) are shadowed per context; at a draw whose vertex shader has previous rows
// (reflected by the dinput8 proxy at CreateVertexShader, linux/proxy/vs_layouts.hpp: the game creates its shaders long
// before the mod loads), the eye and engine frame of its per-view cbuffer (VS b1, matched against the eye views'
// matrices) and PrevMvpTable give this eye's own previous rows. A corrected copy (one dynamic cbuffer per context,
// renamed by each DISCARD) is bound at b2 for that draw only.
// The draws are hooked by dxgi_probe (gpu_bindings: DrawIndexed, Draw and their instanced forms), each in a DrawScope.
// Knobs (build/): no-object-motion = not installed (read at the first Present), or hooks pass through when it appears
// later; object-motion-mode = 0 diagnostic only, 1 fix (default). Writes artifacts/object-motion.json.
#include <windows.h>
#include <d3d11_1.h>
#include <MinHook.h>
#include <intrin.h>
#include "ctx_probe.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <new>
#include <sstream>
#include <string>
#include <vector>
#include "weapon_draw_place.hpp"
#include "rig_mask.hpp"
#include "skin_motion.hpp"
#include "rig_target.hpp"
#include "buffer_views.hpp"
#include "alternate_taa_state.hpp"

namespace d2vr {
// Draws of the recent eye views keyed by their exact current rows -> the engine's original previous rows.
// L(n) carries MVP_R(n-1): the R(n-1) draw with those current rows carried MVP_L(n-1). R(n) carries MVP_L(n): the L(n)
// draw with those rows carried MVP_R(n-1). A replacement must itself be the current rows of a draw of this eye's last
// frame, so a cache that behaves otherwise is never "fixed" into another wrong matrix (it counts as unproven).
class PrevMvpTable {
public:
    static constexpr unsigned gens=8,slots=1u<<12,probes=64; // v1206: 8 (was 4): an eye's render 4 frames back (a counter skip) keeps its own slot
    enum Kind:unsigned {same,own_last,other_now,other_last,unproven,miss,kinds};
    static std::uint32_t hash(const float* m) noexcept {
        std::uint64_t h=0xcbf29ce484222325ull;
        for(int i=0;i<16;++i) {std::uint32_t w;std::memcpy(&w,m+i,4);h=(h^w)*0x100000001b3ull;}
        return static_cast<std::uint32_t>(h^(h>>29));
    }
    void insert(unsigned eye,std::uint32_t frame,const float* cur,const float* prev) noexcept {
        const std::uint32_t h=hash(cur),key=frame+1;const std::uint64_t want=std::uint64_t{key}<<32|h;
        Slot* t=table(eye,frame);
        for(unsigned i=0;i<probes;++i) {
            Slot& e=t[(h+i)&(slots-1)];std::uint64_t tag=e.tag.load(std::memory_order_acquire);
            if(tag==want && e.ready.load(std::memory_order_acquire)==key && !std::memcmp(e.cur,cur,64)) return; // another pass of the draw
            if(static_cast<std::uint32_t>(tag>>32)==key || !e.tag.compare_exchange_strong(tag,want,std::memory_order_acq_rel)) continue;
            std::memcpy(e.cur,cur,64);std::memcpy(e.prev,prev,64);
            e.ready.store(key,std::memory_order_release);return;
        }
    }
    bool find(unsigned eye,std::uint32_t frame,const float* cur,float* prev) const noexcept {
        const std::uint32_t h=hash(cur),key=frame+1;const std::uint64_t want=std::uint64_t{key}<<32|h;
        const Slot* t=table(eye,frame);
        for(unsigned i=0;i<probes;++i) {
            const Slot& e=t[(h+i)&(slots-1)];const std::uint64_t tag=e.tag.load(std::memory_order_acquire);
            if(static_cast<std::uint32_t>(tag>>32)!=key) return false; // the frame's probe chain ends at an older or empty slot
            if(tag!=want || e.ready.load(std::memory_order_acquire)!=key || std::memcmp(e.cur,cur,64)) continue;
            std::memcpy(prev,e.prev,64);
            return e.tag.load(std::memory_order_acquire)==want; // not reclaimed by a newer frame while copied
        }
        return false;
    }
    // Records this draw, then rewrites `prev` to this eye's own previous MVP when the chain proves it.
    // v1151: own_step = the engine frames back to this eye's own last render: 1 paired, 2 alternate-eye (one view per frame, eyes
    // alternating). In alternate mode the engine's previous rows are the OTHER eye's render one frame ago (Phase 0 H1, measured), and
    // that draw's own raw previous rows are this eye's of two frames ago: the same chain, other_last, own one frame further back.
    Kind fix(unsigned eye,std::uint32_t frame,const float* cur,float* prev,unsigned own_step=1) noexcept {
        insert(eye,frame,cur,prev);
        if(!std::memcmp(cur,prev,64)) return same; // an object's first frame: the engine reports no motion
        float got[16],own[16];
        if(find(eye,frame-own_step,prev,own)) return own_last; // already this eye's own (culled in the other eye's last view)
        const Kind kind=find(eye^1u,frame,prev,got)?other_now:find(eye^1u,frame-1,prev,got)?other_last:miss;
        if(kind==miss) return miss;
        if(!find(eye,frame-own_step,got,own)) return unproven;
        std::memcpy(prev,got,64);return kind;
    }
    // v1206 alternate mode: the chain to exactly `own_frame` (the draw's receipt: this eye's previous render, whose jitter the TAA pair names).
    // own: the raw rows are already that render's (`allow_own`; never for the rig, which every render draws). other: the raw rows are an
    // other-eye render's between own_frame and frame, whose own raw rows are own_frame's. Every hop is an exact 64-byte match under an exact
    // label (only content-certain draws are inserted: their labels are the receipt's), so the output is own_frame's rows or nothing (miss/unproven).
    Kind fix_render(unsigned eye,std::uint32_t frame,std::uint32_t own_frame,const float* cur,float* prev,bool allow_own) noexcept {
        insert(eye,frame,cur,prev);
        if(!std::memcmp(cur,prev,64)) return same;
        if(own_frame>=frame || frame-own_frame>gens) return miss; // older than the table keeps
        float got[16],own[16];
        if(allow_own && find(eye,own_frame,prev,own)) return own_last;
        bool hit=false;
        for(std::uint32_t f=frame-1;f!=own_frame && !hit;--f) hit=find(eye^1u,f,prev,got);
        if(!hit) return miss;
        if(!find(eye,own_frame,got,own)) return unproven;
        std::memcpy(prev,got,64);return other_last;
    }
    // v1207: the rig without a content view. The rig is drawn in every render, so its raw rows are the render before its own (an other-eye
    // render): the candidate render (eye, frame, own_frame) whose fix_render chain proves both hops (exact rows under exact labels) is the draw's
    // render. Returns the index of the one candidate that proves, -1 when none or more than one does. Nothing is inserted.
    struct RenderKey {unsigned eye;std::uint32_t frame,own_frame;};
    int prove_render(const RenderKey* r,int n,const float* prev) const noexcept {
        int found=-1;float got[16],own[16];
        for(int i=0;i<n;++i) {
            const RenderKey& k=r[i];if(k.own_frame>=k.frame || k.frame-k.own_frame>gens) continue;
            bool hit=false;for(std::uint32_t f=k.frame-1;f!=k.own_frame && !hit;--f) hit=find(k.eye^1u,f,prev,got);
            if(!hit || !find(k.eye,k.own_frame,got,own)) continue;
            if(found>=0) return -1;
            found=i;
        }
        return found;
    }
    // v1185 rig draws in alternate mode: the rig is drawn in every render, so its raw previous rows are always the other eye's render one
    // engine frame back, whose own raw previous rows are this eye's render two back. The chain is followed by content alone in a window of
    // labels around `frame` (both eyes, frames frame+1 .. frame-6): a draw recorded under the wrong eye/frame label (v1183 street: one eye's
    // rig draws all fell to own_last at the end of the run) still finds its rows. Both hops must match exactly (64 bytes).
    Kind fix_any(unsigned eye,std::uint32_t frame,const float* cur,float* prev) noexcept {
        insert(eye,frame,cur,prev);
        if(!std::memcmp(cur,prev,64)) return same;
        float got[16],own[16];
        const auto find_window=[&](const float* key,float* out) {
            for(int d=-1;d<=6;++d) for(unsigned e=0;e<2;++e) if(find(e,frame-static_cast<std::uint32_t>(d),key,out)) return true;
            return false;
        };
        if(!find_window(prev,got)) return miss;
        if(!find_window(got,own)) return unproven;
        std::memcpy(prev,got,64);return other_last;
    }
    // v1218 (user, v1216 headset: "loose props have a lot of ghosting when I carry them", stereo and performance mode): a held thing is
    // re-placed at its draws (weapon_draw_place.hpp), so its history holds the rows the mod SUBMITTED, not the engine's. Its previous rows were
    // predicted (prev VP * B_prev * inverse(F) * M), which equals what was drawn only when the draw's part offset inverse(F)*M is the same in
    // both renders; a carried physics prop's frame F is not the frame its draws were composed from every render (and a draw the placement
    // missed was drawn at F), so the motion vector was wrong by the change of that error - the ghosting. Now by construction: `placed` maps
    // (eye, render, the draw's engine rows) -> the rows submitted for it; this table's chain names this eye's previous render of the same draw
    // by its engine rows (paired: fix, own frame = frame-1; alternate: fix_render to the receipt's own_frame), and its submitted rows are the
    // previous rows. False: not proven (the caller uses the camera-only rows of the current binding: no object motion relative to the hand).
    bool placed_previous(PrevMvpTable& placed,unsigned eye,std::uint32_t frame,std::uint32_t own_frame,bool alternate,const float* cur,
            const float* engine_prev,const float* submitted,float* out,unsigned* why=nullptr) noexcept {
        float key[16];std::memcpy(key,engine_prev,64);
        const Kind k=alternate?fix_render(eye,frame,own_frame,cur,key,true):fix(eye,frame,cur,key,frame-own_frame);
        placed.insert(eye,frame,cur,submitted);
        if(why) *why=k;
        if(k!=same && k!=own_last && k!=other_now && k!=other_last) return false;
        if(placed.find(eye,own_frame,key,out)) return true; // key = the engine rows of this eye's previous render of the draw (same: they did not change)
        if(why) *why=kinds; // v1226: chained, but no submitted record of that draw (it was not placed there)
        return false;
    }
private:
    struct Slot {std::atomic<std::uint64_t> tag{};std::atomic<std::uint32_t> ready{};float cur[16]{},prev[16]{};};
    std::array<Slot,2*gens*slots> slots_{};
    Slot* table(unsigned eye,std::uint32_t frame) noexcept {return &slots_[(eye*gens+frame%gens)*slots];}
    const Slot* table(unsigned eye,std::uint32_t frame) const noexcept {return &slots_[(eye*gens+frame%gens)*slots];}
};

class ObjectMotion {
public:
    using Read=bool(*)(std::uintptr_t,void*,std::size_t);
    // v997/v998: the wide state census hooks slots 7/11/119 through these callbacks, so it never creates a second MinHook on this
    // owner's targets. The callbacks see the FINAL forwarded argument list. wide_cb_filter/wide_vs_filter return true only when
    // the census proved the call redundant and wide elision is on; the forward is then skipped, after this class's own
    // bookkeeping has already run (ObserveThenFilter below). wide_cb1_observer is count/invalidate only: CB1 is never elided.
    using WideCbFilter=bool (*)(ID3D11DeviceContext*,UINT,UINT,ID3D11Buffer* const*) noexcept;
    using WideCb1Observer=void (*)(ID3D11DeviceContext*,UINT,UINT,ID3D11Buffer* const*,const UINT*,const UINT*) noexcept;
    using WideVsFilter=bool (*)(ID3D11DeviceContext*,ID3D11VertexShader*,ID3D11ClassInstance* const*,UINT) noexcept;
    using WideDirectCbObserver=void (*)(ID3D11DeviceContext*,UINT,UINT,ID3D11Buffer* const*) noexcept;
    inline static std::atomic<WideCbFilter> wide_cb_filter{};
    inline static std::atomic<WideCb1Observer> wide_cb1_observer{};
    inline static std::atomic<WideVsFilter> wide_vs_filter{};
    // This class itself binds the pool buffer at VS b2 and restores the game's b2 through the original function (bind_pool and
    // DrawScope). Those calls bypass the hooked setter, so the census is told the exact pointer that is now bound; otherwise it
    // could think the game's previous buffer was still current and elide a bind that was actually needed.
    inline static std::atomic<WideDirectCbObserver> wide_direct_cb_observer{};
    // v998 order contract: ObjectMotion's per-shader/per-draw bookkeeping must observe every call and never depends on the call
    // being forwarded, so a filter that can elide runs after it. The model lab pins this ordering.
    template<class Observe,class Filter> static bool observe_then_filter(Observe&& observe,Filter&& filter) noexcept {
        observe();
        return filter();
    }
    static bool installed() noexcept {return installed_;}
    static constexpr unsigned absent=0xff,max_floats=1024; // shadowed per-instance cbuffers: up to 4 KB (v1158: was 1 KB; 649,663 oversize draws a v1157 run kept the other eye's rows)
    // One draw's rows by its shader's layout (linux/proxy/vs_layouts.hpp: byte k = float4 index of
    // cb_mvpmatrix{x,y,z,w}[k], then of cb_previousmvpmatrix; 0xff = not declared). A missing z row is `z`, the eye VP's
    // z row: with reverse-Z every MVP's z row is (0,0,0,near). gather_current needs the x, y and w current rows; gather
    // (both halves) also needs all four previous rows, which a current-only layout does not have.
    // v1101/v1103: the current rows alone (a depth/velocity-only or a colour/forward vertex-shader layout may not declare
    // cb_previousmvpmatrix; the proxy records it with 0xff in every previous byte). The placed current rows are identical
    // either way; the previous rows are derived from the publisher, not from this draw's cache.
    static bool gather_current(std::uint64_t layout,const float* f,UINT size,const float* z,float* cur) noexcept {
        for(unsigned k=0;k<4;++k) {
            const auto row=static_cast<unsigned>(layout>>(8*k)&255);float* out=cur+4*k;
            if(row==absent && (k&3)==2) std::memcpy(out,z,16);
            else if(row==absent || (row+1)*16>size) return false;
            else std::memcpy(out,f+4*row,16);
        }
        return true;
    }
    static bool gather(std::uint64_t layout,const float* f,UINT size,const float* z,float* cur,float* prev) noexcept {
        if(!gather_current(layout,f,size,z,cur)) return false;
        return gather_previous(layout,f,size,z,prev);
    }
    // The previous rows alone (v1101: the current rows were gathered before the weapon branch decided whether it needs them).
    static bool gather_previous(std::uint64_t layout,const float* f,UINT size,const float* z,float* prev) noexcept {
        for(unsigned k=4;k<8;++k) {
            const auto row=static_cast<unsigned>(layout>>(8*k)&255);float* out=prev+4*(k&3);
            if(row==absent && (k&3)==2) std::memcpy(out,z,16);
            else if(row==absent || (row+1)*16>size) return false;
            else std::memcpy(out,f+4*row,16);
        }
        return true;
    }
    // v1040: whether gather_previous can succeed for this layout and cb2 size (it never looks at the values). A current-only
    // layout (83% of the hooked draws in play: colour/forward shaders) cannot, so without weapon placement nothing can happen to it.
    static bool has_previous(std::uint64_t layout,UINT size) noexcept {
        for(unsigned k=4;k<8;++k) {
            const auto row=static_cast<unsigned>(layout>>(8*k)&255);
            if(row==absent) {if((k&3)!=2) return false;}
            else if((row+1)*16>size) return false;
        }
        return true;
    }
    // The previous rows into the draw's rows. A current-only layout has 0xff in every previous byte, so nothing is written;
    // a null `prev` (a current-only draw) is the same "nothing to rewrite".
    static void scatter(std::uint64_t layout,const float* prev,float* f) noexcept {
        if(!prev) return;
        for(unsigned k=4;k<8;++k) if(const auto row=static_cast<unsigned>(layout>>(8*k)&255);row!=absent) std::memcpy(f+4*row,prev+4*(k-4),16);
    }
    static void scatter_cur(std::uint64_t layout,const float* cur,float* f) noexcept { // v930: the current rows (a missing z row stays missing)
        for(unsigned k=0;k<4;++k) if(const auto row=static_cast<unsigned>(layout>>(8*k)&255);row!=absent) std::memcpy(f+4*row,cur+4*k,16);
    }
    // Row 3 of inverse(A), A = m (row-major) or its transpose: rows R = A*M with M affine give r*R = (0,0,0,1).
    static bool inverse_last_row(const float* m,bool transpose,float* r) noexcept {
        double a[4][5];
        for(int i=0;i<4;++i) {for(int j=0;j<4;++j) a[i][j]=transpose?m[i*4+j]:m[j*4+i];a[i][4]=i==3?1.0:0.0;}
        for(int c=0;c<4;++c) {
            int p=c;for(int i=c+1;i<4;++i) if(std::abs(a[i][c])>std::abs(a[p][c])) p=i;
            if(std::abs(a[p][c])<1e-12) return false;
            for(int j=0;j<5;++j) std::swap(a[p][j],a[c][j]);
            for(int i=0;i<4;++i) if(i!=c) {const double k=a[i][c]/a[c][c];for(int j=c;j<5;++j) a[i][j]-=k*a[c][j];}
        }
        for(int i=0;i<4;++i) r[i]=static_cast<float>(a[i][4]/a[i][i]);
        return true;
    }
    // Row-major 4x4: full inverse (false when singular) and product.
    static bool inverse(const float* m,float* out) noexcept {
        double a[4][8];
        for(int i=0;i<4;++i) for(int j=0;j<4;++j) {a[i][j]=m[i*4+j];a[i][4+j]=i==j?1.0:0.0;}
        for(int c=0;c<4;++c) {
            int p=c;for(int i=c+1;i<4;++i) if(std::abs(a[i][c])>std::abs(a[p][c])) p=i;
            if(std::abs(a[p][c])<1e-12) return false;
            for(int j=0;j<8;++j) std::swap(a[p][j],a[c][j]);
            const double d=a[c][c];for(int j=0;j<8;++j) a[c][j]/=d;
            for(int i=0;i<4;++i) if(i!=c) {const double k=a[i][c];for(int j=0;j<8;++j) a[i][j]-=k*a[c][j];}
        }
        for(int i=0;i<4;++i) for(int j=0;j<4;++j) out[i*4+j]=static_cast<float>(a[i][4+j]);
        return true;
    }
    static void mul(const float* a,const float* b,float* out) noexcept {
        for(int i=0;i<4;++i) for(int j=0;j<4;++j) {double t=0;for(int k=0;k<4;++k) t+=double(a[i*4+k])*b[k*4+j];out[i*4+j]=static_cast<float>(t);}
    }
    // Screen motion of the model origin (NDC/1000) between two MVPs; huge when the origin is not in front of the eye.
    static double origin_motion(const float* cur,const float* prev) noexcept {
        if(!(cur[15]>.01f && prev[15]>.01f)) return 1e30;
        return 1000.0*std::hypot(double(cur[3]/cur[15]-prev[3]/prev[15]),double(cur[7]/cur[15]-prev[7]/prev[15]));
    }
    static bool affine(const float* r,const float* block) noexcept {
        for(int j=0;j<4;++j) {
            double x=0,scale=0;
            for(int k=0;k<4;++k) {const double t=double(r[k])*block[4*k+j];x+=t;scale+=std::abs(t);}
            if(!(std::abs(x-(j==3?1.0:0.0))<=2e-5*scale+1e-5)) return false;
        }
        return true;
    }
    // v1106: the eye a pass view names (the visibility stamp), -1 when it is not one of the two eye views.
    static int eye_of_view(std::uintptr_t view) noexcept {
        if(view) for(unsigned e=0;e<2;++e) if(eye_views_[e].load(std::memory_order_relaxed)==view) return static_cast<int>(e);
        return -1;
    }
    // v1151 alternate-eye (one engine view renders the eyes in turn): that view (0 = not alternate or a paired frame), and the logical eye
    // of the engine frame it holds now (the alternate_taa receipt: -1 unknown). Its records go to that eye; own previous = two frames back.
    using AlternateEye=int (*)(std::uintptr_t view,std::uint32_t frame) noexcept;
    static void note_alternate_view(std::uintptr_t view) noexcept {alt_view_.store(view,std::memory_order_relaxed);}
    // v1200: at the end of an alternate Setup (dxgi_probe, next to the rig target publish): the record of this render from the view's FINAL
    // matrices (the per-view-write snapshot can predate them, v1160), so the content candidates hold exactly the VP the draws are built with
    // v1206: from the receipt alternate_taa published at that Setup's end (v1200 resolved it, which needs admission: it never was at Setup end,
    // so records came from mid-frame snapshots that a next Setup could already have changed). The only source of alternate records: final
    // matrices, the render's eye/frame/display, and the previous render (frame, VP, jitter) its TAA pair names.
    static void note_alternate_render(const alternate_taa::Receipt& r) noexcept {
        if(!on() || (r.key.eye!=0 && r.key.eye!=1)) return;
        const unsigned eye=static_cast<unsigned>(r.key.eye);
        EyeView v{};v.frame=r.key.native_counter;
        std::memcpy(v.m[0],r.current.matrices[1].data(),64);std::memcpy(v.m[2],r.current.matrices[2].data(),64);
        if(!complete_record(v)) return;
        v.receipt=true;v.has_prev=!r.reset && r.previous_counter!=r.key.native_counter;v.prev_frame=r.previous_counter;v.display=r.key.display;v.phase=r.phase;
        std::memcpy(v.prev_vp,r.previous.matrices[2].data(),64);std::memcpy(v.jitter,r.current.jitter.data(),8);
        std::lock_guard<std::mutex> lock(views_mutex_);
        float src[2]{};bool src_ok=false; // the jitter of the render the rows will come from (its own receipt record)
        for(const auto& o:eye_records_[eye]) if(o.valid && o.receipt && o.frame==v.prev_frame) {std::memcpy(src,o.jitter,8);src_ok=true;}
        store(eye,v);
        render_open(eye,v,r.previous.jitter.data(),src_ok?src:nullptr,r.reset);
    }
    static void set_alternate_eye(AlternateEye f) noexcept {alt_eye_.store(f,std::memory_order_relaxed);}
    static bool alternate() noexcept {return alt_view_.load(std::memory_order_relaxed)!=0;}
    // From the engine's view Setup ENTRY. 0 = not a paired eye.
    // v1366: no snapshot here any more. v1364 eye-records.csv (stereo sim, head pitch -35): at the entry the view already carries the NEW frame's
    // stamp but the game's own level camera (pitch 0), so every record began as the wrong camera until a render thread's classify snapshot
    // replaced it 3-5 ms later; Views built in between (cached per frame) placed or refused that render's held draws with the level camera.
    // The record is now taken at the Setup EXIT (note_eye_setup_done), where the view holds this frame's eye camera.
    // build/legacy-eye-record-entry = the entry snapshot again (v1365).
    static void note_eye_view(unsigned eye,std::uintptr_t view) noexcept {
        if(eye>1) return;
        eye_views_[eye].store(view,std::memory_order_relaxed);
        if(view && on() && !record_at_exit.load(std::memory_order_relaxed)) {std::lock_guard<std::mutex> lock(views_mutex_);tl_snap_src_=1;snapshot(eye,view);tl_snap_src_=0;}
    }
    // v1366: the engine's view Setup returned (claimed eye Setups): the paired eye view's record of the frame it now carries.
    static void note_eye_setup_done(std::uintptr_t view) noexcept {
        if(!view || !on() || !record_at_exit.load(std::memory_order_relaxed)) return;
        for(unsigned e=0;e<2;++e) if(eye_views_[e].load(std::memory_order_relaxed)==view) {
            std::lock_guard<std::mutex> lock(views_mutex_);tl_snap_src_=4;snapshot(e,view);tl_snap_src_=0;
        }
    }
    inline static std::atomic<bool> record_at_exit{true};   // v1366; off = build/legacy-eye-record-entry
    inline static std::atomic<bool> views_versioned{true};   // v1366: cached Views rebuilt when a record of their frames changes; off = build/legacy-views-cache
    // v1366 lab seam (tests/eye_record_check.cpp): a reader over fake view memory and an installed mode; never called by the DLL.
    static void lab_attach(Read r) noexcept {read_=r;mode_.store(1,std::memory_order_relaxed);}
    static const weapon_draw::Views* lab_views(std::uint32_t frame,std::uint32_t previous0,std::uint32_t previous1) noexcept {return weapon_views(frame,previous0,previous1);}
    static void lab_snapshot(unsigned eye) noexcept {   // what a render thread's classify() does first: snapshot the paired eye view
        if(eye>1) return;const auto view=eye_views_[eye].load(std::memory_order_relaxed);if(!view) return;
        std::lock_guard<std::mutex> lock(views_mutex_);tl_snap_src_=2;snapshot(eye,view);tl_snap_src_=0;}
    // v1151 status: the alternate-mode draws by kind (same,own_last,other_now,other_last,unproven,miss), camera-only fallbacks, untagged.
    static std::string alternate_status_json() {
        std::string s="{\"active\":"+std::string(alternate()?"true":"false")+",\"kinds\":[";
        for(unsigned k=0;k<PrevMvpTable::kinds;++k) s+=(k?",":"")+std::to_string(alt_kinds_[k].load(std::memory_order_relaxed));
        return s+"],\"resnapped\":"+std::to_string(alt_resnapped_.load())+",\"camera_only\":"+std::to_string(alt_camera_.load())+",\"rig_draws\":"+std::to_string(alt_rig_.load())+",\"rig_own\":"+std::to_string(alt_rig_own_.load())+",\"untagged\":"+std::to_string(alt_untagged_.load())
            +",\"view_src\":["+[] {std::string o;for(unsigned i=0;i<view_sources;++i) o+=(i?",":"")+std::to_string(alt_view_src_[i].load());return o;}()
            +"],\"newest_why\":["+std::to_string(alt_newest_why_[0].load())+','+std::to_string(alt_newest_why_[1].load())+','+std::to_string(alt_newest_why_[2].load())
            +"],\"view_use\":["+[] {std::string o;for(unsigned i=0;i<view_sources;++i) {o+=i?",[":"[";for(unsigned u=0;u<use_count;++u) o+=(u?",":"")+std::to_string(alt_view_use_[i][u].load());o+="]";}return o;}()+"]"
            +",\"weapon_place\":["+std::to_string(alt_place_placed_.load())+','+std::to_string(alt_place_own_prev_.load())+','+std::to_string(alt_place_no_prev_.load())+','+std::to_string(alt_place_no_view_.load())+"]"
            +",\"weapon_place_v1216_prev_error\":"+resid_json(1) // v1218: weapon_place[1] = submitted previous proven, [2] = camera-only
            // v1295: placed one-view draws the held match missed (the v1291 class split) [all, of them replayed as held now], held draws' target rows
            // [placed, engine] (replayed slices), rig draws that left before their retarget [secondary pass, no cb2 shadow, no rows, no reflected VS layout]
            +",\"held_by_place\":["+std::to_string(alt_held_by_place_[0].load())+','+std::to_string(alt_held_by_place_[1].load())+"],\"held_target_rows\":["+std::to_string(alt_held_target_rows_[0].load())+','+std::to_string(alt_held_target_rows_[1].load())
            +"],\"depth_unread\":["+std::to_string(depth_unread_[0].load())+','+std::to_string(depth_unread_[1].load())+"],\"rig_no_retarget\":["+std::to_string(alt_rig_early_[0].load())+','+std::to_string(alt_rig_early_[1].load())+','+std::to_string(alt_rig_early_[2].load())+','+std::to_string(alt_rig_early_[3].load())+"]"
            +",\"view_mode\":\""+(alt_view_heuristic.load()?"heuristic":"certain")+"\",\"certainty\":{"+[] {std::string o; // v1199: per consumer [certain, fell back]
                static constexpr const char* names[cert_consumers]{"rig_target","placement","previous_rows","held_mask"};
                for(unsigned k=0;k<cert_consumers;++k) {o+=std::string(k?",":"")+'"'+names[k]+"\":["+std::to_string(alt_cert_[k][0].load())+','+std::to_string(alt_cert_[k][1].load())+','+std::to_string(alt_cert_[k][2].load())+']';
                    o+=",\""+std::string(names[k])+"_fallback_why\":[";for(unsigned w=0;w<5;++w) o+=(w?",":"")+std::to_string(alt_cert_why_[k][w].load());o+=']';}
                return o;}()+",\"hypothesis_check\":["+std::to_string(alt_hyp_[0].load())+','+std::to_string(alt_hyp_[1].load())+"],\"rig_zero_why\":["+std::to_string(rig_zero_why_[0].load())+','+std::to_string(rig_zero_why_[1].load())+','+std::to_string(rig_zero_why_[2].load())+','+std::to_string(rig_zero_why_[3].load())+','+std::to_string(rig_zero_why_[4].load())+','+std::to_string(rig_zero_why_[5].load())+"],\"uncertain_zero\":"+std::to_string(alt_uncertain_.load())+",\"raw_rows\":{\"draws\":"+std::to_string(raw_total_.load())+",\"renders_over_16\":"+std::to_string(raw_renders_.load())+",\"worst\":"+std::to_string(raw_worst_.load())+",\"worst_frame\":"+std::to_string(raw_worst_frame_.load())+"}"
            +",\"content\":"+content_json()+"},\"renders\":"+renders_json()+",\"probed\":"+probed_json()+",\"fallbacks\":"+fallback_json()+",\"draw_views\":"+draw_views_json()
            +",\"wild_forensics\":["+[] {std::lock_guard<std::mutex> lock(pin_mutex_);std::string o;for(unsigned i=0;i<forensics_n_;++i) o+=(i?",":"")+forensics_[i];return o;}()+"]"
            +",\"rig_wild_renders\":"+std::to_string(RigMask::wild_renders_.load())
            +",\"rig_guard\":{\"renders\":"+std::to_string(RigMask::wild_renders_.load())+",\"px\":"+std::to_string(RigMask::wild_px_.load())+",\"draws\":"+std::to_string(RigMask::guard_draws_.load())+",\"failures\":"+std::to_string(RigMask::guard_failures_.load())
            +",\"cause\":{\"after_engine_pose\":"+std::to_string(RigMask::guard_cause_[0].load())+",\"held_image\":"+std::to_string(RigMask::guard_cause_[1].load())+",\"motion\":"+std::to_string(RigMask::guard_cause_[2].load())+"}}}"; // v1214
    }
    // v1206: one render's row (the probe adds it to its dump of that render), "null" when the ring no longer holds it
    static void pin(std::uint64_t display) noexcept { // v1207: the probe dumps this render
        std::lock_guard<std::mutex> lock(pin_mutex_);if(pinned_n_<pinned_.size()) {pinned_[pinned_n_]=display;pinned_json_[pinned_n_].clear();++pinned_n_;}
    }
    static std::string render_json(std::uint64_t display) {
        const RenderRow& w=render_rows_[display%render_ring];
        return w.display.load(std::memory_order_acquire)==display?row_json(w):std::string("null");
    }
    // v950: from each eye's native TAA dispatch, its per-view globals buffer (CS b1, 800 bytes), which the eye's scene draws
    // bind at VS b1. Two per eye (a view may alternate buffers); one seen for both eyes names neither.
    static void note_taa_b1(unsigned eye,const void* b) noexcept {
        if(eye>1 || !b) return;
        auto& own=taa_b1_[eye];
        if(own[0].load(std::memory_order_relaxed)==b || own[1].load(std::memory_order_relaxed)==b) return;
        own[1].store(own[0].load(std::memory_order_relaxed),std::memory_order_relaxed);own[0].store(b,std::memory_order_relaxed);
    }
    static void note_mv_texture(const void* r) noexcept {note_mv_target(r);} // v1208: the eye TAA's motion-vector input (dxgi_probe TAA dispatch)
    static int b1_eye(const void* b) noexcept { // -1: no eye's
        int eye=-1;
        if(b) for(int e=0;e<2;++e) for(const auto& p:taa_b1_[static_cast<unsigned>(e)]) if(p.load(std::memory_order_relaxed)==b) eye=eye==-1 || eye==e?e:-2;
        return eye<0?-1:eye;
    }
    // Every Present: installs once, then polls the knobs and writes the statistics every two seconds.
    static bool install(ID3D11Device* device,const std::filesystem::path& output,const std::filesystem::path& knobs,Read read) noexcept {
        // 2026-11-28 (DOTO sims: no draw was ever placed - the gameplay session is the process's second StartProbe): a session's teardown
        // disables these hooks (disable()) and the next session found installed_ and left them off, so object motion never saw a vertex
        // shader, a b2 bind or a cb write again (session_draws: every draw "no VS layout"). Turned back on, with a new epoch: everything a
        // context tracked before the gap is stale until the game binds or writes it again.
        if(installed_) {
            if(disabled_) {
                epoch_.fetch_add(1,std::memory_order_acq_rel);buffer_views_.clear();   // first: a hook entered after it stamps the new epoch (review)
                for(unsigned i=0;i<target_count_;++i) MH_EnableHook(targets_[i]);
                disabled_=false;reenables_.fetch_add(1,std::memory_order_relaxed);
            }
            poll();return true;
        }
        if(tried_ || !device || !read) return false;
        tried_=true;std::error_code error;
        if(std::filesystem::exists(knobs/L"no-object-motion",error)) return false; // on by default since v828 (sim-proven)
        output_=output;knobs_=knobs;read_=read;
        if(const HMODULE proxy=GetModuleHandleW(L"dinput8.dll")) { // the game folder's proxy, loaded at process start
            layout_=reinterpret_cast<LayoutFn>(reinterpret_cast<void*>(GetProcAddress(proxy,"D2vrVertexShaderLayout")));
            proxy_stats_=reinterpret_cast<StatsFn>(reinterpret_cast<void*>(GetProcAddress(proxy,"D2vrVertexShaderStats")));
            mirror_fn_=reinterpret_cast<MirrorFn>(reinterpret_cast<void*>(GetProcAddress(proxy,"D2vrVertexShaderMirror")));
        }
        ID3D11DeviceContext* deferred{};
        if(layout_ && SUCCEEDED(device->CreateDeferredContext(0,&deferred))) {
            ID3D11DeviceContext* immediate{};device->GetImmediateContext(&immediate);
            void** d=*reinterpret_cast<void***>(deferred);void** i=immediate?*reinterpret_cast<void***>(immediate):nullptr;
            installed_=hook2(d,i,14,&map_hook<0>,&map_hook<1>,map_) && hook2(d,i,15,&unmap_hook<0>,&unmap_hook<1>,unmap_) &&
                hook2(d,i,48,&update_hook<0>,&update_hook<1>,update_) && hook2(d,i,7,&set_cb_hook<0>,&set_cb_hook<1>,set_cb_) &&
                hook2(d,i,11,&set_vs_hook<0>,&set_vs_hook<1>,set_vs_);
            ID3D11DeviceContext1* d1{};ID3D11DeviceContext1* i1{}; // ranged binds and UpdateSubresource1
            if(installed_ && SUCCEEDED(deferred->QueryInterface(IID_PPV_ARGS(&d1)))) {
                if(immediate) immediate->QueryInterface(IID_PPV_ARGS(&i1));
                void** dv=*reinterpret_cast<void***>(d1);void** iv=i1?*reinterpret_cast<void***>(i1):nullptr;
                hook2(dv,iv,116,&update1_hook<0>,&update1_hook<1>,update1_);hook2(dv,iv,119,&set_cb1_hook<0>,&set_cb1_hook<1>,set_cb1_);
                if(i1) i1->Release();
                d1->Release();
            }
            if(immediate) immediate->Release();
            deferred->Release();
            if(!installed_) disable();
        }
        poll();
        return installed_;
    }
    // v930: the held weapons' placement is wanted (mod installed, not opted out) / the probe is on / a probe line (any thread).
    static bool weapon_wanted() noexcept {return installed_ && mode_.load(std::memory_order_relaxed)>=1 &&
        (weapon_mode_.load(std::memory_order_relaxed)>=1 || (alt_weapon_place.load(std::memory_order_relaxed) && alternate()));}
    // v1191 (knob build/alt-weapon-place): held weapons and props placed at their draws on one-view frames too (Place::place_one_view)
    inline static std::atomic<bool> alt_weapon_place{false};
    inline static std::atomic<bool> placed_history{true}; // v1218: placed draws' previous rows = their submitted previous (off: build/no-placed-history)
    inline static std::atomic<std::uint64_t> alt_place_placed_{},alt_place_own_prev_{},alt_place_no_prev_{},alt_place_no_view_{};
    inline static std::array<std::atomic<std::uint64_t>,2> alt_held_by_place_{};inline static std::array<std::atomic<std::uint64_t>,2> alt_held_target_rows_{};inline static std::array<std::atomic<std::uint64_t>,4> alt_rig_early_{}; // v1295
    inline static std::array<std::atomic<std::uintptr_t>,64> unread_vs_{};inline static std::array<std::atomic<std::uint64_t>,64> unread_vs_hits_{};
    static void note_unread_vs(const void* vs) noexcept {const auto k=reinterpret_cast<std::uintptr_t>(vs);if(!k) return;
        for(unsigned i=0;i<64;++i) {std::uintptr_t v=unread_vs_[i].load(std::memory_order_relaxed);if(v==k || (!v && (unread_vs_[i].compare_exchange_strong(v,k) || v==k))) {unread_vs_hits_[i].fetch_add(1,std::memory_order_relaxed);return;}}}
public:
    static std::string unread_vs_json() {std::string o="[";for(unsigned i=0;i<64;++i) {if(!unread_vs_[i].load()) break;o+=(i?",":"")+std::string("[")+std::to_string(unread_vs_[i].load())+","+std::to_string(unread_vs_hits_[i].load())+"]";}return o+"]";}
public:
    inline static std::array<std::atomic<std::uint64_t>,2> depth_unread_{}; // v1306: non-rig scene-depth one-view draws the mod cannot read [no VS layout, no cb2 shadow]
    // v1194: where a one-view draw's view came from: 0 own newest write, 1 own older write of its bound b1, 2/3 another context's write of its
    // b1 (of the newest frame / older), 4 the newest view anywhere (the pre-v1193 fallback); and per source, what used it (view_use)
    inline static thread_local unsigned tl_view_src_{};
    // v1199: 6 certain (the draw binds the b1 its own pass job wrote, buffer_views.hpp view_certain), 7 uncertain (no view: consumers fall back)
    static constexpr unsigned view_sources=8;
    inline static std::array<std::atomic<std::uint64_t>,view_sources> alt_view_src_{};
    inline static std::atomic<bool> alt_view_heuristic{false}; // v1199 knob build/alt-view-heuristic: the v1197 timing rules instead (A/B only)
    // v1199 status certainty: per consumer, draws it handled with a certain view (or, rig target: both hypothesis slices retargeted) / fell back
    enum CertConsumer : unsigned {cert_rig_target,cert_placement,cert_previous_rows,cert_held_mask,cert_consumers};
    // v1201: [certain, fell back, not applicable]; per consumer the fallbacks by the draw's content outcome (tl_content_why_: 0 not tested,
    // 1 ambiguous across eyes, 2 none fits, 3 another pass's view, 4 no candidates)
    enum CertOutcome : unsigned {cert_certain,cert_fallback,cert_na,cert_outcomes};
    inline static std::array<std::array<std::atomic<std::uint64_t>,cert_outcomes>,cert_consumers> alt_cert_{};
    inline static std::array<std::array<std::atomic<std::uint64_t>,5>,cert_consumers> alt_cert_why_{};
    inline static thread_local unsigned tl_content_why_{};
    static void certainty(CertConsumer k,CertOutcome o) noexcept {
        if(o==cert_fallback && tl_content_why_==5) o=cert_na; // v1212: no eye render published: not applicable
        alt_cert_[k][o].fetch_add(1,std::memory_order_relaxed);
        if(o==cert_fallback) alt_cert_why_[k][tl_content_why_<5?tl_content_why_:0].fetch_add(1,std::memory_order_relaxed);
    }
    static void certainty(CertConsumer k,bool certain) noexcept {certainty(k,certain?cert_certain:cert_fallback);}
    // v1199: certain draws whose eye's latest published Setup VP equals their own view's VP (agree) / not (the rig target's hypothesis slice
    // for that eye would have used another render's E: must stay 0)
    inline static std::array<std::atomic<std::uint64_t>,2> alt_hyp_{};
    inline static std::array<std::atomic<std::uint64_t>,6> rig_zero_why_{}; // v1204: why a rig draw got zero motion; v1206 + no content view, history reset
    inline static std::atomic<std::uint64_t> alt_uncertain_{}; // v1206: draws with previous rows and no content view: zero motion (were: chained under a timing label)
    inline static std::array<std::atomic<std::uint64_t>,3> alt_newest_why_{}; // v1196: no b1 bound / own view of another buffer, b1 unknown / no own view, b1 unknown
    enum ViewUse : unsigned {use_held_mask,use_rig_target,use_rig_motion,use_place,use_fix,use_camera_only,use_near,use_count};
    inline static std::array<std::array<std::atomic<std::uint64_t>,use_count>,view_sources> alt_view_use_{};
    static void view_use(ViewUse u) noexcept {alt_view_use_[tl_view_src_][u].fetch_add(1,std::memory_order_relaxed);}
    // v1101: the placement gate (the knob build/no-weapon-draw-place sets weapon_mode 0; object-motion-mode 0 is diagnostic only).
    static bool weapon_draw_on(int weapon_mode,int mode) noexcept {return weapon_mode>=1 && mode>=1;}
    // v1140 (user, 2026-11-10: held props lag and wobble; the v1132 headset status had weapon_mode 0 and held_draw_placed [0,0]): the held-prop
    // exact draw (v1067-v1074) rides this placement, which v1019 made opt-in for weapons, so it never ran on a default install. A held thing
    // is now placed whenever the publisher placed one this render (held_placing_); weapons stay opt-in. build/no-held-draw-place turns it off.
    static bool held_wanted() noexcept {return installed_ && mode_.load(std::memory_order_relaxed)>=1;}
    static void set_held_placing(bool on) noexcept {held_placing_.store(on,std::memory_order_relaxed);}
    static int placing_mode(int weapon_mode,bool held) noexcept {return weapon_mode>=1 || held?1:0;}
    // v1322: a draw of a pass whose view is not an eye view (a shadow map: v1238's held shadow placement). Performance mode never notes its
    // one-view render as an eye view (eye_views_ are the paired eyes), so there every pass has pass_eye < 0; a draw named by content
    // (have_content: this render's receipt) is the eye render's and belongs to the one-view placement, which also hands the rig target its
    // placed rows. (v1320 made placing_mode() 1 by default, and from then on this block took every held draw of the eye render: the rig
    // target kept the engine's pose and the rebuilt eye drew the weapon there - sims v1321: held_target_rows [0, 48574], one-view placed 0.)
    static bool other_view_pass(bool alt,bool have_content,int pass,int pass_eye,std::uintptr_t pass_view) noexcept {
        return pass>=0 && pass_eye<0 && pass_view && !(alt && have_content);
    }
    static int placing_mode() noexcept {return placing_mode(weapon_mode_.load(std::memory_order_relaxed),held_placing_.load(std::memory_order_relaxed));}
    // v1101: the render pass a draw hook runs in. `view` is the pass job's view (item+0x70, src/render_pass_map.hpp): one of the eye
    // views for every pass that renders that eye (the exact eye, no cache certificate), a light/other view for a pass that does not.
    struct DrawPass {int pass{-1};std::uintptr_t view{0};std::uint64_t job{0};bool secondary{false};}; // v1199: job = RenderPassMap::current_job(); v1259: a secondary pass's job
    // v1259 (user, v1257 headset: a held prop "sits at a different position in one eye the whole time the Timepiece is open"; status: placed in eye 0
    // 7599 times, eye 1 69, no refusal stage for eye 1): the eye-1 lens pass runs inside eye 1's Begin on eye 1's view object, so its per-view writes
    // were classified, its draws processed and the borrowed object (holding the lens camera) snapshotted as eye 1's view of the render, and eye 1's
    // draws were then read through the lens camera and matched no held frame. While a secondary pass borrows a view (dxgi_probe lens_pass, until
    // its replay re-created the eye): that view is never snapshotted, its jobs' per-view writes classify nothing, and its draws are left as the
    // engine made them. Counts: [draws left, per-view writes not classified, eye snapshots skipped].
    static void note_borrowed_view(std::uintptr_t view,unsigned pass_eye=0) noexcept {borrowed_eye_.store(pass_eye<2?pass_eye:2u,std::memory_order_relaxed);borrowed_view_.store(view,std::memory_order_release);}
    static std::array<std::uint64_t,3> secondary_counts() noexcept {return {secondary_draws_.load(),secondary_writes_.load(),borrowed_skips_.load()};}
    // v1265 certificate: lens draws left with the engine's rows per lens pass eye [eye0, eye1, centre]; a digest of an eye's view records (frames
    // and view-projections) to prove a lens pass left the borrowed eye's records as they were.
    static std::array<std::uint64_t,3> secondary_draws_by_eye() noexcept {return {secondary_eye_draws_[0].load(),secondary_eye_draws_[1].load(),secondary_eye_draws_[2].load()};}
    static std::uint64_t records_digest(unsigned eye) noexcept {
        std::lock_guard<std::mutex> lock(views_mutex_);std::uint64_t h=1469598103934665603ull;
        const auto mix=[&](const void* p,std::size_t n) {const auto* b=static_cast<const unsigned char*>(p);for(std::size_t i=0;i<n;++i) h=(h^b[i])*1099511628211ull;};
        for(const auto& r:eye_records_[eye&1u]) if(r.valid) {mix(&r.frame,4);mix(r.m[2],64);}
        return h;
    }
    using PassSource=DrawPass(*)() noexcept;
    static void set_pass_source(PassSource source) noexcept {pass_source_.store(source,std::memory_order_relaxed);}
    static void set_pass_name(const char* (*name)(unsigned)) noexcept {pass_name_.store(name,std::memory_order_relaxed);} // status: pass id -> ARK_RENDERPASS_* name
    // Per hand the draws that reached the weapon placement and those it placed, by pass; the reason of every rejection stage.
    static std::string weapon_status_json(); // {"published":[l,r],"placed":[l,r],"skip":[{},{}],"passes":[{"id","name","near","matched","placed","left","right"}]}
    static bool weapon_probe() noexcept {return weapon_probe_on_.load(std::memory_order_relaxed);}
    static void probe_line(const char* text) noexcept {
        std::lock_guard<std::mutex> lock(probe_mutex_);
        if(probe_text_.size()<=(24u<<20)) probe_text_.append(text);
    }
    static void disable() noexcept {
        mode_=-1;disabled_=true;
        for(unsigned i=0;i<target_count_;++i) MH_DisableHook(targets_[i]);
        Sleep(50); // the hook bodies are microseconds long
    }
private:
    enum Counter:unsigned {layout_draws,motion,no_shadow,untagged,no_rows,guard_fail,fixed_l,fixed_r,pool_fail,shadow_writes,oversize,
        view_writes,view_vp,view_v,view_none,learned_cb2,learned_view,engine_sum_l,engine_sum_r,out_sum_l,out_sum_r,engine_big_l,
        engine_big_r,out_big_l,out_big_r,corrected_l,corrected_r,camera_l,camera_r,
        weapon_ticks,weapon_stage,weapon_stage1,weapon_stage2,weapon_stage3,weapon_stage4,weapon_stage5,weapon_stage6,weapon_stage7,weapon_stage8,
        weapon_stage9, // v1017: one counter per weapon_draw::Stage (placed_pass was landing in weapon_eye0)
        weapon_eye0,weapon_eye1,weapon_label_wrong,weapon_engine_sum_l,weapon_engine_sum_r,
        weapon_out_sum_l,weapon_out_sum_r,weapon_probe_lines,weapon_near,weapon_placed_current_only, // v931/v1101/v1103
        own_b1_agree,own_b1_disagree,own_b1_unknown,latest_b1_agree,latest_b1_disagree,latest_b1_unknown,b1_retagged,b1_lost, // v950
        ticks,kind_l,kind_r=kind_l+PrevMvpTable::kinds,near_l=kind_r+PrevMvpTable::kinds,
        near_r=near_l+PrevMvpTable::kinds,counters=near_r+PrevMvpTable::kinds};
    static_assert(weapon_eye0==weapon_stage+weapon_draw::stages,"one weapon counter per weapon_draw::Stage");
    // b2 of shaders with previous rows (shadowed); b1 of any draw (per-view candidates: the mesh shaders' own b1 is an
    // 800-byte buffer they do not read and the game never rewrites; the VP-carrying per-view constants are b1 of other
    // shaders); a candidate that never matches an eye view in 16 writes is ignored.
    enum Learn:unsigned {cb2_kind=1,view_kind=2,ignored_kind=3};
    static constexpr unsigned matched=1u<<30; // misses of a candidate that matched once: never ignored
    using LayoutFn=std::uint64_t(WINAPI*)(void*);
    using StatsFn=void(WINAPI*)(std::uint64_t*);
    using MirrorFn=std::uint64_t(WINAPI*)(void*);   // 2026-11-28: the proxy's D2vrVertexShaderMirror (vs_layouts.hpp mirror_rows)
    using Map=HRESULT(STDMETHODCALLTYPE*)(ID3D11DeviceContext*,ID3D11Resource*,UINT,D3D11_MAP,UINT,D3D11_MAPPED_SUBRESOURCE*);
    using Unmap=void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*,ID3D11Resource*,UINT);
    using Update=void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*,ID3D11Resource*,UINT,const D3D11_BOX*,const void*,UINT,UINT);
    using Update1=void(STDMETHODCALLTYPE*)(ID3D11DeviceContext1*,ID3D11Resource*,UINT,const D3D11_BOX*,const void*,UINT,UINT,UINT);
    using SetVs=void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*,ID3D11VertexShader*,ID3D11ClassInstance* const*,UINT);
    using SetCb=void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*,UINT,UINT,ID3D11Buffer* const*);
    using SetCb1=void(STDMETHODCALLTYPE*)(ID3D11DeviceContext1*,UINT,UINT,ID3D11Buffer* const*,const UINT*,const UINT*);
    // Inverse last rows of the eye's VP (both storage orders), its z row, and the view correction for unproven draws.
    struct View {std::uint32_t frame{};unsigned eye{};float inv[2][4]{};float z[4]{};float corr[16]{},camera[16]{};bool corr_ok{},camera_ok{};float vp[16]{}; // v1183: vp (held mask)
        std::uint32_t prev_frame{};bool has_prev{},receipt{};std::uint64_t display{~0ull};}; // v1206: from the render's receipt (alternate)
    struct EyeView {std::uint32_t frame{};bool valid{};float m[4][16]{};float inv[2][4]{}; // view, view^T, VP, VP^T
        bool receipt{},has_prev{};std::uint32_t prev_frame{},phase{};std::uint64_t display{~0ull};float prev_vp[16]{},jitter[2]{};}; // v1206: alternate receipt record
    static BufferViews<View> buffer_views_; // v1193: per b1 buffer, its last classified view
    struct Shadow {const void* buffer{};UINT size{};unsigned epoch{};float data[max_floats]{};};   // epoch: 2026-11-28 (epoch_)
    struct ContextState { // a context is used by one thread at a time: no locks
        unsigned type{}; // 0 deferred, 1 immediate: whose original methods this context takes
        void* vs{};std::uint64_t layout{};ID3D11Buffer* cb[2]{}; // the bound vertex shader, its rows, b1 and b2 as the game bound them
        std::uint64_t mirror{};   // 2026-11-28: the bound vertex shader's model rows and mirrored-model sign (0: unknown)
        unsigned vs_epoch{},cb_epoch[2]{},view_epoch{};   // 2026-11-28: the hook epoch the vs, b1/b2 and view were tracked in (epoch_)
        ID3D11Buffer* pool{};bool pool_failed{};
        View view{};bool view_valid{};std::uint32_t view_frame{~0u}; // the last per-view write recorded here, and the newest frame then
        const void* view_buffer{}; // v1194: the buffer that write went to (the context's own record-time snapshot of that b1)
        std::uint64_t view_job{};  // v1199: the pass job (command list) that write was recorded in (RenderPassMap::current_job, 0 outside one)
        // v1158: 256 slots (was 64, direct-mapped: two live cb2 buffers on one slot evict each other, the draw then counts no_shadow)
        std::array<Shadow,256> shadows{};
        Shadow& shadow(const void* b) noexcept {return shadows[(reinterpret_cast<std::uintptr_t>(b)>>4)*0x9e3779b97f4a7c15ull>>56];}
    };
    struct Latest {std::atomic<std::uint32_t> seq{};View view{};}; // an eye's newest classified view (seqlock: odd while written)
    struct B1Seen {std::atomic<const void*> buffer{};std::atomic<std::uint64_t> n[3]{};}; // v950 diagnostics: draws by own-context tag L/R, fallback
    struct Learned {std::atomic<const void*> buffer{};std::atomic<unsigned> kind{},misses{};};
    struct Pending {ID3D11DeviceContext* context{};ID3D11Resource* resource{};void* data{};Learned* entry{};};
    static constexpr unsigned context_slots=64,learned_slots=1u<<14;

    inline static PrevMvpTable table_;
    inline static PrevMvpTable placed_; // v1218: placed draws, engine rows -> submitted rows (PrevMvpTable::placed_previous)
    inline static std::array<std::atomic<std::uint64_t>,2> placed_prev_{}; // v1218 paired: previous rows [proven submitted, camera-only]
    // v1218 A/B without a second build: per mode (0 paired, 1 alternate) the v1216 predicted previous vs the proven submitted one, at the model
    // origin in milli-NDC (~px at a 2000 px wide eye): [sum, draws, max]. The predicted previous is no longer bound when the chain proves.
    inline static std::array<std::array<std::atomic<std::uint64_t>,3>,2> placed_resid_{};
    static void note_resid(unsigned mode,const float* proven,const float* predicted) noexcept {
        const double d=origin_motion(proven,predicted);if(!(d<1e6)) return;
        const auto v=static_cast<std::uint64_t>(d*1000.0); // micro-NDC
        placed_resid_[mode][0].fetch_add(v,std::memory_order_relaxed);placed_resid_[mode][1].fetch_add(1,std::memory_order_relaxed);
        for(auto m=placed_resid_[mode][2].load(std::memory_order_relaxed);v>m && !placed_resid_[mode][2].compare_exchange_weak(m,v);) {}
    }
    // v1223: a placed draw's identity for its rigid local transform (weapon_draw::RigidLocal): its vertex shader and cb2 size
    // ponytail: two parts of one held thing with the same shader and size are told apart only by L (nearest within 12 cm); add the index range if that ever mixes them
    static std::uint64_t draw_key(const ContextState& s,const Shadow& sh) noexcept {return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(s.vs))^(std::uint64_t{sh.size}<<48);}
    static std::string resid_json(unsigned mode) {
        const auto n=placed_resid_[mode][1].load();
        return "{\"draws\":"+std::to_string(n)+",\"mean_mndc\":"+std::to_string(n?placed_resid_[mode][0].load()/1000.0/static_cast<double>(n):0.)
            +",\"max_mndc\":"+std::to_string(placed_resid_[mode][2].load()/1000.0)+'}';
    }
    inline static std::array<std::atomic<ID3D11DeviceContext*>,context_slots> context_keys_{};
    inline static std::array<std::atomic<ContextState*>,context_slots> context_states_{};
    static std::array<Learned,learned_slots> learned_;
    static std::array<Latest,2> latest_; // v950: per eye (was one, the newest anywhere)
    inline static std::atomic<unsigned> latest_eye_{}; // the eye classified last at the newest frame: the old fallback
    inline static std::array<std::array<std::atomic<const void*>,2>,2> taa_b1_{}; // v950: per eye, the CS b1 its native TAA binds
    inline static std::atomic<bool> b1_eye_on_{true}; // build/no-object-motion-b1-eye: the old tag
    static std::array<B1Seen,8> b1_seen_;
    inline static std::atomic<std::uint32_t> newest_frame_{};
    inline static std::mutex views_mutex_;
    inline static std::array<std::atomic<std::uintptr_t>,2> eye_views_{};
    inline static std::uint32_t alt_snapped_frame_{~0u}; // v1153: under views_mutex_
    inline static std::uint32_t alt_retry_frame_{~0u};inline static unsigned alt_retries_{}; // v1160: under views_mutex_
    inline static std::atomic<std::uint64_t> alt_resnapped_{};
    inline static std::array<std::atomic<std::uint64_t>,17> oversize_kb_{}; // v1158: oversize cb2 writes by size in KB (16 = 16 KB or more)
    inline static std::atomic<std::uintptr_t> alt_view_{};inline static std::atomic<AlternateEye> alt_eye_{}; // v1151
    inline static std::array<std::atomic<std::uint64_t>,PrevMvpTable::kinds> alt_kinds_{};inline static std::atomic<std::uint64_t> alt_camera_{},alt_untagged_{},alt_rig_{},alt_rig_own_{};
    static std::array<std::array<EyeView,4>,2> eye_records_;
    inline static std::array<std::atomic<std::uint32_t>,2> newest_eye_frame_{}; // the frame of that eye's newest recorded view (lock-free for the draw hooks)
    inline static std::array<std::array<std::atomic<float>,4>,2> eye_z_{};       // that view's VP z row (0,0,0,near), for a layout without a z row
    inline static std::atomic<unsigned> vp_at_{~0u}; // float index of the VP in the per-view constants, as last matched
    inline static std::array<std::atomic<std::uint64_t>,counters> stats_{};
    inline static std::array<std::array<std::atomic<std::uint32_t>,64>,2> unmatched_size_{}; // per eye: unmatched draws by cb2 float4s
    inline static thread_local std::array<std::uint64_t,counters> local_{};
    inline static thread_local unsigned local_n_{};
    static thread_local std::array<Pending,4> pending_;
    inline static thread_local unsigned pending_next_{};
    inline static thread_local ID3D11DeviceContext* tl_context_{};
    inline static thread_local ContextState* tl_state_{};
    inline static std::atomic<int> mode_{-1}; // -1 until installed: note_eye_view runs from the first eye setup either way
    // v930: held weapons placed at the draw (weapon_draw_place.hpp). 1 on (default), 0 off (build/no-weapon-draw-place); the probe
    // (build/weapon-draw-probe) logs the model matrices of near draws and the published placements to artifacts/weapon-draw-probe.csv.
    inline static std::atomic<int> weapon_mode_{1};
    inline static std::atomic<bool> held_placing_{};   // v1140: the newest render published a held prop for placement
    inline static std::atomic<bool> weapon_probe_on_{};
    // v1101: the draw's render pass (src/render_pass_map.hpp). No pass map installed: the v931 certificate path runs unchanged.
    inline static std::atomic<PassSource> pass_source_{};
    inline static std::atomic<std::uintptr_t> borrowed_view_{};inline static std::atomic<std::uint64_t> secondary_draws_{},secondary_writes_{},borrowed_skips_{}; // v1259
    inline static std::atomic<unsigned> borrowed_eye_{};inline static std::array<std::atomic<std::uint64_t>,3> secondary_eye_draws_{}; // v1265
    static bool secondary_job() noexcept {const auto source=pass_source_.load(std::memory_order_relaxed);return source && source().secondary;}
    inline static std::atomic<const char* (*)(unsigned)> pass_name_{};
    // Status: draws that reached the weapon placement ("near": a held weapon's part is at most near_w deep) and the ones placed, by pass
    // (index render_pass_count = a draw outside any pass), and per hand. Skipped = near - placed; the stage counters say why.
    inline static constexpr unsigned pass_slots=65;
    inline static std::array<std::atomic<std::uint64_t>,pass_slots> weapon_pass_near_{},weapon_pass_matched_{},weapon_pass_placed_{};
    inline static std::array<std::array<std::atomic<std::uint64_t>,pass_slots>,2> weapon_pass_side_{};
    // v1226: per pass and eye, placed draws [current-only, previous proven, previous predicted (not proven)]; why not proven (PrevMvpTable kind, 6 = no submitted record)
    inline static std::array<std::array<std::array<std::atomic<std::uint64_t>,3>,2>,pass_slots> weapon_pass_prev_{};
    inline static std::array<std::array<std::atomic<std::uint64_t>,2>,pass_slots> weapon_pass_near_unplaced_{}; // v1237: [same axes, other]
    inline static std::array<std::atomic<std::uint64_t>,4> placed_view_frame_{}; // v1237: placed draws whose view frame [is, is not] the publish's; v1243: [same, +1, -1, other]
    inline static std::array<std::atomic<std::uint64_t>,4> shadow_place_{}; // v1238: held-shadow draws [not a held thing's, placed, near a held thing unplaced, VP unreadable]
    inline static std::array<std::atomic<std::uint64_t>,2> mark_only_draws_{}; // 2026-12-05: draws of a mark-only side [marked held, not marked (no paired mask, rig, body)]
public:
    inline static std::atomic<bool> held_shadow_place{true}; // v1238: build/no-held-shadow-place
private:
    inline static std::array<std::atomic<std::uint64_t>,7> placed_fail_{};
    inline static std::array<std::atomic<std::uint64_t>,2> weapon_placed_side_{},weapon_alt_side_{};   // alt (v1072): placed from the previous read F
    inline static std::array<std::array<std::atomic<std::uint64_t>,weapon_draw::stages>,2> weapon_skip_side_{}; // per hand by rejection stage
    struct ViewsEntry {std::atomic<std::uint32_t> ready{};std::uint32_t previous0{},previous1{};weapon_draw::Views views{};std::uint64_t ver{};};   // v1366: ver = record_versions at build
    static std::array<ViewsEntry,8> views_cache_;
    inline static std::mutex views_cache_mutex_;
    inline static std::mutex probe_mutex_;
    inline static std::string probe_text_;
    inline static std::array<std::uint32_t,2> probe_frame_{~0u,~0u};inline static std::array<unsigned,2> probe_in_frame_{};
    inline static std::array<void*,32> targets_{};inline static unsigned target_count_{};
    inline static std::array<Map,2> map_{};inline static std::array<Unmap,2> unmap_{};inline static std::array<Update,2> update_{};
    inline static std::array<Update1,2> update1_{};inline static std::array<SetVs,2> set_vs_{};
    inline static std::array<SetCb,2> set_cb_{};inline static std::array<SetCb1,2> set_cb1_{};
    inline static LayoutFn layout_{};inline static StatsFn proxy_stats_{};inline static MirrorFn mirror_fn_{};
    inline static std::atomic<unsigned> epoch_{1};inline static bool disabled_{};inline static std::atomic<std::uint64_t> reenables_{};   // 2026-11-28 (install)
    inline static Read read_{};inline static std::filesystem::path output_,knobs_;
    inline static bool installed_{},tried_{};
    inline static std::uint64_t poll_frames_{},last_poll_qpc_{},last_poll_ticks_{};

    static bool on() noexcept {
        return mode_.load(std::memory_order_relaxed)>=0 && ((eye_views_[0].load(std::memory_order_relaxed) && eye_views_[1].load(std::memory_order_relaxed)) ||
            alt_view_.load(std::memory_order_relaxed));
    }
    static void count(Counter c,std::uint64_t n=1) noexcept {local_[c]+=n;if(!(++local_n_&255)) flush();}
    static void flush() noexcept {for(unsigned i=0;i<counters;++i) if(local_[i]) {stats_[i].fetch_add(local_[i],std::memory_order_relaxed);local_[i]=0;}}
    template<class Fn> static bool hook(void* target,Fn replacement,Fn& original) noexcept {
        if(target_count_>=targets_.size() || MH_CreateHook(target,reinterpret_cast<void*>(replacement),reinterpret_cast<void**>(&original))!=MH_OK) return false;
        if(MH_EnableHook(target)!=MH_OK) {MH_RemoveHook(target);original=nullptr;return false;}
        targets_[target_count_++]=target;return true;
    }
    // The deferred context's method, and the immediate context's when it is another function (else the hook is shared).
    template<class T> struct same {using type=T;}; // the hooks' type comes from the originals
    template<class Fn> static bool hook2(void** deferred,void** immediate,unsigned slot,typename same<Fn>::type d,typename same<Fn>::type i,std::array<Fn,2>& original) noexcept {
        if(!hook(deferred[slot],d,original[0])) return false;
        if(immediate && immediate[slot]==deferred[slot]) original[1]=original[0];
        else if(immediate) hook(immediate[slot],i,original[1]);
        return true;
    }

    static ContextState* state(ID3D11DeviceContext* c) noexcept {
        if(tl_context_==c) return tl_state_;
        const auto h=static_cast<unsigned>((reinterpret_cast<std::uintptr_t>(c)>>4)*0x9e3779b97f4a7c15ull>>58);
        for(unsigned i=0;i<context_slots;++i) {
            const unsigned at=(h+i)&(context_slots-1);
            ID3D11DeviceContext* key=context_keys_[at].load(std::memory_order_acquire);
            if(!key && context_keys_[at].compare_exchange_strong(key,c,std::memory_order_acq_rel)) {
                auto* s=new(std::nothrow) ContextState{};
                if(s) s->type=c->GetType()==D3D11_DEVICE_CONTEXT_IMMEDIATE?1u:0u;
                context_states_[at].store(s,std::memory_order_release);key=c;
            }
            if(key!=c) continue;
            ContextState* s=context_states_[at].load(std::memory_order_acquire);
            if(s) {tl_context_=c;tl_state_=s;}
            return s;
        }
        return nullptr;
    }
    // Buffers seen at draws of shaders with previous rows: b2 (per-instance rows, shadowed) and b1 (per-view, classified).
    static unsigned learned_hash(const void* b) noexcept {return static_cast<unsigned>((reinterpret_cast<std::uintptr_t>(b)>>4)*0x9e3779b97f4a7c15ull>>50);}
    static Learned* learned(const void* b) noexcept {
        const unsigned h=learned_hash(b);
        for(unsigned i=0;i<32;++i) {
            auto& e=learned_[(h+i)&(learned_slots-1)];const void* key=e.buffer.load(std::memory_order_acquire);
            if(key==b) return &e;
            if(!key) return nullptr;
        }
        return nullptr;
    }
    static Learned* shadowed(const void* b) noexcept { // a learned buffer whose writes are kept
        Learned* e=learned(b);
        return e && e->kind.load(std::memory_order_relaxed)!=ignored_kind?e:nullptr;
    }
    static void learn(const void* b,unsigned kind) noexcept {
        const unsigned h=learned_hash(b);
        for(unsigned i=0;i<32;++i) {
            auto& e=learned_[(h+i)&(learned_slots-1)];const void* key=e.buffer.load(std::memory_order_acquire);
            if(!key && e.buffer.compare_exchange_strong(key,b,std::memory_order_acq_rel)) key=b;
            if(key!=b) continue;
            if(e.kind.exchange(kind,std::memory_order_relaxed)!=kind) {e.misses.store(0,std::memory_order_relaxed);count(kind==cb2_kind?learned_cb2:learned_view);}
            return;
        }
    }

    // v1183 held mask: the engine frames (render model +0x1860, 15 floats as weapon_draw::model_of reads them) of what the hands hold now
    // (weapons, dual-wield copies, held props), published at each one-view render's eye begin with the previous publish kept (the engine
    // composes some per-instance constants from the previous read, weapon_draw_place.hpp v1072), and a reach per frame (0.8 m weapons:
    // their parts sit at offsets with the same orientation; 0.5 m held things). Matched like the placement does: the draw's model rows
    // (inverse(VP) * rows) have the frame's orientation within Place::axes_tol and its origin within the reach.
public:
    struct HeldFrames {std::array<weapon_draw::Mat,24> f{};std::array<double,24> reach{};unsigned n{};};   // v1279: + the weapons' bound parts
    inline static std::atomic<bool> held_mask{false};
    // v1284 (plan B1/B3): the newest and the previous publish in one lock-free snapshot, with match spheres over both (a draw outside every sphere
    // is not held: no inverse, no lock). The publisher builds the next snapshot from the current one.
    static void publish_held_frames(const HeldFrames& now) noexcept {
        held_.update([&](const HeldSnap& old,HeldSnap& next) {
            next.g[1]=old.g[0];next.g[0]=now;next.nsph=0;
            for(const auto& g:next.g) for(unsigned i=0;i<g.n;++i) weapon_draw::add_sphere(next.sph,next.nsph,g.f[i],g.reach[i]+.05);
        });
    }
    static std::uint64_t held_matches() noexcept {return held_matches_.load(std::memory_order_relaxed);}
private:
    struct HeldSnap {std::array<HeldFrames,2> g{};std::array<weapon_draw::Sphere,12> sph{};unsigned nsph{};};
    static weapon_draw::Snap<HeldSnap> held_;inline static std::atomic<std::uint64_t> held_matches_{};
    static bool held_match(const View& view,const float* cur) noexcept {return held_match(view.vp,cur);}
    static bool held_match(const float* view_vp,const float* cur) noexcept {
        weapon_draw::Mat vp{};for(int i=0;i<16;++i) vp[static_cast<std::size_t>(i)]=view_vp[i];
        const double tol=weapon_draw::Place::axes_tol.load(std::memory_order_relaxed);
        const bool cull=weapon_draw::Place::cull.load(std::memory_order_relaxed);
        const bool held=held_.read([&](const HeldSnap& h) {
            if(!h.g[0].n && !h.g[1].n) return false;   // nothing held: v1283 inverted the VP and found nothing
            if(cull && !weapon_draw::in_any(h.sph,h.nsph,vp,cur)) return false;   // v1284 (B1)
            weapon_draw::Mat inv{};if(!weapon_draw::inverse_cached(vp,inv)) return false;   // v1284 (B2)
            const auto rows=weapon_draw::Place::model_rows(inv.data(),cur);
            for(const auto& g:h.g) for(unsigned i=0;i<g.n;++i)
                if(weapon_draw::Place::same_orientation(rows,g.f[i],tol) && weapon_draw::Place::origin_distance(rows,g.f[i])<=g.reach[i]) return true;
            return false;
        });
        if(held) held_matches_.fetch_add(1,std::memory_order_relaxed);
        return held;   // v1320: v1305's held_miss probe ran for EVERY rejected near draw (past the v1284 cull/inverse early-outs) - removed
    }
    // v1284 (plan B3): the rig target book's answers per draw thread, refreshed only when the book changed (a Setup), not under its lock per draw
    struct LatestOf {unsigned gen{};bool ok[2]{};rig_target::M4 e[2]{};float vp[2][16]{};};
    static const LatestOf& latest_of_cached() noexcept {
        thread_local LatestOf c{};const unsigned g=rig_target::book().generation();
        if(c.gen!=g) {for(unsigned h=0;h<2;++h) c.ok[h]=rig_target::book().latest_of(h,c.e[h],c.vp[h]);c.gen=g;}
        return c;
    }
    static bool find_prev_cached(const float* vp,rig_target::M4& prev) noexcept {
        struct P {unsigned gen{};float vp[16]{};bool ok{};rig_target::M4 prev{};};
        thread_local P c{};const unsigned g=rig_target::book().generation();
        if(c.gen!=g || std::memcmp(c.vp,vp,64)) {c.ok=rig_target::book().find_prev(vp,c.prev);std::memcpy(c.vp,vp,64);c.gen=g;}
        if(c.ok) prev=c.prev;
        return c.ok;
    }
    // v1190: the draw's retargeted rows (prepare) and their binding for RigMask's target replay (same thread, right after the engine's draw)
    // v1199: per hypothesis slice h (rig_mask.hpp): the drawn rows retargeted with E of eye h's latest Setup
    inline static thread_local float tl_target_rows_[2][16]{};inline static thread_local ContextState* tl_target_s_{};inline static thread_local const Shadow* tl_target_sh_{};
    // The rig target's two hypotheses for this draw's drawn rows (the engine's, or the placed ones). `view`: the draw's certain view, if any,
    // only to check the hypothesis of its eye against it (status hypothesis_check). Both slices retargeted: certain for the target.
    inline static thread_local bool tl_target_placed_{}; // v1295: tl_target_rows_ are a placement's rows (status held_target_rows)
    static void target_dual(ContextState& s,const Shadow* sh,const float* rows,const View* view,bool counted=true,bool placed=false) noexcept {
        tl_target_placed_=placed;
        bool ok[2]{};
        const LatestOf& latest=latest_of_cached();   // v1284 (B3)
        for(unsigned h=0;h<2;++h) {
            ok[h]=latest.ok[h];
            if(ok[h]) rig_target::apply(latest.e[h],rows,tl_target_rows_[h]);
            if(counted && ok[h] && view && view->eye==h) alt_hyp_[std::memcmp(latest.vp[h],view->vp,64)?1:0].fetch_add(1,std::memory_order_relaxed);
        }
        tl_target_s_=&s;tl_target_sh_=sh;RigMask::mark_target(ok[0],ok[1]);if(counted) certainty(cert_rig_target,ok[0] && ok[1]);
    }
public:
    static bool target_bind(ID3D11DeviceContext* c,unsigned slice) noexcept {
        ContextState* s=tl_target_s_;const Shadow* sh=tl_target_sh_;
        if(!s || !sh || sh->buffer!=s->cb[1] || slice>1) return false;
        if(slice==0 && RigMask::draw_is_held()) alt_held_target_rows_[tl_target_placed_?0:1].fetch_add(1,std::memory_order_relaxed); // v1295
        return bind_pool(c,*s,*sh,tl_target_rows_[slice],nullptr); // previous rows as the engine wrote them (a depth-only replay never reads them)
    }
    static void target_restore(ID3D11DeviceContext* c) noexcept { // the engine's per-instance buffer again (DrawScope restores it too)
        ContextState* s=tl_target_s_;if(!s) return;
        if(const auto observe=wide_direct_cb_observer.load(std::memory_order_relaxed)) observe(c,2,1,&s->cb[1]);
        set_cb_[s->type](c,2,1,&s->cb[1]);tl_target_s_=nullptr;tl_target_sh_=nullptr;
    }
private:
    // Eye views: snapshots of view (+0x7450) and view-projection (+0x7510) at engine frame +0x77B4.
    static void snapshot(unsigned eye,std::uintptr_t view) noexcept {
        if(!read_) return;
        if(view && view==borrowed_view_.load(std::memory_order_acquire)) {borrowed_skips_.fetch_add(1,std::memory_order_relaxed);return;} // v1259: it holds the lens camera
        EyeView v{};
        if(!read_(view+0x77b4,&v.frame,4) || !read_(view+0x7450,v.m[0],64) || !read_(view+0x7510,v.m[2],64) || !complete_record(v)) return;
        store(eye,v);
    }
    static bool complete_record(EyeView& v) noexcept { // transposes and inverse rows from m[0] (view) and m[2] (VP)
        for(int r=0;r<4;++r) for(int c=0;c<4;++c) {v.m[1][c*4+r]=v.m[0][r*4+c];v.m[3][c*4+r]=v.m[2][r*4+c];}
        if(!inverse_last_row(v.m[2],false,v.inv[0]) || !inverse_last_row(v.m[2],true,v.inv[1])) return false;
        return v.valid=true;
    }
    // v1364 diagnostics (diagnostics on): every new eye record and every rewrite of a frame's record with other matrices, for artifacts/eye-records.csv:
    // tick us, eye, frame, what took the snapshot (1 Setup entry, 2 classify, 3 record_view, 0 other), new/rewrite, thread, camera pitch/yaw (VP w row),
    // and for a rewrite the old record's pitch/yaw.
    inline static thread_local int tl_snap_src_{0};
    inline static std::mutex rec_log_m_;inline static std::string rec_log_;inline static unsigned rec_log_n_{};
    static void note_record(unsigned eye,const EyeView& v,const EyeView* old) noexcept {
        if(!weapon_perf::enabled()) return;
        const auto look=[](const float* vp,double& pitch,double& yaw) {const double x=vp[12],y=vp[13],z=vp[14],n=std::sqrt(x*x+y*y+z*z);
            if(!(n>1e-9)) {pitch=yaw=-999;return;}pitch=std::asin(std::clamp(z/n,-1.,1.))*57.29577951308232;yaw=std::atan2(y,x)*57.29577951308232;};
        double p{},y{},op{-999},oy{-999};look(v.m[2],p,y);if(old) look(old->m[2],op,oy);
        char line[200];
        std::snprintf(line,sizeof line,"%lld,%u,%u,%d,%c,%lu,%.3f,%.3f,%.3f,%.3f\n",static_cast<long long>(weapon_draw::Place::now_us()),eye,v.frame,tl_snap_src_,old?'r':'n',
            static_cast<unsigned long>(GetCurrentThreadId()),p,y,op,oy);
        std::lock_guard<std::mutex> lock(rec_log_m_);
        if(rec_log_n_>=40000u) return;
        ++rec_log_n_;rec_log_+=line;
    }
    static void store(unsigned eye,const EyeView& v) noexcept { // under views_mutex_
        auto& ring=eye_records_[eye];auto* slot=&ring[0];
        // 2026-11-28: the engine's frame stamp starts again with a level (DOTO sim: 19267 in the menu, 417 in the level). The ring replaces its
        // lowest frame, so the old level's records kept three of the four slots and a frame's records never met its neighbours': cleared.
        if(newest_eye_frame_[eye].load(std::memory_order_relaxed)>v.frame+1000u) {for(auto& o:ring) o.valid=false;newest_eye_frame_[eye].store(0,std::memory_order_release);frame_resets_.fetch_add(1,std::memory_order_relaxed);}
        for(auto& old:ring) {if(old.valid && old.frame==v.frame) {if(old.receipt && !v.receipt) return; slot=&old;break;} if(!old.valid || old.frame<slot->frame) slot=&old;}
        {const bool same_frame=slot->valid && slot->frame==v.frame,changed=!same_frame || !near16(slot->m[2],v.m[2]);
         if(changed) rec_ver_[v.frame&7].fetch_add(1,std::memory_order_acq_rel);   // v1366: cached Views of this frame are rebuilt (cached_views)
         if(weapon_perf::enabled()) {   // v1364 diagnostics
            if(same_frame) {if(changed) {const EyeView old=*slot;note_record(eye,v,&old);}}
            else note_record(eye,v,nullptr);
         }}
        *slot=v;records_gen_.fetch_add(1,std::memory_order_release); // v1200: the content candidates are rebuilt
        std::uint32_t newest=newest_eye_frame_[eye].load(std::memory_order_relaxed);
        if(v.frame>=newest) { // the draw hooks read these without the views lock
            newest_eye_frame_[eye].store(v.frame,std::memory_order_release);
            for(unsigned k=0;k<4;++k) eye_z_[eye][k].store(v.m[2][8+k],std::memory_order_relaxed);
        }
    }
    static bool near16(const float* a,const float* b) noexcept {
        for(int i=0;i<16;++i) if(!(std::abs(a[i]-b[i])<=1e-5f*(1.f+std::abs(b[i])))) return false;
        return true;
    }
    // A per-view constants write: the eye view and engine frame its matrices belong to (VP first: its jitter makes the
    // frame unique even with the head still). The VP's offset is remembered, so most writes compare one float4 block.
    static bool classify(const float* f,UINT size,View& out) noexcept {
        std::lock_guard<std::mutex> lock(views_mutex_);
        tl_snap_src_=2;for(unsigned eye=0;eye<2;++eye) if(const auto view=eye_views_[eye].load(std::memory_order_relaxed)) snapshot(eye,view);tl_snap_src_=0;
        // v1206: alternate records come only from receipts (note_alternate_render); a snapshot here could catch the view inside the next
        // Setup (its stamp still this frame's, matrices already seeded) and file that under this render
        int best_eye=-1,best_rank=-1;const EyeView* best=nullptr;UINT best_at=0;
        const auto scan=[&](UINT o,int first) {
            for(unsigned eye=0;eye<2;++eye) for(const auto& r:eye_records_[eye]) if(r.valid) for(int m=first;m<4;++m) {
                const int rank=m>=2?1:0;
                if(rank<best_rank || (rank==best_rank && best && r.frame<=best->frame) || !near16(f+o,r.m[m])) continue;
                best=&r;best_eye=static_cast<int>(eye);best_rank=rank;best_at=o;
            }
        };
        const UINT n=size/4,at=vp_at_.load(std::memory_order_relaxed);
        if(at<n && at+16<=n) scan(at,2);
        if(best_rank<1) {
            for(UINT o=0;o+16<=n;o+=4) scan(o,0);
            if(best_rank==1) vp_at_.store(best_at,std::memory_order_relaxed);
        }
        count(best_rank==1?view_vp:best_rank==0?view_v:view_none);
        if(!best) return false;
        fill_view(static_cast<unsigned>(best_eye),*best,out);
        return true;
    }
    // v1200: content identification (buffer_views.hpp rows_shear). Candidates: every recorded eye view (both eyes, ~4 renders each), rebuilt
    // per thread when a snapshot changes them (records_gen_). Each candidate carries its full View (fill_view) and its projection's x/y terms.
    struct Candidate {View view{};ProjectionXY p{};};
    inline static std::atomic<std::uint64_t> records_gen_{1};
    inline static thread_local std::uint64_t tl_cand_gen_{};static thread_local std::array<Candidate,8> tl_cand_;inline static thread_local int tl_cand_n_{};
    static void refresh_candidates() noexcept {
        const auto gen=records_gen_.load(std::memory_order_acquire);if(gen==tl_cand_gen_) return;
        std::lock_guard<std::mutex> lock(views_mutex_);tl_cand_n_=0;
        for(unsigned eye=0;eye<2;++eye) for(const auto& r:eye_records_[eye]) if(r.valid && tl_cand_n_<8) {
            // v1203: only the newest two renders of each eye (span 4: v1202 made any two renders within 3 differ; the 4-deep ring reached
            // renders 7 apart whose jitter can repeat: the v1202 cross-eye ties)
            unsigned newer=0;for(const auto& o:eye_records_[eye]) if(o.valid && o.frame>r.frame) ++newer;
            if(newer>=2) continue;
            Candidate& c=tl_cand_[static_cast<std::size_t>(tl_cand_n_)];c.p=projection_of(r.m[2]);if(!c.p.ok) continue;
            corrections(eye,r,c.view);++tl_cand_n_;
        }
        tl_cand_gen_=gen;
    }
    // Tolerances (knob build/alt-view-content-tol: "<fit> <ratio> <floor>"), outcome counters and score histograms (log10 decades -9..0).
    // v1203: fit 1e-5 (was 1e-4): a model skew of a jitter shear's size (1e-4..1e-3) could cancel the wrong render's shear; skewed models
    // go to the Gram test (previous rows) instead
    inline static std::atomic<double> content_fit_{1e-4},content_ratio_{4.0},content_floor_{2e-6};
    enum ContentOutcome : unsigned {content_certain,content_ambiguous,content_none_fit,content_other_pass,content_no_candidates,content_tie_same_eye,content_certain_gram,content_no_render,content_outcomes};
    inline static std::array<std::atomic<std::uint64_t>,content_outcomes> content_outcome_{};
    // v1212: the draw's engine frame (RigMask::frame_fn; the newest published record's when unknown)
    static std::uint32_t draw_frame() noexcept {const auto fn=RigMask::frame_fn.load(std::memory_order_relaxed);return fn?fn():newest_frame_.load(std::memory_order_relaxed);}
    // v1212 (v1211 stillprobe: ~37k rig and 81k world draws after the sim's last render, at a frozen newest record and 2120x2288+ viewports): a draw
    // recorded more than PrevMvpTable::gens engine frames after the newest published eye record belongs to no eye render being published (menu,
    // teardown, flat camera): no receipt, not an eye render -> not applicable (tl_content_why_ 5), never a fallback
    static bool no_render_published() noexcept {
        const auto fn=RigMask::frame_fn.load(std::memory_order_relaxed);if(!fn) return false;
        const std::uint32_t now=fn(),newest=newest_frame_.load(std::memory_order_relaxed);
        return newest && now>newest && now-newest>PrevMvpTable::gens;
    }
    static bool content_na() noexcept {return tl_content_why_==3 || tl_content_why_==5;} // another pass's view, or no eye render published
    inline static std::array<std::array<std::atomic<std::uint64_t>,11>,2> content_hist_{}; // [0] best, [1] second best
    inline static std::array<std::atomic<std::uint64_t>,2> content_tick_{}; // tick: picked the newest of its eye / an older one
    // v1201: content vs the v1199 same-job b1 view: agree, other eye, same eye and content's render newer, same eye and content's older
    inline static std::array<std::atomic<std::uint64_t>,4> content_vs_job_{};
    // v1202: the draws no candidate fits, named: by kind (0 rig, 1 near non-rig, 2 far with previous rows) x best-shear decade, and the
    // engine frames they occurred in (first, last) to tell a start-up burst from a steady class
    inline static thread_local unsigned tl_draw_kind_{};
    inline static thread_local bool tl_view_heuristic_{}; // v1205: the view current_view returned is the v1197 heuristic's, not content's
    // v1205: per render (engine frame), draws left with the engine's raw previous rows (other eye's) though they had previous rows
    inline static std::atomic<std::uint32_t> raw_frame_{~0u};inline static std::atomic<std::uint64_t> raw_now_{},raw_renders_{},raw_worst_{},raw_total_{};
    inline static std::atomic<std::uint32_t> raw_worst_frame_{};
    static void note_raw() noexcept {
        raw_total_.fetch_add(1,std::memory_order_relaxed);
        const auto f=newest_frame_.load(std::memory_order_relaxed);auto at=raw_frame_.load(std::memory_order_relaxed);
        if(f!=at && raw_frame_.compare_exchange_strong(at,f)) { // the previous render's tally is final
            const auto n=raw_now_.exchange(0,std::memory_order_relaxed);
            if(n>raw_threshold) raw_renders_.fetch_add(1,std::memory_order_relaxed);
            if(n>raw_worst_.load(std::memory_order_relaxed)) {raw_worst_.store(n,std::memory_order_relaxed);raw_worst_frame_.store(at,std::memory_order_relaxed);}
        }
        raw_now_.fetch_add(1,std::memory_order_relaxed);
    }
    static constexpr std::uint64_t raw_threshold=16;
    // v1206: per alternate render (keyed by its receipt's display number, as the probe prints it) the previous-row outcomes of its draws
    enum RenderCount : unsigned {rr_same,rr_own_last,rr_other_now,rr_other_last,rr_unproven,rr_miss,rr_camera_only,rr_raw,rr_uncertain,
        rr_own_d2,rr_own_d4,rr_own_dother,rr_rig_own,rr_rig_zero,rr_rig_palette_miss,rr_rig_zero_unnamed,rr_count};
    static_assert(static_cast<unsigned>(rr_miss)==static_cast<unsigned>(PrevMvpTable::miss),"render counts start with the table's kinds");
    static constexpr unsigned render_ring=64;
    struct RenderRow {std::atomic<std::uint64_t> display{~0ull};std::uint32_t frame{},prev_frame{},phase{};unsigned eye{};bool reset{},has_prev{},src_known{};
        float jitter[2]{},prev_jitter[2]{},src_jitter[2]{};std::array<std::atomic<std::uint32_t>,rr_count> n{};};
    static std::array<RenderRow,render_ring> render_rows_;
    inline static std::atomic<std::uint64_t> newest_display_{~0ull}; // uncertain draws are filed under the newest render (approximate)
    // v1207: the probe pins the renders it dumps (at its TAA dispatch the scene draws are often not processed yet): when the ring reuses a pinned
    // render's slot, its final row is kept as text (status "probed")
    inline static std::array<std::uint64_t,64> pinned_{};inline static std::array<std::string,64> pinned_json_{};inline static unsigned pinned_n_{};
    static void render_open(unsigned eye,const EyeView& v,const float* prev_jitter,const float* src_jitter,bool reset) noexcept { // under views_mutex_
        RenderRow& w=render_rows_[v.display%render_ring];
        if(w.display.load(std::memory_order_relaxed)==v.display) return; // a duplicate receipt
        {std::lock_guard<std::mutex> lock(pin_mutex_);const auto old=w.display.load(std::memory_order_relaxed);
         if(old!=~0ull) for(unsigned i=0;i<pinned_n_;++i) if(pinned_[i]==old && pinned_json_[i].empty()) try {pinned_json_[i]=row_json(w);} catch(...) {}
         // v1209 forensics: a wild render (census), or the same eye's render just before one, is kept with its rig draws
         std::uint32_t m[3]{},m2[3]{};const bool wild=old!=~0ull && RigMask::mask_counts(old,m) && m[2];const bool before=old!=~0ull && !wild && RigMask::mask_counts(old+2,m2) && m2[2];
         if((wild || before) && forensics_n_<forensics_.size()) try {forensics_[forensics_n_++]=std::string("{\"wild\":")+(wild?"true":"false")+",\"row\":"+row_json(w)+",\"rig_draws\":"+rig_draws_json(old)+'}';} catch(...) {}}
        w.display.store(~0ull,std::memory_order_release);
        for(auto& k:w.n) k.store(0,std::memory_order_relaxed);
        w.frame=v.frame;w.prev_frame=v.prev_frame;w.phase=v.phase;w.eye=eye;w.reset=reset;w.has_prev=v.has_prev;w.src_known=src_jitter!=nullptr;
        std::memcpy(w.jitter,v.jitter,8);std::memcpy(w.prev_jitter,prev_jitter,8);if(src_jitter) std::memcpy(w.src_jitter,src_jitter,8);
        w.display.store(v.display,std::memory_order_release);newest_display_.store(v.display,std::memory_order_relaxed);
    }
    inline static std::mutex pin_mutex_;
    static std::string probed_json() {
        std::lock_guard<std::mutex> lock(pin_mutex_);std::string o="[";
        for(unsigned i=0;i<pinned_n_;++i) {const std::string row=pinned_json_[i].empty()?render_json(pinned_[i]):pinned_json_[i];o+=(i?",":"")+row;}
        return o+"]";
    }
    // v1207: fallback draws (uncertain previous rows, unnamed rig) by render pass and by whether a render target is bound (a depth-only pass
    // writes no motion vectors: zero motion there is harmless)
    inline static std::array<std::array<std::atomic<std::uint64_t>,2>,65> fallback_pass_{};inline static std::array<std::atomic<std::uint64_t>,3> fallback_rt_{};
    inline static std::atomic<std::uint64_t> rig_na_{},fallback_other_view_{}; // v1210: MV-texture writers of another engine view (n/a)
    inline static std::atomic<std::uint64_t> rig_chained_{};
    // v1208: true when one of the draw's render targets is the motion-vector texture the eye's TAA reads (note_mv_target, the TAA dispatch's
    // motion input; unknown yet: true). rt status: [no target, a target but not the MV texture, the MV texture]; by_pass counts only those.
    inline static std::array<std::atomic<const void*>,4> mv_target_{};inline static std::atomic<unsigned> mv_next_{}; // the engine may rotate them
    static void note_mv_target(const void* r) noexcept {
        if(!r) return;for(const auto& m:mv_target_) if(m.load(std::memory_order_relaxed)==r) return;
        mv_target_[mv_next_.fetch_add(1,std::memory_order_relaxed)%mv_target_.size()].store(r,std::memory_order_relaxed);
    }
    static bool note_pass_fallback(ID3D11DeviceContext* c,bool rig) noexcept {
        ID3D11RenderTargetView* r[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};c->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,r,nullptr);
        bool any=false,writes=!mv_target_[0].load(std::memory_order_relaxed);
        for(auto* x:r) if(x) {any=true;ID3D11Resource* res{};x->GetResource(&res);if(res) {for(const auto& m:mv_target_) writes=writes || m.load(std::memory_order_relaxed)==res;res->Release();}x->Release();}
        // v1210: an MV-texture writer whose pass renders another engine view than the alternate one-view (no eye render: a companion/flat
        // window view, a probe view) feeds no eye's TAA through this draw: not applicable by view identity, its signature kept (draw_views)
        if(any && writes && alternate()) if(const auto source=pass_source_.load(std::memory_order_relaxed)) if(const auto v=source().view;v && v!=alt_view_.load(std::memory_order_relaxed)) {
            fallback_other_view_.fetch_add(1,std::memory_order_relaxed);draw_view_note(c,2);return false;}
        fallback_rt_[!any?0:writes?2:1].fetch_add(1,std::memory_order_relaxed);
        if(!any) writes=false;
        if(writes) draw_view_note(c,0);
        if(writes) {int pass=-1;if(const auto source=pass_source_.load(std::memory_order_relaxed)) pass=source().pass;
            fallback_pass_[pass>=0 && pass<64?static_cast<unsigned>(pass):64u][rig?1:0].fetch_add(1,std::memory_order_relaxed);}
        return writes;
    }
    static std::string fallback_json() {
        const auto name=pass_name_.load(std::memory_order_relaxed);
        std::string o="{\"rt\":["+std::to_string(fallback_rt_[0].load())+','+std::to_string(fallback_rt_[1].load())+','+std::to_string(fallback_rt_[2].load())+"],\"other_view_na\":"+std::to_string(fallback_other_view_.load())+",\"rig_na\":"+std::to_string(rig_na_.load())
            +",\"rig_chained\":"+std::to_string(rig_chained_.load())+",\"by_pass_mv\":{";
        bool first=true;
        for(unsigned p=0;p<65;++p) if(const auto a=fallback_pass_[p][0].load(),b=fallback_pass_[p][1].load();a || b) {
            const char* nm=p<64 && name?name(p):nullptr;o+=std::string(first?"":",")+'"'+(p==64?std::string("none"):nm?std::string(nm):std::to_string(p))+"\":["+std::to_string(a)+','+std::to_string(b)+']';first=false;}
        return o+"}}";
    }
    static bool rig_render_by_chain(const float* prev,View& out) noexcept { // v1207: see PrevMvpTable::prove_render
        std::lock_guard<std::mutex> lock(views_mutex_);
        PrevMvpTable::RenderKey keys[8];const EyeView* recs[8];unsigned eyes[8];int n=0;
        for(unsigned e=0;e<2;++e) for(const auto& r:eye_records_[e]) if(r.valid && r.receipt && r.has_prev && n<8) {keys[n]={e,r.frame,r.prev_frame};recs[n]=&r;eyes[n]=e;++n;}
        const int i=table_.prove_render(keys,n,prev);
        if(i<0) return false;
        corrections(eyes[i],*recs[i],out);return true;
    }
    // v1209 forensics: per render up to 16 rig draws (model, t1 buffer, slot index/tag/buffer bound at t0, row hashes, chain kind), frozen into
    // the status when the census finds that render wild (and the same eye's render before a wild one, for a side-by-side)
    struct RigDraw {std::uint32_t model,slot,tag,kind,own,chained,foreign,vs_w,vs_h;std::uint64_t t1,slot_buffer,t0,cur,raw,used;};
    struct RigDraws {std::atomic<std::uint64_t> display{~0ull};std::atomic<unsigned> n{};std::array<RigDraw,16> d{};};
    static std::array<RigDraws,render_ring> rig_draws_;
    inline static std::array<std::string,8> forensics_{};inline static unsigned forensics_n_{};
    static std::uint64_t hash64(const float* m) noexcept {std::uint64_t h=0xcbf29ce484222325ull;for(int i=0;i<16;++i) {std::uint32_t w;std::memcpy(&w,m+i,4);h=(h^w)*0x100000001b3ull;}return h;}
    static void rig_record(ID3D11DeviceContext* c,std::uint64_t display,const float* cur,const float* raw,const float* used,unsigned kind,bool own,bool chained) noexcept {
        if(display==~0ull) return;
        RigDraws& w=rig_draws_[display%render_ring];
        auto at=w.display.load(std::memory_order_acquire);
        if(at!=display) {if(!w.display.compare_exchange_strong(at,display)) return;w.n.store(0,std::memory_order_release);}
        const unsigned i=w.n.fetch_add(1,std::memory_order_acq_rel);if(i>=w.d.size()) return;
        RigDraw& r=w.d[i];r={};r.model=RigMask::draw_model();r.slot=RigMask::tl_bound_slot_;r.tag=RigMask::tl_bound_tag_;r.slot_buffer=RigMask::tl_bound_buffer_;
        r.kind=kind;r.own=own;r.chained=chained;r.foreign=RigMask::draw_foreign_t0();r.t1=RigMask::draw_current();
        ID3D11ShaderResourceView* t0{};c->VSGetShaderResources(0,1,&t0);if(t0) {ID3D11Resource* res{};t0->GetResource(&res);r.t0=reinterpret_cast<std::uintptr_t>(res);if(res) res->Release();t0->Release();}
        UINT n=1;D3D11_VIEWPORT vp{};c->RSGetViewports(&n,&vp);r.vs_w=static_cast<std::uint32_t>(vp.Width);r.vs_h=static_cast<std::uint32_t>(vp.Height);
        r.cur=hash64(cur);r.raw=hash64(raw);r.used=hash64(used);
    }
    static std::string rig_draws_json(std::uint64_t display) {
        const RigDraws& w=rig_draws_[display%render_ring];if(w.display.load()!=display) return "[]";
        std::ostringstream o;o<<std::hex;o<<'[';const unsigned n=std::min<unsigned>(w.n.load(),static_cast<unsigned>(w.d.size()));
        for(unsigned i=0;i<n;++i) {const auto& r=w.d[i];o<<(i?",":"")<<"{\"model\":"<<std::dec<<r.model<<",\"slot\":"<<static_cast<int>(r.slot)<<",\"tag\":"<<static_cast<int>(r.tag)<<",\"kind\":"<<r.kind
            <<",\"own\":"<<r.own<<",\"chained\":"<<r.chained<<",\"foreign_t0\":"<<r.foreign<<",\"viewport\":["<<r.vs_w<<','<<r.vs_h<<"]"<<std::hex
            <<",\"t1\":\""<<r.t1<<"\",\"slot_buffer\":\""<<r.slot_buffer<<"\",\"t0\":\""<<r.t0<<"\",\"cur\":\""<<r.cur<<"\",\"raw\":\""<<r.raw<<"\",\"used\":\""<<r.used<<"\"}";}
        o<<']';return o.str();
    }
    // v1209: the views draws record into, by state signature: fallback draws that write an MV texture vs certain rig draws
    // v1210: n[2] = MV-texture writers of another engine view (not applicable); `which` = the view's identity when first seen (2 the alternate
    // one-view, 0/1 a paired eye view, -1 another view) and its view-projection (+0x7510: row norms of the 3x3 = the projection's x/y scales)
    struct DrawView {std::atomic<std::uint64_t> key{};std::uint32_t vp_w{},vp_h{};std::uintptr_t view{},dsv{},rtv0{};float near_w{};std::array<std::atomic<std::uint64_t>,3> n{};int which{-1};float vp[16]{};bool vp_ok{};};
    static std::array<DrawView,16> draw_views_;
    static void draw_view_note(ID3D11DeviceContext* c,unsigned certain) noexcept { // certain: 0 fallback, 1 certain, 2 another view (n/a)
        UINT nv=1;D3D11_VIEWPORT vp{};c->RSGetViewports(&nv,&vp);
        ID3D11RenderTargetView* r0{};ID3D11DepthStencilView* d{};c->OMGetRenderTargets(1,&r0,&d);
        const auto res=[](ID3D11View* v) {std::uintptr_t a=0;if(v) {ID3D11Resource* r{};v->GetResource(&r);a=reinterpret_cast<std::uintptr_t>(r);if(r) r->Release();v->Release();}return a;};
        const std::uintptr_t rt=res(r0),ds=res(d);std::uintptr_t view=0;if(const auto source=pass_source_.load(std::memory_order_relaxed)) view=source().view;
        const std::uint64_t key=(static_cast<std::uint64_t>(vp.Width)<<48)^(static_cast<std::uint64_t>(vp.Height)<<32)^ds^(rt<<7)^(view<<13)|1;
        for(auto& e:draw_views_) {auto k=e.key.load(std::memory_order_acquire);
            if(!k && e.key.compare_exchange_strong(k,key)) {e.vp_w=static_cast<std::uint32_t>(vp.Width);e.vp_h=static_cast<std::uint32_t>(vp.Height);e.view=view;e.dsv=ds;e.rtv0=rt;k=key;
                e.which=view && view==alt_view_.load(std::memory_order_relaxed)?2:eye_of_view(view);e.vp_ok=view && read_ && read_(view+0x7510,e.vp,64);}
            if(k==key) {e.n[certain].fetch_add(1,std::memory_order_relaxed);return;}}
    }
    static std::string draw_views_json() {
        std::ostringstream o;o<<"{\"alt_view\":\""<<std::hex<<alt_view_.load()<<"\",\"views\":[";bool first=true;
        for(const auto& e:draw_views_) if(e.key.load()) {o<<(first?"":",")<<"{\"viewport\":["<<std::dec<<e.vp_w<<','<<e.vp_h<<"],\"view\":\""<<std::hex<<e.view<<"\",\"dsv\":\""<<e.dsv<<"\",\"rtv0\":\""<<e.rtv0
            <<"\",\"fallback\":"<<std::dec<<e.n[0].load()<<",\"certain\":"<<e.n[1].load()<<",\"other_view_na\":"<<e.n[2].load()<<",\"which\":"<<e.which;
            if(e.vp_ok) {o<<",\"vp\":[";for(int i=0;i<16;++i) o<<(i?",":"")<<e.vp[i];o<<"],\"scale_rows\":["<<std::hypot(e.vp[0],e.vp[1],e.vp[2])<<','<<std::hypot(e.vp[4],e.vp[5],e.vp[6])
                <<"],\"scale_cols\":["<<std::hypot(e.vp[0],e.vp[4],e.vp[8])<<','<<std::hypot(e.vp[1],e.vp[5],e.vp[9])<<']';}
            o<<'}';first=false;}
        o<<"]}";return o.str();
    }
    static void render_note(std::uint64_t display,RenderCount k) noexcept {
        if(display==~0ull) return;
        RenderRow& w=render_rows_[display%render_ring];
        if(w.display.load(std::memory_order_acquire)==display) w.n[k].fetch_add(1,std::memory_order_relaxed);
    }
    static std::string row_json(const RenderRow& w) {
        std::ostringstream o;o.precision(9);
        o<<"{\"display\":"<<w.display.load()<<",\"frame\":"<<w.frame<<",\"eye\":"<<w.eye<<",\"prev_frame\":"<<w.prev_frame<<",\"phase\":"<<w.phase
         <<",\"reset\":"<<(w.reset?"true":"false")<<",\"has_prev\":"<<(w.has_prev?"true":"false")
         <<",\"jitter\":["<<w.jitter[0]<<','<<w.jitter[1]<<"],\"prev_jitter\":["<<w.prev_jitter[0]<<','<<w.prev_jitter[1]<<']';
        if(w.src_known) o<<",\"rows_src_jitter\":["<<w.src_jitter[0]<<','<<w.src_jitter[1]<<"],\"src_matches_pair\":"<<(w.src_jitter[0]==w.prev_jitter[0] && w.src_jitter[1]==w.prev_jitter[1]?"true":"false");
        else o<<",\"rows_src_jitter\":null";
        static constexpr const char* names[rr_count]{"same","own_last","other_now","other_last","unproven","miss","camera_only","raw","uncertain",
            "own_d2","own_d4","own_dother","rig_own","rig_zero","rig_palette_miss","rig_zero_unnamed"};
        for(unsigned k=0;k<rr_count;++k) o<<",\""<<names[k]<<"\":"<<w.n[k].load(std::memory_order_relaxed);
        if(std::uint32_t m[3]{};RigMask::mask_counts(w.display.load(),m)) o<<",\"mask\":{\"rig_px\":"<<m[0]<<",\"own_px\":"<<m[1]<<",\"wild_mv_px\":"<<m[2]<<'}'; // v1207 GPU census
        o<<'}';return o.str();
    }
    static std::string renders_json() {
        std::array<const RenderRow*,render_ring> rows{};unsigned n=0;
        for(const auto& w:render_rows_) if(w.display.load(std::memory_order_acquire)!=~0ull) rows[n++]=&w;
        std::sort(rows.begin(),rows.begin()+n,[](const RenderRow* a,const RenderRow* b) {return a->display.load()<b->display.load();});
        std::string o="[";for(unsigned i=0;i<n;++i) o+=(i?",":"")+row_json(*rows[i]);return o+"]";
    }
    inline static thread_local float early_z_[4]{}; // v1203: the z row the early gathers used
    inline static std::array<std::array<std::atomic<std::uint64_t>,11>,3> none_fit_kind_{};
    inline static std::atomic<std::uint32_t> none_fit_first_{~0u},none_fit_last_{},rig_none_fit_first_{~0u},rig_none_fit_last_{};inline static std::atomic<std::uint64_t> rig_none_fit_spans_{};
    static unsigned decade(double x) noexcept {if(!(x>0)) return 0;const int d=static_cast<int>(std::floor(std::log10(x)))+10;return static_cast<unsigned>(std::clamp(d,0,10));}
    // The view this draw's rows were built with, by content; false = ambiguous / not this form (counted). `rows`: the draw's engine rows.
    static bool content_view(const float* rows,View& out,const float* prev_rows=nullptr) noexcept {
        if(const auto source=pass_source_.load(std::memory_order_relaxed)) { // a pass of another view (shadow, light): not this test's form
            const auto v=source().view;const auto alt=alt_view_.load(std::memory_order_relaxed);
            if(v && alt && v!=alt) {content_outcome_[content_other_pass].fetch_add(1,std::memory_order_relaxed);tl_content_why_=3;return false;}
        }
        refresh_candidates();
        if(tl_cand_n_<1) {const bool none=no_render_published();content_outcome_[none?content_no_render:content_no_candidates].fetch_add(1,std::memory_order_relaxed);tl_content_why_=none?5u:4u;return false;}
        double shear[8]{};unsigned eyes[8]{};std::uint32_t frames[8]{};
        for(int i=0;i<tl_cand_n_;++i) {const auto& c=tl_cand_[static_cast<std::size_t>(i)];shear[i]=rows_shear(c.p,rows);eyes[i]=c.view.eye;frames[i]=c.view.frame;}
        bool tied=false;
        const int pick=pick_by_shear_eyes(shear,eyes,frames,tl_cand_n_,content_fit_.load(std::memory_order_relaxed),content_ratio_.load(std::memory_order_relaxed),content_floor_.load(std::memory_order_relaxed),tied);
        int best=0,second=-1;for(int i=1;i<tl_cand_n_;++i) if(shear[i]<shear[best]) best=i;
        for(int i=0;i<tl_cand_n_;++i) if(i!=best && eyes[i]!=eyes[best] && (second<0 || shear[i]<shear[second])) second=i; // the best of the OTHER eye
        content_hist_[0][decade(shear[best])].fetch_add(1,std::memory_order_relaxed);
        if(second>=0) content_hist_[1][decade(shear[second])].fetch_add(1,std::memory_order_relaxed);
        // v1203: not decided by orthogonality and the draw has previous rows: the Gram test (buffer_views.hpp rows_gram). Per current-render
        // candidate h, the best agreement with any OLDER candidate g under which the previous rows were built; picked like the shear.
        if(pick<0 && prev_rows) {
            double g_cur[8][6]{},g_prev[8][6]{},score[8]{};bool ok_c[8]{},ok_p[8]{};
            for(int i=0;i<tl_cand_n_;++i) {const auto& c=tl_cand_[static_cast<std::size_t>(i)];ok_c[i]=rows_gram(c.p,rows,g_cur[i]);ok_p[i]=rows_gram(c.p,prev_rows,g_prev[i]);}
            for(int h=0;h<tl_cand_n_;++h) {
                score[h]=1e30;if(!ok_c[h]) continue;
                for(int g=0;g<tl_cand_n_;++g) if(ok_p[g] && frames[g]<frames[h]) score[h]=std::min(score[h],gram_distance(g_cur[h],g_prev[g]));
            }
            bool gram_tied=false;
            const int gram=pick_by_shear_eyes(score,eyes,frames,tl_cand_n_,content_fit_.load(std::memory_order_relaxed),content_ratio_.load(std::memory_order_relaxed),content_floor_.load(std::memory_order_relaxed),gram_tied);
            if(gram>=0) {
                out=tl_cand_[static_cast<std::size_t>(gram)].view;content_outcome_[content_certain_gram].fetch_add(1,std::memory_order_relaxed);
                content_tick_[0].fetch_add(1,std::memory_order_relaxed);return true;
            }
        }
        if(pick<0 && no_render_published()) {content_outcome_[content_no_render].fetch_add(1,std::memory_order_relaxed);tl_content_why_=5;return false;} // v1212
        if(pick==-1) {
            none_fit_kind_[tl_draw_kind_<3?tl_draw_kind_:2][decade(shear[best])].fetch_add(1,std::memory_order_relaxed);
            const auto f=draw_frame(); // v1212: the draw's own engine frame (was the newest published record's)
            for(auto m=none_fit_first_.load();f<m && !none_fit_first_.compare_exchange_weak(m,f);) {}
            for(auto m=none_fit_last_.load();f>m && !none_fit_last_.compare_exchange_weak(m,f);) {}
            if(tl_draw_kind_==0) { // v1211: unnamed rig draws: first/last engine frame and the number of separate spans (a gap > 8 frames starts one)
                for(auto m=rig_none_fit_first_.load();f<m && !rig_none_fit_first_.compare_exchange_weak(m,f);) {}
                const auto last=rig_none_fit_last_.exchange(f);if(last==0 || f>last+8) rig_none_fit_spans_.fetch_add(1,std::memory_order_relaxed);
            }
        }
        if(pick<0) {content_outcome_[pick==-1?content_none_fit:content_ambiguous].fetch_add(1,std::memory_order_relaxed);tl_content_why_=pick==-1?2u:1u;return false;}
        out=tl_cand_[static_cast<std::size_t>(pick)].view;content_outcome_[tied?content_tie_same_eye:content_certain].fetch_add(1,std::memory_order_relaxed);
        bool newest=true;for(int i=0;i<tl_cand_n_;++i) if(tl_cand_[static_cast<std::size_t>(i)].view.eye==out.eye && tl_cand_[static_cast<std::size_t>(i)].view.frame>out.frame) newest=false;
        content_tick_[newest?0:1].fetch_add(1,std::memory_order_relaxed);
        return true;
    }
    static std::string content_json() {
        std::string o="{\"outcome\":{\"certain\":"+std::to_string(content_outcome_[0].load())+",\"ambiguous\":"+std::to_string(content_outcome_[1].load())
            +",\"none_fit\":"+std::to_string(content_outcome_[2].load())+",\"other_pass\":"+std::to_string(content_outcome_[3].load())+",\"no_candidates\":"+std::to_string(content_outcome_[4].load())
            +",\"certain_same_eye_tie\":"+std::to_string(content_outcome_[5].load())+",\"certain_gram\":"+std::to_string(content_outcome_[6].load())+",\"no_render_na\":"+std::to_string(content_outcome_[content_no_render].load())+"}";
        for(unsigned h=0;h<2;++h) {o+=h?",\"second_log10\":[":",\"best_log10\":[";for(unsigned k=0;k<11;++k) o+=(k?",":"")+std::to_string(content_hist_[h][k].load());o+="]";}
        o+=",\"tick\":["+std::to_string(content_tick_[0].load())+','+std::to_string(content_tick_[1].load())+"],\"vs_job\":["+std::to_string(content_vs_job_[0].load())+','+std::to_string(content_vs_job_[1].load())
            +','+std::to_string(content_vs_job_[2].load())+','+std::to_string(content_vs_job_[3].load())+"]";
        o+=",\"none_fit_frames\":["+std::to_string(none_fit_first_.load())+','+std::to_string(none_fit_last_.load())+"],\"rig_none_fit_frames\":["+std::to_string(rig_none_fit_first_.load())+','+std::to_string(rig_none_fit_last_.load())+','+std::to_string(rig_none_fit_spans_.load())+"],\"none_fit_by_kind\":{";
        {static constexpr const char* kinds[3]{"rig","near","far"};
         for(unsigned k=0;k<3;++k) {o+=std::string(k?",":"")+'"'+kinds[k]+"\":[";for(unsigned d=0;d<11;++d) o+=(d?",":"")+std::to_string(none_fit_kind_[k][d].load());o+=']';}}
        o+="}";
        o+=",\"tol\":["+std::to_string(content_fit_.load())+','+std::to_string(content_ratio_.load())+','+std::to_string(content_floor_.load())+"]}";
        return o;
    }
    // classify's view of a record (under views_mutex_): the eye records give the correction and camera-only previous; publishes latest_
    static void fill_view(unsigned eye,const EyeView& rec,View& out) noexcept {
        corrections(eye,rec,out);
        if(Latest& l=latest_[out.eye];out.frame>=l.view.frame) { // one writer: under views_mutex_
            l.seq.fetch_add(1,std::memory_order_acq_rel);l.view=out;l.seq.fetch_add(1,std::memory_order_release);
        }
        if(out.frame>=newest_frame_.load(std::memory_order_relaxed)) {latest_eye_.store(out.eye,std::memory_order_relaxed);newest_frame_.store(out.frame,std::memory_order_release);}
    }
    // A record's view: its correction and camera-only previous (under views_mutex_)
    static void corrections(unsigned eye,const EyeView& rec,View& out) noexcept {
        const EyeView* best=&rec;const unsigned own_step=alt_view_.load(std::memory_order_relaxed)?2u:1u;
        out=View{};out.eye=eye;out.frame=best->frame;
        std::memcpy(out.inv,best->inv,32);std::memcpy(out.z,best->m[2]+8,16);std::memcpy(out.vp,best->m[2],64);
        out.prev_frame=rec.prev_frame;out.has_prev=rec.has_prev;out.receipt=rec.receipt;out.display=rec.display;
        if(rec.receipt) { // v1206 alternate: the receipt's previous render (its VP: exactly the TAA pair's previous camera), never a guessed frame
            float inverse_source[16],inverse_own[16];const EyeView* source=nullptr;
            for(const auto& r:eye_records_[eye^1u]) if(r.valid && r.receipt && r.frame>rec.prev_frame && r.frame<rec.frame && (!source || r.frame>source->frame)) source=&r;
            out.corr_ok=rec.has_prev && source && inverse(source->m[2],inverse_source);if(out.corr_ok) mul(rec.prev_vp,inverse_source,out.corr);
            out.camera_ok=inverse(rec.m[2],inverse_own);if(out.camera_ok) mul(rec.has_prev?rec.prev_vp:rec.m[2],inverse_own,out.camera); // reset: no motion
            return;
        }
        // Draws the chain cannot prove (a previous-MVP correction): a previous MVP cached from the other eye's view (case A:
        // R(n-1) for the left eye, L(n) for the right) moved into this eye's last view, VP_own(n-1) * inverse(VP_source).
        const EyeView* own=nullptr;const EyeView* source=nullptr;const std::uint32_t source_frame=out.eye && own_step==1?out.frame:out.frame-1;
        for(const auto& r:eye_records_[out.eye]) if(r.valid && r.frame==out.frame-own_step) own=&r;
        for(const auto& r:eye_records_[out.eye^1u]) if(r.valid && r.frame==source_frame) source=&r;
        float inverse_source[16];
        out.corr_ok=own && source && inverse(source->m[2],inverse_source);
        if(out.corr_ok) mul(own->m[2],inverse_source,out.corr);
        // And the camera-only previous, VP_own(n-1) * inverse(VP_own(n)) * current: exact for static objects (the left eye's
        // unmatched draws are not from the other eye's view, v871: their cache was last written by an unrecorded view).
        float inverse_own[16];
        // (alternate: own = this eye's record two frames back, as v1152; the v1153 variant from the view's +0x7590 was removed in v1157)
        out.camera_ok=own && inverse(best->m[2],inverse_own);
        if(out.camera_ok) mul(own->m[2],inverse_own,out.camera);
    }
    static bool latest(unsigned eye,View& out) noexcept {
        const Latest& l=latest_[eye&1u];
        for(int i=0;i<4;++i) {
            const auto q=l.seq.load(std::memory_order_acquire);
            if(q&1) continue;
            out=l.view;
            std::atomic_thread_fence(std::memory_order_acquire);
            if(l.seq.load(std::memory_order_relaxed)==q) return q!=0;
        }
        return false;
    }
    // Diagnostics, every 16th tagged draw per thread: the draws' VS b1 buffers by the tag's eye (own context) or fallback.
    static void note_b1(const void* b,bool own,unsigned eye) noexcept {
        static thread_local unsigned n=0;
        if(!b || (++n&15)) return;
        for(auto& e:b1_seen_) {
            const void* key=e.buffer.load(std::memory_order_relaxed);
            if(!key && e.buffer.compare_exchange_strong(key,b,std::memory_order_relaxed)) key=b;
            if(key!=b) continue;
            e.n[own?eye&1u:2u].fetch_add(1,std::memory_order_relaxed);return;
        }
    }
    // The eye view of a draw: the last per-view write on its context when that is of the newest frame (a shadow or other
    // view's constants there leave the draw untagged), else the newest eye view written anywhere.
    // v950: in paired stereo that newest view is often the other eye's (weapon-pin: weapon draws tagged with the other eye).
    // The draw's VS b1, when it is the per-view globals buffer an eye's native TAA binds, names the eye; the tag keeps it.
    static bool current_view(const ContextState& s,View& out,const float* rows=nullptr,const float* prev_rows=nullptr) noexcept {
        const std::uint32_t newest=newest_frame_.load(std::memory_order_acquire);
        const bool own=s.view_frame==newest;
        bool ok;
        // v1193/v1194 (buffer_views.hpp view_source): one-view frames never take the newest view anywhere while the draw's own context, or any
        // context, recorded what its bound b1 holds: the next render's Setup and view writes overlap this render's recording (the other eye)
        const bool alt=alternate();
        if(alt && !alt_view_heuristic.load(std::memory_order_relaxed)) { // v1199: certain or nothing (buffer_views.hpp view_certain)
            std::uint64_t job=0;if(const auto source=pass_source_.load(std::memory_order_relaxed)) job=source().job;
            const bool job_certain=view_certain(s.view_valid,s.view_buffer,s.cb[0],s.view_job,job,s.type==1);
            // v1200: by the rows' content (the VP they were built with); the same-job b1 rule stays as a cross-check and a fallback
            tl_content_why_=0;
            const bool by_content=rows && content_view(rows,out,prev_rows);
            // v1201: the same-job b1 view (v1199) is only compared (v1200 sim: it disagreed with content in 60 % of the draws both named)
            if(by_content && job_certain) content_vs_job_[out.eye!=s.view.eye?1u:out.frame==s.view.frame?0u:out.frame>s.view.frame?2u:3u].fetch_add(1,std::memory_order_relaxed);
            const bool certain=by_content;
            tl_view_src_=certain?6u:7u;alt_view_src_[tl_view_src_].fetch_add(1,std::memory_order_relaxed);
            tl_view_heuristic_=!certain;
            if(certain) return true;
            // v1205 (v1203 probe: whole renders of broken world vectors when uncertain draws kept the engine's other-eye rows): an uncertain
            // draw takes the v1197 timing view as a LABEL for the previous-row chain (v1198 measured clean world vectors with it). The chain
            // itself is exact by content (PrevMvpTable::fix); only consumers that need the render itself (placement, rig palette, held
            // mask, hypothesis check) require the content view (have_content in prepare).
        }
        View shared{};const bool b1_known=alt && !own && buffer_views_.find(s.cb[0],shared);
        tl_view_src_=view_source(own,alt,s.view_valid,s.view_buffer,s.cb[0],b1_known);
        if(tl_view_src_==0) {out=s.view;ok=s.view_valid;}
        else if(tl_view_src_==1 || tl_view_src_==5) {out=s.view;ok=true;}
        else if(tl_view_src_==2) {out=shared;ok=true;if(out.frame!=newest) tl_view_src_=3;}
        else ok=latest(latest_eye_.load(std::memory_order_acquire),out) && out.frame==newest;
        if(alternate()) {alt_view_src_[tl_view_src_].fetch_add(1,std::memory_order_relaxed);
            if(tl_view_src_==4) alt_newest_why_[!s.cb[0]?0:(s.view_valid && s.view_buffer)?1:2].fetch_add(1,std::memory_order_relaxed);} // v1196
        if(!ok) return false;
        const int key=b1_eye(s.cb[0]);
        note_b1(s.cb[0],own,out.eye);
        count(static_cast<Counter>((own?own_b1_agree:latest_b1_agree)+(key<0?2u:static_cast<unsigned>(key)==out.eye?0u:1u)));
        // v1160: not in alternate mode. There one engine frame holds one eye, so the classified frame already names the eye exactly; the
        // retag (built for paired frames, where both eyes share a frame) looks for the other eye's view of this frame, which never exists,
        // and drops the draw as untagged (b1_lost) whenever the view's rotating b1 buffers were last seen with the other eye.
        if(key<0 || static_cast<unsigned>(key)==out.eye || !b1_eye_on_.load(std::memory_order_relaxed) || alternate()) return true;
        // v1226: latest_[eye] is published only by classify, which never names eye 1 in paired mode (a right-eye per-view write is matched to an
        // eye-0 record first: every paired sim v1185-v1223 has right kinds all 0, b1_retagged 0, b1_lost ~ half the draws). Those right-eye draws
        // were dropped as untagged and kept the engine's previous rows = the left eye's rows of the same frame: their motion vectors carried the
        // eye separation (ghosting of moving rigid objects in the right eye). The eye's own record of the frame (snapshotted from its view) is
        // the view, by construction; publishing it serves the following draws through latest_.
        const std::uint32_t frame=out.frame;
        ok=(latest(static_cast<unsigned>(key),out) && out.frame==newest) || (frame==newest && record_view(static_cast<unsigned>(key),frame,out));
        count(ok?b1_retagged:b1_lost);
        return ok;
    }
    inline static std::array<std::atomic<std::uint64_t>,2> record_views_{}; // v1226: [eye views built from records, of which the other eye's VP was identical]
    static bool record_view(unsigned eye,std::uint32_t frame,View& out) noexcept {
        std::lock_guard<std::mutex> lock(views_mutex_);
        if(const auto view=eye_views_[eye&1u].load(std::memory_order_relaxed)) {tl_snap_src_=3;snapshot(eye&1u,view);tl_snap_src_=0;}
        for(const auto& r:eye_records_[eye&1u]) if(r.valid && r.frame==frame) {
            for(const auto& o:eye_records_[eye^1u]) if(o.valid && o.frame==frame && near16(o.m[2],r.m[2])) {record_views_[1].fetch_add(1,std::memory_order_relaxed);return false;} // not a distinct eye view: stay untagged
            record_views_[0].fetch_add(1,std::memory_order_relaxed);
            fill_view(eye&1u,r,out);return true;
        }
        return false;
    }
    // A write of a learned buffer: per-instance rows are shadowed for the draws, per-view constants classified.
    static void written(ID3D11DeviceContext* c,ID3D11Resource* r,const void* data,Learned& entry) noexcept {
        if(!on()) return;
        const auto t=__rdtsc();
        D3D11_RESOURCE_DIMENSION dimension{};r->GetType(&dimension);
        D3D11_BUFFER_DESC desc{};
        if(dimension==D3D11_RESOURCE_DIMENSION_BUFFER) static_cast<ID3D11Buffer*>(r)->GetDesc(&desc);
        ContextState* s=(desc.BindFlags&D3D11_BIND_CONSTANT_BUFFER)?state(c):nullptr;
        const unsigned kind=entry.kind.load(std::memory_order_relaxed);
        if(s && kind==cb2_kind && desc.ByteWidth>max_floats*4) {count(oversize);oversize_kb_[std::min<UINT>(desc.ByteWidth/1024,16u)].fetch_add(1,std::memory_order_relaxed);}
        else if(s && kind==cb2_kind) {
            Shadow& sh=s->shadow(r);sh.buffer=r;sh.size=desc.ByteWidth;sh.epoch=epoch_.load(std::memory_order_relaxed);std::memcpy(sh.data,data,desc.ByteWidth);count(shadow_writes);
        } else if(s && kind==view_kind && secondary_job()) {   // v1259: a secondary pass's per-view constants name no eye view
            s->view=View{};s->view_valid=false;s->view_buffer=nullptr;s->view_frame=0;s->view_job=0;secondary_writes_.fetch_add(1,std::memory_order_relaxed);
        } else if(s && kind==view_kind) {
            View view{};const bool valid=classify(static_cast<const float*>(data),desc.ByteWidth,view);
            count(view_writes);s->view=view;s->view_valid=valid;s->view_epoch=epoch_.load(std::memory_order_relaxed);if(valid) buffer_views_.store(r,view); /* v1193 */ s->view_buffer=valid?r:nullptr; /* v1194 */ s->view_frame=valid?view.frame:newest_frame_.load(std::memory_order_acquire);
            s->view_job=0;if(const auto source=pass_source_.load(std::memory_order_relaxed)) s->view_job=source().job; // v1199
            if(valid) entry.misses.store(matched,std::memory_order_relaxed);
            else if(entry.misses.fetch_add(1,std::memory_order_relaxed)==15) entry.kind.store(ignored_kind,std::memory_order_relaxed);
        }
        count(ticks,__rdtsc()-t);
    }
    // Sim proof: the screen motion of the model origin (NDC/1000) by the engine's and by the submitted previous rows.
    static void measure(unsigned eye,const float* cur,const float* engine,const float* out) noexcept {
        const auto motion=[&](const float* p) {
            if(!(cur[15]>.01f && p[15]>.01f)) return -1.0;
            return 1000.0*std::hypot(double(cur[3]/cur[15]-p[3]/p[15]),double(cur[7]/cur[15]-p[7]/p[15]));
        };
        if(const double e=motion(engine),o=motion(out);e>=0) {
            count(eye?engine_sum_r:engine_sum_l,static_cast<std::uint64_t>(e));count(eye?out_sum_r:out_sum_l,static_cast<std::uint64_t>(o));
            if(e>2) count(eye?engine_big_r:engine_big_l);
            if(o>2) count(eye?out_big_r:out_big_l);
        }
    }
    static bool make_pool(ID3D11DeviceContext* c,ContextState& s) noexcept {
        if(s.pool_failed) return false;
        ID3D11Device* device{};c->GetDevice(&device);
        D3D11_BUFFER_DESC desc{};desc.ByteWidth=max_floats*4;desc.Usage=D3D11_USAGE_DYNAMIC;
        desc.BindFlags=D3D11_BIND_CONSTANT_BUFFER;desc.CPUAccessFlags=D3D11_CPU_ACCESS_WRITE;
        const bool ok=device && SUCCEEDED(device->CreateBuffer(&desc,nullptr,&s.pool)) && s.pool;
        if(device) device->Release();
        if(!ok) {s.pool=nullptr;s.pool_failed=true;count(pool_fail);}
        return ok;
    }
    // This draw's own previous rows into the context's pool buffer; true when it is to be bound at b2 for the draw.
    // v1101: a weapon draw in a render pass whose view is one of the eye views is placed for that eye whether or not this draw's shader
    // declares previous rows and whether or not the context's per-view constants classify: the pass names the eye exactly. The previous
    // rows come from the publisher (the placed previous render), so every pass of the same part gets the same two rows. Passes whose view
    // is not an eye view (shadow maps) are left at the engine's tick frame and counted (docs/WEAPON-DRAW-PLACE-TEMPORAL.md).
    static bool prepare(ID3D11DeviceContext* c,ContextState& s) noexcept {
        count(layout_draws);
        // v1295 (status rig_no_retarget): a rig draw the mask replays that leaves here before its retarget (target_dual) invalidates the
        // render's whole rig target (RigMask::take_target): [0] a secondary pass, [1] no cb2 shadow, [2] no rows ([3] no VS layout: before())
        const auto rig_early=[](unsigned why) noexcept {if(alternate() && RigMask::draw_is_rig() && RigMask::target_wanted()) alt_rig_early_[why].fetch_add(1,std::memory_order_relaxed);};
        if(secondary_job()) {rig_early(0);secondary_draws_.fetch_add(1,std::memory_order_relaxed);secondary_eye_draws_[borrowed_eye_.load(std::memory_order_relaxed)%3u].fetch_add(1,std::memory_order_relaxed);return false;}   // v1259: a secondary pass's draw: the engine's rows
        const Shadow* sh=s.cb[1]?&s.shadow(s.cb[1]):nullptr;
        if(!sh || sh->buffer!=s.cb[1] || sh->epoch!=epoch_.load(std::memory_order_relaxed)) {if(s.cb[1]) learn(s.cb[1],cb2_kind);count(no_shadow);rig_early(1);if(alternate() && RigMask::draw_depth() && !RigMask::draw_is_rig()) depth_unread_[1].fetch_add(1,std::memory_order_relaxed);return false;}
        // v1040: no previous rows and no weapon placement: the draw ends in no_rows below whatever the view says. Skip the view lookup,
        // the pass callback and the row gather (the b1 agree/untagged diagnostics no longer count these draws).
        const bool one_view_place=alt_weapon_place.load(std::memory_order_relaxed) && alternate() && mode_.load(std::memory_order_relaxed)>=1; // v1191
        if(!has_previous(s.layout,sh->size) && !weapon_draw_on(placing_mode(),mode_.load(std::memory_order_relaxed)) && !one_view_place) {
            if(RigMask::glass_candidate()) {const float zr[4]{0,0,0,1};float rows[16];if(gather_current(s.layout,sh->data,sh->size,zr,rows)) RigMask::glass_rows();}   // v1593 review: world glass with empty hands too
            count(motion);count(no_rows);rig_early(2);return false;
        }
        View view{};
        // v1200: alternate certain mode identifies the view from the rows, so they are gathered first (z row: the newest eye's; the content
        // test never reads the z row, and the view's own z row re-gathers below when it differs)
        float early[16]{};bool early_ok=false;
        if(alternate() && !alt_view_heuristic.load(std::memory_order_relaxed)) {
            float zn[4]{};const unsigned e=latest_eye_.load(std::memory_order_relaxed)&1u;for(unsigned k=0;k<4;++k) zn[k]=eye_z_[e][k].load(std::memory_order_relaxed);
            early_ok=gather_current(s.layout,sh->data,sh->size,zn,early);std::memcpy(early_z_,zn,16);
        }
        // v1201: only draws a consumer can use are tested: previous rows, near (held / placement), rig (rig motion, rig target)
        const float near_w0=weapon_draw::Place::near_w.load(std::memory_order_relaxed);
        const bool content_wanted=early_ok && (has_previous(s.layout,sh->size) || (early[15]>0.01f && early[15]<near_w0) || RigMask::draw_is_rig());
        tl_draw_kind_=RigMask::draw_is_rig()?0u:early_ok && early[15]>0.01f && early[15]<near_w0?1u:2u; // v1202 diagnostics
        float early_prev[16]{};const bool early_prev_ok=content_wanted && gather_previous(s.layout,sh->data,sh->size,early_z_,early_prev); // v1203: Gram test
        tl_view_heuristic_=false;
        const bool have_view=current_view(s,view,content_wanted?early:nullptr,early_prev_ok?early_prev:nullptr);
        const bool have_content=have_view && !(alternate() && tl_view_heuristic_); // v1205: the render named by content (paired: any view)
        // The pass this draw is recorded in, when build/native-gpu-timing or build/shadow-share (or the weapon placement itself, which
        // installs the pass map) is on: its id and the eye its view names. A v1101 pass job's view is one of the eye views for a view pass.
        int pass=-1,pass_eye=-1;std::uintptr_t pass_view=0;
        if(const auto source=pass_source_.load(std::memory_order_relaxed)) {
            const DrawPass p=source();
            pass=p.pass;pass_view=p.view;
            if(p.view) for(unsigned e=0;e<2;++e) if(eye_views_[e].load(std::memory_order_relaxed)==p.view) {pass_eye=static_cast<int>(e);break;}
        }
        float z_local[4]{};
        const float* z=view.z;
        if(!have_view) { // a draw whose pass the engine did not tag still has the pass eye's z row (reverse-Z: 0,0,0,near)
            const unsigned e=pass_eye>=0?static_cast<unsigned>(pass_eye):0u;
            for(unsigned k=0;k<4;++k) z_local[k]=eye_z_[e][k].load(std::memory_order_relaxed);
            z=z_local;
        }
        float cur[16],prev[16],engine[16];
        if(!gather_current(s.layout,sh->data,sh->size,z,cur)) {count(no_rows);rig_early(2);return false;}
        RigMask::glass_rows();   // 2026-12-03: a mesh with model rows (the glass layer takes no particles)
        // v1183 (knob stale-eye-held-mask): a near draw whose model frame is a held weapon's / held thing's engine frame joins the rig mask (253)
        // v1199: an uncertain draw is held when both eyes' latest views agree it is (the match tolerance is far wider than the eye separation;
        // they disagree only at the edge of the reach: then not held, counted as a fallback)
        if(alternate() && held_mask.load(std::memory_order_relaxed) && cur[15]>0.01f && cur[15]<weapon_draw::Place::near_w.load(std::memory_order_relaxed)) {
            const weapon_perf::Timer perf_timer(weapon_perf::b_held_mask);   // v1283 (A1)
            bool held=false,decided=true;
            if(have_content) held=held_match(view,cur);
            else {
                bool m[2]{},any[2]{};
                const LatestOf& latest=latest_of_cached();   // v1284 (B3)
                for(unsigned h=0;h<2;++h) {any[h]=latest.ok[h];m[h]=any[h] && held_match(latest.vp[h],cur);}
                decided=any[0] && any[1] && m[0]==m[1];held=decided && m[0];
            }
            if(held) {RigMask::mark_held();view_use(use_held_mask);}
            if(held || !decided) certainty(cert_held_mask,decided);
        }
        if(have_view && alternate() && cur[15]>0.01f && cur[15]<1.5f) view_use(use_near); // v1194: near draws (hands, held items, body) by view source
        // v1190 (rig_target.hpp, knob stale-eye-rig-target): a depth-writing rig/held draw of the one-view gets its rows for the stale eye's target
        // camera, E * rows, E found by this draw's view-projection (the per-view write it was classified by); the mask replay draws it with them
        // v1199: both hypotheses (rig_mask.hpp); the view is not needed
        if(alternate() && RigMask::target_wanted()) {const weapon_perf::Timer perf_timer(weapon_perf::b_target_dual);target_dual(s,sh,cur,have_content?&view:nullptr);view_use(use_rig_target);}
        bool have_prev=gather_previous(s.layout,sh->data,sh->size,z,prev);
        count(motion);if(have_prev) std::memcpy(engine,prev,64);
        const float near_w=weapon_draw::Place::near_w.load(std::memory_order_relaxed);
        const bool near_draw=cur[15]>0.01f && cur[15]<near_w;
        if(near_draw) {weapon_perf::near_draw();session_why(4);}   // v1283 (A1): near draws per render
        const bool alt=alternate(); // v1151: the held-weapon placement is a paired-mode binder; alternate draws take the general path
        // v1238 (user v1235: carried props unstable while moving; status SHADOWS_DYNAMIC near 870k, matched 0): a held thing's shadow-map draws were
        // left at the engine's physics pose, so its shadow (on the hand, the body, the thing itself) moved against the placed thing with every
        // change of speed. A pass whose view is not an eye view has its own view-projection at view+0x7510 (as the eye views); a draw of it that
        // matches a held thing's frame there (axes within 0.004, as every placement) is placed with the same B * L. A wrong or unreadable VP matches
        // nothing and changes nothing. Current rows only (a shadow pass writes no motion). build/no-held-shadow-place: off.
        if(near_draw && other_view_pass(alt,have_content,pass,pass_eye,pass_view) && read_ && held_shadow_place.load(std::memory_order_relaxed) && mode_.load(std::memory_order_relaxed)>=1 &&
           placing_mode()==1 && !RigMask::draw_is_rig()) {
            const weapon_perf::Timer perf_timer(weapon_perf::b_held_shadow);   // v1283 (A1)
            float lvp[16];
            if(read_(pass_view+0x7510,lvp,64)) {
                const weapon_draw::Mat vp=weapon_draw::widen(lvp);float placed[16],unused[16];bool own=false;
                const auto r=weapon_draw::Place::place_one_view(vp,vp,cur,placed,unused,own,nullptr,draw_key(s,*sh));
                shadow_place_[r.side>=0?1:r.near_side>=0?2:0].fetch_add(1,std::memory_order_relaxed);
                if(r.side>=0 && !r.mark_only) {weapon_perf::placed_draw();return bind_pool(c,s,*sh,placed,nullptr,&r);}   // 2026-12-05: a mark-only side's shadows stay the game's
            } else shadow_place_[3].fetch_add(1,std::memory_order_relaxed);
        }
        // v1162: a rig draw (rig_mask.hpp: binds an arm/body skin buffer) keeps the engine's own rows in alternate mode: the mod re-poses
        // those models per render (image skin), so no table row of them is this eye's true previous; the warp's hand layers own their pixels.
        // v1166: no longer the raw rows. The eye's own previous rows (the two-hop chain) together with the eye's own previous palette
        // (RigMask::previous_palette at VS t0); without either, both are the current ones (zero motion). Never one without the other.
        if(alt && RigMask::draw_is_rig()) {
            alt_rig_.fetch_add(1,std::memory_order_relaxed);
            if(mode_.load(std::memory_order_relaxed)<1 || !RigMask::motion.load(std::memory_order_relaxed)) return false; // v1171 opt-in: off = v1165 (raw rows, engine palette)
            if(!have_prev) return false; // no previous rows: not a motion-vector writer (the colour pass), nothing to pair
            // v1204 (still-probe sims: rig own 63k/zero 98 in v1190, own 9.7k/zero 70k in v1202): the rig's own motion needs NO render label.
            // Its rows come from the content chain (fix_any: both hops matched by exact 64-byte rows in a window of labels) and its palette
            // from the GPU-order ring (P = two engine frames back). v1193-v1203 ran that only for draws with a (certain) view, so an
            // uncertain rig draw was neither fixed nor INSERTED into the table, and the next render's chain through it broke as well. Now
            // every rig draw is recorded and chained; the label is the certain view's when there is one, else the newest engine frame
            // (fix_any searches both eyes and frames -1..+6 around it).
            // v1206: by construction. Only a content-certain draw (its render's receipt: eye, frame, previous render) is chained and recorded;
            // rows and palette both come from exactly the receipt's previous render (fix_render, the tagged palette ring), whose jitter is the
            // TAA pair's previous. Anything else: zero motion (current rows + current palette), counted.
            // v1179: never own_last: the rig is drawn in every render, so its raw previous rows are always an other-eye render's.
            auto kind=PrevMvpTable::miss;
            // v1207 (v1206 stillprobe: 49,289 rig draws zeroed for "no content"): v1204's rule again, by construction. Without a content view the
            // chain itself names the render (prove_render: exactly one receipt record whose two hops match); that record is then the draw's render.
            bool chained=false;
            if((!have_content || !view.receipt) && std::memcmp(cur,prev,64)) chained=rig_render_by_chain(prev,view);
            const bool have_render=(have_content && view.receipt) || chained;
            if(chained) rig_chained_.fetch_add(1,std::memory_order_relaxed);
            if(have_render && view.has_prev) kind=table_.fix_render(view.eye,view.frame,view.prev_frame,cur,prev,false);
            else if(have_content && view.receipt) table_.insert(view.eye,view.frame,cur,prev); // a history reset: recorded for the next render
            const bool rows_own=kind==PrevMvpTable::other_last;
            RigMask::tl_bound_slot_=~0u;RigMask::tl_bound_tag_=~0u;RigMask::tl_bound_buffer_=0;
            // v1212: the slot of the previous render is taken only together with the rows its capturing draw drew (hash of `prev` = the chain's rows)
            // v1213: this render's slot first (its VR-pose state is compared with the previous slot's in previous_palette)
            if(have_render) RigMask::capture_drawn(c,view.frame,hash64(cur)|1u); // v1211: this render's slot = the current palette this draw binds (t1), in GPU order
            const bool own=RigMask::previous_palette(c,have_render?static_cast<int>(view.eye):-1,rows_own?view.prev_frame:~0u,rows_own,rows_own?hash64(prev)|1u:0u,have_render?view.frame:~0u);
            if(have_render) rig_record(c,view.display,cur,engine,own?prev:cur,static_cast<unsigned>(kind),own,chained);
            draw_view_note(c,have_render?1u:0u);
            // status rig_zero_why: [first frame (cur == prev), chain miss, chain unproven (the second hop), palette (no slot tagged with the
            // previous render), no content view (or no receipt record), history reset]
            // v1208: an unnamed rig draw that does not write the eye's motion-vector target (another view's depth pass) is not applicable
            const bool applicable=have_render || (tl_content_why_!=5 && note_pass_fallback(c,true)); // v1212: no eye render published: n/a
            if(!own && applicable) rig_zero_why_[!have_render?4:!view.has_prev?5:kind==PrevMvpTable::same?0:kind==PrevMvpTable::miss?1:kind==PrevMvpTable::unproven?2:3].fetch_add(1,std::memory_order_relaxed);
            if(!applicable) rig_na_.fetch_add(1,std::memory_order_relaxed);
            else render_note(have_render?view.display:newest_display_.load(std::memory_order_relaxed),own?rr_rig_own:have_render?rr_rig_zero:rr_rig_zero_unnamed);
            if(have_render && rows_own && !own) render_note(view.display,rr_rig_palette_miss);
            if(have_view) view_use(use_rig_motion);
            certainty(cert_previous_rows,own || have_content?cert_certain:content_na() || !applicable?cert_na:cert_fallback);
            if(own) {alt_rig_own_.fetch_add(1,std::memory_order_relaxed);if(have_render) RigMask::note_pair(view.display);} // v1214: what the pair was made of
            if(!own) std::memcpy(prev,cur,64);
            if(own && have_render && RigMask::probe_on.load(std::memory_order_relaxed)) { // v1210: the b2 bytes bind_pool writes, for the draw-time probe
                static thread_local float want[max_floats];std::memcpy(want,sh->data,sh->size);scatter(s.layout,prev,want);RigMask::probe_arm(view.display,want,sh->size,view.frame,view.eye,s.layout);
            }
            return bind_pool(c,s,*sh,nullptr,prev);
        }
        // v1191: one-view frames: the held weapon/prop placed in this render's drawn hand, previous rows from this eye's previous render
        // v1201: a placement candidate = a near draw matching a held thing's frame under either eye's latest view (weapons, copies, props);
        // other near draws (the body, scenery) are not applicable
        const auto held_any=[&] {const weapon_perf::Timer perf_timer(weapon_perf::b_held_mask);const LatestOf& latest=latest_of_cached();   // v1284 (B3)
            for(unsigned h=0;h<2;++h) if(latest.ok[h] && held_match(latest.vp[h],cur)) return true;return false;};
        if(near_draw && one_view_place && !have_content && alt) certainty(cert_placement,held_any()?cert_fallback:cert_na); // v1199: uncertain: the engine's pose
        if(near_draw && one_view_place && have_content) {
            const weapon_perf::Timer perf_timer(weapon_perf::b_one_view);   // v1283 (A1): includes placed_previous, census and RigidLocal (also timed alone)
            rig_target::M4 prev_vp{},vp{};for(int i=0;i<16;++i) vp[static_cast<std::size_t>(i)]=view.vp[i];
            if(!weapon_draw::Place::near_any(vp,cur)) certainty(cert_placement,cert_na);   // v1284 (B1): near nothing published (v1283: the same outcome after the lookup and the inverse)
            else if(find_prev_cached(view.vp,prev_vp)) {   // v1284 (B3)
                float placed[16]{},placed_prev[16]{},still[16]{};bool own_prev=false;
                const auto r=weapon_draw::Place::place_one_view(vp,prev_vp,cur,placed,placed_prev,own_prev,still,draw_key(s,*sh),view.receipt && view.has_prev?view.prev_frame:0u);   // v1284 (C5)
                if(weapon_perf::enabled()) {const weapon_perf::Timer census_timer(weapon_perf::b_census);   // v1284 (B6): diagnostics only
                 if(!RigMask::draw_is_rig()) weapon_draw::Place::census(r,r.side>=0 && have_prev); // v1237
                 weapon_draw::Place::severed_draw(r,draw_key(s,*sh),s.layout,sh->size,63);} // v1240: one-view draws counted under pass bit 63
                // v1218: this eye's previous render's submitted rows of the draw (receipt chain). v1226: else the predicted previous (this eye's
                // previous binding * L: moved rigidly with the hand) when that render's binding exists, camera-only on the current binding only without it
                if(r.side>=0 && have_prev && view.receipt && placed_history.load(std::memory_order_relaxed)) {
                    float own[16];const bool predicted_own=own_prev;own_prev=false;unsigned why=0;
                    if(view.has_prev) {
                        const weapon_perf::Timer previous_timer(weapon_perf::b_placed_previous);
                        own_prev=table_.placed_previous(placed_,view.eye,view.frame,view.prev_frame,true,cur,engine,placed,own,&why);
                        if(!own_prev) placed_fail_[why<7?why:6].fetch_add(1,std::memory_order_relaxed);
                    } else {table_.insert(view.eye,view.frame,cur,engine);placed_.insert(view.eye,view.frame,cur,placed);} // a history reset: recorded
                    if(own_prev && predicted_own) note_resid(1,own,placed_prev);
                    if(own_prev) std::memcpy(placed_prev,own,64);else if(!predicted_own) std::memcpy(placed_prev,still,64);
                }
                if(r.side>=0) {
                    weapon_perf::placed_draw();
                    alt_place_placed_.fetch_add(1,std::memory_order_relaxed);tl_placed_=true;view_use(use_place);(own_prev?alt_place_own_prev_:alt_place_no_prev_).fetch_add(1,std::memory_order_relaxed);
                    certainty(cert_placement,true);
                    // v1295: what the placement moves with the hand is held, in the mask and the rig target alike: the warp's class of a draw follows
                    // the placement, not a second match against other frames (sim v1291: placed bolt and mechanism parts were scenery in both masks
                    // and absent from the target while the body was held - the warp tore them apart). The target gets the placed rows.
                    if(held_mask.load(std::memory_order_relaxed) && !RigMask::draw_is_held() && !RigMask::draw_is_rig()) {alt_held_by_place_[0].fetch_add(1,std::memory_order_relaxed);RigMask::mark_held_side(r.body?-1:r.side);if(RigMask::draw_is_held()) alt_held_by_place_[1].fetch_add(1,std::memory_order_relaxed);}
                    else if(RigMask::draw_is_held() && !r.body) RigMask::mark_held_side(r.side);   // 2026-12-03: held already: its hand for spacewarp v2 (rig_mask.hpp u5)
                    if(RigMask::target_wanted()) target_dual(s,sh,placed,&view,false,true); // v1199: the placed rows, both hypotheses (counted above)
                    if(!bind_pool(c,s,*sh,placed,have_prev?placed_prev:nullptr,&r)) return false;
                    count(view.eye?fixed_r:fixed_l);return true;
                }
                certainty(cert_placement,cert_na); // v1201: certain view, not a held thing's part
            } else {alt_place_no_view_.fetch_add(1,std::memory_order_relaxed);certainty(cert_placement,held_any()?cert_fallback:cert_na);}
        }
        // v1243 hand_lock (weapon_draw_place.hpp HandLock): every near eye-pass draw of the render the publisher noted, placed or not (the arm draws)
        if(near_draw && !alt && pass_eye>=0 && weapon_perf::enabled()) if(const std::uint32_t lf=weapon_draw::Place::latest_frame();weapon_draw::HandLock::wants(lf)) {   // v1284 (B6): diagnostics
            const weapon_perf::Timer perf_timer(weapon_perf::b_hand_lock);   // v1283 (A1)
            const auto* hv=any_cached_views(lf);if(!hv) hv=weapon_views(lf,0,0);
            if(hv && hv->ok[pass_eye]) weapon_draw::HandLock::on_draw(lf,weapon_draw::mul(hv->inv[pass_eye],weapon_draw::widen(cur)));
        }
        if(near_draw && !alt && weapon_draw_on(placing_mode(),mode_.load(std::memory_order_relaxed))) {
            const weapon_perf::Timer perf_timer(weapon_perf::b_paired);   // v1283 (A1): includes placed_previous, census and RigidLocal (also timed alone)
            count(weapon_near);
            const unsigned pass_index=pass>=0 && static_cast<unsigned>(pass)<pass_slots-1?static_cast<unsigned>(pass):pass_slots-1;
            weapon_pass_near_[pass_index].fetch_add(1,std::memory_order_relaxed);
            // A pass the map names but whose view is not an eye view (shadow maps, light passes) cannot use an eye view-projection: its
            // draws stay at the engine's tick frame. Without the pass map (pass < 0) the v931 certificate path runs unchanged.
            const bool view_pass=pass<0 || pass_eye>=0;
            if(view_pass) {
                std::uint32_t frame=have_view?view.frame:0;
                // v1146 (user, headset v1145: "a carried object is unstable in my LEFT eye, the right eye is good"): the held prop was placed in the
                // right eye 6x as often as the left (weapon_placed_view1 14197 vs view0 2385): left draws carried a classified view frame with no
                // published slot, or a pass-eye frame check that failed, and kept the engine's tick pose. The pass names the eye exactly; the render's
                // published frame (both eyes are placed from the one publish at eye-0 begin) is the slot whatever the per-draw classifier says.
                if(pass_eye>=0) {
                    const std::uint32_t latest=weapon_draw::Place::latest_frame();
                    if(latest && weapon_draw::Place::slot_of(latest)) frame=latest;
                }
                float placed[16]={},placed_prev[16]={},still[16]={};
                static thread_local unsigned weapon_sample{};const bool timed=!(++weapon_sample&15);   // one draw in 16 is timed
                const auto started=timed?__rdtsc():0;
                const bool rig=RigMask::draw_is_rig();
                weapon_draw::Place::tl_pass_=pass;   // v1364 diagnostics (held-draw-trace.csv)
                auto r=weapon_draw::Place::place(frame,&weapon_views,cur,have_prev?prev:nullptr,placed,placed_prev,
                    have_view?static_cast<int>(view.eye):-1,pass_eye,still,draw_key(s,*sh),!rig && weapon_perf::enabled());   // v1284 (B6): the near census probes, diagnostics only
                // 2026-12-05 (Fable 5.2 review): a mark-only side (a thing the game carries in stereo, dxgi_probe.cpp) only names the draw's hand.
                // The draw is marked held for the paired rig mask (spacewarp v2 moves it, a carried glass bottle too, with the hand) and keeps
                // the game's rows and history exactly as v1343 left them: from here on it is an unplaced draw.
                if(r.side>=0 && r.mark_only) {
                    if(RigMask::paired.load(std::memory_order_relaxed) && !rig && !r.body) {RigMask::mark_held_side(r.side);mark_only_draws_[0].fetch_add(1,std::memory_order_relaxed);}
                    else mark_only_draws_[1].fetch_add(1,std::memory_order_relaxed);
                    r=weapon_draw::Result{};
                }
                // v1237 census: per pass, unplaced draws within a held thing's reach [same axes, other]; placed draws whose classified view is
                // another engine frame than the publish they were placed from (the two eyes of one render on different hand poses)
                if(r.side<0 && r.near_side>=0) weapon_pass_near_unplaced_[pass_index][r.near_like?0:1].fetch_add(1,std::memory_order_relaxed);
                if(r.side>=0 && have_view && weapon_perf::enabled()) placed_view_frame_[view.frame==frame?0:view.frame==frame+1?1:view.frame+1==frame?2:3].fetch_add(1,std::memory_order_relaxed); // v1243: [same, label +1, label -1, other] (v1284 B6)
                if(weapon_perf::enabled()) {const weapon_perf::Timer census_timer(weapon_perf::b_census);   // v1284 (B6)
                 if(!rig) weapon_draw::Place::census(r,r.side>=0 && have_prev,frame); // v1248: restored as code (v1243 left it inside the comment); v1259: + the publish (per-eye census)
                 weapon_draw::Place::severed_draw(r,draw_key(s,*sh),s.layout,sh->size,pass_index);}   // v1240: a held severed part's placed draws
                // v1218: the previous rows are the rows this eye's previous frame submitted for the draw (proven). v1226: else the predicted previous
                // (prevVP(eye) * B_prev * L: the thing moved rigidly with the hand, exact with v1223's rigid L), never camera-only (a held thing is not
                // world-fixed). Counted per pass and eye.
                if(r.side>=0) {
                    const unsigned e=static_cast<unsigned>(r.eye)&1u;
                    if(!have_prev) weapon_pass_prev_[pass_index][e][0].fetch_add(1,std::memory_order_relaxed);
                    else if(placed_history.load(std::memory_order_relaxed)) {
                        float own[16];unsigned why=0;
                        const weapon_perf::Timer previous_timer(weapon_perf::b_placed_previous);
                        const bool proven=table_.placed_previous(placed_,e,frame,frame-1,false,cur,engine,placed,own,&why);
                        if(proven) {note_resid(0,own,placed_prev);std::memcpy(placed_prev,own,64);}
                        else placed_fail_[why<7?why:6].fetch_add(1,std::memory_order_relaxed);
                        placed_prev_[proven?0:1].fetch_add(1,std::memory_order_relaxed);weapon_pass_prev_[pass_index][e][proven?1:2].fetch_add(1,std::memory_order_relaxed);
                    }
                }
                if(timed) count(weapon_ticks,(__rdtsc()-started)*16);
                if(r.hint>=0) weapon_pass_matched_[pass_index].fetch_add(1,std::memory_order_relaxed);
                if(r.stage==weapon_draw::no_views) session_why(5); else if(r.side>=0) {session_why(6);if(r.body) session_why(7);}
                if(r.stage) {count(static_cast<Counter>(weapon_stage+r.stage));if(r.hint>=0) weapon_skip_side_[static_cast<unsigned>(r.hint)][r.stage].fetch_add(1,std::memory_order_relaxed);}
                if(weapon_probe_on_.load(std::memory_order_relaxed) && have_view && (r.stage || cur[15]<1.5f)) probe_draw(view,cur,*sh,s,r);
                if(r.side>=0) {
                    weapon_perf::placed_draw();
                    count(r.eye?weapon_eye1:weapon_eye0);
                    if(!have_prev) count(weapon_placed_current_only);   // v1103: a colour/forward draw (no previous rows to rewrite)
                    if(have_view && static_cast<unsigned>(r.eye)!=view.eye) count(weapon_label_wrong);
                    if(have_prev) if(const double e=origin_motion(cur,engine),o=origin_motion(placed,placed_prev);e<1e29 && o<1e29) {
                        count(r.eye?weapon_engine_sum_r:weapon_engine_sum_l,static_cast<std::uint64_t>(e));
                        count(r.eye?weapon_out_sum_r:weapon_out_sum_l,static_cast<std::uint64_t>(o));
                    }
                    weapon_pass_placed_[pass_index].fetch_add(1,std::memory_order_relaxed);
                    weapon_pass_side_[static_cast<unsigned>(r.side)][pass_index].fetch_add(1,std::memory_order_relaxed);
                    weapon_placed_side_[static_cast<unsigned>(r.side)].fetch_add(1,std::memory_order_relaxed);
                    if(r.alt) weapon_alt_side_[static_cast<unsigned>(r.side)].fetch_add(1,std::memory_order_relaxed);
                    if(RigMask::paired.load(std::memory_order_relaxed) && !RigMask::draw_is_rig()) {if(!r.body) RigMask::mark_held_side(r.side);else if(!RigMask::draw_is_held()) RigMask::mark_body_item();}   // 2026-12-03: the hand too (spacewarp v2 sides a held texel by it)
                      // v1555: the paired mask's held class (253); v1567: a body item is the body's (255)
                    if(!bind_pool(c,s,*sh,placed,placed_prev,&r)) return false;
                    count(r.eye?fixed_r:fixed_l);
                    return true;
                }
            }
        }
        // Not a placed weapon draw: the general per-eye previous-row correction (unchanged), which needs a classified view and this
        // draw's own previous rows.
        // v1206: an alternate draw whose render content cannot name has no provable previous render: zero motion (its error is at most the jitter
        // step, never the other eye's parallax), not recorded, counted. Another pass's view (shadow, light): left as the engine made it.
        if(alt && (!have_content || !view.receipt) && !alt_view_heuristic.load(std::memory_order_relaxed) && have_prev) {
            if(content_na()) {certainty(cert_previous_rows,cert_na);return false;} // v1212: + no eye render published
            if(note_pass_fallback(c,false)) {certainty(cert_previous_rows,cert_fallback);alt_uncertain_.fetch_add(1,std::memory_order_relaxed);render_note(newest_display_.load(std::memory_order_relaxed),rr_uncertain);}
            else certainty(cert_previous_rows,cert_na); // v1208: not the eye's motion-vector target: not applicable (still zero motion)
            if(mode_.load(std::memory_order_relaxed)<1) return false;
            std::memcpy(prev,cur,64);return bind_pool(c,s,*sh,nullptr,prev);
        }
        if(!have_view) {count(untagged);if(alt) {alt_untagged_.fetch_add(1,std::memory_order_relaxed);if(have_prev) {certainty(cert_previous_rows,content_na()?cert_na:cert_fallback);if(!content_na()) note_raw();}}return false;} // v1201: another pass's view (shadow): n/a
        if(!have_prev) {count(no_rows);return false;}
        // The current rows must be this view's: a stale shadow or another view's constants never are.
        if(!affine(view.inv[0],cur) && !affine(view.inv[1],cur)) {count(guard_fail);if(alt && !content_na()) note_raw();return false;}
        // v1206 alternate: exactly the receipt's previous render (a reset: recorded, camera-only = no motion)
        auto kind=PrevMvpTable::miss;
        if(!alt) kind=table_.fix(view.eye,view.frame,cur,prev,1u);
        else if(view.receipt && view.has_prev) kind=table_.fix_render(view.eye,view.frame,view.prev_frame,cur,prev,true);
        else if(view.receipt) table_.insert(view.eye,view.frame,cur,prev);
        count(static_cast<Counter>((view.eye?kind_r:kind_l)+kind));
        if(alt) {alt_kinds_[kind].fetch_add(1,std::memory_order_relaxed);view_use(use_fix);certainty(cert_previous_rows,have_content?cert_certain:cert_fallback);} // v1205: heuristic label = fallback
        // Which draws stay unmatched (headset v832: ~20% per eye, sim ~5%): near ones (model origin closer than 1.5 m: hands,
        // held items, weapons) per kind, and the cb2 size of misses and unproven draws.
        if(cur[15]<1.5f) count(static_cast<Counter>((view.eye?near_r:near_l)+kind));
        if(kind==PrevMvpTable::miss || kind==PrevMvpTable::unproven) unmatched_size_[view.eye][sh->size/16<63?sh->size/16:63].fetch_add(1,std::memory_order_relaxed);
        bool apply=mode_.load(std::memory_order_relaxed)>=1 && (kind==PrevMvpTable::other_now || kind==PrevMvpTable::other_last);
        // v1151 alternate: an unproven or unmatched draw takes the camera-only previous (static assumption, design section 1), never
        // the other eye's rows (their parallax is not motion).
        if(alt && !apply && mode_.load(std::memory_order_relaxed)>=1 && (kind==PrevMvpTable::miss || kind==PrevMvpTable::unproven) && view.camera_ok) {
            mul(view.camera,cur,prev);apply=true;count(view.eye?camera_r:camera_l);alt_camera_.fetch_add(1,std::memory_order_relaxed);view_use(use_camera_only);
        }
        // Unproven or unmatched (headset ~20% per eye): the view correction, kept only when it shrinks the apparent motion.
        if(!alt && !apply && mode_.load(std::memory_order_relaxed)>=1 && (kind==PrevMvpTable::miss || kind==PrevMvpTable::unproven)) { // v1206: not alternate (unprovable)
            float moved[16],still[16];double best_motion=origin_motion(cur,engine);const float* pick=nullptr;
            if(view.corr_ok) {mul(view.corr,engine,moved);if(origin_motion(cur,moved)<best_motion) pick=moved;} // keeps the object's own motion
            if(!pick && view.camera_ok) {mul(view.camera,cur,still);if(origin_motion(cur,still)<best_motion) pick=still;}
            if(pick) {std::memcpy(prev,pick,64);apply=true;count(pick==moved?(view.eye?corrected_r:corrected_l):(view.eye?camera_r:camera_l));}
        }
        measure(view.eye,cur,engine,apply?prev:engine);
        if(alt && !apply && kind!=PrevMvpTable::same && kind!=PrevMvpTable::own_last) note_raw(); // v1205: the engine's other-eye rows stay (v1208: own_last rows are already own, not raw)
        if(alt) { // v1206 per-render ring
            const bool camera=apply && (kind==PrevMvpTable::miss || kind==PrevMvpTable::unproven);
            render_note(view.display,camera?rr_camera_only:!apply && kind!=PrevMvpTable::same && kind!=PrevMvpTable::own_last?rr_raw:static_cast<RenderCount>(kind));
            if(kind==PrevMvpTable::own_last || kind==PrevMvpTable::other_last) render_note(view.display,view.frame-view.prev_frame==2?rr_own_d2:view.frame-view.prev_frame==4?rr_own_d4:rr_own_dother);
        }
        if(!apply || !bind_pool(c,s,*sh,nullptr,prev)) return false;
        // v1182 (knob stale-eye-skin-motion): a skinned draw on this eye's own rows also gets this eye's own previous palette (skin_motion.hpp)
        if(alt && kind==PrevMvpTable::other_last) SkinMotion::bind_previous(c);
        count(view.eye?fixed_r:fixed_l);
        return true;
    }
    // The shadowed cb2 with its previous rows (and, for a placed weapon, its current rows) replaced, in the context's pool buffer.
    // A current-only layout has no previous rows: `prev_rows` may be null and scatter writes nothing there.
public:   // reflect_rows: tests/object_motion_check.cpp
    // 2026-11-28 (user, DOTO headset v145838: "the Voltaic on the right forearm is still in the wrong place: just mirror the native left forearm's
    // position"): a rotation cannot mirror a one-sided gun (v145821-v145827 turned it z180 and shifted it 19 mm: the right place for its body,
    // the wrong side for its rail and bracer). A draw placed through a reflected target (Result::reflect) gets the rest of its model state
    // reflected the same way: the model rows the vertex shader takes world normals, tangents and position from (cb_modelmatrix * q) and the
    // material's own mirrored-model sign (cb_modelmtxinverted, the pixel shader's +1/-1 on the normal map's Y, negated); DrawScope flips the
    // rasterizer's front face around the draw and gives the pixel shader the same copy. Shaders without those rows (depth, shadow) need none.
    static void reflect_rows(std::uint64_t mirror,const weapon_draw::Mat& q,UINT size,float* out) noexcept {
        tl_reflected_=true;mirror_stats_[0].fetch_add(1,std::memory_order_relaxed);
        if(!(mirror&(1ull<<63))) {mirror_stats_[1].fetch_add(1,std::memory_order_relaxed);return;}   // no record of the shader's rows
        const unsigned rows[3]={static_cast<unsigned>(mirror&255),static_cast<unsigned>(mirror>>8&255),static_cast<unsigned>(mirror>>16&255)};
        if(rows[0]!=absent && rows[1]!=absent && rows[2]!=absent && (std::max({rows[0],rows[1],rows[2]})+1)*16<=size) {
            double m[3][4];for(unsigned r=0;r<3;++r) for(unsigned k=0;k<4;++k) m[r][k]=out[rows[r]*4+k];
            for(unsigned r=0;r<3;++r) for(unsigned k=0;k<4;++k) {
                double v=m[r][3]*q[static_cast<std::size_t>(12+k)];for(unsigned j=0;j<3;++j) v+=m[r][j]*q[static_cast<std::size_t>(j*4+k)];
                out[rows[r]*4+k]=static_cast<float>(v);
            }
            mirror_stats_[2].fetch_add(1,std::memory_order_relaxed);
        }
        const unsigned sign=static_cast<unsigned>(mirror>>32&0xffff);
        if(sign!=0xffff && sign%4==0 && sign+4<=size) {out[sign/4]=-out[sign/4];mirror_stats_[3].fetch_add(1,std::memory_order_relaxed);}
    }
private:
    static bool bind_pool(ID3D11DeviceContext* c,ContextState& s,const Shadow& sh,const float* cur_rows,const float* prev_rows,const weapon_draw::Result* by=nullptr) noexcept {
        const unsigned t=s.type;
        if(!map_[t] || !unmap_[t] || !set_cb_[t] || (!s.pool && !make_pool(c,s))) return false;
        D3D11_MAPPED_SUBRESOURCE m{};
        if(FAILED(map_[t](c,s.pool,0,D3D11_MAP_WRITE_DISCARD,0,&m)) || !m.pData) {count(pool_fail);return false;}
        auto* out=static_cast<float*>(m.pData);std::memcpy(out,sh.data,sh.size);
        if(cur_rows) scatter_cur(s.layout,cur_rows,out);
        scatter(s.layout,prev_rows,out);
        if(cur_rows && by && by->reflect) reflect_rows(s.mirror,by->q,sh.size,out);
        unmap_[t](c,s.pool,0);
        // The census must know the pool buffer is now at VS b2 (the draw hook's restore below reports the game's buffer again).
        if(const auto observe=wide_direct_cb_observer.load(std::memory_order_relaxed)) observe(c,2,1,&s.pool);
        set_cb_[t](c,2,1,&s.pool);
        return true;
    }
    // Probe (build/weapon-draw-probe): near draws and every draw the placement looked at: the tag's eye, the placement's result, and the model
    // matrix (3 rows of inverse(VP) * cb2 rows) under the eye it certified (else the tag's), 64 per eye and render.
    static void probe_draw(const View& view,const float* cur,const Shadow& sh,const ContextState& s,const weapon_draw::Result& r) noexcept {
        if(view.eye>1) return;
        const weapon_draw::Views* views=any_cached_views(view.frame);
        std::lock_guard<std::mutex> lock(probe_mutex_);
        if(probe_text_.size()>(24u<<20)) return;
        if(probe_frame_[view.eye]!=view.frame) {probe_frame_[view.eye]=view.frame;probe_in_frame_[view.eye]=0;}
        if(++probe_in_frame_[view.eye]>64) return;
        const unsigned eye_used=r.eye>=0?static_cast<unsigned>(r.eye):view.eye;
        char line[640];
        int n=std::snprintf(line,sizeof line,"D,%u,%u,%x,%u,%.3f,%u,%d,%d",view.frame,view.eye,static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(s.vs)>>4),sh.size/16,cur[15],static_cast<unsigned>(r.stage),r.side,r.eye);
        if(views && views->ok[eye_used]) {
            const auto m=weapon_draw::Place::model_rows(views->inv[eye_used].data(),cur);
            for(std::size_t k=0;k<12 && n>0 && n<600;++k) n+=std::snprintf(line+n,sizeof line-static_cast<std::size_t>(n),",%.5f",m[k]);
        }
        if(n>0 && n<620) {line[n]='\n';probe_text_.append(line,static_cast<std::size_t>(n)+1);count(weapon_probe_lines);}
    }
    // The two eye views' view-projections of an engine frame, and per side the previous published render's (0: none), built once per
    // frame from the eye records; null until both eyes' records of the frame exist.
    static const weapon_draw::Views* cached_views(std::uint32_t frame,std::uint32_t previous0,std::uint32_t previous1) noexcept {
        ViewsEntry& entry=views_cache_[frame&7];
        if(entry.ready.load(std::memory_order_acquire)!=frame+1 || entry.previous0!=previous0 || entry.previous1!=previous1) return nullptr;
        if(views_versioned.load(std::memory_order_relaxed) && entry.ver!=record_versions(frame,previous0,previous1)) return nullptr;   // v1366: a record changed
        return &entry.views;
    }
    // v1366: the versions of the records a Views entry reads (its frame and the two previous publishes), packed; rec_ver_ is bumped by store().
    inline static std::array<std::atomic<std::uint32_t>,8> rec_ver_{};
    static std::uint64_t record_versions(std::uint32_t frame,std::uint32_t previous0,std::uint32_t previous1) noexcept {
        const auto v=[](std::uint32_t f) -> std::uint64_t {return f?rec_ver_[f&7].load(std::memory_order_acquire)&0x1fffffu:0u;};
        return v(frame)|(v(previous0)<<21)|(v(previous1)<<42);
    }
    // The frame's built views whatever the previous-render key was (the probe's diagnostic model matrices only need the current ones).
    static const weapon_draw::Views* any_cached_views(std::uint32_t frame) noexcept {
        ViewsEntry& entry=views_cache_[frame&7];
        return entry.ready.load(std::memory_order_acquire)==frame+1?&entry.views:nullptr;
    }
    static const weapon_draw::Views* weapon_views(std::uint32_t frame,std::uint32_t previous0,std::uint32_t previous1) noexcept {        if(const auto* cached=cached_views(frame,previous0,previous1)) return cached;
        std::lock_guard<std::mutex> build(views_cache_mutex_);
        if(const auto* cached=cached_views(frame,previous0,previous1)) return cached;
        ViewsEntry& entry=views_cache_[frame&7];
        entry.ready.store(0,std::memory_order_release);
        weapon_draw::Views v{};
        const std::uint32_t previous[2]={previous0,previous1};
        std::uint64_t ver{};
        {
            std::lock_guard<std::mutex> lock(views_mutex_);
            ver=record_versions(frame,previous0,previous1);   // v1366: under the records' lock, before they are read
            for(unsigned e=0;e<2;++e) for(const auto& r:eye_records_[e]) if(r.valid) {
                if(r.frame==frame) {v.vp[e]=weapon_draw::widen(r.m[2]);v.ok[e]=weapon_draw::inverse(v.vp[e],v.inv[e]);}
                for(unsigned s=0;s<2;++s) if(previous[s] && r.frame==previous[s]) {
                    v.prev_frame[s]=previous[s];
                    v.prev_vp[s][e]=weapon_draw::widen(r.m[2]);
                    v.prev_ok[s][e]=weapon_draw::inverse(v.prev_vp[s][e],v.prev_inv[s][e]);
                }
            }
        }
        if(!v.ok[0] || !v.ok[1]) return nullptr;
        entry.previous0=previous0;entry.previous1=previous1;entry.views=v;entry.ver=ver;
        entry.ready.store(frame+1,std::memory_order_release);
        return &entry.views;
    }
    inline static thread_local bool tl_unread_{};   // v1306 diagnostics: this draw wrote scene depth with no readable VS layout
public:
    static bool draw_unread() noexcept {return tl_unread_;}
    inline static thread_local bool tl_placed_{};   // v1307: this draw was placed in a hand (a held thing's draw, any pass)
    static bool draw_placed() noexcept {return tl_placed_;}
    inline static thread_local bool tl_reflected_{};   // 2026-11-28: this draw's rows were placed through a reflection (reflect_rows)
    // [reflected draws, no shader record, model rows rewritten, mirrored sign negated, front face flipped, flip failed, pixel shader given the copy,
    // pixel shader b2 another buffer]
    inline static std::array<std::atomic<std::uint64_t>,8> mirror_stats_{};
    static bool mirror_ready() noexcept {return mirror_fn_!=nullptr;}   // the proxy records the rows a reflected draw needs
    // 2026-11-28 sim diagnostics (diagnostics on): where this session's draws leave the path, reset at each StartProbe (the DOTO sim's gameplay
    // session is a second session in the same process). [object motion off, no context slot, no VS layout, prepared, near, no_views, placed,
    // of them on the body side (belt items, hip guns, parked copies)]
    inline static std::array<std::atomic<std::uint64_t>,8> session_why_{};inline static std::atomic<std::uint64_t> frame_resets_{};
    static void session_why(unsigned i) noexcept {if(weapon_perf::enabled()) session_why_[i].fetch_add(1,std::memory_order_relaxed);}
    static void session_begin() noexcept {for(auto& c:session_why_) c.store(0,std::memory_order_relaxed);}
    static std::string mirror_json() {std::string o="[";for(unsigned i=0;i<mirror_stats_.size();++i) o+=(i?",":"")+std::to_string(mirror_stats_[i].load());return o+"]";}
    // v1317: the VS this context draws with has a reflected per-instance layout (ObjectMotion can read and retarget its rows); after DrawScope
    static bool draw_has_layout(ID3D11DeviceContext* c) noexcept {const ContextState* s=state(c);return s && s->layout;}
private:
    static ContextState* before(ID3D11DeviceContext* c) noexcept {
        tl_unread_=false;tl_placed_=false;tl_reflected_=false;
        if(!on()) {session_why(0);return nullptr;}
        ContextState* s=state(c);
        if(s) {   // 2026-11-28: what this context bound while the hooks were off (between sessions) is unknown: forget it until bound again
            const unsigned ep=epoch_.load(std::memory_order_relaxed);
            if(s->vs_epoch!=ep) {s->vs=nullptr;s->layout=0;s->mirror=0;}
            if(s->cb_epoch[0]!=ep) s->cb[0]=nullptr;
            if(s->cb_epoch[1]!=ep) s->cb[1]=nullptr;
            if(s->view_epoch!=ep) s->view_valid=false;
        }
        if(!s || !s->layout) session_why(s?2u:1u); else session_why(3);
        if(!s || !s->layout) {if(s && alternate() && RigMask::draw_is_rig() && RigMask::target_wanted()) alt_rig_early_[3].fetch_add(1,std::memory_order_relaxed);if(s && alternate() && RigMask::draw_depth() && !RigMask::draw_is_rig()) {depth_unread_[0].fetch_add(1,std::memory_order_relaxed);note_unread_vs(s->vs);tl_unread_=true;}return nullptr;}   // v1295: rig_no_retarget[3]
        const auto t=__rdtsc();
        const bool bound=prepare(c,*s);
        if(bound) set_cb_[s->type](c,2,1,&s->pool);
        count(ticks,__rdtsc()-t);
        return bound?s:nullptr;
    }

    template<int I> static void STDMETHODCALLTYPE set_vs_hook(ID3D11DeviceContext* c,ID3D11VertexShader* vs,ID3D11ClassInstance* const* classes,UINT n) {
        ctx_probe::note(c,ctx_probe::Kind::set_vs,_ReturnAddress());
        // Bookkeeping first (every call, including one the wide filter elides), then the filter on the forwarded arguments.
        const bool skip=observe_then_filter([&] {
            const unsigned ep=epoch_.load(std::memory_order_relaxed);
            if(ContextState* s=state(c);s && (vs!=s->vs || s->vs_epoch!=ep)) {s->vs=vs;s->layout=vs?layout_(vs):0;s->mirror=vs && s->layout && mirror_fn_?mirror_fn_(vs):0;s->vs_epoch=ep;}
        },[&] {
            const auto filter=wide_vs_filter.load(std::memory_order_relaxed);
            return filter && filter(c,vs,classes,n);
        });
        if(!skip) set_vs_[I](c,vs,classes,n);
    }
    // b1/b2 as the game binds them; a range that does not start at the buffer's first constant is never shadowed.
    static void track(ID3D11DeviceContext* c,UINT start,UINT n,ID3D11Buffer* const* buffers,const UINT* first) noexcept {
        if(start>2 || start+n<2) return;
        ContextState* s=state(c);
        if(!s) return;
        for(UINT i=0;i<n;++i) if(start+i==1 || start+i==2) {
            ID3D11Buffer* b=buffers && !(first && first[i])?buffers[i]:nullptr;
            if(start+i==1 && b && b!=s->cb[0] && !learned(b)) learn(b,view_kind);
            s->cb[start+i-1]=b;s->cb_epoch[start+i-1]=epoch_.load(std::memory_order_relaxed);
        }
    }
    template<int I> static void STDMETHODCALLTYPE set_cb_hook(ID3D11DeviceContext* c,UINT start,UINT n,ID3D11Buffer* const* buffers) {
        ctx_probe::note(c,ctx_probe::Kind::set_cb,_ReturnAddress());
        // ObjectMotion forwards the game's pointers unchanged here; the filter compares exactly those. Its own pool binds are
        // reported through wide_direct_cb_observer.
        const bool skip=observe_then_filter([&] {track(c,start,n,buffers,nullptr);},[&] {
            const auto filter=wide_cb_filter.load(std::memory_order_relaxed);
            return filter && filter(c,start,n,buffers);
        });
        if(!skip) set_cb_[I](c,start,n,buffers);
    }
    template<int I> static void STDMETHODCALLTYPE set_cb1_hook(ID3D11DeviceContext1* c,UINT start,UINT n,ID3D11Buffer* const* buffers,const UINT* first,const UINT* num) {
        ctx_probe::note(c,ctx_probe::Kind::set_cb,_ReturnAddress());
        if(const auto observe=wide_cb1_observer.load(std::memory_order_relaxed))
            observe(reinterpret_cast<ID3D11DeviceContext*>(c),start,n,buffers,first,num);
        track(c,start,n,buffers,first);set_cb1_[I](c,start,n,buffers,first,num);
    }
    template<int I> static HRESULT STDMETHODCALLTYPE map_hook(ID3D11DeviceContext* c,ID3D11Resource* r,UINT sub,D3D11_MAP type,UINT flags,D3D11_MAPPED_SUBRESOURCE* out) {
        ctx_probe::note(c,ctx_probe::Kind::map,_ReturnAddress());
        const HRESULT hr=map_[I](c,r,sub,type,flags,out);
        if(SUCCEEDED(hr) && type==D3D11_MAP_WRITE_DISCARD && out && out->pData && r && on())
            if(Learned* e=shadowed(r)) pending_[pending_next_++&3]={c,r,out->pData,e};
        if(SUCCEEDED(hr) && (type==D3D11_MAP_WRITE_DISCARD || type==D3D11_MAP_WRITE_NO_OVERWRITE) && out && out->pData && r && instance_place.load(std::memory_order_relaxed) && alternate())
            if(const UINT bytes=instance_buffer_bytes(r)) tl_inst_={c,r,out->pData,bytes};   // v1308
        return hr;
    }
    template<int I> static void STDMETHODCALLTYPE unmap_hook(ID3D11DeviceContext* c,ID3D11Resource* r,UINT sub) {
        ctx_probe::note(c,ctx_probe::Kind::unmap,_ReturnAddress());
        if(r) for(auto& p:pending_) if(p.resource==r && p.context==c) {p.resource=nullptr;written(c,r,p.data,*p.entry);break;}
        if(r && tl_inst_.r==r && tl_inst_.c==c) {place_instances(c,r,tl_inst_.data,tl_inst_.bytes,map_[I],unmap_[I]);tl_inst_={};}   // v1308: before the engine's data leaves
        unmap_[I](c,r,sub);
    }
    template<int I> static void STDMETHODCALLTYPE update_hook(ID3D11DeviceContext* c,ID3D11Resource* r,UINT sub,const D3D11_BOX* box,const void* src,UINT rp,UINT dp) {
        ctx_probe::note(c,ctx_probe::Kind::update,_ReturnAddress());
        if(!box && src && r && on()) if(Learned* e=shadowed(r)) written(c,r,src,*e);
        update_[I](c,r,sub,box,src,rp,dp);
    }
    template<int I> static void STDMETHODCALLTYPE update1_hook(ID3D11DeviceContext1* c,ID3D11Resource* r,UINT sub,const D3D11_BOX* box,const void* src,UINT rp,UINT dp,UINT flags) {
        ctx_probe::note(c,ctx_probe::Kind::update,_ReturnAddress());
        if(!box && src && r && on()) if(Learned* e=shadowed(r)) written(c,r,src,*e);
        update1_[I](c,r,sub,box,src,rp,dp,flags);
    }

    // v1308 (weapon_draw::Place::place_world): the engine's direct-instancing record buffer (ro_directinstancebuffer: dynamic structured SRV,
    // 96-byte records = 6 float4 world rows, current then previous) is mapped each frame; a record that is a held thing's part is placed in the
    // drawn hand before the Unmap. Recognised by its description (cached per buffer). build/no-instance-place: off.
    inline static std::atomic<bool> instance_place{true};
    struct InstMap {ID3D11DeviceContext* c{};ID3D11Resource* r{};void* data{};UINT bytes{};};
    static thread_local InstMap tl_inst_;
    inline static std::array<std::atomic<std::uintptr_t>,256> inst_seen_{};inline static std::array<std::atomic<std::uint32_t>,256> inst_bytes_{};
    inline static std::atomic<std::uint64_t> inst_maps_{},inst_records_{};inline static std::array<std::atomic<std::uint64_t>,2> inst_placed_{},inst_order_{};
    static UINT instance_buffer_bytes(ID3D11Resource* r) noexcept {
        const auto k=reinterpret_cast<std::uintptr_t>(r);const std::size_t i=(k>>4)*0x9e3779b97f4a7c15ull>>56;
        if(inst_seen_[i].load(std::memory_order_acquire)==k) return inst_bytes_[i].load(std::memory_order_relaxed);
        UINT bytes=0;D3D11_RESOURCE_DIMENSION dim{};r->GetType(&dim);
        if(dim==D3D11_RESOURCE_DIMENSION_BUFFER) {D3D11_BUFFER_DESC d{};static_cast<ID3D11Buffer*>(r)->GetDesc(&d);
            if(d.StructureByteStride==96 && (d.MiscFlags&D3D11_RESOURCE_MISC_BUFFER_STRUCTURED) && (d.BindFlags&D3D11_BIND_SHADER_RESOURCE) && d.Usage==D3D11_USAGE_DYNAMIC && d.ByteWidth<=96*4096) bytes=d.ByteWidth;}
        inst_bytes_[i].store(bytes,std::memory_order_relaxed);inst_seen_[i].store(k,std::memory_order_release);   // ponytail: a released buffer's address reused by another buffer keeps the old answer
        return bytes;
    }
    // v1310: per engine instance buffer, a mirror (same shape) holding only the records placed as held parts, the others zeroed (degenerate:
    // no pixel). RigMask binds it for the mask replay of an instanced held mesh (swap_instances), so world instances batched with a held part
    // (the bolt mesh with the world's bolts) stay out of the held class. build/no-instance-mirror: the v1309 whole-draw mark (twin only).
    // v1315: + the held records (index, 24 floats each, as rewritten) and the rig target's two slice copies (instance_target_views)
    struct Mirror {ID3D11Resource* engine{};Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;UINT bytes{};bool held{};std::uint64_t used{};
        std::vector<UINT> index;std::vector<float> rows;std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>,2> slice;std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>,2> slice_view;UINT slice_bytes{};
        // v1316: the fill (every record, held ones placed), the held records as the fill placed them with their hand and current half, the
        // publish the fill placed them at and the publish `rows`/`data` now hold, and the copy the engine's draw reads when a newer publish came
        std::vector<std::uint8_t> data;std::vector<float> fill_rows;std::vector<std::uint8_t> side,order;std::uint32_t fill_frame{},rows_frame{};
        std::vector<weapon_draw::Mat> local,model;std::vector<std::uint8_t> local_ok;   // v1317: each held record's place on its hand at the fill, and that hand's thing
        Microsoft::WRL::ComPtr<ID3D11Buffer> draw;Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> draw_view;UINT draw_bytes{};};
    static std::array<Mirror,8> mirrors_;inline static std::mutex mirror_m_;inline static std::uint64_t mirror_use_{};
    inline static std::atomic<bool> instance_mirror{true};inline static std::atomic<std::uint64_t> mirror_fills_{},mirror_failures_{};
    static void fill_mirror(ID3D11DeviceContext* c,ID3D11Resource* r,const void* data,UINT bytes,const std::uint8_t* held,bool any,Map map,Unmap unmap,
                            const std::vector<std::uint8_t>& sides,const std::vector<std::uint8_t>& order,std::uint32_t frame,
                            const std::vector<weapon_draw::Mat>& locals,const std::vector<weapon_draw::Mat>& models,const std::vector<std::uint8_t>& local_ok) noexcept {
        try {
            std::lock_guard<std::mutex> lock(mirror_m_);
            Mirror* m=nullptr;for(auto& e:mirrors_) if(e.engine==r) {m=&e;break;}
            if(!any) {if(m) m->held=false;return;}
            if(!m) {Mirror* old=&mirrors_[0];for(auto& e:mirrors_) {if(!e.engine) {old=&e;break;}if(e.used<old->used) old=&e;}m=old;*m=Mirror{};m->engine=r;}
            m->used=++mirror_use_;
            if(!m->buffer || m->bytes!=bytes) {
                m->buffer.Reset();m->view.Reset();m->bytes=0;
                ID3D11Device* device{};c->GetDevice(&device);if(!device) {mirror_failures_.fetch_add(1,std::memory_order_relaxed);return;}
                D3D11_BUFFER_DESC d{};d.ByteWidth=bytes;d.Usage=D3D11_USAGE_DYNAMIC;d.BindFlags=D3D11_BIND_SHADER_RESOURCE;d.CPUAccessFlags=D3D11_CPU_ACCESS_WRITE;
                d.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;d.StructureByteStride=96;
                D3D11_SHADER_RESOURCE_VIEW_DESC v{};v.Format=DXGI_FORMAT_UNKNOWN;v.ViewDimension=D3D11_SRV_DIMENSION_BUFFER;v.Buffer.FirstElement=0;v.Buffer.NumElements=bytes/96;
                const bool ok=SUCCEEDED(device->CreateBuffer(&d,nullptr,&m->buffer)) && SUCCEEDED(device->CreateShaderResourceView(m->buffer.Get(),&v,&m->view));
                device->Release();
                if(!ok) {m->buffer.Reset();m->view.Reset();mirror_failures_.fetch_add(1,std::memory_order_relaxed);return;}
                m->bytes=bytes;
            }
            D3D11_MAPPED_SUBRESOURCE out{};   // the original Map/Unmap (this context's kind): our own buffer never reaches the hooks
            if(FAILED(map(c,m->buffer.Get(),0,D3D11_MAP_WRITE_DISCARD,0,&out)) || !out.pData) {m->held=false;mirror_failures_.fetch_add(1,std::memory_order_relaxed);return;}
            auto* dst=static_cast<std::uint8_t*>(out.pData);const auto* src=static_cast<const std::uint8_t*>(data);
            m->index.clear();m->rows.clear();m->side=sides;m->order=order;m->fill_frame=m->rows_frame=frame;   // v1316
            m->local=locals;m->model=models;m->local_ok=local_ok;   // v1317
            m->data.assign(static_cast<const std::uint8_t*>(data),static_cast<const std::uint8_t*>(data)+bytes);
            for(UINT k=0;k<bytes/96;++k) {if(held[k]) {std::memcpy(dst+k*96ull,src+k*96ull,96);m->index.push_back(k);const auto* f=reinterpret_cast<const float*>(src+k*96ull);m->rows.insert(m->rows.end(),f,f+24);}
                else std::memset(dst+k*96ull,0,96);}
            unmap(c,m->buffer.Get(),0);
            m->fill_rows=m->rows;   // v1316
            m->held=true;mirror_fills_.fetch_add(1,std::memory_order_relaxed);
        } catch(...) {mirror_failures_.fetch_add(1,std::memory_order_relaxed);}
    }
public:
    // v1310: the held-only mirror of this engine instance buffer when its newest fill held a placed part (AddRef'd; the caller releases), else null
    // v1316: with `c`, a mirror whose records were placed again at a newer publish (current_instances) is rewritten on that context first
    static ID3D11ShaderResourceView* held_instance_view(ID3D11Resource* r,ID3D11DeviceContext* c=nullptr) noexcept {
        if(!r || !instance_mirror.load(std::memory_order_relaxed)) return nullptr;
        try {
            std::lock_guard<std::mutex> lock(mirror_m_);
            for(auto& e:mirrors_) if(e.engine==r) {
                if(!e.held || !e.view) return nullptr;
                if(c && e.rows_frame!=e.fill_frame && !e.index.empty()) {
                    const unsigned t=c->GetType()==D3D11_DEVICE_CONTEXT_IMMEDIATE?1u:0u;D3D11_MAPPED_SUBRESOURCE out{};
                    if(!map_[t] || !unmap_[t] || FAILED(map_[t](c,e.buffer.Get(),0,D3D11_MAP_WRITE_DISCARD,0,&out)) || !out.pData) {inst_redraw_[3].fetch_add(1,std::memory_order_relaxed);return nullptr;}
                    auto* dst=static_cast<std::uint8_t*>(out.pData);std::memset(dst,0,e.bytes);
                    for(std::size_t i=0;i<e.index.size();++i) std::memcpy(dst+e.index[i]*96ull,e.rows.data()+i*24,96);
                    unmap_[t](c,e.buffer.Get(),0);
                }
                e.view->AddRef();return e.view.Get();
            }
        } catch(...) {}
        return nullptr;
    }
    // v1316: this engine instance buffer's newest fill holds placed held records
    static bool mirrored(ID3D11Resource* r) noexcept {
        if(!r || !instance_mirror.load(std::memory_order_relaxed)) return false;
        std::lock_guard<std::mutex> lock(mirror_m_);
        for(const auto& e:mirrors_) if(e.engine==r) return e.held && !e.index.empty();
        return false;
    }
    // v1316 (user, v1315: with a summoned copy the ring and bolt of BOTH crossbows trail them; alone, the crossbow is perfect): a fill placed at
    // an older publish than the draw's (the engine fills its instance buffer before the render's Begin publishes this render's hands) leaves the
    // parts one frame of hand motion behind the weapon body, which is placed at its draw with the newest publish. The engine's draw of a held
    // mesh now reads a copy of the fill with each held record carried by its hand to the draw's publish (Place::carry: B_now * inverse(B_fill),
    // Place::latest_frame(), the body's rule), once per publish per fill; the mask mirror and the rig-target slices take the same rows.
    // AddRef'd; null when the fill's placement is current (or nothing to carry). build/legacy-instance-fill-place: v1315.
    inline static std::atomic<bool> instance_redraw{true};
    inline static std::array<std::atomic<std::uint64_t>,5> inst_carry_fail_{};   // v1317: a record kept at its fill's placement: [publish gone, hand not bound, another thing, republished, no place at the fill]
    inline static std::array<std::atomic<std::uint64_t>,4> inst_lag_{},inst_redraw_{};   // lag: draws whose fill was placed at [0] this publish, [1] one before, [2] older, [3] newer; redraw: [0] copies, [1] records placed again, [2] kept (no match), [3] failures
    static ID3D11ShaderResourceView* current_instances(ID3D11DeviceContext* c,ID3D11Resource* r) noexcept {
        if(!c || !r || !instance_redraw.load(std::memory_order_relaxed)) return nullptr;
        const unsigned t=c->GetType()==D3D11_DEVICE_CONTEXT_IMMEDIATE?1u:0u;
        if(!map_[t] || !unmap_[t]) return nullptr;
        const std::uint32_t frame=weapon_draw::Place::latest_frame();
        try {
            std::lock_guard<std::mutex> lock(mirror_m_);
            Mirror* m=nullptr;for(auto& e:mirrors_) if(e.engine==r) {m=&e;break;}
            if(!m || !m->held || !m->buffer || m->index.empty() || m->data.size()<m->bytes || m->fill_rows.size()!=m->index.size()*24 || m->side.size()!=m->index.size() ||
               m->local.size()!=m->index.size() || m->model.size()!=m->index.size() || m->local_ok.size()!=m->index.size()) return nullptr;
            const std::int64_t lag=static_cast<std::int64_t>(frame)-static_cast<std::int64_t>(m->fill_frame);
            inst_lag_[lag==0?0:lag==1?1:lag>1?2:3].fetch_add(1,std::memory_order_relaxed);
            if(lag==0) return nullptr;
            if(m->rows_frame!=frame) {   // every draw of this publish reads one placement
                for(std::size_t i=0;i<m->index.size();++i) {
                    const unsigned order=m->order[i];
                    weapon_draw::Mat mm=weapon_draw::identity(),pp=weapon_draw::identity();
                    // v1317: the record's place on its hand taken at the fill (no look-up of the fill's publish, which may be gone by a late draw)
                    const unsigned why=m->local_ok[i]?weapon_draw::Place::at_hand(m->side[i],frame,m->local[i],m->model[i],mm,pp):5u;
                    if(why) {inst_carry_fail_[std::min(why,5u)-1].fetch_add(1,std::memory_order_relaxed);inst_redraw_[2].fetch_add(1,std::memory_order_relaxed);continue;}   // the fill's placement stays
                    float* row=m->rows.data()+i*24;
                    for(std::size_t k=0;k<12;++k) {row[(order?12:0)+k]=static_cast<float>(mm[k]);row[(order?0:12)+k]=static_cast<float>(pp[k]);}
                    std::memcpy(m->data.data()+m->index[i]*96ull,row,96);
                    inst_redraw_[1].fetch_add(1,std::memory_order_relaxed);
                }
                m->rows_frame=frame;
            }
            if(!m->draw_view || m->draw_bytes!=m->bytes) {
                m->draw.Reset();m->draw_view.Reset();m->draw_bytes=0;
                D3D11_BUFFER_DESC d{};m->buffer->GetDesc(&d);ID3D11Device* device{};c->GetDevice(&device);if(!device) {inst_redraw_[3].fetch_add(1,std::memory_order_relaxed);return nullptr;}
                D3D11_SHADER_RESOURCE_VIEW_DESC v{};v.Format=DXGI_FORMAT_UNKNOWN;v.ViewDimension=D3D11_SRV_DIMENSION_BUFFER;v.Buffer.FirstElement=0;v.Buffer.NumElements=m->bytes/96;
                const bool ok=SUCCEEDED(device->CreateBuffer(&d,nullptr,&m->draw)) && SUCCEEDED(device->CreateShaderResourceView(m->draw.Get(),&v,&m->draw_view));
                device->Release();
                if(!ok) {m->draw.Reset();m->draw_view.Reset();inst_redraw_[3].fetch_add(1,std::memory_order_relaxed);return nullptr;}
                m->draw_bytes=m->bytes;
            }
            D3D11_MAPPED_SUBRESOURCE out{};   // the original Map (this context's kind): our own buffer never reaches the hooks
            if(FAILED(map_[t](c,m->draw.Get(),0,D3D11_MAP_WRITE_DISCARD,0,&out)) || !out.pData) {inst_redraw_[3].fetch_add(1,std::memory_order_relaxed);return nullptr;}
            std::memcpy(out.pData,m->data.data(),m->bytes);
            unmap_[t](c,m->draw.Get(),0);
            inst_redraw_[0].fetch_add(1,std::memory_order_relaxed);
            m->draw_view->AddRef();return m->draw_view.Get();
        } catch(...) {inst_redraw_[3].fetch_add(1,std::memory_order_relaxed);return nullptr;}
    }
    static void forget_mirrors() noexcept {std::lock_guard<std::mutex> lock(mirror_m_);mirrors_={};}
    // v1315 (user, v1313: with a summoned copy the crossbow's ring trails the weapon and catches up): an instanced held part had no rig target
    // (class 251), so the rebuilt eye moved it by motion estimates while the weapon body landed on its exact target silhouette. Its view-
    // projection sits in per-view constants the mod does not rewrite, so the retarget goes into its records: X_h = inverse(VP_h) * E_h * VP_h
    // gives VP_h * X_h * M = E_h * VP_h * M, the rows target_dual makes for a cb2 draw. X_h is affine (both projections share the depth rows;
    // checked). Per hypothesis slice h a copy of the mirror with the held records moved by X_h (the rest zeroed), written on the draw's own
    // context right at the draw (E of the Setup this render runs under). views: AddRef'd. false: no target, the part stays class 251.
    inline static std::atomic<bool> instance_target{true};
    inline static std::array<std::atomic<std::uint64_t>,5> inst_target_{};   // [0] ok, [1] no Setup for a slice, [2] X not affine, [3] no mirror, [4] buffer or map failed
    static bool instance_target_views(ID3D11DeviceContext* c,ID3D11Resource* r,ID3D11ShaderResourceView* (&views)[2]) noexcept {
        views[0]=views[1]=nullptr;
        if(!c || !r || !instance_target.load(std::memory_order_relaxed)) return false;
        const unsigned t=c->GetType()==D3D11_DEVICE_CONTEXT_IMMEDIATE?1u:0u;
        if(!map_[t] || !unmap_[t]) {inst_target_[4].fetch_add(1,std::memory_order_relaxed);return false;}
        const LatestOf& latest=latest_of_cached();
        rig_target::M4 x[2]{};
        for(unsigned h=0;h<2;++h) {
            if(!latest.ok[h]) {inst_target_[1].fetch_add(1,std::memory_order_relaxed);return false;}
            if(!rig_target::record_retarget(latest.e[h],latest.vp[h],x[h])) {inst_target_[2].fetch_add(1,std::memory_order_relaxed);return false;}
        }
        try {
            std::lock_guard<std::mutex> lock(mirror_m_);
            Mirror* m=nullptr;for(auto& e:mirrors_) if(e.engine==r) {m=&e;break;}
            if(!m || !m->held || !m->buffer || m->index.empty()) {inst_target_[3].fetch_add(1,std::memory_order_relaxed);return false;}
            if(m->slice_bytes!=m->bytes || !m->slice_view[0] || !m->slice_view[1]) {
                m->slice={};m->slice_view={};m->slice_bytes=0;
                D3D11_BUFFER_DESC d{};m->buffer->GetDesc(&d);ID3D11Device* device{};c->GetDevice(&device);if(!device) {inst_target_[4].fetch_add(1,std::memory_order_relaxed);return false;}
                D3D11_SHADER_RESOURCE_VIEW_DESC v{};v.Format=DXGI_FORMAT_UNKNOWN;v.ViewDimension=D3D11_SRV_DIMENSION_BUFFER;v.Buffer.FirstElement=0;v.Buffer.NumElements=m->bytes/96;
                bool ok=true;for(unsigned h=0;h<2 && ok;++h) ok=SUCCEEDED(device->CreateBuffer(&d,nullptr,&m->slice[h])) && SUCCEEDED(device->CreateShaderResourceView(m->slice[h].Get(),&v,&m->slice_view[h]));
                device->Release();
                if(!ok) {m->slice={};m->slice_view={};inst_target_[4].fetch_add(1,std::memory_order_relaxed);return false;}
                m->slice_bytes=m->bytes;
            }
            for(unsigned h=0;h<2;++h) {
                D3D11_MAPPED_SUBRESOURCE out{};   // the original Map (this context's kind): our own buffer never reaches the hooks
                if(FAILED(map_[t](c,m->slice[h].Get(),0,D3D11_MAP_WRITE_DISCARD,0,&out)) || !out.pData) {inst_target_[4].fetch_add(1,std::memory_order_relaxed);return false;}
                auto* dst=static_cast<std::uint8_t*>(out.pData);std::memset(dst,0,m->bytes);
                for(std::size_t i=0;i<m->index.size();++i) rig_target::move_record(x[h],m->rows.data()+i*24,reinterpret_cast<float*>(dst+m->index[i]*96ull));
                unmap_[t](c,m->slice[h].Get(),0);
            }
            for(unsigned h=0;h<2;++h) {views[h]=m->slice_view[h].Get();views[h]->AddRef();}
            inst_target_[0].fetch_add(1,std::memory_order_relaxed);
            return true;
        } catch(...) {inst_target_[4].fetch_add(1,std::memory_order_relaxed);return false;}
    }
    static bool mirror_on() noexcept {return instance_mirror.load(std::memory_order_relaxed);}
private:
    static void place_instances(ID3D11DeviceContext* c,ID3D11Resource* r,void* data,UINT bytes,Map map,Unmap unmap) noexcept {
        if(!data || !weapon_draw::Place::published()) return;
        inst_maps_.fetch_add(1,std::memory_order_relaxed);
        thread_local std::array<std::uint8_t,4096> held{};bool any=false;
        thread_local std::vector<std::uint8_t> sides,orders;sides.clear();orders.clear();   // v1316: per held record its hand and current half
        thread_local std::vector<weapon_draw::Mat> locals,models;thread_local std::vector<std::uint8_t> local_ok;locals.clear();models.clear();local_ok.clear();   // v1317
        const std::uint32_t frame=weapon_draw::Place::latest_frame();   // v1316: one publish for the whole fill (recorded with it)
        const UINT n=std::min<UINT>(bytes/96,4096u);
        // v1316: the mapped memory (write-combined: slow to read) is read once; the records are placed in a copy, the held ones written back
        thread_local std::vector<std::uint8_t> copy;copy.assign(static_cast<const std::uint8_t*>(data),static_cast<const std::uint8_t*>(data)+n*96ull);
        auto* f=reinterpret_cast<float*>(copy.data());
        for(UINT k=0;k<n;++k) held[k]=0;
        for(UINT k=0;k<n;++k,f+=24) {
            if(!std::isfinite(f[3]) || !std::isfinite(f[7]) || !std::isfinite(f[11])) continue;
            for(unsigned order=0;order<2;++order) {   // current rows first (the shader's member order); the other half tried once, counted
                float* cur=f+(order?12:0);float* prv=f+(order?0:12);
                weapon_draw::Mat m=weapon_draw::identity(),p=weapon_draw::identity();
                for(std::size_t i=0;i<12;++i) {m[i]=cur[i];p[i]=prv[i];}
                const int side=weapon_draw::Place::place_world(m,p,frame);
                if(side<0) continue;
                sides.push_back(static_cast<std::uint8_t>(side));orders.push_back(static_cast<std::uint8_t>(order));
                {weapon_draw::Mat b{},model{},inv_b{};const bool ok=weapon_draw::Place::bound_of(frame,static_cast<unsigned>(side),b,model) && weapon_draw::inverse(b,inv_b);   // v1317
                 locals.push_back(ok?weapon_draw::mul(inv_b,m):weapon_draw::identity());models.push_back(model);local_ok.push_back(ok?1:0);}
                for(std::size_t i=0;i<12;++i) {cur[i]=static_cast<float>(m[i]);prv[i]=static_cast<float>(p[i]);}
                std::memcpy(static_cast<std::uint8_t*>(data)+k*96ull,f,96);   // the engine's buffer gets the placed record
                inst_placed_[static_cast<unsigned>(side)].fetch_add(1,std::memory_order_relaxed);inst_order_[order].fetch_add(1,std::memory_order_relaxed);
                held[k]=1;any=true;
                break;
            }
        }
        inst_records_.fetch_add(n,std::memory_order_relaxed);
        if(instance_mirror.load(std::memory_order_relaxed)) fill_mirror(c,r,copy.data(),n*96,held.data(),any,map,unmap,sides,orders,frame,locals,models,local_ok);   // v1310 (the engine's rewritten records)
    }
public:
    static std::string instance_json() {return "{\"on\":"+std::string(instance_place.load()?"true":"false")+",\"mirror\":"+std::string(instance_mirror.load()?"true":"false")+",\"mirror_fills\":"+std::to_string(mirror_fills_.load())+",\"mirror_failures\":"+std::to_string(mirror_failures_.load())+",\"swaps\":"+std::to_string(RigMask::instance_swaps())+",\"maps\":"+std::to_string(inst_maps_.load())+",\"records\":"+std::to_string(inst_records_.load())+
        ",\"placed\":["+std::to_string(inst_placed_[0].load())+","+std::to_string(inst_placed_[1].load())+"],\"order\":["+std::to_string(inst_order_[0].load())+","+std::to_string(inst_order_[1].load())+"],\"target\":"+std::string(instance_target.load()?"true":"false")+",\"targets\":["+std::to_string(inst_target_[0].load())+","+std::to_string(inst_target_[1].load())+","+std::to_string(inst_target_[2].load())+","+std::to_string(inst_target_[3].load())+","+std::to_string(inst_target_[4].load())+"]"+
        ",\"redraw\":"+std::string(instance_redraw.load()?"true":"false")+",\"fill_lag\":["+std::to_string(inst_lag_[0].load())+","+std::to_string(inst_lag_[1].load())+","+std::to_string(inst_lag_[2].load())+","+std::to_string(inst_lag_[3].load())+"],\"redraws\":["+std::to_string(inst_redraw_[0].load())+","+std::to_string(inst_redraw_[1].load())+","+std::to_string(inst_redraw_[2].load())+","+std::to_string(inst_redraw_[3].load())+"]"+
        ",\"kept_why\":["+std::to_string(inst_carry_fail_[0].load())+","+std::to_string(inst_carry_fail_[1].load())+","+std::to_string(inst_carry_fail_[2].load())+","+std::to_string(inst_carry_fail_[3].load())+","+std::to_string(inst_carry_fail_[4].load())+"]}";}
private:
    static void poll() noexcept {
        ++poll_frames_;
        LARGE_INTEGER now{},frequency{};QueryPerformanceCounter(&now);QueryPerformanceFrequency(&frequency);
        if(last_poll_qpc_ && now.QuadPart-static_cast<LONGLONG>(last_poll_qpc_)<2*frequency.QuadPart) return;
        std::error_code error;
        int mode=1;
        if(std::filesystem::exists(knobs_/L"no-object-motion",error)) mode=-1;
        else if(std::ifstream knob{knobs_/L"object-motion-mode"}) knob>>mode;
        mode_.store(installed_?mode:-1,std::memory_order_relaxed);
        // v1019: the held weapon is a normal engine object by default. The tick's item advance already follows the drawn hand
        // (v1017 headset: 1.03 mm on the native pistol, 22 mm on the crossed sword, engine vs bound), while the per-draw per-eye
        // placement rewrites a near object's MVP/depth/motion vectors - the only object in the frame whose temporal inputs are
        // authored by the mod - which is what FSR/TAA turn into a black or ghosting weapon in one eye. build/weapon-draw-place
        // opts back into the round-6 binder (A/B and lab work); build/no-weapon-draw-place still forces it off.
        // v1320 (user, v1319 stereo: "the crossbow renders unstably" while performance mode glues it to the hand): on by default again - the binding
        // is exact (v1319 engine bind), placed draws carry their own submitted previous rows (v1218), held props have used this placement in stereo
        // by default since v1140, and a part goes through its place on the weapon (v1320). build/no-weapon-draw-place: off (v1319 stereo).
        const bool no_draw_place_knob=std::filesystem::exists(knobs_/L"no-weapon-draw-place",error);
        weapon_mode_.store(no_draw_place_knob?0:1,std::memory_order_relaxed);
        placed_history.store(!std::filesystem::exists(knobs_/L"no-placed-history",error),std::memory_order_relaxed); // v1218
        weapon_draw::RigidLocal::on.store(!std::filesystem::exists(knobs_/L"no-rigid-local",error),std::memory_order_relaxed); // v1223
        held_shadow_place.store(!std::filesystem::exists(knobs_/L"no-held-shadow-place",error),std::memory_order_relaxed); // v1238
        weapon_draw::Place::cull.store(!std::filesystem::exists(knobs_/L"no-weapon-near-cull",error),std::memory_order_relaxed); // v1284 (B1)
        weapon_draw::Place::child_rebase.store(!std::filesystem::exists(knobs_/L"legacy-child-place",error),std::memory_order_relaxed); // v1304
        weapon_draw::Place::kid_motion.store(!std::filesystem::exists(knobs_/L"legacy-kid-learn",error),std::memory_order_relaxed); // v1317
        weapon_draw::Place::stale_view_match.store(std::filesystem::exists(knobs_/L"stale-view-match",error),std::memory_order_relaxed); // v1320; v1365: opt-in (weapon_draw_place.hpp)
        weapon_draw::Place::stale_view_history.store(!std::filesystem::exists(knobs_/L"no-stale-view-history",error),std::memory_order_relaxed); // v1363
        record_at_exit.store(!std::filesystem::exists(knobs_/L"legacy-eye-record-entry",error),std::memory_order_relaxed); // v1366
        views_versioned.store(!std::filesystem::exists(knobs_/L"legacy-views-cache",error),std::memory_order_relaxed); // v1366
        // v1308; v1320: only with build/legacy-part-batching - since v1318 a held part is never instanced (sims: 256 records read from the mapped
        // buffer and matched every frame, 0 placed), so the record scan is pure cost
        instance_place.store(!std::filesystem::exists(knobs_/L"no-instance-place",error) && std::filesystem::exists(knobs_/L"legacy-part-batching",error),std::memory_order_relaxed);
        instance_mirror.store(!std::filesystem::exists(knobs_/L"no-instance-mirror",error),std::memory_order_relaxed); // v1310
        instance_target.store(!std::filesystem::exists(knobs_/L"no-instance-target",error),std::memory_order_relaxed); // v1315
        instance_redraw.store(!std::filesystem::exists(knobs_/L"legacy-instance-fill-place",error),std::memory_order_relaxed); // v1316
        weapon_probe_on_.store(!output_.empty() && std::filesystem::exists(knobs_/L"weapon-draw-probe",error),std::memory_order_relaxed);   // v1046: diagnostics off (empty output_) = no probe text is collected
        b1_eye_on_.store(!std::filesystem::exists(knobs_/L"no-object-motion-b1-eye",error),std::memory_order_relaxed); // v950
        alt_view_heuristic.store(std::filesystem::exists(knobs_/L"alt-view-heuristic",error),std::memory_order_relaxed); // v1199: the v1197 rules (A/B)
        if(std::ifstream tol{knobs_/L"alt-view-content-tol"}) {double f=0,r=0,fl=0;if(tol>>f>>r>>fl && f>0 && r>=1 && fl>=0) {content_fit_.store(f);content_ratio_.store(r);content_floor_.store(fl);}} // v1200
        if(std::ifstream tolerance{knobs_/L"weapon-draw-tol"}) { // "<orientation> <reach m> <identity>", for the model-matrix match
            double axes=0,reach=0,identity=0;
            if(tolerance>>axes>>reach>>identity && axes>0 && reach>0 && identity>0) {weapon_draw::Place::axes_tol.store(axes);weapon_draw::Place::reach.store(reach);weapon_draw::Place::identity_tol.store(identity);}
        }
        {
            std::string text;
            {std::lock_guard<std::mutex> lock(probe_mutex_);text.swap(probe_text_);}
            if(!text.empty() && !output_.empty()) {std::ofstream probe(output_/L"weapon-draw-probe.csv",std::ios::app|std::ios::binary);probe<<text;}
        }
        flush();
        const auto tick_now=__rdtsc();
        const double seconds=last_poll_qpc_?double(now.QuadPart-static_cast<LONGLONG>(last_poll_qpc_))/double(frequency.QuadPart):0;
        const double ns_per_tick=seconds>0?seconds*1e9/double(tick_now-last_poll_ticks_):0;
        static std::uint64_t last_ticks{},last_frames{};
        const auto spent=stats_[ticks].load(),frames=poll_frames_;
        const double us_per_frame=frames>last_frames?double(spent-last_ticks)*ns_per_tick/1000.0/double(frames-last_frames):0;
        static std::uint64_t last_weapon_ticks{};const auto weapon_spent=stats_[weapon_ticks].load();
        const double weapon_us=frames>last_frames?double(weapon_spent-last_weapon_ticks)*ns_per_tick/1000.0/double(frames-last_frames):0;last_weapon_ticks=weapon_spent;
        last_ticks=spent;last_frames=frames;last_poll_qpc_=static_cast<std::uint64_t>(now.QuadPart);last_poll_ticks_=tick_now;
        static constexpr const char* names[]={"layout_draws","motion","no_shadow","untagged","no_rows","guard_fail","fixed_left",
            "fixed_right","pool_fail","shadow_writes","oversize","view_writes","view_vp","view_v","view_none","learned_cb2","learned_view",
            "engine_motion_sum_left","engine_motion_sum_right","submitted_motion_sum_left","submitted_motion_sum_right",
            "engine_moving_left","engine_moving_right","submitted_moving_left","submitted_moving_right","corrected_left","corrected_right","camera_left","camera_right",
            "weapon_tsc_ticks_sampled","weapon_rejected","weapon_no_views","weapon_no_certificate","weapon_far_away","weapon_ambiguous",
            "weapon_unbound","weapon_placed_same_frame","weapon_placed_last_frame","weapon_placed_tagged","weapon_placed_pass",
            "weapon_placed_view0","weapon_placed_view1","weapon_label_wrong","weapon_engine_motion_sum_view0","weapon_engine_motion_sum_view1",
            "weapon_submitted_motion_sum_view0","weapon_submitted_motion_sum_view1","weapon_probe_lines","weapon_near_draws",
            "weapon_placed_current_only",
            "own_b1_agree","own_b1_disagree","own_b1_unknown","latest_b1_agree","latest_b1_disagree","latest_b1_unknown","b1_retagged","b1_lost"};
        static_assert(sizeof names/sizeof *names==ticks,"one name per counter before ticks");
        std::uint64_t proxy[5]{};
        if(proxy_stats_) proxy_stats_(proxy);
        if(output_.empty()) return;   // v1046: diagnostics off = no folder (output_/name would be relative); the throttle state above is already updated
        {   // v1283 (plan A4): the refused weapon renders' samples (first 64 of the session)
            static unsigned refused_written{};std::string lines;const unsigned n=weapon_draw::Place::refused_lines(refused_written,lines);
            if(!lines.empty()) {std::ofstream refused(output_/L"weapon-refused.jsonl",std::ios::app|std::ios::binary);refused<<lines;}
            refused_written=n;
        }
        if(const std::string trace=weapon_draw::Place::take_trace();!trace.empty()) {   // v1363: a held thing's draws (weapon_draw_place.hpp Place::trace)
            static bool header{};std::ofstream csv(output_/L"held-draw-trace.csv",header?std::ios::app|std::ios::binary:std::ios::trunc|std::ios::binary);
            if(!header) {csv<<"placed,frame,us_after_publish,eye,side,key,own_l,stage,predicted,age,cur_F_mm,cur_F_deg,cur_prior_mm,cur_prior_deg,cur_given_mm,cur_given_deg,cur_body_mm,cur_body_deg,"
                "prev_F_mm,prev_F_deg,prev_prior_mm,prev_prior_deg,prev_given_mm,prev_given_deg,prev_body_mm,prev_body_deg,pass,prev_frame,cur_pitch,cur_yaw,prev_pitch,prev_yaw\n";header=true;}
            csv<<trace;
        }
        {std::string recs;{std::lock_guard<std::mutex> lock(rec_log_m_);recs.swap(rec_log_);}   // v1364 diagnostics: eye view records (note_record)
         if(!recs.empty()) {static bool header{};std::ofstream csv(output_/L"eye-records.csv",header?std::ios::app|std::ios::binary:std::ios::trunc|std::ios::binary);
             if(!header) {csv<<"us,eye,frame,src,kind,thread,pitch,yaw,old_pitch,old_yaw\n";header=true;}csv<<recs;}}
        std::ofstream json(output_/L"object-motion.json",std::ios::trunc);
        json<<"{\"mode\":"<<mode<<",\"installed\":"<<(installed_?"true":"false")<<",\"proxy_layouts\":"<<(layout_?"true":"false")
            <<",\"proxy_shaders\":["<<proxy[0]<<','<<proxy[1]<<','<<proxy[2]<<','<<proxy[3]<<','<<proxy[4]
            <<"],\"proxy_fields\":\"created,with_previous,unstored,unhooked_devices,current_only\""
            <<",\"presents\":"<<frames<<",\"us_per_present\":"<<us_per_frame;
        for(unsigned i=0;i<ticks;++i) json<<",\""<<names[i]<<"\":"<<stats_[i].load();
        json<<",\"weapon_us_per_present\":"<<weapon_us<<",\"weapon_mode\":"<<weapon_mode_.load()<<",\"held_placing\":"<<(held_placing_.load()?1:0)<<",\"weapon_published\":"<<weapon_draw::Place::published()
            <<",\"weapon_status\":"<<weapon_status_json();
        {unsigned used=0;for(const auto& k:context_keys_) if(k.load(std::memory_order_relaxed)) ++used;   // 2026-11-28 sim diagnostics
         json<<",\"session_draws\":[";for(unsigned i=0;i<session_why_.size();++i) json<<(i?",":"")<<session_why_[i].load();
         json<<"],\"session_draws_fields\":\"off,no_context_slot,no_vs_layout,prepared,near,no_views,placed,placed_body\",\"contexts_used\":"<<used<<",\"context_slots\":"<<context_slots
             <<",\"eye_views\":["<<(eye_views_[0].load()?1:0)<<','<<(eye_views_[1].load()?1:0)<<"],\"alt_view\":"<<(alt_view_.load()?1:0)
             <<",\"hook_epoch\":"<<epoch_.load()<<",\"reenables\":"<<reenables_.load()<<",\"frame_resets\":"<<frame_resets_.load();}
        json<<",\"record_views\":["<<record_views_[0].load()<<','<<record_views_[1].load()<<']'; // v1226: right-eye views built from the eye's record [built, refused: same VP as the other eye]
        json<<",\"b1_eye_mode\":"<<(b1_eye_on_.load()?1:0)<<",\"taa_b1\":\""; // v950: eyes' TAA b1; sampled draws' VS b1 "buffer:own L/own R/fallback"
        for(unsigned e=0;e<2;++e) for(const auto& p:taa_b1_[e]) json<<(e?'R':'L')<<std::hex<<reinterpret_cast<std::uintptr_t>(p.load())<<std::dec<<' ';
        json<<"\",\"vs_b1_sampled\":\"";
        for(const auto& e:b1_seen_) if(const void* b=e.buffer.load()) json<<std::hex<<reinterpret_cast<std::uintptr_t>(b)<<std::dec<<':'<<e.n[0].load()<<'/'<<e.n[1].load()<<'/'<<e.n[2].load()<<' ';
        json<<'"';
        json<<",\"kinds\":\"same,own_last,other_now,other_last,unproven,miss\",\"alternate\":"<<alternate_status_json();
        json<<",\"oversize_kb\":[";for(unsigned k=0;k<oversize_kb_.size();++k) json<<(k?",":"")<<oversize_kb_[k].load();json<<']';
        for(unsigned eye=0;eye<2;++eye) {
            json<<(eye?",\"right\":[":",\"left\":[");
            for(unsigned k=0;k<PrevMvpTable::kinds;++k) json<<(k?",":"")<<stats_[(eye?kind_r:kind_l)+k].load();
            json<<(eye?"],\"near_right\":[":"],\"near_left\":[");
            for(unsigned k=0;k<PrevMvpTable::kinds;++k) json<<(k?",":"")<<stats_[(eye?near_r:near_l)+k].load();
            json<<(eye?"],\"unmatched_cb2_float4s_right\":\"":"],\"unmatched_cb2_float4s_left\":\"");
            for(unsigned n=0,first=1;n<64;++n) if(const auto v=unmatched_size_[eye][n].load();v) {json<<(first?"":" ")<<n<<':'<<v;first=0;}
            json<<'"';
        }
        json<<"}\n";
    }
public:
    // Around each game draw: binds this draw's corrected b2 copy when it needs one, and the game's b2 again after it.
    class DrawScope {
    public:
        // v1210: a draw hook entered from inside another one (RigMask::nested_draw) is the same draw: the outer scope already bound its rows
        explicit DrawScope(ID3D11DeviceContext* c) noexcept:c_(c),nested_(RigMask::nested_draw()),s_(installed_ && !nested_?before(c):nullptr) {if(s_ && tl_reflected_) mirror_begin();}
        ~DrawScope() {
            if(nested_) return;
            SkinMotion::restore(c_); // v1182: the engine's previous palette at t0 again
            if(!s_) return;
            if(mirrored_) mirror_end();
            if(const auto observe=wide_direct_cb_observer.load(std::memory_order_relaxed)) observe(c_,2,1,&s_->cb[1]);
            set_cb_[s_->type](c_,2,1,&s_->cb[1]);
        }
        DrawScope(const DrawScope&)=delete;
        DrawScope& operator=(const DrawScope&)=delete;
    private:
        // 2026-11-28 (reflect_rows): a reflected draw's triangles wind the other way, so the front face flips (FrontCounterClockwise toggled: culling
        // and SV_IsFrontFace see the mirrored mesh as the engine sees the original), and its pixel shader reads the reflected copy at b2 too when it
        // shares the vertex shader's per-instance buffer (it does for every material layout in the shipped cache). Both are restored after the
        // draw and every replay of it (the rig mask's run inside this scope).
        void mirror_begin() noexcept {
            mirrored_=true;
            c_->RSGetState(&rs_);
            if(ID3D11RasterizerState* f=flipped_state(c_,rs_)) {c_->RSSetState(f);flipped_=true;mirror_stats_[4].fetch_add(1,std::memory_order_relaxed);}
            else mirror_stats_[5].fetch_add(1,std::memory_order_relaxed);
            c_->PSGetConstantBuffers(2,1,&ps_b2_);
            if(ps_b2_ && ps_b2_==s_->cb[1] && s_->pool) {c_->PSSetConstantBuffers(2,1,&s_->pool);ps_given_=true;mirror_stats_[6].fetch_add(1,std::memory_order_relaxed);}
            else mirror_stats_[7].fetch_add(1,std::memory_order_relaxed);
        }
        void mirror_end() noexcept {
            if(ps_given_) c_->PSSetConstantBuffers(2,1,&ps_b2_);
            if(ps_b2_) ps_b2_->Release();
            if(flipped_) c_->RSSetState(rs_);
            if(rs_) rs_->Release();
        }
        // The engine's state (null = the default) with the front face flipped; the device returns one object per description, kept per thread
        static ID3D11RasterizerState* flipped_state(ID3D11DeviceContext* c,ID3D11RasterizerState* rs) noexcept {
            D3D11_RASTERIZER_DESC d{D3D11_FILL_SOLID,D3D11_CULL_BACK,FALSE,0,0.f,0.f,TRUE,FALSE,FALSE,FALSE};
            if(rs) rs->GetDesc(&d);
            d.FrontCounterClockwise=!d.FrontCounterClockwise;
            ID3D11Device* dev{};c->GetDevice(&dev);if(!dev) return nullptr;
            dev->Release();   // the context holds the device
            struct Entry {ID3D11Device* dev{};D3D11_RASTERIZER_DESC desc{};ID3D11RasterizerState* state{};};
            static thread_local std::array<Entry,8> cache{};static thread_local unsigned next{};
            for(const auto& e:cache) if(e.state && e.dev==dev && !std::memcmp(&e.desc,&d,sizeof d)) return e.state;
            ID3D11RasterizerState* made{};
            if(FAILED(dev->CreateRasterizerState(&d,&made)) || !made) return nullptr;
            Entry& e=cache[next++&7u];if(e.state) e.state->Release();   // ponytail: 8 states a thread; a ninth evicts the oldest
            e={dev,d,made};return made;
        }
        ID3D11DeviceContext* c_;bool nested_;ContextState* s_;
        bool mirrored_{},flipped_{},ps_given_{};ID3D11RasterizerState* rs_{};ID3D11Buffer* ps_b2_{};
    };
};
inline weapon_draw::Snap<ObjectMotion::HeldSnap> ObjectMotion::held_{};
inline BufferViews<ObjectMotion::View> ObjectMotion::buffer_views_{};
inline std::array<ObjectMotion::Learned,ObjectMotion::learned_slots> ObjectMotion::learned_{};
inline std::array<ObjectMotion::Latest,2> ObjectMotion::latest_{};
inline std::array<ObjectMotion::B1Seen,8> ObjectMotion::b1_seen_{};
inline std::array<std::array<ObjectMotion::EyeView,4>,2> ObjectMotion::eye_records_{};
inline thread_local std::array<ObjectMotion::Pending,4> ObjectMotion::pending_{};
inline std::array<ObjectMotion::ViewsEntry,8> ObjectMotion::views_cache_{};
inline thread_local std::array<ObjectMotion::Candidate,8> ObjectMotion::tl_cand_{};
inline std::array<ObjectMotion::RenderRow,ObjectMotion::render_ring> ObjectMotion::render_rows_{};
inline std::array<ObjectMotion::RigDraws,ObjectMotion::render_ring> ObjectMotion::rig_draws_{};
inline std::array<ObjectMotion::DrawView,16> ObjectMotion::draw_views_{};
inline thread_local ObjectMotion::InstMap ObjectMotion::tl_inst_{};
inline std::array<ObjectMotion::Mirror,8> ObjectMotion::mirrors_{};
// v1101 status, in arm_flicker.weapon_draw (and object-motion.json): per hand published/placed and skipped by stage, and every render pass
// that saw a near weapon draw with how many of them were placed (per hand). "near" is the count of candidate draws, not a rejection count.
inline std::string ObjectMotion::weapon_status_json() {
    std::ostringstream out;
    out<<"{\"published\":["<<weapon_draw::Place::published(0)<<','<<weapon_draw::Place::published(1)<<']'<<",\"mirror\":"<<mirror_json()   // 2026-11-28
       <<",\"placed\":["<<weapon_placed_side_[0].load(std::memory_order_relaxed)<<','<<weapon_placed_side_[1].load(std::memory_order_relaxed)<<']'
       <<",\"alt\":["<<weapon_alt_side_[0].load(std::memory_order_relaxed)<<','<<weapon_alt_side_[1].load(std::memory_order_relaxed)<<']'
       <<",\"prev\":["<<placed_prev_[0].load(std::memory_order_relaxed)<<','<<placed_prev_[1].load(std::memory_order_relaxed)<<']' // v1218: [submitted previous proven, camera-only]
       <<",\"paired_eyes\":{\"left\":["<<[&]{std::string k;for(unsigned i=0;i<PrevMvpTable::kinds;++i) k+=(i?",":"")+std::to_string(stats_[kind_l+i].load());return k;}()
       <<"],\"right\":["<<[&]{std::string k;for(unsigned i=0;i<PrevMvpTable::kinds;++i) k+=(i?",":"")+std::to_string(stats_[kind_r+i].load());return k;}()
       <<"],\"fixed\":["<<stats_[fixed_l].load()<<','<<stats_[fixed_r].load()<<"],\"b1_retagged\":"<<stats_[b1_retagged].load()<<",\"b1_lost\":"<<stats_[b1_lost].load()
       <<",\"untagged\":"<<stats_[untagged].load()<<",\"record_views\":["<<record_views_[0].load()<<','<<record_views_[1].load()<<"]}" // v1226: kinds = same,own_last,other_now,other_last,unproven,miss
       <<",\"prev_fail\":["<<placed_fail_[0].load()<<','<<placed_fail_[1].load()<<','<<placed_fail_[2].load()<<','<<placed_fail_[3].load()<<','
       <<placed_fail_[4].load()<<','<<placed_fail_[5].load()<<','<<placed_fail_[6].load()<<']' // v1226: [same, own_last, other_now, other_last, unproven, miss, no submitted record]
       <<",\"v1216_prev_error\":"<<resid_json(0)<<",\"v1216_prev_error_alt\":"<<resid_json(1)
       <<",\"rigid_local\":"<<weapon_draw::RigidLocal::json() // v1223
       <<",\"held_census\":"<<weapon_draw::Place::census_json() // v1237
       <<",\"one_pose\":"<<weapon_draw::Place::one_pose_json() // v1258
       <<",\"severed_draws\":"<<weapon_draw::Place::severed_json() // v1240
       <<",\"placed_view_frame\":["<<placed_view_frame_[0].load()<<','<<placed_view_frame_[1].load()<<','<<placed_view_frame_[2].load()<<','<<placed_view_frame_[3].load()<<']'
       <<",\"hand_lock\":"<<weapon_draw::HandLock::json() // v1243
       <<",\"arm_slip\":"<<weapon_draw::HandLock::slip_json() // v1247
       <<",\"shadow_place\":["<<shadow_place_[0].load()<<','<<shadow_place_[1].load()<<','<<shadow_place_[2].load()<<','<<shadow_place_[3].load()<<']'<<",\"mark_only\":["<<mark_only_draws_[0].load()<<','<<mark_only_draws_[1].load()<<']' // v1238
       <<",\"own_prev_by_gap\":"<<weapon_draw::Place::own_prev_json()<<",\"near_cull\":"<<(weapon_draw::Place::cull.load()?"true":"false") // v1284 (C5, B1)
       <<",\"skip\":[";
    // One name per weapon_draw::Stage, in enum order. v1016 read past this list (`unbound` was added to the enum but not here) when
    // a draw was actually placed, and the out-of-bounds pointer faulted every status poll after a save load. The static_asserts
    // keep the list and the counters tied to the enum.
    static constexpr const char* stage_names[]={"rejected","no_views","no_certificate","far_away","ambiguous","unbound",
        "placed_same_frame","placed_last_frame","placed_tagged","placed_pass"};
    static_assert(sizeof stage_names/sizeof *stage_names==weapon_draw::stages,"one stage name per weapon_draw::Stage");
    for(unsigned side=0;side<2;++side) {
        out<<(side?",{":"{");
        bool first=true;
        for(unsigned s=1;s<weapon_draw::stages;++s) { // stage 0 (not the weapon's) is the scene: no side is involved
            const auto n=weapon_skip_side_[side][s].load(std::memory_order_relaxed);
            if(!n) continue;
            out<<(first?"":",")<<"\""<<stage_names[s]<<"\":"<<n;first=false;
        }
        out<<'}';
    }
    out<<"],\"passes\":[";
    const auto name=pass_name_.load(std::memory_order_relaxed);
    bool first_pass=true;
    for(unsigned i=0;i<pass_slots;++i) {
        const auto near_count=weapon_pass_near_[i].load(std::memory_order_relaxed);
        if(!near_count) continue;
        out<<(first_pass?"":",");
        out<<"{\"id\":";
        if(i+1==pass_slots) out<<"-1,\"name\":\"untagged\"";
        else out<<i<<",\"name\":\""<<(name?name(i):"pass")<<"\"";
        out<<",\"near\":"<<near_count<<",\"matched\":"<<weapon_pass_matched_[i].load(std::memory_order_relaxed)
           <<",\"placed\":"<<weapon_pass_placed_[i].load(std::memory_order_relaxed)
           <<",\"left\":"<<weapon_pass_side_[0][i].load(std::memory_order_relaxed)
           <<",\"right\":"<<weapon_pass_side_[1][i].load(std::memory_order_relaxed);
        out<<",\"prev_by_eye\":[";   // v1226: per eye [current-only, previous proven, previous predicted]
        for(unsigned e=0;e<2;++e) {out<<(e?",[":"[");for(unsigned k=0;k<3;++k) out<<(k?",":"")<<weapon_pass_prev_[i][e][k].load(std::memory_order_relaxed);out<<']';}
        out<<"],\"near_unplaced\":["<<weapon_pass_near_unplaced_[i][0].load(std::memory_order_relaxed)<<','<<weapon_pass_near_unplaced_[i][1].load(std::memory_order_relaxed)<<"]}"; // v1237
        first_pass=false;
    }
    out<<"]}";
    return out.str();
}
} // namespace d2vr
