#pragma once
// v1453 (SteamVR spacewarp; docs/research/STEAMVR-SAFE-SUBMIT.md sections 11, 14-16; knob build/xr-own-device, ON by default since v1457, "off" turns it off): the OpenXR
// session on the mod's own D3D11 device, on the game's adapter, so the runtime's frame calls never touch the game's device. Then spacewarp's
// waiting thread can wait for and send each generated frame in its slot on any runtime, as it does on Virtual Desktop (v1420), and the
// v1421/v1444 lock cycles (a runtime call on the game's immediate context beside the engine's own) cannot form.
//
// The game's render thread keeps drawing every XR image on the game's device, as before: GameXr gets, for each swapchain image, a "mirror"
// texture on the game's device (same description, D3D11_RESOURCE_MISC_SHARED), opened on the own device. Order across the two devices:
//   - release (the image's content is complete on the game device): the game device signals fence A and flushes; the own device waits for
//     A (on the GPU), copies the mirror into the runtime's image, signals fence B and flushes; then the runtime's xrReleaseSwapchainImage;
//   - wait (before the game device draws a mirror again): the game device waits for B up to that image's last copy (on the GPU), so a copy
//     still queued can never read a half-drawn mirror.
// The own device is multithread-protected: the runtime may use it from spacewarp's thread while the render thread queues copies (GameXr
// keeps their frame calls apart anyway, v1421). Nothing else ever uses it: it presents nothing and the probe hooks only the game's context.
//
// Indices follow OpenXR's rules: xrAcquireSwapchainImage hands out indices in order, xrWaitSwapchainImage waits for the oldest acquired one
// and xrReleaseSwapchainImage releases the oldest waited one, so a queue per swapchain is enough.
#include <windows.h>
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <map>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <string>
#include <vector>

namespace d2vr {
// v1457: a status text as the contents of a JSON string (quotes, backslashes and control characters escaped). The own device's why and
// blocked texts quote file names and driver messages; unescaped, one quote made xr-live-status.json unreadable (sim 2026-11-21).
inline std::string json_text(const std::string& text) {
    std::string out;out.reserve(text.size()+8);
    for(const char c:text) {
        if(c=='"' || c=='\\') {out+='\\';out+=c;}
        else if(static_cast<unsigned char>(c)<0x20) {char code[8];std::snprintf(code,sizeof code,"\\u%04x",static_cast<unsigned>(static_cast<unsigned char>(c)));out+=code;}
        else out+=c;
    }
    return out;
}
class XrOwnDevice {
    template<class T> using Com=Microsoft::WRL::ComPtr<T>;
public:
    // Creates the own device on `game`'s adapter (the game's feature level, BGRA support, multithread protection), both shared fences, and
    // proves one mirror round trip (a shared texture opened on the own device, a copy between the fences). false: why() says what failed and
    // nothing was kept (GameXr then binds the game's device, as before).
    bool create(ID3D11Device* game) noexcept {
        try {
            reset();
            if(!game) return fail("no game device");
            Com<IDXGIDevice> dxgi;Com<IDXGIAdapter> adapter;
            if(FAILED(game->QueryInterface(IID_PPV_ARGS(&dxgi))) || FAILED(dxgi->GetAdapter(&adapter))) return fail("no game adapter");
            game_=game;game_->GetImmediateContext(&game_ctx_);
            if(FAILED(game_.As(&game5_)) || FAILED(game_ctx_.As(&game_ctx4_))) return fail("game device has no D3D11.4 fences");
            const D3D_FEATURE_LEVEL level=game->GetFeatureLevel();
            // Its work is a few copies and the runtime's calls: no driver worker threads for it (the v1421 hang was a lock cycle through the
            // driver's threaded optimisation)
            UINT flags=D3D11_CREATE_DEVICE_BGRA_SUPPORT|D3D11_CREATE_DEVICE_PREVENT_INTERNAL_THREADING_OPTIMIZATIONS;
            if(FAILED(D3D11CreateDevice(adapter.Get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,flags,&level,1,D3D11_SDK_VERSION,&own_,nullptr,&own_ctx_)))
                return fail("cannot create the own device");
            if(FAILED(own_.As(&own5_)) || FAILED(own_ctx_.As(&own_ctx4_))) return fail("own device has no D3D11.4 fences");
            if(gpu_priority) {Com<IDXGIDevice> od;if(SUCCEEDED(own_.As(&od))) {od->SetGPUThreadPriority(7);INT got=0;od->GetGPUThreadPriority(&got);gpu_priority_set_=got;}}   // v1690: its few copies and the runtime's End work ahead of the game's (RX 9070 XT probe: worst wait 37 -> 10 ms)
            Com<ID3D11Multithread> protection;
            if(FAILED(own_ctx_.As(&protection)) || !protection) return fail("own device has no multithread protection");
            protection->SetMultithreadProtected(TRUE);
            if(!shared_fence(game5_.Get(),own5_.Get(),game_fence_,game_fence_on_own_)) return fail("cannot share the game device's fence");
            if(!shared_fence(own5_.Get(),game5_.Get(),own_fence_,own_fence_on_game_)) return fail("cannot share the own device's fence");
            if(!self_test()) return fail("mirror round trip failed");
            why_.clear();return true;
        } catch(...) {return fail("exception");}
    }
    inline static bool gpu_priority=true;   // v1690 (build/no-own-gpu-priority: off)
    int gpu_priority_set() const noexcept {return gpu_priority_set_;}
    explicit operator bool() const noexcept {return static_cast<bool>(own_);}
    ID3D11Device* device() const noexcept {return own_.Get();}
    const std::string& why() const noexcept {return why_;}
    // The last image that could not be mirrored: its description and the failing call (for the status; empty when none failed)
    const std::string& mirror_failure() const noexcept {return mirror_failure_;}

