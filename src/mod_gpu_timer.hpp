#pragma once
// The mod's own GPU work (plan E task 3b): timestamp pairs around FSR dispatch, AA/sharpen, eye copies, overlay draws and the
// native_eye_capture copy. One disjoint bracket per Present frame (first span opens it, finish_frame() at the end of the Present
// hook closes it). Polled with DONOTFLUSH only, never flushes or waits. Enabled by the same native-gpu-timing knob as
// NativeListGpuTimer; every call is a cheap no-op until prepare() ran. A mutex guards the tiny state (spans come from the
// render thread; the status thread only reads stats()).
#include <d3d11.h>
#include <wrl/client.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <cstring>
#include <sstream>
#include <string>
#include "frame_split.hpp"
#include "slot_schedule.hpp"

namespace d2vr {
class ModGpuTimer {
public:
    static constexpr unsigned max_spans=32,ring=8;
    using Ticket=std::uint64_t; // 0 = no sample
    struct Stats {std::uint64_t frames{},dropped_spans{},disjoint{},query_failures{},last_sequence{};ModGpu last{};};
private:
    template<class T> using Ptr=Microsoft::WRL::ComPtr<T>;
    struct Span {Ptr<ID3D11Query> start,end;unsigned char label{};bool closed{};};
    struct Frame {Ptr<ID3D11Query> disjoint;std::array<Span,max_spans> spans;unsigned count{};bool pending{},open{};std::uint64_t sequence{};};
    std::array<Frame,ring> frames_{};
    Ptr<ID3D11Device> device_;Ptr<ID3D11DeviceContext> context_;
    int active_=-1;std::uint64_t sequence_{};Stats stats_{};
    std::atomic<bool> ready_{false};
    mutable std::mutex mutex_;
    void clear_locked() {
        if(active_>=0 && context_) context_->End(frames_[static_cast<unsigned>(active_)].disjoint.Get());
        for(auto& f:frames_) f={};
        context_.Reset();device_.Reset();active_=-1;stats_={};ready_=false;
    }
public:
    bool active() const noexcept {return ready_.load(std::memory_order_acquire);}
    bool prepare(ID3D11Device* device) {
        std::lock_guard<std::mutex> lock(mutex_);
        if(!device) return false;
        if(device_.Get()==device) return true;
        clear_locked();
        for(auto& f:frames_) {
            D3D11_QUERY_DESC q{D3D11_QUERY_TIMESTAMP_DISJOINT,0};
            bool ok=SUCCEEDED(device->CreateQuery(&q,&f.disjoint));
            q.Query=D3D11_QUERY_TIMESTAMP;
            for(auto& s:f.spans) {if(!ok) break;ok=SUCCEEDED(device->CreateQuery(&q,&s.start)) && SUCCEEDED(device->CreateQuery(&q,&s.end));}
            if(!ok) {clear_locked();++stats_.query_failures;return false;}
        }
        device_=device;device->GetImmediateContext(&context_);
        if(!context_) {clear_locked();return false;}
        ready_=true;return true;
    }
    Ticket begin(ID3D11DeviceContext* context,ModSpan label) {
        if(!active()) return 0;
        std::lock_guard<std::mutex> lock(mutex_);
        if(!context || context!=context_.Get()) return 0;
        if(active_<0) {
            for(unsigned i=0;i<ring;++i) if(!frames_[i].pending) {active_=static_cast<int>(i);break;}
            if(active_<0) {++stats_.dropped_spans;return 0;}
            auto& f=frames_[static_cast<unsigned>(active_)];
            f.count=0;f.sequence=++sequence_;context->Begin(f.disjoint.Get());
        }
        auto& f=frames_[static_cast<unsigned>(active_)];
        if(f.count==max_spans) {++stats_.dropped_spans;return 0;}
        auto& s=f.spans[f.count];s.label=static_cast<unsigned char>(label);s.closed=false;
        context->End(s.start.Get());
        const auto index=f.count++;
        return f.sequence*(max_spans+1)+index+1;
    }
    void end(ID3D11DeviceContext* context,Ticket ticket) {
        if(!ticket || !active()) return;
        std::lock_guard<std::mutex> lock(mutex_);
        if(!context || context!=context_.Get() || active_<0) return;
        auto& f=frames_[static_cast<unsigned>(active_)];
        const auto seq=ticket/(max_spans+1);const auto idx=static_cast<unsigned>(ticket%(max_spans+1))-1;
        if(seq!=f.sequence || idx>=f.count || f.spans[idx].closed) return;
        context->End(f.spans[idx].end.Get());f.spans[idx].closed=true;
    }
    // End of the Present hook: close the bracket so its results become pollable.
    void finish_frame(ID3D11DeviceContext* context) {
        if(!active()) return;
        std::lock_guard<std::mutex> lock(mutex_);
        if(!context || context!=context_.Get() || active_<0) return;
        auto& f=frames_[static_cast<unsigned>(active_)];
        context->End(f.disjoint.Get());f.pending=true;active_=-1;
    }
    void poll(ID3D11DeviceContext* context) {
        if(!active()) return;
        std::lock_guard<std::mutex> lock(mutex_);
        if(!context || context!=context_.Get()) return;
        for(auto& f:frames_) if(f.pending) {
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT clock{};
            const HRESULT r=context->GetData(f.disjoint.Get(),&clock,sizeof clock,D3D11_ASYNC_GETDATA_DONOTFLUSH);
            if(FAILED(r)) {f.pending=false;++stats_.query_failures;continue;}
            if(r!=S_OK) continue;
            if(clock.Disjoint || !clock.Frequency) {f.pending=false;++stats_.disjoint;continue;}
            ModGpu sum{};bool complete=true;
            for(unsigned i=0;i<f.count && complete;++i) {
                if(!f.spans[i].closed) continue;
                UINT64 a{},b{};
                if(context->GetData(f.spans[i].start.Get(),&a,sizeof a,D3D11_ASYNC_GETDATA_DONOTFLUSH)!=S_OK ||
                   context->GetData(f.spans[i].end.Get(),&b,sizeof b,D3D11_ASYNC_GETDATA_DONOTFLUSH)!=S_OK) {complete=false;break;}
                if(b>=a) sum.ms[f.spans[i].label%mod_span_count]+=static_cast<double>(b-a)*1000.0/static_cast<double>(clock.Frequency);
            }
            if(!complete) continue;
            f.pending=false;sum.valid=true;++stats_.frames;
            if(f.sequence>stats_.last_sequence) {stats_.last_sequence=f.sequence;stats_.last=sum;}
        }
    }
    Stats stats() const {std::lock_guard<std::mutex> lock(mutex_);return stats_;}
    void clear() {std::lock_guard<std::mutex> lock(mutex_);clear_locked();}
};
inline ModGpuTimer& mod_gpu_timer() {static ModGpuTimer timer;return timer;}
// Scoped span on the immediate context; a no-op while the timer is off.
class ModGpuScope {
    ID3D11DeviceContext* context_;ModGpuTimer::Ticket ticket_{};
public:
    ModGpuScope(ID3D11DeviceContext* context,ModSpan label) noexcept : context_(context) {
        if(mod_gpu_timer().active()) {try {ticket_=mod_gpu_timer().begin(context,label);} catch(...) {}}
    }
    ~ModGpuScope() {if(ticket_) {try {mod_gpu_timer().end(context_,ticket_);} catch(...) {}}}
    ModGpuScope(const ModGpuScope&)=delete;ModGpuScope& operator=(const ModGpuScope&)=delete;
};
// Always-on GPU timing of one generated spacewarp pass (generate_spacewarp_), independent of the native-gpu-timing knob. One record per call:
// its own disjoint query and a timestamp after each marked point, polled with DONOTFLUSH on later calls (never flushes or waits). Measurement only.
// Tags: pass begin/end, stage begin, a stage group's end (first eye's SpacewarpV2::run marks), copy begin/end (summed per call).
class SwGenGpuTimer {
public:
    enum Tag : unsigned char {pass_begin=0,pass_end,stage_begin,stage0,stage1,stage2,stage3,stage4,copy_begin,copy_end,overlay_begin,overlay_end};
    static constexpr unsigned ring=8,max_ts=64,groups=5;
    static const char* group_name(unsigned g) noexcept {static const char* const n[groups]{"inputs_classify_edge","splat","crack_fill","glass_hole_pull_push","resolve"};return n[g<groups?g:0];}
    // the SpacewarpV2::run mark names -> group (the glass vote sits with the hand hole and pull-push: its own group in the plan)
    static Tag tag_of(const char* name) noexcept {
        const auto is=[&](const char* p) {return std::strncmp(name,p,std::strlen(p))==0;};
        if(is("merge") || is("classify") || is("edge")) return stage0;
        if(is("clear") || is("splat")) return stage1;
        if(is("crack") || is("fill")) return stage2;
        if(is("resolve")) return stage4;
        return stage3;
    }
    slot_schedule::Ring<64> pass_us,stage_us[groups],copy_us,overlay_us,other_us;std::uint64_t n{},disjoint{},dropped{};
    /* v1764: clear the measurements (render-size / upscale change: the old samples describe another scene). Pending queries finish normally. */
    void reset_stats() noexcept {pass_us.clear();for(auto& r:stage_us) r.clear();copy_us.clear();overlay_us.clear();other_us.clear();n=0;}
    bool open() const noexcept {return cur_>=0;}
    /* v1764: do not record this call's sample (an own-queue gap pass: the game-context span includes the wait for the own pass and the overlay round trip, not the pass cost). */
    void discard() noexcept {if(cur_>=0) rec_[static_cast<unsigned>(cur_)].bad=true;}
    // false: nothing recorded (already open, or queries unavailable): the caller must not call end()
    bool begin(ID3D11DeviceContext* c) noexcept {
        if(!c || cur_>=0) return false;
        try {
            poll(c);
            if(context_.Get()!=c && !prepare(c)) return false;
            for(unsigned i=0;i<ring;++i) if(!rec_[i].pending) {cur_=static_cast<int>(i);break;}
            if(cur_<0) {++dropped;return false;}
            auto& r=rec_[static_cast<unsigned>(cur_)];r.n=0;r.bad=false;c->Begin(r.disjoint.Get());
            stamp(pass_begin);return true;
        } catch(...) {cur_=-1;return false;}
    }
    void stamp(Tag t) noexcept {
        if(cur_<0) return;
        auto& r=rec_[static_cast<unsigned>(cur_)];
        if(r.n>=max_ts) {r.bad=true;return;}
        context_->End(r.q[r.n].Get());r.tag[r.n]=t;++r.n;
    }
    void end() noexcept {
        if(cur_<0) return;
        stamp(pass_end);auto& r=rec_[static_cast<unsigned>(cur_)];
        context_->End(r.disjoint.Get());r.pending=true;cur_=-1;
    }
    std::string json() const {
        const auto ms=[](const slot_schedule::Ring<64>& r,int p) {return static_cast<double>(r.pct(p))/1e3;};
        std::ostringstream o;o<<"{\"n\":"<<n<<",\"pass_ms\":["<<ms(pass_us,50)<<','<<ms(pass_us,90)<<"],\"stages_ms\":{";
        for(unsigned g=0;g<groups;++g) o<<(g?",":"")<<'"'<<group_name(g)<<"\":"<<ms(stage_us[g],50);
        o<<"},\"copies_ms\":"<<ms(copy_us,50)<<",\"overlays_ms\":"<<ms(overlay_us,50)<<",\"other_ms\":"<<ms(other_us,50)<<",\"disjoint\":"<<disjoint<<",\"dropped\":"<<dropped<<'}';return o.str();
    }
private:
    template<class T> using Ptr=Microsoft::WRL::ComPtr<T>;
    struct Rec {Ptr<ID3D11Query> disjoint;std::array<Ptr<ID3D11Query>,max_ts> q;std::array<unsigned char,max_ts> tag{};unsigned n{};bool pending{},bad{};};
    std::array<Rec,ring> rec_{};Ptr<ID3D11DeviceContext> context_;int cur_=-1;
    bool prepare(ID3D11DeviceContext* c) {
        Ptr<ID3D11Device> device;c->GetDevice(&device);if(!device) return false;
        for(auto& r:rec_) r={};
        D3D11_QUERY_DESC d{D3D11_QUERY_TIMESTAMP_DISJOINT,0};
        for(auto& r:rec_) {
            if(FAILED(device->CreateQuery(&d,&r.disjoint))) {for(auto& x:rec_) x={};return false;}
            D3D11_QUERY_DESC t{D3D11_QUERY_TIMESTAMP,0};
            for(auto& q:r.q) if(FAILED(device->CreateQuery(&t,&q))) {for(auto& x:rec_) x={};return false;}
        }
        context_=c;return true;
    }
    void poll(ID3D11DeviceContext* c) {
        if(context_.Get()!=c) return;
        for(auto& r:rec_) if(r.pending) {
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT clock{};
            const HRESULT h=c->GetData(r.disjoint.Get(),&clock,sizeof clock,D3D11_ASYNC_GETDATA_DONOTFLUSH);
            if(FAILED(h)) {r.pending=false;continue;}
            if(h!=S_OK) continue;
            if(clock.Disjoint || !clock.Frequency || r.bad) {r.pending=false;if(clock.Disjoint) ++disjoint;continue;}
            UINT64 ts[max_ts]{};bool ready=true;
            for(unsigned i=0;i<r.n && ready;++i) ready=c->GetData(r.q[i].Get(),&ts[i],sizeof(UINT64),D3D11_ASYNC_GETDATA_DONOTFLUSH)==S_OK;
            if(!ready) continue;
            r.pending=false;
            const auto us=[&](UINT64 a,UINT64 b) {return b>=a?static_cast<std::int64_t>((b-a)*1000000ull/clock.Frequency):0;};
            UINT64 begin=0,endt=0,prev=0,cb=0,ob=0;std::int64_t stage[groups]{},copy=0,overlay=0;bool staged=false;
            for(unsigned i=0;i<r.n;++i) {
                const unsigned t=r.tag[i];
                if(t==pass_begin) begin=ts[i];else if(t==pass_end) endt=ts[i];else if(t==stage_begin) prev=ts[i];
                else if(t>=stage0 && t<=stage4) {if(prev) stage[t-stage0]+=us(prev,ts[i]);prev=ts[i];staged=true;}
                else if(t==copy_begin) cb=ts[i];else if(t==copy_end && cb) {copy+=us(cb,ts[i]);cb=0;}
                else if(t==overlay_begin) ob=ts[i];else if(t==overlay_end && ob) {overlay+=us(ob,ts[i]);ob=0;}
            }
            if(!staged) continue;   // no pass ran (a skipped call): nothing to time
            ++n;pass_us.add(us(begin,endt));for(unsigned g=0;g<groups;++g) stage_us[g].add(stage[g]);copy_us.add(copy);overlay_us.add(overlay);{std::int64_t o=us(begin,endt)-copy-overlay;for(unsigned g=0;g<groups;++g) o-=stage[g];other_us.add(o>0?o:0);}
        }
    }
};
// Scoped copy bracket inside an open SwGenGpuTimer record; a no-op while none is open.
struct SwGenOverlayScope {
    SwGenGpuTimer& t;explicit SwGenOverlayScope(SwGenGpuTimer& timer) noexcept : t(timer) {t.stamp(SwGenGpuTimer::overlay_begin);}
    ~SwGenOverlayScope() {t.stamp(SwGenGpuTimer::overlay_end);}
    SwGenOverlayScope(const SwGenOverlayScope&)=delete;SwGenOverlayScope& operator=(const SwGenOverlayScope&)=delete;
};
struct SwGenCopyScope {
    SwGenGpuTimer& t;explicit SwGenCopyScope(SwGenGpuTimer& timer) noexcept : t(timer) {t.stamp(SwGenGpuTimer::copy_begin);}
    ~SwGenCopyScope() {t.stamp(SwGenGpuTimer::copy_end);}
    SwGenCopyScope(const SwGenCopyScope&)=delete;SwGenCopyScope& operator=(const SwGenCopyScope&)=delete;
};
} // namespace d2vr