    // After xrEnumerateSwapchainImages filled `textures` (count runtime images on the own device): each entry becomes the image's mirror
    // on the game device. Enumerating the same swapchain again hands out the same mirrors. false: nothing replaced (the caller fails).
    bool mirror(std::uintptr_t chain,ID3D11Texture2D** textures,std::uint32_t count) noexcept {
        try {
            auto& c=chains_[chain];
            const bool same=c.images.size()==count && [&] {for(std::uint32_t i=0;i<count;++i) if(c.images[i].runtime.Get()!=textures[i] && c.images[i].game.Get()!=textures[i]) return false;return true;}();
            if(!same) {
                std::vector<Image> made(count);
                for(std::uint32_t i=0;i<count;++i) if(!make_mirror(textures[i],made[i])) {chains_.erase(chain);++failures_;chain_count_.store(chains_.size(),std::memory_order_relaxed);return false;}
                c.images=std::move(made);c.acquired.clear();c.waited=0;
            }
            for(std::uint32_t i=0;i<count;++i) textures[i]=c.images[i].game.Get();
            ++mirrored_chains_;chain_count_.store(chains_.size(),std::memory_order_relaxed);return true;
        } catch(...) {chains_.erase(chain);++failures_;chain_count_.store(chains_.size(),std::memory_order_relaxed);return false;}
    }
    void acquired(std::uintptr_t chain,std::uint32_t index) noexcept {
        try {const auto at=chains_.find(chain);if(at!=chains_.end() && index<at->second.images.size()) at->second.acquired.push_back(index);} catch(...) {}
    }
    // The oldest acquired image is now the app's: the game device's next draws into its mirror wait for that mirror's last copy.
    void waited(std::uintptr_t chain) noexcept {
        const auto at=chains_.find(chain);if(at==chains_.end()) return;
        Chain& c=at->second;if(c.waited>=c.acquired.size()) return;
        const Image& image=c.images[c.acquired[c.waited++]];
        if(image.last_copy) {
            if(image.last_copy>queued_.load(std::memory_order_acquire)) {pump(false);if(image.last_copy>queued_.load(std::memory_order_acquire)) pump(true);}   // lazy: its copy must be queued before the game device waits for it (an old frame: normally long pumped)
            game_ctx4_->Wait(own_fence_on_game_.Get(),image.last_copy);}
    }
    // The oldest waited image is complete on the game device: copy it into the runtime's image (call before xrReleaseSwapchainImage).
    // copy false: the caller already queued its own work into the runtime image (the late warp) and `warp_value` is that work's
    // fence value: the next draw into this image waits for it, the plain copy is skipped.
    void released(std::uintptr_t chain,bool copy_image=true,std::uint64_t warp_value=0) noexcept {
        const auto at=chains_.find(chain);if(at==chains_.end()) return;
        Chain& c=at->second;if(!c.waited || c.acquired.empty()) return;
        c.last=c.acquired.front();Image& image=c.images[c.acquired.front()];c.acquired.pop_front();--c.waited;
        if(copy_image) copy(image);else if(warp_value) image.last_copy=warp_value;
    }
    // The late warp (src/late_warp.hpp, on the own device): the runtime image of an acquired image of `chain`, and the game-side
    // mirror of it opened on the own device (the rendered frame, already finished by the game's fence the caller waited for).
    ID3D11Texture2D* runtime_image(std::uintptr_t chain,std::uint32_t index) const noexcept {
        const auto at=chains_.find(chain);
        return at==chains_.end() || index>=at->second.images.size()?nullptr:at->second.images[index].runtime.Get();
    }
    ID3D11Texture2D* game_mirror(std::uintptr_t chain,std::uint32_t index) const noexcept {
        const auto at=chains_.find(chain);
        return at==chains_.end() || index>=at->second.images.size()?nullptr:at->second.images[index].game_on_own.Get();
    }
    ID3D11DeviceContext* context() const noexcept {return own_ctx_.Get();}
    // Queues a GPU wait for the game device's fence on the own device (the caller then dispatches its work on context()).
    bool wait_game(std::uint64_t value) noexcept {
        if(!own_ctx4_ || !game_fence_on_own_ || !value) return false;
        own_ctx4_->Wait(game_fence_on_own_.Get(),value);return true;
    }
    /* v1757: the reverse direction - the game's context waits for work the own device signalled (own-queue gap frame). */
    bool game_waits_own(std::uint64_t value) noexcept {
        if(!game_ctx4_ || !own_fence_on_game_ || !value) return false;
        game_ctx4_->Wait(own_fence_on_game_.Get(),value);return true;
    }
    // The caller's work is queued on context(): signal the fence the runtime image's next draw waits on (released(...,false,v)).
    std::uint64_t signal_work() noexcept {
        if(!own_ctx_ || !own_ctx4_ || !own_fence_) return 0;
        const auto v=++own_value_;own_ctx4_->Signal(own_fence_.Get(),v);own_ctx_->Flush();queued_.store(v,std::memory_order_release);return v;
    }
    // v1695: the last released image's mirror was drawn again after its release (the real frame corrected for its slot, SteamVR slot mode): one
    // more copy into the same runtime image, queued after the first (the own device runs them in order); last_copy_value() then covers it
    bool recopy(std::uintptr_t chain) noexcept {
        const auto at=chains_.find(chain);if(at==chains_.end() || at->second.last>=at->second.images.size()) return false;
        copy(at->second.images[at->second.last]);return true;
    }
    void forget(std::uintptr_t chain) noexcept {try {chains_.erase(chain);chain_count_.store(chains_.size(),std::memory_order_relaxed);} catch(...) {}}
    // v1689 lazy copies (reserved slots; headset v1688: 23 % of the Ends showing a generated frame missed SteamVR's deadline by about one
    // period). The eager copy put a GPU-side Wait for the game's frame, still being drawn (GPU lag ~13 ms), into the own device's only
    // queue; every runtime call that queues work on the own device (xrEndFrame's submit) then waited behind it. Lazy: the copy is queued
    // only once the game's fence has passed (CPU check, pump()), so the own device's queue never holds a wait for the game. Off: as before.
    void lazy(bool on) noexcept {
        lazy_.store(on,std::memory_order_release);
        if(!on) {pump(true);return;}
        try {if(!pumper_.joinable() && own_ctx_) {pumper_quit_=false;pumper_=std::thread([this] {pumper_loop_();});}} catch(...) {lazy_.store(false);pump(true);}
    }
    bool lazy() const noexcept {return lazy_.load(std::memory_order_acquire);}
    // Queues the copies whose game work is finished (gpu_wait: all of them, each behind a GPU-side wait, the eager path). Any thread.
    void pump(bool gpu_wait=false) noexcept {
        try {
            std::lock_guard<std::mutex> l(pending_m_);if(pending_.empty() || !own_ctx_) return;
            const std::uint64_t done=gpu_wait?0:game_fence_->GetCompletedValue();bool any=false;
            while(!pending_.empty()) {
                const Pending& p=pending_.front();if(!gpu_wait && done<p.a) break;
                if(gpu_wait) own_ctx4_->Wait(game_fence_on_own_.Get(),p.a);
                own_ctx_->CopyResource(p.runtime.Get(),p.game_on_own.Get());own_ctx4_->Signal(own_fence_.Get(),p.b);
                queued_.store(p.b,std::memory_order_release);pending_.pop_front();any=true;copies_.fetch_add(1,std::memory_order_relaxed);
                if(!gpu_wait) lazy_copies_.fetch_add(1,std::memory_order_relaxed);
            }
            if(any) own_ctx_->Flush();
        } catch(...) {}
    }
    ~XrOwnDevice() {stop_pumper_();}
    std::uint64_t lazy_copies() const noexcept {return lazy_copies_.load(std::memory_order_relaxed);}
    std::size_t pending() noexcept {std::lock_guard<std::mutex> l(pending_m_);return pending_.size();}
    void reset() noexcept {
        stop_pumper_();
        {std::lock_guard<std::mutex> l(pending_m_);pending_.clear();}queued_.store(0);lazy_.store(false);
        chains_.clear();chain_count_.store(0,std::memory_order_relaxed);store_fence_.Reset();store_value_=0;game_fence_.Reset();game_fence_on_own_.Reset();own_fence_.Reset();own_fence_on_game_.Reset();
        own_ctx4_.Reset();own5_.Reset();own_ctx_.Reset();own_.Reset();game_ctx4_.Reset();game_ctx_.Reset();game5_.Reset();game_.Reset();
        game_value_=own_value_=0;
    }
    // status (read by the status writer while the render thread works: telemetry only)
    std::uint64_t copies() const noexcept {return copies_.load(std::memory_order_relaxed);}
    std::uint64_t failures() const noexcept {return failures_.load(std::memory_order_relaxed);}
    std::uint64_t mirrored_chains() const noexcept {return mirrored_chains_.load(std::memory_order_relaxed);}
    std::size_t chains() const noexcept {return chain_count_.load(std::memory_order_relaxed);}
    // 2026-12-08 (reserved slots): the copy fence and the value of the last copy queued (render thread), so a frame's images can be known finished
    ID3D11Fence* copy_fence() const noexcept {return own_fence_.Get();}
    // v1694 generated-frame stores (headset v1693: SteamVR's ~16 swapchains held 4 pools; each generated frame sat in its pool ~77 ms, from
    // its pass to its slot, so plans were cut to the free pools and 4 % of refreshes repeated a frame). A store is a plain texture shared
    // between the devices (no swapchain, no runtime limit); the frame thread copies it into one runtime image as it sends the frame.
    bool make_store(const D3D11_TEXTURE2D_DESC& like,Com<ID3D11Texture2D>& game,Com<ID3D11Texture2D>& on_own) noexcept {
        if(!own_ || !game_) return false;
        D3D11_TEXTURE2D_DESC d=like;d.MipLevels=1;d.ArraySize=1;d.SampleDesc={1,0};d.Usage=D3D11_USAGE_DEFAULT;d.CPUAccessFlags=0;d.MiscFlags=D3D11_RESOURCE_MISC_SHARED;
        d.BindFlags=D3D11_BIND_SHADER_RESOURCE|(like.BindFlags&D3D11_BIND_RENDER_TARGET);
        game.Reset();on_own.Reset();Com<IDXGIResource> r;HANDLE h{};
        return SUCCEEDED(game_->CreateTexture2D(&d,nullptr,&game)) && SUCCEEDED(game.As(&r)) && SUCCEEDED(r->GetSharedHandle(&h)) && h &&
               SUCCEEDED(own_->OpenSharedResource(h,IID_PPV_ARGS(&on_own))) && on_own;
    }
    // The game device's work so far (render thread): its fence value, and whether the GPU passed it (any thread)
    std::uint64_t mark_game() noexcept {game_ctx4_->Signal(game_fence_.Get(),++game_value_);game_ctx_->Flush();return game_value_;}
    bool game_done(std::uint64_t v) const noexcept {return game_fence_ && game_fence_->GetCompletedValue()>=v;}
    // A store into a runtime image on the own device (the frame thread, before its release); the value store_done() checks
    std::uint64_t copy_store(ID3D11Texture2D* runtime,ID3D11Texture2D* store_on_own) noexcept {
        if(!own_ctx_ || !runtime || !store_on_own) return 0;
        if(!store_fence_ && FAILED(own5_->CreateFence(0,D3D11_FENCE_FLAG_NONE,IID_PPV_ARGS(&store_fence_)))) return 0;
        own_ctx_->CopyResource(runtime,store_on_own);const auto v=++store_value_;own_ctx4_->Signal(store_fence_.Get(),v);own_ctx_->Flush();
        store_copies_.fetch_add(1,std::memory_order_relaxed);return v;
    }
    // v1697 fresh repeats: the own device's view of the mirror of `chain`'s last released image (the render thread, right after released())
    ID3D11Texture2D* last_mirror(std::uintptr_t chain) const noexcept {
        const auto at=chains_.find(chain);return at==chains_.end() || at->second.last>=at->second.images.size()?nullptr:at->second.images[at->second.last].game_on_own.Get();}
    // 2026-12-10 (delivery F): the game device's mirror of `chain`'s last released image, for a copy on the game's own context
    ID3D11Texture2D* last_game_mirror(std::uintptr_t chain) const noexcept {
        const auto at=chains_.find(chain);return at==chains_.end() || at->second.last>=at->second.images.size()?nullptr:at->second.images[at->second.last].game.Get();}
    // src into dst at (x,0) on the own device (the frame thread); the value store_done() checks
    std::uint64_t copy_region(ID3D11Texture2D* dst,UINT x,ID3D11Texture2D* src) noexcept {
        if(!own_ctx_ || !dst || !src) return 0;
        if(!store_fence_ && FAILED(own5_->CreateFence(0,D3D11_FENCE_FLAG_NONE,IID_PPV_ARGS(&store_fence_)))) return 0;
        own_ctx_->CopySubresourceRegion(dst,0,x,0,0,src,0,nullptr);const auto v=++store_value_;own_ctx4_->Signal(store_fence_.Get(),v);own_ctx_->Flush();return v;
    }
    bool store_done(std::uint64_t v) const noexcept {return !v || (store_fence_ && store_fence_->GetCompletedValue()>=v);}
    /* v1755: whether work signalled by signal_work() on the own device has completed (own-queue gap passes check this). */
    bool work_done(std::uint64_t v) const noexcept {return !v || (own_fence_ && own_fence_->GetCompletedValue()>=v);}
    std::uint64_t store_copies() const noexcept {return store_copies_.load(std::memory_order_relaxed);}
    std::uint64_t last_copy_value() const noexcept {return own_value_;}

private:
    struct Image {Com<ID3D11Texture2D> runtime,game,game_on_own;std::uint64_t last_copy{};};
    struct Chain {std::vector<Image> images;std::deque<std::uint32_t> acquired;std::size_t waited{};std::uint32_t last{~0u};};
    bool fail(const char* why) noexcept {try {why_=why;} catch(...) {}reset();return false;}
    static bool shared_fence(ID3D11Device5* owner,ID3D11Device5* other,Com<ID3D11Fence>& fence,Com<ID3D11Fence>& opened) noexcept {
        if(FAILED(owner->CreateFence(0,D3D11_FENCE_FLAG_SHARED,IID_PPV_ARGS(&fence)))) return false;
        HANDLE handle{};
        if(FAILED(fence->CreateSharedHandle(nullptr,GENERIC_ALL,nullptr,&handle)) || !handle) return false;
        const HRESULT hr=other->OpenSharedFence(handle,IID_PPV_ARGS(&opened));
        CloseHandle(handle);
        return SUCCEEDED(hr) && opened;
    }
    // A texture on the game device with the runtime image's description, shared (legacy handle: any 2D single-mip format), opened on the own
    // device.
    bool make_mirror(ID3D11Texture2D* runtime,Image& out) noexcept {
        if(!runtime) return refused("no image",{},S_OK);
        D3D11_TEXTURE2D_DESC desc{};runtime->GetDesc(&desc);
        if(desc.MipLevels!=1 || desc.SampleDesc.Count!=1 || desc.ArraySize!=1) return refused("mipmapped, multisampled or array image",desc,S_OK);
        desc.Usage=D3D11_USAGE_DEFAULT;desc.CPUAccessFlags=0;desc.MiscFlags=D3D11_RESOURCE_MISC_SHARED;
        if(!desc.BindFlags) desc.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        if(const HRESULT hr=game_->CreateTexture2D(&desc,nullptr,&out.game);FAILED(hr)) return refused("CreateTexture2D",desc,hr);
        Com<IDXGIResource> resource;HANDLE handle{};
        if(const HRESULT hr=out.game.As(&resource);FAILED(hr)) return refused("IDXGIResource",desc,hr);
        if(const HRESULT hr=resource->GetSharedHandle(&handle);FAILED(hr) || !handle) return refused("GetSharedHandle",desc,hr);
        if(const HRESULT hr=own_->OpenSharedResource(handle,IID_PPV_ARGS(&out.game_on_own));FAILED(hr) || !out.game_on_own) return refused("OpenSharedResource",desc,hr);
        out.runtime=runtime;out.last_copy=0;
        return true;
    }
    bool refused(const char* call,const D3D11_TEXTURE2D_DESC& desc,HRESULT hr) noexcept {
        try {
            char text[192];
            std::snprintf(text,sizeof text,"%s 0x%08lx: %ux%u format %u mips %u array %u samples %u bind 0x%x misc 0x%x",call,static_cast<unsigned long>(hr),
                desc.Width,desc.Height,static_cast<unsigned>(desc.Format),desc.MipLevels,desc.ArraySize,desc.SampleDesc.Count,desc.BindFlags,desc.MiscFlags);
            mirror_failure_=text;
        } catch(...) {}
        return false;
    }
    // The copy's fence values are fixed here (own_value_: what a frame waits for); the copy itself is queued in order by pump().
    void copy(Image& image) noexcept {
        game_ctx4_->Signal(game_fence_.Get(),++game_value_);
        game_ctx_->Flush();  // the own device's wait (or the CPU check) can only end once the game device's work and its signal reach the GPU
        try {std::lock_guard<std::mutex> l(pending_m_);pending_.push_back({image.runtime,image.game_on_own,game_value_,++own_value_});} catch(...) {return;}
        image.last_copy=own_value_;pending_cv_.notify_one();
        pump(!lazy_.load(std::memory_order_acquire));   // eager: behind a GPU-side wait, at once (as before v1689)
    }
    bool self_test() noexcept {
        D3D11_TEXTURE2D_DESC desc{};desc.Width=desc.Height=16;desc.MipLevels=desc.ArraySize=1;desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count=1;desc.Usage=D3D11_USAGE_DEFAULT;desc.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
        Com<ID3D11Texture2D> runtime;
        if(FAILED(own_->CreateTexture2D(&desc,nullptr,&runtime))) return false;
        Image image;if(!make_mirror(runtime.Get(),image)) return false;
        copy(image);
        return true;
    }
    Com<ID3D11Device> game_;Com<ID3D11Device5> game5_;Com<ID3D11DeviceContext> game_ctx_;Com<ID3D11DeviceContext4> game_ctx4_;
    Com<ID3D11Device> own_;Com<ID3D11Device5> own5_;Com<ID3D11DeviceContext> own_ctx_;Com<ID3D11DeviceContext4> own_ctx4_;
    Com<ID3D11Fence> game_fence_,game_fence_on_own_,own_fence_,own_fence_on_game_;
    std::uint64_t game_value_{},own_value_{};Com<ID3D11Fence> store_fence_;std::uint64_t store_value_{};std::atomic<std::uint64_t> store_copies_{};
    int gpu_priority_set_{};
    struct Pending {Com<ID3D11Texture2D> runtime,game_on_own;std::uint64_t a{},b{};};
    // The pumper: queues each copy the moment the game device's fence passes it (an event on the fence, not a poll), at high priority
    void pumper_loop_() noexcept {
        SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_HIGHEST);
        const HANDLE ev=CreateEventW(nullptr,FALSE,FALSE,nullptr);if(!ev) return;
        for(;;) {
            std::uint64_t a=0;
            {std::unique_lock<std::mutex> l(pending_m_);pending_cv_.wait_for(l,std::chrono::milliseconds(50),[&] {return pumper_quit_ || (!pending_.empty() && lazy_.load(std::memory_order_acquire));});
             if(pumper_quit_) break;if(pending_.empty() || !lazy_.load(std::memory_order_acquire)) continue;a=pending_.front().a;}
            if(game_fence_->GetCompletedValue()<a && SUCCEEDED(game_fence_->SetEventOnCompletion(a,ev))) WaitForSingleObject(ev,20);
            if(lazy_.load(std::memory_order_acquire)) pump(false);
        }
        CloseHandle(ev);
    }
    void stop_pumper_() noexcept {
        try {if(!pumper_.joinable()) return;{std::lock_guard<std::mutex> l(pending_m_);pumper_quit_=true;}pending_cv_.notify_all();pumper_.join();} catch(...) {}
    }
    std::condition_variable pending_cv_;std::thread pumper_;bool pumper_quit_{};
    std::mutex pending_m_;std::deque<Pending> pending_;std::atomic<std::uint64_t> queued_{},lazy_copies_{};std::atomic<bool> lazy_{};
    std::map<std::uintptr_t,Chain> chains_;
    std::string why_,mirror_failure_;
    std::atomic<std::uint64_t> copies_{},failures_{},mirrored_chains_{};
    std::atomic<std::size_t> chain_count_{};
};
} // namespace d2vr
