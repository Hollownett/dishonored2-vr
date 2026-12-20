#pragma once
// In-game frame bridge. Uses the game's existing D3D11 device; never clears its
// pipeline state or changes the registered runtime. Frame calls stay on Present.
#define XR_NO_PROTOTYPES
#define XR_USE_PLATFORM_WIN32
#define XR_USE_GRAPHICS_API_D3D11
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <functional>
#include "holster_hint.hpp"
#include "slot_icon.hpp"
#include "menu_chain_policy.hpp"
#include "game_profile.hpp"
#include "alternate_eye.hpp"
#include "frame_pacer.hpp"
#include "spacewarp_safe_mid.hpp"
#include "xr_own_device.hpp"
#include "late_warp.hpp"
#include "refresh_rate_policy.hpp"
#include "stale_eye_warp.hpp"
#include "spacewarp_math.hpp"
#include "spacewarp_v2.hpp"
#include "spacewarp_variable.hpp"
#include "slot_schedule.hpp"
#include "steamvr_meter.hpp"
#include "warp_play_space.hpp"
#include "afw_vsh.hpp"
#include "vr_menu_imgui.hpp"
#include "context_state.hpp"
#include "mod_gpu_timer.hpp"
#include "controller_input.hpp"
#include "render_size.hpp"
#include "canted_fov.hpp"
#include "visibility_mask.hpp"
#include "visibility_stamp.hpp"
#include "foveated_upscale.hpp"
#include "menu_panel.hpp"
#include "y_hold.hpp"
#include "xr_continuity.hpp"
#include "xr_layer_pose.hpp"
#include "xr_frame_hardening.hpp"
#include "xr_fault_policy.hpp"
#include "eye_antialiasing.hpp"
#include "eye_sharpen.hpp"
#include "eye_resolve.hpp"
#include "desktop_mirror.hpp"
#include "settings_panel_image.hpp"
#include "settings_menu_layout.hpp"
#include "vr_preferences.hpp"
#include "menu_input.hpp"
#include "menu_pointer.hpp"
#include "controls_guide_image.hpp"
#include "guide_navigation.hpp"
#include "comfort_vignette.hpp"
#include "overlay_dirty.hpp"
#include "xr_cpu_spans.hpp"
#include "grab_beam.hpp"
#include "world_ui_pose.hpp"
#include "note_reading.hpp"
#include "note_eye_art.hpp"
#include "note_hand_mesh.hpp"
#include "note_hand_pose.hpp"
#include "native_arm_binding_snapshot.hpp"
#include "hud_window.hpp"
#include "wrist_hud_image.hpp"
#include "native_hud_fallback.hpp"
#include "native_eye_art.hpp"
#include "eye_reticle.hpp"
#include "spyglass_lens.hpp"
#include "spyglass_scope.hpp"
#include "head_calibration.hpp"
#include "xr_floor_datum.hpp"
#include "vr_settings_native.hpp"
#include <algorithm>
#include <array>
#include <utility>
#include <cstring>
#include <stdexcept>
#include <string>
#include <cstdio>
#include <vector>
#include <memory>
#include <chrono>
#include <mutex>
#include <condition_variable>
#include <map>
#include <thread>
#include <sstream>
#include <iomanip>
#include <fstream>

namespace d2vr {
// Object-art destination for in-game tutorials: not object-anchored, so it is drawn on a
// panel locked ~1.2 m ahead of the head, slightly below eye level (publisher point ignored).
inline constexpr unsigned tutorial_art_slot=10;
// Processing provenance for the exact source passed to the synchronous base
// transfer observer. A kept eye inherits the work done when it was rendered.
struct EyeTransferProcessing {
    bool valid{},smaa_applied{},cas_applied{},kept{};
    int temporal_mode{};float cas_sharpness{};
};
inline std::optional<Vec3> head_locked_art_point(const XrPosef& left,const XrPosef& right,Vec3 offset={0,-.25,-1.2}) {
    try {
        const Vec3 head{(left.position.x+right.position.x)*.5,(left.position.y+right.position.y)*.5,(left.position.z+right.position.z)*.5};
        const auto q=normalized({left.orientation.x,left.orientation.y,left.orientation.z,left.orientation.w});
        const auto point=head+rotated(q,offset);
        if(!finite(point))return {};
        return point;
    }catch(...){return {};}
}
// v1729 F diagnostics: presenter-trace.csv. One text row per refresh in a fixed ring (the last 60 s), rewritten every 5 s and at close,
// by a writer thread, the same way slot-trace.csv is written (mutex, ostringstream-style rows, a detached write outside the frame path).
class PresenterTraceWriter {
public:
    static constexpr unsigned cap=9000,row_len=256;
    ~PresenterTraceWriter() {stop();}
    void start(const std::wstring& path) noexcept {
        bool expected=false;
        if(!running_.compare_exchange_strong(expected,true)) return;
        try {
            path_=path;
            rows_.reset(new Row[cap]());
            {std::lock_guard<std::mutex> g(m_);head_=0;count_=0;}
            if(!write_all_()) {running_.store(false);return;}
            worker_=std::thread([this] {run();});
        } catch(...) {running_.store(false);}
    }
    bool on() const noexcept {return running_.load(std::memory_order_acquire);}
    void push(std::int64_t qpc_us,const char* text) noexcept {
        if(!running_.load(std::memory_order_relaxed) || !text || !rows_) return;
        try {
            std::lock_guard<std::mutex> g(m_);
            while(count_>0 && rows_[head_].qpc_us<qpc_us-60'000'000) {head_=(head_+1)%cap;--count_;}
            if(count_==cap) {head_=(head_+1)%cap;--count_;}
            Row& r=rows_[(head_+count_)%cap];r.qpc_us=qpc_us;
            const std::size_t n=std::strlen(text);const std::size_t k=n<row_len-1?n:row_len-1;
            std::memcpy(r.text,text,k);r.text[k]=0;
            ++count_;
        } catch(...) {}
    }
    void stop() noexcept {
        try {
            if(!running_.exchange(false)) return;
            cv_.notify_all();
            if(worker_.joinable()) worker_.join();
            write_all_();
        } catch(...) {}
    }
private:
    struct Row {std::int64_t qpc_us{};char text[row_len]{};};
    static const char* header() noexcept {
        return
            "qpc_us,wait_return_us,predicted_display,choice,reason,newest_pkt_id,newest_pkt_display,packet_fence,packet_wait_us,gen_target,gen_fence,gen_wait_us,end_us,end_call_ms,gen_pass_gpu_ms,pinned_k\n"
            "# reason: 1 drop_ring_ready 2 drop_ring_late 3 drop_real_ready 4 drop_real_late 5 drop_slot_ended 6 drop_store_failed"
            " 11 repeat_nothing_shown 12 repeat_gen_store_busy 13 repeat_gen_not_finished 14 repeat_gen_wrong_slot"
            " 15 repeat_no_real_complete 16 repeat_no_real_yet 17 repeat_no_packet 18 repeat_no_gen 20 gen_backup\n"
            "# packet_fence: 0 none 1 ready 2 fence pending 3 future (display > refresh) 4 due but not picked;"
            " gen_fence: 0 none 1 ready 2 fence pending 3 store failed 4 wrong slot 5 due but not picked\n";
    }
    void run() noexcept {
        try {
            std::unique_lock<std::mutex> l(m_);
            while(running_.load(std::memory_order_acquire)) {
                if(cv_.wait_for(l,std::chrono::seconds(5),[this] {return !running_.load(std::memory_order_acquire);})) break;
                l.unlock();write_all_();l.lock();
            }
        } catch(...) {}
    }
    bool write_all_() noexcept {
        try {
            snapshot_.clear();
            {
                std::lock_guard<std::mutex> g(m_);
                snapshot_.reserve(count_);
                for(unsigned i=0;i<count_;++i) snapshot_.push_back(rows_[(head_+i)%cap]);
            }
            std::ofstream out(path_,std::ios::trunc);
            if(!out.is_open()) return false;
            out<<header();
            for(const auto& r:snapshot_) out<<r.text<<'\n';
            out.flush();
            return static_cast<bool>(out);
        } catch(...) {return false;}
    }
    std::mutex m_;std::condition_variable cv_;std::thread worker_;
    std::unique_ptr<Row[]> rows_;unsigned head_{},count_{};
    std::vector<Row> snapshot_;std::wstring path_;std::atomic<bool> running_{false};
};
class GameXr {
    ContextState graphics_state_;
    std::unique_ptr<EyeAntialiasing> antialiasing_;
    bool antialiasing_enabled_{};
    std::unique_ptr<EyeSharpen> sharpen_;
    std::unique_ptr<EyeResolve> resolve_;
    std::array<EyeTransferProcessing,2> transfer_processing_{},alt_processing_{};
    std::unique_ptr<DesktopMirror> mirror_;
    VrSettings settings_;
    AvatarCalibration avatar_calibration_;
    std::uint64_t avatar_prompt_reference_epoch_{};
    std::optional<NativeAvatarMeasurements> avatar_measurements_;
    bool settings_enabled_{};
    Microsoft::WRL::ComPtr<ID3D11Texture2D> settings_texture_;
    struct AfwCapture {Microsoft::WRL::ComPtr<ID3D11Texture2D> rebuilt,prev,fresh,fresh_depth,fresh_rig;std::uint64_t frame{};UINT eye{};bool pending{};int index{};} afw_capture_;
    // 2026-11-29 truth mode: a capture is a GPU copy into a staging texture; afw_capture_pump_ (once a frame) maps the oldest finished one
    // without waiting for the GPU and a thread writes it. Writing 44-66 MB at the capture stalled the game 55-77 ms between a generated
    // frame's source and its truth (the truth frame's game step was 8-10 normal ones); a blocking flush after the batch stalled the next one.
    struct CapturePending {Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;std::wstring name;std::uint64_t frame{};};
    std::vector<CapturePending> capture_pending_;
    // the staging textures are kept and reused (capture_prewarm_ makes them one a frame while nothing is captured): creating ten 11 MB
    // staging textures in a capture frame took it to 13-25 ms (paced 11.1), and the game's step grew with it (truth t12: walk 3-10 %)
    std::vector<Microsoft::WRL::ComPtr<ID3D11Texture2D>> capture_pool_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> capture_staging_(const D3D11_TEXTURE2D_DESC& like,bool reuse=true) {
        if(reuse) for(std::size_t i=0;i<capture_pool_.size();++i) {D3D11_TEXTURE2D_DESC d{};capture_pool_[i]->GetDesc(&d);
            if(d.Width==like.Width && d.Height==like.Height && d.Format==like.Format) {auto s=capture_pool_[i];capture_pool_.erase(capture_pool_.begin()+static_cast<std::ptrdiff_t>(i));return s;}}
        Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);
        D3D11_TEXTURE2D_DESC d=like;d.Usage=D3D11_USAGE_STAGING;d.BindFlags=0;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;d.MiscFlags=0;d.MipLevels=1;d.ArraySize=1;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> s;if(FAILED(device->CreateTexture2D(&d,nullptr,&s))) s.Reset();return s;
    }
    void capture_prewarm_(ID3D11Texture2D* like,unsigned want) {   // one more pooled staging texture shaped like `like`, up to `want`
        if(!like) return;D3D11_TEXTURE2D_DESC l{};like->GetDesc(&l);unsigned have=0;
        for(const auto& s:capture_pool_) {D3D11_TEXTURE2D_DESC d{};s->GetDesc(&d);have+=d.Width==l.Width && d.Height==l.Height && d.Format==l.Format;}
        if(have<want) if(auto s=capture_staging_(l,false)) capture_pool_.push_back(s);
    }
    static std::size_t capture_bpp_(DXGI_FORMAT f) {   // 2026-12-06 (H3): bytes per texel of the formats a capture holds (R8 masks, RGBA8 images, R32 depth, RGBA16F motion, RGBA32F)
        if(f>=DXGI_FORMAT_R8_TYPELESS && f<=DXGI_FORMAT_A8_UNORM) return 1;
        if(f>=DXGI_FORMAT_R16G16B16A16_TYPELESS && f<=DXGI_FORMAT_R16G16B16A16_SINT) return 8;
        if(f>=DXGI_FORMAT_R32G32B32A32_TYPELESS && f<=DXGI_FORMAT_R32G32B32A32_SINT) return 16;
        return 4;
    }
    void afw_capture_save_(ID3D11Texture2D* texture,const std::wstring& name) {
        if(spacewarp_truth) {
            D3D11_TEXTURE2D_DESC d{};texture->GetDesc(&d);
            if(capture_pending_.size()<400) if(auto copy=capture_staging_(d)) {context_->CopyResource(copy.Get(),texture);capture_pending_.push_back({copy,name,alternate_frame});}
            return;
        }
        afw_capture_write_(texture,name);
    }
    // 2026-11-29 truth A/B: a batch from a fixed capture index (`spacewarp capture N at K`), so a batch left unfinished by retries (the
    // timing check) cannot shift every later index; its unfinished capture is dropped
public:
    void spacewarp_capture_from(int k) {
        for(const int e:sw_truth_pending_) if(e>=0) {wchar_t s[64];swprintf_s(s,L"sw-truth-%02d-",e);afw_capture_drop_(s);}
        sw_truth_pending_={-1,-1};sw_truth_missed_=false;if(k>=0) sw_capture_index_=k;
    }
private:
    void afw_capture_drop_(const std::wstring& prefix) {
        for(const auto& c:capture_pending_) if(c.name.rfind(prefix,0)==0 && capture_pool_.size()<64) capture_pool_.push_back(c.staging);
        capture_pending_.erase(std::remove_if(capture_pending_.begin(),capture_pending_.end(),[&](const auto& c){return c.name.rfind(prefix,0)==0;}),capture_pending_.end());
    }
    void afw_capture_pump_() {   // the oldest copy two frames old or more (a truth decision drops its set first), if the GPU has finished it
        if(capture_pending_.empty() || capture_pending_.front().frame+2>alternate_frame) return;
        auto c=capture_pending_.front();D3D11_TEXTURE2D_DESC d{};c.staging->GetDesc(&d);D3D11_MAPPED_SUBRESOURCE m{};
        const HRESULT hr=context_->Map(c.staging.Get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&m);
        if(hr==DXGI_ERROR_WAS_STILL_DRAWING) return;
        capture_pending_.erase(capture_pending_.begin());if(FAILED(hr)) return;
        const std::size_t bpp=capture_bpp_(d.Format),row=static_cast<std::size_t>(d.Width)*bpp;
        std::vector<char> data(row*d.Height);
        for(UINT y=0;y<d.Height;++y) std::memcpy(data.data()+y*row,static_cast<const char*>(m.pData)+static_cast<std::size_t>(y)*m.RowPitch,row);
        context_->Unmap(c.staging.Get(),0);if(capture_pool_.size()<64) capture_pool_.push_back(c.staging);
        std::thread([data=std::move(data),path=afw_capture_dir+L"\\"+c.name,w=d.Width,h=d.Height,f=static_cast<unsigned>(d.Format)] {
            try {std::ofstream(path+L".rgba",std::ios::binary|std::ios::trunc).write(data.data(),static_cast<std::streamsize>(data.size()));
                 std::ofstream(path+L".json",std::ios::trunc)<<"{\"width\":"<<w<<",\"height\":"<<h<<",\"format\":"<<f<<"}"<<std::endl;} catch(...) {}
        }).detach();
    }
    void afw_capture_write_(ID3D11Texture2D* texture,const std::wstring& name) {
        Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);
        D3D11_TEXTURE2D_DESC d{};texture->GetDesc(&d);d.Usage=D3D11_USAGE_STAGING;d.BindFlags=0;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;d.MiscFlags=0;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;D3D11_MAPPED_SUBRESOURCE m{};
        if(FAILED(device->CreateTexture2D(&d,nullptr,&staging))) return;
        context_->CopyResource(staging.Get(),texture);
        if(FAILED(context_->Map(staging.Get(),0,D3D11_MAP_READ,0,&m))) return;
        std::ofstream out(afw_capture_dir+L"\\"+name+L".rgba",std::ios::binary|std::ios::trunc);
        const std::streamsize bpp=static_cast<std::streamsize>(capture_bpp_(d.Format)); // R8 masks; RGBA8 images, R32 depth, RGBA16F motion
        for(UINT y=0;y<d.Height;++y) out.write(static_cast<const char*>(m.pData)+static_cast<std::size_t>(y)*m.RowPitch,static_cast<std::streamsize>(d.Width)*bpp);
        context_->Unmap(staging.Get(),0);
        std::ofstream meta(afw_capture_dir+L"\\"+name+L".json",std::ios::trunc);meta<<"{\"width\":"<<d.Width<<",\"height\":"<<d.Height<<",\"format\":"<<d.Format<<"}"<<std::endl;
    }
    bool settings_gpu_image_{}; // the settings quad copies settings_texture_ (ImGui) instead of settings_pixels_ (GDI)
    std::unique_ptr<VrMenuImgui> imgui_menu_;bool imgui_menu_failed_{},y_hold_settings_pending_{};unsigned undrawable_run_{};
    std::unique_ptr<DesktopMirror> settings_compositor_;
    std::vector<unsigned char> settings_pixels_;XrSwapchain settings_chain_{};std::vector<XrSwapchainImageD3D11KHR> settings_images_;
    bool settings_in_world_{}; // the panel was opened during play: a world-locked quad, not part of the eye image
    bool native_pointer_enabled_{};
    YHoldMenu y_hold_menu_;
public:
    bool wheel_native_pointer=true; // build/wheel-no-pointer: the wheel selects by stick only (pointer events switch it to keyboard glyphs)
private:
    XrSwapchain pointer_chain_{};
    std::array<XrSwapchain,2> holster_chain_{};std::array<std::vector<XrSwapchainImageD3D11KHR>,2> holster_images_;   // 2026-11-27 holster / pouch hint per hand
    std::array<std::optional<HolsterHint>,2> holster_hint_{};UINT64 holster_hint_tick_{};
    std::uint64_t holster_hint_pose_epoch_{},holster_hint_reference_epoch_{};
    // 2026-11-28 the slot icons (slot_icon.hpp): 3 icons x (approach, inside), composed once per art generation in prepare_overlays (~50 ms)
    std::unique_ptr<std::array<slot_icon::Image,6>> slot_icons_;std::unique_ptr<slot_icon::Image> slot_frame_;std::uint64_t slot_icons_gen_{};
    std::array<bool,3> slot_ready_{};   // per HintIcon: its art was imported (v1531: no art, no icon)
    std::vector<XrSwapchainImageD3D11KHR> pointer_images_;
    XrSwapchain hint_chain_{};
    XrSwapchain dot_chain_{};std::vector<XrSwapchainImageD3D11KHR> dot_images_;std::vector<bool> dot_filled_;
    // Frame-submission hardening (xr_frame_hardening.hpp): an opaque-black chain made between frames for the "never an empty frame" fallback.
    static constexpr unsigned blank_texture_size=64;
    XrSwapchain blank_chain_{};std::vector<XrSwapchainImageD3D11KHR> blank_images_;std::vector<bool> blank_filled_;
    LastGoodProjection last_good_projection_;
    std::uint64_t last_good_scene_{};  // scene_id of the authored scene the last good projection came from (0: gameplay or none)
    EventLogLimiter chain_event_limiter_{120,40,10000},empty_event_limiter_{120,20,10000};
    UINT64 present_count_{};
    // Locomotion comfort vignette: a head-locked quad showing a black ring texture, created by prepare_overlays between frames.
    static constexpr unsigned vignette_texture_size=96; // not a multiple of 64: the wrist test tells wrist canvases apart by width
    XrSwapchain vignette_chain_{};std::vector<XrSwapchainImageD3D11KHR> vignette_images_;std::vector<bool> vignette_filled_;
    std::vector<std::uint8_t> vignette_ring_,vignette_baked_,vignette_solid_pixels_;bool vignette_solid_{};std::uint64_t vignette_mode_gen_{};
    XrSpace view_space_{}; // unused: the VIEW-space quad was rejected by SteamVR (POSE_INVALID); the ring is rebuilt from the head pose in LOCAL space
    bool color_scale_supported_{}; // XR_KHR_composition_layer_color_scale_bias enabled on the instance
    // v1105 probe (read-only): the runtime's extension list and, with XR_KHR_visibility_mask, each eye's hidden area, logged once to
    // xr-recoveries.log (and again after a mask-changed event). Nothing is drawn with the mask yet.
    std::string xr_extensions_;bool visibility_mask_supported_{};PFN_xrGetVisibilityMaskKHR xrGetVisibilityMaskKHR_{};
    bool extensions_logged_{};std::array<bool,2> visibility_mask_logged_{};
    // v1106: each eye's hidden mesh (tangent xy pairs + indices), kept for the depth stamp, and the inputs its geometry was built from
    std::array<std::vector<float>,2> mask_xy_{};std::array<std::vector<std::uint32_t>,2> mask_indices_{};
    std::array<std::array<float,4>,2> stamp_fov_{};bool stamp_canted_{};bool stamp_built_{};unsigned stamp_mask_epoch_{},stamp_built_epoch_{~0u};
    // Plan 1.4: the runtime answered xrGetVisibilityMaskKHR successfully with an EMPTY hidden mesh for this eye (SteamVR / Steam Link):
    // the stamp then uses the built-in lens_mask_fallback (visibility_mask.hpp), unless build/no-mask-fallback.
    std::array<bool,2> mask_empty_{};
    inline static std::array<bool,2> mask_data_logged_{}; // the runtime mesh's vertices and indices, logged once per process
    void update_visibility_stamp_() {
        if(!views_valid_ || !VisibilityStamp::enabled.load(std::memory_order_relaxed)) return;
        bool same=stamp_built_ && stamp_canted_==canted_views && stamp_built_epoch_==stamp_mask_epoch_;
        for(unsigned eye=0;eye<2 && same;++eye) {
            const auto& f=views_[eye].fov;const std::array<float,4> now{f.angleLeft,f.angleRight,f.angleUp,f.angleDown};
            for(int k=0;k<4;++k) if(std::abs(now[k]-stamp_fov_[eye][k])>1e-5f) same=false;
        }
        if(same) return;
        if(!VisibilityStamp::create(device_for_stamp_())) return;
        for(unsigned eye=0;eye<2;++eye) {
            const auto& f=views_[eye].fov;stamp_fov_[eye]={f.angleLeft,f.angleRight,f.angleUp,f.angleDown};
            RenderFrustum render{{0,0,0,1},std::tan(std::max(-f.angleLeft,f.angleRight)),std::tan(std::max(f.angleUp,-f.angleDown))};
            if(canted_views) if(const auto c=canted_fov(f.angleLeft,f.angleRight,f.angleUp,f.angleDown)) render={c->rotation,std::tan(c->half_x),std::tan(c->half_y)};
            const bool runtime_mesh=!mask_xy_[eye].empty() && !mask_indices_[eye].empty();
            const auto source=lens_mask_source(runtime_mesh || mask_empty_[eye],runtime_mesh?mask_xy_[eye].size()/2:0,runtime_mesh?mask_indices_[eye].size():0,
                VisibilityStamp::fallback_allowed.load(std::memory_order_relaxed));
            LensMaskFallback fallback;
            if(source==LensMaskSource::fallback) fallback=lens_mask_fallback(f.angleLeft,f.angleRight,f.angleUp,f.angleDown,VisibilityStamp::fallback_scale.load(std::memory_order_relaxed));
            const bool use_fallback=!fallback.xy.empty();
            const auto& xy=use_fallback?fallback.xy:mask_xy_[eye];const auto& ix=use_fallback?fallback.indices:mask_indices_[eye];
            VisibilityStamp::publish(eye,visibility_stamp_triangles(xy.empty()?nullptr:xy.data(),xy.size()/2,ix.empty()?nullptr:ix.data(),ix.size(),
                f.angleLeft,f.angleRight,f.angleUp,f.angleDown,render,.01));
            float share=0;
            if(use_fallback) {const auto s=visibility_mask_stats(xy.data(),xy.size()/2,ix.data(),ix.size(),f.angleLeft,f.angleRight,f.angleUp,f.angleDown,render);if(s.valid) share=static_cast<float>(s.hidden_of_fov);}
            VisibilityStamp::fallback_used[eye]=use_fallback;VisibilityStamp::fallback_share[eye]=share;
        }
        stamp_canted_=canted_views;stamp_built_epoch_=stamp_mask_epoch_;stamp_built_=true;
    }
    // v1107: each eye's optical centre and fovea half extents in the render frustum's NDC, for FsrTaa's foveated FSR 4 box.
    void update_fovea_() {
        if(!views_valid_) return;
        const double t=std::tan(static_cast<double>(fovea::half_deg.load())*0.017453292519943295);
        for(unsigned eye=0;eye<2;++eye) {
            const auto& f=views_[eye].fov;
            RenderFrustum render{{0,0,0,1},std::tan(std::max(-f.angleLeft,f.angleRight)),std::tan(std::max(f.angleUp,-f.angleDown))};
            if(canted_views) if(const auto c=canted_fov(f.angleLeft,f.angleRight,f.angleUp,f.angleDown)) render={c->rotation,std::tan(c->half_x),std::tan(c->half_y)};
            const auto centre=visibility_mask_detail::project(render,0,0);
            if(std::isnan(centre[0])) return;
            fovea::centre_x[eye]=static_cast<float>(centre[0]/render.tan_x);fovea::centre_y[eye]=static_cast<float>(centre[1]/render.tan_y);
            fovea::half_x[eye]=static_cast<float>(t/render.tan_x);fovea::half_y[eye]=static_cast<float>(t/render.tan_y);
        }
        fovea::published=true;
    }
    ID3D11Device* device_for_stamp_() {Microsoft::WRL::ComPtr<ID3D11Device> d;if(context_) context_->GetDevice(&d);return d.Get();} // the game's device outlives the call
    void log_visibility_mask_() {
        if(!observe_xr_event || !views_valid_) return;
        if(!extensions_logged_) {extensions_logged_=true;observe_xr_event(("xr-probe runtime extensions: "+xr_extensions_).c_str());}
        for(std::uint32_t eye=0;eye<2;++eye) {
            if(visibility_mask_logged_[eye]) continue;
            visibility_mask_logged_[eye]=true;
            char line[512];
            if(!xrGetVisibilityMaskKHR_) {std::snprintf(line,sizeof line,"xr-probe %s eye: XR_KHR_visibility_mask unavailable",eye?"right":"left");observe_xr_event(line);continue;}
            XrVisibilityMaskKHR mask{XR_TYPE_VISIBILITY_MASK_KHR};
            const auto kind=XR_VISIBILITY_MASK_TYPE_HIDDEN_TRIANGLE_MESH_KHR;
            XrResult r=xrGetVisibilityMaskKHR_(session_,XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,eye,kind,&mask);
            std::vector<XrVector2f> vertices(mask.vertexCountOutput);std::vector<std::uint32_t> indices(mask.indexCountOutput);
            if(XR_SUCCEEDED(r) && !vertices.empty() && !indices.empty()) {
                mask.vertexCapacityInput=static_cast<std::uint32_t>(vertices.size());mask.vertices=vertices.data();
                mask.indexCapacityInput=static_cast<std::uint32_t>(indices.size());mask.indices=indices.data();
                r=xrGetVisibilityMaskKHR_(session_,XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,eye,kind,&mask);
            }
            if(XR_FAILED(r) || vertices.empty() || indices.empty()) {
                // Plan 1.4: a successful answer with no triangles means this runtime has no lens mask: the stamp uses the built-in one.
                const bool empty=XR_SUCCEEDED(r);const auto& f=views_[eye].fov;
                if(empty && (mask_xy_[eye].size() || !mask_empty_[eye])) {mask_xy_[eye].clear();mask_indices_[eye].clear();mask_empty_[eye]=true;++stamp_mask_epoch_;}
                const bool fallback=empty && VisibilityStamp::fallback_allowed.load(std::memory_order_relaxed);
                std::snprintf(line,sizeof line,"xr-probe %s eye: hidden mesh result %d, %u vertices, %u indices; fov tan l %.3f r %.3f u %.3f d %.3f; built-in lens mask %s (scale %.2f)",
                    eye?"right":"left",static_cast<int>(r),mask.vertexCountOutput,mask.indexCountOutput,std::tan(f.angleLeft),std::tan(f.angleRight),std::tan(f.angleUp),std::tan(f.angleDown),
                    fallback?"on":empty?"off (build/no-mask-fallback)":"off (no answer)",VisibilityStamp::fallback_scale.load(std::memory_order_relaxed));
                observe_xr_event(line);continue;
            }
            mask_empty_[eye]=false;
            if(!mask_data_logged_[eye]) { // plan 1.4: the runtime's own mesh, so a later build can carry it for runtimes that return none
                mask_data_logged_[eye]=true;
                std::string data=std::string("xr-probe ")+(eye?"right":"left")+" eye: hidden mesh data; fov tan "+std::to_string(std::tan(views_[eye].fov.angleLeft))+' '+
                    std::to_string(std::tan(views_[eye].fov.angleRight))+' '+std::to_string(std::tan(views_[eye].fov.angleUp))+' '+std::to_string(std::tan(views_[eye].fov.angleDown))+"; xy";
                char number[24];
                for(const auto& v:vertices) {std::snprintf(number,sizeof number," %.4f,%.4f",v.x,v.y);data+=number;}
                data+="; indices";
                for(const auto i:indices) data+=' '+std::to_string(i);
                observe_xr_event(data.c_str());
            }
            const auto& f=views_[eye].fov;
            RenderFrustum render{{0,0,0,1},std::tan(std::max(-f.angleLeft,f.angleRight)),std::tan(std::max(f.angleUp,-f.angleDown))}; // plain symmetric frustum
            if(canted_views) if(const auto c=canted_fov(f.angleLeft,f.angleRight,f.angleUp,f.angleDown)) render={c->rotation,std::tan(c->half_x),std::tan(c->half_y)};
            static_assert(sizeof(XrVector2f)==2*sizeof(float));
            mask_xy_[eye].assign(&vertices[0].x,&vertices[0].x+2*vertices.size());mask_indices_[eye]=indices;++stamp_mask_epoch_;
            const auto s=visibility_mask_stats(&vertices[0].x,vertices.size(),indices.data(),indices.size(),f.angleLeft,f.angleRight,f.angleUp,f.angleDown,render);
            std::snprintf(line,sizeof line,"xr-probe %s eye: hidden mesh %zu vertices %zu triangles; hidden %.1f%% of the runtime FOV; %.1f%% of our %s render wasted (mask + outside FOV); "
                "mask x %.3f..%.3f y %.3f..%.3f; fov tan l %.3f r %.3f u %.3f d %.3f%s",eye?"right":"left",vertices.size(),indices.size()/3,s.hidden_of_fov*100,s.wasted_of_render*100,
                canted_views?"canted":"symmetric",s.min_x,s.max_x,s.min_y,s.max_y,std::tan(f.angleLeft),std::tan(f.angleRight),std::tan(f.angleUp),std::tan(f.angleDown),s.valid?"":" (stats invalid)");
            observe_xr_event(line);
        }
    }
    XrCompositionLayerColorScaleBiasKHR vignette_scale_{XR_TYPE_COMPOSITION_LAYER_COLOR_SCALE_BIAS_KHR}; // chained to the quad; lives until xrEndFrame
    bool vignette_runtime_off_{}; // the runtime rejected a frame carrying the vignette: it stays off for this session instead of dropping frames until recovery
    float vignette_baked_opacity_{-1};UINT64 vignette_bake_tick_{};
    std::optional<Vec3> wheel_cursor_;
    bool cylinder_supported_{};XrCompositionLayerCylinderKHR hud_cylinder_{XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR};
    bool world_ui_stale_{},hud_window_stale_{};std::uint64_t world_ui_fresh_tick_{},hud_window_fresh_tick_{};
    // Plan E task 4: an overlay quad whose content did not change re-submits its last released image instead of acquire/draw/release.
    // Each kind has a gate (overlay_dirty.hpp); a swapchain's generation is bumped whenever it is (re)created, so the first frame of a new
    // chain, an epoch change, a failed render and a session restart always render. Knob build/no-overlay-skip draws every frame as before.
    std::array<OverlayDirty,overlay_kind_count> overlay_gate_{};
    std::unordered_map<XrSwapchain,std::uint64_t> chain_generations_;std::uint64_t chain_generation_counter_{};
    std::uint64_t settings_pixel_generation_{},world_ui_draw_tick_{},hud_window_draw_tick_{},unknown_draw_tick_{};
    std::uint64_t chain_generation(XrSwapchain chain) const {const auto at=chain_generations_.find(chain);return at==chain_generations_.end()?0:at->second;}
    // True: draw a fresh image now (the gate stays invalid until overlay_rendered(), so any throw or timeout between the two leaves it
    // dirty). False: re-submit the last released image (counted as a skip).
    bool overlay_needs_image(OverlayKind kind,XrSwapchain chain,std::uint64_t content,std::uint64_t max_hold_ms,OverlayKey& key) {
        auto& gate=overlay_gate_[static_cast<unsigned>(kind)];
        key={chain_generation(chain),pose_epoch(),content};
        if(!overlay_skip_enabled || gate.must_render(key,GetTickCount64(),max_hold_ms)) {gate.invalidate();return true;}
        overlay_stats.note(kind,false);return false;
    }
    void overlay_rendered(OverlayKind kind,const OverlayKey& key) {
        overlay_gate_[static_cast<unsigned>(kind)].rendered(key,GetTickCount64());overlay_stats.note(kind,true);
    }
    void invalidate_overlays() {for(auto& gate:overlay_gate_) gate.invalidate();}
public:
    OverlayStats overlay_stats;
    XrCpuSpans xr_spans; // measurement only: CPU time of each xr-facing step of the frame, both eyes summed
    struct SpanClock { // adds the elapsed CPU time to one span when it goes out of scope
        XrCpuSpans& spans;XrSpan span;std::int64_t start;
        SpanClock(XrCpuSpans& s,XrSpan which) noexcept:spans(s),span(which),start(cpu_time_ns()) {}
        ~SpanClock() {spans.add(span,cpu_time_ns()-start);}
        SpanClock(const SpanClock&)=delete;SpanClock& operator=(const SpanClock&)=delete;
    };
    static inline bool overlay_skip_enabled=true; // build/no-overlay-skip clears it before the first GameXr exists
private:
    std::array<XrSwapchain,2> wrist_chains_{};
    std::array<std::vector<XrSwapchainImageD3D11KHR>,2> wrist_images_;
    std::array<std::vector<Microsoft::WRL::ComPtr<ID3D11RenderTargetView>>,2> wrist_targets_;
    std::array<bool,2> wrist_acquired_{};
    std::array<Microsoft::WRL::ComPtr<ID3D11Query>,2> wrist_retirement_;
    std::array<bool,2> wrist_recreate_{};
    std::array<std::array<UINT,2>,2> wrist_want_{}; // canvas size wrist_layer needs; prepare_overlays creates it between frames
    Microsoft::WRL::ComPtr<ID3D11Query> close_retirement_;
    Microsoft::WRL::ComPtr<ID3D11Query> frame_fence_; // v840: GPU fence after the last xrEndFrame; present() waits on it (one frame in flight)
    bool frame_fence_pending_{};
    Microsoft::WRL::ComPtr<ID3D11Query> ready_fence_; // v1600: SteamVR finished-frame gate (build/steamvr-finished-frame): the game's GPU work of the frame about to be taken a slot
    FramePacer pacer_; // v841: steady paired cadence and the period poses are predicted with (frame_pacer.hpp)
    // Spacewarp state (see spacewarp_enabled): the generation pass, each eye's final image of this Present (the generated frame's
    // source, overlays included so nothing drawn into the eye flickers at half rate), each eye's play space of the last real frame (the
    // locomotion step), and the generated frame waiting for its slot (its layers: the generated projection and the real frame's quads).
    std::unique_ptr<SpacewarpPass> sw_pass_;std::unique_ptr<SpacewarpV2> sw_v2_;   // v1562: spacewarp v2 (build/spacewarp-v2)
    std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>,2> sw_colour_;std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>,2> sw_colour_srv_;
    std::array<bool,2> sw_kept_{};bool sw_keep_{};
    std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>,2> sw_truth_target_;std::array<int,2> sw_truth_pending_{-1,-1};std::uint64_t sw_truth_frame_{};XrTime sw_truth_slot_{};bool sw_truth_missed_{};std::array<std::int64_t,2> sw_waits_{};std::int64_t sw_truth_gap_{};   // truth mode
    struct SwPlay {bool valid{};SwRigid O;XrTime time{};std::uint64_t frame{};GameClock clock{};};   // 2026-11-29: + the frame's game clock
    std::array<std::array<SwPlay,4>,2> sw_play_{};  // per eye the last 4 real frames' play spaces, newest first
    // v1418: each eye's previous real frame for the held-far-part rule (SpacewarpParams::prev_on): its depth (a copy: FsrTaa's is rewritten
    // every frame), the game camera, the drawn grips and which hands were drawn, that render's depth terms, FOV and rectangle, its frame
    struct SwPrev {bool valid{};std::uint64_t frame{};SwRigid S;std::array<SwRigid,2> grips{};unsigned hand_bits{};double m10{},m11{};std::array<double,4> tan{};UINT width{},height{};
                  SwRigid O;std::array<Vec3,2> elbows{};unsigned elbow_bits{};   // v1423: and the play space (the carried-with-the-player test); 2026-11-29 the elbows
                  std::array<double,9> colour_m{1,0,0,0,1,0,0,0,1};std::array<double,4> colour_tan{};bool colour_ok{};};   // 2026-11-29: its colour camera (temporal fill)
    // v1420 (docs/SPACEWARP-PLAN-2026-11-19.md section 14; user, headset v1419: "move the frame generation to its own thread so it does
    // not fall behind"): the generated frame's own thread. v1422 (section 16; headset v1421 hung: the thread inside VDXR's xrEndFrame ->
    // d3d11 waiting on the device's multithread lock, the render thread inside the Steam overlay's Present -> d3d11 -> the NVIDIA driver,
    // the driver's worker spinning; before the hang the same contention stalled real frames for a second: "the arm freezes"): the thread
    // now only WAITS (xrWaitFrame, which makes no D3D11 call in VDXR). When the slot opens the frame is due, and the game's render thread
    // begins and ends it at its next safe point (spacewarp_safe_point: between two of the game's own immediate-context calls, outside
    // present()) or, failing that, at the start of the next present(). Every OpenXR call that touches the game's D3D11 device runs on the
    // render thread again, and no multithread protection is needed.
    // v1432 (user, headset v1431: "game UI has a lot of ghosting"): the real frame's other layers go out with each generated frame in their own
    // order. v1431 took only quads: the HUD window (a cylinder layer) vanished every other frame (a 45 Hz flicker), and the quads anchored to
    // the head (the comfort vignette) or to a hand (the wrist watch) stayed where the real frame put them while the generated image moved on.
    struct SwLayer {
        XrCompositionLayerQuad quad{};XrCompositionLayerCylinderKHR cylinder{};bool is_cylinder{};
        const XrCompositionLayerBaseHeader* header() const noexcept {
            return is_cylinder?reinterpret_cast<const XrCompositionLayerBaseHeader*>(&cylinder):reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quad);}
    };
    struct SwJob {
        enum State {idle,posted,waiting,due,done};
        State state{idle};
        XrTime target{},period{};XrSpace space{};
        std::array<XrCompositionLayerProjectionView,2> views{};std::vector<SwLayer> layers;
        XrFrameState slot{XR_TYPE_FRAME_STATE};  // the slot the thread's wait opened (due)
        bool submitted{},late_slot{},rejected{},fault{},at_safe_point{};XrResult result{XR_SUCCESS};XrFrameState handed{XR_TYPE_FRAME_STATE};const char* what="";
        SwRigid shown{};bool pose_only{},variable{};std::int64_t grace_ns{},open_ns{};  // variable rate: the next real frame may claim the slot this wait opens
        std::int64_t waited_ns{},ended_ns{};  // when the thread's wait returned and when the frame was ended
        bool after_queued{};  // 2026-12-05 (step 2): the real frame before this one went out through the queue
        std::uint64_t seq{};  // which post this is: the thread that waited for a slot a Present took over knows whether the job is still its own
        // 2026-12-07 (PLAN-pacing-crossreview items 1/2): the pinned cadence k of the frame this job follows (0: not pinned) and the real frame's slot by display time (this real
        // frame's display + k periods; 0: the pre-plan hold). held_late: the generated wait came back at the real slot and became the hold's first wait (the generated frame is dropped)
        int k{};XrTime real_slot{};bool held_late{};
        // plan item 4: the in-between slot j's own frame (j = 2, 3; extra_ok bit j: both eyes drawn), its views (own swapchains) and what it shows
        std::array<std::array<XrCompositionLayerProjectionView,2>,slot_schedule::kMaxGen+1> extra_views{};std::array<SwRigid,slot_schedule::kMaxGen+1> extra_shown{};unsigned extra_ok{};
    };
    std::mutex sw_job_mutex_;std::condition_variable sw_job_cv_;SwJob sw_job_;std::thread sw_thread_;bool sw_quit_{};
    // v1420: VDXR's xrBeginFrame/xrEndFrame call the game's immediate context (GPU timer queries, a fence Signal). v1422: they run on the
    // render thread only (above); the gate (dxgi_probe gated_present) is kept but no other thread takes it any more.
    std::mutex sw_dxgi_gate_;bool sw_thread_checked_{},sw_thread_ok_{};
    bool sw_in_present_{};  // v1422: the render thread is inside present(): no safe-point submit (its own frame calls are in flight)
    // v1421: the thread's wait came back at the real frame's slot: this Present's real frame uses it (kept across an early return: a waited
    // frame must be begun before the next xrWaitFrame, or that one blocks for good); whether the thread is running
    bool sw_handed_{};XrFrameState sw_handed_frame_{XR_TYPE_FRAME_STATE};std::atomic<bool> sw_thread_alive_{false};
    bool sw_full_{};unsigned sw_period_changes_{};int sw_call_kind_{};std::array<std::array<std::uint64_t,3>,3> spacewarp_real_call_us{};/* v1584: [wait,begin,end][count,sum,max] on the frame thread */XrFrameState sw_pre_{XR_TYPE_FRAME_STATE};int sw_pre_state_{};std::int64_t sw_pre_ret_{};bool sw_no_hold_{},sw_repeat_now_{};   // v1583: 0 none, 1 waiting, 2 held, 3 repeating
std::function<XrResult()> sw_call_;int sw_call_state_{};XrResult sw_call_result_{};bool sw_end_now_{};std::thread::id sw_thread_id_{};   // v1583
    // 2026-12-05 (step 2, Fable 5.2 design): SteamVR's one thread, the queued real frame. A Present that finds the thread waiting for the slot after its last
    // frame does not wait for that slot: it promises its frame to it (a predicted frame state), renders, and leaves its End payload here; the thread begins the
    // slot when it opens and ends the payload at the actual display time. All under sw_job_mutex_. state: 0 none, 1 promised, 2 queued, 3 cancelled (the thread
    // repeats the last frame in that slot, then sets 0). The Present sets 1, 2 and 3; the thread 0 (and 3 when its wait failed or the payload never came).
    // The generated frame's images stay acquired until the real frame is ended (xrEndFrame shows the most recently released image): defer says which.
    struct SwQItem {int kind{};XrCompositionLayerProjection proj{};std::array<XrCompositionLayerProjectionView,2> views{};SwLayer layer{};bool scaled{};XrCompositionLayerColorScaleBiasKHR scale{XR_TYPE_COMPOSITION_LAYER_COLOR_SCALE_BIAS_KHR};};  // kind 0 projection, 1 quad, 2 cylinder
    struct SwQueue {XrTime rendered{};int state{};XrFrameState predicted{XR_TYPE_FRAME_STATE};XrEnvironmentBlendMode blend{XR_ENVIRONMENT_BLEND_MODE_OPAQUE};std::vector<SwQItem> items;std::int64_t queued_ns{};std::array<bool,2> defer{};bool in_slot{};unsigned end_fail_run{};} sw_q_;   // in_slot: the thread is inside queued_slot_ (state 3 exists only then)
    std::mutex sw_rt_mutex_;std::atomic<bool> sw_q_off_{false};bool sw_q_off_logged_{};unsigned sw_q_uncopyable_run_{};   // step 2 review: one runtime-call lock (the thread's Begin+End and raw releases vs the Present's swapchain calls); the queue is off for the session after 3 failed Ends
    bool sw_q_mine_{},sw_q_sent_{};std::atomic<XrTime> sw_last_end_display_{0},sw_last_real_display_{0};int sw_src_{};std::uint64_t sw_job_seq_{};
    // 2026-12-08 reserved slots (docs/research/SLOT-PACING-DESIGN.md stage 3, real frames; knob build/slot-pacing, lab: slot_pacing). Every runtime but Virtual Desktop,
    // on the one thread with the own device: the frame thread ends one frame per slot (slot_loop_) and never waits for the game; the Present never waits for a slot,
    // only for the frame thread to show its last frame when the game outruns the display. A real frame's slot is reserved when its views are located
    // (locate_display_time_, slot_reserve_) and comes back as rendered_display_times_; its eye images stay waited (copied, not released) until the frame thread
    // releases them right before the End that shows them, once the own device's copies are finished (rule 5). sl_* under sw_job_mutex_.
    // Stage 6 at show time (headset v1684: "a normal frame, then the world offset: a double image"): a real frame re-placed for its reserved
    // slot but shown later (28 % of real frames) kept the world where it was a period or more before, between generated frames placed right.
    // Per eye: what slot_replace_ applied, so the frame thread moves it on by the real lead (shown slot - reserved slot) as generated frames do.
    struct SlotLate {bool ok{},have{};SwRigid O,step;double walk_span{},turn_span{},walk_off{},turn_off{};std::array<double,3> c{};XrPosef orig{};};
    struct SlotFrame {std::vector<SwQItem> items;XrEnvironmentBlendMode blend{XR_ENVIRONMENT_BLEND_MODE_OPAQUE};XrTime slot{},rendered{};std::uint64_t copy{};std::int64_t posted{},ready{};std::array<bool,2> held{};std::array<SlotLate,2> late{};XrTime base{};std::array<ID3D11Texture2D*,2> mirror{};std::array<std::uint64_t,2> src{};};   // base: the slot `late` is measured from (a generated frame's real frame); mirror: v1697 its eye images on the own device
    std::array<SlotLate,2> sl_late_{};std::uint64_t sl_late_moved_{},sl_hole_moved_{};
    // A view already placed `from` seconds after the record's slot, moved on to `to` (a generated frame repeated in a later slot).
    static XrPosef slot_rel_pose_(const SlotLate& k,double from,double to,const XrPosef& pose) noexcept {
        const auto share=[](double x,double span) {return span>1e-4?std::clamp(x/span,-slot_late_reach,slot_late_reach):0.;};
        const auto L=[&](double lead) {return sw_turn_split(k.step.power_at(share(k.walk_off+lead,k.walk_span),k.c),k.step.power_at(share(k.turn_off+lead,k.turn_span),k.c),k.c);};
        return sw_to_pose(k.O.inverse()*L(to).inverse()*L(from)*k.O*sw_from_pose(pose));
    }
    static XrPosef slot_late_pose_(const SlotLate& k,double lead) noexcept {   // the view pose for a frame shown `lead` seconds after its reserved slot
        const auto share=[](double x,double span) {return span>1e-4?std::clamp(x/span,-slot_late_reach,slot_late_reach):0.;};
        const SwRigid L=sw_turn_split(k.step.power_at(share(k.walk_off+lead,k.walk_span),k.c),k.step.power_at(share(k.turn_off+lead,k.turn_span),k.c),k.c);
        return sw_to_pose(k.O.inverse()*L.inverse()*k.O*sw_from_pose(k.orig));
    }
    SlotFrame sl_pending_,sl_last_;bool sl_pending_on_{},sl_last_on_{},sl_mode_{},sl_in_loop_{},sl_off_logged_{};std::array<bool,2> sl_held_{};
    std::atomic<bool> sl_off_{false};const char* sl_off_why_="";
    slot_schedule::Grid sl_grid_;slot_schedule::Forecast sl_fc_;slot_schedule::Counters sl_c_;spacewarp_variable::SlotOpening sl_open_;
    std::int64_t sl_end_call_{},sl_last_done_{};std::uint64_t sl_close_ends_{},sl_pre_us_sum_{},sl_call_us_sum_{},sl_split_n_{};    XrTime sl_prev_d_{};std::uint64_t sl_skips_{};   // v1688: refreshes the runtime skipped after a late End (a display step of 2-3 periods)
    XrTime sl_reserved_{},sl_posted_slot_{};std::int64_t sl_prev_start_{},sl_blocked_ns_{},sl_last_end_{};   // blocked: this Present's sleep and wait for the frame thread (not the game's work: left out of the forecast, else it feeds itself)
    struct SlotGuess {XrTime slot{};std::int64_t forecast{};std::uint64_t present{};};int sl_depth_{2};std::uint64_t sl_missed_{},sl_win_missed_{};std::array<SlotGuess,8> sl_guess_{};unsigned sl_guess_n_{};
    struct SlotSent {XrTime slot{};std::int64_t start{},ready{},blocked{};std::uint64_t copy{};bool learned{true};};std::array<SlotSent,4> sl_sent_{};unsigned sl_sent_n_{};
    std::uint64_t sl_end_us_sum_{},sl_end_us_max_{},sl_after_open_us_max_{},sl_free_waits_{},sl_free_us_sum_{},sl_free_us_max_{},sl_sleep_us_sum_{},sl_unreserved_{},sl_entries_{},sl_leaves_{},sl_end_fail_run_{},sl_orphans_{};
    std::uint64_t sl_win_slots_{},sl_win_holes_{};std::int64_t sl_win_from_{};
    // v1701 (headset v1700: 2 s after a load the game ran faster than the refresh, 76 slots missed in 3 s and the one-way net turned slots off
    // for the session): a missed-slot trip or a game outrunning the refresh for 2 s leaves the mode for 5 s; off for good on the 3rd trip.
    std::atomic<std::int64_t> sl_cool_until_{0};std::int64_t sl_fast_from_{};unsigned sl_trips_{};std::uint64_t sl_cool_leaves_[2]{};
    Microsoft::WRL::ComPtr<ID3D11Fence> sl_fence_;
    // stage 5: a generated frame per planned in-between slot (rule 4), one per pool pair (gen_chains_): busy while posted or while it is the frame last shown
    // (a repeat shows that pool's image again). sw_slot_pool_: the pool the pass draws into; sw_slot_keep_prev_: this pass is the normal run (its history)
    struct SlotGen {XrTime slot{};SwRigid shown{};std::array<SlotLate,2> late{};XrTime base{};int m{},pool{};std::vector<SwQItem> items;XrEnvironmentBlendMode blend{XR_ENVIRONMENT_BLEND_MODE_OPAQUE};std::uint64_t copy{},game_v{},src{};std::int64_t ready{},posted{};bool on{};};
    static constexpr int kPools=12,kChainPools=4;   // V1704 step: 12 own stores (no swapchains) so a slow frame at 120 Hz (90 ms = 11 slots) stays covered   // chain pools (no own device / build/slot-gen-chains): one shown (repeated if the next real frame is late) + up to 3 planned; v1694 stores: 8 (no runtime limit)
    std::array<SlotGen,kPools> sl_gen_{};
    // Slot trace (with spacewarp_trace, i.e. the diagnostics switch): slot-trace.csv, one row per reservation (R), finished real frame (F) and
    // display slot (S), times in ms; tools/slot_trace.py classifies every hole (a frame in flight late, or none in flight: a game stall)
    std::mutex sl_trace_m_;std::ostringstream sl_trace_o_;std::uint64_t sl_trace_n_{};
    void sl_trace_(const char* kind,std::int64_t a,std::int64_t b,std::int64_t c,std::int64_t e,int x,bool meas=false,const std::array<std::uint64_t,3>* ex=nullptr) noexcept {
        if(!spacewarp_trace || afw_capture_dir.empty()) return;
        try {std::lock_guard<std::mutex> l(sl_trace_m_);sl_trace_o_<<kind<<','<<std::fixed<<static_cast<double>(a)*1e-6<<','<<static_cast<double>(b)*1e-6<<','<<static_cast<double>(c)*1e-6<<','<<static_cast<double>(e)*1e-6<<','<<x;if(meas) sl_trace_o_<<','<<gm_last_[0]<<','<<gm_last_[1]<<','<<gm_last_[2];if(ex) sl_trace_o_<<','<<(*ex)[0]<<','<<(*ex)[1]<<','<<(*ex)[2];sl_trace_o_<<'\n';
             if(++sl_trace_n_%512==0) {std::thread([text=sl_trace_o_.str(),path=afw_capture_dir+L"\\slot-trace.csv"] {static std::mutex m;std::lock_guard<std::mutex> g(m);try {std::ofstream(path,std::ios::app)<<text;} catch(...) {}}).detach();sl_trace_o_.str({});sl_trace_o_.clear();}} catch(...) {}
    }int sl_last_pool_{-1};int sl_staged_q_{-1};
    /* v1711 pair check: every image carries its source id (the real frame's alternate_frame); gen_out_rec_ is the generated frame last copied into gen_out_ (its items, slot, lines, source); sl_pc_ per shown kind (real on time, early, late, generated, repeat-real, repeat-generated): [n, left!=right, gen_out image != items, End after open+T, display step > 1 refresh] */
    SlotGen gen_out_rec_{};std::uint64_t gen_out_src_{},gen_out_fixups_{};std::array<std::uint64_t,2> sl_eye_src_{};std::array<std::array<std::uint64_t,6>,5> sl_pc_{};XrTime sl_staged_slot_{};std::uint64_t sl_staged_n_{},sl_staged_used_{},sl_staged_miss_{};   // v1698 staged store (V1698-OVERNIGHT-PLAN.md): the generated frame copied into gen_out_ before xrWaitFrame
    int sw_slot_pool_{-1};bool sw_slot_keep_prev_{};
    // v1693 (headset v1692: 'H then G G' gaps = the nearest planned frame, drawn last, finished after its slot): the nearest slot's pass runs
    // first; its history keep (sw_prev_ depth/colour, the colour swap) waits until the far passes ran, so they read what they read before.
    struct KeepArgs {bool on{};SwRigid S,O;std::array<SwRigid,2> grips{};WarpCamera cam{};XrFovf fov{};std::array<double,9> cm{};std::array<double,4> ct{};};
    bool sw_defer_keep_{};std::array<KeepArgs,2> sw_keep_args_{};
    // stage 6: each real frame's play space and clock, for its re-place (the generation pass keeps its own history only when it runs)
    struct SlotPlay {bool valid{};SwRigid O;GameClock clock{};std::uint64_t frame{};};std::array<SlotPlay,2> sl_play_{};std::uint64_t sl_replaced_{};
    slot_schedule::RefreshClock sl_clock_;std::uint64_t sl_leave_us_max_{};std::array<std::int64_t,7> sl_stage_max_{};std::array<std::uint32_t,81> sl_sub_hist_{};std::uint64_t sl_sub_n_{},sl_sub_over3_{},sl_stage_sum_us_[4]{};std::int64_t sl_sub_max_ns_{};slot_schedule::Ring<64> sl_end_cost_;   // v1698 submit at open (docs/research/V1698-OVERNIGHT-PLAN.md): End return - the slot opening (as SteamVR counts it), 0.25 ms bins to 20 ms (+overflow); per-stage sums (us)
    std::array<std::array<std::array<std::uint64_t,2>,2>,3> sl_end_ov_{};std::array<std::array<std::uint64_t,3>,3> sl_kind_end_{};   // v1689: per shown kind (real, generated, repeat): Ends, call us sum, calls over half a period   // + [5] the longest relock after the spacing sleep, [6] the spacing sleep itself   // End after open, by stage (us): opened late, lock, take-wait, spacing, begin+end
    bool sl_last_via_out_{},gen_out_real_{};int gen_out_q_{-1};std::uint64_t sl_real_via_out_{},sl_gen_drop_order_{},sl_real_src_max_{};   /* v1713: sl_last_ is a real frame whose eyes sit in gen_out_; gen_out_ holds a real frame; the generated pool q it holds; counters; newest shown real source id */
    std::uint64_t sl_gen_fast_{},sl_gen_guessed_{},sl_gen_posted_{},sl_gen_shown_{},sl_gen_dropped_{},sl_drop_[4]{},sl_freeze_[4]{},sl_gen_failed_{},sl_real_dropped_{};
    /* v1712 measurement: the End's cost by kind (real, generated, repeat) x a generation pass in flight at the call x bin (<1, 1-2, 2-3, 3-5, 5-8, >8 ms) */
    std::array<std::uint64_t,36> sl_end_hist_{};

    struct GenMarkCtx {SwGenGpuTimer* t;ID3D11DeviceContext* c;bool stamp;bool flush;} sw_mark_ctx_{};
    // stage 4: overlay images (HUD, prompts, quads, vignette, wrist) are held like the eyes: copied at the Present's release, given to the runtime only once the
    // copy is finished (an End for an older frame must never wait for a newer overlay's GPU work); by the frame thread at its slots, or by the Present right
    // before it acquires that chain again. A leaf lock: nothing else is taken while it is held.
    struct SlotOverlay {XrSwapchain chain{};std::uint64_t copy{};};std::mutex sl_ov_mutex_;std::vector<SlotOverlay> sl_overlays_;std::uint64_t sl_ov_held_{},sl_ov_by_thread_{},sl_ov_by_present_{},sl_ov_waits_{};
    // v1421: controller vibrations asked for between Presents, applied inside present() while the submit thread is idle (VD's runtime has
    // crashed in LibOVRRT on haptics before: see pulse)
    struct PendingPulse {bool on{};float amplitude{},seconds{};};std::mutex pulse_mutex_;std::array<PendingPulse,2> pending_pulses_{};
    std::array<SwPrev,2> sw_prev_{};std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>,2> sw_prev_depth_{};std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>,2> sw_prev_srv_{};
    bool sw_pending_{};XrTime sw_target_time_{};
    spacewarp_variable::SlotOpening sw_steam_open_{};
    // the layer each eye's image went out with this Present (the straight view of a canted render: game_xr v808), and whether the generated
    // frame's image of each eye is still acquired: it is drawn right after the real frame but released only just before its own xrEndFrame,
    // so a runtime that takes "the last released image" late can never show it in the real frame's slot (headset 2026-11-19: doubled images)
    std::array<XrPosef,2> sw_layer_pose_{};std::array<XrFovf,2> sw_layer_fov_{};std::array<bool,2> sw_acquired_{};
    bool sw_capture_pending_{};int sw_capture_index_{};std::uint64_t sw_capture_frame_{};  // `spacewarp capture`: waiting for the next real image
    XrCompositionLayerProjection sw_projection_{};std::array<XrCompositionLayerProjectionView,2> sw_views_{};
    std::vector<SwLayer> sw_layers_;
    // v1432: the real frame's anchored layers and what each is attached to (1 the head, 2 + side that hand), by the layer's own pointer:
    // guard_frame_layers may drop a layer before generate_spacewarp_ sees the list, so a position in it would point at a neighbour (review)
    std::array<std::pair<const XrCompositionLayerBaseHeader*,std::uint8_t>,16> sw_layer_anchor_{};unsigned sw_layer_anchors_{};
    void sw_anchor_layer_(const XrCompositionLayerBaseHeader* layer,std::uint8_t anchor) noexcept {
        if(layer && sw_layer_anchors_<sw_layer_anchor_.size()) sw_layer_anchor_[sw_layer_anchors_++]={layer,anchor};}
    // v1432: the overlays drawn into each real eye image (reticles, prompts and markers, the note tablet, the wheel ring), kept as draws to
    // repeat on the generated frame at its own pose. Spacewarp warps the image taken before them (keep_spacewarp_eye_ runs under the
    // overlays), so no overlay is moved as if it were the wall behind it (v1431: they were, and the UI ghosted).
    struct SwSteps {SwRigid world,head;std::array<SwRigid,2> hand;};  // local space: a point fixed in the game world, the head, each hand
    using SwOverlayDraw=std::function<bool(ID3D11Texture2D*,const XrView&,const SwSteps&)>;  // true: drawn
    std::array<std::vector<SwOverlayDraw>,2> sw_overlays_;int sw_capture_next_ui_=-1;
    // A point placed at (x, y) NDC and `depth` metres ahead in view `from`, moved by `step` (local space), in view `to` (NDC); none behind it
    static std::optional<std::array<float,2>> sw_reproject(const XrView& from,float x,float y,float depth,const SwRigid& step,const XrView& to) noexcept {
        const double d=depth>0?depth:10.;  // unknown: a far point
        const double l=std::tan(from.fov.angleLeft),r=std::tan(from.fov.angleRight),u=std::tan(from.fov.angleUp),dn=std::tan(from.fov.angleDown);
        if(!(r>l) || !(u>dn)) return {};
        const double tx=(x*(r-l)+r+l)/2,ty=(y*(u-dn)+u+dn)/2;
        const auto q=sw_from_pose(to.pose).inverse().apply(step.apply(sw_from_pose(from.pose).apply({tx*d,ty*d,-d})));
        if(!(q[2]< -.05)) return {};
        const double l2=std::tan(to.fov.angleLeft),r2=std::tan(to.fov.angleRight),u2=std::tan(to.fov.angleUp),d2=std::tan(to.fov.angleDown);
        if(!(r2>l2) || !(u2>d2)) return {};
        const double nx=(2*q[0]/-q[2]-r2-l2)/(r2-l2),ny=(2*q[1]/-q[2]-u2-d2)/(u2-d2);
        if(!std::isfinite(nx) || !std::isfinite(ny)) return {};
        return std::array<float,2>{static_cast<float>(nx),static_cast<float>(ny)};
    }
    // Plan 1.6: automatic display refresh rate through XR_FB_display_refresh_rate (refresh_rate_policy.hpp), opt-in knob
    // build/auto-refresh-rate. The extension is enabled only with the knob; every change and request is logged to xr-recoveries.log.
    RefreshRatePolicy refresh_;
    bool refresh_rate_supported_{},refresh_logged_{};
    PFN_xrEnumerateDisplayRefreshRatesFB xrEnumerateDisplayRefreshRatesFB_{};PFN_xrGetDisplayRefreshRateFB xrGetDisplayRefreshRateFB_{};
    PFN_xrRequestDisplayRefreshRateFB xrRequestDisplayRefreshRateFB_{};
    std::int64_t refresh_prev_ret_{},refresh_polled_at_{};unsigned refresh_log_lines_{};
    inline static float refresh_ceiling_hz_{}; // the first session's rate (the player's headset-app choice); survives XR restarts
    void refresh_log_(const char* text) {
        if(!observe_xr_event) return;
        if(refresh_log_lines_<100) {++refresh_log_lines_;observe_xr_event(text);}
        else if(refresh_log_lines_==100) {++refresh_log_lines_;observe_xr_event("xr-refresh: further refresh-rate lines are counted in the status only");}
    }
    void setup_refresh_rate_() { // constructor, after the session exists
        if(!xrEnumerateDisplayRefreshRatesFB_ || !xrGetDisplayRefreshRateFB_ || !xrRequestDisplayRefreshRateFB_) return;
        std::uint32_t count{};std::array<float,RefreshRatePolicy::max_rates> rates{};float current{};
        if(XR_FAILED(xrEnumerateDisplayRefreshRatesFB_(session_,0,&count,nullptr)) || !count) return;
        count=std::min<std::uint32_t>(count,RefreshRatePolicy::max_rates);
        if(XR_FAILED(xrEnumerateDisplayRefreshRatesFB_(session_,count,&count,rates.data())) || XR_FAILED(xrGetDisplayRefreshRateFB_(session_,&current))) return;
        if(!(refresh_ceiling_hz_>0.f)) refresh_ceiling_hz_=current;
        refresh_.configure(rates.data(),std::min<std::uint32_t>(count,RefreshRatePolicy::max_rates),current,refresh_ceiling_hz_);
    }
    // The runtime's rate changed (event or query). A change we did not ask for is the player's (or the runtime's) choice: the new ceiling.
    void refresh_rate_changed_(float hz,const char* how) {
        if(!(hz>0.f) || std::abs(hz-refresh_.current)<0.01f) return;
        const float from=refresh_.current;const bool ours=refresh_.pending>0.f && std::abs(hz-refresh_.pending)<0.5f;
        refresh_.changed(hz);
        if(!ours) {refresh_ceiling_hz_=hz;refresh_.ceiling=hz;}
        pacer_.rebase(static_cast<std::int64_t>(1e9/static_cast<double>(hz))); // the cadence and the period restart at the new rate
        char line[200];std::snprintf(line,sizeof line,"xr-refresh: display %.1f -> %.1f Hz (%s, %s)",from,hz,how,ours?"requested":"not requested: new ceiling");
        refresh_log_(line);
    }
    // Once per frame after xrWaitFrame: ret = its return time, idle = the pacing sleep + the xrWaitFrame wait (FramePacer's work measure).
    void update_refresh_rate_(std::int64_t ret,std::int64_t idle) {
        if(!refresh_.active()) {refresh_prev_ret_=0;return;}
        if(!refresh_logged_) {
            refresh_logged_=true;std::string text="xr-refresh: automatic refresh rate on; offered";char number[16];
            for(unsigned i=0;i<refresh_.rate_count;++i) {std::snprintf(number,sizeof number," %.1f",refresh_.rates[i]);text+=number;}
            std::snprintf(number,sizeof number,"%.1f",refresh_.current);text+=" Hz; current ";text+=number;
            std::snprintf(number,sizeof number,"%.1f",refresh_.ceiling);text+=" Hz; ceiling ";text+=number;text+=" Hz";
            refresh_log_(text.c_str());
        }
        if(refresh_prev_ret_) refresh_.add_work(ret-refresh_prev_ret_-idle);
        refresh_prev_ret_=ret;
        if(refresh_.pending>0.f && ret-refresh_polled_at_>1'000'000'000) { // backstop for a runtime that sends no change event
            refresh_polled_at_=ret;float now_hz{};
            if(XR_SUCCEEDED(xrGetDisplayRefreshRateFB_(session_,&now_hz))) refresh_rate_changed_(now_hz,"query");
        }
        const bool was_stopped=refresh_.stopped;
        if(const float want=refresh_.update(ret)) {
            const double work_ms=static_cast<double>(refresh_.work_median())/1e6;const float from=refresh_.current;
            const XrResult r=xrRequestDisplayRefreshRateFB_(session_,want);
            refresh_.requested(want,ret,XR_SUCCEEDED(r));
            char line[200];std::snprintf(line,sizeof line,"xr-refresh: request %.1f Hz (current %.1f Hz, work p50 %.2f ms): result %d%s",want,from,work_ms,static_cast<int>(r),
                XR_SUCCEEDED(r)?"":" (rate dropped for this session)");
            refresh_log_(line);
        }
        if(!was_stopped && refresh_.stopped) refresh_log_("xr-refresh: the runtime did not switch after two accepted requests; automatic refresh rate off for this session");
    }
    std::string refresh_status_json_() const {
        std::ostringstream o;
        o<<"{\"auto\":"<<(auto_refresh_rate_requested?"true":"false")<<",\"supported\":"<<(refresh_rate_supported_?"true":"false")
         <<",\"active\":"<<(refresh_.active()?"true":"false")<<",\"rates\":[";
        for(unsigned i=0;i<refresh_.rate_count && i<RefreshRatePolicy::max_rates;++i) o<<(i?",":"")<<refresh_.rates[i];
        o<<"],\"current\":"<<refresh_.current<<",\"ceiling\":"<<refresh_.ceiling<<",\"requests\":"<<refresh_.requests<<",\"changes\":"<<refresh_.changes
         <<",\"ignored\":"<<refresh_.ignored<<",\"rejected\":"<<refresh_.rejected<<",\"stopped\":"<<(refresh_.stopped?"true":"false")
         <<",\"work_ms_p50\":"<<(static_cast<double>(refresh_.work_median())/1e6)<<'}';
        return o.str();
    }
    DisplayHorizon display_horizon_; // v890: recent predicted display times; the median step is the locate horizon while unlocked
    std::array<UINT64,2> wrist_retry_ticks_{};
    std::array<UINT64,2> wrist_image_ticks_{};
    std::array<std::vector<std::uint8_t>,2> wrist_pixels_;
    WristHudSnapshot wrist_data_{};
    // v1015: the watch face is the game's own MasterHUD cluster. dxgi_probe captures the native health/mana/equipment
    // child draws, composites them at their original relative positions at the measured crop, and publishes
    // one cluster texture here. The Watch copies that texture with the GPU alpha fade; no CPU image is generated.
    static constexpr UINT wrist_watch_canvas=512;
    struct WristWatchClusterSource {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        UINT width{},height{};
        UINT64 epoch{},tick{},generation{};
        std::uintptr_t owner{};
        bool fresh(UINT64 current_epoch,UINT64 now) const noexcept {
            return texture && width && height && owner && epoch==current_epoch && tick && now>=tick && now-tick<=250;
        }
    };
    NativeHudFallback wrist_watch_blitter_;
    WristWatchClusterSource wrist_watch_cluster_;
    WristWatchState wrist_watch_state_;
    std::optional<WristWatchPose> wrist_watch_pose_;
    UINT64 wrist_watch_tick_{};
    double wrist_watch_alpha_{};
    bool wrist_watch_submitted_{};
    UINT64 wrist_watch_blit_rejects_{},wrist_watch_cluster_rejects_{},wrist_watch_draws_{},wrist_watch_cluster_updates_{};
    struct NativeArtSource {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        D3D11_BOX crop{};Vec3 point{};double width{};
        UINT64 epoch{},tick{};std::uintptr_t owner{};bool premultiplied{true};
        bool locked{};Vec3 lock_offset{}; // v710: head-locked at this head-space offset, resolved at draw time (no pose lag)
        bool fresh(UINT64 current_epoch,UINT64 now) const noexcept {return texture && owner && epoch==current_epoch && now>=tick && now-tick<=250;}
    };
    std::array<NativeArtSource,3> native_wrist_art_; // left ammo, right health, right mana
    std::array<std::array<UINT,2>,2> native_wrist_sizes_{};
    std::array<NativeArtSource,33> native_object_art_; // prompt, then bounded objective markers
    std::array<unsigned,33> native_object_art_masks_{};
    std::array<bool,3> native_wrist_art_shown_{};
    std::unique_ptr<NativeEyeArt> native_eye_art_;
    std::unique_ptr<NoteEyeArt> note_eye_art_;
    std::array<NoteHandReceipt,2> note_hands_{};
    std::array<NoteHandReceipt,2> wheel_hands_{};bool wheel_eye_art_disabled_{}; // v776: the hands the hand wheel's ring goes behind; a ring eye-art fault falls back to the quad layer
    EyeReticleFrames eye_reticles_;
    std::array<EyeReticleFrames,2> copy_reticles_;   // v1387: per hand, the dual-wield copy gun's ring reticle
    Microsoft::WRL::ComPtr<ID3D11Texture2D> copy_reticle_texture_;
    struct CrosshairArt {Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;D3D11_BOX crop{};float anchor_x{},anchor_y{},scale{1.f};UINT64 epoch{},tick{};};
    CrosshairArt crosshair_art_;
    bool eye_reticle_failed_{};
    Microsoft::WRL::ComPtr<ID3D11Texture2D> eye_reticle_texture_;
    std::vector<XrSwapchainImageD3D11KHR> hint_images_;
    std::vector<std::uint64_t> hint_revisions_;
    std::array<std::vector<std::uint8_t>,14> guide_pages_;
    std::uint64_t guide_art_generation_{},hint_revision_{};int hint_page_{-1},hint_character_{-1};
    std::atomic<int> guide_page_{0};std::atomic<bool> guide_refresh_{true};
    GuideNavigation guide_navigation_;
    // The controls and gestures page (controls_guide_image.hpp, user after v646): open while guide_open_, placed once in front of the head.
    std::atomic<bool> guide_open_{false};bool guide_placed_{},guide_from_menu_{};TrackedPose guide_pose_{}; // from_menu: opened from VR Settings, closes when play resumes
    MenuTriggerGate menu_trigger_gate_;
    std::optional<double> resolution_change_;
    std::optional<TurnControl::Config> turning_change_;
    std::optional<int> temporal_change_,hud_change_;
    std::filesystem::path preferences_file_;
    // G5/C6: grip-to-palm offsets per side and OpenXR interaction profile. Everything here is touched from the XR update and the render
    // thread, so it sits behind one mutex; file errors never leave this class (the hands keep the defaults and status says so).
    mutable std::mutex palm_mutex_;
    PalmPreviewMailbox palm_preview_; // the hand-fit preview, published by the XR thread after every settings change; palm_offset() reads this, never settings_
    PalmCalibration palm_;       // the store plus each hand's interaction profile (and a fit deferred until the profile is named)
    std::filesystem::path palm_file_;
    ULONGLONG profile_refresh_tick_{};
    PalmErrorLatch palm_error_;  // a load/confirm error reads as cleared after the next successful save
    std::chrono::steady_clock::time_point settings_update_time_{};
    double palm_fit_dt_{};
    double effective_scale_=1;
    HMODULE loader_{};
    XrInstance instance_{XR_NULL_HANDLE};
    XrSession session_{XR_NULL_HANDLE};
    XrSpace local_{XR_NULL_HANDLE},floor_space_{XR_NULL_HANDLE};
    std::optional<double> calibration_floor_y_;
    UINT64 grip_pose_tick_{};
    std::array<XrSwapchain,2> chains_{};
    std::array<std::vector<XrSwapchainImageD3D11KHR>,2> images_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    PFN_xrGetInstanceProcAddr get_{};
#define XR_MEMBER(name) PFN_##name name{};
    XR_MEMBER(xrDestroyInstance) XR_MEMBER(xrDestroySession) XR_MEMBER(xrDestroySpace)
    XR_MEMBER(xrDestroySwapchain) XR_MEMBER(xrPollEvent) XR_MEMBER(xrBeginSession)
    XR_MEMBER(xrEndSession) XR_MEMBER(xrWaitFrame) XR_MEMBER(xrBeginFrame)
    XR_MEMBER(xrEndFrame) XR_MEMBER(xrLocateViews)
    XR_MEMBER(xrStringToPath) XR_MEMBER(xrCreateActionSet) XR_MEMBER(xrDestroyActionSet)
    XR_MEMBER(xrCreateAction) XR_MEMBER(xrSuggestInteractionProfileBindings) XR_MEMBER(xrAttachSessionActionSets)
    XR_MEMBER(xrCreateActionSpace) XR_MEMBER(xrSyncActions) XR_MEMBER(xrGetActionStatePose)
    XR_MEMBER(xrGetActionStateFloat) XR_MEMBER(xrGetActionStateVector2f) XR_MEMBER(xrGetActionStateBoolean)
    XR_MEMBER(xrLocateSpace) XR_MEMBER(xrApplyHapticFeedback)
#undef XR_MEMBER
    // v1393: swapchain images are leased through these three members (same names and signatures as the OpenXR functions, so every call
    // site is unchanged). Each chain counts its acquired and waited images; a frame abandoned by a fault (abandon_frame) hands back what
    // it held instead of leaving the chain an image out of step, which made every later acquire/wait/release on it fail.
    PFN_xrAcquireSwapchainImage raw_acquire_image_{};PFN_xrWaitSwapchainImage raw_wait_image_{};PFN_xrReleaseSwapchainImage raw_release_image_{};
    struct ImageLease {XrSwapchain chain{};unsigned acquired{},waited{};};
    std::vector<ImageLease> leases_;
    bool eye_released_since_capture_{}; // an eye image was released after last_good_projection_ captured: its replay would show that image
    ImageLease* find_lease_(XrSwapchain chain) noexcept {for(auto& lease:leases_) if(lease.chain==chain) return &lease;return nullptr;}
    ImageLease& lease_(XrSwapchain chain) {if(auto* lease=find_lease_(chain)) return *lease;leases_.push_back({chain,0,0});return leases_.back();}
    void forget_lease_(XrSwapchain chain) noexcept {leases_.erase(std::remove_if(leases_.begin(),leases_.end(),[chain](const ImageLease& l){return l.chain==chain;}),leases_.end());}
    // The wrist chains keep an image acquired across frames on purpose (a 0-timeout wait, polled by release_pending_wrist): never settled here.
    bool self_managed_chain_(XrSwapchain chain) const noexcept {return chain && (chain==wrist_chains_[0] || chain==wrist_chains_[1]);}
    // Hands back what an abandoned frame left on `chain`: waited images are released; an image whose wait timed out is polled once
    // more without blocking and released when ready. False while the runtime still holds such an image.
    bool settle_lease_(XrSwapchain chain) {
        auto* lease=find_lease_(chain);
        if(!lease || !lease->acquired) return true;
        XrSwapchainImageReleaseInfo release{};release.type=XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO;
        if(chain==chains_[0] || chain==chains_[1]) eye_released_since_capture_=true; // whatever is released here was a faulted frame's image
        while(lease->waited) {
            if(own_device_active_) own_.released(chain_key_(chain));  // v1453: the mirror's queue follows the runtime's
            if(XR_FAILED(raw_release_image_(chain,&release))) return false;
            --lease->waited;--lease->acquired;++settled_images;
        }
        while(lease->acquired) {
            XrSwapchainImageWaitInfo wait{};wait.type=XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO;wait.timeout=0;
            const auto ready=raw_wait_image_(chain,&wait);
            if(XR_FAILED(ready) || ready==XR_TIMEOUT_EXPIRED) return false;
            if(own_device_active_) {own_.waited(chain_key_(chain));own_.released(chain_key_(chain));}  // v1453
            if(XR_FAILED(raw_release_image_(chain,&release))) {++lease->waited;return false;}
            --lease->acquired;++settled_images;
        }
        return true;
    }
    XrResult xrAcquireSwapchainImage(XrSwapchain chain,const XrSwapchainImageAcquireInfo* info,uint32_t* index) {
        std::unique_lock<std::mutex> rt(sw_rt_mutex_,std::defer_lock);if(sw_q_mine_ || sw_q_sent_ || sl_mode_) rt.lock();   // step 2: not beside the thread's Begin+End
        // An image left by an abandoned frame goes back first; while the runtime still holds it this acquire fails (a dropped frame),
        // never a second acquire that would pair the next wait/release with the wrong image.
        slot_release_overlays_(chain,true);   // reserved slots (stage 4): this chain's held image first, once its copy is done (rt held when the mode is on)
        if(!self_managed_chain_(chain) && !settle_lease_(chain)) return XR_ERROR_CALL_ORDER_INVALID;
        const auto result=raw_acquire_image_(chain,info,index);
        for(auto& d:dormant_) if(*d.chain==chain) d.used=GetTickCount64();   // v1693: menu surfaces asleep after 3 s unused
        if(XR_SUCCEEDED(result)) ++lease_(chain).acquired;
        if(XR_SUCCEEDED(result) && own_device_active_ && index) own_.acquired(chain_key_(chain),*index);  // v1453
        return result;
    }
    XrResult xrWaitSwapchainImage(XrSwapchain chain,const XrSwapchainImageWaitInfo* info) {   // never under sw_rt_mutex_ (Fable re-review N1): the image the
        // generated frame waits for can be the one the queued real frame submits, held by the runtime until the thread's next End
        const auto result=raw_wait_image_(chain,info);
        if(XR_SUCCEEDED(result) && result!=XR_TIMEOUT_EXPIRED) if(auto* lease=find_lease_(chain);lease && lease->waited<lease->acquired) ++lease->waited;
        // v1453: the game device's next draws into this image's mirror wait for its last copy into the runtime's image
        if(XR_SUCCEEDED(result) && result!=XR_TIMEOUT_EXPIRED && own_device_active_) own_.waited(chain_key_(chain));
        return result;
    }
    XrResult xrReleaseSwapchainImage(XrSwapchain chain,const XrSwapchainImageReleaseInfo* info) {
        if(sl_mode_ && own_device_active_ && chain && chain!=chains_[0] && chain!=chains_[1]) {   // reserved slots (stage 4): the overlay copied now, released once finished
            own_.released(chain_key_(chain));
            if(auto* lease=find_lease_(chain)) {if(lease->waited) --lease->waited;if(lease->acquired) --lease->acquired;}
            try {std::lock_guard<std::mutex> o(sl_ov_mutex_);sl_overlays_.push_back({chain,own_.last_copy_value()});++sl_ov_held_;} catch(...) {}
            return XR_SUCCESS;
        }
        if(own_device_active_) {std::uint64_t warp=0;if(chain==chains_[0]) {warp=real_warp_release_[0];real_warp_release_[0]=0;}else if(chain==chains_[1]) {warp=real_warp_release_[1];real_warp_release_[1]=0;}own_.released(chain_key_(chain),warp==0,warp);}  /* v1453: the mirror's content into the runtime's image, across the fences; step a: the late warp already wrote it (skip the plain copy) */
        XrResult result;{std::unique_lock<std::mutex> rt(sw_rt_mutex_,std::defer_lock);if(sw_q_mine_ || sw_q_sent_ || sl_mode_) rt.lock();result=raw_release_image_(chain,info);}   // step 2: the raw call only
        if(XR_SUCCEEDED(result)) if(auto* lease=find_lease_(chain)) {if(lease->waited) --lease->waited;if(lease->acquired) --lease->acquired;}
        if(XR_SUCCEEDED(result) && chain && (chain==chains_[0] || chain==chains_[1])) eye_released_since_capture_=true;
        return result;
    }
    // v1453: xrEnumerateSwapchainImages, and with the own device (build/xr-own-device) each image handed back as its mirror on the game's
    // device, so every render path keeps drawing on the game's device. A mirror that cannot be made fails the call (the caller's error).
    auto enumerate_images_() {
        const auto raw=api<PFN_xrEnumerateSwapchainImages>("xrEnumerateSwapchainImages",instance_);
        return [this,raw](XrSwapchain chain,uint32_t capacity,uint32_t* count,XrSwapchainImageBaseHeader* images)->XrResult {
            const XrResult result=raw(chain,capacity,count,images);
            if(XR_FAILED(result) || !own_device_active_ || !capacity || !images || !count || !*count) return result;
            auto* d3d=reinterpret_cast<XrSwapchainImageD3D11KHR*>(images);
            std::vector<ID3D11Texture2D*> textures(*count);for(uint32_t i=0;i<*count;++i) textures[i]=d3d[i].texture;
            if(!own_.mirror(chain_key_(chain),textures.data(),*count)) {  // the next session binds the game's device
                try {own_device_blocked="an image could not be mirrored ("+own_.mirror_failure()+")";} catch(...) {}
                return XR_ERROR_RUNTIME_FAILURE;
            }
            for(uint32_t i=0;i<*count;++i) d3d[i].texture=textures[i];
            return result;
        };
    }
    PFN_xrGetCurrentInteractionProfile xrGetCurrentInteractionProfile{};PFN_xrPathToString xrPathToString{}; // optional: a runtime without them keeps the suggested profile
    UINT width_{},height_{};
    DXGI_FORMAT format_{};
    std::array<EyeSize,2> maximum_eye_sizes_{};
    EyeSize system_maximum_{};
    MenuPanel menu_panel_;
    std::uint64_t native_rows_tick_{}; // next publication of the native options page rows
    std::uint64_t upscale_due_{};      // the Upscaler scale slider fires per step: the render-size request waits until it has been quiet
    bool menu_grip_was_{};
    MenuPanel authored_panel_{2.5};
    Microsoft::WRL::ComPtr<ID3D11Texture2D> world_ui_source_;
    unsigned world_ui_kind_{};int wheel_hand_{-1};unsigned wheel_open_gen_{};mutable unsigned wheel_anchor_gen_{~0u};mutable std::optional<TrackedPose> wheel_anchor_;mutable std::mutex wheel_anchor_m_;bool world_ui_full_{},world_ui_dialogue_{};std::optional<Vec3> world_ui_speaker_{};double world_ui_dialogue_m_{1.6};
    // v721 (user, headset v720: the dialogue choice looked like a theater screen; "the dialogue window must be inside the game",
    // chosen: "in the world at the person you talk to"): choices stand in the scene at conversation distance, without the backdrop.
    static constexpr double dialogue_distance_m=1.6,dialogue_drop_m=.2;

    std::optional<NotePanelReceipt> note_panel_;
    NoteTouchScroll note_touch_scroll_;
    float note_scroll_axis_{};
    bool note_tablet_enabled_{};
    std::uint64_t note_generation_{};
    std::shared_ptr<const rig::NativeArmBindingSnapshot> note_binding_;
    std::array<std::shared_ptr<const note_hand::Mesh>,2> note_models_;
    std::array<std::unique_ptr<NoteHandPose>,2> note_posers_;
    std::array<note_hand::Geometry,2> note_geometry_;
    bool note_models_active_{};
    std::optional<Vec3> note_index_tip_;

    XrSwapchain world_ui_chain_{};
    ChainSizes chain_sizes_; // every live swapchain's size: the submit guard checks quad/cylinder sub-rects against it
    XrSwapchain menu_band_chain_{};std::vector<XrSwapchainImageD3D11KHR> menu_band_images_;UINT menu_band_width_{},menu_band_height_{}; // the menu/cutscene panel's 16:9 band
    std::vector<XrSwapchainImageD3D11KHR> world_ui_images_;
    UINT world_ui_width_{},world_ui_height_{}; // the chain's size: width x the displayed rows
    bool world_ui_pose_valid_{};
    TrackedPose world_ui_pose_{};
    // HUD window: gameplay HUD (prompts, tutorials, notifications) captured into one offscreen
    // surface by the native HUD hook and shown as a lazy-following, world-up panel.
    Microsoft::WRL::ComPtr<ID3D11Texture2D> hud_window_source_;
    XrSwapchain hud_window_chain_{};
    std::vector<XrSwapchainImageD3D11KHR> hud_window_images_;
    UINT hud_window_width_{},hud_window_height_{};
    HudWindow hud_window_;HudWindowConfig hud_window_config_;
    std::chrono::steady_clock::time_point hud_window_time_{};

    XrContinuity continuity_;
    bool running_=false,frame_open_=false,views_valid_=false;
    XrFrameState frame_{};
    std::array<XrView,2> views_{};
    std::array<XrView,2> rendered_views_{};
    std::array<XrTime,2> rendered_display_times_{};
    std::array<std::int64_t,2> rendered_locate_cpu_times_{};
    std::int64_t locate_cpu_time_{};
    XrTime locate_display_time_{};
    XrViewStateFlags located_view_flags_{};
    UINT rendered_mask_{};
    // alternate-eye (plan F task 1): the kept image + view of each eye, written only while alternate_enabled. Records carry the exact view
    // (pose + FOV) an image was rendered with, so the eye that was not rendered this frame is submitted with its own render pose.
    std::array<EyeRecord<XrView>,2> alt_records_{};
    std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>,2> alt_kept_{};
    // v792: the target view of each eye for the Present stale_target_frame_; the Present that warped it; the warp back (kept image ->
    // target), which moves the reticle point drawn for the kept frame into the warped image.
    std::array<XrView,2> stale_target_{};
    std::array<std::uint64_t,2> stale_target_frame_{},stale_warped_frame_{};
    std::array<WarpMatrix,2> stale_back_{};
    std::unique_ptr<StaleEyeWarp> uncant_;                  // v808: canted eye -> its own located view (its own output, apart from stale_warp_'s)
    std::unique_ptr<SpyglassLens> spyglass_lens_;           // v880: the R3 spyglass lens, made on the first zoom
    std::unique_ptr<SpyglassScopeMask> spyglass_scope_mask_; // v1040: the right-eye scope's mask, made on the first zoom
    std::array<WarpMatrix,2> uncant_back_{};std::array<bool,2> uncanted_{}; // this frame: turned image point -> submitted image point
    std::unique_ptr<StaleEyeWarp> stale_warp_;
public:
    std::string stale_warp_error; // v1197: the first 300 characters of the exception that turned the warp off (exception text, HRESULT, shader log)
    const Afw2Pass* afw2_pass() const noexcept {return stale_warp_ && stale_warp_->afw2?stale_warp_->afw2.get():nullptr;} // v1197: read-only (stage_ms)
private:
    std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>,2> afw_motion_{},afw_out_{}; // AFW: fresh-eye motion copy; rebuilt eye images
    std::array<std::array<float,2>,2> afw_motion_jitter_{};std::array<std::uint64_t,2> afw_motion_frame_{};
    bool stale_warp_failed_{};
    // v796: the game camera of each eye's image shown by a Present (and of each kept image), each eye's target game camera and kept depth
    // handed over for the Present in the *_frame_ stamps, and the parallax of each eye's last warp (the reticle follows it).
    std::array<WarpCamera,2> rendered_cameras_{},kept_cameras_{},stale_target_cameras_{};
    std::array<WarpPlaySpace,2> rendered_play_{},kept_play_{},stale_target_play_{}; // v1184: each camera's play space (warp_play_space.hpp)
    std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>,2> stale_rig_target_{};std::array<UINT,2> stale_rig_target_w_{},stale_rig_target_h_{}; // v1190
    std::array<std::uint64_t,2> stale_rig_target_frame_{};std::array<bool,2> stale_rig_target_valid_{};
    std::array<std::uint64_t,2> rendered_camera_frame_{},stale_target_camera_frame_{},stale_depth_frame_{};
    std::array<bool,2> kept_camera_valid_{};
    std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>,2> stale_depth_{};
    std::array<UINT,2> stale_depth_width_{},stale_depth_height_{};
    // v1151: each eye's motion texture (FsrTaa::eye_motion of its last render, like stale_depth_) and the Present it was handed in
    std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>,2> stale_motion_{};std::array<UINT,2> stale_motion_width_{},stale_motion_height_{};
    std::array<std::uint64_t,2> stale_motion_frame_{};
    // v1160: each eye's rig mask of its last render (FsrTaa::eye_rig, v1163), handed in like the motion textures
    std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>,2> stale_rig_{};std::array<UINT,2> stale_rig_width_{},stale_rig_height_{};
    std::array<std::uint64_t,2> stale_rig_frame_{};std::array<bool,2> stale_rig_live_{},stale_rig_motion_{}; // v1162: a rig mask of a one-view render (rig_mask.hpp)
    std::array<std::optional<StaleLayers>,2> stale_layers_{}; // v797: scene, player and hand layers of each eye's last warp
    std::array<std::array<double,2>,2> stale_camera_motion_{}; // v1177: per eye, the kept -> target camera step (m) and turn (deg) of its last layers
    bool stale_warped_(UINT eye) const noexcept {return eye<2 && alternate_frame && stale_warped_frame_[eye]==alternate_frame;}
    enum InputAction : UINT {Grip,Aim,Stick,Trigger,Squeeze,FirstButton,SecondButton,StickClick,Menu,InputCount};
    XrActionSet action_set_{XR_NULL_HANDLE};
    std::array<XrAction,InputCount> actions_{};
    XrAction haptic_action_{XR_NULL_HANDLE};
    // Optional capacitive-touch booleans (visual finger curl). Any failure leaves them null/unbound and the controls above untouched.
    enum TouchAction : UINT {TriggerTouch,ThumbstickTouch,FirstTouch,SecondTouch,ThumbrestTouch,TouchCount};
    std::array<XrAction,TouchCount> touch_actions_{};
    bool touch_bound_{},touch_create_failed_{};
    std::array<XrPath,2> hand_paths_{};
    std::array<std::array<XrSpace,2>,2> hand_spaces_{};
    bool controller_enabled_{};
    bool tracked_gameplay_required_{};
    void update_settings_image(std::optional<PanelPointer> pointer) {
        if(!settings_texture_) {
            Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);
            D3D11_TEXTURE2D_DESC desc{};desc.Width=640;desc.Height=560;desc.MipLevels=1;desc.ArraySize=1;
            desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;desc.SampleDesc.Count=1;desc.BindFlags=D3D11_BIND_SHADER_RESOURCE;
            if(FAILED(device->CreateTexture2D(&desc,nullptr,&settings_texture_))) throw std::runtime_error("Cannot create native menu settings image");
            settings_compositor_=std::make_unique<DesktopMirror>(device.Get());
        }
        // ImGui panel (vr_menu_imgui.hpp) for the main page; the calibration pages keep the GDI image. build/menu-gdi restores GDI.
        if(imgui_menu_enabled && !imgui_menu_failed_ && !settings_.calibration_page()) try {
            if(!imgui_menu_) {Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);imgui_menu_=std::make_unique<VrMenuImgui>(device.Get(),context_.Get());}
            imgui_menu_->render(settings_,effective_scale_,width_,height_,pointer,settings_.gameplay_panel_open()); // tabs: page 1 of the combined menu
            context_->CopyResource(settings_texture_.Get(),imgui_menu_->texture());
            ++settings_pixel_generation_; // redrawn every frame while open (the pointer dot moves)
            ++imgui_menu_frames;settings_gpu_image_=true;
            if(observe_settings && imgui_menu_frames%30==1) { // diagnostics only: a CPU copy for the settings-panel capture
                Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);
                D3D11_TEXTURE2D_DESC d{};settings_texture_->GetDesc(&d);d.Usage=D3D11_USAGE_STAGING;d.BindFlags=0;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;d.MiscFlags=0;
                Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;D3D11_MAPPED_SUBRESOURCE m{};
                if(SUCCEEDED(device->CreateTexture2D(&d,nullptr,&staging))) {
                    context_->CopyResource(staging.Get(),settings_texture_.Get());
                    if(SUCCEEDED(context_->Map(staging.Get(),0,D3D11_MAP_READ,0,&m))) {
                        settings_pixels_.resize(640u*560u*4u);
                        for(UINT y=0;y<560;++y) std::memcpy(settings_pixels_.data()+y*640u*4u,static_cast<const unsigned char*>(m.pData)+y*m.RowPitch,640u*4u);
                        context_->Unmap(staging.Get(),0);
                        observe_settings(settings_texture_.Get(),settings_pixels_.data(),settings_pixels_.size());
                    }
                }
            }
            return;
        } catch(const std::exception&) {imgui_menu_failed_=true;imgui_menu_.reset();}
        settings_gpu_image_=false; // GDI panel: CPU pixels
        {auto next=settings_panel_image(settings_,effective_scale_,width_,height_,pointer);
         if(next!=settings_pixels_) {settings_pixels_=std::move(next);++settings_pixel_generation_;}}
        const auto& pixels=settings_pixels_;
        context_->UpdateSubresource(settings_texture_.Get(),0,nullptr,pixels.data(),640*4,0);
        if(observe_settings) observe_settings(settings_texture_.Get(),pixels.data(),pixels.size());
    }
    TrackedPose head_pose_now() const {
        const auto& l=views_[0].pose;const auto& r=views_[1].pose;
        return {{(l.position.x+r.position.x)*.5,(l.position.y+r.position.y)*.5,(l.position.z+r.position.z)*.5},
            {l.orientation.x,l.orientation.y,l.orientation.z,l.orientation.w}};
    }
    const TrackedPose& panel_pose(MenuPanel& panel) {return panel.place(head_pose_now());}
    // The settings panel opened during play stays where it was placed when it opened (world-locked); menus follow the head gently.
    const TrackedPose& native_menu_pose() {return settings_in_world_?menu_panel_.hold(head_pose_now()):panel_pose(menu_panel_);}
    // Gameplay settings panel: its own 640x560 quad (like the paused menu's band, at the same pose) so the pointer hits what is drawn.
    void ensure_settings_chain() {
        if(!settings_enabled_ || settings_chain_) return;
        XrSwapchainCreateInfo info{};info.type=XR_TYPE_SWAPCHAIN_CREATE_INFO;
        info.usageFlags=XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT|XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
        info.format=DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;info.width=640;info.height=560;
        info.sampleCount=1;info.faceCount=1;info.arraySize=1;info.mipCount=1;
        create_overlay_chain(info,settings_chain_,"Create settings panel");
        auto enumerate=enumerate_images_();uint32_t count{};
        checked(enumerate(settings_chain_,0,&count,nullptr),"Count settings panel images");
        settings_images_.resize(count);for(auto& image:settings_images_) image.type=XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR;
        checked(enumerate(settings_chain_,count,&count,reinterpret_cast<XrSwapchainImageBaseHeader*>(settings_images_.data())),"Read settings panel images");
        if(settings_images_.empty()) throw std::runtime_error("XR settings panel has no images");
    }
    std::optional<XrCompositionLayerQuad> settings_layer() {
        if(!settings_chain_ || (!settings_gpu_image_ && settings_pixels_.size()!=640u*560u*4u) || !views_valid_) return {}; // chain is created between frames
        OverlayKey overlay_key;
        if(overlay_needs_image(OverlayKind::settings,settings_chain_,settings_overlay_content(settings_pixel_generation_),0,overlay_key)) {
        XrSwapchainImageAcquireInfo acquire{};acquire.type=XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO;uint32_t index{};
        checked(xrAcquireSwapchainImage(settings_chain_,&acquire,&index),"Acquire settings panel");
        XrSwapchainImageWaitInfo wait{};wait.type=XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO;wait.timeout=1'000'000'000;
        const auto ready=xrWaitSwapchainImage(settings_chain_,&wait);
        XrSwapchainImageReleaseInfo release{};release.type=XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO;
        if(XR_FAILED(ready) || ready==XR_TIMEOUT_EXPIRED) {xrReleaseSwapchainImage(settings_chain_,&release);checked(ready,"Wait settings panel");throw std::runtime_error("Settings panel wait timed out");}
        // ImGui panel: the image exists only on the GPU (settings_texture_, same 640x560 SRGB format); the GDI panel uploads its CPU pixels.
        if(settings_gpu_image_) context_->CopyResource(settings_images_.at(index).texture,settings_texture_.Get());
        else context_->UpdateSubresource(settings_images_.at(index).texture,0,nullptr,settings_pixels_.data(),640*4,0);
        checked(xrReleaseSwapchainImage(settings_chain_,&release),"Release settings panel");
        overlay_rendered(OverlayKind::settings,overlay_key);
        }
        const auto& panel=native_menu_pose();const auto view=menu_view();
        const auto fit=SettingsMenuLayout::quad_fit(view.width,view.height);
        const auto centre=panel.position+rotated(panel.orientation,{fit.dx,fit.dy,0});
        XrCompositionLayerQuad layer{};layer.type=XR_TYPE_COMPOSITION_LAYER_QUAD;layer.space=local_;
        layer.layerFlags=XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT|XR_COMPOSITION_LAYER_UNPREMULTIPLIED_ALPHA_BIT;layer.eyeVisibility=XR_EYE_VISIBILITY_BOTH;
        layer.pose.orientation={static_cast<float>(panel.orientation.x),static_cast<float>(panel.orientation.y),static_cast<float>(panel.orientation.z),static_cast<float>(panel.orientation.w)};
        layer.pose.position={static_cast<float>(centre.x),static_cast<float>(centre.y),static_cast<float>(centre.z)};
        layer.size={static_cast<float>(fit.width),static_cast<float>(fit.height)};
        layer.subImage.swapchain=settings_chain_;layer.subImage.imageRect.extent={640,560};return layer;
    }
    // Wheel .8 m (fixed in front), notes and black market .45 m (held in the left hand), journal 1 m.
    // VR settings "HUD size" scales every UI element alike (65% = 1): world UI, prompts, markers, wrist, HUD screen.
public:
    // Notes, and the black market (the only full-height journal-kind panel: logic 1024) while the left hand is tracked, are held in
    // that hand like a page (headset 2026-10-14: "render the Black Market on the left arm like notes"). Untracked, the shop stays 1 m ahead.
    bool note_composition_ready() const noexcept {
        const auto now=GetTickCount64();
        return note_tablet_enabled_ && note_models_active_ && note_binding_ && world_ui_kind_==2 && world_ui_source_ && note_panel_ &&
            !alternate_enabled && grip_tracked_hands==3 &&
            note_panel_->current(now,pose_epoch(),reference_epoch(),alternate_frame) &&
            note_hands_[0].generation==note_panel_->generation && note_hands_[1].generation==note_panel_->generation &&
            note_hands_[0].current(now,pose_epoch(),reference_epoch(),alternate_frame) &&
            note_hands_[1].current(now,pose_epoch(),reference_epoch(),alternate_frame);
    }
    bool world_ui_in_hand() const noexcept {return (grip_tracked_hands&1u) &&
        (world_ui_kind_==2 || (world_ui_kind_==3 && world_ui_full_));}
    std::uint64_t note_eye_draws{};
    // v776 (headset v775: "the hands must still be rendered", the ring's quad layer covered them): the dual-wield hand wheel is drawn INTO each eye like a note
    // page (NoteEyeArt ring mode: the movie's dim layer un-composited, behind the hands in front of it) and then has no quad layer; a fault in that draw
    // falls back to the quad. wheel_eye_*: ring draws (per eye), draws with a hand over the ring, hands one frame old (kept so a missing frame never flickers), faults.
    UINT64 wheel_eye_draws{},wheel_eye_occluded{},wheel_eye_grace{},wheel_eye_failures{};
    // v880: the spyglass (R3) lens (spyglass_lens.hpp): the game's zoom as a magnification, set per frame by the Setup hook (1 = no lens); draws, faults.
    float spyglass_magnification=1.f;UINT64 spyglass_lens_draws{},spyglass_lens_failures{};
    // v1040: the right-eye scope (spyglass_scope.hpp): the zoom factor the right eye's image shown at this Present was rendered with (1 = no scope),
    // set by the probe from the Setup that rendered that image; draws, faults (a fault turns the mask off for the session).
    float spyglass_scope_mag=1.f;UINT64 spyglass_scope_draws{},spyglass_scope_failures{};
    bool unpaired_flat_frame{};   // v1248: this present() is the unpaired-gameplay flat fallback (gameplay passed false): an open VR settings panel is kept, not suspended
    int wheel_hand() const noexcept {return wheel_hand_;} // the hand the wheel is at, -1 none
    bool wheel_eye_art_enabled=true; // build/wheel-quad: the hand wheel keeps its quad layer (the headset A/B for the ring in the eyes)
    bool wheel_eye_ready() const noexcept {
        return wheel_eye_art_enabled && hand_wheel_mode.load() && world_ui_kind_==1 && world_ui_source_ && !alternate_enabled && !wheel_eye_art_disabled_; // (a stale frame redraws the last capture, as the quad re-shows its last image)
    }
    void accept_wheel_hands(std::array<NoteHandReceipt,2> hands) {wheel_hands_=std::move(hands);}
    void enable_note_tablet(bool enabled) {note_tablet_enabled_=enabled;}
    void note_generation(std::uint64_t generation) {
        note_generation_=generation;
    }
    const auto& note_model_owner() const {return note_binding_;}
    void note_models(std::shared_ptr<const rig::NativeArmBindingSnapshot> binding,
                     std::array<std::shared_ptr<const note_hand::Mesh>,2> meshes,const std::array<double,2>& scales) {
        note_binding_.reset();note_models_={};note_posers_={};note_models_active_=false;
        note_panel_.reset();note_hands_={};note_geometry_={};note_index_tip_.reset();note_scroll_axis_=0;note_touch_scroll_={};
        if(!binding || !meshes[0] || !meshes[1])return;
        std::array<std::unique_ptr<NoteHandPose>,2> posers;
        for(unsigned side=0;side<2;++side) {
            posers[side]=std::make_unique<NoteHandPose>(binding->bindings[side],scales[side]);
        }
        note_posers_=std::move(posers);note_models_=std::move(meshes);note_binding_=std::move(binding);
    }
    float note_scroll_axis() const noexcept {return note_scroll_axis_;}
    std::optional<NotePanelReceipt> note_displayed_panel() const {return note_panel_;}
    const note_hand::Geometry* note_drawn_hand(unsigned side) const {return note_models_active_ && side<2?&note_geometry_[side]:nullptr;}
    std::optional<Vec3> note_index_tip() const {return note_index_tip_;}
    const NoteHandPose* note_poser(unsigned side) const {return side<2?note_posers_[side].get():nullptr;}
    const note_hand::Mesh* note_mesh(unsigned side) const {return side<2?note_models_[side].get():nullptr;}
    std::optional<NotePanelReceipt> note_target_panel(std::uint64_t frame) {
        if(!note_tablet_enabled_ || !note_binding_ || world_ui_kind_!=2 || !world_ui_source_ ||
           !world_ui_in_hand() || grip_tracked_hands!=3 || settings_.open() ||
           state!=XR_SESSION_STATE_FOCUSED || last_action_sync!=XR_SUCCESS)return {};
        const auto size=note_dimensions();
        return NotePanelReceipt{world_ui_pose(),size[0],size[1],GetTickCount64(),pose_epoch(),reference_epoch(),frame,note_generation_};
    }
    // Geometry is an occlusion/contact witness of the original native draw;
    // it is never drawn as a second pair of arms.
    void accept_native_note(const NotePanelReceipt& panel,std::array<note_hand::Geometry,2> geometry,Vec3 tip) {
        std::array<NoteHandReceipt,2> receipts{};
        for(unsigned side=0;side<2;++side)
            receipts[side]={note_hand::triangles(geometry[side]),panel.tick,panel.pose_epoch,panel.reference_epoch,panel.frame,panel.generation};
        note_geometry_=std::move(geometry);note_hands_=std::move(receipts);note_panel_=panel;note_index_tip_=tip;
    }
    std::array<double,2> note_dimensions() const {
        const double width=.45*std::min(hud_scale(),100.f/65.f);
        if(world_ui_kind_==2 && world_ui_source_) {D3D11_TEXTURE2D_DESC d{};world_ui_source_->GetDesc(&d);
            if(d.Width) return {width,width*world_ui_rows(d)/d.Width};}
        return {width,width*menu_band};
    }
    std::array<unsigned,2> world_ui_size() const {if(!world_ui_source_) return {};D3D11_TEXTURE2D_DESC d{};world_ui_source_->GetDesc(&d);return {d.Width,d.Height};}
    float hud_scale() const noexcept {return static_cast<float>(settings_.hud_percent())/65.f;}
    // v688: one angular scale for native HUD art. Metres of art width per (stage fraction x depth) at which an element keeps
    // the share of the HUD screen the flat game gives it (the eye draw multiplies by hud_scale(), divided out here).
    double hud_stage_metres_per_depth() const noexcept {
        const double hfov=(views_[0].fov.angleRight-views_[0].fov.angleLeft)*57.29577951308232;
        return 2*std::tan(hud_screen_degrees(hfov,settings_.hud_percent())*.5*0.017453292519943295)/hud_scale();
    }
    // Rows of the world UI image shown: the whole image (wheel, black market) or the centred 16:9 band.
    std::int32_t world_ui_rows(const D3D11_TEXTURE2D_DESC& d) const noexcept {
        return world_ui_full_?static_cast<std::int32_t>(d.Height):static_cast<std::int32_t>(std::clamp(std::lround(d.Width*menu_band),1l,static_cast<long>(d.Height)));
    }
    float world_ui_width() const noexcept {return (world_ui_kind_==1?(wheel_hand_pose()?static_cast<float>(wheel_hand_width_m):.8f):world_ui_kind_==2 || world_ui_in_hand()?.45f:world_ui_dialogue_?static_cast<float>(world_ui_dialogue_m_/1.05):1.f)*
        std::min(hud_scale(),100.f/65.f);} // panels stop at the 100% size; dialogue choices keep the old panel's angular size
    // Dual wield: side 0/1 draws the open wheel at that hand (set by the hand that opened it); -1, the default, is the head-front wheel.
    void set_wheel_hand(int side) noexcept {const int h=side==0||side==1?side:-1;if(h!=wheel_hand_) ++wheel_open_gen_;wheel_hand_=h;}
    // The open wheel's drawn quad in local_ space (at the hand, or head-front when that hand is untracked), for the pointer; none when no wheel.
    std::optional<WheelPlane> wheel_plane() const noexcept {
        if(world_ui_kind_!=1 || !views_valid_) return {};
        try {
            if(const auto at_hand=wheel_hand_pose()) return wheel_plane_of(*at_hand,world_ui_width());
            return wheel_plane_of(world_ui_pose_valid_?world_ui_pose_:world_ui_front_pose(eye_centre(),.9),world_ui_width());
        } catch(const std::exception&) {return {};}
    }
private:
    TrackedPose eye_centre() const {
        const auto& l=views_[0].pose;const auto& r=views_[1].pose;
        return {{(l.position.x+r.position.x)*.5,(l.position.y+r.position.y)*.5,(l.position.z+r.position.z)*.5},
            {l.orientation.x,l.orientation.y,l.orientation.z,l.orientation.w}};
    }
    // The wheel ring in front of set_wheel_hand's hand: centred on its aim ray, wheel_hand_ahead_m (x the HUD size factor, as the quad's width) from the
    // aim origin, facing the eyes. v776 (user, headset v775): the hand chooses by pointing at the ring, so it stays where it was when the wheel opened and
    // is placed once per opening (wheel_open_gen_). A hand whose aim is untracked has no ring (the caller falls back).
    std::optional<TrackedPose> wheel_hand_pose() const noexcept {
        if(wheel_hand_<0 || world_ui_kind_!=1 || !views_valid_) return {};
        std::lock_guard<std::mutex> lock(wheel_anchor_m_);
        if(wheel_anchor_gen_==wheel_open_gen_ && wheel_anchor_) return wheel_anchor_;
        constexpr XrSpaceLocationFlags valid=XR_SPACE_LOCATION_ORIENTATION_VALID_BIT|XR_SPACE_LOCATION_POSITION_VALID_BIT;
        const auto& aim=aim_locations[wheel_hand_];if((aim.locationFlags&valid)!=valid) return {};
        try {const auto& p=aim.pose.position;const auto& q=aim.pose.orientation;
            wheel_anchor_=wheel_aim_pose(eye_centre().position,{{p.x,p.y,p.z},{q.x,q.y,q.z,q.w}},std::min(hud_scale(),100.f/65.f)); // the factor of world_ui_width()
            wheel_anchor_gen_=wheel_open_gen_;return wheel_anchor_;}
        catch(const std::exception&) {return {};}
    }
    const TrackedPose& world_ui_pose() {
        const TrackedPose head=eye_centre();
        if(world_ui_kind_==2 && note_tablet_enabled_ && note_posers_[0]) try { // a held note is a tablet in the left palm
            const auto& p=grip_locations[0].pose;const Quaternion q{p.orientation.x,p.orientation.y,p.orientation.z,p.orientation.w};
            const WorldTrackedPose grip{{p.position.x,p.position.y,p.position.z},{rotated(q,{0,0,-1}),rotated(q,{-1,0,0}),rotated(q,{0,1,0})}};
            const auto size=note_dimensions();
            world_ui_pose_=note_posers_[0]->page(apply_palm_offset(grip,palm_offset(0),true),size[0],size[1]);world_ui_pose_valid_=false;return world_ui_pose_;
        } catch(const std::exception&) {} // untracked/degenerate palm: the plain held placement below
        if(world_ui_in_hand()) { // notes and the black market follow the left hand every frame
            const auto& g=grip_locations[0].pose.position; // the taller shop page rests its bottom edge on the hand, as a note does (.12 m)
            world_ui_pose_=world_ui_hand_pose(head.position,{g.x,g.y,g.z},world_ui_kind_==2?.12:displayed_menu_view().height*.5);world_ui_pose_valid_=false;return world_ui_pose_;
        }
        if(const auto at_hand=wheel_hand_pose()) {world_ui_pose_=*at_hand;world_ui_pose_valid_=false;return world_ui_pose_;} // the wheel follows its hand
        if(world_ui_pose_valid_) return world_ui_pose_;
        if(world_ui_dialogue_ && world_ui_speaker_) { // v722: at the person spoken to, where their Talk prompt stood
            const auto [pose,distance]=world_ui_speaker_pose(head,*world_ui_speaker_);world_ui_pose_=pose;world_ui_dialogue_m_=distance;
        } else {
            world_ui_pose_=world_ui_front_pose(head,world_ui_kind_==1?.9:world_ui_dialogue_?dialogue_distance_m:1.05);
            if(world_ui_dialogue_) {world_ui_pose_.position.y-=dialogue_drop_m;world_ui_dialogue_m_=dialogue_distance_m;}
        }
        world_ui_pose_valid_=true;return world_ui_pose_;
    }
    // SteamVR fails xrEndFrame for a swapchain created (or destroyed) inside a frame: every overlay chain is built by prepare_overlays()
    // between frames; a layer whose chain is missing or the wrong size shows nothing this frame.
    void count_chain_op() {if(frame_open_) ++swapchain_creates_in_frame;}
    // Wall-clock stamps (UTC and local) so a vrserver.txt / driver_vrlink.txt line can be matched without offset arithmetic.
    static std::pair<std::string,std::string> wall_stamps_() {
        SYSTEMTIME utc{},local{};GetSystemTime(&utc);GetLocalTime(&local);
        return {format_clock(utc.wHour,utc.wMinute,utc.wSecond,utc.wMilliseconds),format_clock(local.wHour,local.wMinute,local.wSecond,local.wMilliseconds)};
    }
    void log_chain_event_(bool create,const char* name,std::uint32_t width,std::uint32_t height,XrSwapchain chain) {
        if(create) ++chain_create_events;else ++chain_destroy_events;
        if(!observe_xr_event) return;
        const auto decision=chain_event_limiter_.admit(GetTickCount64());if(!decision.emit) return;
        if(decision.final_notice) {observe_xr_event("xr-event swapchain log cap reached; further create/destroy lines are counted in xr-live-status.json only");return;}
        const auto [utc,local]=wall_stamps_();
        observe_xr_event(format_chain_event(create,name,width,height,frame_open_,reinterpret_cast<std::uintptr_t>(chain),utc,local,decision.suppressed_before).c_str());
    }
    void pool_give_way_for_create_(const char* name) noexcept {
        // v1692 (headset v1691: the weapon wheel's world UI surface refused, -10, every frame): a generated-frame pool gives way.
        if(std::string_view(name).rfind("Create spacewarp",0)!=0 && !gen_stores_on_() && sl_pools_>2) {sl_pool_cap_=std::min(sl_pool_cap_,sl_pools_-1);++sl_pool_yields_;}
    }
    void create_overlay_chain(const XrSwapchainCreateInfo& info,XrSwapchain& chain,const char* name) {
        count_chain_op();
        const auto attempt=[&] {checked(api<PFN_xrCreateSwapchain>("xrCreateSwapchain",instance_)(session_,&info,&chain),name);};
        try {attempt();}
        catch(const XrOperationError& e) {
            // v1784: only real limit pressure retires one idle menu surface; the retire runs on the Present thread, where the
            // menu chains are managed (never from the presenter/reserved-slot thread). No timer.
            if(e.result==XR_ERROR_LIMIT_REACHED && present_thread_id_set_ && std::this_thread::get_id()==present_thread_id_ && !frame_open_ && give_way_idle_menu_chain_(chain,name)) {
                try {attempt();}
                catch(const XrOperationError& e2) {++menu_give_way_retry_failures_;pool_give_way_for_create_(name);throw;}
                chain_sizes_[chain]={info.width,info.height};chain_generations_[chain]=++chain_generation_counter_;
                log_chain_event_(true,name,info.width,info.height,chain);return;
            }
            pool_give_way_for_create_(name);   // v1692: a generated-frame pool gives way
            throw;
        }
        chain_sizes_[chain]={info.width,info.height};chain_generations_[chain]=++chain_generation_counter_;
        log_chain_event_(true,name,info.width,info.height,chain);
    }
    void destroy_overlay_chain(XrSwapchain chain,const char* name) {
        count_chain_op();std::array<std::uint32_t,2> size{};if(const auto known=chain_sizes_.find(chain);known!=chain_sizes_.end()) size=known->second;
        log_chain_event_(false,name,size[0],size[1],chain); // logged before the call: a destroy that hangs the runtime is still on record
        chain_sizes_.erase(chain);chain_generations_.erase(chain);forget_lease_(chain);if(own_device_active_) own_.forget(chain_key_(chain));checked(xrDestroySwapchain(chain),name);
    }
    // A quad/cylinder swapchain is exactly the size of what it shows (SteamVR rejects sub-rects): rebuilt here, between frames, when that size changes.
    void rebuild_overlay_chain(XrSwapchain& chain,std::vector<XrSwapchainImageD3D11KHR>& images,UINT& have_width,UINT& have_height,UINT width,UINT height,const std::string& label) {
        if(chain && have_width==width && have_height==height) return;
        if(chain) drain_gpu_for_surface();
        images.clear();if(chain) destroy_overlay_chain(chain,("Destroy old "+label).c_str());
        chain=XR_NULL_HANDLE;
        XrSwapchainCreateInfo info{};info.type=XR_TYPE_SWAPCHAIN_CREATE_INFO;info.format=format_;
        info.usageFlags=XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT|XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
        info.width=width;info.height=height;info.sampleCount=1;info.faceCount=1;info.arraySize=1;info.mipCount=1;
        create_overlay_chain(info,chain,("Create "+label).c_str());
        auto enumerate=enumerate_images_();uint32_t count{};
        checked(enumerate(chain,0,&count,nullptr),("Count "+label+" images").c_str());
        images.resize(count);for(auto& i:images) i.type=XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR;
        checked(enumerate(chain,count,&count,reinterpret_cast<XrSwapchainImageBaseHeader*>(images.data())),("Read "+label+" images").c_str());
        have_width=width;have_height=height;
    }
    void ensure_world_ui_chain() {
        if(!world_ui_source_) return;
        D3D11_TEXTURE2D_DESC desc{};world_ui_source_->GetDesc(&desc);
        rebuild_overlay_chain(world_ui_chain_,world_ui_images_,world_ui_width_,world_ui_height_,desc.Width,static_cast<UINT>(world_ui_rows(desc)),"world UI surface");
    }
    void ensure_menu_band_chain() {
        if(width_) rebuild_overlay_chain(menu_band_chain_,menu_band_images_,menu_band_width_,menu_band_height_,width_,static_cast<UINT>(menu_view().rows),"menu panel surface");
    }
    // Copies the menu/cutscene band of the left eye image into the band chain the panel shows; false when the chain is not (yet) the band size.
    bool copy_menu_band(ID3D11Texture2D* eye) {
        const auto view=menu_view();
        if(!menu_band_chain_ || menu_band_width_!=width_ || menu_band_height_!=static_cast<UINT>(view.rows)) return false;
        XrSwapchainImageAcquireInfo acquire{};acquire.type=XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO;uint32_t index{};
        checked(xrAcquireSwapchainImage(menu_band_chain_,&acquire,&index),"Acquire menu panel image");
        XrSwapchainImageWaitInfo wait{};wait.type=XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO;wait.timeout=1'000'000'000;
        XrSwapchainImageReleaseInfo release{};release.type=XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO;
        const auto ready=xrWaitSwapchainImage(menu_band_chain_,&wait);
        if(XR_FAILED(ready) || ready==XR_TIMEOUT_EXPIRED) {xrReleaseSwapchainImage(menu_band_chain_,&release);checked(ready,"Wait menu panel image");throw std::runtime_error("Menu panel image wait timed out");}
        const D3D11_BOX band{0,static_cast<UINT>(view.y),0,width_,static_cast<UINT>(view.y+view.rows),1};
        context_->CopySubresourceRegion(menu_band_images_.at(index).texture,0,0,0,0,eye,0,&band);
        checked(xrReleaseSwapchainImage(menu_band_chain_,&release),"Release menu panel image");return true;
    }
    std::optional<XrCompositionLayerQuad> world_ui_layer() {
        D3D11_TEXTURE2D_DESC desc{};world_ui_source_->GetDesc(&desc);
        const int rows=world_ui_rows(desc);
        if(!world_ui_chain_ || world_ui_width_!=desc.Width || world_ui_height_!=static_cast<UINT>(rows)) return {};
        OverlayKey overlay_key;
        if(world_ui_stale_) overlay_stats.note(OverlayKind::world_ui,false); // stale: the quad re-shows the last released image
        else if(overlay_needs_image(OverlayKind::world_ui,world_ui_chain_,world_ui_overlay_content(reinterpret_cast<std::uintptr_t>(world_ui_source_.Get()),world_ui_draw_tick_,
                world_ui_kind_,world_ui_full_,desc.Width,static_cast<unsigned>(rows)),overlay_refresh_ms,overlay_key)) {
        XrSwapchainImageAcquireInfo acquire{};acquire.type=XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO;uint32_t index{};
        checked(xrAcquireSwapchainImage(world_ui_chain_,&acquire,&index),"Acquire world UI image");
        XrSwapchainImageWaitInfo wait{};wait.type=XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO;wait.timeout=1'000'000'000;
        const auto ready=xrWaitSwapchainImage(world_ui_chain_,&wait);checked(ready,"Wait world UI image");
        if(ready==XR_TIMEOUT_EXPIRED) throw std::runtime_error("World UI image wait timed out");
        const UINT top=(desc.Height-rows)/2;const D3D11_BOX band{0,top,0,desc.Width,top+static_cast<UINT>(rows),1}; // only the shown band
        bool keyed=false;
        if((world_ui_dialogue_ || (world_ui_kind_==1 && wheel_hand_pose())) && native_eye_art_) { // v762 (user, headset v761): the hand wheel without its dark backdrop
            const auto result=native_eye_art_->draw(world_ui_images_.at(index).texture,world_ui_source_.Get(),band,{-1,1,1,-1},format_,true,DXGI_FORMAT_R8G8B8A8_UNORM,true,!world_ui_dialogue_); // the wheel: its dim layer un-composited (v763)
            keyed=result.drawn;++(keyed?world_ui_keyed:world_ui_key_failures);
        }
        if(!keyed) context_->CopySubresourceRegion(world_ui_images_.at(index).texture,0,0,0,0,world_ui_source_.Get(),0,&band);
        XrSwapchainImageReleaseInfo release{};release.type=XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO;
        checked(xrReleaseSwapchainImage(world_ui_chain_,&release),"Release world UI image");
        overlay_rendered(OverlayKind::world_ui,overlay_key);
        }
        const auto& pose=world_ui_pose();
        // The native selector lays potion shortcuts and controls at the top
        // and bottom of the actual movie image, outside the pause-menu band.
        const float width=world_ui_width();
        XrCompositionLayerQuad layer{};layer.type=XR_TYPE_COMPOSITION_LAYER_QUAD;layer.space=local_;
        layer.layerFlags=XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;layer.eyeVisibility=XR_EYE_VISIBILITY_BOTH;
        layer.pose.orientation={static_cast<float>(pose.orientation.x),static_cast<float>(pose.orientation.y),static_cast<float>(pose.orientation.z),static_cast<float>(pose.orientation.w)};
        layer.pose.position={static_cast<float>(pose.position.x),static_cast<float>(pose.position.y),static_cast<float>(pose.position.z)};
        layer.size={width,width*rows/desc.Width};layer.subImage.swapchain=world_ui_chain_;
        layer.subImage.imageRect.extent={static_cast<int>(desc.Width),rows};return layer;
    }
    void ensure_hud_window_chain() {
        if(!hud_window_source_) return;
        D3D11_TEXTURE2D_DESC desc{};hud_window_source_->GetDesc(&desc);
        const auto crop=hud_window_crop(desc.Width,desc.Height,1.); // the crop's size depends only on the texture
        rebuild_overlay_chain(hud_window_chain_,hud_window_images_,hud_window_width_,hud_window_height_,crop.w,crop.h,"HUD window surface");
    }
    std::optional<XrCompositionLayerQuad> hud_window_layer() {
        D3D11_TEXTURE2D_DESC desc{};hud_window_source_->GetDesc(&desc);
        // Crop to the relaid content (hud_percent scale about the stage centre) and size it to ~38 deg wide.
        // The whole 16:9 stage (fitted by width into the texture) on one screen. Width in degrees: at most
        // 58% of this headset's horizontal FOV and 60 deg, scaled by the HUD size setting (55-100%).
        const double hfov_deg=(views_[0].fov.angleRight-views_[0].fov.angleLeft)*57.29577951308232;
        const double window_deg=hud_screen_degrees(hfov_deg,settings_.hud_percent());
        const auto crop=hud_window_crop(desc.Width,desc.Height,1.,hud_window_config_.distance,window_deg);
        if(!hud_window_chain_ || hud_window_width_!=static_cast<UINT>(crop.w) || hud_window_height_!=static_cast<UINT>(crop.h)) return {};
        OverlayKey overlay_key;
        if(hud_window_stale_) overlay_stats.note(OverlayKind::hud_window,false); // stale: re-show the last released image
        else if(overlay_needs_image(OverlayKind::hud_window,hud_window_chain_,hud_window_overlay_content(reinterpret_cast<std::uintptr_t>(hud_window_source_.Get()),hud_window_draw_tick_,
                crop.x,crop.y,crop.w,crop.h),overlay_refresh_ms,overlay_key)) {
        XrSwapchainImageAcquireInfo acquire{};acquire.type=XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO;uint32_t index{};
        checked(xrAcquireSwapchainImage(hud_window_chain_,&acquire,&index),"Acquire HUD window image");
        XrSwapchainImageWaitInfo wait{};wait.type=XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO;wait.timeout=1'000'000'000;
        const auto ready=xrWaitSwapchainImage(hud_window_chain_,&wait);checked(ready,"Wait HUD window image");
        if(ready==XR_TIMEOUT_EXPIRED) throw std::runtime_error("HUD window image wait timed out");
        const D3D11_BOX box{static_cast<UINT>(crop.x),static_cast<UINT>(crop.y),0,static_cast<UINT>(crop.x+crop.w),static_cast<UINT>(crop.y+crop.h),1}; // only the shown crop
        context_->CopySubresourceRegion(hud_window_images_.at(index).texture,0,0,0,0,hud_window_source_.Get(),0,&box);
        XrSwapchainImageReleaseInfo release{};release.type=XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO;
        checked(xrReleaseSwapchainImage(hud_window_chain_,&release),"Release HUD window image");
        overlay_rendered(OverlayKind::hud_window,overlay_key);
        }
        const auto now=std::chrono::steady_clock::now();
        const double dt=hud_window_time_.time_since_epoch().count()?std::chrono::duration<double>(now-hud_window_time_).count():0;
        hud_window_time_=now;
        const auto& l=views_[0].pose;const auto& r=views_[1].pose;
        const auto pose=hud_window_.update({{(l.position.x+r.position.x)*.5,(l.position.y+r.position.y)*.5,(l.position.z+r.position.z)*.5},
            {l.orientation.x,l.orientation.y,l.orientation.z,l.orientation.w}},dt,hud_window_config_);
        XrCompositionLayerQuad layer{};layer.type=XR_TYPE_COMPOSITION_LAYER_QUAD;layer.space=local_;
        layer.layerFlags=XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;layer.eyeVisibility=XR_EYE_VISIBILITY_BOTH;
        layer.pose.orientation={static_cast<float>(pose.orientation.x),static_cast<float>(pose.orientation.y),static_cast<float>(pose.orientation.z),static_cast<float>(pose.orientation.w)};
        layer.pose.position={static_cast<float>(pose.position.x),static_cast<float>(pose.position.y),static_cast<float>(pose.position.z)};
        layer.size={static_cast<float>(crop.width_m),static_cast<float>(crop.height_m)};layer.subImage.swapchain=hud_window_chain_;
        layer.subImage.imageRect.extent={crop.w,crop.h};
        if(cylinder_supported_) { // same screen, curved: every point at the window distance from the eyes
            hud_cylinder_={XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR};hud_cylinder_.layerFlags=layer.layerFlags;hud_cylinder_.space=local_;
            hud_cylinder_.eyeVisibility=XR_EYE_VISIBILITY_BOTH;hud_cylinder_.subImage=layer.subImage;
            const double radius=hud_window_config_.distance*std::cos(hud_window_config_.pitch_deg*.017453292519943295);
            const auto back=rotated(normalized(pose.orientation),{0,0,radius}); // the panel faces its origin: +Z points back to the axis
            hud_cylinder_.pose.orientation=layer.pose.orientation;
            hud_cylinder_.pose.position={static_cast<float>(pose.position.x+back.x),static_cast<float>(pose.position.y),static_cast<float>(pose.position.z+back.z)};
            hud_cylinder_.radius=static_cast<float>(radius);hud_cylinder_.centralAngle=static_cast<float>(window_deg*.017453292519943295);
            hud_cylinder_.aspectRatio=static_cast<float>(crop.w)/static_cast<float>(crop.h);
        }
        return layer;
    }
    // An n x n (32: the menu pointer; holster_hint::side: the slot icons) alpha-blended quad uploaded every frame.
    void ensure_small_chain(XrSwapchain& chain,std::vector<XrSwapchainImageD3D11KHR>& images,std::uint32_t n=32) {
        if(!chain) {
            XrSwapchainCreateInfo info{};info.type=XR_TYPE_SWAPCHAIN_CREATE_INFO;
            info.usageFlags=XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT|XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
            info.format=DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;info.width=n;info.height=n;
            info.sampleCount=1;info.faceCount=1;info.arraySize=1;info.mipCount=1;
            create_overlay_chain(info,chain,"Create small quad");
            auto enumerate=enumerate_images_();uint32_t count{};
            checked(enumerate(chain,0,&count,nullptr),"Count small quad images");
            images.resize(count);for(auto& image:images) image.type=XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR;
            checked(enumerate(chain,count,&count,reinterpret_cast<XrSwapchainImageBaseHeader*>(images.data())),"Read small quad images");
            if(images.empty()) throw std::runtime_error("XR small quad has no images");
        }
    }
    XrCompositionLayerQuad small_quad(XrSwapchain& chain,std::vector<XrSwapchainImageD3D11KHR>& images,
        const std::array<std::uint8_t,32*32*4>& pixels,const TrackedPose& p,float size) {return small_quad(chain,images,pixels.data(),32,p,size);}
    XrCompositionLayerQuad small_quad(XrSwapchain& chain,std::vector<XrSwapchainImageD3D11KHR>& images,
        const std::uint8_t* pixels,std::uint32_t n,const TrackedPose& p,float size) {
        if(!chain) throw std::logic_error("small quad chain is created by prepare_overlays");
        XrSwapchainImageAcquireInfo acquire{};acquire.type=XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO;uint32_t index{};
        checked(xrAcquireSwapchainImage(chain,&acquire,&index),"Acquire small quad");
        XrSwapchainImageWaitInfo wait{};wait.type=XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO;wait.timeout=1'000'000'000;
        const auto ready=xrWaitSwapchainImage(chain,&wait);checked(ready,"Wait small quad");
        if(ready==XR_TIMEOUT_EXPIRED) throw std::runtime_error("Small quad wait timed out");
        XrSwapchainImageReleaseInfo release{};release.type=XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO;
        try {
            D3D11_TEXTURE2D_DESC desc{};images.at(index).texture->GetDesc(&desc);
            if(!eye_texture_matches(desc,n,n,DXGI_FORMAT_R8G8B8A8_UNORM_SRGB))
                throw std::runtime_error("XR small quad image differs");
            context_->UpdateSubresource(images.at(index).texture,0,nullptr,pixels,n*4,0);
        } catch(...) {xrReleaseSwapchainImage(chain,&release);throw;}
        checked(xrReleaseSwapchainImage(chain,&release),"Release small quad");
        XrCompositionLayerQuad layer{};layer.type=XR_TYPE_COMPOSITION_LAYER_QUAD;layer.space=local_;
        layer.layerFlags=XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT|XR_COMPOSITION_LAYER_UNPREMULTIPLIED_ALPHA_BIT;layer.eyeVisibility=XR_EYE_VISIBILITY_BOTH;
        layer.pose.orientation={static_cast<float>(p.orientation.x),static_cast<float>(p.orientation.y),static_cast<float>(p.orientation.z),static_cast<float>(p.orientation.w)};
        layer.pose.position={static_cast<float>(p.position.x),static_cast<float>(p.position.y),static_cast<float>(p.position.z)};
        layer.size={size,size};layer.subImage.swapchain=chain;layer.subImage.imageRect.extent={static_cast<std::int32_t>(n),static_cast<std::int32_t>(n)};return layer;
    }
public:
    // Native menus and cutscenes are laid out in the 16:9 middle band of the portrait eye
    // image; the panel shows only that band (rows menu_band*width), so no black margins.
    double menu_band=9.0/16.0;
    inline static bool slot_space_from_start=true;
    inline static bool slot_lazy_copies=true;inline static bool slot_retarget=false;inline static bool slot_late_bind=false;inline static bool slot_gen_flush=false;   /* v1712: a flush between stage groups */   /* v1712: no pass straddles a slot opening; a flush between stage groups */inline static bool slot_early_real{true};inline static bool slot_hold_move{false};   /* v1709: off (headset v1708 at 120 Hz: ghosting, every repeat moved even standing still; the lab truth models only the stick turn) */inline static int slot_hold_move_from{1};std::uint64_t sl_early_shown_{};int sl_rep_run_{};   /* v1708: early_real = a finished real shows a slot early rather than a second repeat; hold_move = late reals and repeats 2+ move by the game's turn and walk even without replace */ inline static bool slot_gen_cover=true;inline static bool slot_gen_full=false;inline static int slot_gen_cover_pct=90;std::uint64_t sl_gen_covered_{};   /* V1704 design step 1: a finished real frame shows in the first open slot, not held for its reservation */   // v1695 build/slot-no-retarget: real frames as drawn (v1694)
    inline static bool slot_real_via_out=true;   /* v1713 (headset v1712: SteamVR End 4 ms when the layer names another chain than the last End, 1 ms for the same): every End names gen_out_; the real frame's eyes are copied into it first (LAB_OLD_CHAINS=1: off) */
    inline static bool slot_legacy_send=false;   // v1698: knob, the pre-v1698 in-slot wait + spacing sleep
    inline static bool real_late_warp=false;   /* step a (docs/research/PRESENTER-DESIGN.md): knob build/real-late-warp, default off: a real frame at pinned k=2 is warped to a fresh head pose located at its End */
    inline static bool slot_fresh_repeats=true;   // v1697 build/slot-old-repeats: a repeated real frame names its held eye chains again (v1696)
inline static bool slot_far_first=false;   // v1693 build/slot-far-first: generated passes far slot first (before v1693)   // v1689 (build/slot-eager-copies: off): own-device copies queued once the game's fence passed   // v1688 (lab A/B: LAB_OLD_SPACING)
    bool slot_late_move=true;inline static double slot_late_reach=4.;   // how far (in the lines' own spans) a late or repeated frame is moved on (lab LAB_TRUTH: 4 after SteamVR End stalls)
      // a late real frame moved on to the slot it shows at (lab A/B: LAB_NO_LATE_MOVE)
    std::array<std::uint64_t,8> input_skips{};   // [0] disabled [1] not focused [2] views invalid [3] should_render false [4] continuity other; [5] of them in slot mode; [6] Presents without active input; [7] of them carried (transient)
    struct MenuView {float width,height;std::int32_t y,rows;double v0,vspan;};
    MenuView menu_view(bool cinematic=false) const {
        const auto rows=menu_band_rows(width_,height_,menu_band);
        const auto y=static_cast<std::int32_t>((height_-rows)/2);
        const float width=cinematic?2.6f:1.4f;
        return {width,width*rows/static_cast<float>(width_),y,rows,static_cast<double>(y)/height_,static_cast<double>(rows)/height_};
    }
private:
    MenuView displayed_menu_view() const {
        if(!world_ui_source_) return menu_view();
        D3D11_TEXTURE2D_DESC desc{};world_ui_source_->GetDesc(&desc);
        const auto rows=world_ui_rows(desc);
        const auto y=static_cast<std::int32_t>((desc.Height-rows)/2);
        const float width=world_ui_width();
        return {width,width*rows/desc.Width,y,rows,static_cast<double>(y)/desc.Height,static_cast<double>(rows)/desc.Height};
    }
    // The holster / pouch hint of one hand: the slot's icon (slot_icon.hpp: a gun at a hip, the Heart at the pocket, a grenade at a pouch) at the
    // place's centre, facing the head, 8 cm inside (7 cm on the pouch/Heart approach). Hip-place hints are inside-only (v1786b): an approach
    // hip hint is rejected, so a hip icon is always anchored at the hip the hand is on. Stale after 150 ms.
    std::optional<XrCompositionLayerQuad> holster_layer(unsigned h) {
        const auto& hint=holster_hint_[h&1u];
        const unsigned icon=hint?std::min(static_cast<unsigned>(hint->icon),2u):0u;
        if(!hint) return {};
        const Vec3 hint_centre{hint->centre.x,hint->centre.y,hint->centre.z};
        Vec3 head{};if(views_valid_) head={0.5*(views_[0].pose.position.x+views_[1].pose.position.x),
            0.5*(views_[0].pose.position.y+views_[1].pose.position.y),
            0.5*(views_[0].pose.position.z+views_[1].pose.position.z)};
        // The hand the icon is for, in the same XR local space as the mapped hint. A hint is only drawn when the hand using
        // the place is tracked and still beside it: the icon must be at the body place the hand is using, never in front of
        // the face when the view does not look at the hip/pouch/chest.
        const unsigned side=h&1u;Vec3 hand{};bool have_hand=false;
        constexpr XrSpaceLocationFlags pose_flags=XR_SPACE_LOCATION_ORIENTATION_VALID_BIT|XR_SPACE_LOCATION_POSITION_VALID_BIT;
        if((grip_tracked_hands&(1u<<side)) && (grip_locations[side].locationFlags&pose_flags)==pose_flags) {
            hand={grip_locations[side].pose.position.x,grip_locations[side].pose.position.y,grip_locations[side].pose.position.z};
            have_hand=finite(hand);
        }
        const auto reject=[&](const char* why){note_hint_trace_(*hint,head,hand,have_hand,false,why);++holster_hint_rejected;return std::optional<XrCompositionLayerQuad>{};};
        if(GetTickCount64()-holster_hint_tick_>150) {++holster_hint_stale_rejected;return reject("stale");}
        if(!views_valid_ || !holster_chain_[h&1u] || !slot_icons_ || !slot_frame_ || !slot_ready_[icon] || !finite(hint->centre)) {++holster_hint_missing_rejected;return reject("missing");}
        if(!legacy_holster_icon && (holster_hint_pose_epoch_!=pose_epoch() || holster_hint_reference_epoch_!=reference_epoch())) {++holster_hint_epoch_rejected;return reject("epoch");} // stale recenter/calibration: the mapped point is in another space
        // The hint quad is only 7-8 cm. A bad pelvis/root frame, a stale world-to-XR mapping or a stale icon left from
        // before the head moved can put it in front of the view for one frame. Do not draw that frame.
        if(!legacy_holster_icon && !holster_hint::hint_in_view_range(hint_centre,head)) return reject("range");
        const double dd=length(hint_centre-head);if(dd<holster_hint_closest_m) holster_hint_closest_m=dd;
        // v1786b (tester's white gun-hip icon): hip-place hints are inside-only. Never draw a pale approach hip quad:
        // the approach ring is 0.374 m and its wider guard allowed a shifted body/pelvis or resting hand to put a white
        // icon in the foreground (a gadget stowed at a hip uses the same place). Pouch/Heart keep their approach hints;
        // a stale/externally supplied hip approach hint is dropped here as the last line.
        if(!legacy_holster_icon && !hint->inside && holster_hint::hip_place(hint->place)) {++holster_hint_approach_rejected;return reject("approach");}
        if(!legacy_holster_icon) {   // build/legacy-holster restores the pre-v1739 unguarded layer (near-eye, 0.72 m front, stale, bad art)
            if(!have_hand) {++holster_hint_untracked_rejected;return reject("untracked");}
            if(!holster_hint::hint_near_hand(*hint,hand)) {++holster_hint_hand_rejected;return reject("hand");}
            if(!holster_hint::hint_in_body_zone(*hint,head)) {++holster_hint_zone_rejected;return reject("zone");}
        }
        const auto& o=views_[0].pose.orientation;
        const TrackedPose p{hint->centre,{o.x,o.y,o.z,o.w}};
        *slot_frame_=(*slot_icons_)[icon*2+(hint->inside?1u:0u)];
        slot_icon::with_strength(*slot_frame_,hint->inside?1.f:hint->strength);
        note_hint_trace_(*hint,head,hand,true,true,"ok");
        ++holster_hint_layers;
        return small_quad(holster_chain_[h&1u],holster_images_[h&1u],slot_frame_->data(),slot_icon::side,p,hint->inside?.08f:.07f);
    }
    void ensure_slot_icons() {
        const auto gen=game_art().generation();
        if(slot_icons_ && slot_icons_gen_==gen) return;
        auto icons=std::make_unique<std::array<slot_icon::Image,6>>();auto& art=game_art();
        const auto plate=art.get("slot_plate"),ring=art.get("slot_ring"),heart=art.get("slot_heart"),gadget=art.get("slot_gadget"),bp=art.get("slot_gun_blueprint");
        // The imported art is the user's game files: a wrong/mis-extracted key or an opaque source would put foreign content
        // (a full-screen UI frame, or the whole blueprint as a pale square) inside the mod-only slot icon. Require the known
        // extraction size and a transparent background; an invalid piece shows no icon at its place instead of bad content.
        const bool legacy=legacy_holster_icon;
        const bool plate_ok=legacy?slot_icon::complete(plate.get()):slot_icon::art_expected(plate.get(),132,132,.12);
        const bool ring_ok=legacy?slot_icon::complete(ring.get()):slot_icon::art_expected(ring.get(),136,136,.25);
        const bool heart_ok=legacy?slot_icon::complete(heart.get()):slot_icon::art_expected(heart.get(),80,100,.05);
        const bool gadget_ok=legacy?slot_icon::complete(gadget.get()):slot_icon::art_expected(gadget.get(),114,114,.05);
        const bool blueprint_ok=legacy?slot_icon::complete(bp.get()):slot_icon::art_expected(bp.get(),256,256,.15);
        if(!legacy) {
            if(!plate_ok) ++slot_art_rejected;
            if(!ring_ok) ++slot_art_rejected;
            if(!heart_ok) ++slot_art_rejected;
            if(!gadget_ok) ++slot_art_rejected;
            if(!blueprint_ok) ++slot_art_rejected;
        }
        const GameArt gun=blueprint_ok?slot_icon::pistol_from_blueprint(*bp,slot_icon::side,legacy):GameArt{};   // the user's imported art; a missing key: that slot shows nothing
        for(unsigned i=0;i<3;++i) {
            const auto k=static_cast<HintIcon>(i);
            const GameArt* icon=k==HintIcon::gun?(gun.rgba.empty()?nullptr:&gun):k==HintIcon::heart?(heart_ok?heart.get():nullptr):(gadget_ok?gadget.get():nullptr);
            bool ready=plate_ok && ring_ok && icon!=nullptr;
            if(ready) for(unsigned in=0;in<2;++in) if(!slot_icon::compose((*icons)[i*2+in],k,in!=0,{plate.get(),ring.get(),icon},legacy)) {ready=false;++slot_compose_rejected;}
            slot_ready_[i]=ready;
        }
        slot_icons_=std::move(icons);if(!slot_frame_) slot_frame_=std::make_unique<slot_icon::Image>();slot_icons_gen_=gen;
    }
    XrCompositionLayerQuad pointer_layer() {
        const auto view=displayed_menu_view();
        const auto p=menu_pointer_pose(world_ui_kind_?world_ui_pose():native_menu_pose(),{native_menu_input.u,std::clamp((native_menu_input.v-view.v0)/view.vspan,0.,1.)},view.width,view.height);
        return small_quad(pointer_chain_,pointer_images_,menu_pointer_image(native_menu_input.trigger),p,.02f);
    }
    struct XrOperationError:std::runtime_error {
        XrResult result;
        XrOperationError(XrResult value,const char* name):std::runtime_error(std::string(name)+": "+std::to_string(value)),result(value){}
    };
    bool release_pending_wrist(unsigned side) {
        if(!wrist_acquired_[side]) return true;
        XrSwapchainImageWaitInfo wait{};wait.type=XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO;wait.timeout=0;
        const auto ready=xrWaitSwapchainImage(wrist_chains_[side],&wait);
        checked(ready,"Poll pending wrist HUD");
        if(ready==XR_TIMEOUT_EXPIRED) return false;
        XrSwapchainImageReleaseInfo release{};release.type=XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO;
        checked(xrReleaseSwapchainImage(wrist_chains_[side],&release),"Release pending wrist HUD");
        wrist_acquired_[side]=false;return true;
    }
    bool gpu_retirement_ready(Microsoft::WRL::ComPtr<ID3D11Query>& query) {
        if(!context_) return true;
        Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);
        if(FAILED(device->GetDeviceRemovedReason())) return true;
        if(!query) {
            D3D11_QUERY_DESC desc{};desc.Query=D3D11_QUERY_EVENT;
            if(FAILED(device->CreateQuery(&desc,&query))) throw std::runtime_error("Cannot fence XR surface retirement");
            context_->End(query.Get());context_->Flush();return false;
        }
        const auto result=context_->GetData(query.Get(),nullptr,0,D3D11_ASYNC_GETDATA_DONOTFLUSH);
        if(FAILED(result)) throw std::runtime_error("Cannot poll XR surface retirement");
        return result==S_OK;
    }
    void drain_gpu_for_surface() {
        Microsoft::WRL::ComPtr<ID3D11Query> query;
        const auto deadline=GetTickCount64()+1000;
        while(!gpu_retirement_ready(query)) {
            if(GetTickCount64()>=deadline) throw std::runtime_error("XR surface GPU retirement timed out");
            Sleep(1);
        }
    }
    bool retire_wrist(unsigned side) {
        if(!wrist_chains_[side]) {wrist_recreate_[side]=false;return true;}
        if(wrist_acquired_[side] || !gpu_retirement_ready(wrist_retirement_[side])) {++wrist_retirement_waits;return false;}
        destroy_overlay_chain(wrist_chains_[side],"Destroy retired wrist HUD");
        wrist_chains_[side]=XR_NULL_HANDLE;wrist_targets_[side].clear();wrist_images_[side].clear();
        native_wrist_sizes_[side]={};wrist_retirement_[side].Reset();wrist_recreate_[side]=false;return true;
    }
    // v1013: the left-wrist watch. Placement, visibility and fades follow the measured watch numbers; all
    // geometry comes from the runtime frame (head and grip poses), never from a headset-specific constant.
    void update_wrist_watch(bool allowable) noexcept {
        const auto now=GetTickCount64();
        const double dt=wrist_watch_tick_ && now>=wrist_watch_tick_?std::min(.25,(now-wrist_watch_tick_)/1000.):0.;
        wrist_watch_tick_=now;
        if(!wrist_hud_enabled || legacy_wrist_hud) {
            wrist_watch_state_.reset();wrist_watch_pose_.reset();wrist_watch_alpha_=0;wrist_watch_submitted_=false;return;
        }
        constexpr XrSpaceLocationFlags valid=XR_SPACE_LOCATION_ORIENTATION_VALID_BIT|XR_SPACE_LOCATION_POSITION_VALID_BIT;
        bool tracked=views_valid_ && (grip_tracked_hands&1u) && (grip_locations[0].locationFlags&valid)==valid;
        WristWatchAngles angles{};angles.distance_m=1e9;
        std::optional<WristWatchPose> pose;
        if(tracked) {
            const auto& l=views_[0].pose;const auto& r=views_[1].pose;
            const TrackedPose head{{(l.position.x+r.position.x)*.5,(l.position.y+r.position.y)*.5,(l.position.z+r.position.z)*.5},
                {l.orientation.x,l.orientation.y,l.orientation.z,l.orientation.w}};
            const auto& p=grip_locations[0].pose;
            pose=wrist_watch_pose({{p.position.x,p.position.y,p.position.z},
                {p.orientation.x,p.orientation.y,p.orientation.z,p.orientation.w}},head);
            if(pose) angles=pose->angles;else tracked=false;
        }
        const bool menu=!allowable,trigger=controller_input.left_trigger>.5f;
        auto frame=wrist_watch_state_.update(angles,tracked,trigger,menu,dt);
        if(wrist_watch_force && views_valid_) {  // v1442 sim (dev `watch on`): fully shown 0.4 m ahead of the head and 0.1 m below, facing it
            const auto& l=views_[0].pose;const auto& r=views_[1].pose;
            const double qx=l.orientation.x,qy=l.orientation.y,qz=l.orientation.z,qw=l.orientation.w;
            const auto rot=[&](double vx,double vy,double vz) {  // v' = q v q*
                const double tx=2*(qy*vz-qz*vy),ty=2*(qz*vx-qx*vz),tz=2*(qx*vy-qy*vx);
                return std::array<double,3>{vx+qw*tx+(qy*tz-qz*ty),vy+qw*ty+(qz*tx-qx*tz),vz+qw*tz+(qx*ty-qy*tx)};};
            const auto off=rot(0,-.1,-.4);
            WristWatchPose forced{};forced.pose={{(l.position.x+r.position.x)*.5+off[0],(l.position.y+r.position.y)*.5+off[1],(l.position.z+r.position.z)*.5+off[2]},
                {qx,qy,qz,qw}};
            pose=forced;frame.alpha=1;
        }
        wrist_watch_alpha_=frame.alpha;wrist_watch_pose_=pose;
        if(frame.haptic && wrist_haptic_enabled) pulse(0,.12f,.018f);
    }
    DXGI_FORMAT wrist_watch_face_format() const noexcept {
        return format_==DXGI_FORMAT_R8G8B8A8_TYPELESS?DXGI_FORMAT_R8G8B8A8_UNORM:format_;
    }
public:
    // dxgi_probe owns the game-cluster texture (it composites the native child draws at their original surface
    // positions). This is a bounded publication only: the texture stays alive through the ComPtr, and the watch
    // rejects a stale owner/epoch/tick instead of keeping old art. No image data is generated here.
    bool wrist_watch_cluster_source(ID3D11Texture2D* texture,UINT texture_width,UINT texture_height,
        UINT64 generation,UINT64 tick,std::uintptr_t owner,UINT64 epoch) {
        if(!texture) {wrist_watch_cluster_={};return true;}
        if(!texture_width || !texture_height || !owner || !tick || !epoch) {wrist_watch_cluster_={};++wrist_watch_cluster_rejects_;return false;}
        D3D11_TEXTURE2D_DESC texture_desc{};texture->GetDesc(&texture_desc);
        Microsoft::WRL::ComPtr<ID3D11Device> device,actual;
        context_->GetDevice(&device);texture->GetDevice(&actual);
        if(!device || device.Get()!=actual.Get() || texture_desc.Width<texture_width || texture_desc.Height<texture_height ||
           texture_desc.MipLevels!=1 || texture_desc.ArraySize!=1 || texture_desc.SampleDesc.Count!=1 ||
           (texture_desc.Format!=DXGI_FORMAT_R8G8B8A8_TYPELESS && texture_desc.Format!=DXGI_FORMAT_R8G8B8A8_UNORM &&
            texture_desc.Format!=DXGI_FORMAT_R8G8B8A8_UNORM_SRGB)) {
            wrist_watch_cluster_={};++wrist_watch_cluster_rejects_;return false;
        }
        const bool content_changed=wrist_watch_cluster_.texture.Get()!=texture ||
            wrist_watch_cluster_.width!=texture_width || wrist_watch_cluster_.height!=texture_height ||
            wrist_watch_cluster_.generation!=generation || wrist_watch_cluster_.owner!=owner || wrist_watch_cluster_.epoch!=epoch;
        if(!content_changed) {
            wrist_watch_cluster_.tick=tick; // freshness only: no overlay content changed, so no redraw
            return true;
        }
        wrist_watch_cluster_={texture,texture_width,texture_height,epoch,tick,generation,owner};
        ++wrist_watch_cluster_updates_;
        return true;
    }
private:
    // The acquired watch image is cleared and the single game-cluster texture is alpha-blitted over it with the fade.
    // The optional dark backdrop is the only mod-drawn fill and is off unless build/wrist-hud-backdrop is present.
    bool draw_wrist_watch(unsigned index) {
        const auto now=GetTickCount64(),epoch=pose_epoch();
        const double alpha=std::clamp(wrist_watch_alpha_,0.,1.);
        const float fade=static_cast<float>(alpha*alpha*(3.-2.*alpha));
        const auto face_format=wrist_watch_face_format();
        ContextState::Scope graphics_scope(graphics_state_);
        ID3D11RenderTargetView* target=wrist_targets_[0].at(index).Get();
        if(!target) {++wrist_watch_blit_rejects_;return false;}
        ID3D11RenderTargetView* bound=target;
        context_->OMSetRenderTargets(1,&bound,nullptr);
        const bool cluster_ready=wrist_watch_cluster_.fresh(epoch,now);
        if(wrist_hud_backdrop && cluster_ready) {
            const float backdrop[4]{.02f*fade,.024f*fade,.028f*fade,.45f*fade};
            context_->ClearRenderTargetView(target,backdrop);
        } else {
            constexpr float transparent[4]{};
            context_->ClearRenderTargetView(target,transparent);
        }
        ++wrist_watch_draws_;
        if(!cluster_ready) return true;
        const D3D11_BOX source{0,0,0,wrist_watch_cluster_.width,wrist_watch_cluster_.height,1};
        const D3D11_RECT destination{0,0,static_cast<LONG>(wrist_watch_canvas),static_cast<LONG>(wrist_watch_canvas)};
        if(!wrist_watch_blitter_.blit_scaled(context_.Get(),target,wrist_watch_cluster_.texture.Get(),source,destination,face_format,true,fade))
            ++wrist_watch_blit_rejects_;
        return true;
    }
    std::optional<XrCompositionLayerQuad> wrist_watch_layer() {
        if(!wrist_hud_enabled || legacy_wrist_hud) return {};
        // Optional layers must never stall the scene while the compositor is busy. A timeout retains acquisition until a
        // later successful wait, even if the watch has since faded out.
        if(!release_pending_wrist(0)) {++wrist_timeouts;return {};}
        if(!views_valid_ || wrist_watch_alpha_<=0 || !wrist_watch_pose_) return {};
        const auto now=GetTickCount64(),epoch=pose_epoch();
        const bool cluster_ready=wrist_watch_cluster_.fresh(epoch,now);
        auto& chain=wrist_chains_[0];
        if(chain && (native_wrist_sizes_[0][0]!=wrist_watch_canvas || native_wrist_sizes_[0][1]!=wrist_watch_canvas)) wrist_recreate_[0]=true;
        if(wrist_recreate_[0] || !chain) {wrist_want_[0]={wrist_watch_canvas,wrist_watch_canvas};return {};} // prepare_overlays creates it between frames
        const auto q=[](double value) {return static_cast<std::uint64_t>(std::lround(std::clamp(value,0.,1.)*1000.));};
        // The overlay key is the cluster source identity and generation, the fade and the size. A cluster recomposition
        // (new generation) or a fade step forces exactly one new GPU blend; no CPU image is generated. `cluster_ready`
        // is part of the key so a cluster that ages out clears the last released watch image.
        const auto content=overlay_content({cluster_ready?reinterpret_cast<std::uint64_t>(wrist_watch_cluster_.texture.Get()):0u,
            wrist_watch_cluster_.generation,static_cast<std::uint64_t>(wrist_watch_cluster_.width),
            static_cast<std::uint64_t>(wrist_watch_cluster_.height),cluster_ready?1u:0u,wrist_hud_backdrop?1u:0u,
            q(wrist_watch_alpha_),
            static_cast<std::uint64_t>(std::lround(std::clamp(wrist_hud_size_cm,wrist_watch_size_min_cm,wrist_watch_size_max_cm)*100.)),1u});
        const auto wrist_kind=OverlayKind::wrist_left;OverlayKey overlay_key;
        if(overlay_needs_image(wrist_kind,chain,content,overlay_refresh_ms,overlay_key)) {
            XrSwapchainImageAcquireInfo acquire{};acquire.type=XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO;uint32_t index{};
            checked(xrAcquireSwapchainImage(chain,&acquire,&index),"Acquire wrist watch");
            wrist_acquired_[0]=true;
            XrSwapchainImageWaitInfo wait{};wait.type=XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO;wait.timeout=0;
            const auto ready=xrWaitSwapchainImage(chain,&wait);checked(ready,"Wait wrist watch");
            if(ready==XR_TIMEOUT_EXPIRED) {++wrist_timeouts;return {};}
            XrSwapchainImageReleaseInfo release{};release.type=XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO;
            try {
                if(!draw_wrist_watch(index)) {xrReleaseSwapchainImage(chain,&release);wrist_acquired_[0]=false;return {};}
            } catch(...) {
                const auto released=xrReleaseSwapchainImage(chain,&release);
                if(XR_SUCCEEDED(released)) wrist_acquired_[0]=false;
                checked(released,"Release failed wrist watch");throw;
            }
            checked(xrReleaseSwapchainImage(chain,&release),"Release wrist watch");
            wrist_acquired_[0]=false;
            overlay_rendered(wrist_kind,overlay_key);
        }
        const auto& pose=wrist_watch_pose_->pose;
        XrCompositionLayerQuad layer{};layer.type=XR_TYPE_COMPOSITION_LAYER_QUAD;layer.space=local_;
        layer.layerFlags=XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT; // premultiplied game-cluster texture
        layer.eyeVisibility=XR_EYE_VISIBILITY_BOTH;
        layer.pose.orientation={static_cast<float>(pose.orientation.x),static_cast<float>(pose.orientation.y),
            static_cast<float>(pose.orientation.z),static_cast<float>(pose.orientation.w)};
        layer.pose.position={static_cast<float>(pose.position.x),static_cast<float>(pose.position.y),static_cast<float>(pose.position.z)};
        const double size_m=std::clamp(wrist_hud_size_cm,wrist_watch_size_min_cm,wrist_watch_size_max_cm)*.01;
        layer.size={static_cast<float>(size_m),static_cast<float>(size_m)};
        layer.subImage.swapchain=chain;layer.subImage.imageRect.extent={wrist_watch_canvas,wrist_watch_canvas};
        native_wrist_art_shown_={cluster_ready,cluster_ready,cluster_ready};wrist_watch_submitted_=true;++wrist_layers[0];
        return layer;
    }
    std::optional<XrCompositionLayerQuad> legacy_wrist_layer(unsigned side) {
        // Optional layers must never stall the scene while the compositor is
        // busy. A timeout retains acquisition until a later successful wait.
        if(!release_pending_wrist(side)) {++wrist_timeouts;return {};}
        constexpr XrSpaceLocationFlags valid=XR_SPACE_LOCATION_ORIENTATION_VALID_BIT|XR_SPACE_LOCATION_POSITION_VALID_BIT;
        const auto now=GetTickCount64(),epoch=pose_epoch();
        const auto* primary=&native_wrist_art_[side];
        if(side==1 && !primary->fresh(epoch,now))primary=&native_wrist_art_[2];
        const auto& art=*primary;
        // Health/mana (side 1) on the RIGHT wrist, ammo (side 0) on the LEFT (user request), inner (palm) side.
        const unsigned arm=side;
        if(!views_valid_ || !art.fresh(epoch,now)) return {};
        const auto& l=views_[0].pose;const auto& r=views_[1].pose;
        const TrackedPose head{{(l.position.x+r.position.x)*.5,(l.position.y+r.position.y)*.5,(l.position.z+r.position.z)*.5},
            {l.orientation.x,l.orientation.y,l.orientation.z,l.orientation.w}};
        // Watch on the inner wrist (user request): only while the palm side of that wrist faces the eyes.
        std::optional<TrackedPose> pose;
        if((grip_tracked_hands&(1u<<arm)) && (grip_locations[arm].locationFlags&valid)==valid) {
            const auto& p=grip_locations[arm].pose;
            pose=wrist_hud_pose({{p.position.x,p.position.y,p.position.z},{p.orientation.x,p.orientation.y,p.orientation.z,p.orientation.w}},head,arm?-1:1);
        }
        if(!pose) return {};
        const auto* mana=side==1 && primary==&native_wrist_art_[1] && native_wrist_art_[2].fresh(epoch,now) &&
            native_wrist_art_[2].premultiplied==art.premultiplied?&native_wrist_art_[2]:nullptr;
        const unsigned primary_width=art.crop.right-art.crop.left,primary_height=art.crop.bottom-art.crop.top;
        const unsigned mana_width=mana?mana->crop.right-mana->crop.left:0,mana_height=mana?mana->crop.bottom-mana->crop.top:0;
        // Native pixels remain 1:1 relative to one another. A transparent
        // canvas joins the two isolated crops, without cards or replacement art.
        const unsigned width=primary_width+mana_width,height=std::max(primary_height,mana_height);
        const float scale=std::min(static_cast<float>(settings_.hud_percent())/65.f,100.f/65.f); // the watch stops at the 100% size
        const float pixel_scale=.07f*scale/width; // smaller watch face (was .11 m)
        const float panel_width=pixel_scale*width,panel_height=pixel_scale*height;
        const auto contained=native_panel_fit(views_,*pose,panel_width,panel_height);
        if(!contained) return {};
        auto& chain=wrist_chains_[side];auto& images=wrist_images_[side];
        // Grow in blocks; animated native bounds do not recreate a chain for every one-pixel change, and shrinking can reuse the canvas.
        if(chain && (native_wrist_sizes_[side][0]<width || native_wrist_sizes_[side][1]<height)) wrist_recreate_[side]=true;
        if(wrist_recreate_[side] || !chain) {wrist_want_[side]={(width+63u)&~63u,(height+63u)&~63u};return {};} // prepare_overlays retires/creates it between frames
        const auto art_facts=[](const NativeArtSource& a) {return WristArtFacts{reinterpret_cast<std::uintptr_t>(a.texture.Get()),a.tick,a.owner,a.crop.left,a.crop.top,a.crop.right,a.crop.bottom,a.premultiplied};};
        const auto primary_facts=art_facts(art);const auto mana_facts=mana?art_facts(*mana):WristArtFacts{};
        const auto wrist_kind=side?OverlayKind::wrist_right:OverlayKind::wrist_left;OverlayKey overlay_key;
        if(overlay_needs_image(wrist_kind,chain,wrist_overlay_content(primary_facts,mana?&mana_facts:nullptr,native_wrist_sizes_[side][0],native_wrist_sizes_[side][1]),overlay_refresh_ms,overlay_key)) {
        XrSwapchainImageAcquireInfo acquire{};acquire.type=XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO;uint32_t index{};
        checked(xrAcquireSwapchainImage(chain,&acquire,&index),"Acquire wrist HUD");
        wrist_acquired_[side]=true;
        XrSwapchainImageWaitInfo wait{};wait.type=XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO;wait.timeout=0;
        const auto ready=xrWaitSwapchainImage(chain,&wait);checked(ready,"Wait wrist HUD");
        if(ready==XR_TIMEOUT_EXPIRED) {++wrist_timeouts;return {};}
        XrSwapchainImageReleaseInfo release{};release.type=XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO;
        try {
        constexpr float transparent[4]{};context_->ClearRenderTargetView(wrist_targets_[side].at(index).Get(),transparent);
        context_->CopySubresourceRegion(images.at(index).texture,0,0,(height-primary_height)/2,0,art.texture.Get(),0,&art.crop);
        if(mana)context_->CopySubresourceRegion(images.at(index).texture,0,primary_width,(height-mana_height)/2,0,mana->texture.Get(),0,&mana->crop);
        if(observe_native_wrist_art) observe_native_wrist_art(side,images.at(index).texture,art.owner);
        } catch(...) {
            const auto released=xrReleaseSwapchainImage(chain,&release);
            if(XR_SUCCEEDED(released)) wrist_acquired_[side]=false;
            checked(released,"Release failed wrist draw");throw;
        }
        checked(xrReleaseSwapchainImage(chain,&release),"Release wrist HUD");
        wrist_acquired_[side]=false;
        overlay_rendered(wrist_kind,overlay_key);
        }
        XrCompositionLayerQuad layer{};layer.type=XR_TYPE_COMPOSITION_LAYER_QUAD;layer.space=local_;
        layer.layerFlags=XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
        if(!art.premultiplied) layer.layerFlags|=XR_COMPOSITION_LAYER_UNPREMULTIPLIED_ALPHA_BIT;
        layer.eyeVisibility=XR_EYE_VISIBILITY_BOTH;
        layer.pose.orientation={static_cast<float>(contained->orientation.x),static_cast<float>(contained->orientation.y),static_cast<float>(contained->orientation.z),static_cast<float>(contained->orientation.w)};
        layer.pose.position={static_cast<float>(contained->position.x),static_cast<float>(contained->position.y),static_cast<float>(contained->position.z)};
        // The whole (transparent-padded) canvas is shown; the quad is moved so the content keeps its exact place and size.
        const auto canvas=native_wrist_sizes_[side];
        const auto shift=rotated(normalized(contained->orientation),{(canvas[0]-static_cast<double>(width))*.5*pixel_scale,-(canvas[1]-static_cast<double>(height))*.5*pixel_scale,0});
        layer.pose.position={static_cast<float>(contained->position.x+shift.x),static_cast<float>(contained->position.y+shift.y),static_cast<float>(contained->position.z+shift.z)};
        layer.subImage.swapchain=chain;layer.subImage.imageRect.extent={static_cast<int32_t>(canvas[0]),static_cast<int32_t>(canvas[1])};
        native_wrist_art_shown_[static_cast<unsigned>(primary-native_wrist_art_.data())]=true;
        if(mana)native_wrist_art_shown_[2]=true;
        layer.size={pixel_scale*canvas[0],pixel_scale*canvas[1]};
        return layer;
    }
    void create_wrist_chain(unsigned side,UINT canvas_width,UINT canvas_height) {
        auto& chain=wrist_chains_[side];auto& images=wrist_images_[side];
        {
            XrSwapchainCreateInfo info{};info.type=XR_TYPE_SWAPCHAIN_CREATE_INFO;
            info.usageFlags=XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT|XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
            info.format=format_;info.width=canvas_width;info.height=canvas_height;
            info.sampleCount=1;info.faceCount=1;info.arraySize=1;info.mipCount=1;
            create_overlay_chain(info,chain,"Create wrist HUD");
            auto enumerate=enumerate_images_();uint32_t count{};
            checked(enumerate(chain,0,&count,nullptr),"Count wrist HUD images");
            images.resize(count);for(auto& i:images) i.type=XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR;
            checked(enumerate(chain,count,&count,reinterpret_cast<XrSwapchainImageBaseHeader*>(images.data())),"Read wrist HUD images");
            if(images.empty()) throw std::runtime_error("XR wrist HUD has no images");
            Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);
            D3D11_RENDER_TARGET_VIEW_DESC target{};target.Format=format_;target.ViewDimension=D3D11_RTV_DIMENSION_TEXTURE2D;
            wrist_targets_[side].resize(count);
            for(unsigned i=0;i<count;++i) {
                images[i].texture->GetDesc(&wrist_failure_texture);
                wrist_failure_hresult=device->CreateRenderTargetView(images[i].texture,&target,&wrist_targets_[side][i]);
                if(FAILED(wrist_failure_hresult)) throw std::runtime_error("Create typed native wrist target failed: "+std::to_string(wrist_failure_hresult));
                ++wrist_target_creations;
            }
            native_wrist_sizes_[side]={canvas_width,canvas_height};wrist_want_[side]={};
        }
    }
    template<class F> std::optional<XrCompositionLayerQuad> guarded_wrist(unsigned side,F&& run) {
        try {return run();}
        catch(const XrOperationError& error) {
            // A lost runtime/device is a session failure; optional allocation
            // pressure can drop this layer while the projection keeps running.
            if(error.result!=XR_ERROR_OUT_OF_MEMORY && error.result!=XR_ERROR_LIMIT_REACHED) throw;
            wrist_failure_reason=error.what();
        } catch(const std::exception& error) {wrist_failure_reason=error.what();}
        Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);
        wrist_device_removed=device->GetDeviceRemovedReason();
        if(FAILED(wrist_device_removed)) throw std::runtime_error("Wrist HUD device removed: "+std::to_string(wrist_device_removed));
        if(wrist_acquired_[side]) throw std::runtime_error("Wrist HUD failed while image remained acquired");
        // Destruction also needs the app's submitted GPU work to finish.
        // Poll a retirement fence on a later frame rather than blocking here.
        wrist_recreate_[side]=true;
        wrist_retry_ticks_[side]=GetTickCount64()+500;++wrist_failures;
        if(observe_wrist_failure) observe_wrist_failure(side,wrist_failure_reason.c_str());
        return {};
    }
    std::optional<XrCompositionLayerQuad> optional_wrist_layer(unsigned side) {
        if(!wrist_hud_enabled) return {};
        if(!legacy_wrist_hud && side!=0) return {};
        if(GetTickCount64()<wrist_retry_ticks_[side]) return {};
        return guarded_wrist(side,[&]{return legacy_wrist_hud?legacy_wrist_layer(side):wrist_watch_layer();});
    }
    void prepare_wrist(unsigned side) {
        if(!wrist_hud_enabled) return;
        if(!legacy_wrist_hud && side!=0) return;
        if(GetTickCount64()<wrist_retry_ticks_[side]) return;
        guarded_wrist(side,[&]()->std::optional<XrCompositionLayerQuad> {
            if(wrist_recreate_[side] && !retire_wrist(side)) return {};
            if(!wrist_chains_[side] && wrist_want_[side][0]) create_wrist_chain(side,wrist_want_[side][0],wrist_want_[side][1]);
            return {};
        });
    }
    // Everything that creates or destroys a swapchain after the session starts runs here, outside xrBeginFrame..xrEndFrame:
    // fixed-size panels once, size-dependent panels (world UI, HUD window, wrist) when their size changed or a retirement fence passed.
    // v1693 (headset v1692: SteamVR allows ~16-18 swapchains; 4 generated-frame pools + every overlay did not fit, the weapon wheel's
    // surface was refused and pools gave way for good: holes 17 %): the menu-only surfaces slept (destroyed) in plain gameplay after 3 s
    // unused and were made again, between frames, as soon as a menu showed; a pool asked to give way goes here too (not only while generating).
    // v1784: that 3 s timer was the post-1739 freeze (a wheel open woke all three chains without using them; the first gameplay frame
    // 3 s later destroyed them, ~790 ms of drain-after-destroy). Default: no timer; chains stay live and are only retired ON DEMAND
    // when xrCreateSwapchain returns XR_ERROR_LIMIT_REACHED. build/menu-sleep restores the old timer for A/B / pool modes.
    struct DormantChain {XrSwapchain* chain;const char* name;d2vr::menu_chain::Kind kind;std::uint64_t used{},woke{};bool asleep{};};
    std::array<DormantChain,3> dormant_{{{&settings_chain_,"settings panel",d2vr::menu_chain::Kind::settings},
        {&hint_chain_,"controls card",d2vr::menu_chain::Kind::controls},{&menu_band_chain_,"menu panel surface",d2vr::menu_chain::Kind::menu_band}}};
    bool world_scene_live_{};   // this Present's world_scene, set before prepare_overlays (menu band is drawn only when false)
    std::thread::id present_thread_id_{};bool present_thread_id_set_{};   // v1784: on-demand give-way runs only on the Present thread (menu-chain owner)
    std::uint64_t dormant_sleeps_{},dormant_sleep_failures_{},dormant_sleep_ms_max_{},pool_trims_{};
    std::uint64_t menu_give_ways_{},menu_give_way_failures_{},menu_give_way_retry_failures_{},menu_give_way_ms_max_{};
    d2vr::menu_chain::Need menu_chain_need_() noexcept {
        return {settings_.open(),settings_.gameplay_panel_open(),guide_open_.load(),world_scene_live_,legacy_hold_y_settings,settings_enabled_};
    }
    bool chain_in_flight_(XrSwapchain c) {   // a queued or repeated frame still names it
        std::lock_guard<std::mutex> l(sw_job_mutex_);
        const auto names=[c](const std::vector<SwQItem>& v) {for(const auto& it:v) if(it.kind!=0 && (it.layer.is_cylinder?it.layer.cylinder.subImage.swapchain:it.layer.quad.subImage.swapchain)==c) return true;return false;};
        if(names(sl_last_.items) || names(sl_pending_.items)) return true;for(const auto& g:sl_gen_) if(g.on && names(g.items)) return true;return false;}
    // v1784: retire ONE idle menu-only surface to make room for a create the runtime just refused (-10 LIMIT_REACHED). Only a
    // surface this frame does not need, not in flight, not asleep, not the target chain and not acquired in the last 500 ms.
    bool give_way_idle_menu_chain_(const XrSwapchain& creating,const char* for_name) {
        const auto now=GetTickCount64();
        const auto need=menu_chain_need_();
        for(auto& d:dormant_) {
            if(!*d.chain || d.asleep || d.chain==&creating) continue;
            if(!d2vr::menu_chain::give_way_allowed(d.kind,need,d.chain==&creating,now,d.used,chain_in_flight_(*d.chain),d.asleep)) continue;
            const auto t0=cpu_time_ns();
            try {
                if(d.used) drain_gpu_for_surface();   // never acquired: the runtime never held one of our images on it (v1784: no drain wait)
                destroy_overlay_chain(*d.chain,(std::string("Destroy idle ")+d.name+" (swapchain room)").c_str());
                *d.chain=XR_NULL_HANDLE;d.asleep=true;d.woke=now;++menu_give_ways_;
                if(!gen_stores_on_()) sl_pool_cap_=kChainPools;
                const auto ms=static_cast<double>(cpu_time_ns()-t0)/1e6;if(ms>menu_give_way_ms_max_) menu_give_way_ms_max_=ms;
                try {if(observe_xr_event) observe_xr_event((std::string("swapchain give-way: retired ")+d.name+" for "+for_name).c_str());} catch(...) {}
                return true;
            } catch(...) {++menu_give_way_failures_;return false;}   // drain/destroy failed: leave the handle and state intact
        }
        return false;
    }
    void sleep_menu_chains_(bool menus_idle) {
        const auto now=GetTickCount64();
        const auto need=menu_chain_need_();
        for(auto& d:dormant_) {
            if(d.asleep) {
                if(!d2vr::menu_chain::wake_on_frame(menu_chain_sleep,menus_idle,d.kind,need)) continue;
                d.asleep=false;d.woke=now;
            }
            if(!menu_chain_sleep) continue;   // v1784 default: no pre-emptive timer; on-demand give-way handles a real limit
            if(!*d.chain || !d2vr::menu_chain::timer_sleep_due(menu_chain_sleep,menus_idle,now,d.used,d.woke,chain_in_flight_(*d.chain))) continue;
            const auto t0=cpu_time_ns();
            try {
                drain_gpu_for_surface();
                destroy_overlay_chain(*d.chain,(std::string("Destroy idle ")+d.name).c_str());
                *d.chain=XR_NULL_HANDLE;d.asleep=true;++dormant_sleeps_;   // only after a successful destroy (v1784: a throw leaves it live)
                if(!gen_stores_on_()) sl_pool_cap_=kChainPools;
                const auto ms=static_cast<double>(cpu_time_ns()-t0)/1e6;if(ms>dormant_sleep_ms_max_) dormant_sleep_ms_max_=ms;
            } catch(...) {++dormant_sleep_failures_;}
        }
        if(!gen_stores_on_() && sl_pool_cap_<sl_pools_ && sl_pools_>2) {   // the last pool gives way once idle (the frame thread neither shows nor holds it)
            const int q=sl_pools_-1;bool busy=false;
            {std::lock_guard<std::mutex> l(sw_job_mutex_);busy=sl_mode_ && (sl_gen_[static_cast<std::size_t>(q)].on || sl_last_pool_==q);}
            if(!busy) {auto& c=gen_chains_[q][0];
                if(c) {try {drain_gpu_for_surface();gen_images_[q][0].clear();destroy_overlay_chain(c,"Destroy spacewarp pool (a surface needs it)");} catch(...) {}c=XR_NULL_HANDLE;gen_w_[q][0]=gen_h_[q][0]=0;}
                sl_pools_=q;++pool_trims_;}
        }
    }
    bool asleep_(const XrSwapchain& c) const noexcept {for(const auto& d:dormant_) if(d.chain==&c) return d.asleep;return false;}
    void prepare_overlays(bool menus_idle=false) {
        if(frame_open_) return;
        sleep_menu_chains_(menus_idle);
        ensure_small_chain(pointer_chain_,pointer_images_);for(unsigned h=0;h<2;++h) ensure_small_chain(holster_chain_[h],holster_images_[h],slot_icon::side);if(!asleep_(settings_chain_)) ensure_settings_chain();if(!asleep_(hint_chain_)) ensure_hint_chain();ensure_dot_chain();ensure_vignette_chain();
        try {ensure_slot_icons();} catch(...) {slot_icons_.reset();}   // no icons: no holster hint (never the session)
        ensure_world_ui_chain();ensure_hud_window_chain();if(!asleep_(menu_band_chain_)) ensure_menu_band_chain();ensure_blank_chain();
        for(unsigned side=0;side<2;++side) prepare_wrist(side);
    }
    void ensure_hint_chain() {
        constexpr unsigned width=1920,height=1200;
        if(!hint_chain_) {
            XrSwapchainCreateInfo info{};info.type=XR_TYPE_SWAPCHAIN_CREATE_INFO;
            info.usageFlags=XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT|XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
            info.format=DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;info.width=width;info.height=height;
            info.sampleCount=1;info.faceCount=1;info.arraySize=1;info.mipCount=1;
            create_overlay_chain(info,hint_chain_,"Create controls card");
            auto enumerate=enumerate_images_();uint32_t count{};
            checked(enumerate(hint_chain_,0,&count,nullptr),"Count controls card images");
            hint_images_.resize(count);for(auto& image:hint_images_) image.type=XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR;
            checked(enumerate(hint_chain_,count,&count,reinterpret_cast<XrSwapchainImageBaseHeader*>(hint_images_.data())),"Read controls card images");
            if(hint_images_.empty()) throw std::runtime_error("XR controls card has no images");
            hint_revisions_.assign(count,0);
        }
    }
    // The controls and gestures page: a 1.1 m card 0.85 m in front of the head where it was opened, level, facing the player; it stays
    // in the world while open (look around it, step back to read it whole). Replaces the wrist controls card (its bindings were outdated).
    std::optional<XrCompositionLayerQuad> hint_layer() {
        if(!guide_open_.load() || !views_valid_) return {};
        if(!guide_placed_) {
            const auto& l=views_[0].pose;const auto& r=views_[1].pose;
            guide_pose_=world_ui_front_pose({{(l.position.x+r.position.x)*.5,(l.position.y+r.position.y)*.5-.06,(l.position.z+r.position.z)*.5},
                {l.orientation.x,l.orientation.y,l.orientation.z,l.orientation.w}},.85);guide_placed_=true;
        }
        constexpr unsigned width=1920,height=1200;
        if(!hint_chain_) return {}; // created by prepare_overlays
        // User's illustrated guide: cache by page, playable character and imported-art generation; retain its world pose.
        if(guide_refresh_.exchange(false)) game_art().refresh();
        const auto generation=game_art().generation();const int page=guide_page_.load(),character=game_character.load()==2?1:0;
        if(generation!=guide_art_generation_) {for(auto& pixels:guide_pages_) pixels.clear();guide_art_generation_=generation;hint_page_=-1;}
        const bool settings_tab=imgui_menu_enabled && !guide_from_menu_;auto& pixels=guide_pages_[character*7+page+(settings_tab?3:0)];
        if(pixels.empty()) pixels=controls_guide_image(controls_guide_markdown(),width,height,nullptr,page,character!=0,true,settings_tab); // combined menu: a VR Settings tab first
        if(page+(settings_tab?3:0)!=hint_page_ || character!=hint_character_) {hint_page_=page+(settings_tab?3:0);hint_character_=character;++hint_revision_;}
        OverlayKey overlay_key;
        if(overlay_needs_image(OverlayKind::hint,hint_chain_,hint_revision_,0,overlay_key)) {
        XrSwapchainImageAcquireInfo acquire{};acquire.type=XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO;uint32_t index{};
        checked(xrAcquireSwapchainImage(hint_chain_,&acquire,&index),"Acquire controls card");
        XrSwapchainImageWaitInfo wait{};wait.type=XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO;wait.timeout=1'000'000'000;
        const auto ready=xrWaitSwapchainImage(hint_chain_,&wait);checked(ready,"Wait controls card");
        if(ready==XR_TIMEOUT_EXPIRED) throw std::runtime_error("Controls card wait timed out");
        XrSwapchainImageReleaseInfo release{};release.type=XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO;
        try {
            // A runtime may acquire any image: every image must receive the current page revision.
            if(hint_revisions_.at(index)!=hint_revision_) {
                context_->UpdateSubresource(hint_images_.at(index).texture,0,nullptr,pixels.data(),width*4,0);hint_revisions_[index]=hint_revision_;
            }
        } catch(...) {xrReleaseSwapchainImage(hint_chain_,&release);throw;}
        checked(xrReleaseSwapchainImage(hint_chain_,&release),"Release controls card");
        overlay_rendered(OverlayKind::hint,overlay_key);
        }
        const auto& facing=guide_pose_.orientation;const auto& centre=guide_pose_.position;
        XrCompositionLayerQuad layer{};layer.type=XR_TYPE_COMPOSITION_LAYER_QUAD;layer.space=local_;
        layer.layerFlags=XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;layer.eyeVisibility=XR_EYE_VISIBILITY_BOTH;
        layer.pose.orientation={static_cast<float>(facing.x),static_cast<float>(facing.y),static_cast<float>(facing.z),static_cast<float>(facing.w)};
        layer.pose.position={static_cast<float>(centre.x),static_cast<float>(centre.y),static_cast<float>(centre.z)};
        layer.size={1.1f,.6875f};layer.subImage.swapchain=hint_chain_;layer.subImage.imageRect.extent={static_cast<int32_t>(width),static_cast<int32_t>(height)};
        return layer;
    }
    void ensure_blank_chain() {
        if(blank_chain_) return;
        XrSwapchainCreateInfo info{};info.type=XR_TYPE_SWAPCHAIN_CREATE_INFO;
        info.usageFlags=XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT|XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
        info.format=DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;info.width=info.height=blank_texture_size;
        info.sampleCount=1;info.faceCount=1;info.arraySize=1;info.mipCount=1;
        create_overlay_chain(info,blank_chain_,"Create black fallback quad");
        auto enumerate=enumerate_images_();uint32_t count{};
        checked(enumerate(blank_chain_,0,&count,nullptr),"Count black fallback images");
        blank_images_.resize(count);for(auto& image:blank_images_) image.type=XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR;
        checked(enumerate(blank_chain_,count,&count,reinterpret_cast<XrSwapchainImageBaseHeader*>(blank_images_.data())),"Read black fallback images");
        if(blank_images_.empty()) throw std::runtime_error("XR black fallback has no images");
        blank_filled_.assign(count,false);
    }
    // The black quad's image: every runtime image is filled with opaque black once, then re-released each time (acquire/wait/release is legal in a frame).
    bool blank_ready_() const noexcept {return blank_chain_ && !blank_images_.empty() && context_;}
    std::optional<XrCompositionLayerQuad> black_fallback_layer_() {
        if(!blank_ready_()) return {};
        XrSwapchainImageAcquireInfo acquire{};acquire.type=XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO;uint32_t index{};
        if(XR_FAILED(xrAcquireSwapchainImage(blank_chain_,&acquire,&index)) || index>=blank_images_.size()) return {};
        XrSwapchainImageWaitInfo wait{};wait.type=XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO;wait.timeout=100'000'000;
        XrSwapchainImageReleaseInfo release{};release.type=XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO;
        const auto ready=xrWaitSwapchainImage(blank_chain_,&wait);
        if(XR_FAILED(ready) || ready==XR_TIMEOUT_EXPIRED) {xrReleaseSwapchainImage(blank_chain_,&release);return {};}
        try {
            if(!blank_filled_.at(index)) {
                std::vector<std::uint8_t> opaque(blank_texture_size*blank_texture_size*4,0);for(std::size_t i=3;i<opaque.size();i+=4) opaque[i]=255;
                context_->UpdateSubresource(blank_images_[index].texture,0,nullptr,opaque.data(),blank_texture_size*4,0);blank_filled_[index]=true;
            }
        } catch(...) {xrReleaseSwapchainImage(blank_chain_,&release);return {};}
        if(XR_FAILED(xrReleaseSwapchainImage(blank_chain_,&release))) return {};
        std::optional<XrPosef> head;if(views_valid_) head=views_[0].pose;
        auto quad=make_black_quad(local_,blank_chain_,blank_texture_size,head?&*head:nullptr);
        if(!black_quad_valid(quad,blank_texture_size)) return {};
        return quad;
    }
    void ensure_dot_chain() {
        constexpr unsigned size=64;
        if(!dot_chain_) {
            XrSwapchainCreateInfo info{};info.type=XR_TYPE_SWAPCHAIN_CREATE_INFO;
            info.usageFlags=XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT|XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
            info.format=DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;info.width=info.height=size;
            info.sampleCount=1;info.faceCount=1;info.arraySize=1;info.mipCount=1;
            create_overlay_chain(info,dot_chain_,"Create wheel dot");
            auto enumerate=enumerate_images_();uint32_t count{};
            checked(enumerate(dot_chain_,0,&count,nullptr),"Count wheel dot images");
            dot_images_.resize(count);for(auto& image:dot_images_) image.type=XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR;
            checked(enumerate(dot_chain_,count,&count,reinterpret_cast<XrSwapchainImageBaseHeader*>(dot_images_.data())),"Read wheel dot images");
            if(dot_images_.empty()) throw std::runtime_error("XR wheel dot has no images");
            dot_filled_.assign(count,false);
        }
    }
    // Wheel pointer dot: a ~3 cm quad at the hand-ray hit, facing the head, bright disc with a dark rim.
    std::optional<XrCompositionLayerQuad> dot_layer() {
        if(!wheel_cursor_ || !views_valid_) return {};
        constexpr unsigned size=64;
        if(!dot_chain_) return {}; // created by prepare_overlays
        OverlayKey overlay_key;
        if(overlay_needs_image(OverlayKind::dot,dot_chain_,static_overlay_content(),0,overlay_key)) {
        XrSwapchainImageAcquireInfo acquire{};acquire.type=XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO;uint32_t index{};
        checked(xrAcquireSwapchainImage(dot_chain_,&acquire,&index),"Acquire wheel dot");
        XrSwapchainImageWaitInfo wait{};wait.type=XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO;wait.timeout=1'000'000'000;
        const auto ready=xrWaitSwapchainImage(dot_chain_,&wait);checked(ready,"Wait wheel dot");
        if(ready==XR_TIMEOUT_EXPIRED) throw std::runtime_error("Wheel dot wait timed out");
        XrSwapchainImageReleaseInfo release{};release.type=XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO;
        try {
            if(!dot_filled_.at(index)) { // never changes: fill each runtime image once (straight alpha)
                std::vector<std::uint8_t> px(size*size*4);
                for(unsigned y=0;y<size;++y) for(unsigned x=0;x<size;++x) {
                    const float d=std::hypot(x+.5f-size*.5f,y+.5f-size*.5f)/(size*.5f);
                    const bool core=d<.62f;const float edge=std::clamp((.98f-d)*size*.5f,0.f,1.f);
                    auto* p=&px[(y*size+x)*4];p[0]=p[1]=p[2]=core?255:20;p[3]=static_cast<std::uint8_t>(edge*255);
                }
                context_->UpdateSubresource(dot_images_.at(index).texture,0,nullptr,px.data(),size*4,0);dot_filled_[index]=true;
            }
        } catch(...) {xrReleaseSwapchainImage(dot_chain_,&release);throw;}
        checked(xrReleaseSwapchainImage(dot_chain_,&release),"Release wheel dot");
        overlay_rendered(OverlayKind::dot,overlay_key);
        }
        const auto& h=views_[0].pose.orientation;
        XrCompositionLayerQuad layer{};layer.type=XR_TYPE_COMPOSITION_LAYER_QUAD;layer.space=local_;
        layer.layerFlags=XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT|XR_COMPOSITION_LAYER_UNPREMULTIPLIED_ALPHA_BIT;
        layer.eyeVisibility=XR_EYE_VISIBILITY_BOTH;layer.pose.orientation=h;
        layer.pose.position={static_cast<float>(wheel_cursor_->x),static_cast<float>(wheel_cursor_->y),static_cast<float>(wheel_cursor_->z)};
        layer.size={.03f,.03f};layer.subImage.swapchain=dot_chain_;layer.subImage.imageRect.extent={size,size};
        return layer;
    }
    void ensure_vignette_chain() {
        if((!vignette_enabled && !fade_enabled) || vignette_chain_) return; // the teleport fade rides the same quad
        constexpr unsigned size=vignette_texture_size;
        XrSwapchainCreateInfo info{};info.type=XR_TYPE_SWAPCHAIN_CREATE_INFO;
        info.usageFlags=XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT|XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
        info.format=DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;info.width=info.height=size;
        info.sampleCount=1;info.faceCount=1;info.arraySize=1;info.mipCount=1;
        create_overlay_chain(info,vignette_chain_,"Create comfort vignette");
        auto enumerate=enumerate_images_();uint32_t count{};
        checked(enumerate(vignette_chain_,0,&count,nullptr),"Count comfort vignette images");
        vignette_images_.resize(count);for(auto& image:vignette_images_) image.type=XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR;
        checked(enumerate(vignette_chain_,count,&count,reinterpret_cast<XrSwapchainImageBaseHeader*>(vignette_images_.data())),"Read comfort vignette images");
        if(vignette_images_.empty()) throw std::runtime_error("XR comfort vignette has no images");
        vignette_filled_.assign(count,false);vignette_ring_=vignette_ring_image(size);vignette_baked_.clear();vignette_baked_opacity_=-1;
    }
    // Black ring over everything else, fixed to the head: shown only while the stick is moving or turning the player.
    // With XR_KHR_composition_layer_color_scale_bias the opacity is the layer's alpha scale over a texture that never changes.
    // Without it the opacity is baked into the texture alpha, at most 10 times a second (a cheap alpha ramp, no per-frame work).
    std::optional<XrCompositionLayerQuad> vignette_layer() {
        // Teleport fade (Displace swap, Foresight exit): the same quad, with a solid black texture whose alpha is the fade, 8 m wide so it
        // covers the whole eye FOV; no work while the fade is 0. It wins over the ring while it runs.
        const float fade=fade_enabled?fade_alpha.load(std::memory_order_relaxed):0.f;
        const bool solid=std::isfinite(fade) && fade>=.01f;
        const float wanted=solid?std::min(fade,1.f):vignette_enabled?vignette_opacity.load(std::memory_order_relaxed):0.f;
        if(!vignette_chain_ || !std::isfinite(wanted) || wanted<.01f) return {};
        if(vignette_runtime_off_ || !views_valid_) return {};
        const float opacity=std::min(wanted,1.f);
        constexpr unsigned size=vignette_texture_size;
        if(solid!=vignette_solid_) {vignette_solid_=solid;++vignette_mode_gen_;vignette_filled_.assign(vignette_filled_.size(),false);vignette_baked_.clear();}
        const std::uint8_t* upload=vignette_ring_.data();
        if(solid) {
            vignette_solid_pixels_.assign(static_cast<std::size_t>(size)*size*4,0);
            const auto a=static_cast<std::uint8_t>(std::lround(opacity*255.f));
            for(std::size_t i=3;i<vignette_solid_pixels_.size();i+=4) vignette_solid_pixels_[i]=a;
            upload=vignette_solid_pixels_.data();++vignette_bakes;++fade_layers;
        } else if(!color_scale_supported_) {
            const auto now=GetTickCount64();
            if(vignette_baked_.empty() || (now-vignette_bake_tick_>=50 && std::fabs(opacity-vignette_baked_opacity_)>=1.f/255)) {
                vignette_baked_=vignette_ring_;
                for(std::size_t i=3;i<vignette_baked_.size();i+=4) vignette_baked_[i]=static_cast<std::uint8_t>(std::lround(vignette_ring_[i]*opacity));
                vignette_baked_opacity_=opacity;vignette_bake_tick_=now;++vignette_bakes;
            }
            upload=vignette_baked_.data();
        }
        OverlayKey overlay_key;
        if(overlay_needs_image(OverlayKind::vignette,vignette_chain_,overlay_content({vignette_overlay_content(color_scale_supported_ && !solid,vignette_bakes),vignette_mode_gen_}),0,overlay_key)) {
        XrSwapchainImageAcquireInfo acquire{};acquire.type=XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO;uint32_t index{};
        checked(xrAcquireSwapchainImage(vignette_chain_,&acquire,&index),"Acquire comfort vignette");
        XrSwapchainImageWaitInfo wait{};wait.type=XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO;wait.timeout=1'000'000'000;
        const auto ready=xrWaitSwapchainImage(vignette_chain_,&wait);checked(ready,"Wait comfort vignette");
        if(ready==XR_TIMEOUT_EXPIRED) throw std::runtime_error("Comfort vignette wait timed out");
        XrSwapchainImageReleaseInfo release{};release.type=XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO;
        try {
            if(solid || !color_scale_supported_ || !vignette_filled_.at(index)) { // scaled layer: each runtime image is filled once
                context_->UpdateSubresource(vignette_images_.at(index).texture,0,nullptr,upload,size*4,0);vignette_filled_[index]=!solid;
            }
        } catch(...) {xrReleaseSwapchainImage(vignette_chain_,&release);throw;}
        checked(xrReleaseSwapchainImage(vignette_chain_,&release),"Release comfort vignette");
        overlay_rendered(OverlayKind::vignette,overlay_key);
        }
        const float distance=1.f,extent=solid?8.f:3.f; // 3 m square at 1 m: +-56 degrees; the clear centre (radius .55) is +-39 degrees
        XrCompositionLayerQuad layer{};layer.type=XR_TYPE_COMPOSITION_LAYER_QUAD;
        layer.layerFlags=XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT|XR_COMPOSITION_LAYER_UNPREMULTIPLIED_ALPHA_BIT;layer.eyeVisibility=XR_EYE_VISIBILITY_BOTH;
        {   // LOCAL space like every other quad we submit (SteamVR/wineopenxr rejected the VIEW-space quad with POSE_INVALID):
            // the pose is built each frame from the located head pose
            const auto& h=views_[0].pose.orientation;
            const auto facing=normalized(Quaternion{h.x,h.y,h.z,h.w});
            const auto head=head_pose_now();
            const auto centre=Vec3{head.position.x,head.position.y,head.position.z}+rotated(facing,{0,0,-distance});
            layer.space=local_;
            layer.pose.orientation={static_cast<float>(facing.x),static_cast<float>(facing.y),static_cast<float>(facing.z),static_cast<float>(facing.w)};
            layer.pose.position={static_cast<float>(centre.x),static_cast<float>(centre.y),static_cast<float>(centre.z)};
        }
        if(color_scale_supported_ && !solid) {
            vignette_scale_.next=nullptr;vignette_scale_.colorScale={1.f,1.f,1.f,opacity};vignette_scale_.colorBias={0.f,0.f,0.f,0.f};
            layer.next=&vignette_scale_;
        }
        layer.size={extent,extent};layer.subImage.swapchain=vignette_chain_;layer.subImage.imageRect.extent={static_cast<int32_t>(size),static_cast<int32_t>(size)};
        return layer;
    }
    static void checked(XrResult value,const char* name) {
        if(XR_FAILED(value)) throw XrOperationError(value,name);
    }
    template<class T> T api(const char* name,XrInstance instance) {
        PFN_xrVoidFunction address{};
        checked(get_(instance,name,&address),name);
        if(!address) throw std::runtime_error(std::string("Missing XR function ")+name);
        return reinterpret_cast<T>(address);
    }
    XrPath path(const char* name) {
        XrPath value{};checked(xrStringToPath(instance_,name,&value),name);return value;
    }
    void create_actions() {
        XrActionSetCreateInfo set{};set.type=XR_TYPE_ACTION_SET_CREATE_INFO;
        strcpy_s(set.actionSetName,"game_controls");strcpy_s(set.localizedActionSetName,"Dishonored 2 controls");
        checked(xrCreateActionSet(instance_,&set,&action_set_),"Create game action set");
        hand_paths_={path("/user/hand/left"),path("/user/hand/right")};
        constexpr std::array<const char*,InputCount> names{"grip_pose","aim_pose","stick","trigger","squeeze","first_button","second_button","stick_click","menu"};
        std::vector<XrActionSuggestedBinding> bindings;
        for(UINT index=0;index<InputCount;++index) {
            XrActionCreateInfo action{};action.type=XR_TYPE_ACTION_CREATE_INFO;
            action.actionType=index<=Aim?XR_ACTION_TYPE_POSE_INPUT:index==Stick?XR_ACTION_TYPE_VECTOR2F_INPUT:
                index<=Squeeze?XR_ACTION_TYPE_FLOAT_INPUT:XR_ACTION_TYPE_BOOLEAN_INPUT;
            action.countSubactionPaths=2;action.subactionPaths=hand_paths_.data();
            strcpy_s(action.actionName,names[index]);strcpy_s(action.localizedActionName,names[index]);
            checked(xrCreateAction(action_set_,&action,&actions_[index]),"Create controller action");
            for(UINT side=0;side<2;++side) {
                if(index==Menu && side==1) continue;
                const char* component=index==Grip?"grip/pose":index==Aim?"aim/pose":index==Stick?"thumbstick":
                    index==Trigger?"trigger/value":index==Squeeze?"squeeze/value":index==StickClick?"thumbstick/click":
                    index==Menu?"menu/click":index==FirstButton?(side?"a/click":"x/click"):(side?"b/click":"y/click");
                const auto binding=std::string(side?"/user/hand/right/input/":"/user/hand/left/input/")+component;
                bindings.push_back({actions_[index],path(binding.c_str())});
            }
        }
        {
            XrActionCreateInfo action{};action.type=XR_TYPE_ACTION_CREATE_INFO;action.actionType=XR_ACTION_TYPE_VIBRATION_OUTPUT;
            action.countSubactionPaths=2;action.subactionPaths=hand_paths_.data();
            strcpy_s(action.actionName,"haptic");strcpy_s(action.localizedActionName,"haptic");
            checked(xrCreateAction(action_set_,&action,&haptic_action_),"Create haptic action");
            bindings.push_back({haptic_action_,path("/user/hand/left/output/haptic")});
            bindings.push_back({haptic_action_,path("/user/hand/right/output/haptic")});
        }
        // Touch actions are optional: a failure to create them or bind them never costs an existing control.
        std::vector<XrActionSuggestedBinding> touch_bindings;
        try {
            constexpr std::array<const char*,TouchCount> touch_names{"trigger_touch","thumbstick_touch","first_touch","second_touch","thumbrest_touch"};
            for(UINT index=0;index<TouchCount;++index) {
                XrActionCreateInfo action{};action.type=XR_TYPE_ACTION_CREATE_INFO;action.actionType=XR_ACTION_TYPE_BOOLEAN_INPUT;
                action.countSubactionPaths=2;action.subactionPaths=hand_paths_.data();
                strcpy_s(action.actionName,touch_names[index]);strcpy_s(action.localizedActionName,touch_names[index]);
                checked(xrCreateAction(action_set_,&action,&touch_actions_[index]),"Create touch action");
                for(UINT side=0;side<2;++side) {
                    const char* component=index==TriggerTouch?"trigger/touch":index==ThumbstickTouch?"thumbstick/touch":
                        index==ThumbrestTouch?"thumbrest/touch":index==FirstTouch?(side?"a/touch":"x/touch"):(side?"b/touch":"y/touch");
                    const auto binding=std::string(side?"/user/hand/right/input/":"/user/hand/left/input/")+component;
                    touch_bindings.push_back({touch_actions_[index],path(binding.c_str())});
                }
            }
        } catch(...) {touch_actions_={};touch_bindings.clear();touch_create_failed_=true;}
        // OpenXR keeps only the latest suggestion per profile, so exactly one call may succeed: today's list plus touch first, today's list alone if the runtime refuses.
        XrInteractionProfileSuggestedBinding suggest{};suggest.type=XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING;
        suggest.interactionProfile=path("/interaction_profiles/oculus/touch_controller");
        if(!touch_bindings.empty()) {
            auto combined=bindings;combined.insert(combined.end(),touch_bindings.begin(),touch_bindings.end());
            suggest.countSuggestedBindings=static_cast<uint32_t>(combined.size());suggest.suggestedBindings=combined.data();
            touch_bound_=XR_SUCCEEDED(xrSuggestInteractionProfileBindings(instance_,&suggest));
        }
        if(!touch_bound_) {
            suggest.countSuggestedBindings=static_cast<uint32_t>(bindings.size());suggest.suggestedBindings=bindings.data();
            checked(xrSuggestInteractionProfileBindings(instance_,&suggest),"Bind Quest controls");
        }
        // SteamVR binds a controller only to a profile the app suggested; PSVR2 Sense, Index and WMR-on-SteamVR map to Index or
        // Vive wands, not Touch. Same actions, nearest components; optional, so a refusal never costs the Touch binding.
        auto suggest_extra=[&](const char* profile,auto component_for) noexcept {
            try {
                std::vector<XrActionSuggestedBinding> extra;
                for(UINT index=0;index<InputCount;++index) for(UINT side=0;side<2;++side) {
                    const char* component=component_for(index,side);
                    if(!component) continue;
                    extra.push_back({actions_[index],path((std::string(side?"/user/hand/right/input/":"/user/hand/left/input/")+component).c_str())});
                }
                extra.push_back({haptic_action_,path("/user/hand/left/output/haptic")});
                extra.push_back({haptic_action_,path("/user/hand/right/output/haptic")});
                if(!touch_bindings.empty() && std::string(profile).find("index")!=std::string::npos)
                    for(UINT index=0;index<TouchCount;++index) for(UINT side=0;side<2;++side) {
                        const char* component=index==TriggerTouch?"trigger/touch":index==ThumbstickTouch?"thumbstick/touch":
                            index==FirstTouch?"a/touch":index==SecondTouch?"b/touch":nullptr; // Index has no thumbrest
                        if(component) extra.push_back({touch_actions_[index],path((std::string(side?"/user/hand/right/input/":"/user/hand/left/input/")+component).c_str())});
                    }
                XrInteractionProfileSuggestedBinding other{};other.type=XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING;
                other.interactionProfile=path(profile);other.countSuggestedBindings=static_cast<uint32_t>(extra.size());other.suggestedBindings=extra.data();
                xrSuggestInteractionProfileBindings(instance_,&other);
            } catch(...) {}
        };
        suggest_extra("/interaction_profiles/valve/index_controller",[](UINT index,UINT side)->const char* {
            switch(index) {
                case Grip:return "grip/pose";case Aim:return "aim/pose";case Stick:return "thumbstick";case Trigger:return "trigger/value";
                case Squeeze:return "squeeze/value";case StickClick:return "thumbstick/click";case FirstButton:return "a/click";
                case SecondButton:return side?"b/click":nullptr; // left B is the pause menu: Index has no menu button
                case Menu:return side?nullptr:"b/click";default:return nullptr;
            }
        });
        suggest_extra("/interaction_profiles/htc/vive_controller",[](UINT index,UINT side)->const char* {
            switch(index) {
                case Grip:return "grip/pose";case Aim:return "aim/pose";case Stick:return "trackpad";case Trigger:return "trigger/value";
                case Squeeze:return "squeeze/click";case StickClick:return "trackpad/click";case Menu:return side?nullptr:"menu/click";
                case FirstButton:return side?"menu/click":nullptr;default:return nullptr; // wands have no face buttons
            }
        });
        XrSessionActionSetsAttachInfo attach{};attach.type=XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO;
        attach.countActionSets=1;attach.actionSets=&action_set_;
        checked(xrAttachSessionActionSets(session_,&attach),"Attach game controls");
        for(UINT kind=0;kind<2;++kind) for(UINT side=0;side<2;++side) {
            XrActionSpaceCreateInfo space{};space.type=XR_TYPE_ACTION_SPACE_CREATE_INFO;
            space.action=actions_[kind];space.subactionPath=hand_paths_[side];space.poseInActionSpace.orientation.w=1;
            checked(xrCreateActionSpace(session_,&space,&hand_spaces_[kind][side]),"Create controller space");
        }
    }
    PalmOffset palm_offset_stored(unsigned side) const {
        std::lock_guard<std::mutex> lock(palm_mutex_);
        return palm_.get(side);
    }
    // A confirmed fit is used at once and written by the worker thread from a snapshot (provisionally under Touch while no profile is known).
    // Only the in-memory update runs under palm_mutex_.
    void confirm_palm_offset(unsigned side,const PalmOffset& value) noexcept {
        try {
            std::optional<PalmOffsetStore> snapshot;
            {std::lock_guard<std::mutex> lock(palm_mutex_);if(palm_.confirm(side,value)) snapshot=palm_.store();}
            if(snapshot) PalmSaver::process().submit(std::move(*snapshot));
        } catch(...) {palm_error_.raise(PalmSaver::process().successes());}
    }
    // The runtime reports the bound profile only after the session is focused and it has chosen one; re-ask once a second, never throw.
    void refresh_interaction_profiles() noexcept {
        try {
            const auto now=GetTickCount64();
            if(now<profile_refresh_tick_) return;
            profile_refresh_tick_=now+1000;
            if(!xrGetCurrentInteractionProfile || !xrPathToString) return;
            for(unsigned side=0;side<2;++side) {
                XrInteractionProfileState profile_state{};profile_state.type=XR_TYPE_INTERACTION_PROFILE_STATE;
                if(!XR_SUCCEEDED(xrGetCurrentInteractionProfile(session_,hand_paths_[side],&profile_state)) || profile_state.interactionProfile==XR_NULL_PATH) continue;
                char text[XR_MAX_PATH_LENGTH]{};uint32_t count{};
                if(!XR_SUCCEEDED(xrPathToString(instance_,profile_state.interactionProfile,sizeof(text),&count,text))) continue;
                std::optional<PalmOffsetStore> snapshot;
                {std::lock_guard<std::mutex> lock(palm_mutex_);if(palm_.set_profile(side,text)) snapshot=palm_.store();}
                if(snapshot) PalmSaver::process().submit(std::move(*snapshot)); // a fit deferred until now is keyed under the real profile
            }
        } catch(...) {}
    }
    // 2026-12-08 (headset v1684: the power wheel closed itself; the game saw its held button on 24 of 197 frames, v1659: 1768 of 1768):
    // one Present without input (views or should-render flickering, an inactive action set) released every held button, and a held
    // wheel or a masked button never comes back until release. A transient gap now keeps the last good input for up to 100 ms;
    // a real focus loss or disabled controls clear it at once (Virtual Desktop crashed when we kept syncing out of focus).
    // The kept copy is the raw sample (taken right after a good one, before the Present's own post-processing of controller_input).
    void sample_input() {
        sample_input_raw_();
        const auto now=GetTickCount64();
        if(controller_input.active) {
            input_good_tick_=now;
            input_kept_={controller_input,grip_locations,aim_locations,grip_speeds,grip_velocities,grip_velocity_hands,active_input_hands,grip_tracked_hands,stick_active_hands,grip_pose_tick_};
            return;}
        ++input_skips[6];
        const bool transient=controller_enabled_ && state==XR_SESSION_STATE_FOCUSED;
        if(transient && input_kept_.in.active && input_good_tick_ && now-input_good_tick_<=100) {
            const auto& k=input_kept_;
            controller_input=k.in;grip_locations=k.grip;aim_locations=k.aim;grip_speeds=k.speeds;grip_velocities=k.vel;grip_velocity_hands=k.vel_hands;
            active_input_hands=k.active;grip_tracked_hands=k.tracked;stick_active_hands=k.stick;grip_pose_tick_=k.pose_tick;++input_skips[7];
        }
    }
    std::uint64_t input_good_tick_{};
    void sample_input_raw_() {
        grip_pose_tick_=0;controller_input={};grip_locations={};aim_locations={};grip_speeds={};grip_velocities={};grip_velocity_hands=0;
        action_sync_attempted=false;last_action_sync=XR_SESSION_NOT_FOCUSED;active_input_hands=0;grip_tracked_hands=0;stick_active_hands=0;
        // Input only while FOCUSED: Virtual Desktop's runtime crashed (LibOVRRT null deref) right after
        // the session left focus while we kept syncing actions / locating hands.
        if(!controller_enabled_ || !continuity_.usable() || !views_valid_ || state!=XR_SESSION_STATE_FOCUSED) {   // 2026-12-08 (wheel closed in slot builds): why input was skipped
            const unsigned why=!controller_enabled_?0u:state!=XR_SESSION_STATE_FOCUSED?1u:!views_valid_?2u:!last_should_render?3u:4u;++input_skips[why];if(sl_mode_) ++input_skips[5];
            return;}
        XrActiveActionSet active{action_set_,XR_NULL_PATH};
        XrActionsSyncInfo sync{};sync.type=XR_TYPE_ACTIONS_SYNC_INFO;sync.countActiveActionSets=1;sync.activeActionSets=&active;
        const auto synced=xrSyncActions(session_,&sync);last_action_sync=synced;action_sync_attempted=true;++action_sync_calls;
        checked(synced,"Sync game controls");
        if(synced==XR_SESSION_NOT_FOCUSED) ++action_not_focused;
        if(synced!=XR_SUCCESS) return;
        for(UINT kind=0;kind<2;++kind) for(UINT side=0;side<2;++side) {
            XrActionStateGetInfo get{};get.type=XR_TYPE_ACTION_STATE_GET_INFO;
            get.action=actions_[kind];get.subactionPath=hand_paths_[side];
            XrActionStatePose pose{};pose.type=XR_TYPE_ACTION_STATE_POSE;
            checked(xrGetActionStatePose(session_,&get,&pose),"Read controller pose action");
            auto& location=kind?aim_locations[side]:grip_locations[side];location.type=XR_TYPE_SPACE_LOCATION;
            XrSpaceVelocity velocity{};velocity.type=XR_TYPE_SPACE_VELOCITY;
            if(!kind) location.next=&velocity;
            if(pose.isActive) checked(xrLocateSpace(hand_spaces_[kind][side],local_,locate_display_time_,&location),"Locate game hand");
            location.next=nullptr;
            if(!kind && pose.isActive && (velocity.velocityFlags&XR_SPACE_VELOCITY_LINEAR_VALID_BIT) &&
               std::isfinite(velocity.linearVelocity.x) && std::isfinite(velocity.linearVelocity.y) && std::isfinite(velocity.linearVelocity.z)) {
                const auto speed=std::hypot(velocity.linearVelocity.x,velocity.linearVelocity.y,velocity.linearVelocity.z);
                if(std::isfinite(speed)) {grip_velocities[side]=velocity.linearVelocity;grip_speeds[side]=speed;grip_velocity_hands|=1u<<side;}
            }
        }
        // VALID, not TRACKED: Quest drops the optical TRACKED bits for a moment whenever a controller leaves the
        // cameras' view (low at the hip, at the face, behind the head) while the runtime keeps a valid predicted pose.
        // Requiring TRACKED made the hand vanish and reset the hand's target (blinking prompts).
        constexpr XrSpaceLocationFlags required=XR_SPACE_LOCATION_ORIENTATION_VALID_BIT|XR_SPACE_LOCATION_POSITION_VALID_BIT;
        for(UINT side=0;side<2;++side) if((grip_locations[side].locationFlags&required)==required) grip_tracked_hands|=1u<<side;
        {const auto now=GetTickCount64();  // v1421 status
         for(UINT side=0;side<2;++side) {
             ++grip_samples[side];const auto flags=grip_locations[side].locationFlags;
             if((flags&required)!=required) {
                 ++grip_invalid_samples[side];if(!grip_invalid_since_[side]) grip_invalid_since_[side]=now;
                 grip_invalid_longest_ms[side]=std::max(grip_invalid_longest_ms[side],now-grip_invalid_since_[side]);
             } else {grip_invalid_since_[side]=0;if(!(flags&XR_SPACE_LOCATION_POSITION_TRACKED_BIT)) ++grip_inferred_samples[side];}
         }
         if(grip_tracked_hands) {  // v1423
             if(last_grip_sample_ms_ && now>last_grip_sample_ms_ && now-last_grip_sample_ms_<5000) grip_sample_gap_max_ms=std::max(grip_sample_gap_max_ms,now-last_grip_sample_ms_);
             last_grip_sample_ms_=now;
         }}
        if(grip_tracked_hands)grip_pose_tick_=GetTickCount64();
        refresh_interaction_profiles();
        // Buttons/sticks are independent actions. A missing grip pose must not
        // disable navigation; pose-driven rig work validates tracking separately.
        auto get_info=[&](UINT action,UINT side) {
            XrActionStateGetInfo info{};info.type=XR_TYPE_ACTION_STATE_GET_INFO;
            info.action=actions_[action];info.subactionPath=hand_paths_[side];return info;
        };
        auto scalar=[&](UINT action,UINT side) {
            auto info=get_info(action,side);XrActionStateFloat value{};value.type=XR_TYPE_ACTION_STATE_FLOAT;
            checked(xrGetActionStateFloat(session_,&info,&value),"Read controller scalar");
            if(value.isActive) active_input_hands|=1u<<side;
            return value.isActive?value.currentState:0.f;
        };
        auto button=[&](UINT action,UINT side) {
            auto info=get_info(action,side);XrActionStateBoolean value{};value.type=XR_TYPE_ACTION_STATE_BOOLEAN;
            checked(xrGetActionStateBoolean(session_,&info,&value),"Read controller button");
            if(value.isActive) active_input_hands|=1u<<side;
            return value.isActive && value.currentState;
        };
        for(UINT side=0;side<2;++side) {
            auto info=get_info(Stick,side);XrActionStateVector2f value{};value.type=XR_TYPE_ACTION_STATE_VECTOR2F;
            checked(xrGetActionStateVector2f(session_,&info,&value),"Read controller stick");
            if(value.isActive) {
                stick_active_hands|=1u<<side;
                active_input_hands|=1u<<side;
                if(side) {controller_input.turn_x=value.currentState.x;controller_input.turn_y=value.currentState.y;}
                else {controller_input.move_x=value.currentState.x;controller_input.move_y=value.currentState.y;}
            }
        }
        controller_input.left_trigger=scalar(Trigger,0);controller_input.right_trigger=scalar(Trigger,1);
        controller_input.left_grip=scalar(Squeeze,0);controller_input.right_grip=scalar(Squeeze,1);
        controller_input.x=button(FirstButton,0);controller_input.a=button(FirstButton,1);
        controller_input.y=button(SecondButton,0);controller_input.b=button(SecondButton,1);
        controller_input.left_click=button(StickClick,0);controller_input.right_click=button(StickClick,1);
        controller_input.menu=button(Menu,0);controller_input.active=active_input_hands!=0;
        {   // Touch never marks a hand active and never throws: an absent, inactive or failing action reads false.
            auto touch=[&](UINT action,UINT side) {
                if(!touch_actions_[action]) return false;
                XrActionStateGetInfo info{};info.type=XR_TYPE_ACTION_STATE_GET_INFO;info.action=touch_actions_[action];info.subactionPath=hand_paths_[side];
                XrActionStateBoolean value{};value.type=XR_TYPE_ACTION_STATE_BOOLEAN;
                return XR_SUCCEEDED(xrGetActionStateBoolean(session_,&info,&value)) && value.isActive && value.currentState;
            };
            controller_input.left_trigger_touch=touch(TriggerTouch,0);controller_input.right_trigger_touch=touch(TriggerTouch,1);
            controller_input.left_thumb_touch=touch(ThumbstickTouch,0)||touch(FirstTouch,0)||touch(SecondTouch,0)||touch(ThumbrestTouch,0);
            controller_input.right_thumb_touch=touch(ThumbstickTouch,1)||touch(FirstTouch,1)||touch(SecondTouch,1)||touch(ThumbrestTouch,1);
            controller_input.touch_bound=touch_bound_;
        }
        if(controller_input.active) ++controller_samples;
    }
public:
    struct TouchStatus {bool bound;bool create_failed;};
    TouchStatus touch_status() const noexcept {return {touch_bound_,touch_create_failed_};}
    // Development harness aims a simulated controller through the real panel
    // geometry. The resulting pose still uses normal XR ray/click processing.
    TrackedPose simulated_native_menu_ray(double u,double v) {
        const auto& panel=native_menu_pose();const auto view=menu_view();
        auto ray=menu_pointer_pose(panel,{u,std::clamp((v-view.v0)/view.vspan,0.,1.)},view.width,view.height);
        ray.position=ray.position+rotated(panel.orientation,{0,0,.4});return ray;
    }
    // CPU spans include driver blocking; they are not GPU execution timings.
    static std::int64_t cpu_time_ns() noexcept {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    struct FrameTiming {
        bool waited{};
        std::int64_t start_ns{},end_ns{},wait_ns{},begin_ns{},locate_input_ns{},transfer_ns{},submit_ns{};
        XrTime display_time{};
        XrDuration display_period{};
        std::array<XrTime,2> rendered_display_times{};
        std::array<std::int64_t,2> rendered_locate_cpu_times{};
    } timing;
    using TransferObserver=void (*)(UINT,ID3D11Texture2D*,ID3D11Texture2D*,const XrCompositionLayerProjectionView&,bool,bool,ID3D11Texture2D*);
    TransferObserver observe_transfer{}; // base eye copy before reticle/native-art composition; not final submitted pixels
    // v798 diagnostic: each layered stale-eye warp, with what it read (kept image and depth, layers, cameras) and the fresh eye's image.
    using StaleWarpObserver=void (*)(UINT,ID3D11Texture2D*,ID3D11Texture2D*,ID3D11Texture2D*,const StaleDepth&,const StaleDepth&,const StaleLayers&);
    StaleWarpObserver observe_stale_warp{};
    std::array<double,2> stale_camera_motion(UINT eye) const noexcept {return eye<2?stale_camera_motion_[eye]:std::array<double,2>{};} // v1177
    void (*observe_fresh_eye)(UINT eye,ID3D11Texture2D* image,std::uint64_t frame){}; // v802 diagnostic: each fresh eye image as it is kept
    using NoteCompositionObserver=void (*)(unsigned,ID3D11Texture2D*,const XrCompositionLayerProjectionView&,const NotePanelReceipt&);
    NoteCompositionObserver observe_note_composition{};
    void (*observe_final_eye)(unsigned eye,ID3D11Texture2D* texture){}; // v700 diagnostics (build/final-eye-capture): the eye image with every native widget drawn
    // Read only from observe_transfer on the presenting thread. Pointer
    // inequality alone cannot distinguish SMAA from CAS or a kept eye.
    EyeTransferProcessing transfer_processing(UINT eye) const noexcept {return eye<2?transfer_processing_[eye]:EyeTransferProcessing{};}
    using SettingsObserver=void (*)(ID3D11Texture2D*,const unsigned char*,std::size_t);
    SettingsObserver observe_settings{};
    using SettingsCompositionObserver=void (*)(ID3D11Texture2D*,ID3D11Texture2D*,const SettingsMenuLayout::Rect&);
    SettingsCompositionObserver observe_settings_composition{};
    // Short controller vibration; ignored when unfocused or unsupported.
    // v1421: queued; present() applies it after the spacewarp submit thread's frame (no runtime call beside the thread's frame calls)
    void pulse(unsigned side,float amplitude,float seconds) noexcept {
        if(side>1) return;
        amplitude*=.7f; // v1660 (user: "vibration about 30% less, it's quite high now"): every mod pulse
        try {std::lock_guard<std::mutex> l(pulse_mutex_);auto& p=pending_pulses_[side];
             if(!p.on || amplitude>p.amplitude) {p.amplitude=amplitude;p.seconds=seconds;}p.on=true;} catch(...) {}
    }
    void flush_pulses_() noexcept {
        std::array<PendingPulse,2> due{};
        try {std::lock_guard<std::mutex> l(pulse_mutex_);due=pending_pulses_;pending_pulses_={};} catch(...) {return;}
        for(unsigned side=0;side<2;++side) if(due[side].on) apply_pulse_(side,due[side].amplitude,due[side].seconds);
    }
    void apply_pulse_(unsigned side,float amplitude,float seconds) noexcept {
        // Only a currently tracked controller: VD's runtime crashed (null+8 in LibOVRRT) three times
        // on the render thread; vibrating an asleep/untracked controller is the suspected trigger.
        if(!haptic_action_ || side>1 || state!=XR_SESSION_STATE_FOCUSED || !running_ || !(grip_tracked_hands&(1u<<side))) return;
        XrHapticVibration vibration{};vibration.type=XR_TYPE_HAPTIC_VIBRATION;vibration.amplitude=amplitude;
        vibration.duration=static_cast<XrDuration>(seconds*1e9);vibration.frequency=XR_FREQUENCY_UNSPECIFIED;
        XrHapticActionInfo info{};info.type=XR_TYPE_HAPTIC_ACTION_INFO;info.action=haptic_action_;info.subactionPath=hand_paths_[side];
        xrApplyHapticFeedback(session_,&info,reinterpret_cast<const XrHapticBaseHeader*>(&vibration));
    }
    bool edge_antialiasing_enabled() const noexcept {return antialiasing_enabled_;}
    UINT64 hint_layers{};
    // Comfort vignette: the opacity (0..1) is set by the render thread each frame; knob `no-comfort-vignette` clears the enable flag
    // before the session starts, so no chain, space or extension is ever made.
    // Teleport fade: alpha (0..1) set by the render thread each frame; `fade_enabled` is class-wide like vignette_enabled (build/no-teleport-fade)
    std::atomic<float> fade_alpha{0};static inline bool fade_enabled=false;UINT64 fade_layers{};
    std::atomic<float> vignette_opacity{0};static inline bool vignette_enabled=true,vignette_color_scale_requested=false; UINT64 vignette_layers{},vignette_bakes{}; // vignette_enabled is class-wide: set before the first GameXr exists (the instance extensions and VIEW space follow it)
    bool vignette_color_scale() const noexcept {return color_scale_supported_;}
    std::array<UINT64,4> layer_pose_repaired{},layer_pose_dropped{};UINT64 layer_pose_no_submit{};
    std::string layer_pose_last; // kind and raw pose of the most recent offending layer
    UINT64 end_frame_rejections{};unsigned end_frame_rejected_run_{};std::uint64_t end_frame_rejected_since_{};
    void (*observe_frame_rejection)(const char*){}; // rejected frames dropped as one frame
    bool legacy_frame_rejection{}; // knob build/legacy-xr-recovery: only layer errors drop a frame, a run of 30 recovers (pre-v1393)
    UINT64 subrect_layers{}; // quad/cylinder layers submitted with a rect smaller than their swapchain; must stay 0
    UINT64 swapchain_creates_in_frame{}; // xrCreateSwapchain/xrDestroySwapchain between xrBeginFrame and xrEndFrame; must stay 0
    // Frames that would have gone out with zero layers while the session shows frames (xr_frame_hardening.hpp), and what was sent instead.
    UINT64 empty_frames_seen{},empty_fallback_projection{},empty_fallback_black{},empty_fallback_none{};
    std::array<UINT64,static_cast<unsigned>(EmptyFrameReason::count)> empty_frames_by_reason{};
    UINT64 chain_create_events{},chain_destroy_events{};
    inline static bool menu_chain_sleep=false;   // v1784 build/menu-sleep: the old v1693 3 s timer (A/B / pool modes only; default off)
    // Always-on, lightweight menu-chain ledger (the old menu_sleeps only lived in slot_json_): default timer state, wake/sleep,
    // on-demand give-way counts and timings, live chains and pool/store state. Read by dxgi_probe's status JSON.
    std::string menu_chains_json_() {
        const auto now=GetTickCount64();
        const auto age=[&](const DormantChain& d)->long long {return !d.used?-1:(now>=d.used?static_cast<long long>(now-d.used):-1);};
        std::ostringstream o;o<<"{\"timer_sleep\":"<<(menu_chain_sleep?1:0)<<",\"build_knob\":\"build/menu-sleep\""
         <<",\"sleeps\":"<<dormant_sleeps_<<",\"sleep_failures\":"<<dormant_sleep_failures_<<",\"sleep_ms_max\":"<<dormant_sleep_ms_max_
         <<",\"give_ways\":"<<menu_give_ways_<<",\"give_way_failures\":"<<menu_give_way_failures_<<",\"give_way_retry_failures\":"<<menu_give_way_retry_failures_<<",\"give_way_ms_max\":"<<menu_give_way_ms_max_
         <<",\"asleep\":["<<(dormant_[0].asleep?1:0)<<','<<(dormant_[1].asleep?1:0)<<','<<(dormant_[2].asleep?1:0)<<']'
         <<",\"used_age_ms\":["<<age(dormant_[0])<<','<<age(dormant_[1])<<','<<age(dormant_[2])<<']'
         <<",\"overlay_chains\":"<<chain_sizes_.size()<<",\"eye_chains\":2,\"total_chains\":"<<(chain_sizes_.size()+2)
         <<",\"gen_stores\":"<<(gen_stores_on_()?1:0)<<",\"pools\":"<<sl_pools_<<",\"pool_cap\":"<<sl_pool_cap_<<",\"pool_trims\":"<<pool_trims_<<"}";
        return o.str();
    }
    void (*observe_xr_event)(const char*){}; // timestamped swapchain / empty-frame lines for xr-recoveries.log (already rate limited here)
    std::array<UINT64,2> wrist_layers{};
    UINT64 wrist_failures{},wrist_timeouts{},wrist_target_creations{},wrist_retirement_waits{};
    HRESULT wrist_failure_hresult{S_OK},wrist_device_removed{S_OK};
    D3D11_TEXTURE2D_DESC wrist_failure_texture{};
    std::string wrist_failure_reason;
    void (*observe_wrist_failure)(unsigned,const char*){};
    void (*observe_wrist)(unsigned,const std::uint8_t*,std::size_t,const WristHudSnapshot&){};
    void wrist_hud(WristHudSnapshot data) {wrist_data_=data;}
    // v1013/v1015 knobs (set before the first frame): the watch is on by default, build/no-wrist-hud turns it off,
    // build/legacy-wrist-hud restores the pre-v1013 two-wrist inner-side layout, build/wrist-hud-size is 4..15 cm.
    // build/wrist-hud-backdrop opts into a dark card behind the game cluster for readability A/B; it is off by default.
    bool wrist_hud_enabled=true,legacy_wrist_hud=false,wrist_haptic_enabled=true,wrist_hud_backdrop=false;
    double wrist_hud_size_cm=8.5;
    bool wrist_watch_wanted() const noexcept {return wrist_hud_enabled && !legacy_wrist_hud && running_ && state==XR_SESSION_STATE_FOCUSED;}
    double wrist_watch_opacity() const noexcept {return wrist_watch_alpha_;}
    bool wrist_watch_shown() const noexcept {return wrist_watch_state_.shown();}
    bool wrist_watch_cluster_ready() const noexcept {return wrist_watch_cluster_.fresh(pose_epoch(),GetTickCount64());}
    DXGI_FORMAT wrist_watch_target_format() const noexcept {return wrist_watch_face_format();}
    UINT64 wrist_watch_composite_rejects() const noexcept {return wrist_watch_blit_rejects_;}
    UINT64 wrist_watch_cluster_rejects() const noexcept {return wrist_watch_cluster_rejects_;}
    UINT64 wrist_watch_draws() const noexcept {return wrist_watch_draws_;}
    UINT64 wrist_watch_cluster_updates() const noexcept {return wrist_watch_cluster_updates_;}
    void (*observe_native_wrist_art)(unsigned,ID3D11Texture2D*,std::uintptr_t){};
    UINT64 native_object_art_draws{};
    // v715: per object-art slot, eye draws / fresh art with no rect (off view or behind) / fresh art skipped (lock unresolved); last rect.
    std::array<UINT64,33> native_object_art_slot_draws{},native_object_art_slot_norect{},native_object_art_slot_unlocked{};std::array<std::array<float,4>,33> native_object_art_slot_rect{};
    // v685: eye art is decoration. A failed draw is recorded and its art dropped; it never reaches the
    // render callback's session recovery (that ended VR three times in the v684 session).
    UINT64 native_eye_art_failures{},native_eye_art_rejects{},native_note_eye_art_failures{};
    UINT64 world_ui_keyed{},world_ui_key_failures{}; // v721 dialogue choice art keyed / fell back to a plain copy
    bool native_eye_art_disabled_{},native_note_art_disabled_{};
    HRESULT native_eye_art_last_hr{S_OK};DXGI_FORMAT native_eye_art_eye_view{},native_eye_art_art_view{};
    std::string native_eye_art_last_call;
    void (*observe_eye_art_failure)(const char*){};
    void note_eye_art_fault(const NativeEyeArtResult& result,const char* who) noexcept {
        if(result.rejected) {++native_eye_art_rejects;return;}
        ++native_eye_art_failures;native_eye_art_last_hr=result.hr;
        native_eye_art_last_call=result.call?result.call:"draw";
        native_eye_art_eye_view=result.eye_view;native_eye_art_art_view=result.art_view;
        if(native_eye_art_failures!=1 || !observe_eye_art_failure) return;
        char text[240];
        std::snprintf(text,sizeof(text),"Eye art draw failed (%s hr=0x%08lx eye=%u art=%u); the overlay is dropped and VR keeps presenting",
            who,static_cast<unsigned long>(result.hr),static_cast<unsigned>(result.eye_view),static_cast<unsigned>(result.art_view));
        observe_eye_art_failure(text);
    }
    bool ensure_native_eye_art() noexcept {
        if(native_eye_art_disabled_) return false;
        if(native_eye_art_) return true;
        try {
            Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);
            if(!device) throw std::runtime_error("Missing native eye artwork device");
            native_eye_art_=std::make_unique<NativeEyeArt>(device.Get());
            return true;
        } catch(const std::exception& error) {
            native_eye_art_disabled_=true;native_eye_art_last_call="NativeEyeArt";
            if(observe_eye_art_failure) {
                const std::string text=std::string("Eye art unavailable (")+error.what()+"); VR keeps presenting";
                observe_eye_art_failure(text.c_str());
            }
            return false;
        }
    }
    bool native_art_presented(unsigned slot,bool wrist) const noexcept {
        return last_layer_submitted && (wrist?(slot<native_wrist_art_shown_.size() && native_wrist_art_shown_[slot]):
            (slot<native_object_art_masks_.size() && native_object_art_masks_[slot]==3));
    }
    bool native_art_in_eye(unsigned eye) const noexcept {
        if(eye>=2)return false;
        for(auto mask:native_object_art_masks_)if(mask&(1u<<eye))return true;
        return false;
    }
    // Producer contract: only isolated native art, exact child owner and fresh
    // capture may be published. A stale/replaced owner produces no replica.
    bool native_art_source(unsigned slot,bool wrist,ID3D11Texture2D* texture,D3D11_BOX crop,
        std::uintptr_t owner,UINT64 epoch,UINT64 tick,Vec3 point={},double width=.18,bool premultiplied=true) {
        if((wrist && slot>=native_wrist_art_.size()) || (!wrist && slot>=native_object_art_.size()))return false;
        auto& source=wrist?native_wrist_art_[slot]:native_object_art_[slot];
        if(!texture){source={};return true;}
        D3D11_TEXTURE2D_DESC desc{};texture->GetDesc(&desc);Microsoft::WRL::ComPtr<ID3D11Device> device,actual;
        context_->GetDevice(&device);texture->GetDevice(&actual);
        if(!owner || device.Get()!=actual.Get() || desc.SampleDesc.Count!=1 || desc.ArraySize!=1 || desc.MipLevels!=1 ||
           (desc.Format!=DXGI_FORMAT_R8G8B8A8_TYPELESS && desc.Format!=DXGI_FORMAT_R8G8B8A8_UNORM && desc.Format!=DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) ||
           crop.left>=crop.right || crop.top>=crop.bottom || crop.right>desc.Width || crop.bottom>desc.Height || crop.front || crop.back!=1 ||
           (!wrist && (!finite(point) || !std::isfinite(width) || width<=0 || width>64))) {source={};return false;}
        source={texture,crop,point,width,epoch,tick,owner,premultiplied};return true;
    }
    // v710: pin an object-art slot published this frame to the head (offset in head space, metres: x right, y up, -z ahead).
    void native_art_lock(unsigned slot,Vec3 offset) noexcept {
        if(slot<native_object_art_.size() && finite(offset)) {native_object_art_[slot].locked=true;native_object_art_[slot].lock_offset=offset;}
    }
    // Publication is authorized by ranged_aim_gate.reticle. Native HUD clipping
    // cannot authorize visibility of a reticle drawn across the full eye FOV.
    UINT64 eye_reticle_draws{},crosshair_art_draws{};
    // v688: the game's own crosshair element (captured live, every frame) replaces the static dot at the same reticle point.
    // anchor: the element's origin inside crop (source pixels); scale: eye pixels per source pixel.
    void crosshair_art(ID3D11Texture2D* texture,D3D11_BOX crop,float anchor_x,float anchor_y,float source_width,UINT64 epoch,UINT64 tick) noexcept {
        crosshair_art_={};
        if(!texture || !(source_width>0.f) || !std::isfinite(anchor_x) || !std::isfinite(anchor_y))return;
        crosshair_art_={texture,crop,anchor_x,anchor_y,static_cast<float>(width_)/source_width,epoch,tick};
    }
    bool eye_reticle_available() const noexcept {return !eye_reticle_failed_;}
    void eye_reticle(unsigned eye,EyeReticle value) noexcept {eye_reticles_.publish(eye,value);}
    void clear_eye_reticles() noexcept {eye_reticles_.clear();for(auto& c:copy_reticles_) c.clear();}
    void copy_reticle(unsigned hand,unsigned eye,EyeReticle value) noexcept {if(hand<2) copy_reticles_[hand].publish(eye,value);}
    UINT64 copy_reticle_draws{};
    std::array<std::optional<Vec3>,2> interaction_targets;
    void interaction_target(int side,std::optional<Vec3> point) noexcept {if(side==0 || side==1) interaction_targets[static_cast<unsigned>(side)]=point;}
    MirrorMode mirror_mode() const noexcept {return settings_.mirror();}
    double sharpness() const noexcept {return settings_.sharpness();}
    UINT64 mirrored_frames{};
    UINT64 antialiased_eyes() const noexcept {return antialiasing_?antialiasing_->eye_passes:0;}
    bool settings_open() const noexcept {return settings_.open();}
    // The controls page: the right temple squeeze and the VR Settings "Controls & gestures" row toggle it; it opens in front of the head.
    // Combined VR menu (imgui_menu_enabled): right temple + grip (and the Y hold) open page 1, VR Settings (the ImGui panel); the
    // right stick pages on to the guide's Body / Controllers / Gestures and back. The same gesture closes it from any page.
    // The guide opened from the pause menu's "Controls & gestures" row (from_menu) stays the stand-alone guide.
    std::atomic<bool> combined_open_pending_{false},combined_close_pending_{false};bool combined_guide_{};
    void toggle_guide(bool from_menu=false) noexcept {
        if(imgui_menu_enabled && !from_menu) {
            if(guide_open_.load() || settings_.gameplay_panel_open()) {guide_open_=false;combined_guide_=false;combined_close_pending_=true;}
            else combined_open_pending_=true;
            guide_navigation_.claim();return;
        }
        guide_placed_=false;guide_open_=!guide_open_.load();guide_from_menu_=from_menu && guide_open_.load();combined_guide_=false;
        if(guide_open_) {guide_page_=0;guide_refresh_=true;guide_navigation_.claim();}}
    std::atomic<std::uint64_t> combined_to_guide{0},combined_to_settings{0},combined_page_steps{0};std::atomic<int> combined_max_page{0};
    int guide_page() const noexcept {return guide_page_.load();}
    bool combined_settings_page_() const noexcept {return imgui_menu_enabled && settings_.gameplay_panel_open() && !guide_open_.load();}
    void guide_page_delta(int delta) noexcept {
        if(!delta) return;
        if(combined_settings_page_()) { // page 1 -> the guide's first page
            if(delta>0) {settings_.suspend();guide_placed_=false;guide_open_=true;guide_from_menu_=false;combined_guide_=true;guide_page_=0;guide_refresh_=true;++combined_to_guide;if(combined_max_page.load()<2) combined_max_page=2;}
            return;
        }
        if(!guide_open_) return;
        if(combined_guide_ && guide_page_.load()==0 && delta<0) {guide_open_=false;combined_guide_=false;combined_open_pending_=true;++combined_to_settings;return;} // back to page 1
        guide_page_=guide_page_step(guide_page_.load(),delta);guide_refresh_=true;++combined_page_steps;
        if(combined_guide_ && guide_page_.load()+2>combined_max_page.load()) combined_max_page=guide_page_.load()+2;
    }
    bool guide_open() const noexcept {return guide_open_.load();}
    bool guide_stick_blocked() const noexcept {return guide_open() || guide_navigation_.blocked();}
    std::atomic<bool> settings_requested{false}; // native menu "VR Settings" item (native_menu_entry.hpp)
    // Hold left Y in gameplay opens native Pause; a fresh hold in Pause opens settings. The game thread sets y_hold_blocked while a Talk prompt is
    // offered to Y or the wheel owns it; build/no-hold-y-menu clears y_hold_enabled.
    std::atomic<bool> y_hold_blocked{false};
    // Asked on the fire frame of a gameplay hold: does a Talk offer or the wheel own Y right now (this frame, not the last controls pass)?
    std::atomic<bool (*)()> y_hold_owned_now{nullptr};
    bool y_hold_enabled=true,legacy_hold_y_settings=false;
    std::atomic<UINT64> y_hold_fires{0},y_hold_blocked_presses{0},y_hold_last_ms{0},old_panel_blocked{0};   // old_panel_blocked (v1073): drawn-panel opens closed before drawing
    void avatar_measurements(NativeAvatarMeasurements value) {
        avatar_measurements_=value;
        // Keep the player's body across reloads/avatar/reference changes: refit without a new pose.
        if(avatar_calibration_.restore(reference_epoch(),value)) settings_.calibration_status(avatar_calibration_.state());
    }
    void avatar_runtime_status(AvatarFitRuntimeStatus status) {settings_.calibration_runtime(status);}
    AvatarFitRuntimeStatus avatar_runtime_status() const {return settings_.calibration_runtime();}
    UINT64 grip_pose_tick() const {return grip_pose_tick_;}
    // The interaction profile bound to a hand, or the one this mod suggests while the runtime has not said (Plan Spec deviation 7).
    std::string interaction_profile(unsigned side) const {
        std::lock_guard<std::mutex> lock(palm_mutex_);
        return palm_.profile(side);
    }
    // XR thread only (the thread that owns settings_): hand the current preview to the other threads.
    void publish_palm_preview() noexcept {try {palm_preview_.publish({settings_.palm_preview(0),settings_.palm_preview(1)});} catch(...) {}}
    // The grip-to-palm offset the hand uses now: the preview while the hand-fit page is open, else the saved value for this side and
    // profile, else the default (C6, C12). saved: the value came from the file or from a confirmed fit.
    PalmOffset palm_offset(unsigned side,bool* saved=nullptr) const {
        std::lock_guard<std::mutex> lock(palm_mutex_);
        side&=1u;
        bool stored_saved{};const auto stored=palm_.get(side,&stored_saved);
        if(saved) *saved=stored_saved;
        if(const auto preview=palm_preview_.get(side)) return *preview;
        return stored;
    }
    // Status JSON fragment: "palm_offset":{...} (no leading comma).
    std::string palm_offset_status() const {
        std::ostringstream o;bool error;
        error=palm_error_.active(PalmSaver::process().successes())||PalmSaver::process().error();
        o<<"\"palm_offset\":{\"source\":[";
        for(unsigned side=0;side<2;++side) {bool saved{};palm_offset(side,&saved);o<<(side?",":"")<<(saved?"\"saved\"":"\"default\"");}
        o<<"],\"profile\":[";
        for(unsigned side=0;side<2;++side) o<<(side?",":"")<<'"'<<interaction_profile(side)<<'"';
        o<<"],\"error\":"<<(error?"true":"false")<<'}';
        return o.str();
    }
    std::optional<double> calibration_floor_y() const {return calibration_floor_y_;}
    AvatarCalibrationState avatar_calibration_state() const {return avatar_calibration_.state();}
    void suspend_avatar() {
        avatar_measurements_.reset();
        if(avatar_calibration_.result(reference_epoch()))settings_.calibration_runtime(AvatarFitRuntimeStatus::verifying);
        settings_.calibration_status(avatar_calibration_.synchronize(reference_epoch(),false));
    }
    void reset_avatar() {avatar_measurements_.reset();avatar_calibration_.invalidate_rig();settings_.calibration_status(avatar_calibration_.state());}
    // Called only for a confirmed native owner/resource identity replacement.
    // Accepted compatible reuse is independently reapplied by the native fit lane.
    void avatar_identity_changed() {
        avatar_measurements_.reset();avatar_calibration_.invalidate_rig();
        settings_.calibration_status(avatar_calibration_.state());settings_.calibration_identity_changed();
    }
    std::optional<AvatarCalibrationResult> avatar_calibration() const {return avatar_calibration_.result(reference_epoch());}
    void reject_avatar_dimensions() {avatar_calibration_.reject_dimensions();settings_.calibration_status(avatar_calibration_.state());}
    UINT64 settings_layers{},settings_world_layers{};
    UINT64 world_ui_layers{};
    std::array<UINT64,3> world_ui_layers_by_kind{};
    bool last_world_ui_layer{};
    void request_resolution(double multiplier) noexcept {resolution_change_=multiplier;}  // dev command `resolution <m>` (sim repro)
    std::optional<double> take_resolution_request() noexcept {const auto request=resolution_change_;resolution_change_.reset();return request;}
    std::optional<int> take_hud_request() noexcept {const auto request=hud_change_;hud_change_.reset();return request;}
    bool crosshair_visible() const noexcept {return settings_.crosshair();}
    VrPreferences preferences() const {return settings_.preferences();}
    bool scripted_recenter() const noexcept {return settings_.scripted_recenter();}
    CutsceneMode cutscene_mode() const noexcept {return settings_.cutscene_mode();}
    // The player's own Upscaler scale (percent) for the selected upscaler mode; 0 = that mode's preset.
    int upscale_custom_percent() const noexcept {return settings_.upscale_custom_percent();}
    void dlss_quality_percent(int percent) noexcept {settings_.dlss_quality_percent(percent);}
    // v609 first-start AA: the decided mode (none = keep the saved one) goes out as a temporal request, the marker is set and the file is written once.
    void adopt_first_start_aa(std::optional<int> mode) {
        if(mode) {settings_.set_temporal_aa(*mode);temporal_change_=settings_.temporal_aa();} else settings_.mark_aa_chosen();
        persist_preferences();
    }
    void(*log_note)(const char*) noexcept=nullptr; // the host's recoverable-fault log, set from Present
    // Writes the saved settings; false when there is no file or the save failed (logged), so callers can keep legacy knobs until it works.
    bool persist_preferences() {
        if(preferences_file_.empty()) return false;
        try {save_preferences(preferences_file_,settings_.preferences());return true;}
        catch(const std::exception&) {if(log_note) log_note("v609 first-start save failed: the settings stay unsaved and the next start decides again");return false;}
    }
    std::optional<int> take_temporal_request() noexcept {const auto request=temporal_change_;temporal_change_.reset();return request;}
    std::optional<TurnControl::Config> take_turning_request() noexcept {const auto request=turning_change_;turning_change_.reset();return request;}
    void resolution_status(double effective) noexcept {effective_scale_=effective;}
    UINT64 submitted{},dropped{},menu_layers{};
    UINT64 controller_samples{};
    UINT64 authored_camera_layers{};
    bool last_should_render{},last_views_valid{},last_tracked_pair{};
    // G2 cutscene hold (camera plan Task 5, fix round 1), set by the probe before each present() and consumed by it. The probe passes no eye
    // images on a held frame. black: a neutral black frame (a cutscene's pair is forming, or head-written images are still in flight after a
    // fallback). replay: the previous immersive stereo layer of THIS scene (scene_id), else black; never any other projection.
    enum class SceneHold {none,black,replay};
    SceneHold scene_hold{SceneHold::none};
    std::uint64_t scene_id{};          // the cutscene an authored_scene_render frame belongs to (0 = none)
    // alternate-eye (plan F task 1), set by the probe before each present(). Off by default: every branch below is gated on alternate_enabled.
    bool alternate_enabled{};          // knob on and not fallen back
    int alternate_fresh_eye{-1};       // the one eye rendered for this displayed frame, -1 = both (paired frame)
    std::uint64_t alternate_frame{};   // displayed-frame number of this present (the probe's Present counter, first frame 1)
    bool alternate_error{};            // an eye image could not be kept; the probe falls back to paired for the session
    std::uint64_t alternate_kept_frame(int eye) const noexcept {return (eye==0 || eye==1) && alt_records_[static_cast<std::size_t>(eye)].valid?alt_records_[static_cast<std::size_t>(eye)].frame:0;}
    // v792 stale-eye warp (knob build/no-stale-eye-warp turns it off): the probe hands over, for the Present `frame`, the view the eye that
    // was NOT rendered has at the fresh eye's Setup; that eye's kept image is warped to it and its layer carries it (stale_eye_warp.hpp).
    bool stale_eye_warp_enabled{};
    bool steady_pacing{true}; // v841: paired cadence locked to whole refresh periods (frame_pacer.hpp); knob build/legacy-pacing
    bool pacer_miss_lock{false}; // v890: the v844 miss-rate lock (45 Hz when >15% of frames miss a slot); knob build/pacer-miss-lock
    static inline bool auto_refresh_rate_requested=false; // plan 1.6: knob build/auto-refresh-rate, set before the first GameXr exists (instance extensions)
    bool median_horizon{true}; // v890: locate at D + the median measured display step (DisplayHorizon); knob build/legacy-display-horizon
    bool gpu_queue_limit{true}; // v840: one frame in flight (present waits for the previous submit's GPU fence); knob build/legacy-gpu-queue
    int locate_periods{2}; // v794: display periods between this Present's predicted display and the one that shows the image located now
    std::uint64_t stale_eye_warps{},stale_eye_warp_failures{};
    std::uint64_t hand_fits() const noexcept {return stale_warp_?stale_warp_->fit_passes:0;}             // v811: hand fits run
    std::uint64_t hand_fit_corrections() const noexcept {return stale_warp_?stale_warp_->fit_corrections:0;} // and read back with a correction
    std::uint64_t uncanted_eyes{}; // v808: canted eye images resampled into their own located view before submission
    void stale_eye_target(UINT eye,const XrView& view,std::uint64_t frame) noexcept {if(eye<2) {stale_target_[eye]=view;stale_target_frame_[eye]=frame;}}
    // v796 parallax (knob build/no-stale-eye-parallax turns it off): for the Present `frame`, the game camera of an image it shows, the
    // stale eye's game camera at the fresh eye's Setup, and the scene depth the stale eye's kept image was rendered with (FSR/DLSS copy).
    bool stale_eye_parallax_enabled{};
    std::uint64_t stale_eye_parallax_misses{}; // warps with parallax on but no camera pair, no depth or no valid geometry: rotation only
    std::uint64_t stale_parallax_passes() const noexcept {return stale_warp_?stale_warp_->parallax_passes:0;}
    // v798: near content of the stale eye from the fresh eye's image of this Present (its camera, depth and kept image), within this
    // many metres (knob build/stale-near-range; 0: the kept image alone, v796).
    double stale_near_range{near_range_default};
    std::uint64_t stale_fresh_passes() const noexcept {return stale_warp_?stale_warp_->fresh_passes:0;}
    std::uint64_t stale_fresh_refusals() const noexcept {return stale_warp_?stale_warp_->fresh_refusals:0;}
    std::uint64_t stale_motion_passes() const noexcept {return stale_warp_?stale_warp_->motion_passes:0;}   // v1151
    std::uint64_t stale_motion_refusals() const noexcept {return stale_warp_?stale_warp_->motion_refusals:0;}
    // v984: how the paired cadence moved (frame_pacer.hpp). k=2 means half rate; locks/unlocks should track scene changes, not a
    // probe timer. Read from the status thread while the render thread writes: telemetry only.
    const FramePacer& pacer() const noexcept {return pacer_;}   // labs: the cadence state
    std::string pacer_status_json() const {
        std::ostringstream o;
        o<<"{\"k\":"<<pacer_.k<<",\"locks\":"<<pacer_.locks<<",\"unlocks\":"<<pacer_.unlocks
         <<",\"pin\":{\"auto\":"<<(pacer_.pin_auto?"true":"false")<<",\"k\":"<<pacer_.pinned_k<<",\"changes\":"<<pacer_.pin_changes<<",\"flaps\":"<<pacer_.pin_flaps<<",\"steps\":"<<pacer_.pin_steps<<",\"quick_downs\":"<<pacer_.pin_quick_downs<<",\"misses\":"<<pacer_.pin_misses<<",\"up_why\":"<<pacer_.pin_why
         <<",\"work_ms\":["<<static_cast<double>(pacer_.pin_recent(50,false))/1e6<<','<<static_cast<double>(pacer_.pin_recent(95,false))/1e6<<"],\"cost_ms\":["<<static_cast<double>(pacer_.pin_recent(50,true))/1e6<<','<<static_cast<double>(pacer_.pin_recent(95,true))/1e6<<']'<<",\"down_dwell_s\":"<<static_cast<double>(pacer_.pin_down_dwell_ns_)/1e9<<",\"gpu_cost_ms\":"<<static_cast<double>(gpu_cost_ns_)/1e6<<",\"ours_stall_ms\":"<<static_cast<double>(gpu_ours_stall_ns_)/1e6<<",\"cost_parts\":"<<pin_cost_parts_json_()<<",\"gpu_known\":"<<gpu_cost_known_<<",\"gpu_fence\":"<<(gpu_clock_ && gpu_clock_->ok()?"true":"false")
         <<",\"rt_skips\":"<<pacer_.pin_rt_skips<<",\"fills\":"<<spacewarp_fills<<",\"late_fills\":"<<spacewarp_late_fills<<",\"k1\":"<<(pacer_.pin_k1?"true":"false")
         <<",\"frozen\":"<<(pacer_.pin_frozen?"true":"false")<<",\"menu_k\":"<<settings_.cadence()<<",\"win_ms\":"<<static_cast<double>(pacer_.pin_miss_window()[2])/1e6
         <<",\"miss_window\":{\"misses\":"<<pacer_.pin_miss_window()[0]<<",\"samples\":"<<pacer_.pin_miss_window()[1]<<"}}"
         <<",\"paced_frames\":"<<pacer_.paced_frames<<",\"frames\":"<<pacer_.frames
         <<",\"work_ms_p50\":"<<(static_cast<double>(pacer_.work_median())/1e6)<<",\"base_ms\":"<<(static_cast<double>(pacer_.base)/1e6)
         <<",\"hold_ms\":"<<(static_cast<double>(pacer_.min_hold_ns)/1e6)<<",\"held_frames\":"<<pacer_.held_frames // plan 1.6
         <<",\"refresh\":"<<refresh_status_json_()
         <<",\"spacewarp\":{\"enabled\":"<<(spacewarp_enabled?"true":"false")<<",\"always\":"<<(spacewarp_always?"true":"false")
         <<",\"generated\":"<<spacewarp_generated<<",\"submitted\":"<<spacewarp_submitted<<",\"late\":"<<spacewarp_late
         <<",\"truth\":{\"on\":"<<(spacewarp_truth?"true":"false")<<",\"frames\":"<<spacewarp_truth_frames<<",\"saved\":"<<spacewarp_truth_saved<<",\"missed\":"<<spacewarp_truth_missed<<",\"irregular\":"<<spacewarp_truth_irregular<<"}"
         <<",\"loco_newest\":"<<spacewarp_loco_newest_n<<",\"elbow_eyes\":["<<spacewarp_elbow_eyes[0]<<","<<spacewarp_elbow_eyes[1]<<"]"
         <<",\"clock\":{\"on\":"<<(spacewarp_loco_clock?"true":"false")<<",\"target\":"<<spacewarp_loco_target<<",\"steps\":"<<spacewarp_loco_clock_n
         <<",\"ahead_ms\":"<<spacewarp_loco_ahead_ms<<",\"span_ms\":"<<spacewarp_loco_span_ms<<",\"ticks\":"<<spacewarp_loco_ticks<<",\"trace_rows\":"<<sw_trace_rows_
         <<",\"image_elbows\":"<<spacewarp_image_elbows<<",\"image_elbow_misses\":"<<spacewarp_image_elbow_misses<<",\"truth_next_known\":"<<spacewarp_clock_ahead_n<<"}"
         <<",\"stereo_fill\":{\"on\":"<<(spacewarp_stereo_fill?"true":"false")<<",\"eyes\":"<<spacewarp_stereo_eyes<<"}"
         <<",\"hand_blend\":{\"on\":"<<(spacewarp_hand_blend?"true":"false")<<",\"controller_weight\":["<<sw_hand_learn_[0].w<<","<<sw_hand_learn_[1].w<<"]}"
         <<",\"temporal_fill\":"<<(spacewarp_temporal_fill?"true":"false")
         <<",\"unusable\":"<<spacewarp_unusable<<",\"failures\":"<<spacewarp_failures<<",\"cuts\":"<<spacewarp_cuts
         <<",\"play_mismatch_mm\":"<<spacewarp_play_mismatch_mm<<",\"skip\":\""<<spacewarp_skip<<"\",\"not_kept\":"<<spacewarp_not_kept
         <<",\"not_kept_why\":\""<<spacewarp_not_kept_why<<"\",\"captures\":"<<spacewarp_captures_saved
         <<",\"presents\":"<<spacewarp_presents<<",\"gameplay_presents\":"<<spacewarp_gameplay_presents<<",\"gated\":"<<spacewarp_gated
         <<",\"held_far_eyes\":"<<spacewarp_held_far_eyes<<",\"drawn_steps\":["<<spacewarp_drawn_steps[0]<<","<<spacewarp_drawn_steps[1]<<"]"<<",\"offset_gated\":["<<spacewarp_offset_gated[0]<<","<<spacewarp_offset_gated[1]<<"]"<<",\"contact_holds\":["<<spacewarp_contact_holds[0]<<","<<spacewarp_contact_holds[1]<<"]"<<",\"weapon_eyes\":"<<spacewarp_weapon_eyes<<",\"soft_edges\":"<<(spacewarp_soft_edges?"true":"false")<<",\"mover_eyes\":"<<spacewarp_mover_eyes<<",\"v2_eyes\":"<<spacewarp_v2_eyes<<",\"v2_no_mask\":"<<spacewarp_v2_no_mask<<",\"rig_mask_eyes\":"<<spacewarp_rig_eyes
         <<",\"body\":"<<(spacewarp_body?"true":"false")<<",\"body_eyes\":"<<spacewarp_body_eyes<<",\"resizes\":"<<spacewarp_resizes<<",\"generated_at_last_resize\":"<<spacewarp_resize_settled_at<<",\"leg_eyes\":"<<spacewarp_leg_eyes<<",\"leg_valid\":"<<spacewarp_leg_valid<<",\"leg_interpolated\":"<<spacewarp_leg_interpolated<<",\"leg_insane\":"<<spacewarp_leg_insane<<",\"leg_noshare\":"<<spacewarp_leg_noshare
         <<",\"leg_hip\":["<<spacewarp_leg_hip[0]<<','<<spacewarp_leg_hip[1]<<','<<spacewarp_leg_hip[2]<<"],\"leg_root\":["<<spacewarp_leg_root[0]<<','<<spacewarp_leg_root[1]<<','<<spacewarp_leg_root[2]<<"],\"leg_step_m\":"<<spacewarp_leg_step_m<<",\"leg_why\":\""<<spacewarp_leg_why<<"\""<<",\"legs\":"<<(spacewarp_leg_rule?"true":"false")<<",\"body_eye_height\":"<<spacewarp_body_eye_height
         <<",\"body_up_dot\":"<<spacewarp_body_up_dot
         <<",\"body2\":"<<(spacewarp_body2?"true":"false")<<",\"torso_eyes\":"<<spacewarp_torso_eyes<<",\"torso_step_mm\":"<<spacewarp_torso_step_mm<<",\"torso_rho\":"<<spacewarp_torso_rho
         <<",\"leg_image_eyes\":"<<spacewarp_leg_image_eyes<<",\"leg_planted\":"<<spacewarp_leg_planted
         <<",\"leg_phase\":["<<spacewarp_leg_phase[0]<<','<<spacewarp_leg_phase[1]<<','<<spacewarp_leg_phase[2]<<"],\"leg_phase_mm\":["<<spacewarp_leg_phase_mm[0]<<','<<spacewarp_leg_phase_mm[1]<<']'
         <<",\"overlays\":"<<(spacewarp_overlays?"true":"false")<<",\"overlay_draws\":"<<spacewarp_overlay_draws
         <<",\"overlay_failures\":"<<spacewarp_overlay_failures<<",\"layers_moved\":"<<spacewarp_layers_moved<<",\"cylinders\":"<<spacewarp_cylinders
         <<",\"late_wait\":"<<spacewarp_late_wait<<",\"late_slot\":"<<spacewarp_late_slot
         <<",\"thread\":"<<(spacewarp_thread && sw_thread_ok_?"true":"false")<<",\"inline\":"<<(spacewarp_inline_path()?"true":"false")<<",\"inline_frames\":"<<spacewarp_inline_frames<<",\"inline_late\":"<<spacewarp_inline_late<<",\"grid_handoffs\":"<<spacewarp_grid_handoffs
         <<",\"inline_wait_us_max\":"<<spacewarp_inline_wait_us_max<<",\"inline_wait_us_mean\":"<<(spacewarp_inline_measured?spacewarp_inline_wait_us_sum/spacewarp_inline_measured:0)
         <<",\"inline_after_us_max\":"<<spacewarp_inline_after_us_max<<",\"inline_after_us_mean\":"<<(spacewarp_inline_measured?spacewarp_inline_after_us_sum/spacewarp_inline_measured:0)
         <<",\"inline_fence_frames\":"<<spacewarp_fence_frames<<",\"thread_why\":\""<<spacewarp_thread_why<<"\",\"mt_was\":"<<(spacewarp_mt_was?"true":"false")<<",\"own_device\":"<<own_device_json_()
         <<",\"thread_frames\":"<<spacewarp_thread_frames<<",\"thread_lead_us\":"<<spacewarp_thread_lead_us<<",\"cut_m\":"<<spacewarp_cut_m<<",\"cut_deg\":"<<spacewarp_cut_deg
         <<",\"safe_frames\":"<<spacewarp_safe_frames<<",\"fallback_frames\":"<<spacewarp_fallback_frames<<",\"due_us_last\":"<<spacewarp_due_us_last<<",\"due_us_max\":"<<spacewarp_due_us_max<<",\"due_hist\":[["
         <<spacewarp_due_hist[0][0]<<","<<spacewarp_due_hist[0][1]<<","<<spacewarp_due_hist[0][2]<<","<<spacewarp_due_hist[0][3]<<","<<spacewarp_due_hist[0][4]<<","<<spacewarp_due_hist[0][5]<<"],["
         <<spacewarp_due_hist[1][0]<<","<<spacewarp_due_hist[1][1]<<","<<spacewarp_due_hist[1][2]<<","<<spacewarp_due_hist[1][3]<<","<<spacewarp_due_hist[1][4]<<","<<spacewarp_due_hist[1][5]<<"]]}}";
        return o.str();
    }
    // v1453: the session's own device (build/xr-own-device)
    std::string own_device_json_() const {
        std::ostringstream o;
        o<<"{\"on\":"<<(own_device_active_?"true":"false")<<",\"why\":\""<<json_text(own_device_why_)<<"\",\"copies\":"<<own_.copies()
         <<",\"failures\":"<<own_.failures()<<",\"chains\":"<<own_.chains()<<",\"lazy\":"<<(own_.lazy()?"true":"false")<<",\"lazy_copies\":"<<own_.lazy_copies()<<",\"gpu_priority\":"<<own_.gpu_priority_set()<<",\"timing_stalls\":"<<runtime_timing_stalls
         <<",\"timing_stall_frames\":"<<runtime_timing_stall_frames<<",\"timing_recoveries\":"<<runtime_timing_recoveries
         <<",\"frames\":"<<own_frames_ended_<<",\"strikes\":"<<own_device_strikes<<",\"blocked\":\""<<json_text(own_device_blocked)<<"\"}";
        return o.str();
    }
    // The spacewarp counters for xr-live-status.json without diagnostics (the headset test's evidence)
    std::string spacewarp_brief_json() const {
        std::ostringstream o;
        o<<"{\"enabled\":"<<(spacewarp_enabled?"true":"false")<<",\"always\":"<<(spacewarp_always?"true":"false")<<",\"k\":"<<pacer_.k
         <<",\"truth\":{\"on\":"<<(spacewarp_truth?"true":"false")<<",\"frames\":"<<spacewarp_truth_frames<<",\"saved\":"<<spacewarp_truth_saved<<",\"missed\":"<<spacewarp_truth_missed<<",\"irregular\":"<<spacewarp_truth_irregular<<"}"<<",\"loco_newest\":"<<spacewarp_loco_newest_n<<",\"turn_display\":"<<spacewarp_turn_display_n<<",\"elbow_eyes\":["<<spacewarp_elbow_eyes[0]<<","<<spacewarp_elbow_eyes[1]<<"]"
         <<",\"work_ms_p50\":"<<(static_cast<double>(pacer_.work_median())/1e6)<<",\"locks\":"<<pacer_.locks<<",\"unlocks\":"<<pacer_.unlocks
         <<",\"generated\":"<<spacewarp_generated<<",\"submitted\":"<<spacewarp_submitted<<",\"late\":"<<spacewarp_late
         <<",\"unusable\":"<<spacewarp_unusable<<",\"failures\":"<<spacewarp_failures<<",\"fail_sites\":["<<[&] {std::ostringstream o;bool first=true;for(const auto& f:sw_fail_sites_) if(f.first) {o<<(first?"":",")<<'['<<f.first<<','<<f.second<<']';first=false;}return o.str();}()<<"],\"fail_what\":\""<<sw_fail_what_<<"\",\"skip\":\""<<spacewarp_skip
         <<"\",\"gameplay_presents\":"<<spacewarp_gameplay_presents<<",\"not_kept\":"<<spacewarp_not_kept<<",\"not_kept_why\":\""<<spacewarp_not_kept_why
         <<"\",\"play_mismatch_mm\":"<<spacewarp_play_mismatch_mm<<",\"held_far_eyes\":"<<spacewarp_held_far_eyes
         <<",\"weapon_eyes\":"<<spacewarp_weapon_eyes<<",\"late_wait\":"<<spacewarp_late_wait<<",\"late_slot\":"<<spacewarp_late_slot
         <<",\"thread\":"<<(spacewarp_thread && sw_thread_ok_?"true":"false")<<",\"v2\":{\"eyes\":"<<spacewarp_v2_eyes<<",\"glass_vote\":"<<spacewarp_glass_vote_eyes<<",\"strips\":"<<spacewarp_glass_strips_eyes<<",\"held_glass\":"<<spacewarp_held_glass_eyes<<",\"self\":"<<spacewarp_v2_self_eyes<<",\"hole\":"<<spacewarp_v2_hole_eyes<<",\"rigbg\":"<<spacewarp_v2_rigbg_eyes<<",\"body_fill\":"<<spacewarp_v2_body_fill_eyes<<",\"hole_runs\":"<<(sw_v2_?sw_v2_->holes:0u)<<",\"skeleton\":"<<spacewarp_v2_skel_eyes<<",\"no_mask\":"<<spacewarp_v2_no_mask<<",\"compiling\":"<<spacewarp_v2_compiling<<",\"rig_buffers\":["<<rig_buffers_found.load()<<','<<rig_buffers_none.load()<<"]}"<<",\"thread_why\":\""<<spacewarp_thread_why<<"\",\"one_thread\":{\"on\":"<<(sw_full_?"true":"false")<<",\"real_calls\":"<<spacewarp_one_thread_calls<<",\"generated_ends\":"<<spacewarp_one_thread_ends<<",\"taken\":"<<spacewarp_one_thread_taken<<",\"repeats\":"<<spacewarp_one_thread_repeats<<",\"ready_waits\":"<<ready_waits<<",\"ready_wait_us\":["<<ready_wait_us_sum/std::max<std::uint64_t>(1,ready_waits)<<','<<ready_wait_us_max<<"],\"ready_timeouts\":"<<ready_timeouts<<",\"repeats_in_gate\":"<<repeats_in_gate<<",\"block_hist\":["<<spacewarp_block_hist[0]<<','<<spacewarp_block_hist[1]<<','<<spacewarp_block_hist[2]<<','<<spacewarp_block_hist[3]<<','<<spacewarp_block_hist[4]<<','<<spacewarp_block_hist[5]<<"],\"fence_us\":["<<spacewarp_fence_us_sum/std::max<std::uint64_t>(1,spacewarp_fence_waits)<<','<<spacewarp_fence_us_max<<"]"
         <<",\"resize_pacing\":{\"changes\":"<<pacer_.resizes<<",\"resize_spike_frames\":"<<pacer_.spike_frames<<",\"last_resize_recover_ms\":"<<static_cast<double>(pacer_.last_recover_ns)/1e6<<",\"discarding\":"<<(pacer_.discarding?"true":"false")<<",\"unlock_backoffs\":"<<pacer_.backoffs<<",\"unlock_backoff_s\":"<<static_cast<double>(pacer_.unlock_backoff_ns)/1e9<<"}"
         <<",\"pacing\":{\"mode\":\""<<(sw_pinned_?(std::string("pinned-k")+std::to_string(pacer_.k)):sw_flow_?(pacer_.k>1?"flow-queued":"flow-full"):(pacer_.variable?"variable":pacer_.k>1?"half":"full"))<<"\",\"legacy\":"<<(steamvr_pacing?"false":"true")<<",\"switches\":"<<(pacer_.locks+pacer_.unlocks)<<",\"late_slot\":"<<spacewarp_late_slot<<",\"lead_us\":"<<spacewarp_thread_lead_us<<"}"
         <<",\"real_hold\":{\"held\":"<<sw_hold_n_<<",\"hold_ms_mean\":"<<(sw_hold_n_?static_cast<double>(sw_hold_ns_sum_)/1e6/static_cast<double>(sw_hold_n_):0.)<<",\"hold_ms_max\":"<<static_cast<double>(sw_hold_ns_max_)/1e6<<",\"direct\":"<<sw_direct_n_<<",\"queue_half\":"<<(steamvr_queue_half?"true":"false")<<"}"
         <<",\"queue\":{\"on\":"<<(steamvr_queued_real && !sw_q_off_.load()?"true":"false")<<",\"queued\":"<<spacewarp_q_queued<<",\"same_slot\":"<<spacewarp_q_same_slot<<",\"wait_hist\":["<<spacewarp_q_wait_hist[0]<<','<<spacewarp_q_wait_hist[1]<<','<<spacewarp_q_wait_hist[2]<<','<<spacewarp_q_wait_hist[3]<<','<<spacewarp_q_wait_hist[4]
         <<"],\"pdt_miss\":"<<spacewarp_q_pdt_miss<<",\"backpressure\":"<<spacewarp_q_backpressure<<",\"cancelled\":"<<spacewarp_q_cancelled<<",\"gen_dropped\":"<<spacewarp_q_gen_dropped<<",\"end_failed\":"<<spacewarp_q_end_failed<<",\"uncopyable\":"<<spacewarp_q_uncopyable<<",\"off\":"<<(sw_q_off_.load()?"true":"false")<<"}"
         <<",\"steamvr_meter\":"<<SteamVrMeter::get().meter_json()<<",\"stale\":"<<stale_json_()<<",\"vsync\":"<<SteamVrMeter::get().vsync_json()<<",\"steamvr_game_thread_end\":"<<gt_json_()<<",\"presenter\":"<<presenter_json_()<<",\"slots\":"<<slot_json_()<<",\"slot_src\":["<<spacewarp_slot_src[0]<<','<<spacewarp_slot_src[1]<<','<<spacewarp_slot_src[2]<<','<<spacewarp_slot_src[3]<<','<<spacewarp_slot_src[4]<<"]"
         <<",\"real_us\":["<<[&] {std::string t;for(std::size_t k=0;k<3;++k) {const auto& c=spacewarp_real_call_us[k];t+=(k?",[":"[")+std::to_string(c[1]/std::max<std::uint64_t>(1,c[0]))+","+std::to_string(c[2])+"]";}return t;}()<<"]}"<<",\"thread_frames\":"<<spacewarp_thread_frames<<",\"own_device\":"<<own_device_json_()
         <<",\"thread_lead_us\":"<<spacewarp_thread_lead_us<<",\"stuck\":"<<spacewarp_stuck<<",\"steam\":{\"aimed\":"<<spacewarp_steam_aimed<<",\"gone\":"<<spacewarp_steam_gone<<",\"resets\":"<<spacewarp_steam_resets<<",\"known\":"<<(sw_steam_open_.n>=8?"true":"false")
         <<",\"begin_us\":["<<spacewarp_steam_begin_us[0]/std::max<std::uint64_t>(1,spacewarp_steam_calls)<<','<<spacewarp_steam_begin_us[1]<<"]"
         <<",\"end_us\":["<<spacewarp_steam_end_us[0]/std::max<std::uint64_t>(1,spacewarp_steam_calls)<<','<<spacewarp_steam_end_us[1]<<"]"
         <<",\"wait_us\":["<<spacewarp_inline_wait_us_sum/std::max<std::uint64_t>(1,spacewarp_inline_measured)<<','<<spacewarp_inline_wait_us_max<<"]}"
         <<",\"late_slot_inline\":"<<spacewarp_inline_late<<",\"grid_handoffs\":"<<spacewarp_grid_handoffs<<",\"cuts\":"<<spacewarp_cuts<<",\"cut_m\":"<<spacewarp_cut_m<<",\"cut_deg\":"<<spacewarp_cut_deg
         <<",\"variable\":{\"on\":"<<(pacer_.variable?"true":"false")<<",\"asked\":"<<(spacewarp_variable?"true":"false")<<",\"grace_ms\":"<<static_cast<double>(spacewarp_variable::grace(pacer_.base,spacewarp_variable_grace_ns))/1e6<<",\"period_ms\":"<<static_cast<double>(pacer_.base)/1e6
         <<",\"retargeted\":"<<spacewarp_retargeted<<",\"not_needed\":"<<spacewarp_not_needed<<",\"frames\":["<<spacewarp_variable_frames[0]<<','<<spacewarp_variable_frames[1]<<"],\"switches\":["<<spacewarp_variable_switches[0]<<','<<spacewarp_variable_switches[1]<<"]"<<",\"line_frames\":"<<spacewarp_line_frames<<",\"turn_off_ms\":"<<sw_turn_line_.off*1000<<",\"old_slots\":"<<spacewarp_old_slots<<",\"pose_only\":["<<spacewarp_pose_only<<','<<spacewarp_pose_shown
         <<"],\"clock_err\":["<<(sw_clock_n_[0]?sw_clock_err_[0]/static_cast<double>(sw_clock_n_[0]):0)<<','<<(sw_clock_n_[1]?sw_clock_err_[1]/static_cast<double>(sw_clock_n_[1]):0)<<','<<sw_clock_n_[0]<<"]"
         <<",\"real\":"<<spacewarp_claim_frames<<",\"claimed\":"<<spacewarp_claimed<<",\"steps\":["<<spacewarp_variable_steps[0]<<','<<spacewarp_variable_steps[1]<<','<<spacewarp_variable_steps[2]<<','<<spacewarp_variable_steps[3]
         <<"],\"slot_miss\":["<<spacewarp_variable_miss[0]<<','<<spacewarp_variable_miss[1]<<','<<spacewarp_variable_miss[2]<<','<<spacewarp_variable_miss[3]
         <<"],\"claim_hist\":["<<spacewarp_claim_hist[0]<<','<<spacewarp_claim_hist[1]<<','<<spacewarp_claim_hist[2]<<','<<spacewarp_claim_hist[3]<<','<<spacewarp_claim_hist[4]<<','<<spacewarp_claim_hist[5]
         <<"],\"due_hist\":[["<<spacewarp_due_hist[0][0]<<','<<spacewarp_due_hist[0][1]<<','<<spacewarp_due_hist[0][2]<<','<<spacewarp_due_hist[0][3]<<','<<spacewarp_due_hist[0][4]<<','<<spacewarp_due_hist[0][5]<<"],["
         <<spacewarp_due_hist[1][0]<<','<<spacewarp_due_hist[1][1]<<','<<spacewarp_due_hist[1][2]<<','<<spacewarp_due_hist[1][3]<<','<<spacewarp_due_hist[1][4]<<','<<spacewarp_due_hist[1][5]<<"]]}"
         <<",\"safe_frames\":"<<spacewarp_safe_frames<<",\"fallback_frames\":"<<spacewarp_fallback_frames<<",\"due_us_last\":"<<spacewarp_due_us_last<<",\"due_us_max\":"<<spacewarp_due_us_max<<",\"real_warp\":"<<real_warp_json_()<<'}';
        return o.str();
    }
    // Spacewarp (docs/SPACEWARP-PLAN-2026-11-19.md section 10; knob build/spacewarp, true stereo only, set by dxgi_probe.cpp every
    // Present): while the pacer holds half rate, the frame between two real ones is generated from the last real frame right after that
    // one is submitted (spacewarp_pass.hpp, into the eye swapchains) and submitted at the next Present, before the real frame.
    // variable-rate spacewarp (spacewarp_variable.hpp, knob build/spacewarp-variable; VDXR and the simulator with the waiting thread; SteamVR's one thread since v1589, where the real frame waits in the hold)
    bool spacewarp_variable{};std::int64_t spacewarp_variable_grace_ns{};  // 0: a fifth of the slot
    bool spacewarp_variable_auto{true};   // 2026-12-05: the automatic exit (off above 1.9 periods of work, back after 5 s); build/spacewarp-variable-always turns it off.
    // v1641 SteamVR: always-on in a GPU-bound room (~2T) left ~17 % of slots empty: unpaced real frames keep the GPU busy, so generated frames miss their slot.
    inline static std::atomic<std::int64_t> spacewarp_due_at{0};  // the open slot's generated frame goes out from then on (0: at once)
    std::uint64_t spacewarp_claimed{},spacewarp_claim_frames{};std::array<std::uint64_t,6> spacewarp_claim_hist{};  // [<=0.1 <1 <3 <5 <8 >=8 ms] slot open -> claim
    std::array<std::uint64_t,4> spacewarp_variable_steps{};XrTime sw_variable_prev_{};  // real frames 1, 2, 3, more slots after the last one
    std::array<std::uint64_t,4> spacewarp_variable_miss{};  // real frames shown: in the slot they were predicted for, a slot later, a slot earlier, farther
    std::int64_t sw_collect_wait_ns_{};
    bool steamvr_queue_half_horizon{true};   // build/no-steamvr-queue-half-horizon: queue-half locates k periods ahead again
    // 2026-12-07 (plan items 1/2): the frame thread's learned slot opening (display time + this, from its waits that blocked), and how its slots went: late generated waits that were
    // still fill slots (the generated frame went in), fill slots (the last frame again before the real one)
    std::int64_t sw_open_off_{};bool sw_open_known_{};std::uint64_t spacewarp_late_fills{},spacewarp_fills{};
    // 2026-12-07 (plan "k=1" decision): when the GPU finished each Present's work (all the game and the mod queued before it), on a fence the device signals; a waiter thread stamps
    // the time, so the render thread never waits for it. The pinned cadence's down rule reads max(CPU arrival, GPU done) - the slot before (the GPU-inclusive cost): at k >= 3 the GPU
    // finishes inside the idle hold, so the CPU-only work of a GPU-bound game reads light and a down would miss (frame_pacer.hpp). No fence (D3D11.4 missing): no GPU cost.
    struct GpuDoneClock {
        Microsoft::WRL::ComPtr<ID3D11Fence> fence;Microsoft::WRL::ComPtr<ID3D11DeviceContext4> context;HANDLE event{};std::thread waiter;std::atomic<bool> quit{false};
        std::uint64_t value{};struct Stamp {std::atomic<std::uint64_t> value{};std::atomic<std::int64_t> at{};};std::array<Stamp,8> done{};
        explicit GpuDoneClock(ID3D11DeviceContext* c) {
            Microsoft::WRL::ComPtr<ID3D11Device> device;c->GetDevice(&device);Microsoft::WRL::ComPtr<ID3D11Device5> d5;
            if(!device || FAILED(device.As(&d5)) || FAILED(c->QueryInterface(IID_PPV_ARGS(&context))) || FAILED(d5->CreateFence(0,D3D11_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence)))) {fence.Reset();return;}
            event=CreateEventW(nullptr,FALSE,FALSE,nullptr);if(!event) {fence.Reset();return;}
            waiter=std::thread([this] {std::uint64_t seen=0;
                while(!quit.load()) {WaitForSingleObject(event,100);const auto now=cpu_time_ns();const auto c=fence->GetCompletedValue();
                    if(c==UINT64_MAX) break;   // the device is gone
                    for(auto v=std::max(seen+1,c>8?c-7:1);c>seen && v<=c;++v) {done[v%8].at.store(now);done[v%8].value.store(v);}
                    seen=std::max(seen,c);}});
        }
        ~GpuDoneClock() {quit=true;if(event) SetEvent(event);if(waiter.joinable()) waiter.join();if(event) CloseHandle(event);}
        GpuDoneClock(const GpuDoneClock&)=delete;GpuDoneClock& operator=(const GpuDoneClock&)=delete;
        bool ok() const noexcept {return fence!=nullptr && event;}
        // Flush: the signal must reach the GPU now, not at the next flush point (the game's Present follows this hook anyway; without it WARP stamped the done time late)
        std::uint64_t mark(bool flush=true) noexcept {if(!ok()) return 0;++value;if(FAILED(context->Signal(fence.Get(),value)) || FAILED(fence->SetEventOnCompletion(value,event))) return 0;if(flush) context->Flush();return value;}
        std::int64_t done_at(std::uint64_t v) const noexcept {const auto& d=done[v%8];return v && d.value.load()==v?d.at.load():0;}
    };
    std::unique_ptr<GpuDoneClock> gpu_clock_;
    struct GpuMark {std::uint64_t present{},value{},ours_value{};std::int64_t arrival{},prev_ret{},lab_done{},calls{},ours_end{},lab_ours_done{};std::uint32_t passes{};};std::array<GpuMark,4> gpu_marks_{};
    // V1706 stage 0 (measurement only): per real frame, the game's GPU time, the generated passes' GPU time and the GPU queue depth. The gen mark is the existing ours_value mark (taken after
    // slot_generate_/generate_spacewarp_ of this Present, so it also holds the mod's other tail work: an upper bound). game = done(Present mark) - max(done(previous gen mark), this CPU start):
    // approximate (the GPU may have idled before this frame's first command, which counts as game time only when the CPU start is later). Resolved two Presents later, never blocking.
    SwGenGpuTimer sw_gen_gpu_;   // V1710: GPU time of each generate_spacewarp_ call (pass, stage groups, copies), always on
    SwGenGpuTimer sw_gen_own_gpu_;   /* v1764: the same meter for the own-queue gap pass, stamped on the own device (pass only - no
                                        wait for the game frame, no overlay round trip). The budget and the trace prefer it. */
    slot_schedule::Ring<64> gm_game_us_,gm_gen_us_,gm_pass_us_,gm_queue_us_;std::uint64_t gm_n_{};std::uint32_t gm_passes_acc_{};std::int64_t gm_last_[3]{};   // last resolved: game_us,gen_us,passes (slot-trace R rows)
    void gpu_meas_resolve_() noexcept {
        const auto done_of=[&](const GpuMark& g,bool ours) -> std::int64_t {return ours?(g.lab_ours_done?g.lab_ours_done:gpu_clock_?gpu_clock_->done_at(g.ours_value):0):(g.lab_done?g.lab_done:gpu_clock_?gpu_clock_->done_at(g.value):0);};
        if(present_count_<4) return;
        const auto& o=gpu_marks_[(present_count_-2)%gpu_marks_.size()];const auto& pv=gpu_marks_[(present_count_-3)%gpu_marks_.size()];
        if(o.present!=present_count_-2 || pv.present!=present_count_-3 || o.arrival<=0) return;
        const auto d=done_of(o,false);if(!d) return;
        auto prev_end=pv.ours_end>0?done_of(pv,true):0;if(!prev_end) prev_end=done_of(pv,false);
        const auto game=std::max<std::int64_t>(0,d-std::max(prev_end,o.arrival));
        std::int64_t gen=0;if(o.ours_end>0 && o.passes) {const auto g=done_of(o,true);if(g>=d) gen=g-d;}
        gm_game_us_.add(game/1000);gm_queue_us_.add(std::max<std::int64_t>(0,d-o.arrival)/1000);
        if(o.passes && gen>0) {gm_gen_us_.add(gen/1000);gm_pass_us_.add(gen/1000/o.passes);}
        gm_last_[0]=game/1000;gm_last_[1]=gen/1000;gm_last_[2]=o.passes;++gm_n_;
    }
    // Generated-frame GPU budget (V1706 headset: a pass costs ~6.8 ms next to the game's ~15 ms; passes for every slot saturate the GPU). Passes of one real frame may use only the GPU time the
    // game leaves idle: own = the game's own frame time without our waits (max of the pacer's CPU work p50, pin_recent(50,false) = the pin window's work p50 over 3 s, and the game GPU p50);
    // B = own*pct/100 - game_gpu; n = floor(B/pass). pin_recent work is ret-prev_ret-idle (CPU work between returns, the wait excluded): it is the game's own pace, not the mod's.
    inline static int gen_budget_pct{0};   // 0 = off (every planned pass); the margin: B = own*pct/100 - game_gpu
    std::uint64_t gb_cut_{},gb_n_sum_{},gb_calls_{};std::int64_t gb_last_{-1},gb_in_us_[3]{};double gb_ema_{},gb_ret_ema_{};std::uint64_t gb_ret_seen_{};
    int gen_budget_(int planned) noexcept {
        if(gen_budget_pct<=0 || planned<=0) return planned;
        gb_ret_ema_+=(static_cast<double>(sl_retargeted_-gb_ret_seen_)-gb_ret_ema_)*.125;gb_ret_seen_=sl_retargeted_;
        int n;
        if(gm_game_us_.size()<8 || gm_pass_us_.size()<8) n=std::min(planned,1);
        else {
            const std::int64_t game=gm_game_us_.pct(50),pass=gm_pass_us_.pct(50);
            // both CPU-work measures still hold the GPU wait our own passes caused (the game's Present blocks behind them), so the passes granted lately (EMA) come off;
            // ponytail: it settles at the saturation edge by a small oscillation; a GPU timestamp of the game alone would be exact
            const std::int64_t raw=std::max(pacer_.work_median()/1000,pacer_.pin_recent(50,false)/1000);
            const double fixed=gb_ret_ema_*static_cast<double>(pass);   // the real frame's own retarget pass (not part of `planned`) takes budget first
            const std::int64_t own=std::max<std::int64_t>(game,raw-static_cast<std::int64_t>(gb_ema_*static_cast<double>(pass)+fixed));
            gb_in_us_[0]=game;gb_in_us_[1]=pass;gb_in_us_[2]=own;
            const std::int64_t B=own*gen_budget_pct/100-game-static_cast<std::int64_t>(fixed);
            n=pass>0?static_cast<int>(std::clamp<std::int64_t>(B/pass,0,planned)):planned;
        }
        gb_ema_+=(n-gb_ema_)*.125;gb_last_=n;++gb_calls_;gb_n_sum_+=static_cast<std::uint64_t>(n);gb_cut_+=static_cast<std::uint64_t>(planned-n);return n;
    }
    // V1707: at most gen_max_per_real generated passes per real frame (the Virtual Desktop path: 1, in the middle of the gap; the runtime's reprojection covers the other refreshes). 0 = no cap.
    inline static int gen_max_per_real{1};std::uint64_t gc_cut_{};
    int gen_cap_(int planned) noexcept {const int c=gen_max_per_real>0?std::min(planned,gen_max_per_real):planned;gc_cut_+=static_cast<std::uint64_t>(planned-c);return c;}
    // which of `planned` evenly spread passes a budget of `budget` keeps: index round((j+1)*planned/(budget+1))-1, deduplicated (bit mask)
    static unsigned gen_pick_(int planned,int budget) noexcept {
        if(budget>=planned) return (1u<<planned)-1;
        unsigned m=0;for(int j=0;j<budget;++j) m|=1u<<std::clamp((2*(j+1)*planned+budget+1)/(2*(budget+1))-1,0,planned-1);return m;
    }
    std::string gen_budget_json_() const {std::ostringstream o;o<<"{\"n\":"<<(gb_calls_?static_cast<double>(gb_n_sum_)/static_cast<double>(gb_calls_):0.)<<",\"cut\":"<<gb_cut_<<",\"last\":"<<gb_last_<<",\"game_gpu_ms\":"<<gb_in_us_[0]/1e3<<",\"pass_ms\":"<<gb_in_us_[1]/1e3<<",\"own_ms\":"<<gb_in_us_[2]/1e3<<'}';return o.str();}
    std::string gpu_meas_json_() const {
        const auto ms=[](const slot_schedule::Ring<64>& r,int p) {return static_cast<double>(r.pct(p))/1e3;};std::ostringstream o;
        o<<"{\"n\":"<<gm_n_<<",\"game_ms\":["<<ms(gm_game_us_,50)<<','<<ms(gm_game_us_,90)<<"],\"gen_ms\":["<<ms(gm_gen_us_,50)<<','<<ms(gm_gen_us_,90)<<"],\"gen_per_pass_ms\":"<<ms(gm_pass_us_,50)<<",\"queue_ms\":["<<ms(gm_queue_us_,50)<<','<<ms(gm_queue_us_,90)<<"]}";return o.str();}
std::int64_t sw_prev_ret_{};
    inline static std::int64_t (*lab_gpu_done_ns)()=nullptr;
    inline static std::int64_t (*lab_gpu_ours_done_ns)()=nullptr;   // lab: the GPU-done time of the mod's own tail of this Present (stands in for the second fence mark)   // lab: the GPU-done time of the work queued before this Present (stands in for the fence)
    inline static std::int64_t (*lab_pr_packet_ns)()=nullptr;   /* lab: delivery F/G packet's GPU completion (the game's fence) */
    inline static std::int64_t (*lab_pr_gen_ns)()=nullptr;      /* lab: delivery F/G generated pass's GPU completion (the own device's pass) */
    inline static std::int64_t (*lab_pr_game_gpu_us)()=nullptr; /* lab: the modelled game GPU p50 (G's generation budget) */
    inline static std::int64_t (*lab_pr_pass_gpu_us)()=nullptr; /* lab: the modelled generation pass p50 (G's generation budget) */
    /* lab: the presenter's End deadline after the slot opens (a fraction of a period). The headset's runtime opens a slot
       about a period before its display; the paced lab's xrWaitFrame returns at the display, so 0.8 would give the packet a
       period more slack than the headset and no overrun would ever miss. */
    inline static double lab_pr_deadline_frac{0.8};
    std::int64_t sw_call_spent_ns_{};   // Begin/End time of this Present's frame calls (runtime time, not the scene's work: plan item 3)
    std::int64_t gpu_cost_ns_{},gpu_ours_stall_ns_{};std::uint64_t gpu_cost_known_{};   // status: the last GPU-inclusive cost handed to the pacer, how many were known
    bool spacewarp_per_slot{};   // 2026-12-07 (plan item 4): fresh extrapolation per in-between slot at pinned k >= 3 (knob build/spacewarp-per-slot)
    bool steamvr_pin_k1{};
    bool vd_pin_k3{};   // 2026-12-07: Virtual Desktop's k >= 3 rule (knob build/vd-pin-k3)
    bool sw_vd_pin_{};std::int64_t sw_vd_over_since_{},sw_vd_left_at_{};XrTime sw_vd_prev_disp_{};double sw_vd_slow_{},sw_vd_late_{};std::uint64_t spacewarp_vd_pins{};   // 2026-12-07 (plan "k=1"): the pinned cadence may go to k=1 (the native rate) on a GPU-inclusive cost <= 0.8 T for 10 s; off until lab-proven (knob build/steamvr-pin-k1)
    int steamvr_pinned_k_force{};   /* a fixed pinned cadence (lab LAB_PIN_K, knob build/steamvr-pin-k); 0 = from the runtime's period (FramePacer::pinned_cadence) */
    int steamvr_pinned_k_menu{};    /* the VR settings menu's SteamVR cadence (session only): 2 or 3 wins over the knob, 0 = Auto */
    bool pin_cost_v2{};             /* knob build/pin-cost-v2: the pinned cadence's work = the game's CPU up to its Present (not the mod's time inside it) */
    std::int64_t pc_work_ns_{},pc_game_cpu_ns_{};
    slot_schedule::Ring<64> pc_game_cpu_,pc_in_present_,pc_call_,pc_xr_wait_,pc_inline_,pc_collect_,pc_interval_;
    slot_schedule::Ring<16> pc_game_cpu_recent_;   /* v1735 G: the CPU cap's median window (2 s of hysteresis makes the 64-sample ring's 1.4 s lag matter) */
    std::string pin_cost_parts_json_() const {
        const auto ms=[](const slot_schedule::Ring<64>& r) {return static_cast<double>(r.pct(50))/1e6;};
        std::ostringstream o;
        o<<"{\"game_cpu\":"<<ms(pc_game_cpu_)<<",\"in_present\":"<<ms(pc_in_present_)<<",\"game_gpu\":"<<static_cast<double>(gm_game_us_.pct(50))/1e3<<",\"gen_gpu\":"<<static_cast<double>(gm_gen_us_.pct(50))/1e3<<",\"gen_pass_gpu\":"<<static_cast<double>(gm_pass_us_.pct(50))/1e3
         <<",\"rt_calls\":"<<ms(pc_call_)<<",\"xr_wait\":"<<ms(pc_xr_wait_)<<",\"inline\":"<<ms(pc_inline_)<<",\"collect_wait\":"<<ms(pc_collect_)<<",\"interval\":"<<ms(pc_interval_)<<",\"v2\":"<<(pin_cost_v2?"true":"false")<<'}';return o.str();}
    bool steamvr_half_pinned{true};   // 2026-12-06 (user decision): SteamVR one thread with Spacewarp is pinned to half rate (k=2): no auto lock/unlock, no variable, no flow queue; build/steamvr-auto-rate = the automatic v1656 switching
    bool steamvr_pacing{false};   // 'flow' (v1657, build/steamvr-flow): queue every real frame; off by default now   // 2026-12-06 (SV round 3): SteamVR's default pacing (flow): the real frame is queued for the next slot it can reach, located for it, variable mode stays off; knob build/legacy-steamvr-pacing = v1656
    bool steamvr_queue_half{false};   // 2026-12-06 (SV): queue the real frame also at half rate with variable off (knob build/steamvr-queue-half; lab LAB_QUEUE_HALF=1)
    /* 2026-12-09 experiment (knob build/steamvr-game-thread-end, menu Frame delivery E): on the pinned/D path the game's render thread runs the real frame's xrBeginFrame and
       xrEndFrame itself under sw_gt_mutex_ (every Begin/End of the frame thread takes it too); xrWaitFrame stays on the frame thread. Latches off for the game run on the
       first XR_FRAME_DISCARDED / XR_ERROR_CALL_ORDER_INVALID from such a call, 3 Waits in a row under half a period after the last (SteamVR's +2 ns lock), or a call over 250 ms. */
    inline static bool steamvr_game_thread_end{};inline static std::atomic<bool> gt_tripped_{};inline static std::atomic<const char*> gt_trip_reason_{""};
    std::mutex sw_gt_mutex_;std::atomic<std::uint64_t> gt_ends_{},gt_begins_{},gt_discarded_{},gt_order_errors_{},gt_short_waits_{},gt_ends_close_{},gt_gen_dropped_{};
    std::atomic<std::int64_t> gt_last_end_ns_{};std::atomic<bool> gt_drop_gen_{},gt_logged_{};std::uint64_t gt_short_run_{};std::uint32_t gt_slow_run_{};   /* v1717: consecutive game-thread calls over one period */
    bool gt_enabled_() const noexcept {return steamvr_game_thread_end || delivery_variant==4;}
    bool gt_active_() const noexcept {return gt_enabled_();}   /* v1718 (user): pure E, no latch; trips are only recorded (tripped/trip_reason) */
    void gt_trip_(const char* why) noexcept {
        if(gt_tripped_.exchange(true)) return;
        gt_trip_reason_.store(why);try {refresh_log_((std::string("steamvr game-thread submit: tripped, back to the frame thread (")+why+")").c_str());} catch(...) {}
    }
    void gt_note_end_(std::int64_t at) noexcept {
        const std::int64_t period=pacer_.base>0?pacer_.base:(frame_.predictedDisplayPeriod>0?frame_.predictedDisplayPeriod:11'111'111);
        const auto prev=gt_last_end_ns_.exchange(at);if(prev && at-prev<period*3/4) ++gt_ends_close_;
    }
    /* v1720: SteamVR presentation meter, stale-cycle renewal, vsync-grid End timing (docs: knobs build/steamvr-frame-meter, steamvr-stale-renew, steamvr-vsync-grid, steamvr-vsync-lead-us).
       steamvr_frame_meter is off here: the product sets it from its knob (default on); the lab leaves it off so no lab run ever loads OpenVR. */
    inline static bool steamvr_frame_meter{},steamvr_stale_renew{},steamvr_vsync_grid{},steamvr_late_gen_skip{};inline static int steamvr_vsync_lead_us{1000};
    std::atomic<std::uint64_t> st_checked_{},st_renewed_{},st_e_{},st_discarded_{},st_gen_skipped_late_{};
    /* build/steamvr-late-gen-skip: a generated frame whose End would land later than its cycle's deadline (wait return + one period - 0.5 ms; headset v1719: the generated Ends 11-13 ms after the
       slot opened, after a real End 5+ ms late, are the SteamVR skips that remain) is begun and left unended: SteamVR repeats the last frame instead of skipping a refresh, and the next
       xrBeginFrame answers XR_FRAME_DISCARDED (a success). The real frame that follows takes its own Wait's display time; its own late End is stale-cycle renewal's (pre_end_), not a second rule. */
    inline static std::int64_t lab_fill_ns{-1},lab_tail_ns{-1};   /* lab: the WARP device's generation pass is not the headset's; the fill rule reads this when set */
    bool gen_late_skip_(std::int64_t wait_ret) noexcept {
        if(!steamvr_late_gen_skip || !sw_full_ || wait_ret<=0) return false;
        if(cpu_time_ns()-wait_ret<=st_period_()-500'000) return false;
        ++st_gen_skipped_late_;return true;}std::atomic<std::int64_t> st_last_end_{};slot_schedule::Ring<32> st_bias_;
    std::int64_t st_period_() const noexcept {return pacer_.base>0?pacer_.base:(frame_.predictedDisplayPeriod>0?frame_.predictedDisplayPeriod:11'111'111);}
    /* frame thread, just before an xrEndFrame (kind 0 real, 1 generated, 2 repeat). wait_ret: when the frame's xrWaitFrame returned (0: unknown), updated on a renewal. 1) the meter's poll
       (<= every 250 ms); 2) vsync-grid: a generated or repeat frame waits for lead before the next vsync edge; 3) a cycle one period old, or a display time already past (the xr time against
       the steady clock is learned from the waits: the largest wait-return minus display time), runs xrWaitFrame + xrBeginFrame again (XR_FRAME_DISCARDED is the success of that Begin) and the End
       carries the new display time, never closer than 3/4 period to the last End. */
    void pre_end_(XrFrameEndInfo& end,std::int64_t& wait_ret,int kind) noexcept {
        try {
            const auto per=st_period_();
            if(steamvr_frame_meter || steamvr_vsync_grid) {auto& mt=SteamVrMeter::get();const auto line=mt.poll(cpu_time_ns(),steamvr_vsync_grid,per);if(!line.empty()) refresh_log_(line.c_str());
                if(steamvr_vsync_grid && kind>0) mt.sleep_to_edge(static_cast<std::int64_t>(steamvr_vsync_lead_us)*1000,per);}
            if(steamvr_stale_renew && wait_ret>0 && per>0) {
                ++st_checked_;st_bias_.add(wait_ret-end.displayTime);
                const auto now=cpu_time_ns();
                if(now-wait_ret>=per || now-(end.displayTime+st_bias_.pct(100))>per) {
                    XrFrameWaitInfo w{XR_TYPE_FRAME_WAIT_INFO};XrFrameState f{XR_TYPE_FRAME_STATE};
                    if(XR_FAILED(xrWaitFrame(session_,&w,&f))) {st_last_end_=cpu_time_ns();return;}
                    wait_ret=cpu_time_ns();
                    XrFrameBeginInfo b{XR_TYPE_FRAME_BEGIN_INFO};const XrResult br=xrBeginFrame(session_,&b);
                    if(br==XR_FRAME_DISCARDED) ++st_discarded_;
                    end.displayTime=f.predictedDisplayTime;++st_renewed_;
                    const auto last=st_last_end_.load();if(last>0 && wait_ret-last<per*3/4) SteamVrMeter::sleep_until(last+per*3/4);
                }
            }
            st_last_end_=cpu_time_ns();
        } catch(...) {}
    }
    std::string stale_json_() const {std::ostringstream o;o<<"{\"on\":"<<(steamvr_stale_renew?1:0)<<",\"checked\":"<<st_checked_.load()<<",\"renewed\":"<<st_renewed_.load()<<",\"stale_e\":"<<st_e_.load()<<",\"renew_discarded\":"<<st_discarded_.load()<<",\"gen_skipped_late\":"<<st_gen_skipped_late_.load()<<'}';return o.str();}
    std::string gt_json_() const {
        std::ostringstream o;o<<"{\"on\":"<<(gt_active_()?1:0)<<",\"ends\":"<<gt_ends_.load()<<",\"begins\":"<<gt_begins_.load()<<",\"discarded\":"<<gt_discarded_.load()<<",\"order_errors\":"<<gt_order_errors_.load()
         <<",\"short_waits\":"<<gt_short_waits_.load()<<",\"tripped\":"<<(gt_tripped_.load()?1:0)<<",\"trip_reason\":\""<<gt_trip_reason_.load()<<"\",\"ends_close\":"<<gt_ends_close_.load()<<",\"gen_dropped\":"<<gt_gen_dropped_.load()<<'}';
        return o.str();}
    /* a real frame's Begin/End on the calling (game) thread; a stall over one period drops the next generated frame */
    template<class F> XrResult gt_frame_call_(int kind,F&& f) {
        std::lock_guard<std::mutex> g(sw_gt_mutex_);
        if(!gt_logged_.exchange(true)) try {std::ostringstream t;t<<"steamvr game-thread submit on: game thread "<<std::this_thread::get_id()<<", frame thread "<<sw_thread_id_;refresh_log_(t.str().c_str());} catch(...) {}
        const std::int64_t period=pacer_.base>0?pacer_.base:(frame_.predictedDisplayPeriod>0?frame_.predictedDisplayPeriod:11'111'111);
        const auto from=cpu_time_ns();if(kind==2) {gt_note_end_(from);if(sw_real_wait_ns_>0 && from-sw_real_wait_ns_>=period) ++st_e_;st_last_end_=from;}   /* v1720: an E End whose cycle is a period old (not renewed here) */
        const XrResult r=f();const auto d=cpu_time_ns()-from;
        if(kind==2) ++gt_ends_;else ++gt_begins_;
        if(r==XR_FRAME_DISCARDED) {++gt_discarded_;gt_trip_("XR_FRAME_DISCARDED");}
        else if(r==XR_ERROR_CALL_ORDER_INVALID) {++gt_order_errors_;gt_trip_("XR_ERROR_CALL_ORDER_INVALID");}
        if(d>250'000'000) gt_trip_("frame call over 250 ms");
        if(d>period) {gt_drop_gen_.store(true);if(++gt_slow_run_>=3) gt_trip_("3 game-thread frame calls over one period");} else gt_slow_run_=0;   /* v1717 */
        return r;
    }
    bool sw_flow_{},sw_pinned_{};   // flow pacing active this frame
    std::uint64_t sw_hold_n_{},sw_hold_ns_sum_{},sw_hold_ns_max_{},sw_direct_n_{};   // 2026-12-06 (SV): real frames that waited >=0.5 ms in the collect/hold (count, sum, max), and the ones that did not (direct)
    // v1690 delivery A/B (VR menu row Frame delivery; vr-command.txt: slots variant N):
    // 0 as configured (v1692 default: layer pose = render pose, no replace / late / hole moves), 1 v1689's pose moves, 2 no generated frames (a missing
    // refresh repeats the last real frame), 3 reserved slots off (the pinned pacer). Status "delivery_ab".
    int delivery_variant{4};   /* v1721: E by default (headset v1720: E + Auto as smooth as VD); only the SteamVR one-thread path (sw_full_) reads it */std::uint64_t delivery_switches{};   // v1703: D (the pinned pacer) by default: headset v1702 slot mode showed real frames 1-6+ refreshes apart (judder, lag then snap); v1700's liked session was the pinned pacer
    int frame_delivery_knob{-1};   /* v1741: build/frame-delivery 0..6; -1 = the per-runtime default (E + Auto on every runtime since v1775) */
    bool free_run_off{};           /* v1741: build/no-free-run keeps the pinned cadence (delivery E) */
    bool free_run_unpaced{};       /* v1743: build/free-run-unpaced: G never sleeps the game onto a fill cadence (the real frame runs at its own
                                      rate and only the refreshes it misses are generated). A/B against the paced cadence, which is the default. */
    bool spacewarp_gen_cheap{};    /* v1747: build/free-run-cheap-gap: a gap frame is the cheap LateWarp (~1 ms stereo) instead of the full
                                      SpacewarpV2 pass (5 ms) in unpaced G, the TTWVR practice (their gap picture is a ~0.57 ms reprojection).
                                      No motion vectors: moving objects hold, depth-aware camera motion is kept. Full pass remains the fallback. */
    std::uint64_t cheap_gap_frames_{}, cheap_gap_refused_{};
    /* v1750: build/free-run-gen-half - gap frames (unpaced G) are rendered by the full SpacewarpV2 pass at half width/height and
       upscaled into the store, the TTWVR "fillhalf" practice (a ~4x cheaper pass). The upscale is one bilinear fullscreen draw. */
    bool gen_half_{};
    bool gen_own_queue_{};   /* v1753: build/free-run-own-queue - gap generation on the presenter's own device queue (OFF = the game-context path,
                                 which is what everything before v1753 did; delete the file to roll back at any time). */
    /* v1756 own-queue gap pass */
    std::unique_ptr<SpacewarpV2> sw_v2_own_;
    std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>,2> sw_own_target_,sw_own_game_;
    std::array<Microsoft::WRL::ComPtr<ID3D11RenderTargetView>,2> sw_own_rtv_;
    bool sw_own_copy_skip_{};
    std::uint64_t sw_own_v_{},own_queue_frames_{},own_queue_refused_{};
    std::array<std::uint64_t,6> gen_late_hist_{};std::uint64_t gen_late_n_{};   /* v1765: generated-frame readiness lateness histogram (see presenter loop) */
    bool pr_own_valid_{};
    std::uint64_t pr_own_fence_{};
    std::array<ID3D11Texture2D*,2> pr_own_colour_{},pr_own_depth_{},pr_own_motion_{},pr_own_rig_{};
    std::uint64_t gap_half_frames_{},gap_half_try_{},gap_half_ready_fail_{},gap_half_pass_fail_;
    std::array<std::int64_t,5> gap_half_info_{};   /* target format, width, height, misc flags, HRESULT of the failed half-target creation */
    bool gap_scale_ready_{};
    Microsoft::WRL::ComPtr<ID3D11Texture2D> gap_half_tex_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> gap_half_rtv_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> gap_half_srv_;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> gap_scale_vs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> gap_scale_ps_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> gap_scale_ss_;
    bool gap_half_blit_(ID3D11Device* device,ID3D11RenderTargetView* rtv,UINT w,UINT h) noexcept {
        try {
            if(!gap_scale_ready_) {
                static const char src[]=R"(
struct V{float4 p:SV_POSITION;float2 uv:TEXCOORD0;};
V VS(uint id:SV_VertexID){float2 uv=float2((id<<1)&2,id&2);V v;v.uv=uv;v.p=float4(uv*float2(2,-2)+float2(-1,1),0,1);return v;}
Texture2D<float4> Src; SamplerState Smp;
float4 PS(V v):SV_TARGET{return Src.SampleLevel(Smp,v.uv,0);}
)";
                auto compile=[&](const char* entry,const char* profile) {Microsoft::WRL::ComPtr<ID3DBlob> b,e;if(FAILED(D3DCompile(src,sizeof src-1,"D2VR gap half",nullptr,nullptr,entry,profile,D3DCOMPILE_ENABLE_STRICTNESS|D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&b,&e))) return Microsoft::WRL::ComPtr<ID3DBlob>{};return b;};
                auto v=compile("VS","vs_5_0"),p=compile("PS","ps_5_0");if(!v || !p) return false;
                if(FAILED(device->CreateVertexShader(v->GetBufferPointer(),v->GetBufferSize(),nullptr,&gap_scale_vs_)) ||
                   FAILED(device->CreatePixelShader(p->GetBufferPointer(),p->GetBufferSize(),nullptr,&gap_scale_ps_))) return false;
                D3D11_SAMPLER_DESC sd{};sd.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;sd.AddressU=sd.AddressV=sd.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;sd.MaxLOD=D3D11_FLOAT32_MAX;
                if(FAILED(device->CreateSamplerState(&sd,&gap_scale_ss_))) return false;
                gap_scale_ready_=true;
            }
            if(!gap_half_srv_) return false;
            context_->OMSetRenderTargets(1,&rtv,nullptr);
            D3D11_VIEWPORT vp{};vp.TopLeftX=0;vp.TopLeftY=0;vp.Width=static_cast<float>(w);vp.Height=static_cast<float>(h);vp.MaxDepth=1;
            context_->RSSetViewports(1,&vp);
            ID3D11ShaderResourceView* srvs[]{gap_half_srv_.Get()};ID3D11SamplerState* smps[]{gap_scale_ss_.Get()};
            context_->PSSetShaderResources(0,1,srvs);context_->PSSetSamplers(0,1,smps);
            context_->VSSetShader(gap_scale_vs_.Get(),nullptr,0);context_->PSSetShader(gap_scale_ps_.Get(),nullptr,0);
            context_->IASetInputLayout(nullptr);context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            context_->Draw(3,0);
            ID3D11ShaderResourceView* none=nullptr;context_->PSSetShaderResources(0,1,&none);
            return true;
        } catch(...) {return false;}
    }
    bool gap_half_ready_(ID3D11Device* device,const D3D11_TEXTURE2D_DESC& td,DXGI_FORMAT fmt) noexcept {
        try {
            if(!gap_half_tex_) {
                D3D11_TEXTURE2D_DESC h=td;h.Width=std::max<UINT>(1,td.Width/2);h.Height=std::max<UINT>(1,td.Height/2);h.MipLevels=1;h.ArraySize=1;h.Usage=D3D11_USAGE_DEFAULT;
                h.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;h.CPUAccessFlags=0;h.MiscFlags=0;
                /* v1752: use the resolved view format (the pool/swapchain target can be TYPELESS; a nullptr view desc then fails). */
                h.Format=fmt;
                gap_half_info_[0]=h.Format;gap_half_info_[1]=td.Width;gap_half_info_[2]=td.Height;gap_half_info_[3]=td.MiscFlags;
                HRESULT hr=device->CreateTexture2D(&h,nullptr,&gap_half_tex_);
                if(FAILED(hr)) {gap_half_info_[4]=hr;return false;}
                hr=device->CreateRenderTargetView(gap_half_tex_.Get(),nullptr,&gap_half_rtv_);
                if(FAILED(hr)) {gap_half_info_[4]=hr;gap_half_tex_.Reset();return false;}
                hr=device->CreateShaderResourceView(gap_half_tex_.Get(),nullptr,&gap_half_srv_);
                if(FAILED(hr)) {gap_half_info_[4]=hr;gap_half_tex_.Reset();gap_half_rtv_.Reset();return false;}
                gap_half_info_[4]=0;
            }
            return gap_half_rtv_ && gap_half_srv_;
        } catch(...) {return false;}
    }
    bool delivery_default_done_{}; /* v1741: the startup default was decided this session; the menu row overrides it afterwards */
bool dv_base_saved_{};bool dv_base_replace_{},dv_base_pacing_{};
    bool slot_gen_on{true};
    // v1690 prediction drift: the head and grips located for a display time, located again one Present later for the SAME display time.
    // The difference is how much the runtime's prediction moved in one frame (noise of a long horizon shows here as hand / image shake).
    XrTime pd_display_{};XrPosef pd_head_{};std::array<XrPosef,2> pd_hand_{};std::array<bool,2> pd_hand_ok_{};std::int64_t pd_located_at_{};
    std::array<std::array<float,512>,4> pd_ring_{};std::uint64_t pd_n_{};std::array<float,512> pd_horizon_{};
    static float pd_mm_(const XrPosef& a,const XrPosef& b) noexcept {const float x=a.position.x-b.position.x,y=a.position.y-b.position.y,z=a.position.z-b.position.z;return 1000.f*std::sqrt(x*x+y*y+z*z);}
    static float pd_deg_(const XrPosef& a,const XrPosef& b) noexcept {const float d=std::fabs(a.orientation.x*b.orientation.x+a.orientation.y*b.orientation.y+a.orientation.z*b.orientation.z+a.orientation.w*b.orientation.w);return 2.f*std::acos(std::min(1.f,d))*57.29578f;}
    void pred_drift_sample_() noexcept {
        try {
            if(!views_valid_ && !(located_view_flags_&XR_VIEW_STATE_POSITION_VALID_BIT)) {pd_display_=0;return;}
            std::array<XrSpaceLocation,2> hand{};std::array<bool,2> hand_ok{};
            const auto locate_hands=[&](XrTime t) {for(unsigned side=0;side<2;++side) {hand[side]={XR_TYPE_SPACE_LOCATION};
                hand_ok[side]=hand_spaces_[0][side]!=XR_NULL_HANDLE && XR_SUCCEEDED(xrLocateSpace(hand_spaces_[0][side],local_,t,&hand[side])) && (hand[side].locationFlags&XR_SPACE_LOCATION_POSITION_TRACKED_BIT);}};
            if(pd_display_ && locate_display_time_-pd_display_<200'000'000) {   // the previous frame's display time, located again now
                XrViewLocateInfo li{XR_TYPE_VIEW_LOCATE_INFO};li.viewConfigurationType=XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;li.displayTime=pd_display_;li.space=local_;
                XrViewState vs{XR_TYPE_VIEW_STATE};std::array<XrView,2> v{{{XR_TYPE_VIEW},{XR_TYPE_VIEW}}};uint32_t c{};
                if(XR_SUCCEEDED(xrLocateViews(session_,&li,&vs,2,&c,v.data())) && c==2) {
                    const auto i=static_cast<std::size_t>(pd_n_%512);pd_ring_[0][i]=pd_mm_(v[0].pose,pd_head_);pd_ring_[1][i]=pd_deg_(v[0].pose,pd_head_);
                    locate_hands(pd_display_);float h=-1;for(unsigned side=0;side<2;++side) if(hand_ok[side] && pd_hand_ok_[side]) h=std::max(h,pd_mm_(hand[side].pose,pd_hand_[side]));
                    pd_ring_[2][i]=h;pd_ring_[3][i]=static_cast<float>(cpu_time_ns()-pd_located_at_)*1e-6f;pd_horizon_[i]=static_cast<float>(pd_display_-pd_located_at_)*1e-6f;++pd_n_;}
            }
            pd_display_=locate_display_time_;pd_head_=views_[0].pose;pd_located_at_=locate_cpu_time_;
            locate_hands(pd_display_);for(unsigned side=0;side<2;++side) {pd_hand_ok_[side]=hand_ok[side];pd_hand_[side]=hand[side].pose;}
        } catch(...) {}
    }
    std::string pred_drift_json_() const {
        const std::size_t n=static_cast<std::size_t>(std::min<std::uint64_t>(pd_n_,512));if(!n) return "{\"n\":0}";
        const auto pct=[&](std::size_t k,bool skip_neg) {std::vector<float> v;for(std::size_t i=0;i<n;++i) {const float x=k<4?pd_ring_[k][i]:pd_horizon_[i];if(!skip_neg || x>=0) v.push_back(x);}
            if(v.empty()) return std::string("[0,0]");std::sort(v.begin(),v.end());char t[64];std::snprintf(t,sizeof t,"[%.2f,%.2f]",v[v.size()/2],v[std::min(v.size()-1,v.size()*9/10)]);return std::string(t);};
        return "{\"n\":"+std::to_string(pd_n_)+",\"head_mm\":"+pct(0,false)+",\"head_deg\":"+pct(1,false)+",\"hand_mm\":"+pct(2,true)+",\"gap_ms\":"+pct(3,false)+",\"horizon_ms\":"+pct(4,false)+"}";
    }
    // v1692: the probe hands its knobs in every Present (set_slot_knobs); the variant applies on top of them, so the menu choice holds
    // (v1691 wrote the members directly and the next Present's knob copy undid B's re-place off and D's pacer).
    void set_slot_knobs(bool pacing,bool replace) noexcept {
        if(dv_base_saved_ && pacing==dv_base_pacing_ && replace==dv_base_replace_) return;
        dv_base_saved_=true;dv_base_pacing_=pacing;dv_base_replace_=replace;apply_delivery_();}
    bool slot_open_send() const noexcept {return delivery_variant!=1 && !slot_legacy_send;}   // v1698 submit at open (docs/research/V1698-OVERNIGHT-PLAN.md): B = the previous behaviour
    std::string submit_json_() const {   // v1698: percentiles from the 0.25 ms histogram, bin upper edge
        const auto pc=[&](double q) {std::uint64_t need=static_cast<std::uint64_t>(std::ceil(q*static_cast<double>(sl_sub_n_))),c=0;for(std::size_t i=0;i<sl_sub_hist_.size();++i) {c+=sl_sub_hist_[i];if(c>=need && c) return 0.25*static_cast<double>(i+1);}return 20.25;};
        const auto n=std::max<std::uint64_t>(sl_sub_n_,1);std::ostringstream o;
        o<<"{\"n\":"<<sl_sub_n_<<",\"p50_ms\":"<<pc(.5)<<",\"p99_ms\":"<<pc(.99)<<",\"p995_ms\":"<<pc(.995)<<",\"max_ms\":"<<static_cast<double>(sl_sub_max_ns_)/1e6<<",\"over3\":"<<sl_sub_over3_<<",\"skips_per_k\":"<<1000.*static_cast<double>(sl_skips_)/static_cast<double>(std::max<std::uint64_t>(sl_c_.slots,1))<<",\"stages_us\":["<<sl_stage_sum_us_[0]/n<<','<<sl_stage_sum_us_[1]/n<<','<<sl_stage_sum_us_[2]/n<<','<<sl_stage_sum_us_[3]/n<<"],\"stall_misses\":"<<sl_fc_.stall_misses<<",\"staged\":["<<sl_staged_n_<<','<<sl_staged_used_<<','<<sl_staged_miss_<<"]}";return o.str();}
    int slot_cutoff_now_() const noexcept {return slot_cutoff_pct;}   // v1698: reservations keep the v1697 grid (lab 72 Hz truth: aiming them at the slot opening put real and generated frames 8 deg off during turns, gross 487 of 710 vs 76)
    void apply_delivery_() noexcept {   // A as configured, B v1689's pose moves, C no generated frames, D the pinned pacer
        const int v=delivery_variant;const bool moves=dv_base_replace_;   // v1695: B = real frames as drawn (v1694), no longer the layer move
        slot_replace=moves;slot_late_move=moves||slot_hold_move;slot_gen_on=v!=2;slot_pacing=v>=3?false:dv_base_pacing_;}
    void set_delivery_variant(int v) noexcept {
        v=((v%8)+8)%8;
        if(!dv_base_saved_) {dv_base_saved_=true;dv_base_replace_=slot_replace;dv_base_pacing_=slot_pacing;}
        const bool changed=delivery_variant!=v;
        delivery_variant=v;apply_delivery_();++delivery_switches;settings_.set_delivery(v);delivery_default_done_=true;   /* v1741: an explicit choice wins over the startup default */
        /* v1775: the G presenter is unpaced and must not leave its Auto cadence in the pin state E/D read next. */
        if(changed) {pacer_.pin_restart();pacer_.pin_prev_display_=0;}
        try {refresh_log_(("delivery A/B: variant "+std::to_string(v)).c_str());} catch(...) {}
    }
    bool slot_pacing{},slot_replace{true},slot_priority{};   /* slot_priority: knob build/slot-high-priority (v1675 default on: heavy sim real frames 83 -> 65 fps with it and the pace change) */int slot_guard_pct{97},slot_cutoff_pct{50};   // slot_replace (stage 6; knob build/slot-no-replace: off): real frames re-placed to their slot by pose   // 2026-12-08 reserved slots (knobs build/slot-pacing, slot-guard, slot-cutoff)
    inline static std::int64_t (*lab_slot_done_ns)(std::int64_t posted)=nullptr;   // lab: when a real frame posted at `posted` is finished (no own device)
    bool steamvr_queued_real{true};   // 2026-12-05 (step 2): knob build/no-steamvr-queued-real turns it off (dxgi_probe.cpp); the lab sets it directly
    std::uint64_t spacewarp_q_queued{},spacewarp_q_same_slot{},spacewarp_q_pdt_miss{},spacewarp_q_backpressure{},spacewarp_q_cancelled{},spacewarp_q_gen_dropped{};
    std::uint64_t spacewarp_q_end_failed{},spacewarp_q_uncopyable{};
    std::array<std::uint64_t,5> spacewarp_q_wait_hist{},spacewarp_slot_src{};   // the queue's payload wait [<0.5 <2 <4 <8 >=8 ms]; real frames by slot source [own wait, claimed, hold taken, late slot, queued]
    // 2026-12-05 (Fable 5.2, SteamVR variable): the Present's slot block per real frame [<0.5 <2 <4 <8 <12 >=12 ms], its fence wait [n, us sum, max],
    // half-rate frames with variable on / off, and variable's switches [off, on]
    std::array<std::uint64_t,6> spacewarp_block_hist{};std::uint64_t spacewarp_fence_waits{},spacewarp_fence_us_sum{},spacewarp_fence_us_max{};
    std::array<std::uint64_t,2> spacewarp_variable_frames{},spacewarp_variable_switches{};
    // lab (tests/spacewarp_variable_xr_check.cpp): the play space (world-from-local) each displayed frame shows; generated or real
    inline static void (*observe_real)(XrTime rendered,XrTime displayed)=nullptr;   // SV round 5 (lab): a real frame ended; the display time its image was rendered for, and the one it is submitted for
    inline static void (*observe_shown)(XrTime display,const SwRigid& play,bool generated)=nullptr;
    inline static void (*observe_content)(XrTime content,XrTime display)=nullptr;   /* presenter: the content time (packet target display / generated slot) of a shown refresh */
    inline static void (*observe_choice)(XrTime display,int kind,XrTime content)=nullptr;   /* lab: 0 real, 1 generated, 2 repeat; content time */
    SwRigid sw_shown_{},sw_real_shown_{};
    spacewarp_variable::SlotOpening sw_opening_{};spacewarp_variable::Line sw_turn_line_{},sw_walk_line_{};  // the turn by real time, the walk by game time
    bool spacewarp_retarget{true};  // build/no-spacewarp-retarget: real frames as drawn (v1576)
    bool sw_variable_on_{true};std::int64_t sw_variable_off_at_{};
    double sw_clock_prev_yaw_{},sw_clock_prev_dg_{};std::array<double,2> sw_clock_rate_{},sw_clock_err_{};std::array<std::uint64_t,2> sw_clock_n_{};
    std::uint64_t spacewarp_old_slots{},spacewarp_pose_only{},spacewarp_pose_shown{};
    bool sw_retargeted_{};std::uint64_t spacewarp_retargeted{},spacewarp_not_needed{},spacewarp_line_frames{};
    bool spacewarp_enabled{},spacewarp_always{};
    // 2026-11-29 truth mode (build/spacewarp-truth; docs/SPACEWARP-NATIVE-QUALITY-PLAN.md 5.3): the pacer stays at the full rate, every real frame
    // still generates the next slot exactly as production does, but into an off-screen target that is never submitted; `spacewarp capture N`
    // then saves per eye the source R (sw-truth-NN-eE-source), the generated frame (-predicted) and the real frame rendered for that same slot
    // (-truth), scored by tools/spacewarp_truth_score.py. In the sim (build/sim-pose-time) the located poses are the script's, so predicted =
    // oracle there; on a headset it includes the runtime's prediction.
    bool spacewarp_truth{};std::uint64_t spacewarp_truth_frames{},spacewarp_truth_saved{},spacewarp_truth_missed{},spacewarp_truth_irregular{};
    std::uint64_t spacewarp_generated{},spacewarp_submitted{},spacewarp_late{},spacewarp_unusable{},spacewarp_failures{},spacewarp_cuts{};
    // which line counted each failure (headset v1680: 650 failures, one per real frame in slot mode, none in the simulator) and the last exception text
    std::array<std::pair<int,std::uint64_t>,6> sw_fail_sites_{};std::string sw_fail_what_;int sl_gen_fail_run_{};bool sl_gen_broken_{};int sl_pools_{kChainPools};int sl_pool_cap_{kChainPools};std::uint64_t sl_pool_yields_{};
    void sw_fail_what(const char* w) noexcept {try {sw_fail_what_=w?w:"?";for(auto& c:sw_fail_what_) if(c=='"' || c=='\\' || c<32) c='_';} catch(...) {}}
    void sw_fail_(int line) noexcept {++spacewarp_failures;for(auto& f:sw_fail_sites_) if(f.first==line || !f.first) {f.first=line;++f.second;return;}}
    std::uint64_t spacewarp_held_far_eyes{};  // v1418: generated eyes that had their previous real frame (the held-far-part rule on)
    std::uint64_t spacewarp_mover_eyes{};  // v1426: generated eyes with a motion texture (movers extrapolated)
    std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>,2> sw_motion_srv_{};std::array<ID3D11Texture2D*,2> sw_motion_key_{};  // v1426
    // v1419: why generated frames were late: the game frame came back too near the real frame's slot (late_wait), or the runtime's wait
    // already gave a later slot (late_slot); and generated eyes with a weapon body (weapon_eyes)
    std::uint64_t spacewarp_late_wait{},spacewarp_late_slot{},spacewarp_weapon_eyes{};
    // v1583 (step 3, docs/research/STEAMVR-SAFE-SUBMIT.md section 17): on SteamVR (own device) the waiting thread makes EVERY frame call: it sends
    // the generated frame itself at its slot, and the render thread hands it the real frame's wait, begin and end (and waits for each).
    // SteamVR's rule (v1453: frame calls from two threads broke its timing) holds, and the render thread never blocks in a generated
    // frame's calls. On by default (lab with SteamVR's measured call costs: more real frames, fewer empty slots, steadier turns than the inline
    // path); build/no-xr-frame-thread: the inline path (v1582). The lab forces it with spacewarp_force_one_thread (LAB_ONE_THREAD).
    bool spacewarp_one_thread{true},spacewarp_force_one_thread{};std::uint64_t spacewarp_one_thread_calls{},spacewarp_one_thread_ends{},spacewarp_one_thread_taken{},spacewarp_one_thread_repeats{};
    // v1600: SteamVR one thread: present() takes no slot before the game's own GPU work of the frame has finished. Knob build/steamvr-finished-frame, default off.
    bool steamvr_finished_gate{};std::uint64_t ready_waits{},ready_wait_us_sum{},ready_wait_us_max{},ready_timeouts{},repeats_in_gate{};
    inline static bool (*lab_gpu_done)()=nullptr;   // lab: stands in for the fence's GetData
    inline static std::atomic<bool> lab_real_end{};inline static std::atomic<int> lab_slot_kind{};   // lab: slot End shows 1 real, 2 generated, 3 a repeat (hole)   // lab: true while the real frame's xrEndFrame runs
    bool spacewarp_thread{true};  // v1420: submit generated frames from their own thread (build/spacewarp-no-thread: the v1419 path)
    bool wrist_watch_force{};  // v1442: dev command `watch on|off` (sims: the watch held in view, its cluster composed every frame)
    // v1440 (user: "SteamVR - can we fix it?"; the user's v1438 SteamVR session: 17 % of generated frames late): where the runtime refuses
    // the waiting thread (SteamVR: its xrWaitFrame queues GPU work on the game's device), the render thread itself waits for the generated
    // frame's slot, begins and ends it at its first safe point after the slot opens (one display period after the real frame's wait),
    // inside an isolated context state (ContextState::Scope), instead of at the next Present (late whenever a game frame runs long).
    // build/spacewarp-no-inline: the v1419 path.
    // v1441 (user, SteamVR on v1440: "the interface on the wrist blinks during frame generation"): OFF by default, opt-in build/spacewarp-inline.
    // At a safe point SteamVR's own D3D11 calls pass through the mod's hooks in the middle of the mod's HUD capture and wrist-watch
    // composition (the watch's cluster blits were rejected 3,196 times in that session, 0 on v1438 SteamVR and 0 on VDXR), so parts of the
    // watch came and went. The narrower late cutoff (below, sw_inline_mode_) stays on for every runtime without the waiting thread.
    // v1444 (user's SteamVR session on v1443, Always: 7,616 of 20,280 generated frames late, 38 %; the compositor got 69 frames/s): ON again
    // (build/spacewarp-no-inline: off), but no longer inside the game's D3D11 sequences. The frame goes out from the main thread's own
    // waits (job_wake idle points): the due time often falls in the game side, which makes no D3D11 call, so v1440's D3D11 safe points
    // found the slot open on ~2 % of frames, while the main thread waits on its job threads ~49 times per gameplay frame in both sides
    // (docs/ENGINE-DIG-NOTES.md). A main-thread wait that would outlast the due time waits for its object or the due time, and the probe
    // submits at the due time with its hooks told that SteamVR's D3D11 calls are not the game's (XrGraphicsScope, which v1440's safe
    // point lacked: the likely cause of the watch's rejects). A frame whose Present comes before the due time goes out there, as before.
    // v1445: the job-wait points are gone. They froze the user's game twice on SteamVR (main thread in SteamVR's xrEndFrame -> d3d11 ->
    // driver, an engine render-graph worker waiting on d3d11's lock: render-side waits overlap the workers' immediate-context use). The
    // frame goes out only at Present time, where all of the mod's runtime calls have always run: the start of the Present hook (already
    // due) and present()'s GPU fence wait (due while the GPU finishes the last submit).
    // v1450 (opt-in build/spacewarp-safe-mid; src/spacewarp_safe_mid.hpp, docs/research/STEAMVR-SAFE-SUBMIT.md): also at safe mid-frame
    // points of the main thread, with the engine's immediate-context lock held: a render graph's wait return (the graph's drains are over),
    // the game side's job waits, its end and the render side's entry. Never inside a render graph.
    bool spacewarp_inline{true},spacewarp_force_inline{},sw_inline_mode_{};std::uint64_t spacewarp_inline_frames{},spacewarp_inline_late{};
    std::uint64_t spacewarp_steam_gone{},spacewarp_steam_resets{},spacewarp_steam_aimed{};   // v1581 SteamVR
    std::uint64_t spacewarp_steam_calls{};std::array<std::uint64_t,2> spacewarp_steam_begin_us{},spacewarp_steam_end_us{};std::int64_t sw_inline_spent_ns_{};   // v1582
    std::uint64_t spacewarp_grid_handoffs{};  // v1451: late inline frames whose handed slot set the next due time from SteamVR's slot grid
    inline static std::atomic<bool> spacewarp_inline_pending{false};  // a generated frame waits for its due time (dxgi_probe spacewarp_wait_point)
    inline static std::atomic<std::int64_t> spacewarp_inline_due{0};  // v1444: that time (cpu_time_ns), read by the main thread's waits
    // v1444: at the wait points, how long the runtime's xrWaitFrame took and how long after the due time it was called (us)
    std::uint64_t spacewarp_inline_wait_us_max{},spacewarp_inline_wait_us_sum{},spacewarp_inline_after_us_max{},spacewarp_inline_after_us_sum{},spacewarp_inline_measured{};
    bool spacewarp_inline_path() const noexcept {return spacewarp_inline && sw_thread_checked_ && !sw_thread_ok_;}  // v1444: the runtime refused the thread
    std::uint64_t spacewarp_fence_frames{};  // v1444: inline frames sent while present() waited for the GPU fence (GPU-bound)
    const char* spacewarp_thread_why="";bool spacewarp_mt_was{};  // v1420: why the thread is not used; whether the device was protected already
    double spacewarp_cut_m{},spacewarp_cut_deg{};  // v1420 diagnostics: the play-space step of the last locomotion cut
    std::uint64_t spacewarp_stuck{};  // v1421: Presents that skipped their XR frame because the thread's frame had not come back within 1 s
    // v1422: a generated frame's slot is open and the render thread must begin/end it (read by dxgi_probe's immediate-context hooks)
    inline static std::atomic<bool> spacewarp_due{false};
    // v1422: generated frames ended at a safe point inside the game's frame vs at the start of the next present(); the time from the slot
    // opening (the thread's wait returning) to the frame's end, last and largest (us)
    std::uint64_t spacewarp_safe_frames{},spacewarp_fallback_frames{},spacewarp_due_us_last{},spacewarp_due_us_max{};
    std::array<std::array<std::uint64_t,6>,2> spacewarp_due_hist{};   // v1548: [safe point, fallback][<3 <6 <9 <12 <16 >=16 ms]
    // v1422: called by the probe's immediate-context hooks on the game's render thread, between two of the game's own calls
    void spacewarp_safe_point() noexcept {
        if(const auto at=spacewarp_due_at.load(std::memory_order_relaxed);at && !spacewarp_variable::due_now(cpu_time_ns(),at)) return;  // variable rate: the real frame may still claim the slot
        if(!sw_in_present_) submit_due_spacewarp_(false);}  // v1444: the inline frame no longer goes out here
    // v1444: called by the probe on the game's render thread inside an XrGraphicsScope (v1445: only at the start of the Present hook;
    // v1450: also at the safe mid-frame points of build/spacewarp-safe-mid, src/spacewarp_safe_mid.hpp, with the engine lock held)
    void spacewarp_wait_point(unsigned point=safe_mid::present_start) noexcept {if(!sw_in_present_) submit_inline_spacewarp_(point);}
    std::int64_t sw_real_wait_ns_{},sw_inline_due_ns_{},sw_handed_wait_ns_{};std::string sw_inline_fault_;
    unsigned sw_point_{safe_mid::present_start};bool sw_mid_armed_{};  // v1450: where the inline frame is being sent; armed for safe_mid's record
    // v1440: the pending generated frame, at a safe point once its slot is open (spacewarp_inline)
    void submit_inline_spacewarp_(unsigned point=safe_mid::present_start) noexcept {
        if(!spacewarp_inline_pending.load(std::memory_order_acquire)) return;
        if(!sw_pending_) {spacewarp_inline_pending.store(false,std::memory_order_relaxed);return;}
        if(cpu_time_ns()<sw_inline_due_ns_) return;
        spacewarp_inline_pending.store(false,std::memory_order_relaxed);
        sw_point_=point;
        try {
            // v1456: on the own device the runtime's calls never touch the game's context, and the send may run inside a render graph,
            // where the engine's workers use that context: no state swap on it then
            const auto spent_from=cpu_time_ns();
            if(own_device_active_) submit_spacewarp_(true);
            else {ContextState::Scope graphics_scope(graphics_state_);submit_spacewarp_(true);}
            sw_inline_spent_ns_+=cpu_time_ns()-spent_from;   // v1582: idle for the pacer (a send inside the frame's work)  // the runtime's calls never change the game's pipeline state mid-frame
        } catch(const std::exception& e) {sw_inline_fault_=e.what();if(sw_inline_fault_.empty()) sw_inline_fault_="error";
        } catch(...) {sw_inline_fault_="error";}
        sw_point_=safe_mid::present_start;
    }
    // v1450: the inline frame's outcome for safe_mid (only frames armed on the inline path; the Present-time points too, for comparison)
    void record_mid_(unsigned outcome,std::int64_t now,std::int64_t wait_start,std::int64_t wait_ns,std::int64_t call_start,unsigned point) noexcept {
        if(!sw_mid_armed_) return;
        sw_mid_armed_=false;
        safe_mid::record(static_cast<safe_mid::Point>(point),static_cast<safe_mid::Outcome>(outcome),now,(wait_start?wait_start:now)-sw_inline_due_ns_,wait_ns,now-call_start);
    }
    // v1421 (user, headset v1420: "while walking or running the arm freezes for a second as I swing it, then comes back"): per grip, the
    // focused input samples, those without a valid pose (the hand is then not driven), the longest such run, and those valid but only
    // inferred (not optically tracked)
    std::array<std::uint64_t,2> grip_samples{},grip_invalid_samples{},grip_inferred_samples{};std::array<std::uint64_t,2> grip_invalid_longest_ms{};
    std::array<std::uint64_t,2> grip_invalid_since_{};
    std::uint64_t grip_sample_gap_max_ms{},last_grip_sample_ms_{};  // v1423: the longest gap between two tracked controller samples (focused)
    std::string hands_brief_json() const {
        std::ostringstream o;
        o<<"{\"samples\":["<<grip_samples[0]<<','<<grip_samples[1]<<"],\"invalid\":["<<grip_invalid_samples[0]<<','<<grip_invalid_samples[1]
         <<"],\"invalid_longest_ms\":["<<grip_invalid_longest_ms[0]<<','<<grip_invalid_longest_ms[1]<<"],\"inferred\":["<<grip_inferred_samples[0]<<','<<grip_inferred_samples[1]
         <<"],\"sample_gap_max_ms\":"<<grip_sample_gap_max_ms<<"}";
        return o.str();
    }
    std::mutex& dxgi_gate() noexcept {return sw_dxgi_gate_;}
    // v1420: set by the probe before it constructs a GameXr: spacewarp with its submit thread is wanted. The constructor then switches D3D11
    // multithread protection on (VDXR or the simulator only), before the probe installs its context hooks (spacewarp_thread_ready_).
    inline static bool d3d_protection_wanted{};
    // v1453 (build/xr-own-device; src/xr_own_device.hpp): the session on the mod's own D3D11 device. 0 off ("off"), 1 every runtime
    // except Virtual Desktop (whose own runtime never touches the game's device), 2 every runtime (the simulator, tests), 3 SteamVR only
    // (v1457: the probe's default, no file; headset-tested on SteamVR only). Read once, at construction, before the session is created.
    // The member stays 0 for fixtures that set nothing.
    inline static int own_device_wanted{0};
    // v1453, the fallback: an image the own device cannot mirror, or two own-device sessions in a row that close before
    // own_device_proving_frames real frames ended (a runtime or driver that fails with it), turn the own device off for the rest of the
    // game's run; the next sessions bind the game's device, as before (the status says why). A session that ends that many frames on the
    // own device proves it and clears the strikes. Present thread only (sessions are made and closed there).
    inline static int own_device_strikes{0};
    inline static std::string own_device_blocked{};
    static constexpr std::uint64_t own_device_proving_frames=900;  // 10 s at 90 Hz
    XrOwnDevice own_;bool own_device_active_{};std::string own_device_why_{"off"};std::uint64_t own_frames_ended_{};
    // v1456: the runtime's frame timing watchdog (any runtime). SteamVR can stop advancing its predicted display time for good: in the
    // v1455 session, after a 1.3 s stall, every xrWaitFrame returned the last display time plus 2 ns until the game closed (1,295 frames)
    // and SteamVR showed its own timed-out scene. While a real frame's display time is under half a period after the last one, no frame
    // is generated; after 30 such frames and 1.5 s the session is recreated (a recovery: about a second of black instead of no picture),
    // at most 3 times per game run. Present thread only.
    XrTime last_real_display_{};std::uint64_t timing_stall_run_{};std::int64_t timing_stall_since_{};bool runtime_timing_stalled_{};
    std::uint64_t runtime_timing_stalls{},runtime_timing_stall_frames{};
    inline static std::uint64_t runtime_timing_recoveries{};
    void watch_runtime_timing_(XrTime display) {
        const std::int64_t period=pacer_.base>0?pacer_.base:(frame_.predictedDisplayPeriod>0?frame_.predictedDisplayPeriod:11'111'111);
        const XrTime last=last_real_display_;last_real_display_=display;
        if(gt_active_() && last && frame_.shouldRender) {if(display-last<period/2) {++gt_short_waits_;if(++gt_short_run_>=3) gt_trip_("3 Waits under half a period apart");} else gt_short_run_=0;}
        if(!last || !frame_.shouldRender || display-last>=period/2) {timing_stall_run_=0;runtime_timing_stalled_=false;return;}
        const auto now=cpu_time_ns();
        if(!timing_stall_run_++) {timing_stall_since_=now;++runtime_timing_stalls;}
        ++runtime_timing_stall_frames;runtime_timing_stalled_=true;
        if(timing_stall_run_>=30 && now-timing_stall_since_>=1'500'000'000 && runtime_timing_recoveries<3) {
            ++runtime_timing_recoveries;timing_stall_run_=0;
            throw XrSessionFault("XR runtime frame timing stopped advancing ("+std::to_string(display-last)+" ns per frame); recreating the session");
        }
    }
    std::uintptr_t chain_key_(XrSwapchain chain) const noexcept {return reinterpret_cast<std::uintptr_t>(chain);}
    std::uint64_t spacewarp_thread_frames{},spacewarp_thread_lead_us{};  // v1420: frames the thread submitted; their last lead on the next Present (us)
    std::array<SpacewarpWeaponLocal,2> spacewarp_weapon{};  // v1419: each hand's weapon body (dxgi_probe, every Present)
    // v1418 diagnostics (dxgi_probe, build knobs): a palm reach other than hand_own_radius (spacewarp-palm-reach, metres; 0 = default: the
    // sim check shrinks it so the moving hand itself must be found by the held-far-part rule), the rule off (spacewarp-no-held-far), and
    // the pixels it took tinted (spacewarp-tint-held)
    double spacewarp_palm_reach{};bool spacewarp_held_far{true},spacewarp_tint_held{};
    // v1534: a hand drawn off its controller (WarpCamera::drawn_bits) moves by its drawn grip's step (build/spacewarp-raw-hands = the controller's)
    bool spacewarp_drawn_step{true};std::array<std::uint64_t,2> spacewarp_drawn_steps{};
    // v1549 (user, headset v145853: "when I bring my hands to my body there are very many artifacts; picking up a mine, incredibly many, and the
    // whole image trembles much more"; Fable 5.2 on the trace: at the body the drawn hand moves 5.1 mm a real frame against its controller, 14.6
    // p90 (arm collision, the hand on the body: not the reach clamp), and its drawn step, extrapolated, put the hand and its palm bubble 11 mm a
    // generated frame where the controller moved 3.2): an empty hand takes its drawn step only while its offset from the controller holds
    // (spacewarp_offset_steady_m a real frame), else the controller's. Weapon hands (the steadying filter) and reach-clamped hands keep their drawn
    // step. Per eye and side: the last offset; status offset_gated
    struct SwHandOff {bool valid{};SwRigid off;std::uint64_t frame{};};std::array<std::array<SwHandOff,2>,2> sw_hand_off_{};
    double spacewarp_offset_steady_m{.0015};std::array<std::uint64_t,2> spacewarp_offset_gated{};   // v1550: 1.5 mm (3 in v1549; at the body the offset moved 0.7 mm median, 4-5 p90)
    // 2026-11-29 (truth mode, DOTO sim t1: a hand reaching for the belt landed off its real place in every generated frame, the defect area
    // the arm and hand: the drawn hand trails its controller through the IK and smoothing, and generated frames moved it by the controller's
    // step): every tracked hand takes its drawn grip's own step since the previous real frame (build/spacewarp-drawn-all; A/B in the truth runs)
    bool spacewarp_arm_segments{};std::array<std::uint64_t,2> spacewarp_elbow_eyes{};   // 2026-11-29 (arm segments): opt-in, build/spacewarp-arm-segments (truth t4: no gain)
    bool spacewarp_loco_newest{false};std::uint64_t spacewarp_loco_newest_n{};
    bool spacewarp_turn_display{true};std::uint64_t spacewarp_turn_display_n{};   // v1573: turn share by display time (build/turn-game-time = off)   // 2026-11-29 (locomotion); build/spacewarp-loco-average = off
    // 2026-11-29 (game clock, game_clock.hpp): locomotion, movers and legs step in GAME time; target 0 auto (truth mode: the next real frame's
    // whole ticks, else the smooth timeline), 1 smooth, 2 whole ticks. spacewarp_trace: sw-trace.csv, one row a real frame (eye 0).
    // 2026-11-29 (Fable 5.2; per-frame traces: the drawn hand's next step is predicted better by the controller's located step in DOTO
    // (3.8 vs 5.1 mm) and by its own last step in D2 (2.5 vs 3.0 mm), where the reach clamp and contacts pull it off the controller):
    // each hand blends the two by the inverse variance of their errors against what the next real frame drew (learned on eye 0, once a
    // real frame; offline on both traces this was the best or near-best predictor). build/spacewarp-no-hand-blend: the drawn step alone.
    // 2026-11-29 (D2 paired pc5a: the position-only learner rated the controller well while the reach clamp also turned the drawn hand: the
    // fingers landed wrong, 12/0 worse than the drawn step on reaches): each prediction is the whole rigid pose, scored at the grip's
    // origin and 8 cm along each of its axes, so a wrong turn counts where the fingers are
    // 2026-11-29: s_ab/s_bb running means of (truth - drawn).(controller - drawn) and |controller - drawn|^2 over the scored points: the blend
    // weight that minimises the blend's own error (e_rep/e_ctl: the two predictions' mean squared errors, status and trace only)
    // clamped: the reach clamp held the hand when the predictions were made (not scored: the blend leaves such a hand to its drawn step)
    struct SwHandLearn {bool have{},preds{},clamped{};std::uint64_t frame{};XrTime display{};SwRigid pose,pred_rep,pred_ctl;double e_rep{1e-6},e_ctl{1e-6},s_ab{},s_bb{},w{.5};};
    std::array<SwHandLearn,2> sw_hand_learn_{};bool spacewarp_hand_blend{true};
    bool spacewarp_hand_skeleton{true};   // 2026-11-29: hand ownership by the drawn hand's skeleton (build/spacewarp-no-hand-skeleton: off)
    // 2026-11-29 temporal fill: each eye's previous real frame's colour (copied after its pass), build/spacewarp-no-temporal-fill: off
    bool spacewarp_near_scenery{true};   // 2026-11-29: near scenery is not the rig (build/spacewarp-no-near-scenery: off)
    bool spacewarp_legs_game_time{};   // 2026-11-29: the drawn legs step by the display-time share; build/spacewarp-legs-game-time: by game time
    bool spacewarp_temporal_fill{true};std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>,2> sw_prev_colour_;std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>,2> sw_prev_colour_srv_;
    std::array<bool,2> sw_prev_swap_{};   // v1547: the kept and the previous colour trade places at generate_spacewarp_'s exit (no copy)
    double spacewarp_palm_core{.06};   // v1548: the palm core with the hand skeleton on (build/spacewarp-palm-core <cm>; 12 cm without it)
    bool spacewarp_weapon_blend{};   // v1547: the hand-step blend for weapon hands too (build/spacewarp-weapon-blend; v1546 behaviour)
    bool spacewarp_stereo_fill{true};std::uint64_t spacewarp_stereo_eyes{};   // 2026-11-29 stereo fill (spacewarp_pass.hpp); build/spacewarp-no-stereo-fill: off
    bool spacewarp_loco_clock{false};int spacewarp_loco_target{0};std::uint64_t spacewarp_loco_clock_n{};double spacewarp_loco_ahead_ms{},spacewarp_loco_span_ms{};int spacewarp_loco_ticks{-1};
    // 2026-11-29: the display-time line (game_clock_ahead latency_off): a running mean of each real frame's display time minus its GLOBAL
    // time; and the game clock + player root read at the Present that generates (is the game a frame ahead? trace columns)
    double sw_lat_mean_{},sw_lat_off_{};bool sw_lat_ok_{};GameClock spacewarp_clock_now{};std::optional<Vec3> spacewarp_root_now;std::uint64_t spacewarp_clock_ahead_n{};
    bool spacewarp_trace{};std::ostringstream sw_trace_;std::uint64_t sw_trace_rows_{};std::uint64_t spacewarp_image_elbows{},spacewarp_image_elbow_misses{};
    std::array<double,3> spacewarp_anchor_dbg{};   // v1554 diagnostics (dxgi_probe prepare_head_view): the camera anchor raw z, smoothed z, crouch lift
    bool spacewarp_drawn_filtered{true};bool spacewarp_contact_moves{};std::array<std::uint64_t,2> spacewarp_contact_holds{};   // v1552   // v1551: build/spacewarp-drawn-filtered (v1550: weapon / filtered hands by their drawn step)
    bool spacewarp_drawn_all{false};   // v1550: off (dxgi_probe.cpp, build/spacewarp-drawn-all); was the default since the truth runs (t1 -> t2: reach defect 1.20% -> 0.78%, 10 of 12 slots better); build/spacewarp-controller-hands = off
    bool spacewarp_soft_edges{true};  // v1424: build/spacewarp-legacy-edges turns the rim / moving-edge handling off
    std::atomic<int> spacewarp_capture_alt{0};  // v1426: `spacewarp capture`'s generated-alt: 0 the other edge rule, 1 without movers, 2 the other resample, 3 v1432 the other body rule
                                                // (4 no legs, 5 the v1437 crack, 6 the v1437 hand volumes, v1460: 7 the other body2 rule: v1445's or the image's)
    bool spacewarp_sharp{true};  // v1429: Catmull-Rom colour resample (build/spacewarp-bilinear: off)
    bool spacewarp_body{true};  // v1432: the player's body rule (spacewarp_pass.hpp SpacewarpParams::body_on; build/no-spacewarp-body: off)
    bool spacewarp_overlays{true};bool spacewarp_tint_classes{};  // v1432 diagnostics: build/spacewarp-tint-classes
    std::optional<Vec3> spacewarp_body_root;  // v1432: the player model's root (world, at the feet), set by dxgi_probe each Present; none: no body rule
    // v1438: the drawn legs (world; hip, knee, ankle per leg) of this real frame's body upload and of the previous real frame's (dxgi_probe)
    // v1439: seg = the legs as drawn in this real frame's image (hip, knee, ankle, toe per leg), next = each point's world displacement over one
    // real frame toward the target slot (to the next upload when it is known, else the last step again), past = its step since the previous
    // real frame
    struct SpacewarpLegs {bool valid{},interpolated{};std::array<std::array<Vec3,4>,2> seg{},next{},past{};};
    // v1460 (user: "fix the player's body and legs warp in spacewarp mode, do the same as for the hands"): the drawn body of this real frame's
    // image and of the previous real frame's (dxgi_probe, FullBodyDriver::image_joints: what the skin copy drew, world): legs (hip, knee, ankle,
    // toe), the pelvis, the neck, the body's origin on the ground, the avatar scale. The default body rule since v1460 (spacewarp_body2).
    struct SpacewarpImageBody {bool valid{},prev_valid{};std::array<std::array<Vec3,4>,2> leg{},prev_leg{};Vec3 pelvis{},neck{},origin{},prev_pelvis{},prev_neck{};double scale{1};};
    SpacewarpImageBody spacewarp_image_body{};
    // v1460: the image body rule (legs from the image, moved like the hands: their own step in the play space plus the locomotion; the torso
    // with the tracked head). false (build/spacewarp-legacy-body, dev `spacewarp body2 off`): v1445's upload legs and play-space torso.
    bool spacewarp_body2{true};
    double spacewarp_body_back{.08};  // v1460: the full-body solver's eye-back offset (build/full-body; FullBodyDriver::tune), for the torso's anchor
    // v1460 status: generated eyes with the torso step / the image legs; the last torso step (mm) and its lean share (pelvis vs neck); the last
    // eye's planted leg points (of 8); dxgi_probe's phase check of the upload legs v1439 read: equal to this image's (0), the previous image's
    // (1), neither (2), and the last mean distances to this image's and the previous image's (mm)
    std::uint64_t spacewarp_torso_eyes{},spacewarp_leg_image_eyes{};double spacewarp_torso_step_mm{},spacewarp_torso_rho{1};unsigned spacewarp_leg_planted{};
    std::array<std::uint64_t,3> spacewarp_leg_phase{};std::array<double,2> spacewarp_leg_phase_mm{};
    std::uint64_t sw_settle_until_{},sw_settle_min_{},spacewarp_resizes{},spacewarp_resize_settled_at{};  // v1438
    std::atomic<std::int64_t> render_change_ns_{};std::int64_t render_change_seen_{};bool steamvr_resize_recover{true};   // 2026-12-06 (SV round 4): note_render_change from any thread (FSR/DLSS rebuild, engine ResizeBuffers, resolution apply); build/legacy-resize-pacing = off
public:
    void note_render_change() noexcept {render_change_ns_.store(cpu_time_ns(),std::memory_order_relaxed);}
public:
    SpacewarpLegs spacewarp_legs{};bool spacewarp_leg_rule{true};std::uint64_t spacewarp_leg_valid{},spacewarp_leg_insane{},spacewarp_leg_noshare{},spacewarp_leg_interpolated{};std::array<double,3> spacewarp_leg_hip{},spacewarp_leg_root{};double spacewarp_leg_step_m{};const char* spacewarp_leg_why="";int spacewarp_crack_reach{4};bool spacewarp_hand_scenery{true};std::uint64_t spacewarp_leg_eyes{};
    double spacewarp_body_up_dot{},spacewarp_body_eye_height{};std::uint64_t spacewarp_body_eyes{};  // v1432 status (up agreement, the root's depth)  // v1432: the eye overlays redrawn on generated frames (build/spacewarp-baked-overlays: off, v1431 warped them)
    std::uint64_t spacewarp_overlay_draws{},spacewarp_overlay_failures{},spacewarp_layers_moved{},spacewarp_cylinders{};
    double spacewarp_play_mismatch_mm{};  // the two eyes' play spaces (camera * view^-1) apart: a check of the camera/view pairing
    const char* spacewarp_skip="";       // why the last real frame got no generated frame (status)
    std::uint64_t spacewarp_not_kept{};const char* spacewarp_not_kept_why="";  // gameplay Presents that could not feed a generated frame, and why
    std::uint64_t spacewarp_presents{},spacewarp_gameplay_presents{},spacewarp_gated{};  // Presents with spacewarp on; of them gameplay; gameplay ones that drew no eyes
    std::atomic<int> spacewarp_capture_requested{0};std::uint64_t spacewarp_captures_saved{};  // command `spacewarp capture N` (afw_capture_dir)
    void record_rendered_camera(UINT eye,const WarpCamera& camera,std::uint64_t frame) noexcept {if(eye<2) {rendered_cameras_[eye]=camera;rendered_camera_frame_[eye]=frame;}}
    void stale_eye_target_camera(UINT eye,const WarpCamera& camera,std::uint64_t frame) noexcept {if(eye<2) {stale_target_cameras_[eye]=camera;stale_target_camera_frame_[eye]=frame;}}
    // v1184: the play spaces recorded with those cameras (same frames); kept follows the kept camera. play_space(eye) = {kept, target} of the
    // eye's last rebuild (the warp engineer's input; the dump meta writes it)
    void record_rendered_play(UINT eye,const WarpPlaySpace& play) noexcept {if(eye<2) rendered_play_[eye]=play;}
    // v1192 (sim-pose-hold dumps): the stale eye's target camera and this Present's rendered camera / play space / depth of an eye
    WarpCamera stale_target_camera(UINT eye) const noexcept {return eye<2?stale_target_cameras_[eye]:WarpCamera{};}
    WarpCamera rendered_camera(UINT eye) const noexcept {return eye<2 && rendered_camera_frame_[eye]==alternate_frame?rendered_cameras_[eye]:WarpCamera{};}
    // Spacewarp plan 0a (stale-warp dump meta): the camera the eye's kept image was rendered with (empty when it was not recorded)
    WarpCamera kept_camera(UINT eye) const noexcept {return eye<2 && kept_camera_valid_[eye]?kept_cameras_[eye]:WarpCamera{};}
    WarpPlaySpace rendered_play(UINT eye) const noexcept {return eye<2?rendered_play_[eye]:WarpPlaySpace{};}
    StaleDepth stale_depth_now(UINT eye) const noexcept {
        if(eye>1 || stale_depth_frame_[eye]!=alternate_frame || !stale_depth_[eye]) return {};
        return {stale_depth_[eye].Get(),stale_depth_width_[eye],stale_depth_height_[eye]};
    }
    void stale_eye_target_play(UINT eye,const WarpPlaySpace& play) noexcept {if(eye<2) stale_target_play_[eye]=play;}
    std::array<WarpPlaySpace,2> play_space(UINT eye) const noexcept {return eye<2?std::array<WarpPlaySpace,2>{kept_play_[eye],stale_target_play_[eye]}:std::array<WarpPlaySpace,2>{};}
    bool stale_afw2=false; // v1184: knob build/afw2 (src/afw2.hpp, opt-in): StaleLayers::afw2
    std::uint64_t stale_afw2_passes() const noexcept {return stale_warp_ && stale_warp_->afw2?stale_warp_->afw2->passes:0;}
    // v1151 movers (design 2026-11-11 section 3): the eye's motion texture for this Present (FsrTaa::eye_motion; null clears it), the
    // two frame-time parts and the rules switch (build/no-stale-eye-motion), copied into the layers of each warp.
    void stale_eye_motion(UINT eye,ID3D11Texture2D* motion,UINT width,UINT height,std::uint64_t frame) noexcept {
        if(eye<2) {stale_motion_[eye]=motion;stale_motion_width_[eye]=width;stale_motion_height_[eye]=height;stale_motion_frame_[eye]=motion?frame:0;}
    }
    // v1190: the rig target the fresh eye's render drew for `eye` (the stale eye's target camera; FsrTaa::eye_rig_target), for this Present
    void stale_eye_rig_target(UINT eye,ID3D11Texture2D* target,UINT width,UINT height,std::uint64_t frame,bool valid) noexcept {
        if(eye<2) {stale_rig_target_[eye]=target;stale_rig_target_w_[eye]=width;stale_rig_target_h_[eye]=height;stale_rig_target_frame_[eye]=target?frame:0;stale_rig_target_valid_[eye]=target && valid;}
    }
    StaleRig stale_rig_target(UINT eye) const noexcept {
        if(eye>1 || !stale_rig_target_valid_[eye] || stale_rig_target_frame_[eye]!=alternate_frame || !stale_rig_target_[eye]) return {};
        return {stale_rig_target_[eye].Get(),stale_rig_target_w_[eye],stale_rig_target_h_[eye]};
    }
    // 2026-12-03: each eye's glass layer of its last render (FsrTaa::eye_glass; null: none), for spacewarp v2 (SpacewarpV2Inputs::glass)
    std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>,2> spacewarp_glass_{};std::array<std::uint64_t,2> spacewarp_glass_frame_{};std::uint64_t spacewarp_glass_eyes{};
    void spacewarp_eye_glass(UINT eye,ID3D11Texture2D* glass,std::uint64_t frame) noexcept {if(eye<2) {spacewarp_glass_[eye]=glass;spacewarp_glass_frame_[eye]=glass?frame:0;}}
    // 2026-12-03: the held sides of that render (FsrTaa::eye_side: R8_UINT, 1/2 = a held texel drawn for hand 0/1), for SpacewarpV2Inputs::side
    std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>,2> spacewarp_side_{};std::array<std::uint64_t,2> spacewarp_side_frame_{};std::uint64_t spacewarp_side_eyes{};
    void spacewarp_eye_side(UINT eye,ID3D11Texture2D* side,std::uint64_t frame) noexcept {if(eye<2) {spacewarp_side_[eye]=side;spacewarp_side_frame_[eye]=side?frame:0;}}
    void stale_eye_rig(UINT eye,ID3D11Texture2D* rig,UINT width,UINT height,std::uint64_t frame,bool live=false,bool motion=false) noexcept { // v1160; v1162 live; v1167 motion
        if(eye<2) {stale_rig_[eye]=rig;stale_rig_width_[eye]=width;stale_rig_height_[eye]=height;stale_rig_frame_[eye]=rig?frame:0;stale_rig_live_[eye]=rig && live;stale_rig_motion_[eye]=rig && live && motion;}
    }
    // v1167: that eye's last render's rig pixels carry its own-eye motion (FsrTaa rig_motion), for this Present only
    bool stale_rig_motion(UINT eye) const noexcept {return eye<2 && stale_rig_motion_[eye] && stale_rig_frame_[eye]==alternate_frame;}
    bool stale_rig_motion_rules=true; // v1167: build/no-stale-eye-rig-motion = false
    // v1162: the warp takes the rig masks only when both renders' masks are marked ones of this Present (knob build/no-stale-eye-rig: never)
    StaleRig stale_rig_mask(UINT eye) const noexcept {
        if(!stale_rig_masks || eye>1 || !stale_rig_live_[eye] || stale_rig_frame_[eye]!=alternate_frame || !stale_rig_[eye]) return {};
        return {stale_rig_[eye].Get(),stale_rig_width_[eye],stale_rig_height_[eye]};
    }
    bool stale_rig_masks=true;std::uint64_t stale_rig_warps=0,stale_rig_one_sided=0; // v1162: warps given both masks; warps with only one live
    StaleDepth stale_rig(UINT eye) const noexcept { // v1160: this Present's (R8, 0/255), else none
        if(eye>1 || stale_rig_frame_[eye]!=alternate_frame || !stale_rig_[eye]) return {};
        return {stale_rig_[eye].Get(),stale_rig_width_[eye],stale_rig_height_[eye]};
    }
    StaleMotion stale_motion(UINT eye) const noexcept { // this Present's, else none
        if(eye>1 || stale_motion_frame_[eye]!=alternate_frame || !stale_motion_[eye]) return {};
        return {stale_motion_[eye].Get(),stale_motion_width_[eye],stale_motion_height_[eye]};
    }
    double stale_fresh_part=.5,stale_kept_part=.5;bool stale_motion_rules=true;
    // 2026-11-29: the raster jitter that depth was rendered with (FSR convention, render texels); spacewarp_depth_jitter scales it into the pass
    void stale_eye_depth_jitter(UINT eye,float x,float y) noexcept {if(eye<2) stale_depth_jitter_[eye]={x,y};}
    double spacewarp_depth_jitter{};std::array<std::array<float,2>,2> stale_depth_jitter_{};bool spacewarp_edge_gather{};
    bool spacewarp_carry_fix{},spacewarp_forearm{};   // 2026-11-29 (Fable 5.2): SpacewarpParams carry_fix / forearm
    // v1555 (dxgi_probe): the paired-stereo rig mask (build/spacewarp-rig-mask) as the pass's exact ownership (SpacewarpInputs::rig); rig_body:
    // the avatar body's draws are in it (only its 255 texels are body); truth alt bit 2048 (`spacewarp alt mask`) flips the mask in the -alt pass
    bool spacewarp_rig_mask{},spacewarp_rig_body{};std::uint64_t spacewarp_rig_eyes{};
    inline static std::atomic<std::uint64_t> rig_buffers_found{0},rig_buffers_none{0};   // v1586: publish_rig_buffers (dxgi_probe): a frame with / without the arms' skin buffers
    bool spacewarp_v2_self{true};std::uint64_t spacewarp_v2_self_eyes{};   // 2026-12-04 (v1602): build/spacewarp-no-v2-self-occlusion; eyes that ran v2 with it
    bool spacewarp_v2_rigbg{true};std::uint64_t spacewarp_v2_rigbg_eyes{};   // 2026-12-05 (trail, Fable 5.2 design): build/spacewarp-v2-rig-background; eyes whose v2 ran with Hidden's bit 2 SET (both hands drawn; not eyes where it actually filled a cell)
    bool spacewarp_dump_v2_inputs{false};SpacewarpV2Params sw_v2_dump_q_[2]{};Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> sw_v2_dump_glass_[2],sw_v2_dump_side_[2];   // 2026-12-06 (H3): build/spacewarp-dump-v2-inputs (with truth captures): each capture also saves v2's depth, rig, motion, glass, held side and the SpacewarpV2Params bytes (a reusable real-frame lab set)
    bool spacewarp_v2_body_fill{true};std::uint64_t spacewarp_v2_body_fill_eyes{};   // 2026-12-06 (H3): build/spacewarp-no-body-fill; eyes whose v2 ran with the body-over-world fill rule
    bool spacewarp_v2_hole{false};std::uint64_t spacewarp_v2_hole_eyes{};   // 2026-12-05 (v1603): opt-in build/spacewarp-v2-skeleton-hole; eyes whose v2 ran the HandHole pass (needs the skeleton)
    bool spacewarp_v2_skel_side{true},spacewarp_v2_skel_fill{true},spacewarp_v2_skel_wrist{true};std::uint64_t spacewarp_v2_skel_eyes{};   // 2026-12-04: build/spacewarp-no-v2-skeleton-side|fill|wrist; eyes that ran v2 with the skeleton
    bool spacewarp_glass_strips{true};std::uint64_t spacewarp_glass_strips_eyes{};   // 2026-12-04 (v1603): build/no-spacewarp-glass-strips; eyes whose vote ran with the glass tint / strips / stabiliser (truth alt "strips" = 32768 flips it)
    bool spacewarp_held_glass_vote{true};std::uint64_t spacewarp_held_glass_eyes{};   // 2026-12-05 (v1603): build/no-spacewarp-held-glass-vote; eyes whose vote had a carried bottle's hand pose (truth alt "heldglass" 65536 flips it)
    bool spacewarp_glass_vote{true};std::uint64_t spacewarp_glass_vote_eyes{};   // v1600: build/no-spacewarp-glass-vote; eyes whose generated frame ran the vote (previous colour + glass layer there)
    bool spacewarp_v2{};std::uint64_t spacewarp_v2_eyes{},spacewarp_v2_no_mask{},spacewarp_v2_compiling{};   // v1562: build/spacewarp-v2 (needs the paired rig mask; without it: v1)
    // 2026-11-29 truth mode: a second pass of the same source with these options flipped (1 gather, 2 carry fix, 4 forearm, 8 depth jitter),
    // saved as -alt beside -predicted: a paired A/B against the same truth
    unsigned spacewarp_truth_alt{};std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>,2> sw_truth_alt_target_;
    void stale_eye_depth(UINT eye,ID3D11Texture2D* depth,UINT width,UINT height,std::uint64_t frame) noexcept {
        if(eye<2) {stale_depth_[eye]=depth;stale_depth_width_[eye]=width;stale_depth_height_[eye]=height;stale_depth_frame_[eye]=frame;}
    }
    // AFW renderer: the fresh eye's motion vectors (same render rectangle as its depth) and raster jitter, for this Present.
    void afw_eye_motion(UINT eye,ID3D11Texture2D* motion,float jitter_x,float jitter_y,std::uint64_t frame) noexcept { // AFW: the fresh eye's motion copy (unused by the open AFW rebuild, which works from depth and poses)
        if(eye<2) {afw_motion_[eye]=motion;afw_motion_jitter_[eye]={jitter_x,jitter_y};afw_motion_frame_[eye]=frame;}
    }
    std::string xr_runtime_name,xr_system_name; // OpenXR runtime and headset names (PSVR2 triggers need SteamVR + PlayStation VR2)
    // AFW capture (like the Dishonored 1 AFW sheet): each rebuilt held eye next to the SAME eye's next native image (one alternation later),
    // saved as afw-capture-NN-{rebuilt,native}.rgba (+ .json) in afw_capture_dir. Command `afw capture N`; diagnostics only (CPU readback).
    std::wstring afw_capture_dir;std::atomic<int> afw_capture_requested{0};std::uint64_t afw_captures_saved{};
    std::uint64_t afw_rebuilds{};      // held eyes submitted from the AFW backend
    bool imgui_menu_enabled{true};     // VR settings panel drawn with Dear ImGui (vr_menu_imgui.hpp)
    std::uint64_t imgui_menu_frames{},imgui_hold_opens{},imgui_undrawable_closes{};
    bool last_layer_submitted{},last_menu_layer{};
    bool last_authored_camera_layer{};
    UINT64 state_events{},reference_events{};
    UINT64 action_sync_calls{},action_not_focused{};
    XrResult last_action_sync=XR_SESSION_NOT_FOCUSED;
    bool action_sync_attempted{};
    UINT active_input_hands{},grip_tracked_hands{},stick_active_hands{};
    TrackedPose last_menu_pose{};
    std::uint64_t pose_epoch() const noexcept {return continuity_.epoch();}
    std::uint64_t reference_epoch() const noexcept {return continuity_.reference_epoch();}
    XrTime tracking_prediction_time() const noexcept {return locate_display_time_;}
    XrViewStateFlags tracking_flags() const noexcept {return located_view_flags_;}
    void upscaler_generation(unsigned generation) noexcept {settings_.upscaler_generation(generation);}
    void performance_mode(bool value) noexcept {settings_.performance_mode(value);}
    // Renderer row: the saved choice and the renderer this session started with (alternate eye on = 1 or 2).
    // Renderer row: the saved choice, and whether this session can alternate (then every renderer switches live on Apply).
    // Test command `renderer 0|1|2` (sims): what the VR menu's Apply does to the live renderer, without the menu or saving it.
    bool renderer_switch_test(int r) noexcept {if(r<0 || r>2 || (r && !settings_.renderer_capable())) return false;renderer_live_=r;afw::runtime().requested=r==2;return true;}
    void renderer_setting(int saved,bool capable) noexcept {settings_.set_renderer(saved);settings_.renderer_capable(capable);renderer_live_=capable?saved:0;
        afw::runtime().requested=renderer_live_==2;}
    void renderer_spacewarp_hold(bool v) noexcept {settings_.spacewarp_hold(v);}  // the VR menu says why performance mode did not start
    std::atomic<int> renderer_live_{0}; // what renders now: 0 both eyes every frame, 1 alternate + built-in warp, 2 alternate + AFW
    int renderer_live() const noexcept {return renderer_live_.load();}
    void open_vr_menu() noexcept {if(imgui_menu_enabled) combined_open_pending_=true;} // `vrmenu` test command (the temple gesture's page 1)
    int renderer_setting() const noexcept {return settings_.renderer();}
    void afw_status(std::string s) {settings_.afw_status(std::move(s));}
    void effective_temporal_aa(int mode) noexcept {settings_.effective_temporal_aa(mode);}
    void dlss_available(bool value) noexcept {settings_.dlss_available(value);} // offers the DLAA/DLSS Quality rows (NVIDIA GPU + user's nvngx_dlss.dll)
    // Latest completed HUD window surface (or null to hide it); set each frame by the producer.
    // Same hold as world_ui: a frame without a fresh panel capture re-shows the last image (up to 400 ms)
    // and keeps the window's placement, instead of blinking and re-placing the window.
    // draw_tick: when the engine last drew into the captured surface (0 = unknown: the image is then redrawn every frame).
    void hud_window(ID3D11Texture2D* source,std::uint64_t draw_tick=0) {
        const auto now=GetTickCount64();
        if(!source && hud_window_source_ && hud_window_chain_ && now-hud_window_fresh_tick_<400) {hud_window_stale_=true;return;}
        if(!source) hud_window_.reset();
        hud_window_source_=source;hud_window_stale_=false;if(source) hud_window_fresh_tick_=now;
        hud_window_draw_tick_=draw_tick?draw_tick:++unknown_draw_tick_;
    }
    UINT64 hud_window_layers{};
    // A frame without a completed capture re-shows the last released image (up to 400 ms) instead of
    // dropping the layer: dropping it made the open wheel blink while its art updated.
    // full_height: the movie lays controls at its top/bottom edges, outside the 16:9 band (the black market, sim v381: its
    // category bar, money and Purchase/Back rows sat at 78-96% of the height and were cut off).
    void world_ui(ID3D11Texture2D* source,unsigned kind,bool full_height=false,std::uint64_t draw_tick=0,bool dialogue=false,std::optional<Vec3> speaker={}) {
        if(kind>3) kind=0;world_ui_full_=kind==1 || full_height;
        if(dialogue!=world_ui_dialogue_) {world_ui_dialogue_=dialogue;world_ui_pose_valid_=false;}
        if(!world_ui_pose_valid_) world_ui_speaker_=dialogue?speaker:std::nullopt; // fixed where the choices opened
        if(!kind) {world_ui_kind_=0;world_ui_source_.Reset();world_ui_pose_valid_=false;world_ui_stale_=false;return;}
        const auto now=GetTickCount64();
        if(!source && kind==world_ui_kind_ && world_ui_source_ && world_ui_chain_ && now-world_ui_fresh_tick_<400) {world_ui_stale_=true;return;}
        if(kind!=world_ui_kind_) world_ui_pose_valid_=false;
        world_ui_kind_=kind;world_ui_source_=source;world_ui_stale_=false;if(source) world_ui_fresh_tick_=now;
        world_ui_draw_tick_=draw_tick?draw_tick:++unknown_draw_tick_;
    }
    ControllerInput controller_input{};
    ControllerInput guide_temple_input{}; // raw pre-settings squeeze/stick sample for the guide's temple ownership
    NativeMenuInput native_menu_input{};
    bool last_pointer_layer{};
    UINT64 pointer_layers{};
    std::array<XrSpaceLocation,2> grip_locations{},aim_locations{};
    // Wheel pointer dot (local space point, or none): drawn for the next submitted frame only; re-set each frame.
    void wheel_cursor(std::optional<Vec3> point) {wheel_cursor_=point;}
    // Render thread, each gameplay frame: the hint of each hand in XR local space (holster_hint::pick), or none.
    void holster_hints(const std::array<std::optional<HolsterHint>,2>& hints) {holster_hint_=hints;holster_hint_tick_=GetTickCount64();holster_hint_pose_epoch_=pose_epoch();holster_hint_reference_epoch_=reference_epoch();}
    UINT64 holster_hint_layers{},holster_hint_rejected{};double holster_hint_closest_m{1e9};
    inline static bool legacy_holster_icon=false;   // v1784 build/legacy-holster: pre-v1739 unguarded hint behavior (no range/epoch/hand/zone/content guards), A/B only
    // Draw-time place guards (v1784): every hint must be near the hand using its place and inside the body-place zone, so a
    // stale body/root/mapping frame cannot draw the hip icon in front of the face for one frame. Reasons are counted separately.
    UINT64 holster_hint_zone_rejected{},holster_hint_hand_rejected{},holster_hint_untracked_rejected{},
           holster_hint_stale_rejected{},holster_hint_epoch_rejected{},holster_hint_missing_rejected{},holster_hint_approach_rejected{};
    UINT64 slot_art_rejected{},slot_compose_rejected{};
    struct HintTrace {
        UINT64 tick{};unsigned char place{},icon{},inside{},drawn{};float strength{};
        float dist_mm{},drop_mm{},horiz_mm{},hand_mm{};const char* why{"none"};
    };
    static constexpr unsigned hint_trace_capacity=8;
    std::array<HintTrace,hint_trace_capacity> hint_trace_{};unsigned hint_trace_n_{};
    void note_hint_trace_(const HolsterHint& h,const Vec3& head,const Vec3& hand,bool have_hand,bool drawn,const char* why) noexcept {
        try {
            const auto fin=[](double v){return std::isfinite(v)?static_cast<float>(v):0.f;};
            const Vec3 c{h.centre.x,h.centre.y,h.centre.z};
            HintTrace t{};t.tick=GetTickCount64();t.place=static_cast<unsigned char>(h.place);t.icon=static_cast<unsigned char>(h.icon);
            t.inside=h.inside?1u:0u;t.drawn=drawn?1u:0u;t.strength=fin(h.strength);t.why=why?why:"?";
            t.dist_mm=fin(length(c-head)*1000);t.drop_mm=fin((head.y-c.y)*1000);
            t.horiz_mm=fin(std::hypot(c.x-head.x,c.z-head.z)*1000);t.hand_mm=have_hand?fin(length(c-hand)*1000):-1.f;
            hint_trace_[hint_trace_n_++%hint_trace_capacity]=t;
        } catch(...) {}
    }
    std::string holster_hint_trace_json() const {
        std::ostringstream o;o<<'[';
        const unsigned n=hint_trace_n_<hint_trace_capacity?hint_trace_n_:hint_trace_capacity;
        for(unsigned i=0;i<n;++i) {
            const auto& t=hint_trace_[(hint_trace_n_-n+i)%hint_trace_capacity];
            if(i) o<<',';
            o<<"{\"tick\":"<<t.tick<<",\"place\":"<<static_cast<unsigned>(t.place)<<",\"icon\":"<<static_cast<unsigned>(t.icon)
             <<",\"inside\":"<<static_cast<unsigned>(t.inside)<<",\"strength\":"<<t.strength<<",\"drawn\":"<<static_cast<unsigned>(t.drawn)
             <<",\"dist_mm\":"<<t.dist_mm<<",\"drop_mm\":"<<t.drop_mm<<",\"horiz_mm\":"<<t.horiz_mm<<",\"hand_mm\":"<<t.hand_mm
             <<",\"why\":\""<<(t.why?t.why:"?")<<"\"}";
        }
        o<<']';return o.str();
    }
    bool test_unlock_requested=false; // VR settings "Test: unlock all"; dxgi applies and clears it
    bool cylinder_layers() const noexcept {return cylinder_supported_;} // curved HUD screen in use
    int menu_pointer_hand=1; // native Iggy pointer hand: right, or the wheel cursor hand while the wheel is open
    // v773 (user, headset v772: the hand wheel stopped answering once the hand passed through it): the hand wheel's choice is a direction (v776: the
    // wedge its hand points at, WheelPointer::update_plane), so the game's pointer is put on the ring in that direction (ring_m: the ring radius in
    // metres on the quad), never where the aim ray meets the quad. on=false: no pointer (the hand points at the centre or at a button).
    void wheel_dial(bool on,float x,float y,float ring_m) noexcept {wheel_dial_x_.store(x);wheel_dial_y_.store(y);wheel_dial_r_.store(ring_m);wheel_dial_on_.store(on);}
    std::atomic<unsigned> wheel_gate_fail_or{};std::atomic<unsigned long long> wheel_gate_frames{},wheel_gate_pass{}; // v1129 diagnostic (pointer gate on dial frames)
    std::atomic<bool> wheel_dial_on_{},hand_wheel_mode{};std::atomic<float> wheel_dial_x_{},wheel_dial_y_{},wheel_dial_r_{}; // hand_wheel_mode: dual wield (set every frame)
    std::array<float,2> grip_speeds{}; // Metres per second, when the runtime reports velocity.
    unsigned grip_velocity_hands{}; // Missing velocity is not a stationary hand.
    std::array<XrVector3f,2> grip_velocities{}; // Same, as vectors in the local space.
    // The raw sample kept for a transient input gap (sample_input), taken right after a good sample, before the Present's post-processing.
    struct InputKept {ControllerInput in;std::array<XrSpaceLocation,2> grip,aim;std::array<float,2> speeds;std::array<XrVector3f,2> vel;
        unsigned vel_hands{},active{},tracked{},stick{};UINT64 pose_tick{};};
    InputKept input_kept_{};
    std::array<XrExtent2Di,2> recommended_eye_sizes{},swapchain_eye_sizes{};
    std::array<EyeSize,2> source_eye_sizes{}; // v977: actual game eye size this Present (may exceed the XR eye under internal SSAA)
    UINT64 eye_source_pending{}; // v1021: frames held because the game's output had not reached the just-resized eye yet
    UINT64 eye_resolves{}; // v1021: eyes downsampled from a game render above the XR eye (internal SSAA / canted density)
    bool views_valid() const noexcept {return views_valid_;} // optical sizes need this Present's located views
    std::array<DXGI_FORMAT,2> eye_texture_formats{};
    EyeSize recommended_output_size() const {
        std::array<EyeSize,2> sizes{};
        for(UINT eye=0;eye<2;++eye) sizes[eye]={static_cast<UINT>(recommended_eye_sizes[eye].width),
            static_cast<UINT>(recommended_eye_sizes[eye].height)};
        return recommended_output(sizes,maximum_eye_sizes_,system_maximum_);
    }
    bool canted_views=false; // eyes render canted symmetric frusta (canted_fov.hpp); sizes follow them
    EyeSize optical_output_size() const {
        if(!views_valid_) throw std::runtime_error("Optical output needs located XR views");
        std::array<EyeSize,2> sizes{};std::array<EyeFov,2> fovs{};
        for(UINT eye=0;eye<2;++eye) {
            sizes[eye]={static_cast<UINT>(recommended_eye_sizes[eye].width),static_cast<UINT>(recommended_eye_sizes[eye].height)};
            const auto& f=views_[eye].fov;fovs[eye]={f.angleLeft,f.angleRight,f.angleUp,f.angleDown};
        }
        if(canted_views) {
            std::array<EyeSize,2> canted{};
            for(UINT eye=0;eye<2;++eye) {
                const auto& f=fovs[eye];const auto c=canted_fov(f.left,f.right,f.up,f.down);
                if(!c) throw std::runtime_error("Invalid optical frustum for a canted eye");
                const auto s=canted_size(sizes[eye].width,sizes[eye].height,f.left,f.right,f.up,f.down,*c);canted[eye]={s[0],s[1]};
            }
            return recommended_output(canted,maximum_eye_sizes_,system_maximum_);
        }
        return symmetric_output(sizes,maximum_eye_sizes_,system_maximum_,fovs);
    }
    ScaledEyeSize scaled_output_size(double multiplier,bool optical) const {
        auto maximum=system_maximum_;
        for(const auto& eye:maximum_eye_sizes_) {
            maximum.width=std::min(maximum.width,eye.width);maximum.height=std::min(maximum.height,eye.height);
        }
        return scaled_eye_size(optical?optical_output_size():recommended_output_size(),multiplier,maximum);
    }
    // v976: the game's internal render size. The runtime's maxImageRect often clamps the XR eye to 125% of the
    // recommended size (Virtual Desktop High: 3120x3360), so a 150% request must render larger than the XR image and
    // be resolved down before submission. This size is bounded only by D3D11, not by maxImageRect.
    EyeSize game_output_size(double multiplier) const {
        const EyeSize maximum{D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION,D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION};
        return scaled_eye_size(recommended_output_size(),multiplier,maximum).size;
    }
    XrSessionState state=XR_SESSION_STATE_UNKNOWN;
    bool exit_requested=false;
    GameXr(ID3D11Device* device,UINT width,UINT height,DXGI_FORMAT format,const wchar_t* loader,bool controllers=false,bool tracked_gameplay=false,bool edge_antialiasing=false,bool settings=false,double multiplier=1,
        TurnControl::Config turning={},std::filesystem::path preferences_file={},bool native_pointer=false,PFN_xrGetInstanceProcAddr simulated_dispatch=nullptr,
        MirrorMode mirror=MirrorMode::right_eye,double sharpness=.5,int temporal_aa=2,int hud_percent=65,bool controls_hint=true,AvatarPlayerMeasurements player_measurements={},bool aa_chosen=false,bool crosshair=true,bool scripted_recenter=true,CutsceneMode cutscene_mode=CutsceneMode::vr_comfort,int upscale_percent=0)
        :graphics_state_(device),settings_enabled_(settings),native_pointer_enabled_(native_pointer),controller_enabled_(controllers),tracked_gameplay_required_(tracked_gameplay) {
        present_thread_id_=std::this_thread::get_id();present_thread_id_set_=true;   // v1784: owning/Present thread; on-demand menu-chain give-way is limited to it
        ContextState::Scope graphics_scope(graphics_state_);
        try {
            if(edge_antialiasing) antialiasing_=std::make_unique<EyeAntialiasing>(device);
            antialiasing_enabled_=edge_antialiasing;settings_.initialize(multiplier,edge_antialiasing,turning,mirror,sharpness,temporal_aa,hud_percent,controls_hint,player_measurements,aa_chosen,crosshair,scripted_recenter,cutscene_mode,upscale_percent);
            preferences_file_=std::move(preferences_file);
            if(!preferences_file_.empty()) {
                palm_file_=preferences_file_.parent_path()/L"vr-palm-offsets.txt";
                PalmSaver::process().set_file(palm_file_);
                try {palm_.store().load(palm_file_);} catch(...) {palm_error_.raise(PalmSaver::process().successes());} // corrupt, oversized or locked: defaults, game keeps running
            }
            get_=simulated_dispatch;
            if(!get_) {
                loader_=LoadLibraryExW(loader,nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
                if(!loader_) throw std::runtime_error("Cannot load installed OpenXR loader");
                auto symbol=GetProcAddress(loader_,"xrGetInstanceProcAddr");
                if(!symbol) throw std::runtime_error("Missing XR loader export");
                static_assert(sizeof(symbol)==sizeof(get_));std::memcpy(&get_,&symbol,sizeof(get_));
            }
            // Cylinder layers (curved HUD screen) when the runtime offers them; flat quads otherwise.
            try {
                auto enumerate=api<PFN_xrEnumerateInstanceExtensionProperties>("xrEnumerateInstanceExtensionProperties",XR_NULL_HANDLE);
                uint32_t count{};
                if(XR_SUCCEEDED(enumerate(nullptr,0,&count,nullptr)) && count) {
                    std::vector<XrExtensionProperties> props(count,{XR_TYPE_EXTENSION_PROPERTIES});
                    if(XR_SUCCEEDED(enumerate(nullptr,count,&count,props.data())))
                        for(const auto& prop:props) {
                            xr_extensions_+=(xr_extensions_.empty()?"":" ")+std::string(prop.extensionName)+"/"+std::to_string(prop.extensionVersion);
                            visibility_mask_supported_=visibility_mask_supported_ || !std::strcmp(prop.extensionName,XR_KHR_VISIBILITY_MASK_EXTENSION_NAME);
                            cylinder_supported_=cylinder_supported_ || !std::strcmp(prop.extensionName,XR_KHR_COMPOSITION_LAYER_CYLINDER_EXTENSION_NAME);
                            color_scale_supported_=color_scale_supported_ || !std::strcmp(prop.extensionName,XR_KHR_COMPOSITION_LAYER_COLOR_SCALE_BIAS_EXTENSION_NAME);
                            refresh_rate_supported_=refresh_rate_supported_ || !std::strcmp(prop.extensionName,XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME);
                        }
                }
            } catch(...) {cylinder_supported_=false;color_scale_supported_=false;visibility_mask_supported_=false;refresh_rate_supported_=false;}
            if(!vignette_enabled || !vignette_color_scale_requested) color_scale_supported_=false; // nothing would use it; the chained struct is opt-in (build/vignette-color-scale)
            std::vector<const char*> extensions{XR_KHR_D3D11_ENABLE_EXTENSION_NAME};
            if(cylinder_supported_) extensions.push_back(XR_KHR_COMPOSITION_LAYER_CYLINDER_EXTENSION_NAME);
            if(color_scale_supported_) extensions.push_back(XR_KHR_COMPOSITION_LAYER_COLOR_SCALE_BIAS_EXTENSION_NAME);
            if(visibility_mask_supported_) extensions.push_back(XR_KHR_VISIBILITY_MASK_EXTENSION_NAME);
            if(refresh_rate_supported_ && auto_refresh_rate_requested) extensions.push_back(XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME); // plan 1.6, opt-in
            XrInstanceCreateInfo create{};create.type=XR_TYPE_INSTANCE_CREATE_INFO;
            strcpy_s(create.applicationInfo.applicationName,"Dishonored 2 game-image preview");
            create.applicationInfo.apiVersion=XR_MAKE_VERSION(1,0,0);
            create.enabledExtensionCount=static_cast<uint32_t>(extensions.size());create.enabledExtensionNames=extensions.data();
            checked(api<PFN_xrCreateInstance>("xrCreateInstance",XR_NULL_HANDLE)(&create,&instance_),"Create XR instance");
#define XR_LOAD(name) name=api<PFN_##name>(#name,instance_);
            XR_LOAD(xrDestroyInstance) XR_LOAD(xrDestroySession) XR_LOAD(xrDestroySpace)
            XR_LOAD(xrDestroySwapchain) XR_LOAD(xrPollEvent) XR_LOAD(xrBeginSession)
            XR_LOAD(xrEndSession) XR_LOAD(xrWaitFrame) XR_LOAD(xrBeginFrame)
            XR_LOAD(xrEndFrame) XR_LOAD(xrLocateViews)
            raw_acquire_image_=api<PFN_xrAcquireSwapchainImage>("xrAcquireSwapchainImage",instance_);
            raw_wait_image_=api<PFN_xrWaitSwapchainImage>("xrWaitSwapchainImage",instance_);
            raw_release_image_=api<PFN_xrReleaseSwapchainImage>("xrReleaseSwapchainImage",instance_);
            XR_LOAD(xrStringToPath) XR_LOAD(xrCreateActionSet) XR_LOAD(xrDestroyActionSet)
            XR_LOAD(xrCreateAction) XR_LOAD(xrSuggestInteractionProfileBindings) XR_LOAD(xrAttachSessionActionSets)
            XR_LOAD(xrCreateActionSpace) XR_LOAD(xrSyncActions) XR_LOAD(xrGetActionStatePose)
            XR_LOAD(xrGetActionStateFloat) XR_LOAD(xrGetActionStateVector2f) XR_LOAD(xrGetActionStateBoolean) XR_LOAD(xrLocateSpace) XR_LOAD(xrApplyHapticFeedback)
#undef XR_LOAD
            {   // optional (core OpenXR 1.0, but a missing one must not fail the XR start): without them the suggested profile is the key
                PFN_xrVoidFunction address{};
                if(XR_SUCCEEDED(get_(instance_,"xrGetCurrentInteractionProfile",&address)) && address) xrGetCurrentInteractionProfile=reinterpret_cast<PFN_xrGetCurrentInteractionProfile>(address);
                address=nullptr;
                if(XR_SUCCEEDED(get_(instance_,"xrPathToString",&address)) && address) xrPathToString=reinterpret_cast<PFN_xrPathToString>(address);
                palm_.profile_query_available=xrGetCurrentInteractionProfile && xrPathToString;
                address=nullptr;
                if(visibility_mask_supported_ && XR_SUCCEEDED(get_(instance_,"xrGetVisibilityMaskKHR",&address)) && address) xrGetVisibilityMaskKHR_=reinterpret_cast<PFN_xrGetVisibilityMaskKHR>(address);
                if(refresh_rate_supported_ && auto_refresh_rate_requested) { // plan 1.6: all three or none (setup_refresh_rate_ checks)
                    address=nullptr;
                    if(XR_SUCCEEDED(get_(instance_,"xrEnumerateDisplayRefreshRatesFB",&address)) && address) xrEnumerateDisplayRefreshRatesFB_=reinterpret_cast<PFN_xrEnumerateDisplayRefreshRatesFB>(address);
                    address=nullptr;
                    if(XR_SUCCEEDED(get_(instance_,"xrGetDisplayRefreshRateFB",&address)) && address) xrGetDisplayRefreshRateFB_=reinterpret_cast<PFN_xrGetDisplayRefreshRateFB>(address);
                    address=nullptr;
                    if(XR_SUCCEEDED(get_(instance_,"xrRequestDisplayRefreshRateFB",&address)) && address) xrRequestDisplayRefreshRateFB_=reinterpret_cast<PFN_xrRequestDisplayRefreshRateFB>(address);
                }
            }
            XrSystemGetInfo query{};query.type=XR_TYPE_SYSTEM_GET_INFO;query.formFactor=XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
            XrSystemId system{};
            checked(api<PFN_xrGetSystem>("xrGetSystem",instance_)(instance_,&query,&system),"Find headset");
            std::array<XrViewConfigurationView,2> eye_configuration{};
            for(auto& eye:eye_configuration) eye.type=XR_TYPE_VIEW_CONFIGURATION_VIEW;
            uint32_t count{};
            checked(api<PFN_xrEnumerateViewConfigurationViews>("xrEnumerateViewConfigurationViews",instance_)(instance_,system,
                XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,2,&count,eye_configuration.data()),"Read recommended game eye sizes");
            if(count!=2) throw std::runtime_error("Expected two recommended XR eye views");
            for(UINT eye=0;eye<2;++eye) recommended_eye_sizes[eye]={static_cast<int32_t>(eye_configuration[eye].recommendedImageRectWidth),
                static_cast<int32_t>(eye_configuration[eye].recommendedImageRectHeight)};
            for(UINT eye=0;eye<2;++eye) maximum_eye_sizes_[eye]={eye_configuration[eye].maxImageRectWidth,eye_configuration[eye].maxImageRectHeight};
            XrSystemProperties system_properties{};system_properties.type=XR_TYPE_SYSTEM_PROPERTIES;
            checked(api<PFN_xrGetSystemProperties>("xrGetSystemProperties",instance_)(instance_,system,&system_properties),"Read XR texture limits");
            xr_system_name=system_properties.systemName; // PSVR2 triggers (psvr2_triggers.hpp): which headset
            try {XrInstanceProperties ip{};ip.type=XR_TYPE_INSTANCE_PROPERTIES;if(XR_SUCCEEDED(api<PFN_xrGetInstanceProperties>("xrGetInstanceProperties",instance_)(instance_,&ip))) xr_runtime_name=ip.runtimeName;} catch(const std::exception&) {} // optional: the simulator has no instance properties
            // v1420: the spacewarp submit thread needs D3D11 multithread protection, and it must be on before the probe installs its context
            // hooks: they patch the immediate context's methods, and protection swaps those methods (switched on mid-session, the hook registry
            // met new targets, ran out of bindings and poisoned itself: sim 2026-11-19). The probe installs them after this construction ("the
            // first GameXr construction/present may alter context dispatch"), so protection is switched on here or not at all.
            if(d3d_protection_wanted && (xr_runtime_name.empty() || xr_runtime_name.find("VirtualDesktop")!=std::string::npos) && device &&
               !(device->GetCreationFlags()&D3D11_CREATE_DEVICE_SINGLETHREADED)) {
                Microsoft::WRL::ComPtr<ID3D11DeviceContext> immediate;device->GetImmediateContext(&immediate);
                Microsoft::WRL::ComPtr<ID3D11Multithread> protection;
                if(immediate && SUCCEEDED(immediate.As(&protection)) && protection) {
                    spacewarp_mt_was=protection->GetMultithreadProtected()!=FALSE;protection->SetMultithreadProtected(TRUE);
                }
            }
            system_maximum_={system_properties.graphicsProperties.maxSwapchainImageWidth,system_properties.graphicsProperties.maxSwapchainImageHeight};
            XrGraphicsRequirementsD3D11KHR requirements{};requirements.type=XR_TYPE_GRAPHICS_REQUIREMENTS_D3D11_KHR;
            checked(api<PFN_xrGetD3D11GraphicsRequirementsKHR>("xrGetD3D11GraphicsRequirementsKHR",instance_)(instance_,system,&requirements),"XR device requirements");
            Microsoft::WRL::ComPtr<IDXGIDevice> dxgi;Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
            DXGI_ADAPTER_DESC desc{};
            if(FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi))) || FAILED(dxgi->GetAdapter(&adapter)) || FAILED(adapter->GetDesc(&desc)) ||
               desc.AdapterLuid.HighPart!=requirements.adapterLuid.HighPart || desc.AdapterLuid.LowPart!=requirements.adapterLuid.LowPart ||
               device->GetFeatureLevel()<requirements.minFeatureLevel) throw std::runtime_error("Game device differs from XR device requirements");
            // v1453: with build/xr-own-device, the session on the mod's own device (same adapter): the runtime never touches the game's
            // device, so spacewarp's waiting thread can send generated frames in their slots on SteamVR too. Any failure binds the game's device.
            ID3D11Device* session_device=device;
            if(own_device_wanted>0) {
                const bool vdxr=xr_runtime_name.find("VirtualDesktop")!=std::string::npos;
                if(vdxr && own_device_wanted!=2) own_device_why_="not needed (Virtual Desktop)";
                else if(own_device_wanted==3 && xr_runtime_name.find("SteamVR")==std::string::npos) own_device_why_="off: by default on SteamVR only (an xr-own-device file turns it on here)";
                else if(!own_device_blocked.empty()) own_device_why_="off after failures: "+own_device_blocked;
                else if(own_.create(device)) {session_device=own_.device();own_device_active_=true;own_device_why_="on";}
                else own_device_why_="failed: "+own_.why();
            }
            XrGraphicsBindingD3D11KHR binding{};binding.type=XR_TYPE_GRAPHICS_BINDING_D3D11_KHR;binding.device=session_device;
            XrSessionCreateInfo session{};session.type=XR_TYPE_SESSION_CREATE_INFO;session.next=&binding;session.systemId=system;
            XrResult created=api<PFN_xrCreateSession>("xrCreateSession",instance_)(instance_,&session,&session_);
            if(XR_FAILED(created) && own_device_active_) {  // v1453: a runtime that refuses the own device gets the game's, as before
                own_device_why_="runtime refused it ("+std::to_string(created)+")";own_device_active_=false;own_.reset();
                binding.device=device;created=api<PFN_xrCreateSession>("xrCreateSession",instance_)(instance_,&session,&session_);
            }
            checked(created,"Create game XR session");
            safe_mid::own_device.store(own_device_active_,std::memory_order_release);  // v1456: the mid points need neither the engine lock nor the window
            try {setup_refresh_rate_();} catch(...) {} // plan 1.6, opt-in; a failure leaves the policy inactive, never the session
            XrReferenceSpaceCreateInfo space{};space.type=XR_TYPE_REFERENCE_SPACE_CREATE_INFO;
            space.referenceSpaceType=XR_REFERENCE_SPACE_TYPE_LOCAL;space.poseInReferenceSpace.orientation.w=1;
            checked(api<PFN_xrCreateReferenceSpace>("xrCreateReferenceSpace",instance_)(session_,&space,&local_),"Create local XR space");
            PFN_xrVoidFunction enumerate_raw{};
            if(get_(instance_,"xrEnumerateReferenceSpaces",&enumerate_raw)==XR_SUCCESS && enumerate_raw) {
                PFN_xrEnumerateReferenceSpaces enumerate{};std::memcpy(&enumerate,&enumerate_raw,sizeof enumerate);
                uint32_t spaces_count{};
                if(enumerate(session_,0,&spaces_count,nullptr)==XR_SUCCESS && spaces_count && spaces_count<=16) {
                    std::array<XrReferenceSpaceType,16> spaces{};
                    if(enumerate(session_,spaces_count,&spaces_count,spaces.data())==XR_SUCCESS && spaces_count<=spaces.size() &&
                       std::find(spaces.begin(),spaces.begin()+spaces_count,XR_REFERENCE_SPACE_TYPE_STAGE)!=spaces.begin()+spaces_count) {
                        space.referenceSpaceType=XR_REFERENCE_SPACE_TYPE_STAGE;
                        (void)api<PFN_xrCreateReferenceSpace>("xrCreateReferenceSpace",instance_)(session_,&space,&floor_space_);
                    }
                }
            }
            if(controller_enabled_) create_actions();
            auto enumerate_formats=api<PFN_xrEnumerateSwapchainFormats>("xrEnumerateSwapchainFormats",instance_);
            checked(enumerate_formats(session_,0,&count,nullptr),"Get XR formats");
            std::vector<int64_t> formats(count);checked(enumerate_formats(session_,count,&count,formats.data()),"Read XR formats");
            if(std::find(formats.begin(),formats.end(),static_cast<int64_t>(format))==formats.end()) throw std::runtime_error("Game colour format is unsupported by XR");
            resize(width,height,format);
            device->GetImmediateContext(&context_);frame_fence_.Reset();ready_fence_.Reset();frame_fence_pending_=false;
            prepare_overlays();
        } catch(...) {close();throw;}
    }
    GameXr(const GameXr&)=delete;
    GameXr& operator=(const GameXr&)=delete;
    ~GameXr() {close();}
    // Called only on the game's Present thread, between XR frames. Replace both
    // eye chains together; a failed allocation leaves the old pair intact.
    bool resize(UINT width,UINT height,DXGI_FORMAT format) {
        if(width==width_ && height==height_ && format==format_) return false;
        const bool format_changed=format!=format_;
        if(frame_open_) throw std::runtime_error("Cannot resize an open XR frame");
        drain_spacewarp_();release_spacewarp_images_();sw_pending_=false;spacewarp_inline_pending.store(false,std::memory_order_relaxed);sw_colour_={};sw_colour_srv_={};real_warp_release_={};  // spacewarp: a generated frame would name the old swapchains
        if(sw_mid_armed_) {sw_mid_armed_=false;safe_mid::abandon();}  // v1450
        sw_settle_until_=GetTickCount64()+1000;sw_settle_min_=GetTickCount64()+250;++spacewarp_resizes;note_render_change();  // v1438: a second without generated frames (the skip above)
        for(auto& prev:sw_prev_) prev.valid=false;
        if(!width || !height || width>system_maximum_.width || height>system_maximum_.height ||
           width>D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || height>D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION)
            throw std::runtime_error("Game eye size exceeds XR texture limits");
        for(const auto& eye:maximum_eye_sizes_) if(width>eye.width || height>eye.height)
            throw std::runtime_error("Game output exceeds an XR eye's limits");
        ContextState::Scope graphics_scope(graphics_state_);
        auto create_chain=api<PFN_xrCreateSwapchain>("xrCreateSwapchain",instance_);
        auto enumerate_images=enumerate_images_();
        std::array<XrSwapchain,2> next{};
        std::array<std::vector<XrSwapchainImageD3D11KHR>,2> images;
        try {
            for(UINT eye=0;eye<2;++eye) {
                XrSwapchainCreateInfo info{};info.type=XR_TYPE_SWAPCHAIN_CREATE_INFO;
                info.usageFlags=XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT|XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
                info.format=format;info.width=width;info.height=height;info.sampleCount=1;info.faceCount=1;info.arraySize=1;info.mipCount=1;
                XrResult created=create_chain(session_,&info,&next[eye]);   /* v1724: identical with the late warp on: its pixel path draws into the color attachment */
                checked(created,"Create game eye swapchain");
                log_chain_event_(true,"Create game eye swapchain",width,height,next[eye]);
                uint32_t count{};checked(enumerate_images(next[eye],0,&count,nullptr),"Get eye images");
                images[eye].resize(count);for(auto& image:images[eye]) image.type=XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR;
                checked(enumerate_images(next[eye],count,&count,reinterpret_cast<XrSwapchainImageBaseHeader*>(images[eye].data())),"Read eye images");
                if(images[eye].empty()) throw std::runtime_error("XR returned no swapchain images");
                for(const auto& image:images[eye]) {
                    D3D11_TEXTURE2D_DESC actual{};image.texture->GetDesc(&actual);
                    if(!eye_texture_matches(actual,width,height,format))
                        throw std::runtime_error("XR eye texture differs: actual "+std::to_string(actual.Width)+"x"+
                            std::to_string(actual.Height)+" format="+std::to_string(actual.Format)+"; requested "+
                            std::to_string(width)+"x"+std::to_string(height)+" format="+std::to_string(format));
                }
            }
        } catch(...) {for(auto chain:next) if(chain) xrDestroySwapchain(chain);throw;}
        try {
            drain_gpu_for_surface();
            for(auto& chain:chains_) if(chain) {
                log_chain_event_(false,"Destroy replaced eye swapchain",width_,height_,chain);
                chain_sizes_.erase(chain);forget_lease_(chain);if(own_device_active_) own_.forget(chain_key_(chain));checked(xrDestroySwapchain(chain),"Destroy replaced eye swapchain");chain=XR_NULL_HANDLE;
            }
        } catch(...) {for(auto chain:next) if(chain) xrDestroySwapchain(chain);throw;}
        chains_=next;images_=std::move(images);width_=width;height_=height;format_=format;rendered_mask_=0;menu_band_width_=0; // prepare_overlays rebuilds the band chain
        resolve_.reset();
        // The alpha blit requires the watch target and face to share a typed format; a format change must retire both
        // wrist chains rather than draw through a stale-format RTV.
        if(format_changed) {
            for(unsigned side=0;side<2;++side) if(wrist_chains_[side]) wrist_recreate_[side]=true;
            if(wrist_chains_[0]) wrist_want_[0]={wrist_watch_canvas,wrist_watch_canvas};
        }
        wrist_watch_blitter_.clear(); // drop the cached cluster SRV; dxgi_probe republishes in the new format
        for(auto chain:chains_) chain_sizes_[chain]={width,height};
        for(UINT eye=0;eye<2;++eye) {
            D3D11_TEXTURE2D_DESC actual{};images_[eye][0].texture->GetDesc(&actual);eye_texture_formats[eye]=actual.Format;
        }
        for(auto& size:swapchain_eye_sizes) size={static_cast<int32_t>(width),static_cast<int32_t>(height)};
        last_good_projection_.reset(); // it references the replaced eye chains
        if(context_) ensure_menu_band_chain(); // the band chain is rebuilt at its final size now, between frames, not on first use by a menu or authored frame
        return true;
    }
    const std::array<XrView,2>* tracking_views() const {
        return running_ && views_valid_ && continuity_.usable()?&views_:nullptr;
    }
    // The eye views of this frame as the layers will carry them. Alternate mode: the eye rendered this frame is the recorded
    // render view, the other eye is its kept record (its own pose, never this frame's). Paired mode: rendered_views_ (unchanged).
    std::array<EyeRecord<XrView>,2> alt_effective_() const {
        std::array<EyeRecord<XrView>,2> out=alt_records_;
        for(int eye=0;eye<2;++eye) if(alternate_fresh_eye<0 || eye==alternate_fresh_eye) {
            const auto e=static_cast<std::size_t>(eye);
            out[e]={rendered_views_[e],alternate_frame,pose_epoch(),true,rendered_display_times_[e],rendered_locate_cpu_times_[e]};
        } else if(stale_warped_(static_cast<UINT>(eye))) out[static_cast<std::size_t>(eye)].view=stale_target_[static_cast<std::size_t>(eye)]; // v792: warped to it
        return out;
    }
    // True when both eyes can be submitted with views that match their images. Paired mode: the old rendered_mask_==3 rule.
    bool tracked_pair_() const {
        if(!alternate_enabled) return rendered_mask_==3;
        return alternate_pair_ready(rendered_mask_,alternate_fresh_eye,build_layer_views(alt_effective_(),alternate_frame,pose_epoch()).ok);
    }
    XrView tracked_view_(UINT eye) const {return alternate_enabled?build_layer_views(alt_effective_(),alternate_frame,pose_epoch()).views[eye]:rendered_views_[eye];}
    // The eye that was not rendered this frame needs its kept image, at the swapchain's size.
    bool alt_kept_ok_(bool nonfree) const {
        if(!alternate_enabled || alternate_fresh_eye<0) return true;
        if(nonfree) return false; // authored scene / settings panel: a single fresh eye is never paired with a kept one (the probe drops these frames already)
        const auto& kept=alt_kept_[static_cast<std::size_t>(1-alternate_fresh_eye)];
        if(!kept) return false;
        D3D11_TEXTURE2D_DESC desc{};kept->GetDesc(&desc);
        return eye_texture_matches(desc,width_,height_,format_);
    }
    // Copies the eye image that was just rendered (after anti-aliasing / sharpening, before overlays) and its view for later frames.
    void keep_alternate_eye_(UINT eye,ID3D11Texture2D* processed) {
        auto& record=alt_records_[eye];
        record={};alt_processing_[eye]={};kept_camera_valid_[eye]=false;
        D3D11_TEXTURE2D_DESC desc{};processed->GetDesc(&desc);
        if(!(rendered_mask_&(1u<<eye))) return; // no view was recorded for this image: keep nothing
        if(!eye_texture_matches(desc,width_,height_,format_)) {alternate_error=true;return;}
        if(alt_kept_[eye]) {D3D11_TEXTURE2D_DESC have{};alt_kept_[eye]->GetDesc(&have);if(!eye_texture_matches(have,width_,height_,format_)) alt_kept_[eye].Reset();}
        if(!alt_kept_[eye]) {
            Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);
            desc.Usage=D3D11_USAGE_DEFAULT;desc.BindFlags=0;desc.CPUAccessFlags=0;desc.MiscFlags=0;
            if(FAILED(device->CreateTexture2D(&desc,nullptr,&alt_kept_[eye]))) {alternate_error=true;return;}
        }
        context_->CopyResource(alt_kept_[eye].Get(),processed);
        if(afw_capture_.pending && eye==afw_capture_.eye && alternate_frame>afw_capture_.frame) { // AFW capture: this eye's next native frame
            if(alternate_frame-afw_capture_.frame<=2) {
                wchar_t n[64];swprintf_s(n,L"afw-capture-%02d",afw_capture_.index);
                afw_capture_save_(afw_capture_.rebuilt.Get(),std::wstring(n)+L"-rebuilt");afw_capture_save_(alt_kept_[eye].Get(),std::wstring(n)+L"-native");afw_capture_save_(afw_capture_.prev.Get(),std::wstring(n)+L"-held");if(afw_capture_.fresh) afw_capture_save_(afw_capture_.fresh.Get(),std::wstring(n)+L"-fresh");if(afw_capture_.fresh_depth) afw_capture_save_(afw_capture_.fresh_depth.Get(),std::wstring(n)+L"-freshdepth");if(afw_capture_.fresh_rig) afw_capture_save_(afw_capture_.fresh_rig.Get(),std::wstring(n)+L"-freshrig");
                ++afw_capture_.index;++afw_captures_saved;--afw_capture_requested;
            }
            afw_capture_.pending=false;
        }
        alt_processing_[eye]=transfer_processing_[eye];
        record={rendered_views_[eye],alternate_frame,pose_epoch(),true,rendered_display_times_[eye],rendered_locate_cpu_times_[eye]};
        kept_cameras_[eye]=rendered_cameras_[eye];kept_camera_valid_[eye]=rendered_camera_frame_[eye]==alternate_frame; // v796
        // AFW: this fresh eye's image, depth and game camera (with the other eye's camera at this Setup: where it is rebuilt).
        if(afw::runtime().requested.load() && kept_camera_valid_[eye] && stale_target_camera_frame_[1-eye]==alternate_frame && stale_depth_frame_[eye]==alternate_frame && stale_depth_[eye])
            if(ModGpuScope afw_capture_scope(context_.Get(),ModSpan::afw_capture);true) afw::runtime().capture(context_.Get(),static_cast<int>(eye),alternate_frame,alt_kept_[eye].Get(),rendered_cameras_[eye],stale_target_cameras_[1-eye],
                stale_depth_[eye].Get(),stale_depth_width_[eye],stale_depth_height_[eye],
                stale_rig_live_[eye] && stale_rig_frame_[eye]==alternate_frame?stale_rig_[eye].Get():nullptr,stale_rig_width_[eye],stale_rig_height_[eye],
                {std::tan(rendered_views_[eye].fov.angleLeft),std::tan(rendered_views_[eye].fov.angleRight),std::tan(rendered_views_[eye].fov.angleUp),std::tan(rendered_views_[eye].fov.angleDown)});
        kept_play_[eye]=rendered_play_[eye];kept_play_[eye].valid=kept_play_[eye].valid && kept_camera_valid_[eye]; // v1184
    }
    // ---- spacewarp (see spacewarp_enabled) ----
    static DXGI_FORMAT sw_typeless_(DXGI_FORMAT f) noexcept {
        switch(f) {
        case DXGI_FORMAT_R8G8B8A8_UNORM:case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:case DXGI_FORMAT_R8G8B8A8_TYPELESS:return DXGI_FORMAT_R8G8B8A8_TYPELESS;
        case DXGI_FORMAT_B8G8R8A8_UNORM:case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:case DXGI_FORMAT_B8G8R8A8_TYPELESS:return DXGI_FORMAT_B8G8R8A8_TYPELESS;
        default:return f;
        }
    }
    static DXGI_FORMAT sw_srgb_(DXGI_FORMAT f) noexcept {  // an 8-bit image read or written in linear light; other formats as they are
        switch(sw_typeless_(f)) {
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
        default:return f;
        }
    }
    // The eye's final image of this Present (after its overlays), before its swapchain image is released: the generated frame's source.
    void keep_spacewarp_eye_(UINT eye,ID3D11Texture2D* image,const XrCompositionLayerProjectionView& layer) noexcept {
        try {
            sw_layer_pose_[eye]=layer.pose;sw_layer_fov_[eye]=layer.fov;
            D3D11_TEXTURE2D_DESC d{};image->GetDesc(&d);const auto typeless=sw_typeless_(d.Format);
            if(sw_colour_[eye]) {D3D11_TEXTURE2D_DESC h{};sw_colour_[eye]->GetDesc(&h);if(h.Width!=d.Width || h.Height!=d.Height || h.Format!=typeless) {sw_colour_[eye].Reset();sw_colour_srv_[eye].Reset();}}
            if(!sw_colour_[eye]) {
                Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);
                D3D11_TEXTURE2D_DESC k=d;k.Format=typeless;k.Usage=D3D11_USAGE_DEFAULT;k.BindFlags=D3D11_BIND_SHADER_RESOURCE;k.CPUAccessFlags=0;k.MiscFlags=0;
                if(FAILED(device->CreateTexture2D(&k,nullptr,&sw_colour_[eye]))) return;
                D3D11_SHADER_RESOURCE_VIEW_DESC v{};v.Format=sw_srgb_(d.Format);v.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;v.Texture2D.MipLevels=1;
                if(FAILED(device->CreateShaderResourceView(sw_colour_[eye].Get(),&v,&sw_colour_srv_[eye]))) {sw_colour_[eye].Reset();return;}
            }
            context_->CopyResource(sw_colour_[eye].Get(),image);sw_kept_[eye]=true;
            if(sw_truth_pending_[eye]>=0) {   // truth mode: the real frame rendered for the slot the kept capture generated
                const int n=sw_truth_pending_[eye];sw_truth_pending_[eye]=-1;
                // the very next real frame, for the generated frame's slot (a runtime skips slots after a slow frame: that frame is not its truth)
                // and both game frames of the pair as long as a period (within 15 %): the game steps by its frame time, so a slow frame (a
                // capture, a hitch) makes a step the history could not predict, which is the hitch's error and not the warp's
                const double per=static_cast<double>(pacer_.base>0?pacer_.base:frame_.predictedDisplayPeriod);
                // (relative: the truth frame's interval within 15 % of the history frame's, both under 1.5 periods; the slot check above keeps them on time)
                const double g_hist=static_cast<double>(sw_truth_gap_),g_truth=static_cast<double>(sw_waits_[0]-sw_waits_[1]);
                const bool timed=g_hist>.5*per && g_hist<1.5*per && g_truth>.5*per && g_truth<1.5*per && std::abs(g_truth-g_hist)<=.15*g_hist;
                if(alternate_frame==sw_truth_frame_+1 && frame_.predictedDisplayTime==sw_truth_slot_ && timed) {wchar_t s[64];swprintf_s(s,L"sw-truth-%02d-e%u-truth",n,eye);afw_capture_save_(sw_colour_[eye].Get(),s);}
                else {sw_truth_missed_=true;if(eye==0 && !timed) ++spacewarp_truth_irregular;}
                if(sw_truth_pending_[0]<0 && sw_truth_pending_[1]<0 && sw_capture_index_==n) {
                    if(sw_truth_missed_) {wchar_t s[64];swprintf_s(s,L"sw-truth-%02d-",n);afw_capture_drop_(s);++spacewarp_truth_missed;}   // the same index again
                    else {++sw_capture_index_;++spacewarp_truth_saved;++spacewarp_captures_saved;--spacewarp_capture_requested;}
                    sw_truth_missed_=false;
                }
            }
            if(eye==0 && sw_capture_pending_) {  // `spacewarp capture`: the real image after the generated one completes the triple
                sw_capture_pending_=false;
                if(alternate_frame==sw_capture_frame_+1) {
                    wchar_t n[64];swprintf_s(n,L"sw-capture-%02d-next",sw_capture_index_);afw_capture_save_(sw_colour_[0].Get(),n);
                    if(spacewarp_overlays) sw_capture_next_ui_=static_cast<int>(sw_capture_index_);  // v1432: and the same frame with its overlays
                    ++sw_capture_index_;++spacewarp_captures_saved;--spacewarp_capture_requested;
                }
            }
        } catch(...) {}
    }
    // After the real frame's xrEndFrame: the frame for the next display slot, from this one (both eyes, into their swapchains, released),
    // and its layers. Any missing input skips it (the runtime then shows the real frame again, as without spacewarp).
    // v1418: this real frame's depth, game camera and drawn grips become the eye's previous frame for the next generated one
    void keep_spacewarp_prev_(UINT eye,const SwRigid& S,const SwRigid& O,const std::array<SwRigid,2>& grips,const WarpCamera& cam,const XrFovf& fov,
                              const std::array<double,9>& colour_m,const std::array<double,4>& colour_tan) noexcept {
        auto& prev=sw_prev_[eye];prev.valid=false;
        try {
            ID3D11Texture2D* const source=stale_depth_[eye].Get();if(!source) return;
            D3D11_TEXTURE2D_DESC d{};source->GetDesc(&d);
            if(d.SampleDesc.Count!=1 || (d.Format!=DXGI_FORMAT_R32_TYPELESS && d.Format!=DXGI_FORMAT_R32_FLOAT)) return;
            D3D11_TEXTURE2D_DESC have{};if(sw_prev_depth_[eye]) sw_prev_depth_[eye]->GetDesc(&have);
            if(!sw_prev_depth_[eye] || have.Width!=d.Width || have.Height!=d.Height || have.Format!=d.Format || have.MipLevels!=d.MipLevels || have.ArraySize!=d.ArraySize) {
                sw_prev_depth_[eye].Reset();sw_prev_srv_[eye].Reset();
                D3D11_TEXTURE2D_DESC n=d;n.Usage=D3D11_USAGE_DEFAULT;n.BindFlags=D3D11_BIND_SHADER_RESOURCE;n.CPUAccessFlags=0;n.MiscFlags=0;
                Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);
                if(FAILED(device->CreateTexture2D(&n,nullptr,&sw_prev_depth_[eye]))) {sw_prev_depth_[eye].Reset();return;}
                D3D11_SHADER_RESOURCE_VIEW_DESC v{};v.Format=DXGI_FORMAT_R32_FLOAT;v.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;v.Texture2D.MipLevels=1;
                if(FAILED(device->CreateShaderResourceView(sw_prev_depth_[eye].Get(),&v,&sw_prev_srv_[eye]))) {sw_prev_depth_[eye].Reset();sw_prev_srv_[eye].Reset();return;}
            }
            {SwGenCopyScope copy_scope(sw_gen_gpu_);context_->CopyResource(sw_prev_depth_[eye].Get(),source);}  // after this eye's pass on the same context: the pass read the old copy
            prev.S=S;prev.O=O;prev.grips=grips;prev.hand_bits=cam.hand_bits;prev.m10=cam.m10;prev.m11=cam.m11;prev.elbows=cam.elbows;prev.elbow_bits=cam.elbow_bits;
            prev.tan={std::tan(fov.angleLeft),std::tan(fov.angleRight),std::tan(fov.angleUp),std::tan(fov.angleDown)};
            prev.width=stale_depth_width_[eye];prev.height=stale_depth_height_[eye];prev.frame=alternate_frame;prev.valid=true;
            prev.colour_ok=false;   // 2026-11-29 (temporal fill): this frame's colour too, with its colour camera
            if((spacewarp_temporal_fill || spacewarp_glass_vote) && sw_colour_[eye] && sw_colour_srv_[eye]) {   // v1600: the glass vote needs the previous colour too
                D3D11_TEXTURE2D_DESC cd{};sw_colour_[eye]->GetDesc(&cd);
                if(sw_prev_colour_[eye]) {D3D11_TEXTURE2D_DESC h{};sw_prev_colour_[eye]->GetDesc(&h);if(h.Width!=cd.Width || h.Height!=cd.Height || h.Format!=cd.Format) {sw_prev_colour_[eye].Reset();sw_prev_colour_srv_[eye].Reset();}}
                if(!sw_prev_colour_[eye]) {
                    Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);D3D11_SHADER_RESOURCE_VIEW_DESC sv{};sw_colour_srv_[eye]->GetDesc(&sv);
                    if(FAILED(device->CreateTexture2D(&cd,nullptr,&sw_prev_colour_[eye])) || FAILED(device->CreateShaderResourceView(sw_prev_colour_[eye].Get(),&sv,&sw_prev_colour_srv_[eye])))
                        {sw_prev_colour_[eye].Reset();sw_prev_colour_srv_[eye].Reset();}
                }
                // v1547 (user: "spacewarp got more expensive for the GPU; can it be cheaper at the same quality"): no full-resolution copy; the kept
                // image and the previous one trade places once both eyes' passes ran (generate_spacewarp_'s exit: the other eye's stereo fill
                // reads this eye's kept image), and the next real frame's keep_spacewarp_eye_ overwrites the old one
                if(sw_prev_colour_[eye]) {sw_prev_swap_[eye]=true;prev.colour_m=colour_m;prev.colour_tan=colour_tan;prev.colour_ok=true;}
            }
        } catch(...) {prev.valid=false;}
    }
    void release_spacewarp_images_() noexcept {
        for(UINT eye=0;eye<2;++eye) if(sw_acquired_[eye]) {
            XrSwapchainImageReleaseInfo release{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
            if(!(sw_q_sent_ && defer_release_(eye)) && XR_FAILED(xrReleaseSwapchainImage(chains_[eye],&release))) sw_fail_(3528);   // step 2: after a queued real frame the release waits for its end
            sw_acquired_[eye]=false;
        }
    }
    // 2026-11-29: once a real frame (eye 0), for each tracked hand: score the two predictions made one real frame ago against the drawn grip
    // this frame shows (local play space), update their error EMAs and the controller's weight, and predict the next real frame both ways
    // (the drawn grip's last step again; the controller's located one-period step times the real interval in periods).
    void learn_hand_steps_(const WarpCamera& cam,const SwRigid& O,const std::array<SwRigid,2>& grip_step,XrTime display,XrTime period) noexcept {
        const SwRigid Oi=O.inverse();
        // mean squared distance at the grip, 8 cm along each of its axes and, with a weapon in the hand, at the weapon's far end (in the grip's
        // own frame): a 60 cm blade turns a small wrong turn into a large miss at its tip (DOTO body runs: the hip-sweep error was the blade)
        const auto err=[](const SwRigid& a,const SwRigid& b,const std::array<double,3>* tip) {
            static constexpr std::array<std::array<double,3>,4> pts{{{0,0,0},{.08,0,0},{0,.08,0},{0,0,.08}}};double s=0;
            for(const auto& q:pts) {const auto x=a.apply(q),y=b.apply(q);for(int i=0;i<3;++i) s+=(x[i]-y[i])*(x[i]-y[i]);}
            if(tip) {const auto x=a.apply(*tip),y=b.apply(*tip);for(int i=0;i<3;++i) s+=(x[i]-y[i])*(x[i]-y[i]);return s/5;}
            return s/4;};
        for(unsigned side=0;side<2;++side) {
            auto& h=sw_hand_learn_[side];
            if(!(cam.hand_bits>>side&1u) || !(period>0)) {h.have=false;h.preds=false;continue;}
            const auto& g=cam.hands[side];
            const SwRigid G=sw_from_world_camera({g.position.x,g.position.y,g.position.z},
                {{{g.basis[0].x,g.basis[0].y,g.basis[0].z},{g.basis[1].x,g.basis[1].y,g.basis[1].z},{g.basis[2].x,g.basis[2].y,g.basis[2].z}}});
            const SwRigid pose=Oi*G;
            std::array<double,3> tip{};const std::array<double,3>* tip_p=nullptr;   // the held weapon's far end in the grip's own frame
            if(const auto& w=spacewarp_weapon[side];w.valid) {
                const Vec3 x=g.position+g.basis[0]*w.b[0]+g.basis[1]*w.b[1]+g.basis[2]*w.b[2];tip=G.inverse().apply({x.x,x.y,x.z});tip_p=&tip;}
            const bool next=h.have && h.frame+1==alternate_frame && display>h.display;
            if(next && h.preds && !h.clamped) {
                const double sr=err(h.pred_rep,pose,tip_p),sc=err(h.pred_ctl,pose,tip_p);
                // 2026-11-29 (paired truth A/B, v1544: the inverse-variance weight e_rep/(e_rep+e_ctl) lost to the drawn step alone in D2 - sweeps 8/1,
                // reaches 12/0 - and won in DOTO - reaches 9/0): that rule holds for two predictions with independent errors, and these share most of
                // theirs (both miss what the body does to a drawn hand: the reach clamp, the shoulder). The weight that minimises the blend's own
                // squared error, w = E[(T-A).(B-A)] / E[|B-A|^2] (A the drawn repeat, B the controller, T the next real frame), learns either game.
                if(sr<.04 && sc<.04) {   // a jump over 20 cm (a teleport) teaches nothing
                    h.e_rep+=(sr-h.e_rep)*.15;h.e_ctl+=(sc-h.e_ctl)*.15;
                    const auto [ab,bb]=spacewarp_blend_terms(h.pred_rep,h.pred_ctl,pose,tip_p);   // spacewarp_math.hpp
                    h.s_ab+=(ab-h.s_ab)*.15;h.s_bb+=(bb-h.s_bb)*.15;
                    if(h.s_bb>1e-8) h.w=std::clamp(h.s_ab/h.s_bb,0.,1.);   // both predictions within 0.1 mm of each other: nothing to choose, keep w
                }
            }
            const double k=next?std::clamp(static_cast<double>(display-h.display)/static_cast<double>(period),.5,4.):1.;
            if(next) {h.pred_rep=(pose*h.pose.inverse())*pose;h.pred_ctl=grip_step[side].power(k)*pose;}
            h.preds=next;h.clamped=cam.reach_over[side]>.01f;h.pose=pose;h.display=display;h.frame=alternate_frame;h.have=true;
        }
    }
    // retarget (variable rate): before this real frame's own xrEndFrame, its image moved to its display time; returns which eyes were redrawn (their
    // layer poses in sw_views_). Nothing the next generated frame starts from may change: the per-frame state is put back.
    unsigned retarget_real_(const XrFrameEndInfo& real) noexcept {
        const auto play=sw_play_;const auto off=sw_hand_off_;
        sw_retarget_mask_=0;generate_spacewarp_(real,true);
        sw_play_=play;sw_hand_off_=off;release_spacewarp_images_();
        return sw_retarget_mask_;
    }
    unsigned sw_retarget_mask_{};bool sw_pose_only_{};std::array<ID3D11Texture2D*,2> sw_retarget_into_{},sl_eye_tex_{};std::uint64_t sl_retargeted_{};
    // plan item 4 (knob build/spacewarp-per-slot): the in-between slots 2 and 3 of a pinned k >= 3 get their own extrapolation (one thread; at most 3 distinct frames, then repeats)
    std::array<std::array<XrSwapchain,2>,kPools> gen_chains_{};std::array<std::array<std::vector<XrSwapchainImageD3D11KHR>,2>,kPools> gen_images_;
    std::array<std::array<UINT,2>,kPools> gen_w_{},gen_h_{};DXGI_FORMAT gen_fmt_{};Microsoft::WRL::ComPtr<ID3D11Texture2D> sw_pool_scratch_;   // [q][0] only: one double-wide chain per pool
    std::array<std::array<XrCompositionLayerProjectionView,2>,slot_schedule::kMaxGen+1> sw_extra_views_{};std::array<SwRigid,slot_schedule::kMaxGen+1> sw_extra_shown_{};   /* indexed by the slot multiple m <= kMaxGen */unsigned sw_extra_ok_{};
    std::uint64_t spacewarp_extra_frames{},spacewarp_extra_shown{};
    unsigned d_pass_mask_{~0u};
    void generate_extra_slots_(const XrFrameEndInfo& real) noexcept {
        sw_extra_ok_=0;
        if(!spacewarp_per_slot || !sw_full_ || !sw_pinned_ || pacer_.variable || pacer_.k<3 || spacewarp_truth || !sw_keep_ || !width_ || !height_) return;
        const int m=std::min(pacer_.k-1,3);
        try {
            if(gen_fmt_!=format_) for(auto& w:gen_w_) w={};   // a new format: rebuilt
            for(int j=2;j<=m;++j) {const auto q=static_cast<std::size_t>(j-2);
                rebuild_overlay_chain(gen_chains_[q][0],gen_images_[q][0],gen_w_[q][0],gen_h_[q][0],2*width_,height_,"spacewarp slot "+std::to_string(j));}
            gen_fmt_=format_;
        } catch(...) {sw_fail_(3596);return;}
        const auto play=sw_play_;const auto off=sw_hand_off_;
        for(int j=2;j<=m;++j) {if(!(d_pass_mask_>>(j-1)&1u)) continue;generate_spacewarp_(real,false,j);sw_play_=play;sw_hand_off_=off;if(sw_extra_ok_>>j&1u) ++spacewarp_extra_frames;}
    }
    // v1694 stores (xr_own_device.hpp make_store): generated frames drawn into shared textures, copied by the frame thread into gen_out_ (one
    // double-wide runtime chain, its images the runtime's own, not mirrored) as it sends each one. build/slot-gen-chains: a chain per pool, as before.
    struct GenStore {Microsoft::WRL::ComPtr<ID3D11Texture2D> game,on_own;std::uint64_t copied{};};
    GenStore rep_store_{};XrTime rep_slot_{};bool rep_ok_{};std::uint64_t sl_fresh_repeats_{},sl_fresh_fail_{},sl_rep_snaps_{};std::array<ID3D11Texture2D*,2> sl_eye_mirror_{};
    std::array<GenStore,kPools> gen_store_{};XrSwapchain gen_out_{};std::vector<ID3D11Texture2D*> gen_out_images_;UINT gen_out_w_{},gen_out_h_{};
    std::uint64_t gen_out_fail_{};bool gen_store_refused_{};inline static bool slot_gen_chains=false;
    bool gen_stores_on_() const noexcept {return own_device_active_ && !slot_gen_chains && !gen_store_refused_;}
    bool ensure_gen_stores_() {
        const UINT w=2*width_,h=height_;
        if(!gen_out_ || gen_out_w_!=w || gen_out_h_!=h || gen_fmt_!=format_) {
            if(gen_out_) {drain_gpu_for_surface();try {destroy_overlay_chain(gen_out_,"Destroy generated frame chain");} catch(...) {}gen_out_=XR_NULL_HANDLE;}
            gen_out_images_.clear();for(auto& st:gen_store_) st={};rep_store_={};rep_ok_=false;gen_out_rec_={};gen_out_src_=0;gen_out_real_=false;sl_last_via_out_=false;
            XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};info.format=format_;info.usageFlags=XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT|XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
            info.width=w;info.height=h;info.sampleCount=1;info.faceCount=1;info.arraySize=1;info.mipCount=1;
            create_overlay_chain(info,gen_out_,"Create generated frame chain");
            const auto raw=api<PFN_xrEnumerateSwapchainImages>("xrEnumerateSwapchainImages",instance_);uint32_t n{};   // raw: the runtime's images (the own device copies into them)
            checked(raw(gen_out_,0,&n,nullptr),"Count generated frame images");std::vector<XrSwapchainImageD3D11KHR> im(n,{XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR});
            checked(raw(gen_out_,n,&n,reinterpret_cast<XrSwapchainImageBaseHeader*>(im.data())),"Read generated frame images");
            for(const auto& i:im) gen_out_images_.push_back(i.texture);gen_out_w_=w;gen_out_h_=h;
        }
        if(gen_out_images_.empty()) return false;
        D3D11_TEXTURE2D_DESC d{};gen_out_images_[0]->GetDesc(&d);d.BindFlags|=D3D11_BIND_RENDER_TARGET;
        for(auto& st:gen_store_) if(!st.game && !own_.make_store(d,st.game,st.on_own)) return false;
        if(!rep_store_.game && !own_.make_store(d,rep_store_.game,rep_store_.on_own)) return false;
        return true;
    }
    // The frame thread, sending generated frame q (its pass finished): the store into the next image of gen_out_, released (rt held)
    std::string pair_check_json_() const {   // v1711: per shown kind [real on time, early, late, generated, repeat-real, repeat-generated]
        const auto row=[&](const char* name,std::size_t i) {std::string t=std::string("\"")+name+"\":[";for(std::size_t k=0;k<6;++k) t+=(k?",":"")+std::to_string(sl_pc_[i][k]);return t+"]";};
        return "{"+row("kinds",0)+","+row("left_right",1)+","+row("gen_out",2)+","+row("late_end",3)+","+row("skipped",4)+"}";}
    bool send_gen_store_(int q) noexcept {
        if(q<0 || q>=kPools) return false;auto& g=sl_gen_[static_cast<std::size_t>(q)];if(!send_store_(gen_store_[static_cast<std::size_t>(q)],g.src)) return false;gen_out_rec_=g;gen_out_real_=false;gen_out_q_=q;return true;}   // the pool stays busy until its frame is shown or dropped: nothing else writes it
    /* v1713: a real frame's two eye mirrors (own device, finished) into the next image of gen_out_, released (rt held); true: its eyes can name gen_out_ */
    bool send_real_(const std::array<ID3D11Texture2D*,2>& m,std::uint64_t src) noexcept {
        if(!gen_out_ || !m[0] || !m[1]) return false;
        XrSwapchainImageAcquireInfo a{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};uint32_t i{};
        if(XR_FAILED(raw_acquire_image_(gen_out_,&a,&i)) || i>=gen_out_images_.size()) {++gen_out_fail_;return false;}
        XrSwapchainImageWaitInfo w{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};w.timeout=20'000'000;const auto ready=raw_wait_image_(gen_out_,&w);
        XrSwapchainImageReleaseInfo r{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        if(XR_FAILED(ready) || ready==XR_TIMEOUT_EXPIRED) {++gen_out_fail_;return false;}
        const bool ok=own_.copy_region(gen_out_images_[i],0,m[0])!=0 && own_.copy_region(gen_out_images_[i],width_,m[1])!=0;
        if(XR_FAILED(raw_release_image_(gen_out_,&r))) {++gen_out_fail_;return false;}
        if(ok) gen_out_src_=src;
        return ok;
    }
    void name_out_(std::vector<SwQItem>& v) const noexcept {   /* the real eye chains' views now name gen_out_ (right eye at +width_) */
        for(auto& it:v) if(it.kind==0) for(UINT e=0;e<2;++e) {auto& si=it.views[e].subImage;if(si.swapchain==chains_[e]) {si.swapchain=gen_out_;si.imageRect.offset.x+=static_cast<std::int32_t>(e*width_);si.imageArrayIndex=0;}}}
    bool send_store_(GenStore& st,std::uint64_t src) noexcept {
        if(!gen_out_ || !st.on_own) return false;
        XrSwapchainImageAcquireInfo a{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};uint32_t i{};
        if(XR_FAILED(raw_acquire_image_(gen_out_,&a,&i)) || i>=gen_out_images_.size()) {++gen_out_fail_;return false;}
        XrSwapchainImageWaitInfo w{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};w.timeout=20'000'000;const auto ready=raw_wait_image_(gen_out_,&w);
        XrSwapchainImageReleaseInfo r{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        if(XR_FAILED(ready) || ready==XR_TIMEOUT_EXPIRED) {++gen_out_fail_;if(XR_SUCCEEDED(ready)) {} return false;}   // an unwaited image stays acquired: the next acquire fails until the runtime is back (counted)
        st.copied=own_.copy_store(gen_out_images_[i],st.on_own.Get());
        if(XR_FAILED(raw_release_image_(gen_out_,&r))) {++gen_out_fail_;return false;}
        if(st.copied) gen_out_src_=src;
        return st.copied!=0;
    }
    void destroy_gen_chains_() noexcept {
        if(gen_out_) {try {destroy_overlay_chain(gen_out_,"Destroy generated frame chain");} catch(...) {}gen_out_=XR_NULL_HANDLE;}gen_out_images_.clear();gen_out_w_=gen_out_h_=0;for(auto& st:gen_store_) st={};gen_out_rec_={};gen_out_src_=0;gen_out_real_=false;sl_last_via_out_=false;
        for(std::size_t q=0;q<static_cast<std::size_t>(kPools);++q) for(UINT eye=0;eye<2;++eye) {auto& c=gen_chains_[q][eye];if(c) {try {destroy_overlay_chain(c,"Destroy spacewarp slot chain");} catch(...) {}c=XR_NULL_HANDLE;}
            gen_images_[q][eye].clear();gen_w_[q][eye]=gen_h_[q][eye]=0;}
        sw_extra_ok_=0;
    }
    // ---- step b (docs/research/PRESENTER-DESIGN.md): delivery F, the frame thread owns every frame call ----
    // The game thread publishes a packet at its End point (eye images copied into a double-wide store on the game's own
    // context, the layer list, the display time it rendered for, the frame id) into a ring of three and returns at once.
    // The frame thread runs Wait/Begin/End every refresh: the newest complete packet (fence passed), else the generated
    // frame for this slot, else a repeat of the last shown image. The packet's eye images are copied into gen_out_, as a
    // real End is today, so one swapchain set is kept and both eyes come from one packet.
    struct PresenterPacket {
        bool on{},busy{},shown{};
        std::uint64_t id{},frame{};
        XrTime display{},rendered{};
        XrEnvironmentBlendMode blend{XR_ENVIRONMENT_BLEND_MODE_OPAQUE};
        std::vector<SwQItem> items;
        std::array<std::uint64_t,2> src{};
        std::array<ID3D11Texture2D*,2> depth{};std::array<bool,2> depth_ok{};
        SwRigid shown_world{};
        GenStore store{};
        GenStore own_depth[2],own_motion[2],own_rig[2];   /* v1754: own-queue gap inputs - shared copies of the game's stale depth, motion and rig mask, one per eye */
        GenStore own_colour[2];                           /* v1756: per-eye colour copies for the own-queue gap pass */
        std::uint64_t fence{};
        std::int64_t published_ns{};
        std::int64_t ready_ns{};   /* lab: the packet's GPU completion time (0: the real fence decides) */
    };
    struct PresenterGenerated {
        bool on{},busy{},shown{},stored{},store_failed{},backup{};   /* v1736: the fallback for a refresh whose real packet is expected */
        std::uint64_t id{};
        XrTime slot{},base{};
        std::array<XrCompositionLayerProjectionView,2> views{};
        SwRigid shown_world{};
        std::vector<SwQItem> items;
        XrEnvironmentBlendMode blend{XR_ENVIRONMENT_BLEND_MODE_OPAQUE};
        int pool{-1};
        std::uint64_t game_v{},copy{},src{};
        std::uint64_t own_v{};   /* v1755: gap frame drawn on the own device (own-queue): the signal_work() value its readiness is checked with */
        std::int64_t ready{};
        bool ready_reported{};   /* v1765: the gen_late histogram counted this frame once */
    };
    static constexpr int kPresenterRing=3;
    /* G: a packet can leave two gap slots (a three-period display step) and its real slot's backup, so the generated ring
       holds three speculative frames per packet plus the one the presenter is finishing: seven slots, not the packet ring's
       three. The next packet's passes are generated a whole real interval before their slots, while the previous packet's
       two gaps and backup still wait: five slots overwrote the next due gap (the first gap repeated every packet at R/3). */
    static constexpr int kPresenterGenRing=7;
    static constexpr XrTime kPresenterDisplaySlack=2'000'000;   /* v1730: packet and refresh display times differ by 0-3 us (rounding); a packet for this refresh counted as future cost 1129 of 1526 headset repeats */
    std::array<PresenterPacket,kPresenterRing> pr_pkt_{};
    std::array<PresenterGenerated,kPresenterGenRing> pr_gen_{};
    std::mutex pr_mutex_;
    int pr_pkt_next_{},pr_gen_next_{};
    std::uint64_t pr_pkt_seq_{},pr_gen_seq_{},pr_last_shown_id_{},pr_last_gen_id_{};
    std::vector<SwQItem> pr_last_items_;XrEnvironmentBlendMode pr_last_blend_{XR_ENVIRONMENT_BLEND_MODE_OPAQUE};XrTime pr_last_slot_{};SwRigid pr_last_world_{};bool pr_last_on_{};
    std::vector<SwQItem> pr_seed_items_;XrEnvironmentBlendMode pr_seed_blend_{XR_ENVIRONMENT_BLEND_MODE_OPAQUE};std::atomic<bool> pr_seed_ok_{false};
    std::atomic<XrTime> pr_display_{0},pr_period_{0};
    std::atomic<std::int64_t> pr_display_wall_{0};   /* the wall time of the Wait that returned pr_display_: the display/wall anchor G predicts its target from */
    std::atomic<std::uint64_t> pr_cycles_{};
    std::atomic<bool> pr_on_{false},pr_live_{false},pr_fault_{false};
    bool pr_start_pending_{};
    std::uint64_t pr_packets_{},pr_shown_real_{},pr_shown_generated_{},pr_shown_repeat_{},pr_ring_overwrites_{},pr_pair_bad_{},pr_order_errors_{},pr_begin_fail_{},pr_end_fail_{},pr_wait_fail_{},pr_uncopyable_{},pr_store_fail_{},pr_empty_{},pr_gen_posted_{},pr_gen_skipped_{},pr_gen_failed_{},pr_gen_dropped_{},pr_gen_late_dropped_{};
    /* v1732 G: the game's own packet publish intervals (its free-running rate), the content time last shown, and the G ladder's counters. */
    slot_schedule::Ring<64> pr_pub_gap_ns_;std::int64_t pr_last_pub_ns_{};XrTime pr_last_content_{},pr_last_target_{};
    std::uint64_t pr_stale_real_{},pr_gen_budget_skip_{},pr_content_backwards_{},pr_gen_two_pass_{};
    std::uint64_t pr_gen_fence_skip_{},pr_fence_wait_ema_ns_{};bool pr_fence_gen_guard_{};
    /* v1742: why a real frame posted no generated pass: sw_keep_ off, generation off in the session, or the frame thread not
       ready. pr_gen_bootstrap_ counts the passes posted while the pass-cost meter is still empty. */
    std::uint64_t pr_gen_skip_keep_{},pr_gen_skip_gen_{},pr_gen_skip_ready_{},pr_gen_bootstrap_{};
    /* v1736: the backup for the real slot. Posted after the packet's gap passes, on the own device; a real packet that is
       complete by the deadline is shown and the backup dropped unused, a late one lets the backup show. */
    std::uint64_t pr_backup_posted_{},pr_backup_shown_{},pr_backup_unused_{},pr_backup_budget_skip_{},pr_backup_skipped_margin_{};
    int pr_gen_slots_{};   /* G: the forecast display step (periods) to the next real packet, for the generated content share */
    /* v1733 G: the game's GPU and the compositor's share. The free-running game waits for the previously published packet's
       fence (one game frame in flight), and a GPU-busy governor stretches its frame interval so the game plus our passes sit
       near 80 % of wall time, leaving the compositor its 1.5 ms every refresh. The governor reads the same (game GPU, pass GPU)
       measurements the generation budget uses; a throttled Wait (SteamVR reports half rate) lowers the target to 70 %. */
    static constexpr int kPresenterHeadroomPct=80,kPresenterThrottlePct=70;
    /* ponytail: one knob-free constant, not a setting: 80 % for the game's frames and our passes leaves the compositor and
       Steam Link's encoder room; 85 % starts the sleep so the governor does not chase every 1 % fluctuation. */
    static constexpr double kPresenterGpuBusyLimitPct=85.;
    /* ponytail: the pass budget is 82 %, not the 80 % target: the busy measurement is a 0.5 s window and the game's own
       frame interval varies, so a few points under the 85 % sleep trigger keep a window from reading throttled on a
       harmless burst. With a snapped fill cadence the budget is raised to that cadence's own busy + 1 % (never past the
       85 % ceiling): a pass for every gap must be admitted, or the gap the governor paced for becomes a repeat. */
    static constexpr double kPresenterGenBudgetPct=82.;
    /* v1774: A GPU-bound game must not pay for speculative generated frames. The measured frame-fence
       wait is the GPU-back-pressure signal (the same signal the performance-mode advisor uses). When
       its slow average crosses 1 ms, stop admitting generated passes until it falls below 0.4 ms. */
    static constexpr std::uint64_t kPresenterFenceGuardOnNs=1'000'000,kPresenterFenceGuardOffNs=400'000;
    /* v1734 G: the fill rate. With every non-real refresh generated, r*g + (R-r)*p GPU-ms a second is the work; the rate
       at which that is exactly the busy target is r_fill. The game never runs faster than r_fill, so every gap has a pass.
       The cadence snaps to R, R/2 or R/3: an uneven real/generated mix reads worse than an even one. */
    static constexpr double kPresenterFillSnapFull=0.90;
    static constexpr double kPresenterFillFloorShare=1.0/4.0;
    double pr_r_fill_{},pr_snapped_rate_{},pr_snapped_busy_pct_{};
    std::int64_t pr_fill_interval_ns_{},pr_pace_end_ns_{},pr_pace_line_ns_{};
    /* v1735 G: the CPU cap. pr_game_work_from_ns_ is stamped at the end of this Present's hook, after the one-frame-in-flight
       wait and the pacing sleep: the next Present's timing.start_ns - it is the game's own work only. pr_cpu_med_ns_ and the
       cap's state are written at the start of present() and read by presenter_headroom_pace_ in that same present(), on the
       game's Present thread; the frame thread never touches them. */
    std::int64_t pr_game_work_from_ns_{};
    std::int64_t pr_cpu_med_ns_{},pr_cpu_p90_ns_{};
    /* v1738: the p90 cadence decision reads a 2 s window, not the 16-sample median ring: a uniform 12-16 ms game's p90 moved
       by a whole sample between frames and the snap chased it. Timestamped so the window is 2 s at any real rate. */
    struct PrCpuSample {std::int64_t at{},ns{};};
    std::array<PrCpuSample,512> pr_cpu_win_{};unsigned pr_cpu_win_n_{};
    int pr_cpu_div_{1};
    std::int64_t pr_cpu_up_since_ns_{};
    slot_schedule::Ring<64> pr_pace_work_ns_,pr_pace_tail_ns_;
    std::atomic<int> pr_headroom_pct_{kPresenterHeadroomPct};
    slot_schedule::Ring<64> pr_game_gpu_wait_ns_,pr_headroom_sleep_ns_,pr_wait_gap_ns_;
    std::uint64_t pr_game_wait_timeouts_{},pr_prev_pkt_fence_{};std::int64_t pr_prev_pkt_ready_{};
    double pr_gpu_busy_pct_{},pr_gpu_tokens_{};std::int64_t pr_token_t_{};
    std::uint64_t pr_passes_total_{},pr_busy_pkts0_{},pr_busy_passes0_{};std::int64_t pr_busy_t0_{};
    std::int64_t pr_throttled_ns_{},pr_last_throttle_ns_{},pr_last_wait_ns_{},pr_first_wait_ns_{},pr_last_wait_seen_ns_{};
    std::uint64_t pr_wait_hist_n_{};std::array<std::pair<std::int64_t,std::int64_t>,64> pr_wait_hist_{};
    inline static bool lab_pr_legacy_g{};   /* lab: replay v1732's G (p90 forecast, no GPU fence wait, no headroom governor) */
    /* v1729: every generated frame the presenter drops gets exactly one final reason (the two drop sites), and every repeat one primary
       reason plus co-occurring causes; the lab sums each reason object back to its total. */
    enum PrDropReason {pr_drop_ring_ready=0,pr_drop_ring_late,pr_drop_real_ready,pr_drop_real_late,pr_drop_slot_ended,pr_drop_store_failed,pr_drop_count};
    enum PrRepeatReason {pr_repeat_nothing_shown=0,pr_repeat_gen_store_busy,pr_repeat_gen_not_finished,pr_repeat_gen_wrong_slot,pr_repeat_no_real_complete,pr_repeat_no_real_yet,pr_repeat_no_packet,pr_repeat_no_gen,pr_repeat_count};
    enum PrRepeatCause {pr_cause_no_real_complete=0,pr_cause_no_gen,pr_cause_gen_not_finished,pr_cause_gen_wrong_slot,pr_cause_gen_store_busy,pr_cause_no_packet,pr_cause_no_real_yet,pr_cause_count};
    std::array<std::uint64_t,pr_drop_count> pr_drop_reason_{};
    std::array<std::uint64_t,pr_repeat_count> pr_repeat_reason_{};
    std::array<std::uint64_t,pr_cause_count> pr_repeat_cause_{};
    slot_schedule::Ring<256> pr_gen_target_us_;
    PresenterTraceWriter pr_trace_;
    static const char* pr_drop_name(int i) noexcept {static const char* const n[pr_drop_count]{"ring_ready","ring_late","real_ready","real_late","slot_ended","store_failed"};return i>=0&&i<pr_drop_count?n[i]:"?";}
    static const char* pr_repeat_name(int i) noexcept {static const char* const n[pr_repeat_count]{"nothing_shown","gen_store_busy","gen_not_finished","gen_wrong_slot","no_real_complete","no_real_yet","no_packet","no_gen"};return i>=0&&i<pr_repeat_count?n[i]:"?";}
    static const char* pr_cause_name(int i) noexcept {static const char* const n[pr_cause_count]{"no_real_complete","no_gen","gen_not_finished","gen_wrong_slot","gen_store_busy","no_packet","no_real_yet"};return i>=0&&i<pr_cause_count?n[i]:"?";}
    void presenter_drop_(int why) noexcept {++pr_gen_dropped_;if(why>=0&&why<pr_drop_count) ++pr_drop_reason_[static_cast<std::size_t>(why)];}
    void presenter_target_(XrTime target,XrTime slot) noexcept {if(target>0&&slot>0) pr_gen_target_us_.add((target-slot)/1000);}
    slot_schedule::Ring<64> pr_game_block_ns_,pr_age_ns_;
    bool presenter_selected_() const noexcept {
        return (delivery_variant==5 || delivery_variant==6 || delivery_variant==7) && sw_full_ && spacewarp_enabled && !alternate_enabled && !spacewarp_truth && !sl_mode_ && !pr_fault_.load(std::memory_order_relaxed);
    }
    bool pr_free_run_() const noexcept {return delivery_variant==6 || delivery_variant==7;}   /* G: the game is not paced and targets its own refresh per packet; 7 = G with the cheap gap warp (live menu choice) */
    std::string presenter_json_() const {
        const auto ms50=[](const slot_schedule::Ring<64>& r) {return static_cast<double>(r.pct(50))/1e6;};
        const auto ms90=[](const slot_schedule::Ring<64>& r) {return static_cast<double>(r.pct(90))/1e6;};
        const bool g=pr_free_run_();
        const std::uint64_t cycles=pr_cycles_.load(std::memory_order_relaxed);const XrTime per=pr_period_.load(std::memory_order_relaxed);
        const double secs=static_cast<double>(cycles)*static_cast<double>(per)*1e-9;
        std::ostringstream o;
        o<<"{\"on\":"<<(pr_on_.load(std::memory_order_relaxed)?1:0)<<",\"mode\":\""<<(g?"G":"F")<<"\""
         <<",\"game_interval_ms\":["<<ms50(pr_pub_gap_ns_)<<','<<ms90(pr_pub_gap_ns_)<<']'
         <<",\"real_fps\":"<<(secs>0?static_cast<double>(pr_shown_real_)/secs:0.)
         <<",\"stale_real\":"<<pr_stale_real_<<",\"gen_budget_skip\":"<<pr_gen_budget_skip_<<",\"gen_skip\":["<<pr_gen_skip_keep_<<','<<pr_gen_skip_gen_<<','<<pr_gen_skip_ready_<<"],\"gen_bootstrap\":"<<pr_gen_bootstrap_<<",\"unpaced\":"<<(free_run_unpaced?1:0)<<",\"cheap_gap\":["<<cheap_gap_frames_<<','<<cheap_gap_refused_<<']'<<",\"gap_half\":"<<gap_half_frames_<<",\"own_queue\":"<<(gen_own_queue_?1:0)<<",\"own_done\":"<<own_queue_frames_<<",\"own_refused\":"<<own_queue_refused_<<",\"gap_half_dbg\":["<<gap_half_try_<<','<<gap_half_ready_fail_<<','<<gap_half_pass_fail_<<','<<gap_half_info_[0]<<','<<gap_half_info_[1]<<','<<gap_half_info_[2]<<','<<gap_half_info_[3]<<','<<gap_half_info_[4]<<']'
         <<",\"gen_fence_skip\":"<<pr_gen_fence_skip_<<",\"gen_fence_ema_ms\":"<<static_cast<double>(pr_fence_wait_ema_ns_)/1e6
         <<",\"backup_posted\":"<<pr_backup_posted_<<",\"backup_shown\":"<<pr_backup_shown_
         <<",\"backup_unused\":"<<pr_backup_unused_<<",\"backup_budget_skip\":"<<pr_backup_budget_skip_
         <<",\"backup_skipped_margin\":"<<pr_backup_skipped_margin_
         <<",\"gen_two_pass\":"<<pr_gen_two_pass_<<",\"content_backwards\":"<<pr_content_backwards_
         <<",\"pinned_k\":"<<(g?0:pacer_.k)<<",\"packets_published\":"<<pr_packets_
         <<",\"refresh_fps\":"<<(pr_last_wait_seen_ns_>pr_first_wait_ns_?static_cast<double>(pr_cycles_.load(std::memory_order_relaxed)-1)*1e9/static_cast<double>(pr_last_wait_seen_ns_-pr_first_wait_ns_):0.)
         <<",\"gpu_busy_pct\":"<<pr_gpu_busy_pct_<<",\"headroom_pct\":"<<pr_headroom_pct_.load(std::memory_order_relaxed)
         <<",\"r_fill\":"<<pr_r_fill_<<",\"snapped_rate\":"<<pr_snapped_rate_<<",\"cpu_med_ms\":"<<static_cast<double>(pr_cpu_med_ns_)/1e6
         <<",\"cpu_p90_ms\":"<<static_cast<double>(pr_cpu_p90_ns_)/1e6<<",\"cpu_div\":"<<pr_cpu_div_
         <<",\"gen_coverage_pct\":"<<(pr_shown_generated_+pr_shown_repeat_>0?100.*static_cast<double>(pr_shown_generated_)/static_cast<double>(pr_shown_generated_+pr_shown_repeat_):0.)
         <<",\"gen_late_n\":"<<gen_late_n_<<",\"gen_late\":["<<gen_late_hist_[0]<<','<<gen_late_hist_[1]<<','<<gen_late_hist_[2]<<','<<gen_late_hist_[3]<<','<<gen_late_hist_[4]<<','<<gen_late_hist_[5]<<']'
         <<",\"throttled_ms\":"<<static_cast<double>(pr_throttled_ns_)/1e6
         <<",\"game_gpu_wait_ms\":["<<ms50(pr_game_gpu_wait_ns_)<<','<<ms90(pr_game_gpu_wait_ns_)<<']'
         <<",\"headroom_sleep_ms\":["<<ms50(pr_headroom_sleep_ns_)<<','<<ms90(pr_headroom_sleep_ns_)<<']'
         <<",\"shown_real\":"<<pr_shown_real_<<",\"shown_generated\":"<<pr_shown_generated_<<",\"shown_repeat\":"<<pr_shown_repeat_
         <<",\"ring_overwrites\":"<<pr_ring_overwrites_<<",\"pair_check\":"<<pr_pair_bad_
         <<",\"game_present_block_ms\":["<<ms50(pr_game_block_ns_)<<','<<ms90(pr_game_block_ns_)<<']'
         <<",\"packet_age_at_end_ms\":["<<ms50(pr_age_ns_)<<','<<ms90(pr_age_ns_)<<']'
         <<",\"order_errors\":"<<pr_order_errors_<<",\"wait_fail\":"<<pr_wait_fail_<<",\"begin_fail\":"<<pr_begin_fail_<<",\"end_fail\":"<<pr_end_fail_
         <<",\"uncopyable\":"<<pr_uncopyable_<<",\"store_fail\":"<<pr_store_fail_<<",\"empty\":"<<pr_empty_
         <<",\"generated\":{\"posted\":"<<pr_gen_posted_<<",\"skipped\":"<<pr_gen_skipped_<<",\"failed\":"<<pr_gen_failed_<<",\"dropped\":"<<pr_gen_dropped_<<",\"late_dropped\":"<<pr_gen_late_dropped_<<'}'
         <<",\"dropped_reasons\":{";
        for(int i=0;i<pr_drop_count;++i) o<<(i?",":"")<<'"'<<pr_drop_name(i)<<"\":"<<pr_drop_reason_[static_cast<std::size_t>(i)];
        o<<"},\"repeat_reasons\":{";
        for(int i=0;i<pr_repeat_count;++i) o<<(i?",":"")<<'"'<<pr_repeat_name(i)<<"\":"<<pr_repeat_reason_[static_cast<std::size_t>(i)];
        o<<"},\"repeat_causes\":{";
        for(int i=0;i<pr_cause_count;++i) o<<(i?",":"")<<'"'<<pr_cause_name(i)<<"\":"<<pr_repeat_cause_[static_cast<std::size_t>(i)];
        o<<"},\"gen_target_vs_slot_ms\":["<<(pr_gen_target_us_.size()?static_cast<double>(pr_gen_target_us_.pct(50))/1e3:0.)
         <<','<<(pr_gen_target_us_.size()?static_cast<double>(pr_gen_target_us_.pct(90))/1e3:0.)<<"]}";
        return o.str();
    }
    void presenter_block_(std::int64_t ns) noexcept {if(ns>0) pr_game_block_ns_.add(ns);}
    // The stores live on the game's own device (make_store): a copy on the game's context is ordered with the frame's
    // draws, and the frame thread copies the finished store into gen_out_ once the game's fence passed. No new device or
    // swapchain: the existing generated-frame chain and store pattern.
    void presenter_ensure_stores_() noexcept {
        try {
            if(!own_device_active_ || !gen_stores_on_()) return;
            if(!gen_out_ && !ensure_gen_stores_()) {gen_store_refused_=true;return;}
            if(gen_out_images_.empty()) {gen_store_refused_=true;return;}
            D3D11_TEXTURE2D_DESC d{};gen_out_images_[0]->GetDesc(&d);
            for(auto& p:pr_pkt_) if(!p.store.game && !p.store.on_own) {if(!own_.make_store(d,p.store.game,p.store.on_own)) {p.store={};return;}}
        } catch(...) {}
    }
    /* G (v1732): the game thread has no Wait of its own. Its target is the first refresh boundary (the presenter's last Wait
       display + period) at or after its forecast completion: now + the p50 of the recent packet publish intervals. F keeps
       the next refresh after the presenter's last Wait, which is the same boundary on its pinned grid. */
    XrFrameState presenter_frame_state_() noexcept {
        XrFrameState f{XR_TYPE_FRAME_STATE};
        XrTime per=pr_period_.load(std::memory_order_relaxed);
        if(per<=0) per=pacer_.base>0?pacer_.base:(frame_.predictedDisplayPeriod>0?frame_.predictedDisplayPeriod:11'111'111);
        const XrTime d=pr_display_.load(std::memory_order_relaxed);
        if(pr_free_run_()) {
            std::int64_t gap=per;std::int64_t ref_wall=0;
            {std::lock_guard<std::mutex> l(pr_mutex_);if(pr_pub_gap_ns_.size()>=2) gap=pr_pub_gap_ns_.pct(50);}
            ref_wall=pr_display_wall_.load(std::memory_order_relaxed);
            if(gap<=0) gap=per;
            const XrTime now_wall=cpu_time_ns();
            const double rate_hz=1e9/static_cast<double>(per);
            const bool paced=pr_snapped_rate_>0 && pr_snapped_rate_<0.9*rate_hz;
            const int cad_mult=paced?std::clamp<int>(static_cast<int>(std::llround(rate_hz/pr_snapped_rate_)),1,4):1;
            XrTime target=0;
            /* v1734: at a fill cadence the real target follows its own line (last target + the snapped period), not the
               rounded publish time: the publish jitter of +/-2 ms otherwise drifts the 22.22 ms line and steps real frames
               2,2,...,3,1. The presenter's current Wait display is the parity check: once the line is not at least half a
               period past it, the frame has fallen behind and is re-anchored on the runtime grid below. */
            if(paced && pr_last_target_>0 && d>0) {
                const XrTime next=pr_last_target_+static_cast<XrTime>(cad_mult)*per;
                /* v1736: a frame that overran its target by up to one and a half periods keeps that target: its backup
                   shows at its own slot and the late packet shows at the next refresh, preempting that slot's generated
                   frame. More than that is a shifted line, re-anchored on the runtime grid below. */
                if(next>=d-per*3/2) target=next;
            }
            if(target<=0) {
                /* v1738: one more period of lead than the forecast interval. A target only one refresh after the publish
                   leaves the first gap's generated pass no room to finish before that gap's slot opens (the pass is posted
                   from the game's Present, ~T before the real's target); a 120 Hz cell lost a fifth of its fills. */
                const std::int64_t at=now_wall+gap+per-kPresenterDisplaySlack;
                if(d>0 && ref_wall>0) {const auto steps=std::max<std::int64_t>(1,(at-ref_wall+per-1)/per);target=d+steps*per;}
                else target=at+per;
            }
            /* The packet ring holds three slots. A target further ahead than the next cadence step is overwritten by a newer
               packet before its refresh: an early burst once ran the line six refreshes ahead and the display repeated for
               seconds (v1735 free_cpu at the CPU drop). Keep the line no further than one cadence step past the current Wait. */
            if(d>0) {
                const int lead=paced?cad_mult+1:2;
                const XrTime latest=d+static_cast<XrTime>(lead)*per;
                if(target>latest) target=latest;
            }
            f.predictedDisplayTime=target;pr_last_target_=target;
        } else {
            f.predictedDisplayTime=(d>0?d:0)+per;
            if(f.predictedDisplayTime<=0) f.predictedDisplayTime=cpu_time_ns()+per;
        }
        f.predictedDisplayPeriod=per;f.shouldRender=XR_TRUE;
        return f;
    }
    /* G: a packet that posts no pass (the next real is due at its slot, or the GPU budget skips it) still has to advance the
       generation pass's play history; otherwise the next generated frame has no previous step and shows a frozen world. The
       pass itself records its frame; this records the frames between passes, as slot_note_play_ does for reserved slots. */
    void presenter_note_play_(XrTime display) noexcept {
        try {
            if(!(display>0)) return;
            for(UINT eye=0;eye<2;++eye) {
                if(rendered_camera_frame_[eye]!=alternate_frame) continue;
                const auto& cam=rendered_cameras_[eye].pose;
                const SwRigid S=sw_from_world_camera({cam.position.x,cam.position.y,cam.position.z},
                    {{{cam.basis[0].x,cam.basis[0].y,cam.basis[0].z},{cam.basis[1].x,cam.basis[1].y,cam.basis[1].z},{cam.basis[2].x,cam.basis[2].y,cam.basis[2].z}}});
                auto& hist=sw_play_[eye];for(unsigned k=3;k>0;--k) hist[k]=hist[k-1];
                hist[0]={true,S*sw_from_pose(rendered_views_[eye].pose).inverse(),display,alternate_frame,rendered_cameras_[eye].clock};
            }
        } catch(...) {}
    }
    // The play space the real frame's own image shows (the same world the generated pass derives from its rendered camera
    // and recorded view). The presenter's packet reports this, not sw_shown_, which by then belongs to a later slot.
    SwRigid presenter_real_world_() const noexcept {
        if(rendered_camera_frame_[0]!=alternate_frame) return sw_shown_;
        const auto& cam=rendered_cameras_[0].pose;
        const SwRigid S=sw_from_world_camera({cam.position.x,cam.position.y,cam.position.z},
            {{{cam.basis[0].x,cam.basis[0].y,cam.basis[0].z},{cam.basis[1].x,cam.basis[1].y,cam.basis[1].z},{cam.basis[2].x,cam.basis[2].y,cam.basis[2].z}}});
        return S*sw_from_pose(rendered_views_[0].pose).inverse();
    }
    /* The GPU cost per game frame and per generated pass, from the same measurements the pinned pacer resolves (cost_parts'
       game_gpu / gen_pass_gpu). -1: not known yet (the first frames); the governor then leaves the frame alone and the
       budget posts at most one pass per packet so the meters start without a burst. */
    void presenter_gpu_cost_(std::int64_t& game_us,std::int64_t& pass_us) const noexcept {
        game_us=lab_pr_game_gpu_us?lab_pr_game_gpu_us():(gm_game_us_.size()>=8?gm_game_us_.pct(50):-1);
        if(lab_pr_pass_gpu_us) pass_us=lab_pr_pass_gpu_us();
        else if(sw_gen_own_gpu_.pass_us.size()>=8) pass_us=sw_gen_own_gpu_.pass_us.pct(50);   /* v1764: the own-queue pass meter (own device, pass only) */
        else if(sw_gen_gpu_.pass_us.size()>=8) pass_us=sw_gen_gpu_.pass_us.pct(50);
        else pass_us=gm_pass_us_.size()>=8?gm_pass_us_.pct(50):-1;
    }
    /* v1736: may one more pass per game frame be queued and still leave the governor its busy target? game_us once per
       `gap`, `passes` passes in it: (game + passes x pass) / gap <= headroom. The backup is admitted only when this holds
       with it counted, so the game's next GPU work and the compositor keep their room. */
    bool presenter_pass_busy_ok_(std::int64_t game_us,std::int64_t pass_us,std::int64_t gap,int passes) const noexcept {
        if(game_us<0 || pass_us<0 || gap<=0 || passes<0) return false;
        const int pct=std::max(1,pr_headroom_pct_.load(std::memory_order_relaxed));
        return 100.*(static_cast<double>(game_us)+static_cast<double>(passes)*static_cast<double>(pass_us))*1e3/static_cast<double>(gap)<=static_cast<double>(pct);
    }
    /* v1738: the p90 of the game's own CPU samples inside the last 2 s (the snap's margin and the backup's need read it). */
    std::int64_t presenter_cpu_p90_(std::int64_t now) const noexcept {
        try {
            std::array<std::int64_t,512> v{};unsigned n=0;
            const unsigned have=std::min(pr_cpu_win_n_,static_cast<unsigned>(pr_cpu_win_.size()));
            for(unsigned i=0;i<have;++i) {
                const auto& e=pr_cpu_win_[(pr_cpu_win_n_-1-i)%pr_cpu_win_.size()];
                if(now-e.at>2'000'000'000) break;
                v[n++]=e.ns;
            }
            if(n<8) return 0;
            const unsigned k=std::min(n-1,static_cast<unsigned>((static_cast<std::uint64_t>(n-1)*90)/100));
            std::nth_element(v.begin(),v.begin()+k,v.begin()+n);return v[k];
        } catch(...) {return 0;}
    }
    /* G one frame in flight: after this packet is published, wait for the previously published packet's game GPU fence. The
       packets' copies are queued on the game's own context, so when the previous fence has passed only this frame is still
       queued: the runtime's compositor finds the GPU free sooner. The packet's fence is own_.game_done; without an own device
       (the lab) the modelled GPU completion time in ready_ns stands in. */
    void presenter_wait_prev_packet_(const PresenterPacket& p) noexcept {
        try {
            std::uint64_t fence=0;std::int64_t ready=0;
            {std::lock_guard<std::mutex> l(pr_mutex_);fence=pr_prev_pkt_fence_;ready=pr_prev_pkt_ready_;pr_prev_pkt_fence_=p.fence;pr_prev_pkt_ready_=p.ready_ns;}
            if(!fence && !ready) return;
            const auto from=cpu_time_ns();const auto deadline=from+100'000'000;
            auto done=[&] {return ready?cpu_time_ns()>=ready:(fence && own_.game_done(fence));};
            while(pr_on_.load(std::memory_order_relaxed) && !done() && cpu_time_ns()<deadline) SwitchToThread();
            pr_game_gpu_wait_ns_.add(cpu_time_ns()-from);
            if(!done()) ++pr_game_wait_timeouts_;
        } catch(...) {}
    }
    /* G: the governor's input once per published packet: the GPU work per second actually queued (game frames and every pass
       posted, dropped ones included) over a 0.5 s window. A pass-per-packet EMA was too bursty to steer the governor. */
    void presenter_note_publish_() noexcept {
        try {
            std::int64_t game_us=-1,pass_us=-1;presenter_gpu_cost_(game_us,pass_us);
            if(game_us<0 || pass_us<0) return;
            const auto now=cpu_time_ns();
            if(!pr_busy_t0_) {pr_busy_t0_=now;pr_busy_pkts0_=pr_packets_;pr_busy_passes0_=pr_passes_total_;return;}
            const auto dt=now-pr_busy_t0_;if(dt<500'000'000) return;
            const double real_rate=static_cast<double>(pr_packets_-pr_busy_pkts0_)*1e9/static_cast<double>(dt);
            const double pass_rate=static_cast<double>(pr_passes_total_-pr_busy_passes0_)*1e9/static_cast<double>(dt);
            pr_gpu_busy_pct_=100.*(static_cast<double>(game_us)*real_rate+static_cast<double>(pass_us)*pass_rate)/1e6;
            pr_busy_t0_=now;pr_busy_pkts0_=pr_packets_;pr_busy_passes0_=pr_passes_total_;
        } catch(...) {}
    }
    /* v1734 G: the real rate r_fill at which the GPU can both render the game and generate every gap. Solving
       r*g + (R-r)*p = B*1000 for r (g > p) gives r_fill; it is clamped to [R/4, R] and snapped to an even cadence. The
       snapped interval is the governor's minimum game interval. Below R/3 the game runs at R/4 when R/3's whole cadence
       would leave the 85 % hard ceiling; R/2 is preferred over R/3 when its whole cadence stays inside it. */
    std::int64_t presenter_fill_interval_ns_() noexcept {
        try {
            const XrTime per=pr_period_.load(std::memory_order_relaxed);
            if(!(per>0)) return 0;
            std::int64_t game_us=-1,pass_us=-1;presenter_gpu_cost_(game_us,pass_us);
            if(game_us<=0 || pass_us<0) return 0;
            const double R=1e9/static_cast<double>(per),g=static_cast<double>(game_us)/1e3,p=static_cast<double>(pass_us)/1e3;
            const int prev_div=pr_cpu_div_;
            const double budget=static_cast<double>(std::max(1,pr_headroom_pct_.load(std::memory_order_relaxed)))/100.;
            const double raw=g>p?(budget*1000.-R*p)/(g-p):R;
            const double fill=std::clamp(raw,R*kPresenterFillFloorShare,R);
            double snapped=R;
            if(fill<kPresenterFillSnapFull*R) {
                if(raw>=R/2.) snapped=R/2.;
                else if(raw>=R/3.) {
                    /* R/2 over R/3 only if an alternating cadence at R/2 stays under the 85 % hard ceiling. */
                    const double half_busy=0.5*R*(g+p)/10.;
                    const double third_busy=R*(g+2.*p)/30.;
                    snapped=half_busy<=kPresenterGpuBusyLimitPct?R/2.:third_busy<=kPresenterGpuBusyLimitPct?R/3.:R/4.;
                }
                else if(raw>=R/4.) {
                    const double third_busy=R*(g+2.*p)/30.;
                    snapped=third_busy<=kPresenterGpuBusyLimitPct?R/3.:R/4.;
                }
                else snapped=R/4.;
            }
            /* v1735/v1738: the CPU caps the rate too (headset level 2: game CPU 18 ms, GPU 3 ms, so r_fill said R and the
               game ran an uneven 50 fps with repeats). The game's own CPU (pc_game_cpu_, no pacing sleep and no packet wait:
               see the stamp at the end of present()) picks the smallest cadence k=1..4 whose interval is at least the p90
               times 1.05 (v1738: the 5 % margin; a 14 ms p90 at 72 Hz used to hold R and run 1-4 fps under the snap).
               Down at once, from either the p90 or the fast median (so a sudden heavy stretch is caught in ~0.1 s); up only
               after the 2 s p90 has fitted the higher cadence for 0.5 s, so it cannot flap at an interval boundary.
               Written and read on the game's Present thread only (below). */
            if(pr_cpu_p90_ns_>0 || pr_cpu_med_ns_>0) {
                const auto need_of=[&](double ns) {
                    for(int k=1;k<4;++k) if(ns*1.05<=static_cast<double>(k)*1.0e9/R) return k;
                    return 4;};
                int need=1;
                if(pr_cpu_p90_ns_>0) need=std::max(need,need_of(static_cast<double>(pr_cpu_p90_ns_)));
                if(pr_cpu_med_ns_>0) need=std::max(need,need_of(static_cast<double>(pr_cpu_med_ns_)));
                if(need>pr_cpu_div_) {pr_cpu_div_=need;pr_cpu_up_since_ns_=0;}
                else if(need<pr_cpu_div_) {
                    const auto now=cpu_time_ns();
                    if(!pr_cpu_up_since_ns_) pr_cpu_up_since_ns_=now;
                    else if(now-pr_cpu_up_since_ns_>=500'000'000) {pr_cpu_div_=need;pr_cpu_up_since_ns_=0;}
                } else pr_cpu_up_since_ns_=0;
                snapped=std::min(snapped,R/static_cast<double>(pr_cpu_div_));
            }
            if(pr_cpu_div_!=prev_div) {
                /* A cadence change makes the old publish gap and target line wrong for the new one: a 22 ms gap at 90 Hz after
                   the up would target real packets two refreshes ahead, and the three-slot ring overwrites them before their
                   refresh (the repeats at the switch). Re-anchor both on the new cadence. */
                std::lock_guard<std::mutex> l(pr_mutex_);pr_pub_gap_ns_.clear();pr_last_target_=0;pr_pace_line_ns_=0;
            }
            pr_r_fill_=fill;pr_snapped_rate_=snapped;
            pr_snapped_busy_pct_=snapped>0?(snapped*g+(R-snapped)*p)/10.:0.;
            return snapped>0?static_cast<std::int64_t>(1e9/snapped):0;
        } catch(...) {return 0;}
    }
    /* G's pacing: the game's publish line is at 1/r_fill (the rate every gap can be filled at), stretched by the 85 %
       busy rule as a safety net only. The work part of the last interval (from the end of the previous sleep to this
       publish) is the estimate the sleep is laid on top of; the p50 keeps the uniform frame-time jitter from turning the
       real frames' display steps into 2,3,2,3. The line is absolute, so a frame that overran repays its lateness later. */
    // v1769: the free-run-unpaced cap is a minimum wall interval between real publishes, so it must be enforced before the
    // next packet is built, never after a packet is published. The old post-publish sleep used pr_last_pub_ns_ (just set to
    // now by presenter_publish_) and slept one full period; the engine's own work then ran after that sleep, turning the
    // intended "at most one real frame per refresh" into period + engine work per real frame. The v1744 reason still holds:
    // unpaced publishing faster than the refresh overwrote due packets in the three-slot ring (1,141 in the 2026-12-14
    // session) and made SteamVR throttle for 0.63 s. The cap now sleeps only the time remaining before last_pub+cadence,
    // immediately before the next packet's target is chosen. The period is pacer_.base, not predictedDisplayPeriod, as v1745/v1746
    // established for every runtime.
    void presenter_unpaced_gate_() noexcept {
        if(!free_run_unpaced || !pr_free_run_() || lab_pr_legacy_g) return;
        try {
            std::int64_t last_pub=0,cadence=pacer_.base;
            {std::lock_guard<std::mutex> l(pr_mutex_);last_pub=pr_last_pub_ns_;}
            if(cadence<=0) cadence=pr_period_.load(std::memory_order_relaxed);
            if(cadence<=0) {std::lock_guard<std::mutex> l(pr_mutex_);if(pr_wait_gap_ns_.size()>=4) cadence=pr_wait_gap_ns_.pct(50);}
            if(last_pub>0 && cadence>0) {const auto target=last_pub+cadence;if(target>cpu_time_ns()) sleep_until_(target);}
        } catch(...) {}
    }
    void presenter_headroom_pace_() noexcept {
        if(!pr_free_run_() || lab_pr_legacy_g) return;
        if(free_run_unpaced) {
            // v1769: the cap is applied in presenter_unpaced_gate_() before the next packet is built. Sleeping here, after
            // presenter_publish_() has set pr_last_pub_ns_=now, guaranteed a full period in addition to the engine's work.
            return;
        }
        try {
            std::int64_t gap=pr_period_.load(std::memory_order_relaxed),last_pub=0;
            {std::lock_guard<std::mutex> l(pr_mutex_);if(pr_pub_gap_ns_.size()>=2) gap=pr_pub_gap_ns_.pct(50);last_pub=pr_last_pub_ns_;}
            if(gap<=0) return;
            std::int64_t work=pr_pace_end_ns_>0 && last_pub>pr_pace_end_ns_?last_pub-pr_pace_end_ns_:gap;
            if(work<=0 || work>4*gap) work=gap;
            pr_pace_work_ns_.add(work);
            /* The p50 keeps the display steps smooth, but its ~0.7 s lag after a 16-to-12 ms shift ran the game at ~50 fps
               and starved a 0.5 s compositor window. Blend in the current sample, capped at +/-1 ms: the interval stays
               target +/-1 ms (no 0.5 s burst), while the median still absorbs a single frame's jitter. */
            if(pr_pace_work_ns_.size()>=4) {
                const std::int64_t med=pr_pace_work_ns_.pct(50);
                work=med+std::clamp<std::int64_t>(work-med,-1'000'000,1'000'000);
            }
            /* The interval also holds this frame's post-publish work (generation, copies) before the sleep starts. It is
               0.2-0.5 ms and its omission made the publish interval 22.5 ms instead of 22.22, drifting the display target
               2,2,...,3,1: measure and subtract it too. The raw sample, not its p50: the tail is skewed (a generation pass
               sometimes costs more), and subtracting the p50 left the interval 0.2-0.3 ms long (87-88 fps at a 90 fps
               target in the v1735 free_cpu cell); the raw tail keeps the mean interval on the target. The ring stays for
               status. */
            std::int64_t tail=cpu_time_ns()-last_pub;
            if(tail<0 || tail>2*gap) tail=0;
            pr_pace_tail_ns_.add(tail);
            std::int64_t target=presenter_fill_interval_ns_();
            if(target<=0) target=gap;
            if(pr_gpu_busy_pct_>kPresenterGpuBusyLimitPct) {
                const int pct=std::max(1,pr_headroom_pct_.load(std::memory_order_relaxed));
                const auto safe=static_cast<std::int64_t>(static_cast<double>(gap)*pr_gpu_busy_pct_/static_cast<double>(pct));
                target=std::max(target,safe);
            }
            /* v1736: at a fill cadence the publish line advances once per publish and a frame that overran repays its
               lateness on the following frames (a per-interval sleep kept the phase shifted after one spike, so the
               next real missed its slot too and that gap repeated instead of being preempted). The cadence is the
               snapped rate below the runtime's refresh rate: the target interval is then the snapped period itself,
               so comparing it against the target's own rate never saw a fill cadence and kept the per-interval sleep.
               At the full rate the per-interval sleep stays: the packet ring is only three slots, and a line ahead of
               it overwrote due packets in the v1735 free_cpu cell's phase B. */
            const std::int64_t refresh_period=pr_period_.load(std::memory_order_relaxed);
            const double refresh_hz=refresh_period>0?1e9/static_cast<double>(refresh_period):0.;
            const bool fill_line=pr_snapped_rate_>0 && refresh_hz>0 && pr_snapped_rate_<0.9*refresh_hz;
            const auto now=cpu_time_ns();
            std::int64_t sleep_ns=0;
            if(fill_line) {
                if(pr_pace_line_ns_<=0) pr_pace_line_ns_=last_pub;
                else {
                    /* A load-screen hitch leaves the absolute line far behind; repaying it ran the game at its own rate for
                       ~0.3 s (real steps 1,1,2...) after a 300 ms frame. More than two intervals behind is a new line, not
                       lateness: re-anchor on now and sleep the cadence once. */
                    if(now-pr_pace_line_ns_>2*target) pr_pace_line_ns_=now;
                    pr_pace_line_ns_+=target;
                }
                sleep_ns=std::max<std::int64_t>(0,pr_pace_line_ns_-now-work-tail);
            } else {
                pr_pace_line_ns_=0;
                sleep_ns=std::max<std::int64_t>(0,target-work-tail);
            }
            if(sleep_ns>0) {
                const auto from=cpu_time_ns();sleep_until_(from+sleep_ns);pr_headroom_sleep_ns_.add(cpu_time_ns()-from);
                if(std::getenv("LAB_G_TRACE")) std::printf("   fill r_fill %.2f snapped %.2f target %.2f line %.2f work %.2f tail %.2f sleep %.2f busy %.1f%c",
                    pr_r_fill_,pr_snapped_rate_,static_cast<double>(target)/1e6,static_cast<double>(pr_pace_line_ns_)/1e6,static_cast<double>(work)/1e6,static_cast<double>(tail)/1e6,static_cast<double>(cpu_time_ns()-from)/1e6,pr_gpu_busy_pct_,10);
            }
            pr_pace_end_ns_=cpu_time_ns();
        } catch(...) {}
    }
    bool presenter_publish_(const XrFrameEndInfo& end,XrTime rendered,std::int64_t& blocked_ns) noexcept {
        const auto from=cpu_time_ns();blocked_ns=0;
        try {
            std::vector<SwQItem> items;
            if(!copy_layers_(end,items) || items.empty()) {++pr_uncopyable_;blocked_ns=cpu_time_ns()-from;return false;}
            presenter_ensure_stores_();
            int q=-1;
            {
                std::lock_guard<std::mutex> g(pr_mutex_);
                for(int k=0;k<kPresenterRing;++k) {const int i=(pr_pkt_next_+k)%kPresenterRing;if(!pr_pkt_[i].busy && !pr_pkt_[i].on) {q=i;break;}}
                if(q<0) for(int k=0;k<kPresenterRing;++k) {const int i=(pr_pkt_next_+k)%kPresenterRing;if(!pr_pkt_[i].busy) {q=i;break;}}
                if(q<0) q=pr_pkt_next_;
                auto& slot=pr_pkt_[q];if(slot.on && !slot.shown) ++pr_ring_overwrites_;
                slot.on=false;slot.busy=true;pr_pkt_next_=(q+1)%kPresenterRing;
            }
            auto& p=pr_pkt_[q];
            p.id=++pr_pkt_seq_;p.frame=alternate_frame;p.display=end.displayTime;p.rendered=rendered;p.blend=end.environmentBlendMode;
            p.items=std::move(items);p.src={alternate_frame,alternate_frame};p.published_ns=cpu_time_ns();p.shown=false;p.fence=0;p.ready_ns=lab_pr_packet_ns?lab_pr_packet_ns():0;
            p.shown_world=presenter_real_world_();
            for(UINT e=0;e<2;++e) {p.depth_ok[e]=stale_depth_frame_[e]==alternate_frame && stale_depth_[e]!=nullptr;p.depth[e]=p.depth_ok[e]?stale_depth_[e].Get():nullptr;}
            if(p.store.game && p.store.on_own && own_device_active_) {
                ID3D11Texture2D* m[2]{own_.last_game_mirror(chain_key_(chains_[0])),own_.last_game_mirror(chain_key_(chains_[1]))};
                if(m[0] && m[1]) {
                    context_->CopySubresourceRegion(p.store.game.Get(),0,0,0,0,m[0],0,nullptr);
                    context_->CopySubresourceRegion(p.store.game.Get(),0,width_,0,0,m[1],0,nullptr);
                    if(gen_own_queue_) {
                        const auto push=[&](GenStore* dst,const std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>,2>& src,const std::array<std::uint64_t,2>& fr) {
                            for(UINT e=0;e<2;++e) {
                                if(!src[e] || fr[e]!=alternate_frame) continue;
                                D3D11_TEXTURE2D_DESC d{};src[e]->GetDesc(&d);
                                D3D11_TEXTURE2D_DESC have{};if(dst[e].game) dst[e].game->GetDesc(&have);
                                if(!dst[e].game || have.Width!=d.Width || have.Height!=d.Height || have.Format!=d.Format) {
                                    if(!own_.make_store(d,dst[e].game,dst[e].on_own)) {dst[e]={};continue;}
                                }
                                context_->CopyResource(dst[e].game.Get(),src[e].Get());
                            }
                        };
                        push(p.own_depth,stale_depth_,stale_depth_frame_);
                        push(p.own_motion,stale_motion_,stale_motion_frame_);
                        push(p.own_rig,stale_rig_,stale_rig_frame_);
                        for(UINT e=0;e<2;++e) if(sw_colour_[e]) {
                            D3D11_TEXTURE2D_DESC d{};sw_colour_[e]->GetDesc(&d);
                            D3D11_TEXTURE2D_DESC have{};if(p.own_colour[e].game) p.own_colour[e].game->GetDesc(&have);
                            if(!p.own_colour[e].game || have.Width!=d.Width || have.Height!=d.Height || have.Format!=d.Format) {
                                if(!own_.make_store(d,p.own_colour[e].game,p.own_colour[e].on_own)) {p.own_colour[e]={};continue;}
                            }
                            context_->CopyResource(p.own_colour[e].game.Get(),sw_colour_[e].Get());
                        }
                        for(UINT e=0;e<2;++e) {pr_own_colour_[e]=p.own_colour[e].on_own.Get();pr_own_depth_[e]=p.own_depth[e].on_own.Get();pr_own_motion_[e]=p.own_motion[e].on_own.Get();pr_own_rig_[e]=p.own_rig[e].on_own.Get();}
                        pr_own_valid_=pr_own_colour_[0] && pr_own_colour_[1] && pr_own_depth_[0] && pr_own_depth_[1] && pr_own_motion_[0] && pr_own_motion_[1] && pr_own_rig_[0] && pr_own_rig_[1];
                    }
                    p.fence=own_.mark_game();
                    if(gen_own_queue_) pr_own_fence_=p.fence;
                }
            }
            {std::lock_guard<std::mutex> g(pr_mutex_);
             if(pr_last_pub_ns_>0 && p.published_ns>pr_last_pub_ns_) pr_pub_gap_ns_.add(p.published_ns-pr_last_pub_ns_);
             pr_last_pub_ns_=p.published_ns;
             p.on=true;p.busy=false;++pr_packets_;}
            blocked_ns=cpu_time_ns()-from;
            if(std::getenv("LAB_G_TRACE")) std::printf("   pkt pub %.6f disp %.6f%c",static_cast<double>(p.published_ns)*1e-9,static_cast<double>(p.display)*1e-9,10);
            if(pr_free_run_()) {
                if(!lab_pr_legacy_g) presenter_wait_prev_packet_(p);
                presenter_note_publish_();
            }
            return true;
        } catch(...) {blocked_ns=cpu_time_ns()-from;return false;}
    }
    void presenter_packet_busy_(int i,bool busy) noexcept {
        if(i<0 || i>=kPresenterRing) return;
        try {std::lock_guard<std::mutex> g(pr_mutex_);pr_pkt_[i].busy=busy;} catch(...) {}
    }
    void presenter_generated_busy_(int i,bool busy) noexcept {
        if(i<0 || i>=kPresenterGenRing) return;
        try {std::lock_guard<std::mutex> g(pr_mutex_);pr_gen_[i].busy=busy;} catch(...) {}
    }
    /* v1765: mark the generated frame's readiness reported (the late histogram counts each frame once). */
    void presenter_generated_ready_note_(int i) noexcept {
        if(i<0 || i>=kPresenterGenRing) return;
        try {std::lock_guard<std::mutex> g(pr_mutex_);pr_gen_[i].ready_reported=true;} catch(...) {}
    }
    bool presenter_gen_late_(const PresenterGenerated& o,XrTime d,std::int64_t slot_open) const noexcept {
        if(o.stored) return o.own_v? !own_.work_done(o.own_v) : !(o.game_v && own_.game_done(o.game_v));   /* not finished now: it would miss its slot */
        return o.ready>slot_open+(o.slot-d);                          /* the wall time of its slot */
    }
    bool presenter_pick_packet_(XrTime d,PresenterPacket& out,int& idx) noexcept {
        try {
            std::lock_guard<std::mutex> lock(pr_mutex_);
            int best=-1;const bool free_run=pr_free_run_();
            /* G: the newest due packet is shown as real even when its target has passed; a packet older than the content already
               shown is never shown (the ladder's content-time order). F keeps its own preference in the loop. */
            for(int i=0;i<kPresenterRing;++i) {const auto& p=pr_pkt_[i];if(p.on && !p.shown && !p.busy && p.display<=d+kPresenterDisplaySlack && p.id>pr_last_shown_id_ && (!free_run || p.display>=pr_last_content_)) {if(best<0 || p.id>pr_pkt_[best].id) best=i;}}
            if(best<0) return false;
            auto& p=pr_pkt_[best];p.busy=true;out=p;idx=best;return true;
        } catch(...) {return false;}
    }
    bool presenter_pick_generated_(XrTime d,XrTime T,PresenterGenerated& out,int& idx) noexcept {
        try {
            std::lock_guard<std::mutex> lock(pr_mutex_);
            int best=-1;const bool free_run=pr_free_run_();
            for(int i=0;i<kPresenterGenRing;++i) {const auto& p=pr_gen_[i];if(p.on && !p.shown && !p.busy && p.id>pr_last_gen_id_ && p.slot<=d+kPresenterDisplaySlack && p.slot+T/2>=d && p.slot>pr_last_slot_ && (!free_run || p.slot>=pr_last_content_)) {
                /* v1766: a ready frame beats a newer one that is not ready yet. After a real frame the newer gap pass for the same
                   slot is generated from that frame; the previous packet's gap for the same slot is already complete. Picking by id
                   alone waited on the newer pass and repeated the slot (slot ended) while the ready frame existed. */
                if(best<0) {best=i;continue;}
                const bool r=presenter_gen_ready_(p),br=presenter_gen_ready_(pr_gen_[best]);
                if(r!=br) {if(r) best=i;} else if(p.id>pr_gen_[best].id) best=i;}}
            if(best<0) return false;
            auto& p=pr_gen_[best];p.busy=true;out=p;idx=best;return true;
        } catch(...) {return false;}
    }
    // The generated frame for the slot after this real one, from the existing pass: into the existing generated stores
    // (own device) or, without one, into the existing generated pool chain for that slot. At a pinned k >= 3 every
    // in-between slot gets its own pass; each pass sees the play history of the last real frame, not of the pass before it.
    void presenter_generate_(const XrFrameEndInfo& end) noexcept {
        if(!sw_keep_) ++pr_gen_skip_keep_;
        if(!slot_gen_on || !spacewarp_enabled) ++pr_gen_skip_gen_;
        if(!spacewarp_thread_ready_()) ++pr_gen_skip_ready_;
        if(!sw_keep_ || !slot_gen_on || !spacewarp_enabled || sl_gen_broken_ || !spacewarp_thread_ready_()) return;
        if(pr_fence_gen_guard_) {++pr_gen_fence_skip_;presenter_note_play_(end.displayTime);return;}
        int q=-1;bool stores=false;
        try {
            presenter_ensure_stores_();
            stores=gen_stores_on_() && gen_out_!=XR_NULL_HANDLE;
            std::vector<SwQItem> real;
            if(!copy_layers_(end,real) || real.empty()) {++pr_uncopyable_;return;}
            const XrTime period=pacer_.base>0?pacer_.base:frame_.predictedDisplayPeriod;
            const XrTime display=end.displayTime;
            if(!(period>0) || !(display>0)) {++pr_gen_failed_;return;}
            int m=sw_pinned_ && !pacer_.variable && pacer_.k>=3?std::min(pacer_.k-1,3):1;
            /* v1736: the backup for the refresh where the next real packet is expected (packet display + k periods). It is
               generated after every gap pass, on the own device the way they are, and only when the busy budget holds with it. */
            int backup_j=0;std::int64_t game_us=-1,pass_us=-1,gap=period;bool gap_skipped=false;
            bool paced=false;int cad_mult=1;int paced_budget=-1;
            if(pr_free_run_()) {
                /* G (v1733): after this packet with display D, every refresh boundary D+T, D+2T, ... earlier than the forecast
                   next real's target needs a pass. The next real's target is the game's own rule: its publish (last publish +
                   one game interval) plus its lead (one more interval), rounded up to the first refresh boundary on the display
                   grid, with the interval the p50 of the recent publishes (v1732 used p90 here, which over-predicted gaps, and
                   with the pass cost unmeasured every prediction was posted). Passes are admitted by a token bucket at the
                   pass budget (82 % of wall, 70 % while throttled): (budget x wall - game GPU) / pass GPU tokens a second.
                   A real that lands early drops the pass (the preempt); a miss costs a pass, never a repeat. The content
                   share still splits one game interval over the gap slots. */
                std::int64_t gap90=period,last_pub=0;
                {std::lock_guard<std::mutex> lock(pr_mutex_);if(pr_pub_gap_ns_.size()>=2) {gap=pr_pub_gap_ns_.pct(50);gap90=pr_pub_gap_ns_.pct(90);}last_pub=pr_last_pub_ns_;}
                if(gap<=0) gap=period;
                if(gap90<gap) gap90=gap;
                const std::int64_t base=last_pub>0?last_pub:cpu_time_ns();
                /* The forecast's wall time (last publish + two intervals) is converted to the display grid through the
                   presenter's last Wait (its display time and wall time); the gap slots are the packet's own boundaries
                   D+T, D+2T, ... (same grid). Mixing the steady clock with the runtime's display time would put the target
                   far in the future and ask for three passes every packet. */
                const XrTime ref=pr_display_.load(std::memory_order_relaxed);
                const std::int64_t ref_wall=pr_display_wall_.load(std::memory_order_relaxed);
                const auto target_of=[&](std::int64_t at) -> XrTime {
                    if(ref>0 && ref_wall>0) {const auto steps=std::max<std::int64_t>(1,(at-ref_wall+period-1)/period);return ref+steps*period;}
                    return display+period;};
                presenter_gpu_cost_(game_us,pass_us);
                if(lab_pr_legacy_g) {   /* the lab's v1732 replay: p90 forecast, two-pass guess, measured budget only */
                    const auto forecast_display=[&](std::int64_t at) -> XrTime {
                        if(ref>0 && ref_wall>0) {const auto steps=std::max<std::int64_t>(1,(at-ref_wall+period-1)/period);return ref+steps*period;}
                        return at+period;};
                    const XrTime next_display=forecast_display(base+2*gap90);
                    const XrTime slot1=display+period;
                    if(next_display<=slot1) {presenter_note_play_(display);return;}
                    const std::int64_t interval_us=gap/1000;
                    if(game_us>=0 && pass_us>=0 && game_us+pass_us>interval_us) {++pr_gen_budget_skip_;presenter_note_play_(display);return;}
                    const bool two_budget=game_us>=0 && pass_us>=0 && game_us+2*pass_us<=interval_us;
                    const XrTime slot2=display+2*period;
                    m=(two_budget && next_display>slot2)?2:1;
                    if(m==2) ++pr_gen_two_pass_;
                    const XrTime next_display_p50=forecast_display(base+2*gap);
                    pr_gen_slots_=std::clamp<int>(static_cast<int>((next_display_p50-display+period/2)/period),2,4);
                } else {
                    const double rate_hz=1e9/static_cast<double>(period);
                    /* v1734: at a snapped fill cadence the next real target is the packet's own display + the cadence
                       period, so exactly the gaps between them need a pass (1 at 60 fps, 3 at 30 Hz). The p90 hedge and
                       the forecast are only for the full-rate CPU-bound game, where the real packets themselves are
                       irregular: a speculative third pass at 30 Hz drove the GPU to 97 % and latched the throttle. */
                    paced=pr_snapped_rate_>0 && pr_snapped_rate_<0.9*rate_hz;
                    cad_mult=paced?std::clamp<int>(static_cast<int>(std::llround(rate_hz/pr_snapped_rate_)),1,4):1;
                    const XrTime next_target=paced?display+static_cast<XrTime>(cad_mult)*period:target_of(base+2*gap-kPresenterDisplaySlack);
                    /* The p90 publish interval is the late signal v1732 used for its whole forecast: as a hedge only, a
                       p90 target past the p50 one says the next real can slip beyond the boundary the p50 forecast expects.
                       Hedging only then keeps the spare tokens for the late packets instead of spending them on every slot. */
                    const XrTime p90_target=paced?next_target:target_of(base+2*gap90-kPresenterDisplaySlack);
                    int need=paced?std::max(0,cad_mult-1):0;
                    if(!paced) for(int j=1;j<=3;++j) if(display+static_cast<XrTime>(j)*period<next_target) ++need;
                    /* v1746: unpaced posts one gap pass per real frame at most. The 2 x gap forecast asked for two or three
                       passes on most frames of the 2026-12-14 11:17 session (19,723 posted, 7,985 dropped, 23 ms of mod CPU);
                       at 40-70 real fps a real frame rarely leaves more than one refresh unfilled, and the next real's own
                       publish drops a surplus pass anyway. */
                    if(pr_free_run_() && free_run_unpaced) need=std::min(need,2);   /* v1763: real fps below half the refresh rate leaves two refreshes per real frame; the one-pass cap (v1746) could then never fill them (2026-12-14 21:07: 41.4 real fps at 88.2 Hz, 82.8/s max shown, 591 slot-ended repeats). The token bucket below still bounds cost. */
                    const bool hedge=!paced && pr_snapped_rate_>=0.95*rate_hz && p90_target>next_target && next_target>display && next_target<=display+3*static_cast<XrTime>(period);
                    pr_gen_slots_=paced?std::max(2,cad_mult):std::clamp<int>(static_cast<int>((next_target-display+period/2)/period),2,4);
                    if(next_target>display+static_cast<XrTime>(period)/2) {
                        const int k=static_cast<int>((next_target-display+period/2)/period);
                        if(k>=1 && k<=slot_schedule::kMaxGen) backup_j=k;
                    }
                    m=0;
                    if(game_us>=0 && pass_us>0) {
                        if(paced) {
                            /* v1738: the fixed fill pattern. The cadence interval spans cad_mult refreshes and its whole
                               GPU budget is the governor's busy target. Gap passes are paid first and always start at
                               the slot right after the real frame, so a budget short of all gaps gives the same
                               R g g . R g g . pattern on every interval instead of a token count that drifts between
                               intervals. The skipped slots repeat; the runtime's reprojection holds them. */
                            const double interval_us=static_cast<double>(cad_mult)*static_cast<double>(period)/1000.;
                            const int pct=std::max(1,pr_headroom_pct_.load(std::memory_order_relaxed));
                            paced_budget=static_cast<int>(std::floor((static_cast<double>(pct)/100.*interval_us-static_cast<double>(game_us))/static_cast<double>(pass_us)+1e-6));
                            paced_budget=std::clamp(paced_budget,0,need+1);
                            m=std::min(need,paced_budget);
                            if(m<need) gap_skipped=true;
                        } else {
                            /* A token bucket at the pass budget (82 % of wall - the game GPU) / pass GPU, refilled by wall
                               time: the publish interval itself jitters +/-2 ms, so a per-interval credit would go negative
                               on a short interval and skip the very gap that followed it. Definite gaps (before the p50
                               target) are paid first; the hedge at the target takes a spare token only after them, so it
                               never starves a gap. */
                            const int pct=std::max(1,pr_headroom_pct_.load(std::memory_order_relaxed));
                            /* The budget must admit every definite pass of the cadence the governor chose, also while the runtime
                               throttles: the 30 Hz floor's two passes need 73.8 % of wall, above the 70 % throttle target, and a
                               70 % admission would turn those gaps into repeats. Speculation stays off below; the 85 % ceiling
                               still bounds a cadence that cannot fit. */
                            const double budget_pct=std::clamp(std::max(static_cast<double>(pct),pr_snapped_busy_pct_+1.),
                                kPresenterGenBudgetPct,kPresenterGpuBusyLimitPct);
                            const auto now=cpu_time_ns();
                            const double per_s=std::max(0.,budget_pct/100.*1e6-static_cast<double>(game_us)*1e9/static_cast<double>(gap))/static_cast<double>(pass_us);
                            if(!pr_token_t_) {pr_token_t_=now;pr_gpu_tokens_=1.;}
                            pr_gpu_tokens_=std::min(4.,pr_gpu_tokens_+per_s*static_cast<double>(now-pr_token_t_)*1e-9);pr_token_t_=now;   /* the cap holds a two-packet reserve; a packet still spends at most need+hedge */
                            for(int j=0;j<need;++j) {
                                if(pr_gpu_tokens_<1.) {++pr_gen_budget_skip_;gap_skipped=true;break;}
                                pr_gpu_tokens_-=1.;++m;
                            }
                            if(m==need && hedge && pr_gpu_tokens_>=3.) {pr_gpu_tokens_-=1.;++m;}
                            else if(m==need && hedge) gap_skipped=true;   /* a wanted gap pass did not fit: no backup either */
                        }
                    } else {
                        /* v1742: the pass cost is measured only from passes that ran, so a session that starts in F/G can never
                           post one and the budget never learns it - the headset session of 2026-12-13 posted no generated frame in
                           5,316 refreshes for exactly this. Until the meter holds samples (pass_us -1), post one gap pass per real
                           frame; the packet's GPU fence still gates its slot and a real frame that lands early drops the pass. */
                        m=(need>0)?1:0;
                        backup_j=0;
                        ++pr_gen_bootstrap_;
                    }
                    if(std::getenv("LAB_G_TRACE")) std::printf("   gen gap %.2f need %d hedge %d m %d paced_budget %d game %.0f pass %.0f d %.4f base %.4f target %.4f per %.2f ref %.4f rw %.4f%c",
                        static_cast<double>(gap)/1e6,need,hedge?1:0,m,paced_budget,static_cast<double>(game_us),static_cast<double>(pass_us),static_cast<double>(display)*1e-9,
                        static_cast<double>(base)*1e-9,static_cast<double>(next_target)*1e-9,static_cast<double>(period)/1e6,static_cast<double>(ref)*1e-9,static_cast<double>(ref_wall)*1e-9,10);
                }
            } else {
                /* F: the pinned cadence's next real is k refreshes after this packet; that refresh gets the backup. */
                const int k=(sw_pinned_ && !pacer_.variable && pacer_.k>=1)?pacer_.k:1;
                if(k>m && k<=slot_schedule::kMaxGen) backup_j=k;
                presenter_gpu_cost_(game_us,pass_us);
                {std::lock_guard<std::mutex> lock(pr_mutex_);if(pr_pub_gap_ns_.size()>=2) gap=pr_pub_gap_ns_.pct(50);}
                if(gap<=0) gap=period;
            }
            /* v1736/v1738: the backup is admitted only after every gap pass (and the hedge), only when the CPU p90 is
               within 15 % of the cadence interval, and only if game GPU + all passes stays inside the busy target over
               that whole interval; a gap pass that did not fit means no backup. It is the last pass in the list below, so
               a tight budget always pays the gaps first. A p90 that fits the interval with 15 % margin needs no backup at
               all (72 Hz, game GPU 4 ms: a backup on every real cost the GPU more than it saved). */
            int backup_pass=0;
            if(backup_j>m) {
                const int interval_mult=paced?cad_mult:1;
                const double real_interval=static_cast<double>(interval_mult)*static_cast<double>(period);
                const bool margin_ok=pr_cpu_p90_ns_>0 && static_cast<double>(pr_cpu_p90_ns_)*1.15<=real_interval;
                if(margin_ok) ++pr_backup_skipped_margin_;
                const bool need_backup=pr_cpu_p90_ns_>0 && !margin_ok;
                bool admit=backup_j>0 && need_backup && game_us>=0 && pass_us>0 && presenter_pass_busy_ok_(game_us,pass_us,interval_mult*period,m+1);
                if(admit && paced) admit=paced_budget>=m+1;
                if(admit && pr_free_run_() && !paced) {
                    if(!gap_skipped && pr_gpu_tokens_>=1.) pr_gpu_tokens_-=1.;else admit=false;
                }
                if(admit) backup_pass=backup_j;else ++pr_backup_budget_skip_;
            }
            std::array<int,slot_schedule::kMaxGen+1> pass_j{};int pass_n=0;
            if(paced) {   /* v1738: fills start at the first gap the pass can still be ready for. The real frame's End and
                             the next slot opening are close at 120 Hz, so the pass posted from this Present cannot make the
                             first gap there; the fills go nearest the next real and the skipped slots repeat. At 72/90 Hz the
                             first gap has room. */
                const bool early=period/1000*3>=pass_us*5;
                const int first=early?1:std::max(1,cad_mult-m);
                for(int j=first;j<first+m && j<cad_mult && pass_n<=slot_schedule::kMaxGen;++j) pass_j[pass_n++]=j;
            } else for(int j=1;j<=m && pass_n<=slot_schedule::kMaxGen;++j) pass_j[pass_n++]=j;
            if(backup_pass>0 && pass_n<=slot_schedule::kMaxGen) pass_j[pass_n++]=backup_pass;
            if(pass_n>1) ++pr_gen_two_pass_;
            if(pass_n==0) {presenter_note_play_(display);return;}
            if(!stores && gen_fmt_!=format_) for(auto& w:gen_w_) w={};
            const auto play=sw_play_;const auto off=sw_hand_off_;
            for(int idx=0;idx<pass_n;++idx) {
                const int j=pass_j[static_cast<std::size_t>(idx)];
                q=-1;
                {
                    std::lock_guard<std::mutex> g(pr_mutex_);
                    for(int k=0;k<kPresenterGenRing;++k) {const int i=(pr_gen_next_+k)%kPresenterGenRing;const auto& o=pr_gen_[i];if(!o.busy && (!o.on || o.shown)) {q=i;break;}}
                    if(q<0) q=pr_gen_next_;
                    auto& o=pr_gen_[q];
                    if(o.on && !o.shown) {
                        const bool late=o.stored?!(o.game_v && own_.game_done(o.game_v)):o.ready>cpu_time_ns();
                        if(late) ++pr_gen_late_dropped_;
                        presenter_drop_(o.store_failed?pr_drop_store_failed:late?pr_drop_ring_late:pr_drop_ring_ready);
                        o.on=false;
                    }
                    o.on=false;o.busy=true;pr_gen_next_=(q+1)%kPresenterGenRing;
                }
                if(!stores) {   /* no own device (the lab): the existing generated pool chain, released as it is drawn */
                    if(!gen_chains_[q][0]) rebuild_overlay_chain(gen_chains_[q][0],gen_images_[q][0],gen_w_[q][0],gen_h_[q][0],2*width_,height_,"presenter pool "+std::to_string(q));
                }
                PresenterGenerated g;bool ok=false;
                if(idx>0) {sw_play_=play;sw_hand_off_=off;}   /* every in-between slot extrapolates from the last real frame, not from the pass before */
                sw_extra_ok_&=~(1u<<j);sw_slot_pool_=q;
                generate_spacewarp_(end,false,j);
                sw_slot_pool_=-1;
                if((sw_extra_ok_>>j&1u)) {
                    g.views=sw_extra_views_[static_cast<std::size_t>(j)];g.shown_world=sw_extra_shown_[static_cast<std::size_t>(j)];
                    g.items=real;for(auto& it:g.items) if(it.kind==0) it.views=g.views;
                    g.stored=stores;g.pool=q;
                    if(stores) {if(sw_own_v_) g.own_v=sw_own_v_; else g.game_v=own_.mark_game();}else g.ready=lab_pr_gen_ns?lab_pr_gen_ns():cpu_time_ns();
                    ok=true;
                }
                if(!ok) {presenter_generated_busy_(q,false);++pr_gen_failed_;continue;}
                g.slot=display+static_cast<XrTime>(j)*period;g.base=display;
                g.backup=(j==backup_pass);
                g.blend=end.environmentBlendMode;g.src=alternate_frame;g.id=++pr_gen_seq_;g.on=true;
                {
                    std::lock_guard<std::mutex> g2(pr_mutex_);g.busy=false;pr_gen_[q]=g;++pr_gen_posted_;if(g.backup) ++pr_backup_posted_;
                }
                ++pr_passes_total_;       /* the GPU-work window's pass count */
            }
            pr_gen_slots_=0;
        } catch(...) {pr_gen_slots_=0;sw_slot_pool_=-1;if(q>=0) presenter_generated_busy_(q,false);++pr_gen_failed_;}
    }
    struct PresenterSnap {
        std::uint64_t newest_pkt_id{};
        XrTime newest_pkt_display{};
        bool pkt_due{},pkt_future{},gen_for_slot{},gen_wrong_slot{};
        XrTime gen_slot{};
    };
    PresenterSnap presenter_snapshot_(XrTime d,XrTime T) noexcept {
        PresenterSnap s;
        try {
            std::lock_guard<std::mutex> g(pr_mutex_);
            for(const auto& p:pr_pkt_) {
                if(p.on && !p.shown && p.id>s.newest_pkt_id) {s.newest_pkt_id=p.id;s.newest_pkt_display=p.display;}
                if(p.on && !p.shown) {if(p.display<=d+kPresenterDisplaySlack) s.pkt_due=true;else s.pkt_future=true;}
            }
            for(const auto& o:pr_gen_) if(o.on && !o.shown && o.slot>0 && o.slot<=d+kPresenterDisplaySlack) {
                if(o.slot+T/2>=d) {s.gen_for_slot=true;if(o.slot>s.gen_slot) s.gen_slot=o.slot;}
                else s.gen_wrong_slot=true;
            }
        } catch(...) {}
        return s;
    }
    bool presenter_gen_ready_(const PresenterGenerated& g) const noexcept {return g.stored?(g.own_v?own_.work_done(g.own_v):(g.game_v && own_.game_done(g.game_v))):g.ready<=cpu_time_ns();}
    void presenter_seed_(const XrFrameEndInfo& end) noexcept {
        try {
            pr_game_work_from_ns_=0;pr_cpu_med_ns_=0;pr_cpu_p90_ns_=0;pr_cpu_win_n_=0;pr_cpu_div_=1;pr_cpu_up_since_ns_=0;pc_game_cpu_recent_.clear();pr_pace_line_ns_=0;   /* v1735: the CPU cap starts from the game's own measurement, not a past session's */
            std::vector<SwQItem> items;
            if(copy_layers_(end,items) && !items.empty()) {
                {std::lock_guard<std::mutex> g(pr_mutex_);pr_seed_items_=std::move(items);pr_seed_blend_=end.environmentBlendMode;pr_seed_ok_.store(true);}
            }
            {std::lock_guard<std::mutex> g(sw_job_mutex_);pr_on_.store(true,std::memory_order_release);ensure_thread_();}
            sw_job_cv_.notify_all();
        } catch(...) {}
    }
    void presenter_stop_() noexcept {
        pr_start_pending_=false;
        if(!pr_on_.load(std::memory_order_acquire)) return;
        pr_on_.store(false,std::memory_order_release);sw_job_cv_.notify_all();
        try {
            std::unique_lock<std::mutex> l(sw_job_mutex_);
            sw_job_cv_.wait_for(l,std::chrono::seconds(1),[&] {return !pr_live_.load(std::memory_order_acquire) || !sw_thread_alive_;});
            l.unlock();
        } catch(...) {}
        pr_trace_.stop();
        std::lock_guard<std::mutex> g(pr_mutex_);
        for(auto& p:pr_pkt_) {p.on=false;p.busy=false;p.shown=false;}
        for(auto& p:pr_gen_) {p.on=false;p.busy=false;p.shown=false;}
        pr_prev_pkt_fence_=0;pr_prev_pkt_ready_=0;pr_fence_wait_ema_ns_=0;pr_fence_gen_guard_=false;
        pr_game_work_from_ns_=0;pr_cpu_med_ns_=0;pr_cpu_p90_ns_=0;pr_cpu_win_n_=0;pr_cpu_div_=1;pr_cpu_up_since_ns_=0;pc_game_cpu_recent_.clear();pr_pace_line_ns_=0;
        pr_seed_ok_.store(false);pr_seed_items_.clear();
    }
    XrResult presenter_end_frame_(XrTime& d,std::vector<SwQItem>& items,XrEnvironmentBlendMode blend,std::int64_t wait_ret,int kind) noexcept {
        std::array<XrCompositionLayerProjectionView,2> views{};
        XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
        projection.space=local_;projection.viewCount=2;bool have=false;
        for(auto& it:items) if(it.kind==0) {it.proj.views=it.views.data();it.proj.next=nullptr;projection=it.proj;views=it.views;have=true;break;}
        std::array<const XrCompositionLayerBaseHeader*,16> list{};uint32_t n=0;
        if(have) {projection.views=views.data();list[n++]=reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection);}
        for(auto& it:items) {if(n>=list.size()) break;if(it.kind==0) continue;
            XrBaseOutStructure* chain=it.scaled?reinterpret_cast<XrBaseOutStructure*>(&it.scale):nullptr;
            if(it.kind==2) it.layer.cylinder.next=chain;else it.layer.quad.next=chain;list[n++]=it.layer.header();}
        XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};end.displayTime=d;end.environmentBlendMode=blend;end.layerCount=n;end.layers=list.data();
        if(sw_full_) pre_end_(end,wait_ret,kind);
        d=end.displayTime;
        XrResult e=XR_ERROR_RUNTIME_FAILURE;
        try {e=rt_timed_([&] {return xrEndFrame(session_,&end);});} catch(...) {}
        return e;
    }
    // The frame thread's presenter cycle: one Wait/Begin/End per refresh, never a second End in one Begin.
    void presenter_loop_(std::unique_lock<std::mutex>& l) noexcept {
        pr_live_.store(true,std::memory_order_release);
        const HANDLE self=GetCurrentThread();const int was=GetThreadPriority(self);if(slot_priority) SetThreadPriority(self,THREAD_PRIORITY_ABOVE_NORMAL);
        struct Back {HANDLE h;int p;~Back() {SetThreadPriority(h,p);}} back{self,was};
        try {
        for(int i=0;i<20 && !pr_seed_ok_.load(std::memory_order_acquire) && pr_on_.load(std::memory_order_acquire);++i) nap_(1'000'000);
        {
            std::lock_guard<std::mutex> g(pr_mutex_);
            if(pr_seed_ok_.exchange(false)) {pr_last_items_=pr_seed_items_;pr_last_blend_=pr_seed_blend_;pr_last_on_=!pr_last_items_.empty();}
            pr_last_slot_=0;pr_last_shown_id_=0;pr_last_gen_id_=0;pr_last_world_=SwRigid{};
            pr_last_content_=0;pr_last_target_=0;pr_pub_gap_ns_.clear();pr_last_pub_ns_=0;
            pr_prev_pkt_fence_=0;pr_prev_pkt_ready_=0;pr_gpu_busy_pct_=0;pr_gpu_tokens_=0;pr_token_t_=0;
            pr_passes_total_=0;pr_busy_pkts0_=0;pr_busy_passes0_=0;pr_busy_t0_=0;
            pr_headroom_pct_.store(kPresenterHeadroomPct);pr_game_gpu_wait_ns_.clear();pr_headroom_sleep_ns_.clear();
            pr_r_fill_=0;pr_snapped_rate_=0;pr_snapped_busy_pct_=0;pr_fill_interval_ns_=0;pr_pace_end_ns_=0;pr_pace_line_ns_=0;pr_pace_work_ns_.clear();pr_pace_tail_ns_.clear();
            pr_wait_gap_ns_.clear();pr_throttled_ns_=0;pr_last_throttle_ns_=0;pr_last_wait_ns_=0;pr_first_wait_ns_=0;pr_last_wait_seen_ns_=0;pr_wait_hist_n_=0;
        }
        if(spacewarp_trace && !afw_capture_dir.empty()) pr_trace_.start(afw_capture_dir+L"\\presenter-trace.csv");
        std::int64_t last_end=0;unsigned fail_run=0;
        while(pr_on_.load(std::memory_order_acquire) && !sw_quit_) {
            l.unlock();
            XrFrameWaitInfo wait{XR_TYPE_FRAME_WAIT_INFO};XrFrameState f{XR_TYPE_FRAME_STATE};XrResult r=XR_ERROR_RUNTIME_FAILURE;
            const auto wait_from=cpu_time_ns();
            try {r=xrWaitFrame(session_,&wait,&f);} catch(...) {}
            const auto opened=cpu_time_ns();
            if(XR_FAILED(r)) {++pr_wait_fail_;if(++fail_run>=3) {pr_fault_.store(true);pr_on_.store(false);}l.lock();break;}
            pr_display_wall_.store(opened,std::memory_order_release);
            pr_display_.store(f.predictedDisplayTime,std::memory_order_release);pr_period_.store(f.predictedDisplayPeriod,std::memory_order_release);++pr_cycles_;
            XrFrameBeginInfo begin{XR_TYPE_FRAME_BEGIN_INFO};XrResult b=XR_ERROR_RUNTIME_FAILURE;
            try {b=xrBeginFrame(session_,&begin);} catch(...) {}
            if(XR_FAILED(b)) {++pr_begin_fail_;if(b==XR_ERROR_CALL_ORDER_INVALID) ++pr_order_errors_;if(++fail_run>=3) {pr_fault_.store(true);pr_on_.store(false);}l.lock();continue;}
            fail_run=0;
            const XrTime d=f.predictedDisplayTime;const XrTime T=f.predictedDisplayPeriod>0?f.predictedDisplayPeriod:(pacer_.base>0?pacer_.base:11'111'111);
            /* v1733: the runtime throttles the app by stretching its Wait (SteamVR: 1/2 then 1/3 of the refresh). Detect it as
               the p50 of the Wait-to-Wait intervals over the last 0.5 s above 1.5 T; count the time it persists and lower the
               GPU headroom target to 70 % until 2 s pass without it. */
            if(pr_last_wait_ns_>0) {
                const auto gap=opened-pr_last_wait_ns_;pr_wait_gap_ns_.add(gap);
                pr_wait_hist_[static_cast<std::size_t>(pr_wait_hist_n_++%pr_wait_hist_.size())]={opened,gap};
                std::array<std::int64_t,64> recent{};std::size_t rn=0;
                const auto valid=static_cast<std::size_t>(std::min<std::uint64_t>(pr_wait_hist_n_,pr_wait_hist_.size()));
                for(std::size_t i=0;i<valid;++i) {const auto& e=pr_wait_hist_[i];if(e.first>0 && opened-e.first<=500'000'000) recent[rn++]=e.second;}
                if(rn) {std::nth_element(recent.begin(),recent.begin()+static_cast<std::ptrdiff_t>(rn/2),recent.begin()+static_cast<std::ptrdiff_t>(rn));
                    /* the session's first second is startup (the presenter thread and the GPU meters are not up yet): a stretched
                       Wait there must not latch the 70 % target and slow the counted run's fill cadence. */
                    /* 1.8 T, not 1.5: SteamVR's half rate is a 2 T gap, while one stretched Wait among normal ones
                       leaves the median at about T; 1.5 T turned a transient into a 2 s 70 % hold and a 30 Hz cascade. */
                    if(opened-pr_first_wait_ns_>=1'000'000'000 && recent[rn/2]>static_cast<std::int64_t>(1.8*static_cast<double>(T))) {pr_headroom_pct_.store(kPresenterThrottlePct);pr_last_throttle_ns_=opened;pr_throttled_ns_+=gap;}
                    else if(pr_headroom_pct_.load(std::memory_order_relaxed)!=kPresenterHeadroomPct && opened-pr_last_throttle_ns_>=2'000'000'000) pr_headroom_pct_.store(kPresenterHeadroomPct);}
            } else pr_first_wait_ns_=opened;
            pr_last_wait_ns_=opened;pr_last_wait_seen_ns_=opened;
            /* v1728: the real packet and the generated pass are waited for up to the safe End deadline (0.8 T after the wait
               returned in production; the lab's slot opening model sets lab_pr_deadline_frac), as delivery E's slot loop
               waits for its pending frame. Both are polled; a complete packet wins. */
            const auto deadline=opened+std::max<std::int64_t>(static_cast<std::int64_t>(static_cast<double>(T)*lab_pr_deadline_frac),200'000);
            PresenterPacket pkt;int pkt_i=-1;bool pkt_ok=false;
            PresenterGenerated gen;int gen_i=-1;bool gen_ok=false;
            bool pkt_seen=false,pkt_waiting=false,pkt_was_ready=false,gen_seen=false,gen_waiting=false,gen_was_ready=false,gen_store_failed=false;
            std::int64_t pkt_ready_ns=0,gen_ready_ns=0;
            for(;;) {
                bool pending=false;
                if(!pkt_ok && presenter_pick_packet_(d,pkt,pkt_i)) {
                    pkt_seen=true;
                    const bool ready=pkt.ready_ns?cpu_time_ns()>=pkt.ready_ns:(!pkt.fence || own_.game_done(pkt.fence));
                    if(ready) {pkt_ok=true;pkt_was_ready=true;pkt_ready_ns=cpu_time_ns();}
                    else {presenter_packet_busy_(pkt_i,false);pending=true;pkt_waiting=true;}
                }
                if(!gen_ok && presenter_pick_generated_(d,T,gen,gen_i)) {
                    gen_seen=true;
                    const bool ready=presenter_gen_ready_(gen);
                    if(ready) {gen_ok=true;gen_was_ready=true;gen_ready_ns=cpu_time_ns();
                        /* v1765: how late did the generated frame become ready relative to its slot? buckets: <=-2ms, -2..0, 0..2, 2..5, 5..10, >10 */
                        if(!gen.ready_reported) {gen.ready_reported=true;presenter_generated_ready_note_(gen_i);
                            const auto late_ms=(gen_ready_ns-gen.slot)/1000000;
                            const int b=late_ms<=-2?0:late_ms<=0?1:late_ms<=2?2:late_ms<=5?3:late_ms<=10?4:5;
                            ++gen_late_hist_[b];++gen_late_n_;}}
                    else {presenter_generated_busy_(gen_i,false);gen_waiting=true;}
                }
                if(pkt_ok) {
                    if(pr_free_run_()) break;   /* G: the newest complete due packet is shown as real, stale target or not; never skipped for a generated frame */
                    /* a packet for an earlier slot than a ready generated frame for this one is older content */
                    if(!gen_ok || pkt.display+T/2>=d) break;
                    presenter_packet_busy_(pkt_i,false);pkt_i=-1;pkt_ok=false;break;
                }
                if(gen_ok && !pending) break;   /* nothing real is on its way: the finished generated frame goes now */
                const auto now=cpu_time_ns();if(now>=deadline) break;
                nap_(std::min<std::int64_t>(200'000,deadline-now));
            }
            const auto decision_ns=cpu_time_ns();
            const PresenterSnap snap=presenter_snapshot_(d,T);
            if(pkt_ok && gen_ok) {presenter_generated_busy_(gen_i,false);gen_i=-1;gen_ok=false;}
            std::vector<SwQItem> items;XrEnvironmentBlendMode blend=XR_ENVIRONMENT_BLEND_MODE_OPAQUE;bool real=false;
            if(pkt_ok) {items=pkt.items;blend=pkt.blend;real=true;}
            else if(gen_ok) {items=gen.items;blend=gen.blend;}
            else {items=pr_last_items_;blend=pr_last_blend_;if(!pr_last_on_) ++pr_empty_;}
            bool named=false;
            if(real) {
                if(pkt.store.game && pkt.store.on_own && gen_out_) {
                    if(send_store_(pkt.store,pkt.src[0])) {name_out_(items);named=true;}
                    else ++pr_store_fail_;
                }
                if(pkt.src[0]!=pkt.src[1] || (named && gen_out_src_!=pkt.src[0])) ++pr_pair_bad_;
            } else if(gen_ok) {
                if(gen.views[0].subImage.swapchain!=gen.views[1].subImage.swapchain) ++pr_pair_bad_;
                if(gen.stored) {
                    if(gen.pool>=0 && gen.pool<kPools && send_store_(gen_store_[static_cast<std::size_t>(gen.pool)],gen.src)) items=gen.items;
                    else {
                        gen_ok=false;gen_store_failed=true;items=pr_last_items_;blend=pr_last_blend_;++pr_store_fail_;
                        if(gen_i>=0) {std::lock_guard<std::mutex> g(pr_mutex_);pr_gen_[gen_i].store_failed=true;}
                    }
                }
            }
            /* v1729 reasons: one primary repeat reason (the lab sums it back to shown_repeat) and co-occurring causes, for the trace. */
            int repeat_reason=pr_repeat_no_gen;unsigned repeat_mask=0;int row_drop_reason=0;
            if(!real && !gen_ok) {
                const bool empty=items.empty();
                const bool no_real_complete=pkt_waiting || (snap.pkt_due && !pkt_was_ready);
                const bool no_gen=!snap.gen_for_slot && !snap.gen_wrong_slot;
                const bool gen_not_finished=gen_waiting;
                const bool gen_wrong_slot=snap.gen_wrong_slot && !snap.gen_for_slot;
                const bool no_packet=!snap.pkt_due && !snap.pkt_future;
                const bool no_real_yet=snap.pkt_future && !snap.pkt_due;
                if(no_real_complete) repeat_mask|=1u<<pr_cause_no_real_complete;
                if(no_gen) repeat_mask|=1u<<pr_cause_no_gen;
                if(gen_not_finished) repeat_mask|=1u<<pr_cause_gen_not_finished;
                if(gen_wrong_slot) repeat_mask|=1u<<pr_cause_gen_wrong_slot;
                if(gen_store_failed) repeat_mask|=1u<<pr_cause_gen_store_busy;
                if(no_packet) repeat_mask|=1u<<pr_cause_no_packet;
                if(no_real_yet) repeat_mask|=1u<<pr_cause_no_real_yet;
                if(empty) repeat_reason=pr_repeat_nothing_shown;
                else if(gen_store_failed) repeat_reason=pr_repeat_gen_store_busy;
                else if(gen_not_finished) repeat_reason=pr_repeat_gen_not_finished;
                else if(gen_wrong_slot) repeat_reason=pr_repeat_gen_wrong_slot;
                else if(no_real_complete) repeat_reason=pr_repeat_no_real_complete;
                else if(no_real_yet) repeat_reason=pr_repeat_no_real_yet;
                else if(no_packet) repeat_reason=pr_repeat_no_packet;
                if(gen_seen) presenter_target_(gen.slot,d);
                else if(snap.gen_for_slot) presenter_target_(snap.gen_slot,d);
            } else if(gen_ok) {
                presenter_target_(gen.slot,d);
            }
            if(real && pr_last_slot_>0 && pkt.display+std::max<std::int64_t>(T,1)<d) ++pr_empty_;   /* an old packet is still a real frame: shown when it is complete */
            const auto now=cpu_time_ns();
            if(last_end && now<last_end+T*3/4+200'000) sleep_until_(last_end+T*3/4+200'000);
            std::int64_t wait_ret=wait_from;XrTime shown=d;const auto call_from=cpu_time_ns();
            if(real) lab_real_end.store(true);
            const XrResult e=presenter_end_frame_(shown,items,blend,wait_ret,real?0:gen_ok?1:2);
            if(real) lab_real_end.store(false);
            const auto ended_at=cpu_time_ns();last_end=call_from;
            const bool ok=XR_SUCCEEDED(e);
            {
                std::lock_guard<std::mutex> g(pr_mutex_);
                if(real) {
                    if(pkt_i>=0) {pr_pkt_[pkt_i].busy=false;pr_pkt_[pkt_i].shown=true;}
                    pr_last_shown_id_=pkt.id;
                    for(auto& o:pr_gen_) if(o.on && !o.shown && o.slot<=d+kPresenterDisplaySlack) {
                        const bool late=presenter_gen_late_(o,d,opened);
                        if(late) ++pr_gen_late_dropped_;
                        const int why=o.store_failed?pr_drop_store_failed:o.slot+T/2<d?pr_drop_slot_ended:late?pr_drop_real_late:pr_drop_real_ready;
                        if(o.backup && std::llabs(o.slot-d)<=T/2) ++pr_backup_unused_;   /* the real won its own refresh */
                        presenter_drop_(why);
                        presenter_target_(o.slot,d);
                        if(!row_drop_reason) row_drop_reason=why;
                        o.on=false;o.busy=false;
                    }
                } else if(gen_ok) {
                    if(gen_i>=0) {pr_gen_[gen_i].busy=false;pr_gen_[gen_i].shown=true;}
                    pr_last_gen_id_=gen.id;
                    for(auto& p:pr_pkt_) if(p.on && !p.shown && p.display<=d+kPresenterDisplaySlack) p.on=false;   /* a generated frame newer than a late packet: the packet is never shown */
                }
            }
            if(ok) {
                sw_last_end_display_=shown;
                XrTime content=0;
                if(real) {
                    ++pr_shown_real_;sw_last_real_display_=shown;
                    content=pkt.display;
                    if(pr_free_run_() && pkt.display+kPresenterDisplaySlack<d) ++pr_stale_real_;   /* G: its own target had passed; shown anyway */
                    if(observe_shown) observe_shown(shown,pkt.shown_world,false);
                    if(own_device_active_ && ++own_frames_ended_==own_device_proving_frames) own_device_strikes=0;
                    if(observe_real && pkt.rendered>0) observe_real(pkt.rendered,shown);
                    if(pkt.published_ns>0) pr_age_ns_.add(std::max<std::int64_t>(ended_at-pkt.published_ns,0));
                    pr_last_items_=items;pr_last_blend_=blend;pr_last_world_=pkt.shown_world;pr_last_slot_=shown;pr_last_on_=!items.empty();
                } else if(gen_ok) {
                    ++pr_shown_generated_;
                    if(gen.backup) ++pr_backup_shown_;
                    content=gen.slot;
                    if(observe_shown) observe_shown(shown,gen.shown_world,true);
                    pr_last_items_=items;pr_last_blend_=blend;pr_last_world_=gen.shown_world;pr_last_slot_=shown;pr_last_on_=!items.empty();
                } else {
                    ++pr_shown_repeat_;
                    if(repeat_reason>=0 && repeat_reason<pr_repeat_count) ++pr_repeat_reason_[static_cast<std::size_t>(repeat_reason)];
                    for(int i=0;i<pr_cause_count;++i) if(repeat_mask&(1u<<i)) ++pr_repeat_cause_[static_cast<std::size_t>(i)];
                    if(observe_shown && pr_last_on_) observe_shown(shown,pr_last_world_,true);
                }
                if(observe_choice) observe_choice(shown,real?0:gen_ok?1:2,content);
                if(pr_free_run_() && content>0) {   /* G: content time never goes backwards: a real packet's target display, a generated frame's slot */
                    if(pr_last_content_>0 && content<pr_last_content_) ++pr_content_backwards_;
                    else pr_last_content_=content;
                    if(observe_content) observe_content(content,shown);
                }
                fail_run=0;
            } else {
                ++pr_end_fail_;
                if(++fail_run>=3 || xr_result_session_fatal(e)) {pr_fault_.store(true);pr_on_.store(false);}
                std::lock_guard<std::mutex> g(pr_mutex_);
                if(real) {if(pkt_i>=0) {pr_pkt_[pkt_i].busy=false;pr_pkt_[pkt_i].shown=true;}pr_last_shown_id_=pkt.id;}
                else if(gen_ok) {if(gen_i>=0) {pr_gen_[gen_i].busy=false;pr_gen_[gen_i].shown=true;}pr_last_gen_id_=gen.id;}
            }
            if(pr_trace_.on()) try {
                int pkt_state=0;
                if(pkt_was_ready) pkt_state=1;
                else if(pkt_waiting) pkt_state=2;
                else if(snap.pkt_due) pkt_state=4;
                else if(snap.pkt_future) pkt_state=3;
                int gen_state=0;
                if(gen_store_failed) gen_state=3;
                else if(gen_was_ready) gen_state=1;
                else if(gen_waiting) gen_state=2;
                else if(snap.gen_wrong_slot && !snap.gen_for_slot) gen_state=4;
                else if(snap.gen_for_slot) gen_state=5;
                const char* choice=real?"real":gen_ok?"gen":items.empty()?"empty":"repeat";
                const int trace_reason=real?row_drop_reason:gen_ok?(gen.backup?20:0):repeat_reason;
                const XrTime gen_target=gen_seen?gen.slot:(snap.gen_for_slot?snap.gen_slot:0);
                const std::int64_t pkt_wait_us=pkt_seen?std::max<std::int64_t>(0,(pkt_ready_ns?pkt_ready_ns:decision_ns)-opened)/1000:0;
                const std::int64_t gen_wait_us=gen_seen?std::max<std::int64_t>(0,(gen_ready_ns?gen_ready_ns:decision_ns)-opened)/1000:0;
                const double gpu_ms=(gen_own_queue_ && sw_gen_own_gpu_.pass_us.size())?static_cast<double>(sw_gen_own_gpu_.pass_us.back(0))/1e3:(sw_gen_gpu_.pass_us.size()?static_cast<double>(sw_gen_gpu_.pass_us.back(0))/1e3:-1.);
                char row[PresenterTraceWriter::row_len];
                std::snprintf(row,sizeof row,"%lld,%lld,%lld,%s,%d,%llu,%lld,%d,%lld,%lld,%d,%lld,%lld,%.3f,%.3f,%d",
                    static_cast<long long>(cpu_time_ns()/1000),static_cast<long long>(opened/1000),static_cast<long long>(d/1000),choice,trace_reason,
                    static_cast<unsigned long long>(snap.newest_pkt_id),static_cast<long long>(snap.newest_pkt_display/1000),pkt_state,static_cast<long long>(pkt_wait_us),
                    static_cast<long long>(gen_target/1000),gen_state,static_cast<long long>(gen_wait_us),
                    static_cast<long long>(ended_at/1000),(ended_at>call_from?static_cast<double>(ended_at-call_from)/1e6:0.),gpu_ms,pr_free_run_()?0:pacer_.k);
                pr_trace_.push(cpu_time_ns()/1000,row);
            } catch(...) {}
            l.lock();
        }
        } catch(...) {
            pr_fault_.store(true);pr_on_.store(false);
            if(!l.owns_lock()) {try {l.lock();} catch(...) {}}
        }
        pr_live_.store(false,std::memory_order_release);
    }
    // ---- step a (docs/research/PRESENTER-DESIGN.md): late warp on real frames at the pinned cadence k=2 ----
    // The real image is rendered for a pose located well before its End. With the knob on, the frame's own images (mirrors on
    // the own device) and its depth are warped to a fresh locate at the End's display time, on the own device, into the runtime
    // images the End names; the projection views carry the fresh pose. Any missing input leaves the plain copy (counted).
    std::unique_ptr<LateWarp> real_warp_;
    struct RealWarpDepth {Microsoft::WRL::ComPtr<ID3D11Texture2D> game,on_own;Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;UINT w{},h{};DXGI_FORMAT format{};};
    std::array<RealWarpDepth,2> real_warp_depth_{};std::array<XrView,2> real_warp_views_{};
    std::uint64_t real_warp_frame_{},real_warp_warped_{},real_warp_fallbacks_{};std::array<std::uint64_t,2> real_warp_release_{};
    /* the layer pose the image was warped from and the head motion between the render locate and the fresh one: the lab checks these
       against the End's views and the image */std::array<XrPosef,2> real_warp_source_pose_{};
    std::array<double,2> real_warp_delta_deg_{};std::array<bool,2> real_warp_depth_map_ok_{};std::array<WarpMatrix,2> real_warp_depth_map_{};
    std::array<ID3D11Texture2D*,2> real_warp_lab_source_{},real_warp_lab_target_{};bool real_warp_lab_ready_{};
    std::string real_warp_why_="";std::int64_t real_warp_sample_ns_{};bool real_warp_frame_ok_{};double real_warp_ms_p50_{},real_warp_ms_p90_{};std::array<bool,2> real_warp_eye_ok_{};std::atomic<const char*> real_warp_path_{""};
    mutable std::mutex real_warp_reasons_mutex_;mutable std::map<std::string,std::uint64_t> real_warp_reasons_;   /* v1724: fallbacks per reason, read by the status writer */
    slot_schedule::Ring<64> real_warp_age_before_us_,real_warp_age_after_us_,real_warp_delta_deg_ring_;
    bool real_warp_applicable_() const noexcept {
        /* The two later layer-pose rewrites (variable retarget and the reserved-slot retarget) need pacer_.variable or the slot mode:
           both are excluded here, so no later branch replaces the pose or the image this warp submits. */
        return real_late_warp && sw_full_ && sw_pinned_ && pacer_.active && pacer_.k==2 && !pacer_.variable && !slot_pacing && !sl_mode_ && delivery_variant!=5 && delivery_variant!=6;   /* step a is dropped (decision 2026-12-10): never on the presenter path */
    }
    void real_warp_fallback_(const char* why) noexcept {
        ++real_warp_fallbacks_;
        try {std::lock_guard<std::mutex> l(real_warp_reasons_mutex_);real_warp_why_=why?why:"?";++real_warp_reasons_[real_warp_why_];} catch(...) {}
    }
    bool real_warp_decide_(XrTime display,bool gameplay,bool world_scene,bool authored) noexcept {
        try {
            real_warp_eye_ok_={false,false};real_warp_release_={0,0};real_warp_lab_ready_=false;
            real_warp_lab_source_={};real_warp_lab_target_={};
            if(!real_warp_applicable_()) return false;
            if(!own_device_active_) {real_warp_fallback_("own device off");return false;}
            if(steamvr_stale_renew) {real_warp_fallback_("stale renewal");return false;}
            if(!gameplay || !world_scene || authored || settings_.open() || !tracked_pair_()) {real_warp_fallback_("not a real gameplay frame");return false;}
            for(UINT e=0;e<2;++e) if(rendered_camera_frame_[e]!=alternate_frame) {real_warp_fallback_("no rendered camera");return false;}
            for(UINT e=0;e<2;++e) if(!real_warp_depth_ready_(e)) return false;
            XrViewLocateInfo locate{XR_TYPE_VIEW_LOCATE_INFO};locate.viewConfigurationType=XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
            locate.displayTime=display;locate.space=local_;
            XrViewState view_state{XR_TYPE_VIEW_STATE};for(auto& v:real_warp_views_) {v={};v.type=XR_TYPE_VIEW;}
            uint32_t count{};
            if(XR_FAILED(xrLocateViews(session_,&locate,&view_state,2,&count,real_warp_views_.data())) || count!=2 ||
               (view_state.viewStateFlags&(XR_VIEW_STATE_ORIENTATION_VALID_BIT|XR_VIEW_STATE_POSITION_VALID_BIT))!=(XR_VIEW_STATE_ORIENTATION_VALID_BIT|XR_VIEW_STATE_POSITION_VALID_BIT)) {
                real_warp_fallback_("locate failed");return false;}
            real_warp_sample_ns_=cpu_time_ns();
            if(display>rendered_locate_cpu_times_[0] && display-rendered_locate_cpu_times_[0]<2'000'000'000)
                real_warp_age_before_us_.add((display-rendered_locate_cpu_times_[0])/1000);
            if(display>=real_warp_sample_ns_ && display-real_warp_sample_ns_<2'000'000'000)
                real_warp_age_after_us_.add((display-real_warp_sample_ns_)/1000);
            real_warp_frame_=alternate_frame;
            return true;
        } catch(...) {real_warp_fallback_("exception");return false;}
    }
    bool real_warp_depth_ready_(UINT eye) noexcept {
        try {
            if(stale_depth_frame_[eye]!=alternate_frame || !stale_depth_[eye]) {real_warp_fallback_("no depth");return false;}
            D3D11_TEXTURE2D_DESC d{};stale_depth_[eye]->GetDesc(&d);
            if(d.SampleDesc.Count!=1 || !d.Width || !d.Height) {real_warp_fallback_("depth description");return false;}
            if(d.Format!=DXGI_FORMAT_R32_TYPELESS && d.Format!=DXGI_FORMAT_R32_FLOAT) {real_warp_fallback_("depth format");return false;}
            auto& slot=real_warp_depth_[eye];
            if(!slot.game || slot.w!=d.Width || slot.h!=d.Height || slot.format!=d.Format) {
                slot={};slot.w=d.Width;slot.h=d.Height;slot.format=d.Format;
                if(!own_.make_store(d,slot.game,slot.on_own)) {slot={};real_warp_fallback_("depth store");return false;}
                D3D11_SHADER_RESOURCE_VIEW_DESC sv{};sv.Format=DXGI_FORMAT_R32_FLOAT;sv.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;sv.Texture2D.MipLevels=1;
                if(!own_.device() || FAILED(own_.device()->CreateShaderResourceView(slot.on_own.Get(),&sv,&slot.srv))) {slot={};real_warp_fallback_("depth view");return false;}
            }
            context_->CopyResource(slot.game.Get(),stale_depth_[eye].Get());
            return true;
        } catch(...) {real_warp_fallback_("depth exception");return false;}
    }
    /* The locate the image was rendered from, in the layer's own (straight) space: rendered_views_ carries the canted turn the game
       rendered with, so a canted record has that turn taken off here. The head motion for the warp is measured against this, never
       against the layer pose (which may already carry a static turn, or not). */
    XrPosef real_warp_render_locate_(UINT eye) const noexcept {
        XrPosef p=rendered_views_[eye].pose;
        try {
            const auto& f=views_[eye].fov;const auto c=canted_fov(f.angleLeft,f.angleRight,f.angleUp,f.angleDown);
            if(c && std::abs(rendered_views_[eye].fov.angleLeft+c->half_x)<1e-4f && std::abs(rendered_views_[eye].fov.angleRight-c->half_x)<1e-4f &&
               std::abs(rendered_views_[eye].fov.angleDown+c->half_y)<1e-4f && std::abs(rendered_views_[eye].fov.angleUp-c->half_y)<1e-4f) {
                const auto& o=p.orientation;
                const Quaternion s=normalized(multiplied(Quaternion{o.x,o.y,o.z,o.w},
                    Quaternion{-c->rotation[0],-c->rotation[1],-c->rotation[2],c->rotation[3]}));
                p.orientation={static_cast<float>(s.x),static_cast<float>(s.y),static_cast<float>(s.z),static_cast<float>(s.w)};
            }
        } catch(...) {}
        return p;
    }
    /* Either eye failing leaves both images unwarped: the other eye's queued warp is overwritten by the plain mirror copy at its release
       (real_warp_release_ zeroed) and its layer pose goes back to the image's own. */
    void real_warp_drop_frame_(std::array<XrCompositionLayerProjectionView,2>& layers) noexcept {
        for(UINT e=0;e<2;++e) if(real_warp_eye_ok_[e]) {
            layers[e].pose=real_warp_source_pose_[e];real_warp_release_[e]=0;
            real_warp_lab_source_[e]=nullptr;real_warp_lab_target_[e]=nullptr;
        }
        real_warp_eye_ok_={false,false};real_warp_frame_ok_=false;real_warp_lab_ready_=false;
    }
    std::uint64_t real_warp_eye_(UINT eye,UINT index,std::array<XrCompositionLayerProjectionView,2>& layers) noexcept {
        const auto fail=[&](const char* why) -> std::uint64_t {real_warp_drop_frame_(layers);real_warp_fallback_(why);return 0;};
        try {
            if(!real_warp_frame_ok_ || real_warp_frame_!=alternate_frame) return 0;
            if(!real_warp_depth_map_ok_[eye]) return fail("depth map");
            const auto chain=chain_key_(chains_[eye]);
            auto* mirror=own_.game_mirror(chain,index);
            auto* target=own_.runtime_image(chain,index);
            if(!mirror || !target) return fail("no image");
            auto& layer=layers[eye];
            /* The image's own geometry (its submitted pose and fov, after the canted turn was taken off): the warp's source. The target is
               the head motion since the render locate applied to it, so the image moves with the head from the geometry it was drawn for. */
            const XrPosef base=layer.pose;
            const SwRigid base_rigid=sw_from_pose(base);
            const SwRigid delta=sw_from_pose(real_warp_views_[eye].pose)*sw_from_pose(real_warp_render_locate_(eye)).inverse();
            const XrPosef target_pose=sw_to_pose(delta*base_rigid);
            if(!real_warp_) real_warp_=std::make_unique<LateWarp>();
            LateWarp::Eye data{};
            if(!LateWarp::build_eye(base,layer.fov,rendered_cameras_[eye].m10,rendered_cameras_[eye].m11,target_pose,data,real_warp_depth_map_[eye].data()))
                return fail("view-projection");
            const auto game_value=own_.mark_game();
            if(!own_.wait_game(game_value)) return fail("game fence");
            if(!real_warp_->run(own_.context(),target,mirror,real_warp_depth_[eye].srv.Get(),data)) return fail(real_warp_->error());
            const auto value=own_.signal_work();
            if(!value) return fail("warp fence");
            layer.pose=target_pose;
            real_warp_source_pose_[eye]=base;
            real_warp_delta_deg_[eye]=delta.angle()*180.0/3.14159265358979323846;
            real_warp_lab_source_[eye]=mirror;real_warp_lab_target_[eye]=target;
            real_warp_release_[eye]=value;
            real_warp_eye_ok_[eye]=true;
            if(real_warp_eye_ok_[0] && real_warp_eye_ok_[1]) {   /* both eyes, one frame: commit only now */
                ++real_warp_warped_;
                real_warp_path_.store(real_warp_->path(),std::memory_order_relaxed);
                real_warp_ms_p50_=real_warp_->p50_ms();real_warp_ms_p90_=real_warp_->p90_ms();
                real_warp_delta_deg_ring_.add(static_cast<std::int64_t>(std::llround(std::max(real_warp_delta_deg_[0],real_warp_delta_deg_[1])*1000.0)));
                real_warp_lab_ready_=true;
            }
            return value;
        } catch(...) {return fail("exception");}
    }
    std::string real_warp_json_() const {
        std::string why;std::ostringstream reasons;
        {std::lock_guard<std::mutex> l(real_warp_reasons_mutex_);why=real_warp_why_;bool first=true;
         for(const auto& r:real_warp_reasons_) {reasons<<(first?"":",")<<'"'<<json_text(r.first)<<"\": "<<r.second;first=false;}}
        const char* path=real_warp_path_.load(std::memory_order_relaxed);
        std::ostringstream o;o<<"{\"on\":"<<(real_late_warp?1:0)<<",\"path\":\""<<(real_late_warp && path?path:"")<<'"'
         <<",\"warped\":"<<real_warp_warped_<<",\"fallback\":"<<real_warp_fallbacks_
         <<",\"fallback_reason\":\""<<json_text(why)<<"\",\"fallback_reasons\":{"<<reasons.str()<<"},\"warp_gpu_ms\":[";
        if(real_late_warp) o<<real_warp_ms_p50_<<','<<real_warp_ms_p90_;else o<<"0,0";
        o<<"],\"pose_age_before_ms\":"<<static_cast<double>(real_warp_age_before_us_.pct(50))/1000.0
         <<",\"pose_age_after_ms\":"<<static_cast<double>(real_warp_age_after_us_.pct(50))/1000.0
         <<",\"delta_deg\":["<<static_cast<double>(real_warp_delta_deg_ring_.pct(50))/1000.0<<','
         <<static_cast<double>(real_warp_delta_deg_ring_.pct(90))/1000.0<<']'<<'}';
        return o.str();}

    // 2026-12-07 (PLAN-pacing-crossreview item 4): extra = j (2..3): the j-th in-between slot of a pinned k >= 3, its own extrapolation (display + j T, its own predicted head and
    // grips) into its own swapchains (gen_chains_[j-2]); like a retarget pass it changes nothing the next pass starts from (the caller restores the play history) and posts nothing
    void generate_spacewarp_(const XrFrameEndInfo& real,bool retarget=false,int extra=0) noexcept {
        ++gm_passes_acc_;const bool side_pass=retarget || extra>0;const XrTime slot_j=extra>0?extra:1;
        sw_own_copy_skip_=false;sw_own_v_=0;   /* v1756: per pass */
        struct PrevSwap {GameXr& g;~PrevSwap() {for(UINT eye=0;eye<2;++eye) if(g.sw_prev_swap_[eye]) {   // v1547: see keep_spacewarp_prev_
            std::swap(g.sw_prev_colour_[eye],g.sw_colour_[eye]);std::swap(g.sw_prev_colour_srv_[eye],g.sw_colour_srv_[eye]);g.sw_prev_swap_[eye]=false;g.sw_kept_[eye]=false;}}} prev_swap{*this};
        struct GenGpu {SwGenGpuTimer& t;bool on;ModGpuScope span;explicit GenGpu(GameXr& g) : t(g.sw_gen_gpu_),on(t.begin(g.context_.Get())),span(g.context_.Get(),ModSpan::spacewarp_gen) {} ~GenGpu() {if(on) t.end();}} gen_gpu{*this};   // V1710 measurement: this call's GPU time, always on
        release_spacewarp_images_();sw_pending_=false;
        if(sw_mid_armed_) {sw_mid_armed_=false;safe_mid::abandon();}  // v1450: a frame never sent nor dropped (not expected)
        if(!side_pass && !capture_pending_.empty()) afw_capture_pump_();   // 2026-11-29 truth captures, one a frame
        const auto skip=[&](const char* why) {release_spacewarp_images_();if(side_pass) return;spacewarp_skip=why;++spacewarp_unusable;};
        if(!sw_keep_) return;
        if(!sw_kept_[0] || !sw_kept_[1]) return skip("no eye image");
        // v1438 (user, headset v1437: after a resolution change "it breaks the warping ... I see double image and ghosting"; not reproduced
        // in the sim, also not with the headset's canted FOV): no generated frame for a second after the eye swapchains were resized, while
        // the upscaler, the game's output size and the runtime settle on the new size
        if(sw_settle_until_ && GetTickCount64()<sw_settle_until_ && (!steamvr_resize_recover || pacer_.discarding || GetTickCount64()<sw_settle_min_)) return skip("resize settle");   // SV round 4: history invalid only until the warm-up frames are over (3 calm frames, at least 250 ms), at most the old 1 s
        if(sw_settle_until_) {sw_settle_until_=0;spacewarp_resize_settled_at=spacewarp_generated;}
        for(UINT eye=0;eye<2;++eye)
            if(rendered_camera_frame_[eye]!=alternate_frame || stale_depth_frame_[eye]!=alternate_frame || !stale_depth_[eye]) return skip("no camera or depth");
        try {
            if(!sw_pass_) {Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);sw_pass_=std::make_unique<SpacewarpPass>(device.Get());}
            // display: this real frame's slot; target: the next one. source: the time this image's head and hands were predicted for (the
            // locate horizon can put it past `display`); the head and grip changes run from there to the target.
            // The head and hands of the generated frame are predicted one slot after the real image's own prediction (target_time), the
            // way every real image is predicted ahead of its slot (the locate horizon): measured 2026-11-19 in the sim, a target at
            // `display + period` came before the image's own head time and the generated frame turned back between two real frames.
            const XrTime period=pacer_.base>0?pacer_.base:frame_.predictedDisplayPeriod;
            const bool variable=(pacer_.variable || (sl_mode_ && (slot_replace || slot_retarget))) && !spacewarp_truth && spacewarp_retarget;   // reserved slots: generated frames on the same display-time lines as the re-placed real ones
            const XrTime display=frame_.predictedDisplayTime,slot_time=retarget?display:display+slot_j*period;
            const XrTime source_time=rendered_display_times_[0]>0?rendered_display_times_[0]:display,target_time=variable?slot_time:source_time+slot_j*period;
            if(!(display>0) || !(period>0)) return skip("display times");
            // the head and both grips at the source and the target time, located now (one consistent pair each)
            std::array<std::array<XrView,2>,2> at{};
            for(int k=0;k<2;++k) {
                XrViewLocateInfo locate{XR_TYPE_VIEW_LOCATE_INFO};locate.viewConfigurationType=XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                locate.displayTime=k?target_time:source_time;locate.space=local_;
                XrViewState located{XR_TYPE_VIEW_STATE};for(auto& v:at[k]) {v={};v.type=XR_TYPE_VIEW;}uint32_t count{};
                if(XR_FAILED(xrLocateViews(session_,&locate,&located,2,&count,at[k].data())) || count!=2 ||
                   (located.viewStateFlags&(XR_VIEW_STATE_ORIENTATION_VALID_BIT|XR_VIEW_STATE_POSITION_VALID_BIT))!=(XR_VIEW_STATE_ORIENTATION_VALID_BIT|XR_VIEW_STATE_POSITION_VALID_BIT))
                    return skip("views not located");
            }
            bool pose_ok=true,need=true;  // variable rate: the next slot gets a generated frame
            std::array<SwRigid,2> grip_step{};SwRigid sw_head_step0{};  // v1432: eye 0's head step (head-anchored layers)
            std::array<std::array<XrPosef,2>,2> grip_at{};unsigned grip_at_bits=0;   // 2026-11-29: the trace's tracked grips (source, target time)
            for(unsigned side=0;side<2;++side) {
                std::array<XrSpaceLocation,2> g{};bool ok=hand_spaces_[0][side]!=XR_NULL_HANDLE;
                for(int k=0;k<2 && ok;++k) {
                    g[k]={XR_TYPE_SPACE_LOCATION};
                    ok=XR_SUCCEEDED(xrLocateSpace(hand_spaces_[0][side],local_,k?target_time:source_time,&g[k])) &&
                       (g[k].locationFlags&(XR_SPACE_LOCATION_ORIENTATION_VALID_BIT|XR_SPACE_LOCATION_POSITION_VALID_BIT))==(XR_SPACE_LOCATION_ORIENTATION_VALID_BIT|XR_SPACE_LOCATION_POSITION_VALID_BIT);
                }
                if(ok) {grip_step[side]=sw_from_pose(g[1].pose)*sw_from_pose(g[0].pose).inverse();grip_at[side]={g[0].pose,g[1].pose};grip_at_bits|=1u<<side;}  // an untracked grip holds still
            }
            // v1460: the torso's step from the image's time to the slot's (local space), the way each hand gets its grip's: the full-body
            // solver's torso anchor for the tracked centre eye at both times (spacewarp_math.hpp spacewarp_torso_anchor; the two eyes' midpoint,
            // eye 0's orientation). Over 0.3 m in one slot (tracking lost, a recentre): none.
            std::array<double,3> torso_local{};bool torso_ok=false;
            {
                std::array<SwRigid,2> centre{};
                for(int k=0;k<2;++k) {centre[k]=sw_from_pose(at[k][0].pose);const auto r=sw_from_pose(at[k][1].pose);for(int i=0;i<3;++i) centre[k].t[i]=(centre[k].t[i]+r.t[i])/2;}
                torso_local=spacewarp_torso_step(centre[0],centre[1],spacewarp_body_back,spacewarp_image_body.valid?spacewarp_image_body.scale:1.);
                const double n=std::sqrt(torso_local[0]*torso_local[0]+torso_local[1]*torso_local[1]+torso_local[2]*torso_local[2]);
                torso_ok=std::isfinite(n) && n<.3;if(!torso_ok) torso_local={};
                if(spacewarp_body2) spacewarp_torso_step_mm=torso_ok?n*1000:0;
            }
            std::array<SwRigid,2> play{};
            for(UINT eye=0;eye<2;++eye) {
                const auto& cam=rendered_cameras_[eye].pose;
                const SwRigid S=sw_from_world_camera({cam.position.x,cam.position.y,cam.position.z},
                    {{{cam.basis[0].x,cam.basis[0].y,cam.basis[0].z},{cam.basis[1].x,cam.basis[1].y,cam.basis[1].z},{cam.basis[2].x,cam.basis[2].y,cam.basis[2].z}}});
                play[eye]=S*sw_from_pose(rendered_views_[eye].pose).inverse();
            }
            {const auto d=play[0]*play[1].inverse();spacewarp_play_mismatch_mm=d.step()*1000;}  // one play space for both eyes, if the pairing holds
            XrSwapchain pool_held=XR_NULL_HANDLE;uint32_t pool_index=0;   // a pool chain holds both eyes: acquired once, released after the second eye
            struct PoolRelease {GameXr* x;XrSwapchain& c;~PoolRelease() {if(c) {XrSwapchainImageReleaseInfo r{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};x->xrReleaseSwapchainImage(c,&r);c=XR_NULL_HANDLE;}}} pool_release{this,pool_held};
            for(UINT eye=0;eye<2;++eye) {
                const auto& cam=rendered_cameras_[eye];const auto& view=rendered_views_[eye];
                const SwRigid S=sw_from_world_camera({cam.pose.position.x,cam.pose.position.y,cam.pose.position.z},
                    {{{cam.pose.basis[0].x,cam.pose.basis[0].y,cam.pose.basis[0].z},{cam.pose.basis[1].x,cam.pose.basis[1].y,cam.pose.basis[1].z},
                      {cam.pose.basis[2].x,cam.pose.basis[2].y,cam.pose.basis[2].z}}});
                const SwRigid V=sw_from_pose(view.pose);const SwRigid& O=play[eye];
                // the play space's step since this eye's last real frame, scaled by slots: the target is one slot after this frame, the last
                // real frame was (display - last display) before it (two slots at half rate: half the step). A cut (teleport, snap turn,
                // load) is not extrapolated.
                SwRigid locomotion;
                // velocity over the last three real frames (the game's own steps are uneven: 2026-11-19 sim, half of the last step alone
                // came to 0.33-0.91 of the next one)
                auto& hist=sw_play_[eye];
                if(!(hist[0].valid && hist[0].frame+1==alternate_frame)) for(auto& h:hist) h={};  // a gap: start over
                // every single step is checked for a cut (teleport, snap turn, load): one in the window resets it
                const SwPlay* old=nullptr;SwRigid newer=O;bool cut=false;
                for(unsigned k=0;k<3 && hist[k].valid && hist[k].frame+1+k==alternate_frame;++k) {
                    const auto step=newer*hist[k].O.inverse();
                    // v1575 (user, v1574: smooth turn "still not as smooth as head turn"): the jump is measured at the camera, not at the world
                    // origin; before, a smooth-turn step far from the map origin (3 degrees at 30 m = 1.6 m) was a cut on nearly every frame, so
                    // generated frames got no locomotion or turn at all (the turn shown at the real frame rate).
                    if(step.step_at(S.t)>=.5 || step.angle()>=25*3.14159265358979/180) {cut=true;spacewarp_cut_m=step.step_at(S.t);spacewarp_cut_deg=step.angle()*180/3.14159265358979;break;}
                    newer=hist[k].O;old=&hist[k];
                }
                if(cut) {++spacewarp_cuts;for(auto& h:hist) h={};old=nullptr;}
                /* G: the free-running game's display step is uneven (1-3 periods), so a generated slot takes its place in the
                   forecast gap (slot j of N) of the newest real step, not a share of the previous display span. */
                const bool free_share=pr_free_run_() && extra>0 && pr_gen_slots_>0;
                const bool newest_ok=hist[0].valid && hist[0].frame+1==alternate_frame;
                /* One slot short of the exact N-way split: the next real's own step can be a tick shorter than the last one, and
                   the generated world must stay behind it (a real frame that steps back is a stall). */
                const double free_part=free_share?std::clamp(static_cast<double>(slot_j)/(pr_gen_slots_+1),0.,1.):0.;
                if(free_share && newest_ok) locomotion=(O*hist[0].O.inverse()).power_at(free_part,S.t);
                else if(old && display>old->time)
                    locomotion=(O*old->O.inverse()).power_at(std::clamp(static_cast<double>(slot_time-display)/static_cast<double>(display-old->time),0.,1.),S.t);
                // 2026-11-29 (truth runs, DOTO sim t1: starting to walk, generated frames moved the world 0-7 px where the real frame moved
                // 8-21 px for three slots): the three-frame average lags a start or a stop. When the newest step's rate differs from the
                // average's by more than 30 % (or the average is still), the newest step is extrapolated instead (build/spacewarp-loco-average: off)
                if(spacewarp_loco_newest && !free_share && old && old!=&hist[0] && hist[0].valid && hist[0].frame+1==alternate_frame && display>hist[0].time && display>old->time) {
                    const double dt0=static_cast<double>(display-hist[0].time),dta=static_cast<double>(display-old->time);
                    const SwRigid s0=O*hist[0].O.inverse(),sa=O*old->O.inverse();
                    const double v0=s0.step_at(S.t)/dt0,va=sa.step_at(S.t)/dta,w0=s0.angle()/dt0,wa=sa.angle()/dta;
                    if(std::abs(v0-va)>.3*std::max(va,1e-9) || std::abs(w0-wa)>.3*std::max(wa,1e-9)) {
                        locomotion=s0.power_at(std::clamp(static_cast<double>(slot_time-display)/dt0,0.,1.),S.t);++spacewarp_loco_newest_n;}
                }
                // 2026-11-29 (game clock, game_clock.hpp; truth runs, DOTO: walking straight at a steady speed the play space stepped 3.6 / 6 / 9 cm
                // a frame, and every step-based guess put the world up to 14 px off): the world advances by whole game ticks, so its speed per GAME
                // second is steady where its step per frame is not. Speed = the newest step that holds game time (a frame without a tick shows
                // the same world); the target = the game time the slot's display stands for (the smooth timeline), or in truth mode the whole
                // ticks the next real frame takes (that frame is the truth). build/spacewarp-loco-steps: the steps above.
                const SwRigid loco_steps=locomotion;SwRigid loco_clock;bool clock_ok=false;double game_ahead=0,game_span=0;
                const bool whole_ticks=spacewarp_loco_target==2 || (spacewarp_loco_target==0 && spacewarp_truth);
                if(cam.clock.valid && !cut)
                    for(unsigned k=0;k<3 && hist[k].valid && hist[k].frame+1+k==alternate_frame && hist[k].clock.valid;++k) {
                        const double dg=cam.clock.game-hist[k].clock.game;
                        if(dg<-1e-6) break;   // the clock went back (a load)
                        if(dg>.5/120) {if(dg<.2) {game_span=dg;loco_clock=O*hist[k].O.inverse();clock_ok=true;}break;}
                    }
                if(eye==0 && !side_pass) {   // the display-time line, once a real frame (both eyes share the frame's display and game times)
                    if(cam.clock.valid && !cut) {
                        const double y=static_cast<double>(display)*1e-9-cam.clock.global;
                        if(!sw_lat_ok_ || std::abs(y-sw_lat_mean_)>.02) sw_lat_mean_=y; else sw_lat_mean_+=(y-sw_lat_mean_)/8;
                        sw_lat_ok_=true;sw_lat_off_=std::clamp(y-sw_lat_mean_,-.004,.004);
                    } else {sw_lat_ok_=false;sw_lat_off_=0;}
                }
                // v1547 / DOTO v145852 (user, headset v1546 and v145851: "the image trembles strongly, as if rendered with small offsets very fast,
                // almost always, especially when moving; it appeared in this version; spacewarp must work at 36-45 Hz, not be tuned for 120 Hz";
                // Fable 5.2): the v1546 target put the generated frame on the display-time line while the real frames stay where the game drew them
                // (whole ticks, the frame's own sampling time), so every real frame's offset from that line came back as an alternating 45 Hz offset.
                // Production now rides with its own real frame: the clock's speed per game second times the display lead (no tick or latency
                // terms; the same at 36 and 45 Hz). build/spacewarp-loco-smooth = the v1546 line, -ticks = the truth target.
                const bool ride=!whole_ticks && spacewarp_loco_target==0;
                if(clock_ok) {game_ahead=ride?static_cast<double>(slot_time-display)*1e-9:game_clock_ahead(cam.clock,static_cast<double>(slot_time-display)*1e-9,whole_ticks,spacewarp_loco_target==3?0.:sw_lat_off_);
                    // 2026-11-29 (trace d2-pc2: at the Present that generates, D2's clock already held the NEXT frame's game time in 6625 of 6625
                    // frames; DOTO's never did): in truth mode that next frame is the truth, so its game time replaces the whole-tick guess
                    if(whole_ticks && spacewarp_clock_now.valid && spacewarp_clock_now.game>cam.clock.game+1e-6 && spacewarp_clock_now.game-cam.clock.game<.11)
                        {game_ahead=spacewarp_clock_now.game-cam.clock.game;++spacewarp_clock_ahead_n;}
loco_clock=loco_clock.power_at(std::clamp(game_ahead/game_span,0.,2.),S.t);}
                // 2026-11-30 v1573 (user, v1572 headset: smooth turn "still jagged, should be smooth at 90 Hz"): since v1571 the stick turn
                // advances by REAL time (native_turning.hpp turn_seconds), so its share of a generated slot is the display lead over this eye's
                // newest real step, not game_ahead / game_span (16.7 or 25 ms of game time per 22.2 ms frame put the in-between yaw 0.67-1.33 of
                // the way: a 45 Hz wobble). The play-space step is split at the camera (the turn's pivot to within the body offset): its rotation
                // from the newest step x the display share, the rest (walking) stays on the game clock. build/turn-game-time: both as before.
                if(clock_ok && spacewarp_turn_display && hist[0].valid && hist[0].frame+1==alternate_frame && display>hist[0].time) {
                    const SwRigid s0=O*hist[0].O.inverse();
                    const double a=free_share?free_part:std::clamp(static_cast<double>(slot_time-display)/static_cast<double>(display-hist[0].time),0.,1.);
                    loco_clock=sw_turn_split(loco_clock,s0.power_at(a,S.t),S.t);++spacewarp_turn_display_n;
                }
                bool line_used=false;
                if(variable && cam.clock.valid && !cut && hist[0].valid && hist[0].frame+1==alternate_frame && hist[0].clock.valid) {
                    const double lead=static_cast<double>(slot_time-display)*1e-9;
                    const auto share=[](double s,double span) {return span>1e-4?std::clamp(s/span,-2.,2.):0.;};
                    const SwPlay* walk=&hist[0];for(unsigned k=1;k<3 && hist[k].valid && hist[k].frame+1+k==alternate_frame && hist[k].clock.valid;++k) walk=&hist[k];
                    const SwRigid s0=O*hist[0].O.inverse(),sw=O*walk->O.inverse();
                    locomotion=sw_turn_split(sw.power_at(share(lead+sw_walk_line_.off,cam.clock.game-walk->clock.game),S.t),
                                             s0.power_at(share(lead+sw_turn_line_.off,cam.clock.global-hist[0].clock.global),S.t),S.t);
                    line_used=true;
                    if(eye==0) ++spacewarp_line_frames;
                }
                // Is the recorded clock the one of the image's own frame (the engine renders a frame behind)? In a steady turn the yaw step over
                // the same interval's clock step is constant, over the next interval's it is not (status variable.clock_err: [same, next], 0..1).
                if(!side_pass && eye==0 && hist[0].valid && hist[0].frame+1==alternate_frame && hist[0].clock.valid && cam.clock.valid) {
                    const double yaw=(O*hist[0].O.inverse()).angle(),dg=cam.clock.global-hist[0].clock.global;
                    if(sw_clock_prev_yaw_>.005 && sw_clock_prev_dg_>1e-4 && dg>1e-4) {
                        const double r[2]{sw_clock_prev_yaw_/sw_clock_prev_dg_,sw_clock_prev_yaw_/dg};
                        for(int i=0;i<2;++i) {if(sw_clock_rate_[i]>0) {sw_clock_err_[i]+=std::min(1.,std::abs(r[i]/sw_clock_rate_[i]-1));++sw_clock_n_[i];}
                            sw_clock_rate_[i]=sw_clock_rate_[i]>0?sw_clock_rate_[i]+(r[i]-sw_clock_rate_[i])/16:r[i];}
                    } else sw_clock_rate_={};
                    sw_clock_prev_yaw_=yaw;sw_clock_prev_dg_=dg;
                }
                const bool clock_used=clock_ok && spacewarp_loco_clock && !line_used && !free_share;
                if(clock_used) {locomotion=loco_clock;++spacewarp_loco_clock_n;spacewarp_loco_ahead_ms=game_ahead*1000;spacewarp_loco_span_ms=game_span*1000;spacewarp_loco_ticks=cam.clock.ticks;}
                if(eye==0) {
                    if(retarget) sw_real_shown_=locomotion*O;
                    else if(extra>0) sw_extra_shown_[static_cast<std::size_t>(extra)]=locomotion*O;
                    else {if(observe_shown) observe_shown(display,sw_retargeted_?sw_real_shown_:O,false);sw_shown_=locomotion*O;}
                }
                for(unsigned k=3;k>0;--k) hist[k]=hist[k-1];
                hist[0]={true,O,display,alternate_frame,cam.clock};
                // v1426 movers: the share of the motion texture's span (this eye's previous real frame to this one) that reaches the target slot
                const double mover_share=free_share?free_part:(hist[1].valid && hist[1].frame+1==alternate_frame && display>hist[1].time?
                    std::clamp(static_cast<double>(slot_time-display)/static_cast<double>(display-hist[1].time),0.,1.):0.);
                // 2026-11-29 (game clock): what the game moves (NPCs and props by their motion vectors, the drawn legs) moved over the previous
                // real frame's GAME time; the tracked head and hands keep the display-time share
                const double world_span=clock_used && mover_share>0 && hist[1].clock.valid?cam.clock.game-hist[1].clock.game:0.;
                const double world_share=world_span>.5/120?std::clamp(game_ahead/world_span,0.,2.):mover_share;
                const SwRigid head=sw_from_pose(at[1][eye].pose)*sw_from_pose(at[0][eye].pose).inverse();
                if(eye==0) sw_head_step0=head;
                // v1534 (user: "spacewarp creates a lot of artifacts around the hand, and weapons render with a lot of artifacts"; Fable 5.2): a hand
                // drawn off its controller (the weapon grip's steadying filter, the gun's recoil kick, the clamp: drawn_bits) moved in generated frames by
                // the CONTROLLER's step: the tremor the filter took out of the real frames came back every other frame (a 45 Hz shimmer growing
                // with the blade or barrel). Such a hand now takes its drawn grip's own step since this eye's previous real frame (play space),
                // scaled to the slot as the movers are; with no previous real frame, after a cut or past 15 cm / 34 degrees: the controller's.
                // 2026-11-29: hand_step_other = the controller's located step for every hand (the truth A/B `spacewarp alt ctrl`; the sim flags every
                // hand drawn off its controller, drawn_bits 3, so the drawn_all switch alone compared a choice with itself)
                std::array<SwRigid,2> hand_step=grip_step;
                std::array<bool,2> off_steady{true,true};   // v1549: the drawn hand's offset from its controller held since the last real frame
                for(unsigned side=0;side<2;++side) {
                    auto& st=sw_hand_off_[eye][side];
                    if(!((cam.hand_bits>>side&1u) && (grip_at_bits>>side&1u))) {st={};continue;}
                    const auto& g=cam.hands[side];
                    const SwRigid off=sw_from_pose(grip_at[side][0]).inverse()*(O.inverse()*sw_from_world_camera({g.position.x,g.position.y,g.position.z},
                        {{{g.basis[0].x,g.basis[0].y,g.basis[0].z},{g.basis[1].x,g.basis[1].y,g.basis[1].z},{g.basis[2].x,g.basis[2].y,g.basis[2].z}}}));
                    if(st.valid && st.frame+1==alternate_frame) {const SwRigid d=off*st.off.inverse();off_steady[side]=d.step()<spacewarp_offset_steady_m && d.angle()<.035;}
                    st={true,off,alternate_frame};
                }
                if(spacewarp_drawn_step && mover_share>0) {
                    const auto& pr=sw_prev_[eye];
                    if(pr.valid && pr.frame+1==alternate_frame) for(unsigned side=0;side<2;++side) {
                        if(!(((spacewarp_drawn_all?cam.hand_bits:cam.drawn_bits)&cam.hand_bits&pr.hand_bits)>>side&1u)) continue;   // 2026-11-29: drawn_all
                        // v1551 (user, DOTO headset v145855: "with empty hands it looks good now; as soon as I take a weapon - anything in the hand,
                        // the sword too - it starts trembling, quite strongly"): v1550 had moved only the empty hands back to the controller step; a
                        // weapon hand (its steadying filter: drawn_bits, its body) still took its drawn step. Now the drawn step is kept only where it
                        // is geometric and smooth: a hand the reach clamp holds (it rides the shoulder), offset steady. build/spacewarp-drawn-filtered:
                        // v1550 (weapon / filtered hands by their drawn step)
                        if(!spacewarp_drawn_filtered && !(cam.reach_over[side]>.01f)) continue;
                        if(!off_steady[side] && !(spacewarp_drawn_filtered && spacewarp_weapon[side].valid) && !(cam.reach_over[side]>.01f)) {if(eye==0) ++spacewarp_offset_gated[side];continue;}   // v1549
                        const auto& g=cam.hands[side];
                        const SwRigid now=sw_from_world_camera({g.position.x,g.position.y,g.position.z},
                            {{{g.basis[0].x,g.basis[0].y,g.basis[0].z},{g.basis[1].x,g.basis[1].y,g.basis[1].z},{g.basis[2].x,g.basis[2].y,g.basis[2].z}}});
                        const SwRigid d=(O.inverse()*now)*(pr.O.inverse()*pr.grips[side]).inverse();   // local: the drawn grip since the last real frame
                        if(d.step()<.15 && d.angle()<.6) {hand_step[side]=d.power(mover_share);++spacewarp_drawn_steps[side];}
                    }
                }
                // v1552 (user: "the trembling and artifacts are almost always caused by collision"): a hand a collision holds off its controller
                // (WarpCamera::drawn_bits 4<<side) stays in the generated frame where its real frame drew it. The controller's step pushed it into the
                // wall / body / object and the next real frame put it back: a 45 Hz oscillation at every contact. build/spacewarp-contact-moves = off
                if(!spacewarp_contact_moves) for(unsigned side=0;side<2;++side) if((cam.drawn_bits>>(2+side)&1u) && (cam.hand_bits>>side&1u)) {
                    hand_step[side]=SwRigid{};if(eye==0) ++spacewarp_contact_holds[side];}
                if(retarget && eye==0) {   // nothing anyone would see: the image goes out as drawn
                    double hand=0;for(const auto& g:grip_step) hand=std::max(hand,g.step());
                    const double pixel=std::max(1e-4,static_cast<double>(view.fov.angleRight-view.fov.angleLeft)/std::max(1u,width_));
                    if(locomotion.angle()<1.5*pixel && locomotion.step_at(S.t)<.002 && head.step()<.002 && head.angle()<.004 && hand<.004) return;
                }
                if(eye==0 && !side_pass) learn_hand_steps_(cam,O,grip_step,display,period);   // 2026-11-29: the online hand-step blend (once a real frame)
                const auto hand_step_drawn=hand_step;   // v1536 production (the paired alt `spacewarp alt drawn`)
                if(spacewarp_hand_blend) for(unsigned side=0;side<2;++side) {
                    // the controller's weight: A (A^-1 B)^w from the drawn step A to the controller's B. 2026-11-29 (paired truth A/B, v1545: in the
                    // crouched D2 sims the reach clamp held both hands 9-12 cm short of their controllers on 98 % of frames and the drawn step alone
                    // won, sweeps 19/3, reaches 12/0; standing, the blend won the hip sweeps): a hand the clamp holds rides the shoulder, so the
                    // controller's share fades out from 1 to 3 cm of clamp
                    const double w=sw_hand_learn_[side].w*(1-std::clamp((static_cast<double>(cam.reach_over[side])-.01)/.02,0.,1.));
                    // v1547 (user, headset v1546/v145851: "unacceptable artifacts around the weapon when I swing it"; paired truth d2-draw1, sword
                    // swing: the drawn step alone 2/0 better, hands layer 10.5 % -> 5.9 %): a hand holding a weapon body is drawn through the weapon
                    // grip's steadying filter, so the controller's share brings back the motion the filter took out (v1534); only an empty hand
                    // blends. build/spacewarp-weapon-blend: every hand, as v1546.
                    if(spacewarp_weapon[side].valid && !spacewarp_weapon_blend) continue;
                    if(sw_hand_learn_[side].have && w>1e-3) hand_step[side]=hand_step[side]*(hand_step[side].inverse()*grip_step[side]).power(std::min(w,1.));
                }
                const auto motion=spacewarp_eye_motion(S,V,locomotion,head,hand_step);
                // v1551: the paired alt `drawn`/`ctrl` = every hand by its controller's located step (production: drawn steps for weapon / filtered hands)
                const auto motion_other=(spacewarp_truth_alt&32u)?spacewarp_eye_motion(S,V,locomotion,head,grip_step):motion;(void)hand_step_drawn;
                if(spacewarp_trace && !side_pass && eye==0 && sw_trace_rows_<200000 && !afw_capture_dir.empty()) try {   // 2026-11-29: one row a real frame
                    auto& o=sw_trace_;
                    if(!sw_trace_rows_) {o<<"frame,display_ns,slot_ns,source_ns,game,global,ticks,clock_ok,O_t0,O_t1,O_t2";for(int i=0;i<9;++i) o<<",O_r"<<i;
                        o<<",V_t0,V_t1,V_t2,steps_t0,steps_t1,steps_t2,steps_ang,clock_t0,clock_t1,clock_t2,clock_ang,clock_used,ahead_ms,span_ms,cut,world_share,mover_share";
                        o<<",lat_off_ms,now_game,now_global,now_ticks,now_ok,root_ok,root0,root1,root2,hw0,hw1,ro0,ro1";
                        for(int s=0;s<2;++s) {o<<",hb"<<s<<",drawn"<<s<<"_0,drawn"<<s<<"_1,drawn"<<s<<"_2,ctrl"<<s<<"_0,ctrl"<<s<<"_1,ctrl"<<s<<"_2,ctrlt"<<s<<"_0,ctrlt"<<s<<"_1,ctrlt"<<s<<"_2";
                            o<<",step"<<s<<"_0,step"<<s<<"_1,step"<<s<<"_2,eb"<<s<<",elbow"<<s<<"_0,elbow"<<s<<"_1,elbow"<<s<<"_2";}
                        o<<",head_rx,head_ry,head_rz,head_tx,head_ty,head_tz,vq0,vq1,vq2,vq3,anc_raw_z,anc_smooth_z,anc_lift,cam_f0,cam_f1,cam_f2,src_minus_disp_ms,slot_minus_disp_ms";   // v1554 diagnostics
                        o<<"\n";}
                    const auto v3=[&](const std::array<double,3>& a) {o<<","<<a[0]<<","<<a[1]<<","<<a[2];};
                    o<<std::setprecision(12)<<alternate_frame<<","<<display<<","<<slot_time<<","<<source_time<<","<<cam.clock.game<<","<<cam.clock.global<<","<<cam.clock.ticks<<","<<(cam.clock.valid?1:0);
                    v3(O.t);for(int i=0;i<9;++i) o<<","<<O.r[i];v3(V.t);v3(loco_steps.t);o<<","<<loco_steps.angle();v3(loco_clock.t);o<<","<<loco_clock.angle();
                    o<<","<<(clock_used?1:0)<<","<<game_ahead*1000<<","<<game_span*1000<<","<<(cut?1:0)<<","<<world_share<<","<<mover_share;
                    o<<","<<sw_lat_off_*1000<<","<<spacewarp_clock_now.game<<","<<spacewarp_clock_now.global<<","<<spacewarp_clock_now.ticks<<","<<(spacewarp_clock_now.valid?1:0);
                    {const auto r=spacewarp_root_now.value_or(Vec3{});o<<","<<(spacewarp_root_now?1:0)<<","<<r.x<<","<<r.y<<","<<r.z;}
                    o<<","<<sw_hand_learn_[0].w<<","<<sw_hand_learn_[1].w<<","<<cam.reach_over[0]<<","<<cam.reach_over[1];   // ro: the reach clamp (2026-11-29)
                    const auto Oi=O.inverse();
                    for(unsigned s=0;s<2;++s) {
                        const auto& g=cam.hands[s];
                        const SwRigid gw=sw_from_world_camera({g.position.x,g.position.y,g.position.z},{{{g.basis[0].x,g.basis[0].y,g.basis[0].z},{g.basis[1].x,g.basis[1].y,g.basis[1].z},{g.basis[2].x,g.basis[2].y,g.basis[2].z}}});
                        o<<","<<((cam.hand_bits>>s&1u)|((grip_at_bits>>s&1u)<<1));v3((Oi*gw).t);
                        v3({grip_at[s][0].position.x,grip_at[s][0].position.y,grip_at[s][0].position.z});v3({grip_at[s][1].position.x,grip_at[s][1].position.y,grip_at[s][1].position.z});
                        v3(hand_step[s].t);o<<","<<(cam.elbow_bits>>s&1u);v3(Oi.apply({cam.elbows[s].x,cam.elbows[s].y,cam.elbows[s].z}));
                    }
                    {   // v1554 diagnostics: the generated frame's head step (rotation vector rad, translation m, local), the real view's orientation, the
                        // camera anchor's raw / smoothed z and crouch lift (game units), the game camera's forward (world), source/slot minus display (ms)
                        const auto& r=head.r;const double c=std::clamp((r[0]+r[4]+r[8]-1)/2,-1.,1.),a=std::acos(c),sn=std::sin(a);
                        const double k=sn>1e-9?a/(2*sn):.5;
                        v3({(r[7]-r[5])*k,(r[2]-r[6])*k,(r[3]-r[1])*k});v3(head.t);
                        const auto& vq=view.pose.orientation;o<<","<<vq.x<<","<<vq.y<<","<<vq.z<<","<<vq.w;
                        o<<","<<spacewarp_anchor_dbg[0]<<","<<spacewarp_anchor_dbg[1]<<","<<spacewarp_anchor_dbg[2];
                        const auto& cb=cam.pose.basis[0];o<<","<<cb.x<<","<<cb.y<<","<<cb.z;
                        o<<","<<(static_cast<double>(source_time)-static_cast<double>(display))*1e-6<<","<<(static_cast<double>(slot_time)-static_cast<double>(display))*1e-6;
                    }
                    o<<"\n";
                    if(++sw_trace_rows_%256==0) {
                        std::thread([text=o.str(),path=afw_capture_dir+L"\\sw-trace.csv"] {static std::mutex m;std::lock_guard<std::mutex> l(m);try {std::ofstream(path,std::ios::app)<<text;} catch(...) {}}).detach();
                        o.str({});o.clear();
                    }
                } catch(...) {}
                SpacewarpParams p{};
                const auto tans=[](const XrFovf& f) {return std::array<double,4>{std::tan(f.angleLeft),std::tan(f.angleRight),std::tan(f.angleUp),std::tan(f.angleDown)};};
                // The submitted image is the straight view of a canted render (v808: the same eye position, the cant turned back off, the
                // runtime's FOV) while depth, the game camera S and V are the canted render's: the image's own camera is the layer's pose
                // Vimg. The output is Vimg moved by the head and the play space, L V^-1 dV Vimg in source coordinates, and colour is read
                // through Vimg (the pass's colour camera). Uncanted, Vimg == V and this is the v1416 frame.
                const SwRigid Vimg=sw_from_pose(sw_layer_pose_[eye]);const XrFovf image_fov=sw_layer_fov_[eye];
                const SwRigid output_camera=motion.rest*(V.inverse()*head*Vimg),image_in_source=V.inverse()*Vimg;
                p.source_tan=tans(view.fov);p.target_tan=tans(image_fov);p.m10=cam.m10;p.m11=cam.m11;p.m=output_camera.r;p.c=output_camera.t;
                p.depth_jitter={spacewarp_depth_jitter*stale_depth_jitter_[eye][0],spacewarp_depth_jitter*stale_depth_jitter_[eye][1]};   // 2026-11-29 (B3)
                p.edge_gather=spacewarp_edge_gather;   // 2026-11-29 (plan 3.4)
                p.carry_fix=spacewarp_carry_fix;p.forearm=spacewarp_forearm;p.arm_segments=spacewarp_arm_segments;
                p.colour_camera=true;p.colour_m=image_in_source.r;p.colour_tan=tans(image_fov);
                const auto Si=S.inverse();
                for(unsigned side=0;side<2;++side) {
                    if(!(cam.hand_bits>>side&1u)) continue;
                    const Vec3 palm=length(cam.palms[side])>1e-6?cam.palms[side]:cam.hands[side].position;
                    const auto pc=Si.apply({palm.x,palm.y,palm.z});
                    p.palm[side]={pc[0],pc[1],pc[2],spacewarp_palm_reach>0?spacewarp_palm_reach:hand_own_radius};p.hand[side]=to_pass(motion.hand[side]);p.hand_on[side]=true;
                }
                // 2026-11-29 arm segments (truth runs: a reaching hand's forearm moved rigidly with the hand): each drawn elbow's own step since
                // this eye's previous real frame (play space), scaled to the slot as the drawn hands are; a hand texel past the wrist blends
                // toward it (spacewarp_pass.hpp ArmDisp). build/spacewarp-no-arm-segments: off.
                if((spacewarp_arm_segments || spacewarp_forearm || (spacewarp_truth_alt&4u)) && mover_share>0) {   // 2026-11-29: the forearms' elbows too
                    const auto& pe=sw_prev_[eye];
                    if(pe.valid && pe.frame+1==alternate_frame) {
                        std::array<SwRigid,2> elbow_step{};unsigned on=0;
                        for(unsigned side=0;side<2;++side) {
                            if(!((cam.elbow_bits&pe.elbow_bits&cam.hand_bits)>>side&1u)) continue;
                            const Vec3 pa=length(cam.palms[side])>1e-6?cam.palms[side]:cam.hands[side].position;
                            const double reach=length(cam.elbows[side]-pa);if(!(reach>.15 && reach<.6)) continue;
                            const auto now_l=O.inverse().apply({cam.elbows[side].x,cam.elbows[side].y,cam.elbows[side].z});
                            const auto was_l=pe.O.inverse().apply({pe.elbows[side].x,pe.elbows[side].y,pe.elbows[side].z});
                            const std::array<double,3> d{(now_l[0]-was_l[0])*mover_share,(now_l[1]-was_l[1])*mover_share,(now_l[2]-was_l[2])*mover_share};
                            if(!(std::sqrt(d[0]*d[0]+d[1]*d[1]+d[2]*d[2])<.15)) continue;
                            elbow_step[side].t=d;on|=1u<<side;
                        }
                        if(on) {
                            const auto em=spacewarp_eye_motion(S,V,locomotion,head,elbow_step);
                            for(unsigned side=0;side<2;++side) if(on>>side&1u) {
                                const auto ec=Si.apply({cam.elbows[side].x,cam.elbows[side].y,cam.elbows[side].z});
                                p.elbow[side]=to_pass(em.hand[side]);p.elbow_at[side]={ec[0],ec[1],ec[2],1};++spacewarp_elbow_eyes[side];
                            }
                        }
                    }
                }
                std::array<bool,2> skel_avail{};   // 2026-11-29: hand ownership by the drawn skeleton (the truth A/B flips it: `spacewarp alt skel`)
                for(unsigned side=0;side<2;++side) if((cam.hand_bits&cam.hand_joint_bits)>>side&1u) {
                    skel_avail[side]=true;p.hand_joints_on[side]=spacewarp_hand_skeleton;
                    for(unsigned j=0;j<16;++j) {const Vec3& x=cam.hand_joints[side][j];p.hand_joint[side][j]=length(x)>1e-6?Si.apply({x.x,x.y,x.z}):std::array<double,3>{};}
                }
                p.rest=to_pass(motion.rest);p.rest_on=true;p.rig_near=.5;  // no rig mask in true stereo: within arm's reach is the rig
                // 2026-11-29 (needs prev_on and carry_on, set below). v1547 (GPU): only while the play space moves; standing, the carried and the
                // still reprojection are the same and the test (two previous-frame lookups per near texel) cannot change a texel
                p.near_scenery=spacewarp_near_scenery && (locomotion.step()>5e-4 || locomotion.angle()>5e-4);
                // v1548 (user, headset v1547: "taking something from the belt, literally everything shakes: the belt itself and everything around the
                // hand"; Fable 5.2): every texel inside the palm core takes the hand's step, a 24 cm bubble of coat and belt items at the hip. Where
                // the drawn skeleton owns the hand's own texels (both drawn hands), the core shrinks to spacewarp_palm_core (6 cm; v1547 sims: equal
                // on draws and swings); without it, 12 cm as before. build/spacewarp-palm-core <cm>
                bool skel_all=true;for(unsigned side=0;side<2;++side) if((cam.hand_bits>>side&1u) && !p.hand_joints_on[side]) skel_all=false;
                p.palm_core=skel_all?spacewarp_palm_core:.12;
                // v1418: the drawn grips (world; the camera convention, only their changes and forward axes are used) and this eye's previous
                // real frame: what a hand holds past its palm's reach (a sword's blade, a gun's barrel) follows the hand when that frame shows it
                // moved with the hand and did not stand still in the world
                std::array<SwRigid,2> grips_now{};
                for(unsigned side=0;side<2;++side) {
                    const auto& g=cam.hands[side];
                    grips_now[side]=sw_from_world_camera({g.position.x,g.position.y,g.position.z},
                        {{{g.basis[0].x,g.basis[0].y,g.basis[0].z},{g.basis[1].x,g.basis[1].y,g.basis[1].z},{g.basis[2].x,g.basis[2].y,g.basis[2].z}}});
                }
                // v1419: each hand's weapon body, from its drawn grip in this render into source camera coordinates, widened by 4 cm (the
                // collision model against the drawn mesh)
                bool weapon_here=false;
                // v1423 (user, headset v1422: "the weapon still artifacts quite strongly while walking"): walking, the drawn weapon trails the
                // grip the camera recorded by the player's step times the render latency; the body widens by three slots' locomotion (<= 10 cm)
                const double walk_step=std::sqrt(motion.rest.t[0]*motion.rest.t[0]+motion.rest.t[1]*motion.rest.t[1]+motion.rest.t[2]*motion.rest.t[2]);
                const double weapon_margin=.04+std::min(.10,3*walk_step);
                for(unsigned side=0;side<2;++side) {
                    const auto& w=spacewarp_weapon[side];
                    if(!w.valid || !(cam.hand_bits>>side&1u)) continue;
                    const auto& g=cam.hands[side];
                    const auto to_source=[&](const std::array<double,3>& l) {
                        const Vec3 x=g.position+g.basis[0]*l[0]+g.basis[1]*l[1]+g.basis[2]*l[2];return Si.apply({x.x,x.y,x.z});};
                    const auto a=to_source(w.a),b=to_source(w.b);
                    p.weapon[side]={a[0],a[1],a[2],b[0],b[1],b[2],w.radius+weapon_margin};weapon_here=true;
                }
                if(weapon_here) ++spacewarp_weapon_eyes;
                const auto& prev=sw_prev_[eye];
                p.crack_reach=spacewarp_crack_reach;p.hand_scenery=spacewarp_hand_scenery;  // v1438
                p.debug_tint_held=spacewarp_tint_held;p.debug_tint_classes=spacewarp_tint_classes;p.soft_edges=spacewarp_soft_edges;p.sharp_resample=spacewarp_sharp;
                // v1432: the player's body, a cylinder on the player model's root (dxgi_probe render_player_root: world, at the feet). Up in
                // source camera coordinates is the game world's up (+z) seen from S: S's rotation transposed times (0, 0, 1) = its third row.
                // v1460 (user: "fix the player's body and legs warp in spacewarp mode, do the same as for the hands"; image_rule): the body as
                // this image drew it (dxgi_probe: FullBodyDriver::image_joints). The cylinder stands on the drawn body's own origin; the torso
                // moves with the tracked head's step to the slot (torso_local, as a hand with its grip's); each leg point with its own step in
                // the play space since the previous image, carried by the locomotion (a planted foot stays in the world). image_rule false
                // (build/spacewarp-legacy-body; the capture A/B `altbody2`): v1445's rule. count: this is the frame submitted (status).
                // 2026-11-29: leg_share - the share of the legs' last step that reaches the slot: the display-time share (paired truth A/B, v1544:
                // the game-time share lost in D2, walk 10/0, turn 4/0, body layer 4.0% -> 0.6% on a walk slot; DOTO the same either way: the drawn
                // legs hang under a pelvis that follows the tracked head every display frame); build/spacewarp-legs-game-time and the truth A/B
                // `alt legshare` take the game-time share
                const auto fill_body=[&](SpacewarpParams& q,bool image_rule,bool count,double leg_share) {
                    const auto& ib=spacewarp_image_body;
                    const bool image=image_rule && ib.valid;
                    const std::optional<Vec3> root=image?std::optional<Vec3>(ib.origin):spacewarp_body_root;
                    if(!spacewarp_body || !root) return;
                    const auto axis=Si.apply({root->x,root->y,root->z});
                    const std::array<double,3> up{S.r[6],S.r[7],S.r[8]};
                    const double eye_height=-(axis[0]*up[0]+axis[1]*up[1]+axis[2]*up[2]);  // the eye (the source origin) above the root
                    if(count) {const std::array<double,3> local_up{V.r[3],V.r[4],V.r[5]};
                        spacewarp_body_up_dot=up[0]*local_up[0]+up[1]*local_up[1]+up[2]*local_up[2];spacewarp_body_eye_height=eye_height;}
                    if(!(eye_height>.4 && eye_height<2.6)) return;
                    // v1460: the image rule's cylinder reaches up to the shoulders (15 cm under the eye; the neck is 11 cm under it): the upper
                    // chest and the shoulders, the nearest and largest part of the torso when looking down, follow the head too (sim class tint
                    // 2026-11-21: above v1432's 30 cm they were the near rig, moved with the play space only)
                    q.body_on=true;q.body_up=up;q.body_axis=axis;q.body_top=eye_height-(image_rule?.15:.3);if(count) ++spacewarp_body_eyes;
                    static constexpr double radius[4]={.12,.09,.08,0};  // the capsule from each point to the next: thigh, shin, foot
                    const auto o=Si.apply({0,0,0});
                    const auto dir=[&](const Vec3& v) {const auto a=Si.apply({v.x,v.y,v.z});return std::array<double,3>{a[0]-o[0],a[1]-o[1],a[2]-o[2]};};
                    const auto height=[&](const std::array<double,3>& a) {return (a[0]-axis[0])*up[0]+(a[1]-axis[1])*up[1]+(a[2]-axis[2])*up[2];};
                    const auto legacy_legs=[&] {   // v1438/v1439 (v1445): the upload legs
                        // v1438: each drawn leg segment and its joints' steps to the target slot (a step over 0.5 m is a cut: no leg rule)
                        if(!spacewarp_leg_rule || !spacewarp_legs.valid) return;
                        if(count) ++spacewarp_leg_valid;  // v1438 status: which test let the rule apply
                        if(!(leg_share>0)) {if(count) ++spacewarp_leg_noshare;return;}
                        bool sane=true;
                        for(unsigned side=0;side<2;++side) for(unsigned j=0;j<4;++j) {
                            const Vec3 s=spacewarp_legs.seg[side][j],n=spacewarp_legs.next[side][j],b=spacewarp_legs.past[side][j];
                            if(!(length(n)<.5) || !(length(b)<.5)) sane=false;
                            const auto a=Si.apply({s.x,s.y,s.z}),dn=dir(n),db=dir(b);
                            q.leg_point[4*side+j]={a[0],a[1],a[2],radius[j]};
                            q.leg_step[4*side+j]={dn[0]*leg_share,dn[1]*leg_share,dn[2]*leg_share};
                            q.leg_past[4*side+j]={db[0],db[1],db[2]};
                        }
                        if(count) {const Vec3 h=spacewarp_legs.seg[0][0];spacewarp_leg_hip={h.x,h.y,h.z};spacewarp_leg_step_m=length(spacewarp_legs.past[0][0]);
                            if(spacewarp_body_root) spacewarp_leg_root={spacewarp_body_root->x,spacewarp_body_root->y,spacewarp_body_root->z};}
                        if(sane) {q.legs_on=true;if(count) {++spacewarp_leg_eyes;if(spacewarp_legs.interpolated) ++spacewarp_leg_interpolated;}
                            // v1439 (sim class tint: a half-disc of floor beside the foot on a slope rose past the cylinder's 6 cm floor and slid
                            // with the player): the leg capsules hold the legs from hip to toe, so the cylinder keeps only the coat and torso
                            q.body_floor=.25;}
                        else if(count) ++spacewarp_leg_insane;
                    };
                    if(!image_rule) {legacy_legs();return;}
                    // v1460: the previous real frame's play space (this eye's history, shifted above: [1] is the previous real frame)
                    const bool prev_play=hist[1].valid && hist[1].frame+1==alternate_frame && display>hist[1].time;
                    const SwRigid carry=prev_play?O*hist[1].O.inverse():SwRigid{};  // a point fixed in the play space: previous -> now (world)
                    const bool history=image && ib.prev_valid && prev_play;
                    if(torso_ok) {   // the torso with the head (local -> source camera axes: V's rotation transposed)
                        const SwRigid Vi=V.inverse();
                        q.torso_on=true;
                        for(int i=0;i<3;++i) q.torso_step[i]=Vi.r[i*3]*torso_local[0]+Vi.r[i*3+1]*torso_local[1]+Vi.r[i*3+2]*torso_local[2];
                        if(image) {   // the lean share: how far the pelvis followed the neck in the play space over the last real frame
                            const auto pelvis=Si.apply({ib.pelvis.x,ib.pelvis.y,ib.pelvis.z}),neck=Si.apply({ib.neck.x,ib.neck.y,ib.neck.z});
                            q.torso_pelvis_h=height(pelvis);q.torso_neck_h=height(neck);q.torso_rho=1;
                            if(history) {
                                const auto step=[&](const Vec3& now,const Vec3& before) {
                                    const auto c=carry.apply({before.x,before.y,before.z});return std::array<double,3>{now.x-c[0],now.y-c[1],now.z-c[2]};};
                                const auto dp=step(ib.pelvis,ib.prev_pelvis),dn=step(ib.neck,ib.prev_neck);
                                const double nn=dn[0]*dn[0]+dn[1]*dn[1]+dn[2]*dn[2];
                                if(nn>.003*.003) q.torso_rho=std::clamp((dp[0]*dn[0]+dp[1]*dn[1]+dp[2]*dn[2])/nn,0.,1.);
                            }
                            if(count) spacewarp_torso_rho=q.torso_rho;
                            if(history) {  // the torso's own scenery test: its pelvis's and neck's world steps since the previous image
                                q.torso_past_on=true;q.torso_past_pelvis=dir(ib.pelvis-ib.prev_pelvis);q.torso_past_neck=dir(ib.neck-ib.prev_neck);
                            }
                        }
                        if(count) ++spacewarp_torso_eyes;
                    }
                    // without this image's own body (build/legacy-tick-skin draws the tick's upload, or no eye-0 Begin matched): the upload legs
                    if(!image) {legacy_legs();return;}
                    if(!spacewarp_leg_rule || !history) return;
                    if(count) ++spacewarp_leg_valid;
                    if(!(leg_share>0)) {if(count) ++spacewarp_leg_noshare;return;}
                    const double span=world_span>.5/120?world_span:static_cast<double>(display-hist[1].time)*1e-9;  // seconds between the two images (game time)
                    bool sane=span>0;unsigned planted=0;
                    for(unsigned side=0;side<2;++side) for(unsigned j=0;j<4;++j) {
                        const Vec3 x=ib.leg[side][j],xp=ib.prev_leg[side][j];
                        const double moved=length(x-xp);if(!(moved<.5)) sane=false;
                        const auto a=Si.apply({x.x,x.y,x.z}),c=Si.apply(carry.apply({xp.x,xp.y,xp.z})),db=dir(x-xp);
                        const double speed=span>0?moved/span:0;if(speed<.2) ++planted;
                        const auto r=spacewarp_leg_own(a,c,db,leg_share,speed,motion.rest);
                        // the points: hip, knee, under the heel, toe tip (FullBodyDriver foot_line); the shin capsule ends under the heel, a
                        // little behind the ankle, so it is 1 cm wider than v1439's
                        static constexpr double image_radius[4]={.12,.10,.08,0};
                        q.leg_point[4*side+j]={a[0],a[1],a[2],image_radius[j]};q.leg_step[4*side+j]=r;q.leg_past[4*side+j]=db;
                    }
                    if(count) {const Vec3 h=ib.leg[0][0];spacewarp_leg_hip={h.x,h.y,h.z};spacewarp_leg_step_m=length(ib.leg[0][0]-ib.prev_leg[0][0]);
                        spacewarp_leg_root={root->x,root->y,root->z};spacewarp_leg_planted=planted;}
                    if(!sane) {if(count) ++spacewarp_leg_insane;return;}
                    q.legs_on=true;q.legs_local=true;q.legs_floor=.015;q.body_floor=.25;  // the cylinder: the coat and torso (v1439)
                    if(count) {++spacewarp_leg_eyes;++spacewarp_leg_image_eyes;}
                };
                // v1460: the body fields back to their defaults (the capture A/B fills the other rule into a copy)
                const auto clear_body=[](SpacewarpParams& q) {
                    const SpacewarpParams d{};
                    q.body_on=d.body_on;q.body_up=d.body_up;q.body_axis=d.body_axis;q.body_radius=d.body_radius;q.body_floor=d.body_floor;q.body_top=d.body_top;q.body_cap=d.body_cap;
                    q.legs_on=d.legs_on;q.leg_point=d.leg_point;q.leg_step=d.leg_step;q.leg_past=d.leg_past;q.leg_cap=d.leg_cap;q.legs_local=d.legs_local;q.legs_floor=d.legs_floor;
                    q.torso_on=d.torso_on;q.torso_step=d.torso_step;q.torso_rho=d.torso_rho;q.torso_pelvis_h=d.torso_pelvis_h;q.torso_neck_h=d.torso_neck_h;
                    q.torso_past_on=d.torso_past_on;q.torso_past_pelvis=d.torso_past_pelvis;q.torso_past_neck=d.torso_past_neck;
                };
                const double leg_share=spacewarp_legs_game_time?world_share:mover_share,leg_share_other=spacewarp_legs_game_time?mover_share:world_share;
                fill_body(p,spacewarp_body2,true,leg_share);
                if(spacewarp_held_far && prev.valid && prev.frame+1==alternate_frame && sw_prev_srv_[eye]) {
                    p.prev_on=true;p.prev_tan=prev.tan;p.prev_m10=prev.m10;p.prev_m11=prev.m11;
                    const auto Pi=prev.S.inverse();p.prev_world=to_pass(Pi*S);
                    p.prev_rest=to_pass(Pi*prev.O*O.inverse()*S);p.carry_on=true;  // v1423: a point fixed in the play space, carried back
                    for(unsigned side=0;side<2;++side) if((cam.hand_bits&prev.hand_bits)>>side&1u) {
                        p.prev_hand[side]=to_pass(Pi*prev.grips[side]*grips_now[side].inverse()*S);p.prev_hand_on[side]=true;
                        const auto g=Si*grips_now[side];  // the grip in source camera coordinates; its forward axis is minus the third column
                        const double fx=-g.r[2],fy=-g.r[5],fz=-g.r[8];
                        p.grip[side]={fx,fy,fz,fx*g.t[0]+fy*g.t[1]+fz*g.t[2]};
                    }
                    ++spacewarp_held_far_eyes;
                }
                Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);
                Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> depth;
                {D3D11_SHADER_RESOURCE_VIEW_DESC v{};v.Format=DXGI_FORMAT_R32_FLOAT;v.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;v.Texture2D.MipLevels=1;
                 if(FAILED(device->CreateShaderResourceView(stale_depth_[eye].Get(),&v,&depth))) return skip("depth view");}
                SpacewarpInputs in{sw_colour_srv_[eye].Get(),depth.Get(),nullptr,nullptr,stale_depth_width_[eye],stale_depth_height_[eye]};
                if(p.prev_on) {in.prev_depth=sw_prev_srv_[eye].Get();in.prev_width=prev.width;in.prev_height=prev.height;
                    if(prev.colour_ok && sw_prev_colour_srv_[eye]) {in.prev_colour=sw_prev_colour_srv_[eye].Get();p.temporal_fill=spacewarp_temporal_fill;p.prev_colour_m=prev.colour_m;p.prev_colour_tan=prev.colour_tan;}}   // 2026-11-29
                // 2026-11-29 (stereo fill, spacewarp_pass.hpp): the other eye of this real frame sees what a moving near thing uncovers here from
                // the interocular distance aside; its colour, depth and cameras (the truth A/B flips it: `spacewarp alt stereo`)
                Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> other_depth;
                if(spacewarp_stereo_fill || (spacewarp_truth_alt&16u)) {
                    const UINT oe=1-eye;
                    if(sw_colour_srv_[oe] && stale_depth_[oe] && rendered_camera_frame_[oe]==alternate_frame && stale_depth_frame_[oe]==alternate_frame) {
                        D3D11_SHADER_RESOURCE_VIEW_DESC v{};v.Format=DXGI_FORMAT_R32_FLOAT;v.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;v.Texture2D.MipLevels=1;
                        if(SUCCEEDED(device->CreateShaderResourceView(stale_depth_[oe].Get(),&v,&other_depth))) {
                            const auto& oc=rendered_cameras_[oe];
                            const SwRigid So=sw_from_world_camera({oc.pose.position.x,oc.pose.position.y,oc.pose.position.z},
                                {{{oc.pose.basis[0].x,oc.pose.basis[0].y,oc.pose.basis[0].z},{oc.pose.basis[1].x,oc.pose.basis[1].y,oc.pose.basis[1].z},
                                  {oc.pose.basis[2].x,oc.pose.basis[2].y,oc.pose.basis[2].z}}});
                            const SwRigid Vo=sw_from_pose(rendered_views_[oe].pose),Vimg_o=sw_from_pose(sw_layer_pose_[oe]);
                            in.other_colour=sw_colour_srv_[oe].Get();in.other_depth=other_depth.Get();in.other_width=stale_depth_width_[oe];in.other_height=stale_depth_height_[oe];
                            p.stereo_fill=spacewarp_stereo_fill;p.other_from_source=to_pass(So.inverse()*S);p.other_tan=tans(rendered_views_[oe].fov);
                            p.other_m10=oc.m10;p.other_m11=oc.m11;p.other_colour_m=(Vo.inverse()*Vimg_o).r;p.other_colour_tan=tans(sw_layer_fov_[oe]);
                            if(spacewarp_stereo_fill) ++spacewarp_stereo_eyes;
                        }
                    }
                }
                {   // v1426 (true stereo): movers (NPCs, props, physics) by this eye's motion texture of this Present (paired receipts, the engine's
                    // motion vectors less the camera's): world metres since its previous render, times the share up to the target slot
                    const StaleMotion mv=stale_motion(eye);
                    if(mv.texture && world_share>0 && mv.width==stale_depth_width_[eye] && mv.height==stale_depth_height_[eye]) {
                        if(sw_motion_key_[eye]!=mv.texture) {
                            sw_motion_srv_[eye].Reset();sw_motion_key_[eye]=nullptr;
                            D3D11_SHADER_RESOURCE_VIEW_DESC v{};v.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;v.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;v.Texture2D.MipLevels=1;
                            if(SUCCEEDED(device->CreateShaderResourceView(mv.texture,&v,&sw_motion_srv_[eye]))) sw_motion_key_[eye]=mv.texture;
                        }
                        if(sw_motion_srv_[eye]) {in.motion=sw_motion_srv_[eye].Get();p.motion_share=world_share;p.world_to_source=S.inverse().r;++spacewarp_mover_eyes;}
                    }
                }
                // v1555: the paired rig mask of this eye's render (exact ownership: arms 254/252, held 253/251, body 255, else world)
                Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> rig_mask;
                if((spacewarp_rig_mask || spacewarp_v2 || (spacewarp_truth && (spacewarp_truth_alt&(2048u|4096u)))) && stale_rig_live_[eye] && stale_rig_frame_[eye]==alternate_frame && stale_rig_[eye] &&
                   stale_rig_width_[eye]==stale_depth_width_[eye] && stale_rig_height_[eye]==stale_depth_height_[eye]) {
                    D3D11_SHADER_RESOURCE_VIEW_DESC v{};v.Format=DXGI_FORMAT_R8_UINT;v.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;v.Texture2D.MipLevels=1;
                    if(FAILED(device->CreateShaderResourceView(stale_rig_[eye].Get(),&v,&rig_mask))) rig_mask.Reset();
                    if(rig_mask && spacewarp_rig_mask) {in.rig=rig_mask.Get();in.rig_body=spacewarp_rig_body;++spacewarp_rig_eyes;}
                }
                // v1562 (user: "a spacewarp as good as Virtual Desktop's SSW plus the game's motion vectors"; research GFFE / ASW 2.0 / FSR 3): spacewarp
                // v2 (spacewarp_v2.hpp) - one motion per layer, ownership from the rig mask only: the world by the camera (depth unprojected with its
                // jitter), movers by their motion vectors at the display share, arms/held items by their side's rigid hand step, the body by the play
                // space's step; forward splat with a depth test, holes from the background only. Same inputs as v1 (p, in); no mask: v1.
                const auto run_v2=[&](ID3D11RenderTargetView* target_view,const SpacewarpParams& pp,bool alt=false,unsigned ow=0,unsigned oh=0)->bool {
                    if(!rig_mask) {++spacewarp_v2_no_mask;return false;}
                    if(!sw_v2_) {   // v1602 (sim 2026-12-04: the game froze ~70-90 s in D3DCompile at the first generated frame): compile off the render thread, v1 meanwhile
                        if(!SpacewarpV2::warm_done()) {
                            static std::once_flag kick;std::call_once(kick,[] {try {std::thread([] {SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_BELOW_NORMAL);SpacewarpV2::warm_cache();}).detach();} catch(...) {}});
                            ++spacewarp_v2_compiling;return false;
                        }
                        sw_v2_=std::make_unique<SpacewarpV2>(device.Get());   // the shader cache answers now: only the Create calls
                    }
                    SpacewarpV2Params q{};q.source_tan=pp.source_tan;q.target_tan=pp.target_tan;q.m10=pp.m10;q.m11=pp.m11;q.m=pp.m;q.c=pp.c;
                    q.jitter={stale_depth_jitter_[eye][0],stale_depth_jitter_[eye][1]};
                    q.colour_camera=pp.colour_camera;q.colour_m=pp.colour_m;q.colour_tan=pp.colour_tan;
                    q.rest=pp.rest;q.hand=pp.hand;q.hand_on=pp.hand_on;
                    for(unsigned side=0;side<2;++side) {q.palm[side]={pp.palm[side][0],pp.palm[side][1],pp.palm[side][2]};
                        q.tip[side]={pp.weapon[side][3],pp.weapon[side][4],pp.weapon[side][5]};q.tip_on[side]=pp.weapon[side][6]>0;}
                    for(unsigned side=0;side<2;++side) if((cam.elbow_bits&cam.hand_bits)>>side&1u) {   // the sleeve: hand step at the palm -> play space at the elbow
                        const auto ec=Si.apply({cam.elbows[side].x,cam.elbows[side].y,cam.elbows[side].z});q.elbow_at[side]={ec[0],ec[1],ec[2],1};}
                    q.body_on=pp.body_on;q.body_up=pp.body_up;q.body_axis=pp.body_axis;q.legs_on=pp.legs_on;q.leg_point=pp.leg_point;q.leg_step=pp.leg_step;
                    q.leg_cap=pp.leg_cap;q.legs_local=pp.legs_local;q.torso_on=pp.torso_on;q.torso_step=pp.torso_step;q.torso_rho=pp.torso_rho;
                    q.torso_pelvis_h=pp.torso_pelvis_h;q.torso_neck_h=pp.torso_neck_h;   // the body rule's steps (v1's fill_body), ownership by the mask
                    q.world_to_source=pp.world_to_source;q.motion_share=pp.motion_share;q.mover_cap=pp.mover_cap;q.sharp=pp.sharp_resample;q.encode_srgb=pp.encode_srgb;
                    // 2026-12-04: the drawn skeletons (every drawn hand has one, else today's rules): side by nearest bone, rig fill, hand step from the wrist
                    const bool skel_all=cam.hand_bits!=0 && (cam.hand_bits&cam.hand_joint_bits)==cam.hand_bits;
                    q.self_occlusion=spacewarp_v2_self!=(alt && (spacewarp_truth_alt&8192u)!=0);   // v1602 (truth alt "self": the paired frame flips it)
                    q.body_fill=spacewarp_v2_body_fill!=(alt && (spacewarp_truth_alt&524288u)!=0);q.rig_background=skel_all && spacewarp_v2_skel_fill && spacewarp_v2_rigbg!=(alt && (spacewarp_truth_alt&262144u)!=0);   // 2026-12-05 (trail): truth alt "rigbg" flips the rig-as-background fill. Only with the skeleton fill: there the bench is flat (+0.001/+0.008 ms/eye), without it +0.03
                    if(skel_all) {q.hand_joint=pp.hand_joint;q.skel_side=spacewarp_v2_skel_side;q.skel_fill=spacewarp_v2_skel_fill;q.skel_wrist=spacewarp_v2_skel_wrist;q.skel_hole=spacewarp_v2_hole!=(alt && (spacewarp_truth_alt&131072u)!=0);}   // 2026-12-05: truth alt "hole" flips the HandHole pass
                    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> glass;   // the glass layer of this eye's render (made with the mask: its size)
                    if(spacewarp_glass_[eye] && spacewarp_glass_frame_[eye]==alternate_frame) {
                        if(FAILED(device->CreateShaderResourceView(spacewarp_glass_[eye].Get(),nullptr,&glass))) glass.Reset();else ++spacewarp_glass_eyes;}
                    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> held_side;   // each held texel's own hand (made with the mask: its size)
                    if(spacewarp_side_[eye] && spacewarp_side_frame_[eye]==alternate_frame) {
                        if(FAILED(device->CreateShaderResourceView(spacewarp_side_[eye].Get(),nullptr,&held_side))) held_side.Reset();else ++spacewarp_side_eyes;}
                    // v1600 glass vote: the previous real frame of this eye (its colour, source camera and colour camera). A retarget pass and the generated
                    // pass of the same real frame N both run before keep_spacewarp_prev_ replaces `prev` (it follows the first non-retarget pass, and the
                    // colour swap waits for generate_spacewarp_'s exit), so every generated frame of N votes against frame N-1 with identical inputs.
                    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> prev_colour;
                    q.glass_strips=spacewarp_glass_strips!=(alt && (spacewarp_truth_alt&32768u)!=0);   // v1603 (needs the vote: truth alt "strips" flips it)
                    if((spacewarp_glass_vote!=(alt && (spacewarp_truth_alt&16384u)!=0)) && glass && prev.valid && prev.frame+1==alternate_frame && prev.colour_ok && sw_prev_colour_srv_[eye]) {
                        prev_colour=sw_prev_colour_srv_[eye];q.glass_vote=true;q.prev_world=to_pass(prev.S.inverse()*S);q.prev_colour_m=prev.colour_m;q.prev_colour_tan=prev.colour_tan;
                        // 2026-12-05 (v1603): a carried bottle's glass rides its hand into the previous frame (v1's expression: this camera -> the previous camera for a point carried with the hand)
                        q.held_glass_vote=spacewarp_held_glass_vote!=(alt && (spacewarp_truth_alt&65536u)!=0);
                        if(q.held_glass_vote) for(unsigned side=0;side<2;++side) if((cam.hand_bits&prev.hand_bits)>>side&1u) {const SwRigid dh=prev.S.inverse()*prev.grips[side]*grips_now[side].inverse()*S;if(dh.step()<.15 && dh.angle()<.6) {q.prev_hand[side]=to_pass(dh);q.prev_hand_on[side]=true;}}   // 2026-12-05 (review E3): the drawn-step sanity bound (3660), a glitched grip never reaches PH
                    }
                    const SpacewarpV2Inputs v{in.colour,in.depth,in.motion,rig_mask.Get(),in.width,in.height,glass.Get(),held_side.Get(),prev_colour.Get()};
                    {const bool stamp=sw_gen_gpu_.open(),flush=slot_gen_flush && sw_slot_pool_>=0;   /* V1710 measurement: stage timestamps of both eyes' runs (summed); v1712: a slot pass flushes the game's context at each stage mark, so the runtime's GPU work waits at most one stage */
                     if(stamp || flush) {sw_mark_ctx_={&sw_gen_gpu_,context_.Get(),stamp,flush};
                        sw_v2_->mark=[](void* c,const char* name) {auto* m=static_cast<GenMarkCtx*>(c);if(m->stamp) m->t->stamp(SwGenGpuTimer::tag_of(name));if(m->flush) m->c->Flush();};sw_v2_->mark_ctx=&sw_mark_ctx_;if(stamp) sw_gen_gpu_.stamp(SwGenGpuTimer::stage_begin);}}
                    const bool v2_ran=sw_v2_->run(context_.Get(),v,q,target_view,ow?ow:width_,oh?oh:height_);sw_v2_->mark=nullptr;sw_v2_->mark_ctx=nullptr;
                    if(!v2_ran) return false;
                    if(spacewarp_dump_v2_inputs) {sw_v2_dump_q_[eye]=q;sw_v2_dump_glass_[eye]=glass;sw_v2_dump_side_[eye]=held_side;}
                    ++spacewarp_v2_eyes;if(q.glass_vote) ++spacewarp_glass_vote_eyes;if(q.glass_vote && q.glass_strips) ++spacewarp_glass_strips_eyes;if(q.glass_vote && q.held_glass_vote && (q.prev_hand_on[0] || q.prev_hand_on[1])) ++spacewarp_held_glass_eyes;if(q.self_occlusion) ++spacewarp_v2_self_eyes;if(q.skel_side || q.skel_fill || q.skel_wrist) {++spacewarp_v2_skel_eyes;if(q.skel_hole) ++spacewarp_v2_hole_eyes;}if(q.rig_background && q.hand_on[0] && q.hand_on[1]) ++spacewarp_v2_rigbg_eyes;if(q.body_fill) ++spacewarp_v2_body_fill_eyes;return true;
                };
                if(variable && !side_pass && eye==0) {   // is the next slot's frame needed at all? (the frame's bookkeeping above is kept either way)
                    need=spacewarp_variable::needed(cpu_time_ns(),pacer_.work_percentile(100),sw_opening_.open(slot_time),spacewarp_variable::grace(period,spacewarp_variable_grace_ns));
                    if(!need) ++spacewarp_not_needed;
                }
                if(!need) {   // pose only: the real frame's own images again, turned and moved by the play space to the slot (no GPU work, nothing acquired)
                    keep_spacewarp_prev_(eye,S,O,grips_now,cam,view.fov,p.colour_m,p.colour_tan);
                    const XrCompositionLayerProjection* real_layer=nullptr;
                    for(uint32_t k=0;k<real.layerCount && !real_layer;++k) if(real.layers[k] && real.layers[k]->type==XR_TYPE_COMPOSITION_LAYER_PROJECTION) real_layer=reinterpret_cast<const XrCompositionLayerProjection*>(real.layers[k]);
                    if(!real_layer || real_layer->viewCount!=2) {pose_ok=false;continue;}
                    sw_views_[eye]=real_layer->views[eye];sw_views_[eye].next=nullptr;
                    sw_views_[eye].pose=sw_to_pose(sw_shown_.inverse()*((sw_retarget_mask_>>eye&1u) && sw_retargeted_?sw_real_shown_:O)*sw_from_pose(real_layer->views[eye].pose));
                    continue;
                }
                if(spacewarp_truth) {   // truth mode: the same frame into an off-screen target, never submitted
                    if(images_[eye].empty() || !images_[eye].at(0).texture) return skip("truth: no eye image");
                    D3D11_TEXTURE2D_DESC td{};images_[eye].at(0).texture->GetDesc(&td);
                    if(sw_truth_target_[eye]) {D3D11_TEXTURE2D_DESC h{};sw_truth_target_[eye]->GetDesc(&h);if(h.Width!=td.Width || h.Height!=td.Height) sw_truth_target_[eye].Reset();}
                    if(!sw_truth_target_[eye]) {D3D11_TEXTURE2D_DESC k=td;k.Format=sw_typeless_(td.Format);k.Usage=D3D11_USAGE_DEFAULT;k.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
                        k.CPUAccessFlags=0;k.MiscFlags=0;k.MipLevels=1;k.ArraySize=1;if(FAILED(device->CreateTexture2D(&k,nullptr,&sw_truth_target_[eye]))) return skip("truth: target");}
                    D3D11_RENDER_TARGET_VIEW_DESC rv{};rv.Format=sw_srgb_(td.Format);rv.ViewDimension=D3D11_RTV_DIMENSION_TEXTURE2D;
                    p.encode_srgb=rv.Format==sw_typeless_(td.Format);if(p.encode_srgb) rv.Format=td.Format;
                    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
                    if(FAILED(device->CreateRenderTargetView(sw_truth_target_[eye].Get(),&rv,&rtv)) || !((spacewarp_v2 && run_v2(rtv.Get(),p)) || sw_pass_->run(context_.Get(),in,p,rtv.Get(),width_,height_))) return skip("truth: pass refused");
                    ++spacewarp_truth_frames;
                    if(spacewarp_capture_requested.load()>0 && !afw_capture_dir.empty() && sw_truth_pending_[eye]<0) {
                        wchar_t n[64];swprintf_s(n,L"sw-truth-%02d-e%u-",sw_capture_index_,eye);
                        afw_capture_save_(sw_colour_[eye].Get(),std::wstring(n)+L"source");afw_capture_save_(sw_truth_target_[eye].Get(),std::wstring(n)+L"predicted");
                        if(sw_pass_->words() && sw_pass_->cells()) {afw_capture_save_(sw_pass_->words(),std::wstring(n)+L"words");afw_capture_save_(sw_pass_->cells(),std::wstring(n)+L"cells");}
                        if(spacewarp_dump_v2_inputs && spacewarp_v2) {   // 2026-12-06 (H3): everything v2 read, for tools/spacewarp_v2_replay (the source colour above is its colour; the truth follows)
                            const auto save_srv=[&](ID3D11ShaderResourceView* v,const wchar_t* tag) {
                                if(!v) return;Microsoft::WRL::ComPtr<ID3D11Resource> r;v->GetResource(&r);Microsoft::WRL::ComPtr<ID3D11Texture2D> t;
                                if(r && SUCCEEDED(r.As(&t))) afw_capture_save_(t.Get(),std::wstring(n)+tag);
                            };
                            save_srv(in.depth,L"v2depth");save_srv(in.motion,L"v2motion");save_srv(rig_mask.Get(),L"v2rig");save_srv(sw_v2_dump_glass_[eye].Get(),L"v2glass");save_srv(sw_v2_dump_side_[eye].Get(),L"v2side");
                            static_assert(std::is_trivially_copyable_v<SpacewarpV2Params>,"v2 params dump");
                            std::string bytes(reinterpret_cast<const char*>(&sw_v2_dump_q_[eye]),sizeof(SpacewarpV2Params));
                            std::thread([text=std::move(bytes),path=afw_capture_dir+L"\\"+std::wstring(n)+L"v2params.bin"] {try {std::ofstream(path,std::ios::binary|std::ios::trunc).write(text.data(),static_cast<std::streamsize>(text.size()));} catch(...) {}}).detach();
                        }
                        try {   // 2026-11-29: what the pass was given (hands on, palms and their reach, the steps), beside the images; written by a
                            // thread (a file write here made the capture frame late, and the timing check then refused every capture: truth pr1)
                            std::ostringstream j;
                            const auto v3=[&](const auto& a) {j<<"["<<a[0]<<","<<a[1]<<","<<a[2]<<"]";};
                            j<<"{\"frame\":"<<alternate_frame<<",\"hand_bits\":"<<cam.hand_bits<<",\"drawn_bits\":"<<cam.drawn_bits<<",\"mover_share\":"<<mover_share
                             <<",\"hand_on\":["<<p.hand_on[0]<<","<<p.hand_on[1]<<"],\"rest_on\":"<<p.rest_on<<",\"rig_near\":"<<p.rig_near<<",\"palm\":[";
                            for(unsigned s=0;s<2;++s) {j<<(s?",":"")<<"["<<p.palm[s][0]<<","<<p.palm[s][1]<<","<<p.palm[s][2]<<","<<p.palm[s][3]<<"]";}
                            j<<"],\"hand_t\":[";v3(p.hand[0].t);j<<",";v3(p.hand[1].t);j<<"],\"rest_t\":";v3(p.rest.t);j<<",\"c\":";v3(p.c);
                            j<<",\"weapon\":[";for(unsigned s=0;s<2;++s) {j<<(s?",":"")<<"[";for(unsigned i=0;i<7;++i) j<<(i?",":"")<<p.weapon[s][i];j<<"]";}
                            j<<"],\"loco_newest\":"<<spacewarp_loco_newest_n<<"}"<<std::endl;
                            std::thread([text=j.str(),path=afw_capture_dir+L"\\"+std::wstring(n)+L"params.json"] {try {std::ofstream(path,std::ios::trunc)<<text;} catch(...) {}}).detach();
                        } catch(...) {}
                        sw_truth_pending_[eye]=sw_capture_index_;sw_truth_frame_=alternate_frame;sw_truth_slot_=slot_time;sw_truth_gap_=sw_waits_[0]-sw_waits_[1];
                    }
                    if(spacewarp_truth_alt) {   // the paired alternative, every frame (a capture frame must cost what the others do: the timing check)
                        auto pa=p;if(spacewarp_truth_alt&1u) pa.edge_gather=!pa.edge_gather;if(spacewarp_truth_alt&2u) pa.carry_fix=!pa.carry_fix;
                        if(spacewarp_truth_alt&4u) pa.forearm=!pa.forearm;
                        if(spacewarp_truth_alt&16u) pa.stereo_fill=!pa.stereo_fill;   // 2026-11-29
                        if(spacewarp_truth_alt&32u) for(unsigned side=0;side<2;++side) if(pa.hand_on[side]) pa.hand[side]=to_pass(motion_other.hand[side]);   // 2026-11-29: the other hand step
                        if(spacewarp_truth_alt&64u) for(unsigned side=0;side<2;++side) pa.hand_joints_on[side]=skel_avail[side] && !pa.hand_joints_on[side];   // 2026-11-29
                        if(spacewarp_truth_alt&128u) pa.temporal_fill=!pa.temporal_fill && in.prev_colour!=nullptr;   // 2026-11-29
                        if(spacewarp_truth_alt&256u) {clear_body(pa);fill_body(pa,spacewarp_body2,false,leg_share_other);}   // 2026-11-29: the legs by the other share
                        if(spacewarp_truth_alt&512u) pa.near_scenery=!pa.near_scenery;   // 2026-11-29
                        if(spacewarp_truth_alt&1024u) pa.palm_core=pa.palm_core>.09?spacewarp_palm_core:.12;   // v1547: the palm core 12 <-> production's
                        auto ina=in;if(spacewarp_truth_alt&2048u) {ina.rig=in.rig?nullptr:rig_mask.Get();ina.rig_body=spacewarp_rig_body;}   // v1555: the mask on <-> off
                        if(spacewarp_truth_alt&8u) pa.depth_jitter=pa.depth_jitter[0]!=0 || pa.depth_jitter[1]!=0?std::array<double,2>{}:std::array<double,2>{stale_depth_jitter_[eye][0],stale_depth_jitter_[eye][1]};
                        if(sw_truth_alt_target_[eye]) {D3D11_TEXTURE2D_DESC h{};sw_truth_alt_target_[eye]->GetDesc(&h);if(h.Width!=td.Width || h.Height!=td.Height) sw_truth_alt_target_[eye].Reset();}
                        if(!sw_truth_alt_target_[eye]) {D3D11_TEXTURE2D_DESC k=td;k.Format=sw_typeless_(td.Format);k.Usage=D3D11_USAGE_DEFAULT;k.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
                            k.CPUAccessFlags=0;k.MiscFlags=0;k.MipLevels=1;k.ArraySize=1;if(FAILED(device->CreateTexture2D(&k,nullptr,&sw_truth_alt_target_[eye]))) sw_truth_alt_target_[eye].Reset();}
                        Microsoft::WRL::ComPtr<ID3D11RenderTargetView> artv;
                        const bool alt_v2=spacewarp_v2!=((spacewarp_truth_alt&4096u)!=0);   // v1562: truth alt bit 4096 = v2 on <-> off
                        if(sw_truth_alt_target_[eye] && SUCCEEDED(device->CreateRenderTargetView(sw_truth_alt_target_[eye].Get(),&rv,&artv)) &&
                           ((alt_v2 && run_v2(artv.Get(),pa,true)) || sw_pass_->run(context_.Get(),ina,pa,artv.Get(),width_,height_)) &&
                           sw_truth_pending_[eye]==sw_capture_index_ && sw_truth_frame_==alternate_frame) {
                            wchar_t n[64];swprintf_s(n,L"sw-truth-%02d-e%u-alt",sw_capture_index_,eye);afw_capture_save_(sw_truth_alt_target_[eye].Get(),n);}
                    }
                    if(spacewarp_capture_requested.load()<=0 && capture_pending_.empty()) {capture_prewarm_(sw_colour_[eye].Get(),24);capture_prewarm_(sw_pass_->words(),16);}
                    keep_spacewarp_prev_(eye,S,O,grips_now,cam,view.fov,p.colour_m,p.colour_tan);
                    continue;
                }
                XrSwapchainImageAcquireInfo acquire{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};uint32_t index{};
                const std::size_t pool=sw_slot_pool_>=0?static_cast<std::size_t>(sw_slot_pool_):static_cast<std::size_t>(std::max(extra-2,0));   // reserved slots: its pool pair
                const bool shared=extra>0;   // a pool: one chain, this eye's half
                const XrSwapchain chain=shared?gen_chains_[pool][0]:chains_[eye];
                auto& chain_images=shared?gen_images_[pool][0]:images_[eye];
                const bool stored=shared && gen_stores_on_();   // v1694: drawn into the pool's store, no runtime image here
                const bool into=retarget && sw_retarget_into_[eye];   // v1695: SteamVR slot mode: the held eye image itself (recopied after)
                if(stored || into) {}
                else if(shared && pool_held==chain) index=pool_index;
                else {
                    if(shared && pool_held) {XrSwapchainImageReleaseInfo r{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};xrReleaseSwapchainImage(pool_held,&r);pool_held=XR_NULL_HANDLE;}
                    checked(xrAcquireSwapchainImage(chain,&acquire,&index),"Acquire spacewarp eye");
                    if(shared) {pool_held=chain;pool_index=index;}
                }
                XrSwapchainImageReleaseInfo release{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
                bool drawn=false;
                try {
                    XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};wait.timeout=1'000'000'000;
                    if(!stored && !into && (!shared || eye==0)) {const auto ready=xrWaitSwapchainImage(chain,&wait);checked(ready,"Wait spacewarp eye");
                        if(ready==XR_TIMEOUT_EXPIRED) throw std::runtime_error("Spacewarp eye wait timed out");}
                    ID3D11Texture2D* const chain_texture=stored?gen_store_[pool].game.Get():into?sw_retarget_into_[eye]:chain_images.at(index).texture;
                    if(shared) {   // drawn at eye size, then copied into this eye's half
                        D3D11_TEXTURE2D_DESC cd{};chain_texture->GetDesc(&cd);
                        D3D11_TEXTURE2D_DESC have{};if(sw_pool_scratch_) sw_pool_scratch_->GetDesc(&have);
                        if(!sw_pool_scratch_ || have.Width!=width_ || have.Height!=height_ || have.Format!=cd.Format) {
                            cd.Width=width_;cd.Height=height_;cd.MipLevels=1;cd.ArraySize=1;cd.Usage=D3D11_USAGE_DEFAULT;cd.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;cd.CPUAccessFlags=0;cd.MiscFlags=0;
                            sw_pool_scratch_.Reset();if(FAILED(device->CreateTexture2D(&cd,nullptr,&sw_pool_scratch_))) throw std::runtime_error("spacewarp pool scratch");}
                    }
                    ID3D11Texture2D* target=shared?sw_pool_scratch_.Get():chain_texture;D3D11_TEXTURE2D_DESC td{};target->GetDesc(&td);
                    D3D11_RENDER_TARGET_VIEW_DESC rv{};rv.Format=sw_srgb_(td.Format);rv.ViewDimension=D3D11_RTV_DIMENSION_TEXTURE2D;
                    p.encode_srgb=rv.Format==td.Format && (td.Format==DXGI_FORMAT_R8G8B8A8_UNORM || td.Format==DXGI_FORMAT_B8G8R8A8_UNORM);  // typed UNORM: encode ourselves
                    if(p.encode_srgb) rv.Format=td.Format;
                    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
                    bool cheap_done=false;
                    if(extra>0 && (spacewarp_gen_cheap || delivery_variant==7) && sw_colour_[eye] && in.depth) {
                        /* v1747 (build/free-run-cheap-gap): the TTWVR practice - a gap frame is a cheap depth-aware reprojection of
                           the kept image to the gap's view instead of the 5 ms splat/fill/resolve pass. LateWarp is ~1 ms for both
                           eyes (two fixed-point iterations, one bilinear sample); moving objects hold (no motion vectors), camera
                           motion and parallax are kept. On any refusal the full pass below runs, so this can only cost time. */
                        if(!real_warp_) real_warp_=std::make_unique<LateWarp>();
                        LateWarp::Eye e{};
                        /* v1749: the kept image is in the layer's straight geometry (sw_layer_pose_/image_fov), the depth in the
                           rendered (canted) geometry: the same pixel->rendered-pixel mapping the real-frame warp builds, and the
                           source pose is the layer pose (rendered_views_ still carries the canted turn - passing it made the
                           projection swing and double-image in the 2026-12-14 12:44 session). */
                        std::array<double,9> dm{};bool dm_ok=false;
                        try {
                            const WarpFov df{rendered_views_[eye].fov.angleLeft,rendered_views_[eye].fov.angleRight,rendered_views_[eye].fov.angleUp,rendered_views_[eye].fov.angleDown};
                            const auto& ro=rendered_views_[eye].pose.orientation;const auto& lo=sw_layer_pose_[eye].orientation;
                            const auto h=stale_eye_homography(Quaternion{ro.x,ro.y,ro.z,ro.w},df,Quaternion{lo.x,lo.y,lo.z,lo.w},
                                WarpFov{image_fov.angleLeft,image_fov.angleRight,image_fov.angleUp,image_fov.angleDown});
                            if(h) {dm=*h;dm_ok=true;}
                        } catch(...) {}
                        if(LateWarp::build_eye(sw_layer_pose_[eye],image_fov,rendered_cameras_[eye].m10,rendered_cameras_[eye].m11,sw_to_pose(head*Vimg),e,dm_ok?dm.data():nullptr) &&
                           real_warp_->run(context_.Get(),target,sw_colour_[eye].Get(),in.depth,e)) {cheap_done=true;++cheap_gap_frames_;}
                        else ++cheap_gap_refused_;
                    }
                    if(SUCCEEDED(device->CreateRenderTargetView(target,&rv,&rtv))) {
                        if(cheap_done) drawn=true;
                        else if(extra>0 && gen_half_) {
                            if(!gap_half_ready_(device.Get(),td,rv.Format)) ++gap_half_ready_fail_;
                            else {
                                ++gap_half_try_;
                                const UINT hw=std::max<UINT>(1,td.Width/2),hh=std::max<UINT>(1,td.Height/2);
                                bool half=(spacewarp_v2 && run_v2(gap_half_rtv_.Get(),p,false,hw,hh)) || sw_pass_->run(context_.Get(),in,p,gap_half_rtv_.Get(),hw,hh);
                                if(half) half=gap_half_blit_(device.Get(),rtv.Get(),td.Width,td.Height);
                                if(half) {drawn=true;++gap_half_frames_;} else ++gap_half_pass_fail_;
                            }
                        }
                        else if(extra>0 && gen_own_queue_ && own_device_active_ && pr_own_valid_) {
                            /* v1756: the gap pass on the presenter's own device queue, from the packet's shared copies (colour, depth,
                               motion, rig). The own context waits on the packet's game fence, runs an own-device SpacewarpV2, copies
                               the eye into the generated store on the own context. Any failure falls through to the game-context pass
                               below (rollback path untouched). */
                            try {
                                ID3D11Device* od=own_.device();
                                Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> oc,odp,om,org;
                                const auto srv=[&](ID3D11Texture2D* t,DXGI_FORMAT f,Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& out) {
                                    D3D11_SHADER_RESOURCE_VIEW_DESC sd{};sd.Format=f;sd.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;sd.Texture2D.MipLevels=1;
                                    return od && t && SUCCEEDED(od->CreateShaderResourceView(t,&sd,&out));
                                };
                                DXGI_FORMAT cfmt=DXGI_FORMAT_R8G8B8A8_UNORM;
                                if(sw_colour_srv_[eye]) {D3D11_SHADER_RESOURCE_VIEW_DESC cs{};sw_colour_srv_[eye]->GetDesc(&cs);cfmt=cs.Format;}
                                if(od && srv(pr_own_colour_[eye],cfmt,oc) && srv(pr_own_depth_[eye],DXGI_FORMAT_R32_FLOAT,odp) &&
                                   srv(pr_own_motion_[eye],DXGI_FORMAT_R16G16B16A16_FLOAT,om) && srv(pr_own_rig_[eye],DXGI_FORMAT_R8_UINT,org)) {
                                    D3D11_TEXTURE2D_DESC sdesc=td;sdesc.Width=width_;sdesc.Height=height_;sdesc.MipLevels=1;sdesc.ArraySize=1;sdesc.Usage=D3D11_USAGE_DEFAULT;
                                    sdesc.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;sdesc.CPUAccessFlags=0;sdesc.MiscFlags=0;sdesc.Format=td.Format;
                                    D3D11_TEXTURE2D_DESC have{};if(sw_own_game_[eye]) sw_own_game_[eye]->GetDesc(&have);
                                    if(!sw_own_game_[eye] || have.Width!=sdesc.Width || have.Height!=sdesc.Height || have.Format!=sdesc.Format) {
                                        sw_own_target_[eye].Reset();sw_own_game_[eye].Reset();sw_own_rtv_[eye].Reset();
                                        if(own_.make_store(sdesc,sw_own_game_[eye],sw_own_target_[eye])) {if(FAILED(od->CreateRenderTargetView(sw_own_target_[eye].Get(),&rv,&sw_own_rtv_[eye]))) {sw_own_rtv_[eye].Reset();sw_own_target_[eye].Reset();sw_own_game_[eye].Reset();}}
                                    }
                                    if(!sw_v2_own_ && sw_own_rtv_[eye]) sw_v2_own_=std::make_unique<SpacewarpV2>(od);
                                    if(sw_v2_own_ && sw_own_rtv_[eye]) {
                                        SpacewarpV2Params q{};q.source_tan=p.source_tan;q.target_tan=p.target_tan;q.m10=p.m10;q.m11=p.m11;q.m=p.m;q.c=p.c;
                                        q.jitter={stale_depth_jitter_[eye][0],stale_depth_jitter_[eye][1]};
                                        q.colour_camera=p.colour_camera;q.colour_m=p.colour_m;q.colour_tan=p.colour_tan;
                                        q.rest=p.rest;q.hand=p.hand;q.hand_on=p.hand_on;
                                        for(unsigned side=0;side<2;++side) {q.palm[side]={p.palm[side][0],p.palm[side][1],p.palm[side][2]};q.tip[side]={p.weapon[side][3],p.weapon[side][4],p.weapon[side][5]};q.tip_on[side]=p.weapon[side][6]>0;}
                                        for(unsigned side=0;side<2;++side) if((cam.elbow_bits&cam.hand_bits)>>side&1u) {const auto ec=Si.apply({cam.elbows[side].x,cam.elbows[side].y,cam.elbows[side].z});q.elbow_at[side]={ec[0],ec[1],ec[2],1};}
                                        q.body_on=p.body_on;q.body_up=p.body_up;q.body_axis=p.body_axis;q.legs_on=p.legs_on;q.leg_point=p.leg_point;q.leg_step=p.leg_step;
                                        q.leg_cap=p.leg_cap;q.legs_local=p.legs_local;q.torso_on=p.torso_on;q.torso_step=p.torso_step;q.torso_rho=p.torso_rho;
                                        q.torso_pelvis_h=p.torso_pelvis_h;q.torso_neck_h=p.torso_neck_h;
                                        q.world_to_source=p.world_to_source;q.motion_share=p.motion_share;q.mover_cap=p.mover_cap;q.sharp=p.sharp_resample;q.encode_srgb=p.encode_srgb;
                                        const bool skel_all=cam.hand_bits!=0 && (cam.hand_bits&cam.hand_joint_bits)==cam.hand_bits;
                                        q.self_occlusion=spacewarp_v2_self;q.body_fill=spacewarp_v2_body_fill;q.rig_background=skel_all && spacewarp_v2_skel_fill && spacewarp_v2_rigbg;
                                        if(skel_all) {q.hand_joint=p.hand_joint;q.skel_side=spacewarp_v2_skel_side;q.skel_fill=spacewarp_v2_skel_fill;q.skel_wrist=spacewarp_v2_skel_wrist;q.skel_hole=spacewarp_v2_hole;}
                                        const SpacewarpV2Inputs vv{oc.Get(),odp.Get(),om.Get(),org.Get(),in.width,in.height,nullptr,nullptr,nullptr};
                                        sw_gen_gpu_.discard();   /* v1764: the game-context span here is the wait + overlay round trip, not the pass cost */
                                        const bool own_stamp=sw_gen_own_gpu_.begin(own_.context());
                                        GenMarkCtx own_mark{&sw_gen_own_gpu_,own_.context(),own_stamp,false};
                                        if(own_stamp) {sw_v2_own_->mark=[](void* c,const char* name) {auto* m=static_cast<GenMarkCtx*>(c);if(m->stamp) m->t->stamp(SwGenGpuTimer::tag_of(name));};
                                            sw_v2_own_->mark_ctx=&own_mark;sw_gen_own_gpu_.stamp(SwGenGpuTimer::stage_begin);}
                                        const bool own_ran=own_.wait_game(pr_own_fence_) && sw_v2_own_->run(own_.context(),vv,q,sw_own_rtv_[eye].Get(),width_,height_);
                                        sw_v2_own_->mark=nullptr;sw_v2_own_->mark_ctx=nullptr;
                                        if(own_stamp) sw_gen_own_gpu_.end();
                                        if(own_ran) {
                                            /* v1757: own result back into the game scratch, so the overlay pass (reticle, prompts, wheel) and
                                               the store copy run exactly as on the game-context path.
                                               v1758: per-eye own target - with one shared target the next eye's pass overwrote it while the game
                                               context was still copying the first eye (left eye generated at the right eye's angle, 2026-12-14). */
                                            const auto v=own_.signal_work();
                                            if(v && own_.game_waits_own(v)) {context_->CopySubresourceRegion(target,0,0,0,0,sw_own_game_[eye].Get(),0,nullptr);drawn=true;++own_queue_frames_;}
                                            else ++own_queue_refused_;
                                        } else ++own_queue_refused_;
                                    }
                                } else ++own_queue_refused_;
                            } catch(...) {++own_queue_refused_;}
                        }
                        if(!drawn) drawn=(spacewarp_v2 && run_v2(rtv.Get(),p)) || sw_pass_->run(context_.Get(),in,p,rtv.Get(),width_,height_);
                    }
                    if(drawn && !side_pass && eye==0 && spacewarp_capture_requested.load()>0 && !afw_capture_dir.empty()) {  // `spacewarp capture`
                        wchar_t n[64];swprintf_s(n,L"sw-capture-%02d-",sw_capture_index_);
                        afw_capture_save_(sw_colour_[0].Get(),std::wstring(n)+L"real");afw_capture_save_(target,std::wstring(n)+L"generated");
                        {   // v1424 A/B on the same inputs: the frame with the other edge rule (generated-alt), then this one drawn again for submission
                            auto alt=p;auto alt_in=in;
                            if(spacewarp_capture_alt==1) {alt_in.motion=nullptr;alt.motion_share=0;}  // v1426: the same frame without movers
                            else if(spacewarp_capture_alt==2) alt.sharp_resample=!p.sharp_resample;  // v1429: the other resample
                            else if(spacewarp_capture_alt==3) alt.body_on=false;  // v1432: without the body rule (the same frame when it did not apply)
                            else if(spacewarp_capture_alt==4) alt.legs_on=false;  // v1438: without the leg rule
                            else if(spacewarp_capture_alt==5) alt.crack_reach=2;  // v1438: the v1437 crack reach
                            else if(spacewarp_capture_alt==6) alt.hand_scenery=false;  // v1438: the v1437 hand volumes
                            else if(spacewarp_capture_alt==7) {clear_body(alt);fill_body(alt,!spacewarp_body2,false,leg_share);}  // v1460: the other body rule (v1445's or the image's)
                            else alt.soft_edges=!p.soft_edges;
                            if(sw_pass_->run(context_.Get(),alt_in,alt,rtv.Get(),width_,height_)) afw_capture_save_(target,std::wstring(n)+L"generated-alt");
                            drawn=sw_pass_->run(context_.Get(),in,p,rtv.Get(),width_,height_);
                        }
                        sw_capture_pending_=true;sw_capture_frame_=alternate_frame;
                    }
                    if(drawn && spacewarp_overlays && !sw_overlays_[eye].empty()) {  // v1432: the real frame's overlays at this frame's pose
                        XrView gv{XR_TYPE_VIEW};gv.pose=sw_to_pose(head*Vimg);gv.fov=image_fov;
                        SwSteps steps;steps.world=O.inverse()*locomotion.inverse()*O;steps.head=head;steps.hand=grip_step;
                        {SwGenOverlayScope overlay_scope(sw_gen_gpu_);for(auto& draw:sw_overlays_[eye]) {try {if(draw(target,gv,steps)) ++spacewarp_overlay_draws;} catch(...) {++spacewarp_overlay_failures;}}}
                        if(eye==0 && sw_capture_pending_ && sw_capture_frame_==alternate_frame) {
                            wchar_t n[64];swprintf_s(n,L"sw-capture-%02d-generated-ui",sw_capture_index_);afw_capture_save_(target,n);}
                    }
                    if(shared && drawn && !sw_own_copy_skip_) {SwGenCopyScope copy_scope(sw_gen_gpu_);context_->CopySubresourceRegion(chain_texture,0,eye*width_,0,0,target,0,nullptr);}
                    if(sw_own_copy_skip_ && eye==1 && sw_own_v_==0) sw_own_v_=own_.signal_work();
                } catch(...) {if(!shared && !into) xrReleaseSwapchainImage(chain,&release);throw;}   // a pool image: the guard releases it (a store: nothing held)
                if(extra>0) {   // its own chain: released after the second eye (its last released image is what its slot shows)
                    if(!stored && (eye==1 || !drawn)) {pool_held=XR_NULL_HANDLE;if(XR_FAILED(xrReleaseSwapchainImage(chain,&release))) {sw_fail_(4337);return;}}
                    if(!drawn) return;
                    auto& v=sw_extra_views_[static_cast<std::size_t>(extra)][eye];v={XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};v.pose=sw_to_pose(head*Vimg);v.fov=image_fov;
                    v.subImage.swapchain=stored?gen_out_:chain;v.subImage.imageRect.offset={static_cast<int32_t>(eye*width_),0};v.subImage.imageRect.extent={static_cast<int32_t>(width_),static_cast<int32_t>(height_)};
                    if(eye==1) sw_extra_ok_|=1u<<extra;
                    if(sw_slot_keep_prev_) {if(sw_defer_keep_) sw_keep_args_[eye]={true,S,O,grips_now,cam,view.fov,p.colour_m,p.colour_tan};else keep_spacewarp_prev_(eye,S,O,grips_now,cam,view.fov,p.colour_m,p.colour_tan);}   // v1693: nearest-first passes keep after the far ones   // reserved slots: the first planned frame is the pass's normal run (slot_replace_ reports the real frame)
                    continue;}
                if(into) {if(drawn) sw_retarget_mask_|=1u<<eye;sw_views_[eye]={XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};sw_views_[eye].pose=sw_to_pose(head*Vimg);sw_views_[eye].fov=image_fov;continue;}   // v1695: not drawn: the image as it was (untouched)
                if(!drawn && retarget && sw_colour_[eye]) {context_->CopyResource(images_[eye].at(index).texture,sw_colour_[eye].Get());}  // the image as it was: the real layer shows this swapchain image now
                sw_acquired_[eye]=true;  // released just before the generated frame's xrEndFrame (submit_spacewarp_)
                if(!drawn && retarget) continue;
                if(!drawn) return skip("pass refused");
                sw_views_[eye]={XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};
                sw_views_[eye].pose=sw_to_pose(head*Vimg);sw_views_[eye].fov=image_fov;
                if(retarget) sw_retarget_mask_|=1u<<eye;
                else keep_spacewarp_prev_(eye,S,O,grips_now,cam,view.fov,p.colour_m,p.colour_tan);
                sw_views_[eye].subImage.swapchain=chains_[eye];
                sw_views_[eye].subImage.imageRect.extent={static_cast<int32_t>(width_),static_cast<int32_t>(height_)};
            }
            if(side_pass) return;
            if(!need && !pose_ok) {spacewarp_skip="";return;}
            if(spacewarp_truth) {spacewarp_skip="";return;}   // truth mode: generated in shadow only
            sw_projection_={XR_TYPE_COMPOSITION_LAYER_PROJECTION};sw_projection_.space=local_;sw_projection_.viewCount=2;sw_projection_.views=sw_views_.data();
            sw_layers_.clear();
            for(uint32_t k=0;k<real.layerCount;++k) {  // v1432: quads and cylinders in their order (the same images: their last release)
                const auto* h=real.layers[k];if(!h) continue;
                SwLayer l{};
                if(h->type==XR_TYPE_COMPOSITION_LAYER_QUAD) l.quad=*reinterpret_cast<const XrCompositionLayerQuad*>(h);
                else if(h->type==XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR) {l.cylinder=*reinterpret_cast<const XrCompositionLayerCylinderKHR*>(h);l.is_cylinder=true;++spacewarp_cylinders;}
                else continue;  // the projection is the generated frame's own
                unsigned anchor=0;for(unsigned a=0;a<sw_layer_anchors_;++a) if(sw_layer_anchor_[a].first==h) {anchor=sw_layer_anchor_[a].second;break;}
                if(anchor==1u || anchor==2u || anchor==3u) {  // moved as the generated image moves what it is attached to
                    const SwRigid& step=anchor==1u?sw_head_step0:grip_step[anchor-2u];
                    XrPosef& pose=l.is_cylinder?l.cylinder.pose:l.quad.pose;pose=sw_to_pose(step*sw_from_pose(pose));++spacewarp_layers_moved;
                }
                sw_layers_.push_back(l);
            }
            sw_target_time_=slot_time;sw_pose_only_=!need;if(need) ++spacewarp_generated;else ++spacewarp_pose_only;
            spacewarp_skip="";
            if(gt_drop_gen_.exchange(false) && gt_active_()) {release_spacewarp_images_();++gt_gen_dropped_;spacewarp_skip="game-thread frame call over a period";}   /* never two Ends back to back after a stall */
            else if(spacewarp_thread && spacewarp_thread_ready_()) {release_spacewarp_images_();post_spacewarp_job_();}  // v1420: its own thread submits it in its slot
            else if(spacewarp_thread && spacewarp_inline && sw_real_wait_ns_ && pacer_.base>0) {  // v1440: once the slot opens (v1444: from a main-thread wait)
                // v1456: on the own device the send may come from inside a render graph, where nothing may touch the game's device; the
                // release (the mirror copy's fence signal and flush on the game's immediate context) happens here, in present(), as on the
                // waiting thread's path (v1420). The real frame was ended first, so the runtime already has its images.
                if(own_device_active_) release_spacewarp_images_();
                sw_pending_=true;sw_inline_mode_=true;sw_inline_due_ns_=sw_real_wait_ns_+pacer_.base;
                // v1581: at the slot's learned opening (SteamVR's own waits), not a period after this frame's wait returned
                if(const auto open=sw_steam_open_.open3(sw_target_time_);open>0 && std::abs(open-sw_inline_due_ns_)<pacer_.base) {sw_inline_due_ns_=sw_steam_open_.aim(open);++spacewarp_steam_aimed;}
                sw_mid_armed_=true;safe_mid::arm(sw_inline_due_ns_);  // v1450: where the due time falls, and where the frame goes out
                spacewarp_inline_due.store(sw_inline_due_ns_,std::memory_order_relaxed);spacewarp_inline_pending.store(true,std::memory_order_release);}
            else {sw_pending_=true;sw_inline_mode_=spacewarp_thread && !sw_thread_ok_ && sw_thread_checked_;}  // v1441: the narrow cutoff without the thread
        } catch(const XrSessionFault&) {release_spacewarp_images_();sw_fail_(4387);spacewarp_skip="session fault";
        } catch(const std::exception& e) {release_spacewarp_images_();sw_fail_(-3);sw_fail_what(e.what());spacewarp_skip="exception";
        } catch(...) {release_spacewarp_images_();sw_fail_(4388);spacewarp_skip="exception";}
    }
    // v1420/v1422: may the generated frame's slot be waited for on the waiting thread? Only on runtimes whose xrWaitFrame is known to make
    // no D3D11 call (VDXR, research 2026-11-19; the in-DLL simulator; SteamVR's OpenVR base queues GPU work on the app's device in its
    // waits). Decided once per GameXr; otherwise the v1419 path (submit at the next Present).
    bool spacewarp_thread_ready_() {
        if(sw_thread_checked_) return sw_thread_ok_;
        sw_thread_checked_=true;sw_thread_ok_=false;
        if(spacewarp_force_one_thread && spacewarp_one_thread) {spacewarp_thread_why="one thread (forced)";sw_full_=true;return sw_thread_ok_=true;}   // v1583 lab
        if(spacewarp_force_inline) {spacewarp_thread_why="forced inline";return false;}  // v1440 sim: the SteamVR path in the simulator
        // v1456: v1453 let this thread also begin and end the generated frame on the own device. On SteamVR that broke the session's frame
        // timing for good after a stall (headset 2026-11-21: two submits for one frame, 5,186 refused views, every later xrWaitFrame the last
        // display time plus 2 ns): SteamVR gets every frame call from the render thread again (the inline path), and the own device lets
        // that thread send from any of its waits (spacewarp_safe_mid.hpp own_device).
        if(!xr_runtime_name.empty() && xr_runtime_name.find("VirtualDesktop")==std::string::npos) {
            // v1583: with the own device (SteamVR never touches the game's device) the thread makes every frame call, the real frame's too
            if(spacewarp_one_thread && own_device_active_) {spacewarp_thread_why="one thread";sw_full_=true;return sw_thread_ok_=true;}
            spacewarp_thread_why="runtime";return false;}
        spacewarp_thread_why="";return sw_thread_ok_=true;
    }
    // v1420: hand the generated frame (sw_views_, sw_layers_, sw_target_time_; its images already released) to the submit thread
    void post_spacewarp_job_() {
        if(!sw_q_sent_) drain_spacewarp_();  // none in flight: present() collects before it generates (a safety net only); step 2: with a queued real frame the thread is still in its hold and the queue drain would wait for it
        {std::lock_guard<std::mutex> l(sw_job_mutex_);
         sw_no_hold_=sw_end_now_=sw_repeat_now_=false;   // v1583
         sw_job_=SwJob{};sw_job_.seq=++sw_job_seq_;sw_job_.state=SwJob::posted;sw_job_.after_queued=sw_q_sent_;sw_job_.target=sw_target_time_;sw_job_.period=pacer_.base>0?pacer_.base:frame_.predictedDisplayPeriod;
         sw_job_.space=local_;sw_job_.views=sw_views_;sw_job_.layers=sw_layers_;sw_job_.extra_views=sw_extra_views_;sw_job_.extra_shown=sw_extra_shown_;sw_job_.extra_ok=sw_extra_ok_;
         sw_job_.shown=sw_shown_;sw_job_.pose_only=sw_pose_only_;sw_job_.variable=pacer_.variable;
         if(sw_pinned_ && (sw_full_ || sw_vd_pin_) && !pacer_.variable && pacer_.k>=2) {sw_job_.k=pacer_.k;sw_job_.real_slot=frame_.predictedDisplayTime+pacer_.k*sw_job_.period;}   // k in the job, never a lagging atomic (plan item 2)
         sw_job_.grace_ns=spacewarp_variable::grace(sw_job_.period,spacewarp_variable_grace_ns);sw_job_.open_ns=sw_opening_.open(sw_target_time_);
         if(!spacewarp_variable::worth_waiting(cpu_time_ns()+pacer_.work_percentile(50),sw_job_.open_ns,sw_job_.grace_ns)) sw_job_.grace_ns=0;
         ensure_thread_();}
        sw_job_cv_.notify_all();
    }
    void ensure_thread_() {   // lock held
        if(sw_thread_alive_) return;
        if(sw_thread_.joinable()) sw_thread_.join();  // a thread that stopped on an error
        sw_quit_=false;sw_pre_state_=sw_call_state_=0;sw_thread_alive_=true;sw_thread_=std::thread([this] {spacewarp_thread_main_();});sw_thread_id_=sw_thread_.get_id();
    }
    void spacewarp_thread_main_() noexcept {
        try {
        std::unique_lock<std::mutex> l(sw_job_mutex_);
        for(;;) {
            sw_job_cv_.wait(l,[&] {return sw_quit_ || sw_job_.state==SwJob::posted || sw_call_state_==1 || sl_mode_ || pr_on_.load(std::memory_order_acquire);});
            if(sw_quit_) {sw_thread_alive_=false;return;}
            if(pr_on_.load(std::memory_order_acquire)) {presenter_loop_(l);continue;}   // delivery F: the frame thread owns every frame call while it is on
            if(sl_mode_) {slot_loop_(l);continue;}   // 2026-12-08 reserved slots: one frame per slot until the Present leaves the mode
            if(sw_call_state_==1) {   // v1583: a real frame's call, in order with this thread's own
                auto call=std::move(sw_call_);const int kind=sw_call_kind_;sw_call_state_=3;l.unlock();const auto from=cpu_time_ns();XrResult r=XR_ERROR_RUNTIME_FAILURE;try {r=call();} catch(...) {}
                const auto us=static_cast<std::uint64_t>(std::max<std::int64_t>(cpu_time_ns()-from,0)/1000);l.lock();
                if(kind>=0 && kind<3) {auto& c=spacewarp_real_call_us[static_cast<std::size_t>(kind)];++c[0];c[1]+=us;c[2]=std::max(c[2],us);}
                sw_call_result_=r;sw_call_state_=2;++spacewarp_one_thread_calls;sw_job_cv_.notify_all();continue;
            }
            sw_job_.state=SwJob::waiting;bool hold_first=false;
            const XrTime target=sw_job_.target,period=sw_job_.period;
            SwJob snapshot;if(steamvr_queued_real && sw_full_) snapshot=sw_job_;   // step 2: a Present may take this slot for its real frame; the job is then not ours any more
            const auto my_seq=sw_job_.seq;
            l.unlock();
            XrFrameWaitInfo wait{XR_TYPE_FRAME_WAIT_INFO};XrFrameState slot{XR_TYPE_FRAME_STATE};XrResult result=XR_ERROR_RUNTIME_FAILURE;
            const auto wait_from=cpu_time_ns();
            try {result=xrWaitFrame(session_,&wait,&slot);} catch(...) {}
            const auto waited=cpu_time_ns();
            l.lock();
            if(XR_SUCCEEDED(result)) note_slot_open_(wait_from,waited,slot.predictedDisplayTime);
            if(sw_q_.state==1 || sw_q_.state==2) {   // 2026-12-05 (step 2): a Present promised its real frame to this slot while we waited for it: the generated frame is dropped
                if(XR_FAILED(result)) queue_wait_failed_(result);
                else {++spacewarp_q_gen_dropped;sw_pre_=slot;sw_pre_ret_=waited;queued_slot_(l,slot,waited,snapshot);}
                if(sw_job_.seq==my_seq && sw_job_.state==SwJob::waiting) sw_job_.state=SwJob::idle;   // no newer job: nothing for the next Present to collect
                sw_job_cv_.notify_all();continue;
            }
            sw_job_.result=result;sw_job_.waited_ns=waited;
            if(XR_FAILED(result)) {sw_job_.fault=xr_result_session_fatal(result);sw_job_.rejected=!sw_job_.fault;sw_job_.what="wait failed";sw_job_.state=SwJob::done;}
            else if(slot.predictedDisplayTime>target+period/2 && sw_full_ && sw_job_.real_slot>0 && slot.predictedDisplayTime>=sw_job_.real_slot-period/2) {
                // 2026-12-07 (plan item 1, the one-thread latch): the late wait is the real frame's slot. It becomes the hold's first wait here and now; parked for the next Present
                // (sw_job_.handed, one game frame later) the real frame began and ended in a stale slot, its generated job went out late again, and that latched (cad 120 16: 599/599)
                sw_job_.held_late=true;sw_job_.state=SwJob::done;sw_pre_=slot;sw_pre_ret_=waited;hold_first=true;}
            else if(slot.predictedDisplayTime>target+period/2 && !(sw_job_.real_slot>0 && (sw_full_ || slot.predictedDisplayTime<sw_job_.real_slot-period/2))) {sw_job_.late_slot=true;sw_job_.handed=slot;sw_job_.state=SwJob::done;}  // the real frame's slot: its wait
            else {if(slot.predictedDisplayTime>target+period/2) ++spacewarp_late_fills;   // plan item 1: late, but still a fill slot before the real one: the generated frame goes in it now
                sw_job_.slot=slot;sw_job_.state=SwJob::due;
                spacewarp_due_at.store(sw_job_.variable?(sw_job_.open_ns>0?std::max(waited,sw_job_.open_ns+sw_job_.grace_ns):waited+sw_job_.grace_ns):0,std::memory_order_relaxed);
                if(!sw_full_) spacewarp_due.store(true,std::memory_order_release);}  // the render thread ends it (v1583: on SteamVR this thread does)
            sw_job_cv_.notify_all();
            // v1583: one thread: end it here at its due time (variable rate: unless the real frame claims the slot first; asked by end_now)
            while(sw_full_ && !sw_quit_ && sw_job_.state==SwJob::due) {
                const auto at=spacewarp_due_at.load(std::memory_order_relaxed);
                if(sw_end_now_ || !at || cpu_time_ns()>=at) {sw_end_now_=false;l.unlock();submit_due_spacewarp_(false);l.lock();sw_job_cv_.notify_all();++spacewarp_one_thread_ends;break;}
                sw_job_cv_.wait_for(l,std::chrono::nanoseconds(at-cpu_time_ns()));
            }
            if(sw_full_ && sw_job_.state==SwJob::done && sw_job_.submitted) hold_next_slot_(l);
            else if(hold_first) hold_next_slot_(l,true);
        }
        } catch(...) {  // a lock or condition-variable failure: hand back what is in flight and stop (the next post starts a new thread)
            try {std::lock_guard<std::mutex> l(sw_job_mutex_);if(sw_job_.state==SwJob::waiting) {sw_job_.fault=true;sw_job_.what="thread error";sw_job_.state=SwJob::done;}} catch(...) {}
            sw_job_cv_.notify_all();
        }
        sw_thread_alive_=false;
    }
    // v1422: begin and end the due frame on THIS thread, the game's render thread (a safe point inside its frame, or the start of present())
    void submit_due_spacewarp_(bool at_present) noexcept {
        if(sw_full_ && std::this_thread::get_id()!=sw_thread_id_) {   // v1583: never from the render thread on SteamVR: the thread ends it now
            try {std::unique_lock<std::mutex> l(sw_job_mutex_);
                 if(sw_job_.state!=SwJob::due || !sw_thread_alive_) return;
                 sw_end_now_=true;sw_job_cv_.notify_all();
                 sw_job_cv_.wait_for(l,std::chrono::seconds(1),[&] {return sw_job_.state!=SwJob::due || !sw_thread_alive_;});
            } catch(...) {}
            return;
        }
        try {
            std::lock_guard<std::mutex> l(sw_job_mutex_);
            if(sw_job_.state!=SwJob::due) return;
            std::lock_guard<std::mutex> gt(sw_gt_mutex_);
            spacewarp_due.store(false,std::memory_order_relaxed);
            auto& job=sw_job_;
            XrFrameBeginInfo begin{XR_TYPE_FRAME_BEGIN_INFO};
            job.result=rt_timed_([&] {return xrBeginFrame(session_,&begin);});
            // a waited frame that could not be begun leaves the runtime waiting on it: a session fault (as v1393 for the real frame)
            if(XR_FAILED(job.result)) {job.fault=true;job.what="begin failed";}
            else if(gen_late_skip_(job.waited_ns)) {job.submitted=false;job.ended_ns=cpu_time_ns();}   /* v1720 */
            else {
                XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
                projection.space=job.space;projection.viewCount=2;projection.views=job.views.data();
                std::array<const XrCompositionLayerBaseHeader*,12> list{};uint32_t n=0;
                list[n++]=reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection);
                for(const auto& q:job.layers) if(n<list.size()) list[n++]=q.header();
                XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};end.displayTime=job.slot.predictedDisplayTime;end.environmentBlendMode=XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
                end.layerCount=n;end.layers=list.data();
                if(sw_full_) {pre_end_(end,job.waited_ns,1);job.slot.predictedDisplayTime=end.displayTime;}   /* v1720 */
                if(gt_active_()) gt_note_end_(cpu_time_ns());
                job.result=rt_timed_([&] {return xrEndFrame(session_,&end);});job.ended_ns=cpu_time_ns();
                if(XR_SUCCEEDED(job.result)) {job.submitted=true;sw_last_end_display_=job.slot.predictedDisplayTime;job.at_safe_point=!at_present;if(job.pose_only) ++spacewarp_pose_shown;if(observe_shown) observe_shown(job.slot.predictedDisplayTime,job.shown,true);}
                else {job.fault=xr_result_session_fatal(job.result);job.rejected=!job.fault;job.what="frame rejected";}
            }
            if(job.ended_ns>job.waited_ns) {
                const auto us=static_cast<std::uint64_t>((job.ended_ns-job.waited_ns)/1000);
                spacewarp_due_us_last=us;spacewarp_due_us_max=std::max(spacewarp_due_us_max,us);
                // v1548 (Fable 5.2: fallback frames, 10 % of D2's headset v1547 frames, were never measured per frame): wait-return to xrEndFrame,
                // safe point vs fallback (sent at the next Present), buckets <3 <6 <9 <12 <16 >=16 ms
                const unsigned bk=us<3000?0u:us<6000?1u:us<9000?2u:us<12000?3u:us<16000?4u:5u;++spacewarp_due_hist[at_present?1u:0u][bk];
            }
            job.state=SwJob::done;
        } catch(...) {}
    }
    // v1420, at the start of the next Present, before any of its OpenXR calls (v1421: also before its events, overlays, input and
    // haptics): wait for the thread's frame (its slot is before this one) and take its result. 0: nothing to hand on; 1: the thread's wait
    // came back at the real frame's slot and is the real frame's (sw_handed_frame_); 2: the thread's frame has not come back within 1 s (its
    // xrWaitFrame still blocks: a sleeping headset): this Present makes no OpenXR call at all and the game runs on.
    int collect_spacewarp_() {
        std::unique_lock<std::mutex> l(sw_job_mutex_);
        if(sw_job_.state==SwJob::idle) return 0;
        if(!sw_thread_alive_ && (sw_job_.state==SwJob::posted || sw_job_.state==SwJob::waiting)) {sw_job_.state=SwJob::idle;return 0;}
        if((sw_job_.state==SwJob::posted || sw_job_.state==SwJob::waiting) &&
           !sw_job_cv_.wait_for(l,std::chrono::seconds(1),[&] {return sw_job_.state==SwJob::due || sw_job_.state==SwJob::done;})) return 2;
        if(sw_job_.variable && sw_job_.waited_ns && (sw_job_.state==SwJob::due || (sw_job_.state==SwJob::done && !sw_job_.fault && !sw_job_.rejected)))
            sw_opening_.add(sw_job_.waited_ns,(sw_job_.late_slot?sw_job_.handed:sw_job_.slot).predictedDisplayTime);
        if(sw_job_.state==SwJob::due && sw_job_.variable && !spacewarp_variable::claims(cpu_time_ns(),std::max(sw_job_.waited_ns,sw_job_.open_ns),sw_job_.period)) ++spacewarp_old_slots;
        else if(sw_job_.state==SwJob::due && sw_job_.variable) {  // variable rate: the real frame is here before the generated one went out, so the open slot is its own
            spacewarp_due.store(false,std::memory_order_relaxed);
            sw_handed_frame_=sw_job_.slot;sw_handed_=true;sw_handed_wait_ns_=sw_job_.waited_ns;++spacewarp_claimed;sw_src_=1;if(sw_job_.after_queued) ++spacewarp_q_gen_dropped;
            const auto age=cpu_time_ns()-sw_job_.waited_ns;++spacewarp_claim_hist[age<=100'000?0u:age<1'000'000?1u:age<3'000'000?2u:age<5'000'000?3u:age<8'000'000?4u:5u];
            sw_job_.state=SwJob::idle;return 1;
        }
        if(sw_job_.state==SwJob::due) {l.unlock();submit_due_spacewarp_(true);l.lock();}  // no safe point came: now, before the real frame
        const SwJob job=sw_job_;sw_job_.state=SwJob::idle;
        l.unlock();
        const auto now=cpu_time_ns();
        if(job.fault) {sw_fail_(4548);spacewarp_skip=job.what;throw XrSessionFault(std::string("Spacewarp thread: ")+job.what+" "+std::to_string(job.result));}
        if(job.rejected) {sw_fail_(4549);spacewarp_skip=job.what;return 0;}
        if(job.held_late) {++spacewarp_late;++spacewarp_late_slot;return 0;}   // plan item 1: its slot is the hold's (quiesce_hold_ takes it)
        if(job.late_slot) {sw_vd_late_+=1;sw_handed_frame_=job.handed;sw_handed_=true;sw_handed_wait_ns_=job.waited_ns;sw_src_=3;++spacewarp_late;++spacewarp_late_slot;return 1;}
        if(job.submitted) {
            ++spacewarp_submitted;++spacewarp_thread_frames;(job.at_safe_point?spacewarp_safe_frames:spacewarp_fallback_frames)+=1;
            if(job.ended_ns && now>job.ended_ns) spacewarp_thread_lead_us=static_cast<std::uint64_t>((now-job.ended_ns)/1000);
        }
        return 0;
    }
    // v1420: no thread frame in flight from here on (resize, a fault, close): wait out a running one, drop one not started. A wait the
    // thread handed back (late slot) is dropped too: the next xrWaitFrame then follows a waited, never begun frame, as after any fault.
    // v1421: bounded (2 s): a thread whose xrWaitFrame does not come back must not hang a resize, a fault or the game's exit. false: still
    // in flight.
    // v1583 S2b (one thread on SteamVR): the slot after a generated frame, waited for here as soon as that frame went out and held for the
    // real frame (present() takes it instead of its own wait: the real frame then ends right at the slot's start, never late in an open one).
    // A real frame not here by 3/5 of the slot: the slot gets the last frame again (its images are still the last released: the real frame
    // releases its own only after it took a slot), then the next one is held, at most 3 times in a row. A call the render thread hands over
    // ends the hold first. Called with the job lock held.
    // 2026-12-07 (plan items 1/2): the slots are told apart by display time, not by counting waits. A slot before the real frame's (job.real_slot - T/2) is a fill: the last
    // frame again at once (SteamVR re-poses it for the head); the first one from there is held for the real frame. have: a slot this thread already waited for (the generated
    // job's late wait at the real slot, sw_pre_): it is held first, never parked. A job without real_slot (not pinned) holds as before (no fill).
    void note_slot_open_(std::int64_t from,std::int64_t ret,XrTime display) noexcept {if(ret-from>1'000'000) {sw_open_off_=ret-display;sw_open_known_=true;}}   // a wait that blocked returned at the slot's opening
    void hold_next_slot_(std::unique_lock<std::mutex>& l,bool have=false) {
        const SwJob last=sw_job_;const XrTime period=last.period>0?last.period:pacer_.base>0?pacer_.base:11'111'111;
        const XrTime real_slot=last.real_slot;
        XrFrameState f=have?sw_pre_:XrFrameState{XR_TYPE_FRAME_STATE};std::int64_t ret=have?sw_pre_ret_:0;
        XrTime prev=have?0:last.slot.predictedDisplayTime;   // the last slot this thread ended
        for(int holds=0;!sw_quit_;) {
            if(!have) {
                const bool fill_next=real_slot>0 && prev>0 && prev+period<real_slot-period/2;
                if(sw_call_state_!=0 || holds>=3 || (sw_no_hold_ && !fill_next)) return;
                sw_pre_state_=1;l.unlock();
                XrFrameWaitInfo w{XR_TYPE_FRAME_WAIT_INFO};f=XrFrameState{XR_TYPE_FRAME_STATE};XrResult r=XR_ERROR_RUNTIME_FAILURE;
                const auto from=cpu_time_ns();
                try {r=xrWaitFrame(session_,&w,&f);} catch(...) {}
                ret=cpu_time_ns();l.lock();
                if(XR_FAILED(r)) {sw_pre_state_=0;if(sw_q_.state==1 || sw_q_.state==2) queue_wait_failed_(r);sw_job_cv_.notify_all();return;}
                note_slot_open_(from,ret,f.predictedDisplayTime);
                if(sw_q_.state==1 || sw_q_.state==2) {sw_pre_=f;sw_pre_ret_=ret;queued_slot_(l,f,ret,last);return;}   // 2026-12-05 (step 2): a Present promised its frame to this slot
                sw_pre_=f;sw_pre_ret_=ret;
            }
            have=false;prev=f.predictedDisplayTime;
            const bool fill=real_slot>0 && f.predictedDisplayTime<real_slot-period/2;
            if(fill) ++spacewarp_fills;
            else {
                ++holds;sw_pre_state_=2;sw_job_cv_.notify_all();
                // held until the real frame takes it, or 3/5 of the slot from its opening (a late wait: the opening learned from the waits that blocked); once the Present
                // quiesces the hold (sw_no_hold_) the Present decides
                const auto opened=sw_open_known_?std::min<std::int64_t>(ret,f.predictedDisplayTime+sw_open_off_):ret;
                const auto deadline=opened+period*3/5;
                while(sw_pre_state_==2 && !sw_quit_ && sw_call_state_==0 && !sw_repeat_now_ && (sw_no_hold_ || cpu_time_ns()<deadline))
                    sw_job_cv_.wait_for(l,sw_no_hold_?std::chrono::nanoseconds(50'000'000):std::chrono::nanoseconds(std::max<std::int64_t>(deadline-cpu_time_ns(),1)));
                if(sw_pre_state_!=2) return;   // taken
            }
            sw_repeat_now_=false;sw_pre_state_=3;l.unlock();   // the last frame again in this slot (a waited slot is always begun and ended)
            // plan item 4: the slot's own extrapolation when there is one (slot j after the real frame: j = 2, 3; later slots the newest there is)
            int use=1;if(last.k>=3 && real_slot>0) {const XrTime from=real_slot-static_cast<XrTime>(last.k)*period;const auto j=static_cast<int>((f.predictedDisplayTime-from+period/2)/period);
                for(int jj=std::min(j,3);jj>=2;--jj) if(last.extra_ok>>jj&1u) {use=jj;break;}}
            const auto& views=use>1?last.extra_views[static_cast<std::size_t>(use)]:last.views;const auto& shown=use>1?last.extra_shown[static_cast<std::size_t>(use)]:last.shown;
            std::unique_lock<std::mutex> gt(sw_gt_mutex_);
            XrFrameBeginInfo begin{XR_TYPE_FRAME_BEGIN_INFO};bool ok=XR_SUCCEEDED(rt_timed_([&] {return xrBeginFrame(session_,&begin);}));
            if(ok) {
                XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
                projection.space=last.space;projection.viewCount=2;projection.views=views.data();
                std::array<const XrCompositionLayerBaseHeader*,12> list{};uint32_t n=0;
                list[n++]=reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection);
                for(const auto& q:last.layers) if(n<list.size()) list[n++]=q.header();
                XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};end.displayTime=f.predictedDisplayTime;end.environmentBlendMode=XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
                end.layerCount=n;end.layers=list.data();
                {auto wr=ret;if(sw_full_) {pre_end_(end,wr,2);f.predictedDisplayTime=end.displayTime;}}   /* v1720 */
                if(gt_active_()) gt_note_end_(cpu_time_ns());
                ok=XR_SUCCEEDED(rt_timed_([&] {return xrEndFrame(session_,&end);}));
                if(ok && observe_shown) observe_shown(f.predictedDisplayTime,shown,true);
            }
            gt.unlock();
            l.lock();sw_pre_state_=0;if(ok && use>1) ++spacewarp_extra_shown;if(ok) {++spacewarp_one_thread_repeats;sw_last_end_display_=f.predictedDisplayTime;}sw_job_cv_.notify_all();
            if(!ok) return;
        }
    }
    // 2026-12-05 (step 2, Fable 5.2 design). The queue is free again (lock held): the generated images that waited for the real frame's end go back to the
    // runtime now (their mirror copy ran in the Present, defer_release_; the release itself under the runtime-call lock), the payload goes.
    void queue_close_() noexcept {
        {std::lock_guard<std::mutex> rt(sw_rt_mutex_);
         for(UINT eye=0;eye<2;++eye) if(sw_q_.defer[eye]) {
            XrSwapchainImageReleaseInfo release{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
            if(!raw_release_image_ || XR_FAILED(raw_release_image_(chains_[eye],&release))) sw_fail_(4630);
            sw_q_.defer[eye]=false;}}
        sw_q_.items.clear();sw_q_.state=0;sw_q_.in_slot=false;
    }
    // (lock held) the thread's xrWaitFrame failed with a promise made: nobody is in the slot, so the promise goes (0, never 3: state 3 exists only inside queued_slot_)
    void queue_wait_failed_(XrResult r) noexcept {
        sw_fail_(4636);if(xr_result_session_fatal(r)) try {sw_inline_fault_="waited slot failed "+std::to_string(r);} catch(...) {}
        if(sw_q_.state==2) queue_close_();else sw_q_.state=0;
    }
    // Begin and End of one queued slot under the runtime-call lock (the Present's swapchain calls take it once a payload is out): the payload, or with
    // none the last frame again. `began`: the Begin worked.
    XrTime qbe_display_{};   /* v1720: the display time the End really carried (a renewal moves it) */
    XrResult queue_begin_end_(const XrFrameState& f,std::vector<SwQItem>* items,XrEnvironmentBlendMode blend,const SwJob& last,bool& began,std::array<bool,2> release={},std::int64_t wait_ret=0) noexcept {
        std::lock_guard<std::mutex> rt(sw_rt_mutex_);
        std::lock_guard<std::mutex> gt(sw_gt_mutex_);
        try {
            XrFrameBeginInfo begin{XR_TYPE_FRAME_BEGIN_INFO};const XrResult b=rt_timed_([&] {return xrBeginFrame(session_,&begin);});began=XR_SUCCEEDED(b);if(!began) return b;
            for(UINT eye=0;eye<2;++eye) if(release[eye]) {   // reserved slots: the shown frame's eye images (finished) go to the runtime right before its End
                XrSwapchainImageReleaseInfo r{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};if(!raw_release_image_ || XR_FAILED(raw_release_image_(chains_[eye],&r))) sw_fail_(4646);}
            std::array<const XrCompositionLayerBaseHeader*,16> list{};uint32_t n=0;XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
            if(items) {
                for(auto& it:*items) {
                    if(n>=list.size()) break;
                    if(it.kind==0) {it.proj.views=it.views.data();it.proj.next=nullptr;list[n++]=reinterpret_cast<const XrCompositionLayerBaseHeader*>(&it.proj);}
                    else {XrBaseOutStructure* chain=it.scaled?reinterpret_cast<XrBaseOutStructure*>(&it.scale):nullptr;
                        if(it.kind==2) it.layer.cylinder.next=chain;else it.layer.quad.next=chain;list[n++]=it.layer.header();}
                }
            } else {   // the last frame again in this slot
                projection.space=last.space;projection.viewCount=2;projection.views=last.views.data();
                list[n++]=reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection);
                for(const auto& q:last.layers) if(n<12) list[n++]=q.header();
            }
            XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};end.displayTime=f.predictedDisplayTime;end.environmentBlendMode=items?blend:XR_ENVIRONMENT_BLEND_MODE_OPAQUE;end.layerCount=n;end.layers=list.data();
            if(sw_full_) pre_end_(end,wait_ret,items?0:2);
            qbe_display_=end.displayTime;
            if(gt_active_()) gt_note_end_(cpu_time_ns());
            return rt_timed_([&] {sl_end_call_=cpu_time_ns();return xrEndFrame(session_,&end);});   // sl_end_call_: the slot spacing's reference (v1688)
        } catch(...) {return XR_ERROR_RUNTIME_FAILURE;}
    }
    // The thread, a slot a Present has promised its real frame to has opened (lock held, state 1 or 2): wait for the payload with the slot open (no Begin yet:
    // a frame stays open only for one Begin+End pair), up to 250 ms; then Begin and End it at the slot's actual display time, or with none (cancelled, timed
    // out) the last frame again, as every waited slot is begun and ended.
    void queued_slot_(std::unique_lock<std::mutex>& l,const XrFrameState& f,std::int64_t ret,const SwJob& last) {
        sw_pre_state_=3;sw_q_.in_slot=true;const bool ready=sw_q_.state==2;
        {const auto diff=sw_q_.predicted.predictedDisplayTime-f.predictedDisplayTime;const auto half=sw_q_.predicted.predictedDisplayPeriod/2;if(diff>half || diff<-half) ++spacewarp_q_pdt_miss;}
        const auto until=ret+250'000'000;
        while(sw_q_.state==1 && !sw_quit_ && cpu_time_ns()<until) sw_job_cv_.wait_for(l,std::chrono::milliseconds(20));
        const bool payload=sw_q_.state==2;std::vector<SwQItem> items;XrEnvironmentBlendMode blend=XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
        if(payload) {items=std::move(sw_q_.items);sw_q_.items.clear();blend=sw_q_.blend;}
        else {if(sw_q_.state==1) sw_q_.state=3;++spacewarp_q_cancelled;}
        l.unlock();
        bool began=false;qbe_display_=f.predictedDisplayTime;const XrResult r=queue_begin_end_(f,payload?&items:nullptr,blend,last,began,{},ret);
        const auto at=cpu_time_ns();const XrTime shown_d=qbe_display_;
        l.lock();
        const bool ok=XR_SUCCEEDED(r);
        if(!ok) {sw_fail_(4680);if(!began || xr_result_session_fatal(r)) try {sw_inline_fault_=std::string(began?"queued real frame ":"queued slot begin ")+std::to_string(r);} catch(...) {}}   // a waited slot that could not be begun: a session fault, as 4318
        if(payload) {
            if(ok) {sw_last_real_display_=shown_d;if(observe_real && sw_q_.rendered) observe_real(sw_q_.rendered,shown_d);sw_q_.end_fail_run=0;if(ready) ++spacewarp_q_same_slot;const auto ms=static_cast<double>(at-ret)/1e6;++spacewarp_q_wait_hist[ms<.5?0u:ms<2?1u:ms<4?2u:ms<8?3u:4u];}
            else {++spacewarp_q_end_failed;if(++sw_q_.end_fail_run>=3) sw_q_off_=true;}   // three rejected Ends in a row: the old one-thread path for the rest of the session
        } else if(ok && observe_shown) observe_shown(shown_d,last.shown,true);
        if(ok) sw_last_end_display_=shown_d;
        queue_close_();sw_pre_state_=0;sw_job_cv_.notify_all();
    }
    // The Present (take=true) and drain/stop (take=false): no hold from here on. A held slot goes to the real frame (sw_handed_, as a late
    // generated frame's wait) or, for drain, the thread ends it with the last frame. false: the thread did not settle within 1 s.
    // plan item 2: the display time a queued real frame is promised one period after. Pinned: the real grid (the last REAL frame's display + k periods; fills and generated Ends
    // move sw_last_end_display_, not this); otherwise the last End's (flow and variable: the next free slot)
    XrTime promise_after_() const noexcept {
        const auto real=sw_last_real_display_.load();const auto base=pacer_.base>0?pacer_.base:frame_.predictedDisplayPeriod;
        return sw_pinned_ && real>0 && pacer_.k>=2?real+(pacer_.k-1)*base:sw_last_end_display_.load();
    }
    bool quiesce_hold_(bool take,bool promise=false) noexcept {
        if(!sw_full_) return true;
        try {
            std::unique_lock<std::mutex> l(sw_job_mutex_);
            sw_no_hold_=true;sw_job_cv_.notify_all();
            // 2026-12-05 (step 2): the thread is still waiting for the slot after its last frame: promise this Present's real frame to it instead of
            // waiting for it (sw_q_mine_), posed for the predicted display time (the last frame's plus the period; the End uses the actual one)
            if(promise && take) {
                const auto base=pacer_.base>0?pacer_.base:frame_.predictedDisplayPeriod;const auto last_end=promise_after_();
                if(sw_pre_state_==1 && sw_q_.state==0 && sw_thread_alive_ && sw_call_state_==0 && last_end>0 && base>0 && last_end+base>frame_.predictedDisplayTime) {
                    sw_q_.predicted=frame_;sw_q_.predicted.type=XR_TYPE_FRAME_STATE;sw_q_.predicted.next=nullptr;sw_q_.predicted.predictedDisplayTime=last_end+base;sw_q_.predicted.predictedDisplayPeriod=base;
                    sw_q_.items.clear();sw_q_.defer={};sw_q_.state=1;sw_q_mine_=true;return true;}
            }
            if(!sw_job_cv_.wait_for(l,std::chrono::seconds(1),[&] {return (sw_pre_state_==0 || sw_pre_state_==2) || !sw_thread_alive_;})) return false;
            if(sw_pre_state_!=2) return true;
            if(take) {sw_handed_frame_=sw_pre_;sw_handed_=true;sw_handed_wait_ns_=sw_pre_ret_;sw_pre_state_=0;++spacewarp_one_thread_taken;if(!sw_src_) sw_src_=2;sw_job_cv_.notify_all();return true;}
            sw_repeat_now_=true;sw_job_cv_.notify_all();
            return sw_job_cv_.wait_for(l,std::chrono::seconds(1),[&] {return sw_pre_state_==0 || !sw_thread_alive_;});
        } catch(...) {return false;}
    }
    // v1583: a frame call made by the waiting thread on the render thread's behalf (one thread on SteamVR); the caller waits for it. The
    // job is idle here (present() collected it). Not in one-thread mode, or with no thread: the call itself.
    // 2026-12-07: every runtime Begin/End is timed; the longest since the last real frame tells the pinned cadence about a runtime hitch (FramePacer::pin_rt_stall)
    std::atomic<std::int64_t> sw_rt_max_ns_{};
    template<class F> XrResult rt_timed_(F&& f) {const auto from=cpu_time_ns();const XrResult r=f();const auto d=cpu_time_ns()-from;if(d>sw_rt_max_ns_.load(std::memory_order_relaxed)) sw_rt_max_ns_.store(d,std::memory_order_relaxed);return r;}
    template<class F> XrResult frame_call_(int kind,F&& f) {
        if(!sw_full_ || !sw_thread_alive_ || std::this_thread::get_id()==sw_thread_id_) return f();
        if(kind==2 && !sl_mode_ && gt_active_()) return gt_frame_call_(kind,f);   /* v1717: only End moves to the game thread; Wait+Begin stay on the frame thread (v1716 Begin there blocked ~89 ms after each generated End: SteamVR AlreadySubmitted) */
        std::unique_lock<std::mutex> l(sw_job_mutex_);
        const auto posted=cpu_time_ns();
        sw_call_=std::function<XrResult()>(std::forward<F>(f));sw_call_kind_=kind;sw_call_state_=1;sw_job_cv_.notify_all();
        if(!sw_job_cv_.wait_for(l,std::chrono::seconds(2),[&] {return sw_call_state_!=1 || !sw_thread_alive_;}) && sw_call_state_==1) {
            sw_call_state_=0;sw_call_={};++spacewarp_stuck;return XR_ERROR_RUNTIME_FAILURE;}   // never picked up: the session's recovery
        // plan item 3: the time this call waited for the frame thread to pick it up (behind its own wait or hold) is pacing, not the scene's work; the runtime's own time
        // running it (SteamVR's End, 1.6 ms mean) stays work: it is on the render thread's path every frame (left out, a 22 ms frame read as fitting 2 periods and missed 12 %)
        if(kind>0) sw_call_spent_ns_+=cpu_time_ns()-posted;
        sw_job_cv_.wait(l,[&] {return sw_call_state_==2 || (sw_call_state_==1 && !sw_thread_alive_);});   // in the runtime: as long as it takes
        if(sw_call_state_==1) {auto call=std::move(sw_call_);sw_call_state_=0;l.unlock();return call();}   // the thread stopped first
        sw_call_state_=0;return sw_call_result_;
    }
    // 2026-12-05 (step 2), the Present's side. Backpressure: the previous queued real frame has been ended (and its generated images released) before
    // this one starts; the only block the queue adds, and it triggers when the game outruns the display. false: the thread did not finish within 2 s.
    bool queue_backpressure_() noexcept {
        try {
            std::unique_lock<std::mutex> l(sw_job_mutex_);
            if(sw_q_.state==0) return true;
            ++spacewarp_q_backpressure;
            const bool ok=sw_job_cv_.wait_for(l,std::chrono::seconds(2),[&] {return sw_q_.state==0 || (sw_q_.state==3 && sw_pre_state_==0) || !sw_thread_alive_;});
            if(sw_q_.state!=0) queue_close_();   // an orphan (the thread left it) or a thread that never came back
            return ok;
        } catch(...) {return false;}
    }
    // The thread is waiting for the slot of the generated frame (job posted or waiting, not open yet): promise that slot to this real frame instead. The
    // thread drops the generated frame when its wait returns (spacewarp_q_gen_dropped). Posed for the job's target display time.
    bool queue_yield_() noexcept {
        try {
            std::lock_guard<std::mutex> l(sw_job_mutex_);
            if(sw_q_.state!=0 || !sw_thread_alive_ || sw_call_state_!=0 || sw_quit_) return false;
            if(sw_job_.state!=SwJob::posted && sw_job_.state!=SwJob::waiting) return false;
            const auto base=pacer_.base>0?pacer_.base:frame_.predictedDisplayPeriod;
            const auto last_end=promise_after_();if(!(base>0) || last_end<=0 || !(last_end+base>frame_.predictedDisplayTime)) return false;
            sw_q_.predicted=frame_;sw_q_.predicted.type=XR_TYPE_FRAME_STATE;sw_q_.predicted.next=nullptr;sw_q_.predicted.predictedDisplayTime=last_end+base;sw_q_.predicted.predictedDisplayPeriod=base;
            sw_q_.items.clear();sw_q_.defer={};sw_q_.state=1;sw_q_mine_=true;return true;
        } catch(...) {return false;}
    }
    // The real frame's End as a payload for the thread: the layers (projection, quads, cylinders, a quad's colour scale) copied by value. false: a layer
    // that cannot be copied, or the promise was cancelled: the thread repeats the last frame in that slot and this frame is not shown.
    // The End's layers copied by value (projection views, quads, cylinders, a quad's colour scale). false: a layer that cannot be copied.
    static bool copy_layers_(const XrFrameEndInfo& end,std::vector<SwQItem>& items) {
        items.clear();items.reserve(end.layerCount);
        for(uint32_t k=0;k<end.layerCount;++k) {
            const auto* h=end.layers[k];if(!h) continue;
            SwQItem it{};
            if(h->type==XR_TYPE_COMPOSITION_LAYER_PROJECTION) {
                const auto* p=reinterpret_cast<const XrCompositionLayerProjection*>(h);
                if(p->viewCount!=2 || !p->views) return false;
                it.kind=0;it.proj=*p;it.proj.next=nullptr;it.proj.views=nullptr;
                for(int e=0;e<2;++e) {it.views[static_cast<std::size_t>(e)]=p->views[e];it.views[static_cast<std::size_t>(e)].next=nullptr;}
            } else if(h->type==XR_TYPE_COMPOSITION_LAYER_QUAD || h->type==XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR) {
                const auto* next=static_cast<const XrBaseInStructure*>(h->next);
                if(next) {   // the comfort ring's colour scale: the one extension a layer of ours carries
                if(next->type!=XR_TYPE_COMPOSITION_LAYER_COLOR_SCALE_BIAS_KHR || next->next) return false;
                it.scale=*reinterpret_cast<const XrCompositionLayerColorScaleBiasKHR*>(next);it.scale.next=nullptr;it.scaled=true;
                }
                if(h->type==XR_TYPE_COMPOSITION_LAYER_QUAD) {it.kind=1;it.layer.quad=*reinterpret_cast<const XrCompositionLayerQuad*>(h);it.layer.quad.next=nullptr;}
                else {it.kind=2;it.layer.cylinder=*reinterpret_cast<const XrCompositionLayerCylinderKHR*>(h);it.layer.cylinder.next=nullptr;it.layer.is_cylinder=true;}
            } else return false;
            items.push_back(std::move(it));
        }
        return !items.empty() && items.size()<=16;
    }
    bool queue_real_(const XrFrameEndInfo& end) noexcept {
        try {
            const auto uncopyable=[this] {++spacewarp_q_uncopyable;if(++sw_q_uncopyable_run_>=3) sw_q_off_=true;return false;};   // Fable re-review N4
            std::vector<SwQItem> items;if(!copy_layers_(end,items)) return uncopyable();
            sw_q_uncopyable_run_=0;
            std::lock_guard<std::mutex> l(sw_job_mutex_);
            if(sw_q_.state!=1) return false;
            sw_q_.items=std::move(items);sw_q_.blend=end.environmentBlendMode;sw_q_.queued_ns=cpu_time_ns();sw_q_.state=2;sw_q_sent_=true;++spacewarp_q_queued;
            sw_job_cv_.notify_all();return true;
        } catch(...) {return false;}
    }
    // ---- 2026-12-08 reserved slots (stage 3) ----
    struct FenceStamps {   // when the own device finished a frame's copies, stamped by a waiter thread (the render thread never waits for it)
        Microsoft::WRL::ComPtr<ID3D11Fence> fence;HANDLE event{};std::thread waiter;std::atomic<bool> quit{false};
        struct S {std::atomic<std::uint64_t> value{};std::atomic<std::int64_t> at{};};std::array<S,8> s{};unsigned n{};
        explicit FenceStamps(ID3D11Fence* f):fence(f) {
            event=CreateEventW(nullptr,FALSE,FALSE,nullptr);if(!event || !fence) {fence.Reset();return;}
            waiter=std::thread([this] {while(!quit.load()) {WaitForSingleObject(event,100);const auto c=fence->GetCompletedValue();if(c==UINT64_MAX) break;const auto now=cpu_time_ns();
                for(auto& e:s) {const auto v=e.value.load();if(v && v<=c && !e.at.load()) e.at.store(now);}}});
        }
        ~FenceStamps() {quit=true;if(event) SetEvent(event);if(waiter.joinable()) waiter.join();if(event) CloseHandle(event);}
        FenceStamps(const FenceStamps&)=delete;FenceStamps& operator=(const FenceStamps&)=delete;
        void watch(std::uint64_t v) noexcept {if(!fence) return;auto& e=s[n++%s.size()];e.value.store(0);e.at.store(0);e.value.store(v);fence->SetEventOnCompletion(v,event);}   // an already reached value signals at once
        std::int64_t done_at(std::uint64_t v) const noexcept {for(const auto& e:s) if(e.value.load()==v) return e.at.load();return 0;}
    };
    std::unique_ptr<FenceStamps> sl_stamps_;
    static void nap_(std::int64_t ns) {   // a short sleep on the high-resolution timer (about 0.5 ms granularity), never the system tick
        static thread_local const HANDLE timer=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);
        LARGE_INTEGER due{};due.QuadPart=-std::max<std::int64_t>(ns,1000)/100;
        if(timer && SetWaitableTimer(timer,&due,0,nullptr,nullptr,FALSE)) WaitForSingleObject(timer,50);else SwitchToThread();
    }
    static void sleep_until_(std::int64_t at) {
        static thread_local const HANDLE timer=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);
        for(auto remaining=at-cpu_time_ns();remaining>0;remaining=at-cpu_time_ns()) {LARGE_INTEGER due{};due.QuadPart=-(remaining-1'000'000)/100;
            if(remaining>1'500'000 && timer && SetWaitableTimer(timer,&due,0,nullptr,nullptr,FALSE)) WaitForSingleObject(timer,50); else SwitchToThread();}
    }
    void slot_off_(const char* why) noexcept {if(!sl_off_.exchange(true)) sl_off_why_=why;}   // lock held: the safety net, one way for the session (the pinned path again)
    bool slot_finished_(const SlotFrame& f) const noexcept {   // its copies (eyes and overlays) done on the own device, or the lab's time reached
        if(f.ready) return cpu_time_ns()>=f.ready;
        return !f.copy || (sl_fence_ && sl_fence_->GetCompletedValue()>=f.copy);
    }
    // Held overlay images to the runtime (caller holds sw_rt_mutex_ or is the only runtime caller): `chain` set: that chain's (the Present, before it acquires
    // it again; waits for its copy, normally long done), else (the frame thread, each slot; leaving: all, waiting) every one whose copy is finished
    int slot_release_overlays_(XrSwapchain chain,bool wait) noexcept {   // the images released
        try {
            std::vector<SlotOverlay> go;
            {std::lock_guard<std::mutex> o(sl_ov_mutex_);if(sl_overlays_.empty()) return 0;
             const std::uint64_t done=sl_fence_?sl_fence_->GetCompletedValue():UINT64_MAX;
             for(auto it=sl_overlays_.begin();it!=sl_overlays_.end();) {if((chain?it->chain==chain:true) && (wait || it->copy<=done)) {go.push_back(*it);it=sl_overlays_.erase(it);} else ++it;}}
            for(const auto& g:go) {
                if(sl_fence_ && sl_fence_->GetCompletedValue()<g.copy) {++sl_ov_waits_;const auto until=cpu_time_ns()+50'000'000;while(sl_fence_->GetCompletedValue()<g.copy && cpu_time_ns()<until) {if(own_device_active_) own_.pump();SwitchToThread();}}
                XrSwapchainImageReleaseInfo r{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};if(!raw_release_image_ || XR_FAILED(raw_release_image_(g.chain,&r))) sw_fail_(4837);
                if(chain) ++sl_ov_by_present_;else ++sl_ov_by_thread_;
            }
            return static_cast<int>(go.size());
        } catch(...) {}
        return 0;
    }
    // The frame thread (lock held on entry and exit): one Wait/Begin/End per slot. The pending real frame goes in its reserved slot or later, never earlier,
    // once finished; the thread waits for it (or for the frame reserved for this slot, not posted yet) up to the cutoff, then shows the last frame again (a hole).
    void slot_loop_(std::unique_lock<std::mutex>& l) {
        sl_in_loop_=true;sw_job_cv_.notify_all();
        const HANDLE self=GetCurrentThread();const int was=GetThreadPriority(self);if(slot_priority) SetThreadPriority(self,THREAD_PRIORITY_ABOVE_NORMAL);   // design knob frame-thread-priority: the slot loop's wakeups must not wait behind the game's busy threads (lab: an 8 ms spacing sleep woke 15 ms late)
        struct Back {HANDLE h;int p;~Back() {SetThreadPriority(h,p);}} back{self,was};
        while(sl_mode_ && !sw_quit_) {
            int stage_q=-1;XrTime stage_slot=0;   // v1698 staged store (V1698-OVERNIGHT-PLAN.md): the next slot's generated frame goes into gen_out_ now, so only Begin + End sit between the wait and the submit
            if(slot_open_send() && gen_stores_on_() && sl_prev_d_ && sl_grid_.period>0) {const XrTime T0=sl_grid_.period,next=sl_prev_d_+T0;
                for(int q=0;q<kPools && stage_q<0;++q) {const auto& g=sl_gen_[static_cast<std::size_t>(q)];if(g.on && g.game_v && own_.game_done(g.game_v) && std::llabs(g.slot-next)<=T0/2 && !(sl_real_src_max_ && g.src && g.src<sl_real_src_max_) && !(q==sl_staged_q_ && sl_staged_slot_==g.slot)) {stage_q=q;stage_slot=g.slot;}}}
            l.unlock();
            if(stage_q>=0) {std::lock_guard<std::mutex> rt(sw_rt_mutex_);if(send_gen_store_(stage_q)) {sl_staged_q_=stage_q;sl_staged_slot_=stage_slot;++sl_staged_n_;} else sl_staged_q_=-1;}
            XrFrameWaitInfo wait{XR_TYPE_FRAME_WAIT_INFO};XrFrameState f{XR_TYPE_FRAME_STATE};XrResult r=XR_ERROR_RUNTIME_FAILURE;
            const auto from=cpu_time_ns();try {r=xrWaitFrame(session_,&wait,&f);} catch(...) {}
            const auto opened=cpu_time_ns();
            l.lock();const auto locked=cpu_time_ns();
            if(XR_FAILED(r)) {sw_fail_(4854);slot_off_("frame thread wait failed");if(xr_result_session_fatal(r)) try {sw_inline_fault_="slot wait failed "+std::to_string(r);} catch(...) {}break;}
            const XrTime d=f.predictedDisplayTime;XrTime T=sl_clock_.update(d,f.predictedDisplayPeriod);if(T<=0) T=sl_grid_.period;
            bool step_skip=false;if(sl_prev_d_ && T>0) {const auto step=d-sl_prev_d_;if(step>=T*3/2 && step<T*4) {++sl_skips_;step_skip=true;}}sl_prev_d_=d;   // the last End missed its refresh   // the refresh period, not SteamVR's per-frame throttle (headset v1683: 8.33/16.67 alternating)
            if(opened-from>1'000'000) sl_open_.add(opened,d);   // a wait that blocked returned at the slot's opening
            const std::int64_t learned=sl_open_.open(d),open=learned?std::min(learned,opened):opened;
            sl_grid_.display=d;sl_grid_.period=T;sl_grid_.open_off=open-d;sl_grid_.cutoff_pct=slot_cutoff_now_();
            const std::int64_t cutoff=slot_open_send()?std::max(opened,std::min(open+T*slot_cutoff_now_()/100,open+T-sl_end_cost_.pct(90)-T/8)):std::max(opened,open+T*slot_cutoff_now_()/100);   /* v1698: the in-slot wait only as long as the End, at the cost this runtime has shown (p90 of the last 64), still returns 7/8 of a refresh after the opening (SteamVR: a later submit skips its refresh; v1698 with no wait at all: sim 12 % of real frames a slot late vs 0.06 %) */   // v1698 submit at open (docs/research/V1698-OVERNIGHT-PLAN.md): no in-slot poll, what is finished at the wait's return is shown
            sw_job_cv_.notify_all();
            const auto mine=[&] {return sl_pending_on_ && sl_pending_.slot<=d+T/2;};
            const auto gen_ready=[&](const SlotGen& g) {return g.game_v?own_.game_done(g.game_v):g.ready?cpu_time_ns()>=g.ready:(!g.copy || (sl_fence_ && sl_fence_->GetCompletedValue()>=g.copy));};
            const auto gen_here=[&](bool finished) {for(int q=0;q<kPools;++q) {const auto& g=sl_gen_[static_cast<std::size_t>(q)];if(g.on && g.slot>d-T/2 && g.slot<=d+T/2 && gen_ready(g)==finished) return q;}return -1;};
            const auto gen_row=[&](const SlotGen& g,int shown_) {sl_trace_("G",g.slot,g.posted,g.copy && sl_stamps_?sl_stamps_->done_at(g.copy):g.ready,d,g.m*10+shown_);};   // v1693: when each generated frame finished vs its slot
            for(auto& g:sl_gen_) if(g.on && g.slot<=d-T/2) {gen_row(g,0);++sl_drop_[gen_ready(g)?1:0];g.on=false;++sl_gen_dropped_;}
            for(auto& g:sl_gen_) if(g.on && sl_real_src_max_ && g.src && g.src<sl_real_src_max_) {g.on=false;++sl_gen_dropped_;++sl_gen_drop_order_;}   /* v1713: a real frame newer than this generated one was shown: it would go backwards */
            if(sl_staged_q_>=0 && !sl_gen_[static_cast<std::size_t>(sl_staged_q_)].on) sl_staged_q_=-1;   // v1698 staged store: its slot passed unshown   // its slot is gone: dropped (its image goes back once finished; no End shows it)
            const auto reserved_here=[&] {if(sl_pending_on_) return false;for(const auto& g:sl_guess_) if(g.slot>sl_posted_slot_+T/2 && g.slot>d-T/2 && g.slot<=d+T/2) return true;return false;};
            while(((mine() && !slot_finished_(sl_pending_)) || reserved_here() || (gen_here(false)>=0 && !(mine() && slot_finished_(sl_pending_)))) && cpu_time_ns()<cutoff && sl_mode_ && !sw_quit_) {l.unlock();nap_(std::min<std::int64_t>(250'000,cutoff-cpu_time_ns()));l.lock();}   // fences and clocks never notify: a timed poll (a cv wait_for rounds to the system timer, up to 15.6 ms)
            bool show=(mine() || (slot_late_bind && sl_pending_on_)) && slot_finished_(sl_pending_);int gq=gen_here(true);
            if(!show && gq<0 && slot_open_send() && sl_last_on_ && sl_last_pool_>=0 && sl_staged_q_>=0 && sl_gen_[static_cast<std::size_t>(sl_staged_q_)].on && sl_gen_[static_cast<std::size_t>(sl_staged_q_)].slot==sl_staged_slot_) gq=sl_staged_q_;   // v1698 staged store: gen_out_ now shows the staged frame, so a hole shows it (a slot early) rather than the older generated frame
            bool drop_real=false;if(show && gq>=0 && sl_pending_.slot<=d-T/2) {show=false;drop_real=true;}
            if(slot_early_real && !show && gq<0 && sl_rep_run_>=1 && sl_pending_on_ && slot_finished_(sl_pending_) && sl_pending_.slot<=d+T+T/2) {show=true;++sl_early_shown_;}   // v1708: this slot would be a second hold and the next real frame is done: show it now   // a late real frame against the frame generated for this slot: the newer one
            const auto waited=cpu_time_ns();
            std::int64_t slept=0,relock=0;
            if(sl_last_end_) {l.unlock();const auto a=cpu_time_ns();   /* v1699: SteamVR's rule (v1453 broke the session; headset 2026-11-21 5,186 refused views): never two End
                calls within 3/4 period. v1698 dropped the whole spacing sleep (lab: 43-70 such pairs per 10 s after an End late in its slot); send at open keeps
                that minimum, v1697 also its T/4 after the last completion */
                sleep_until_(slot_open_send()?sl_last_end_+T*3/4+200000:std::max<std::int64_t>(sl_last_end_+T*3/4+200000,sl_last_done_+T/4));const auto b=cpu_time_ns();l.lock();slept=b-a;relock=cpu_time_ns()-b;}
            const auto spaced=cpu_time_ns();   // never two Ends within 3/4 period (one compositor frame): after a late End the next waits a little
            std::vector<SwQItem> items;XrEnvironmentBlendMode blend=XR_ENVIRONMENT_BLEND_MODE_OPAQUE;std::array<bool,2> release{};XrTime shown=0,rendered=0;int lab_kind=0;
            std::array<std::uint64_t,2> psrc{};int pk=-1;bool gen_failed=false;std::array<ID3D11Texture2D*,2> snap{},mir{};bool via_out=false,fresh=false;   // v1697: the shown real frame's eyes (snapshot after its End); a repeat of it sent as a fresh image
            const auto late_place=[](std::vector<SwQItem>& v,const std::array<SlotLate,2>& late,double lead) {   // a real frame's views re-placed for `lead` s after its slot
                bool moved=false;for(auto& it:v) if(it.kind==0) for(UINT e=0;e<2;++e) if(late[e].ok) {it.views[e].pose=slot_late_pose_(late[e],lead);moved=true;}
                return moved;};
            if(show) {items=sl_pending_.items;blend=sl_pending_.blend;release=sl_pending_.held;shown=sl_pending_.slot;psrc=sl_pending_.src;pk=shown<=d-T/2?2:shown>d+T/2?1:0;rendered=sl_pending_.rendered;if(slot_real_via_out && slot_open_send() && gen_stores_on_() && gen_out_) mir=sl_pending_.mirror;if(slot_fresh_repeats && delivery_variant!=1 && !slot_open_send()) snap=sl_pending_.mirror;
                const bool late_move=slot_late_move && d>shown+T/2;   // shown a slot or more late: moved on to the slot it shows at
                if(late_move && late_place(items,sl_pending_.late,static_cast<double>(d-shown)*1e-9)) ++sl_late_moved_;
                if(observe_shown && sl_pending_.late[0].have) {   // the lab: the world as shown, at the display time it is shown for
                    const auto& k=sl_pending_.late[0];const double lead=late_move?static_cast<double>(d-shown)*1e-9:0.;
                    SwRigid L;if(k.ok) {const auto share=[](double x,double span) {return span>1e-4?std::clamp(x/span,-slot_late_reach,slot_late_reach):0.;};
                        L=sw_turn_split(k.step.power_at(share(k.walk_off+lead,k.walk_span),k.c),k.step.power_at(share(k.turn_off+lead,k.turn_span),k.c),k.c);}
                    observe_shown(d,L*k.O,false);}}
            else if(gq>=0) {const auto& g=sl_gen_[static_cast<std::size_t>(gq)];items=g.items;blend=g.blend;shown=g.slot;psrc={g.src,g.src};pk=3;}
            else if(sl_last_on_) {
                if((sl_last_pool_>=0 || sl_last_via_out_) && !gen_out_rec_.items.empty() && gen_out_rec_.slot!=sl_last_.slot) {   /* v1711: gen_out_ holds another generated frame (a staged one whose slot passed, or a later one): repeat that one, its own views with its image, never the older frame's views over it */
                    sl_last_.items=gen_out_rec_.items;sl_last_.blend=gen_out_rec_.blend;sl_last_.slot=gen_out_rec_.slot;sl_last_.late=gen_out_rec_.late;sl_last_.base=gen_out_rec_.base;sl_last_.src={gen_out_rec_.src,gen_out_rec_.src};++gen_out_fixups_;sl_last_pool_=gen_out_real_?-1:gen_out_q_;sl_last_via_out_=gen_out_real_;}
                psrc=sl_last_.src;pk=sl_last_pool_>=0?5:4;
                {bool near_gen=false;for(const auto& o:sl_gen_) if(o.on && o.slot>d-T/2 && o.slot<=d+T/2) near_gen=true;++sl_freeze_[gen_here(false)>=0?0:(sl_pending_on_ && slot_finished_(sl_pending_) && sl_pending_.slot>d+T/2)?1:!near_gen?2:3];}items=sl_last_.items;blend=sl_last_.blend;lab_kind=sl_last_pool_>=0?5:3;fresh=sl_last_pool_<0 && rep_ok_ && rep_slot_==sl_last_.slot && slot_fresh_repeats && delivery_variant!=1 && !slot_open_send();
                if(slot_late_move && d>sl_last_.slot+T/2 && (slot_replace || sl_last_pool_>=0 || sl_rep_run_+1>=slot_hold_move_from)) {   // v1708: repeats from run position slot_hold_move_from on are moved (1 = every repeat: the lab showed 2 makes the first-to-second jump)
                    bool moved=false;
                    if(sl_last_pool_<0) moved=late_place(items,sl_last_.late,static_cast<double>(d-sl_last_.slot)*1e-9);
                    else {const double lead_from=static_cast<double>(sl_last_.slot-sl_last_.base)*1e-9,lead_to=static_cast<double>(d-sl_last_.base)*1e-9;   // its image is placed for its own slot
                        for(auto& it:items) if(it.kind==0) for(UINT e=0;e<2;++e) if(sl_last_.late[e].ok) {it.views[e].pose=slot_rel_pose_(sl_last_.late[e],lead_from,lead_to,it.views[e].pose);moved=true;}}
                    if(moved) ++sl_hole_moved_;}}
            if(drop_real) {release=sl_pending_.held;}   // its eyes go back unseen (this End shows the pool's images)
            bool gen_flight=false;for(const auto& g:sl_gen_) if(g.on && !gen_ready(g)) gen_flight=true;
            l.unlock();
            bool began=false;const SwJob none{};const auto t0=cpu_time_ns();
            int ov_now=0;{std::lock_guard<std::mutex> rt(sw_rt_mutex_);ov_now=slot_release_overlays_(XR_NULL_HANDLE,false);   // stage 4: finished overlay images, before the End
             if(!show && gq>=0 && sl_gen_[static_cast<std::size_t>(gq)].game_v && !(slot_open_send()?(gq==sl_staged_q_ && sl_gen_[static_cast<std::size_t>(gq)].slot==sl_staged_slot_?(++sl_staged_used_,true):(++sl_staged_miss_,send_gen_store_(gq))):send_gen_store_(gq))) {   // v1698: a miss (finished after the loop top) is copied here as before, so gen_out_ always ends on the shown image   // v1694: the store into the runtime's image now
                 gen_failed=true;items.clear();psrc={};pk=-1;if(sl_last_on_ && sl_last_pool_<0 && !(sl_last_via_out_ && !gen_out_real_)) {items=sl_last_.items;blend=sl_last_.blend;psrc=sl_last_.src;pk=4;}
                 else if(!gen_out_rec_.items.empty()) {items=gen_out_rec_.items;blend=gen_out_rec_.blend;psrc={gen_out_rec_.src,gen_out_rec_.src};pk=5;++gen_out_fixups_;}}   // not copied: the last real frame, else the frame gen_out_ holds with its own views (never a black End)   // not copied: the last real frame (gen_out_ holds an older image)
             /* v1697 (headset v1688-v1696: a view from another angle flashing several times a second in slot mode only, never pinned): a repeated
                real frame named its eye chains again while the next real frame's images were acquired and held. OpenXR shows the last released
                image; whether SteamVR does with a newer image acquired is unverified. Now the repeat goes out as a fresh image: the shown frame's
                snapshot copied into gen_out_ and released before this End. build/slot-old-repeats: as before. */
             if(fresh) {if(send_store_(rep_store_,sl_last_.src[0])) {for(auto& it:items) if(it.kind==0) for(UINT e=0;e<2;++e) {auto& si=it.views[e].subImage;si.swapchain=gen_out_;si.imageRect.offset.x+=static_cast<std::int32_t>(e*width_);si.imageArrayIndex=0;}++sl_fresh_repeats_;}
                        else ++sl_fresh_fail_;}
             if(show && mir[0] && mir[1] && send_real_(mir,psrc[0])) {name_out_(items);via_out=true;++sl_real_via_out_;}}   /* v1713: every End names gen_out_ (SteamVR: another chain than the last End costs ~3 ms more) */
            if(pk>=0 && !items.empty() && (psrc[0] || psrc[1])) {const auto k=static_cast<std::size_t>(pk);bool names=false;
                for(const auto& it:items) if(it.kind==0) for(const auto& v:it.views) if(v.subImage.swapchain==gen_out_) names=true;
                ++sl_pc_[0][k];if(psrc[0]!=psrc[1]) ++sl_pc_[1][k];if(names && gen_out_src_!=psrc[0]) ++sl_pc_[2][k];}
            lab_slot_kind.store(show?1:gq>=0?20+sl_gen_[static_cast<std::size_t>(gq)].m*10+sl_gen_[static_cast<std::size_t>(gq)].pool:lab_kind?lab_kind:6);const auto end_t0=cpu_time_ns();const XrResult e=queue_begin_end_(f,&items,blend,none,began,release);lab_slot_kind.store(0);
            const auto t1=cpu_time_ns();
            {const double ms=static_cast<double>(t1-end_t0)*1e-6;const int bin=ms<1?0:ms<2?1:ms<3?2:ms<5?3:ms<8?4:5;++sl_end_hist_[static_cast<std::size_t>(((show?0:gq>=0?1:2)*2+(gen_flight?1:0))*6+bin)];}
            if(pk>=0) {const auto k=static_cast<std::size_t>(pk);if(t1-open>T) ++sl_pc_[3][k];if(step_skip) ++sl_pc_[4][k];}
            if(show) {rep_ok_=false;if(snap[0] && snap[1] && XR_SUCCEEDED(e) && rep_store_.on_own) {   // v1697: the shown real frame for its repeats (after the End: never in front of it)
                // ponytail: the mirror is read just after its release; the game device redraws it only after reacquiring it, two frames on
                std::lock_guard<std::mutex> rt(sw_rt_mutex_);rep_ok_=own_.copy_region(rep_store_.on_own.Get(),0,snap[0])!=0 && own_.copy_region(rep_store_.on_own.Get(),width_,snap[1])!=0;rep_slot_=shown;if(rep_ok_) ++sl_rep_snaps_;}}
            l.lock();sl_last_end_=slot_space_from_start && sl_end_call_>=t0?sl_end_call_:t1;
            if(sl_last_done_ && t1-sl_last_done_<T/2) ++sl_close_ends_;sl_last_done_=t1;   // review (Fable 5.2): completions under T/2 apart
            if(sl_end_call_>=t0) {auto& k=sl_kind_end_[show?0u:gq>=0?1u:2u];++k[0];k[1]+=static_cast<std::uint64_t>((t1-sl_end_call_)/1000);if(t1-sl_end_call_>T/2) ++k[2];
                auto& o=sl_end_ov_[show?0u:gq>=0?1u:2u][ov_now>0?1u:0u];++o[0];o[1]+=static_cast<std::uint64_t>((t1-sl_end_call_)/1000);}   /* v1699: SteamVR's End by kind and overlay images released before it (headset v1697: real 3.5, generated 2.4, repeat 1.6 ms; does each new image cost a copy?) */
            if(sl_end_call_>=t0) {const std::int64_t sd=std::max<std::int64_t>(t1-open,0);   /* as SteamVR counts it: the End's return after the slot OPENED (learned), so a thread that reached its wait late counts too */++sl_sub_hist_[static_cast<std::size_t>(std::min<std::int64_t>(sd/250'000,80))];++sl_sub_n_;if(sd>3'000'000) ++sl_sub_over3_;sl_sub_max_ns_=std::max(sl_sub_max_ns_,sd);sl_end_cost_.add(t1-sl_end_call_);   // v1698 submit at open (docs/research/V1698-OVERNIGHT-PLAN.md)
                const std::int64_t sg[4]{opened-open,t0-opened,sl_end_call_-t0,t1-sl_end_call_};   /* [the wait returned after the opening (came late), -> Begin call, Begin -> End call, End call] */for(int i=0;i<4;++i) sl_stage_sum_us_[i]+=static_cast<std::uint64_t>(std::max<std::int64_t>(sg[i],0)/1000);}
            if(sl_end_call_>=t0) {sl_pre_us_sum_+=static_cast<std::uint64_t>((sl_end_call_-t0)/1000);sl_call_us_sum_+=static_cast<std::uint64_t>((t1-sl_end_call_)/1000);++sl_split_n_;}   // end_us = before the call + the call
            /* v1688 (headset v1687 trace): the spacing counts from the End call (its start). From its
               completion, with SteamVR's End costing 3.6 ms, Ends were >= 6.25 + 3.6 ms apart, slower than the 8.33 ms refresh: each End 2 ms later
               in its slot until one missed the deadline (a sawtooth, one refresh in four missed, the late frames a refresh off). */
            {const std::int64_t st[5]{opened-open,locked-opened,waited-locked,spaced-waited,t1-spaced};if(t1-open>T*9/10) {for(int i=0;i<5;++i) sl_stage_max_[static_cast<std::size_t>(i)]=std::max(sl_stage_max_[static_cast<std::size_t>(i)],st[i]/1000);sl_stage_max_[5]=std::max(sl_stage_max_[5],relock/1000);sl_stage_max_[6]=std::max(sl_stage_max_[6],slept/1000);}}
            const auto us=static_cast<std::uint64_t>(std::max<std::int64_t>(t1-t0,0)/1000);sl_end_us_sum_+=us;sl_end_us_max_=std::max(sl_end_us_max_,us);
            sl_after_open_us_max_=std::max(sl_after_open_us_max_,static_cast<std::uint64_t>(std::max<std::int64_t>(t1-open,0)/1000));
            ++sl_c_.slots;++sl_win_slots_;const std::array<std::uint64_t,3> tex{psrc[0],psrc[1],t1-open>T?1u:0u};   /* S rows: source ids of both eyes, End late */
            if(drop_real) {sl_held_={};sl_pending_on_=false;++sl_real_dropped_;}
            if(!show && gq>=0) {   // the generated frame for this slot
                auto& g=sl_gen_[static_cast<std::size_t>(gq)];gen_row(g,1);if(!gen_failed) {sl_last_.items=g.items;sl_last_.blend=g.blend;sl_last_.slot=g.slot;sl_last_.late=g.late;sl_last_.base=g.base;sl_last_.src={g.src,g.src};sl_last_on_=true;sl_last_pool_=gq;sl_last_via_out_=false;}g.on=false;++sl_gen_shown_;if(observe_shown && XR_SUCCEEDED(e)) observe_shown(d,g.shown,true);
                for(auto& o:sl_gen_) if(o.on && o.slot<=d+T/2) {++sl_drop_[2];o.on=false;++sl_gen_dropped_;}
            }
            if(sl_staged_q_>=0 && !sl_gen_[static_cast<std::size_t>(sl_staged_q_)].on) sl_staged_q_=-1;   // v1698 staged store: shown or dropped
            if(show) {
                sl_held_={};sl_last_pool_=-1;sl_last_via_out_=false;gen_out_real_=false;
                for(auto& o:sl_gen_) if(o.on && o.slot<=shown+T/2) {++sl_drop_[3];o.on=false;++sl_gen_dropped_;}
                if(sl_pending_on_ && sl_pending_.slot==shown) {sl_pending_.base=sl_pending_.slot;sl_last_=std::move(sl_pending_);sl_last_on_=true;sl_pending_on_=false;
                    if(via_out) {name_out_(sl_last_.items);gen_out_rec_=SlotGen{};gen_out_rec_.slot=sl_last_.slot;gen_out_rec_.items=sl_last_.items;gen_out_rec_.blend=sl_last_.blend;gen_out_rec_.late=sl_last_.late;gen_out_rec_.base=sl_last_.base;gen_out_rec_.src=sl_last_.src[0];gen_out_real_=true;sl_last_via_out_=true;}}
                if(via_out && !sl_last_via_out_) gen_out_rec_={};
                if(XR_SUCCEEDED(e)) sl_real_src_max_=std::max({sl_real_src_max_,psrc[0],psrc[1]});
                ++sl_c_.real_shown;if(shown>d-T/2) ++sl_c_.on_time;else ++sl_c_.late;
                if(XR_SUCCEEDED(e)) {sw_last_real_display_=d;if(observe_real && rendered) observe_real(rendered,d);}
            } else if(gq>=0) {} else {++sl_c_.holes;const auto missed_before=sl_missed_;if(sl_pending_on_ && sl_pending_.slot<=d+T/2) {++sl_missed_;++sl_win_missed_;} else for(const auto& g:sl_guess_) if(g.slot>sl_posted_slot_+T/2 && g.slot>d-T/2 && g.slot<=d+T/2) {++sl_missed_;++sl_win_missed_;break;}
                sl_trace_("S",d,cpu_time_ns(),sl_pending_on_?sl_pending_.slot:0,sl_posted_slot_,sl_missed_!=missed_before?4:3,false,&tex);}
            sl_rep_run_=(show||gq>=0)?0:sl_rep_run_+1;
            if(show) sl_trace_("S",d,cpu_time_ns(),shown,sl_posted_slot_,shown>d-T/2?0:1,false,&tex);else if(gq>=0) sl_trace_("S",d,cpu_time_ns(),0,sl_posted_slot_,2,false,&tex);   // missed: its frame was reserved here, not ready
            if(!began || xr_result_session_fatal(e)) {sw_fail_(4902);try {sw_inline_fault_=std::string(began?"slot end ":"slot begin ")+std::to_string(e);} catch(...) {}slot_off_("a frame call failed");}
            else if(XR_SUCCEEDED(e)) {sl_end_fail_run_=0;sw_last_end_display_=d;}
            else if(++sl_end_fail_run_>=3) slot_off_("three Ends failed in a row");
            if(!sl_win_from_) sl_win_from_=t1;
            if(t1-sl_win_from_>=3'000'000'000) {if(sl_win_missed_*5>sl_win_slots_ && sl_c_.real_shown) {if(++sl_trips_>=3) slot_off_("over 20 % of slots missed for 3 s, 3 times");else {sl_cool_until_=t1+5'000'000'000;++sl_cool_leaves_[0];}}sl_win_from_=t1;sl_win_holes_=sl_win_slots_=sl_win_missed_=0;}
            if(sl_fc_.frame_interval()>0 && sl_fc_.frame_interval()<T*5/4) {if(!sl_fast_from_) sl_fast_from_=t1;else if(t1-sl_fast_from_>=2'000'000'000) {sl_fast_from_=0;sl_cool_until_=t1+5'000'000'000;++sl_cool_leaves_[1];}} else sl_fast_from_=0;   // v1701: the game keeps up with the refresh: nothing to reserve
            sw_job_cv_.notify_all();
        }
        sl_in_loop_=false;sw_job_cv_.notify_all();
    }
    // The Present after the one whose End started the mode (and every one in it): this frame's slot (its reservation, or the first it can reach) and the
    // faster-than-display sleep (rule 6); the forecast learns from the frames posted before.
    XrFrameState slot_frame_state_(std::int64_t start) {
        std::unique_lock<std::mutex> l(sw_job_mutex_);
        const XrTime T=sl_grid_.period;
        for(auto& p:sl_sent_) if(!p.learned) {   // finished times: GPU lag and the miss of the slot's forecast
            const std::int64_t done=p.ready?p.ready:sl_stamps_?sl_stamps_->done_at(p.copy):0;if(!done) continue;
            p.learned=true;sl_fc_.lag.add(done-p.start-p.blocked);sl_trace_("F",p.slot,p.start,done,p.blocked,0);
            for(const auto& g:sl_guess_) if(g.forecast && g.slot>p.slot-T/2 && g.slot<=p.slot+T/2) {sl_fc_.note_miss(done-g.forecast,T);break;}
        }
        if(sl_prev_start_) sl_fc_.interval.add(start-sl_prev_start_-sl_blocked_ns_);sl_prev_start_=start;sl_blocked_ns_=0;
        const auto now=cpu_time_ns();const auto lag=sl_fc_.lag.size()?sl_fc_.gpu_lag():T;
        const XrTime reach=sl_grid_.first_slot(now+lag,sl_posted_slot_);
        XrTime slot=0;
        if(const XrTime r=rendered_display_times_[0];r>0) {const auto snapped=sl_grid_.snap(r);bool booked=false;
            for(const auto& g:sl_guess_) if(g.present && g.slot>snapped-T/2 && g.slot<=snapped+T/2) {booked=true;sl_depth_=static_cast<int>(std::clamp<std::uint64_t>(present_count_-g.present,1,4));break;}
            // kept only when slot pacing booked it (headset/lab 2026-12-08: the first frames after a menu were located by the old pacer, several periods
            // ahead; keeping their time booked them 58 ms out and the next Present waited for them): anything else shows at the first slot it can make
            if(booked && !slot_late_bind && snapped>sl_posted_slot_+T/2 && snapped>=reach-2*T && snapped<=reach+8*T) slot=snapped;}   /* late bind: the first slot it can make at its Present (reach), redrawn for it */   // how many Presents a located frame takes to come back (the game: 2)   // kept: a late frame shows a slot late, never earlier
        const bool unres=!slot;if(!slot) {slot=reach;++sl_unreserved_;}
        sl_trace_("R",start,reach,slot,sl_fc_.frame_interval(),unres?1:0,true);
        const auto z=slot_schedule::present_sleep(sl_fc_,sl_grid_,now,slot);
        XrFrameState f{XR_TYPE_FRAME_STATE};f.predictedDisplayTime=slot;f.predictedDisplayPeriod=T;f.shouldRender=XR_TRUE;
        l.unlock();
        if(z>0) {sleep_until_(now+z);++sl_c_.present_sleeps;sl_sleep_us_sum_+=static_cast<std::uint64_t>(z/1000);sl_blocked_ns_+=z;}
        return f;
    }
    // Rule 2: the slot of the frame located now (submitted two Presents later): the first one that closes after its forecast plus the guard, after the last reservation
    XrTime slot_reserve_(std::int64_t now,XrTime this_slot) {
        std::lock_guard<std::mutex> l(sw_job_mutex_);
        const XrTime s=slot_schedule::reserve(sl_fc_,sl_grid_,now,std::max(sl_reserved_,this_slot),sl_depth_);
        sl_reserved_=s;sl_guess_[sl_guess_n_++%sl_guess_.size()]={s,sl_fc_.interval.size()?sl_fc_.ready(now,sl_depth_):0,present_count_};++sl_c_.reserved;
        return s;
    }
    // Stage 6: the real frame shown at its reserved slot, but drawn at the game's own time: its play space is moved along the display-time lines (the
    // turn by real time, the walk by game time, as adaptive spacewarp's re-place) and the move goes into the projection views' poses (the compositor
    // turns the image; no GPU work, the held images stay as they are). A cut (teleport, snap turn, load) or a frame gap: as drawn.
    template<class V> void slot_replace_(V& views) noexcept {
        const auto& c0=rendered_cameras_[0].clock;const double at=static_cast<double>(frame_.predictedDisplayTime)*1e-9,per=static_cast<double>(sl_grid_.period)*1e-9;
        if(c0.valid) {sw_turn_line_.add(c0.global,at,per);sw_walk_line_.add(c0.game,at,per);} else {sw_turn_line_.reset();sw_walk_line_.reset();}
        const auto share=[](double x,double span) {return span>1e-4?std::clamp(x/span,-2.,2.):0.;};
        for(UINT eye=0;eye<2;++eye) {
            const auto& cam=rendered_cameras_[eye];
            const SwRigid S=sw_from_world_camera({cam.pose.position.x,cam.pose.position.y,cam.pose.position.z},
                {{{cam.pose.basis[0].x,cam.pose.basis[0].y,cam.pose.basis[0].z},{cam.pose.basis[1].x,cam.pose.basis[1].y,cam.pose.basis[1].z},{cam.pose.basis[2].x,cam.pose.basis[2].y,cam.pose.basis[2].z}}});
            const SwRigid O=S*sw_from_pose(rendered_views_[eye].pose).inverse();
            auto& h=sl_play_[eye];SwRigid L;bool ok=false;sl_late_[eye]=SlotLate{};sl_late_[eye].have=true;sl_late_[eye].O=O;
            if((slot_replace||slot_hold_move) && h.valid && h.frame+1==alternate_frame && cam.clock.valid && h.clock.valid) {
                const SwRigid step=O*h.O.inverse();
                if(step.step_at(S.t)<.5 && step.angle()<25*3.14159265358979/180) {
                    L=sw_turn_split(step.power_at(share(sw_walk_line_.off,cam.clock.game-h.clock.game),S.t),step.power_at(share(sw_turn_line_.off,cam.clock.global-h.clock.global),S.t),S.t);ok=true;
                    sl_late_[eye]={true,true,O,step,cam.clock.game-h.clock.game,cam.clock.global-h.clock.global,sw_walk_line_.off,sw_turn_line_.off,S.t,views[eye].pose};ok=slot_replace;}
            }
            h={true,O,cam.clock,alternate_frame};
            if(ok) {views[eye].pose=sw_to_pose(O.inverse()*L.inverse()*O*sw_from_pose(views[eye].pose));if(eye==1) ++sl_replaced_;}
        }
    }
    // The generation pass's play history (sw_play_) gets this real frame when no pass runs for it, so the next frame's generated slots see one
    // continuous history (the pass itself adds its frame; without this a frame without a gap broke the line and the walk step)
    void slot_note_play_(XrTime display) noexcept {
        for(UINT eye=0;eye<2;++eye) {const auto& p=sl_play_[eye];if(!p.valid || p.frame!=alternate_frame) continue;
            auto& hist=sw_play_[eye];for(unsigned k=3;k>0;--k) hist[k]=hist[k-1];hist[0]={true,p.O,display,alternate_frame,p.clock};}
    }
    // Rule 4: the slots between this real frame's and the next one's reservation (already made) get a generated frame each, at most 2, into a free pool pair
    void slot_generate_(const XrFrameEndInfo& end,XrTime slot) noexcept {
        try {
            XrTime next=0,T=0;std::array<bool,kPools> busy{};
            {std::lock_guard<std::mutex> l(sw_job_mutex_);T=sl_grid_.period;
             for(const auto& g:sl_guess_) if(g.slot>slot+T/2 && (!next || g.slot<next)) next=g.slot;
             if(!next && T>0) {const auto iv=sl_fc_.frame_interval();if(iv>T*5/4) next=slot+std::clamp<std::int64_t>((iv+T/2)/T,2,slot_schedule::kMaxGen+1)*T;++sl_gen_guessed_;}   // the next frame not reserved yet (located after this pass): its slot from the forecast interval
             if(slot_gen_cover && T>0 && sl_fc_.interval.size()>=4) {const auto iv=slot_gen_full?T*(slot_schedule::kMaxGen+1):sl_fc_.interval.pct(slot_gen_cover_pct);const XrTime cover=slot+std::clamp<std::int64_t>((iv+T-1)/T,1,slot_schedule::kMaxGen+1)*T;if(cover>next) {next=cover;++sl_gen_covered_;}}   /* V1704: plan through the slow frames (p90 interval), not the median: past the plan the image froze until the next real frame (lab trace: 45 % of refreshes) */
             for(int q=0;q<kPools;++q) busy[static_cast<std::size_t>(q)]=sl_gen_[static_cast<std::size_t>(q)].on || (gen_stores_on_()?!own_.store_done(gen_store_[static_cast<std::size_t>(q)].copied):sl_last_pool_==q);}
            const bool fast=T>0 && sl_fc_.frame_interval()>0 && sl_fc_.frame_interval()<T*9/10;if(fast && next) ++sl_gen_fast_;   // a game faster than the display: its next frame takes the slot between (sim v1675: 98 % of these passes dropped unseen)
            std::int64_t gs[slot_schedule::kMaxGen]{};int n=next && T>0 && !fast?slot_schedule::plan(slot,next,T,gs):0;
            if(n>0 && slot_gen_on) {if(const int c=gen_cap_(n);c<n) {const auto mk=gen_pick_(n,c);int w=0;for(int i=0;i<n;++i) if(mk>>i&1u) gs[w++]=gs[i];n=w;}
                const int b=gen_budget_(n);if(b<n) {const auto mk=gen_pick_(n,b);int w=0;for(int i=0;i<n;++i) if(mk>>i&1u) gs[w++]=gs[i];n=w;}}   // GPU budget: evenly spread passes, the rest repeat
            if(!n || !slot_gen_on || !sw_keep_ || !width_ || !height_) {slot_note_play_(slot);return;}   // no pass: its history still gets this frame
            bool stores=gen_stores_on_();
            if(stores) {try {if(!ensure_gen_stores_()) throw std::runtime_error("generated frame stores");sl_pools_=kPools;} catch(const std::exception& e) {sw_fail_what(e.what());gen_store_refused_=true;stores=false;}}   // refused: chains from now on
            if(!stores && sl_pools_>kChainPools) sl_pools_=kChainPools;
            if(!stores && sl_pools_<sl_pool_cap_ && sl_pools_<kChainPools) ++sl_pools_;   // v1693: room came back (a menu surface went dormant): the pool returns
            if(gen_fmt_!=format_) for(auto& w:gen_w_) w={};   // a new format: rebuilt
            if(!stores) for(int q=0;q<sl_pools_;++q) try {rebuild_overlay_chain(gen_chains_[q][0],gen_images_[q][0],gen_w_[q][0],gen_h_[q][0],2*width_,height_,"spacewarp pool "+std::to_string(q));}   /* one chain per pool, the eyes side by side: headset v1682, SteamVR refused the 20th swapchain (-10 LIMIT_REACHED) */
                catch(const std::exception& e) {sw_fail_what(e.what());sl_pools_=sl_pool_cap_=q;break;}   // a runtime that refuses more swapchains: the pools it gave are used, never asked again
            if(sl_pools_<2) {sl_gen_broken_=true;slot_note_play_(slot);return;}
            gen_fmt_=format_;
            std::vector<SwQItem> real;if(!copy_layers_(end,real)) return;
            const auto play=sw_play_;const auto off=sw_hand_off_;bool kept=false;
            std::array<SlotLate,2> late{};std::uint64_t base_src=0;{std::lock_guard<std::mutex> l(sw_job_mutex_);if(sl_pending_on_ && sl_pending_.slot==slot) {late=sl_pending_.late;base_src=sl_pending_.src[0];}}   // the real frame's lines
            const bool near_first=!slot_far_first;decltype(sw_play_) play1{};decltype(sw_hand_off_) off1{};bool have1=false;
            if(near_first) {sw_defer_keep_=true;sw_keep_args_={};}
            struct DeferOff {bool& f;~DeferOff() {f=false;}} defer_off{sw_defer_keep_};
            for(int k=0;k<n;++k) {   // v1693: nearest first (it is needed first and the GPU runs passes in order); build/slot-far-first = before
                const int i=near_first?k:n-1-k;   // before: the far slots first as side passes, the nearest last as the normal run (its history swap took the kept images)
                const bool first=i==0;
                if(!first && have1) {sw_play_=play;sw_hand_off_=off;}   // a far pass after the nearest starts from what it started from before
                const int q=slot_schedule::free_pool(busy.data(),sl_pools_);if(q<0) {++sl_c_.pool_skips;continue;}
                const int m=static_cast<int>((gs[i]-slot+T/2)/T);if(m<1 || m>slot_schedule::kMaxGen) continue;
                sw_slot_pool_=q;sw_slot_keep_prev_=first;sw_extra_ok_&=~(1u<<m);
                generate_spacewarp_(end,false,m);
                sw_slot_pool_=-1;sw_slot_keep_prev_=false;
                if(first) {kept=true;if(near_first) {play1=sw_play_;off1=sw_hand_off_;have1=true;}} else {sw_play_=play;sw_hand_off_=off;}   // side passes change nothing the next pass starts from
                if(!(sw_extra_ok_>>m&1u)) {++sl_gen_failed_;continue;}
                SlotGen g;g.slot=gs[i];g.shown=sw_extra_shown_[static_cast<std::size_t>(m)];g.blend=end.environmentBlendMode;g.items=real;g.late=late;g.base=slot;g.m=m;g.pool=q;g.src=base_src;
                for(auto& it:g.items) if(it.kind==0) {it.views=sw_extra_views_[static_cast<std::size_t>(m)];break;}   // the real projection's header with the generated views (pool chains)
                if(stores) g.game_v=own_.mark_game();else g.copy=own_device_active_?own_.last_copy_value():0;g.ready=g.copy || g.game_v?0:cpu_time_ns();   // the lab: a generated pass costs no modelled GPU time (lab_slot_done_ns is the real frame's queue)
                if(g.copy && sl_stamps_) sl_stamps_->watch(g.copy);g.posted=cpu_time_ns();if(stores) gen_store_[static_cast<std::size_t>(q)].copied=0;
                {std::lock_guard<std::mutex> l(sw_job_mutex_);g.on=true;sl_gen_[static_cast<std::size_t>(q)]=std::move(g);++sl_gen_posted_;sw_job_cv_.notify_all();}
                busy[static_cast<std::size_t>(q)]=true;++spacewarp_extra_frames;
            }
            if(near_first) {   // the nearest pass's history keep, now that every pass read the old one; then its colour swap (PrevSwap's)
                sw_defer_keep_=false;if(have1) {sw_play_=play1;sw_hand_off_=off1;}
                for(UINT eye=0;eye<2;++eye) if(auto& a=sw_keep_args_[eye];a.on) {keep_spacewarp_prev_(eye,a.S,a.O,a.grips,a.cam,a.fov,a.cm,a.ct);a.on=false;}
                for(UINT eye=0;eye<2;++eye) if(sw_prev_swap_[eye]) {std::swap(sw_prev_colour_[eye],sw_colour_[eye]);std::swap(sw_prev_colour_srv_[eye],sw_colour_srv_[eye]);sw_prev_swap_[eye]=false;sw_kept_[eye]=false;}
            }
            if(!kept) slot_note_play_(slot);   // the nearest pass did not run: the history still gets this frame
        sl_gen_fail_run_=0;
        } catch(const std::exception& e) {sw_slot_pool_=-1;sw_slot_keep_prev_=false;sw_fail_(-1);sw_fail_what(e.what());if(++sl_gen_fail_run_>=30) sl_gen_broken_=true;
        } catch(...) {sw_slot_pool_=-1;sw_slot_keep_prev_=false;sw_fail_(-2);if(++sl_gen_fail_run_>=30) sl_gen_broken_=true;}
    }
    // Before the eyes are acquired: the frame posted before is shown first (only when the game outruns the display); images held by a frame that never got posted go back
    void slot_wait_free_() noexcept {
        try {
            std::unique_lock<std::mutex> l(sw_job_mutex_);
            if(sl_pending_on_) {
                const auto from=cpu_time_ns();++sl_free_waits_;
                if(!sw_job_cv_.wait_for(l,std::chrono::seconds(2),[&] {return !sl_pending_on_ || !sl_in_loop_;})) {++spacewarp_stuck;slot_off_("the frame thread did not show a frame for 2 s");}
                const auto us=static_cast<std::uint64_t>((cpu_time_ns()-from)/1000);sl_free_us_sum_+=us;sl_free_us_max_=std::max(sl_free_us_max_,us);sl_blocked_ns_+=cpu_time_ns()-from;   // excluded from the game's pace (v1675 counted it: heavy sim real frames 83 -> 65 fps)
                if(sl_pending_on_) sl_pending_on_=false;   // the thread is gone or stuck: the frame is dropped
            }
            const auto orphan=sl_held_;sl_held_={};l.unlock();
            slot_release_(orphan);
        } catch(...) {}
    }
    void slot_release_(std::array<bool,2> held) noexcept {   // images held and never shown: back to the runtime, unseen (their leases went at the hold)
        if(!held[0] && !held[1]) return;
        if(own_device_active_ && own_.lazy()) {own_.pump();if(own_.pending()) own_.pump(true);}   // v1689: their copies queued before the runtime may read them
        try {std::lock_guard<std::mutex> rt(sw_rt_mutex_);
            for(UINT eye=0;eye<2;++eye) if(held[eye]) {++sl_orphans_;XrSwapchainImageReleaseInfo r{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};if(!raw_release_image_ || XR_FAILED(raw_release_image_(chains_[eye],&r))) sw_fail_(5023);}
        } catch(...) {}
    }
    // The eye image instead of its release: copied to the runtime's image now (own device), released by the frame thread before the End that shows it
    void slot_hold_eye_(UINT eye) noexcept {
        if(own_device_active_) own_.released(chain_key_(chains_[eye]));
        if(auto* lease=find_lease_(chains_[eye])) {if(lease->waited) --lease->waited;if(lease->acquired) --lease->acquired;}
        eye_released_since_capture_=true;if(eye<2) sl_eye_src_[eye]=alternate_frame;
        try {std::lock_guard<std::mutex> l(sw_job_mutex_);sl_held_[eye]=true;} catch(...) {}
    }
    // The End as the pending frame of the frame thread. false: a layer that cannot be copied (its held images go back unseen; nothing of it is shown)
    bool slot_post_(const XrFrameEndInfo& end,std::int64_t start,XrTime rendered) noexcept {
        try {
            std::vector<SwQItem> items;const bool ok=copy_layers_(end,items);
            const std::uint64_t copy=own_device_active_?own_.last_copy_value():0;
            if(ok && copy && sl_stamps_) sl_stamps_->watch(copy);
            std::unique_lock<std::mutex> l(sw_job_mutex_);
            if(!ok || !sl_mode_ || !sl_in_loop_) {const auto held=sl_held_;sl_held_={};l.unlock();slot_release_(held);if(!ok) ++spacewarp_q_uncopyable;return false;}
            sl_pending_=SlotFrame{};sl_pending_.items=std::move(items);sl_pending_.blend=end.environmentBlendMode;sl_pending_.slot=frame_.predictedDisplayTime;sl_pending_.rendered=rendered;
            sl_pending_.copy=copy;sl_pending_.posted=start;sl_pending_.held=sl_held_;sl_pending_.late=sl_late_;sl_late_={};sl_pending_.mirror=sl_eye_mirror_;sl_eye_mirror_={};sl_pending_.src=sl_eye_src_;sl_eye_src_={};
            sl_pending_.ready=copy?0:lab_slot_done_ns?lab_slot_done_ns(start):cpu_time_ns();
            sl_pending_on_=true;sl_posted_slot_=sl_pending_.slot;
            sl_sent_[sl_sent_n_++%sl_sent_.size()]={sl_pending_.slot,start,sl_pending_.ready,sl_blocked_ns_,copy,false};
            sw_job_cv_.notify_all();return true;
        } catch(...) {return false;}
    }
    // After the End of the Present that entered the mode (the old path's frame, its End done): that frame is the one repeated until the first real frame of the mode
    void slot_start_(const XrFrameEndInfo& end) noexcept {
        try {
            std::vector<SwQItem> items;if(!copy_layers_(end,items) || !drain_spacewarp_()) return;   // the next Present tries again
            std::unique_lock<std::mutex> l(sw_job_mutex_);
            ensure_thread_();
            sl_fc_.reset();sl_fc_.guard_pct=slot_guard_pct;sl_open_={};
            sl_grid_={};sl_grid_.display=frame_.predictedDisplayTime;sl_grid_.period=sl_clock_.period>0?sl_clock_.period:pacer_.base>0?pacer_.base:frame_.predictedDisplayPeriod;sl_grid_.open_off=sw_real_wait_ns_-frame_.predictedDisplayTime;sl_grid_.cutoff_pct=slot_cutoff_now_();
            sl_last_=SlotFrame{};sl_last_via_out_=gen_out_real_=false;sl_last_.items=std::move(items);sl_last_.blend=end.environmentBlendMode;sl_last_.slot=frame_.predictedDisplayTime;sl_last_on_=true;
            sl_pending_on_=false;sl_held_={};sl_gen_={};sl_last_pool_=-1;sl_staged_q_=-1;sl_play_={};sl_reserved_=0;sl_posted_slot_=frame_.predictedDisplayTime;sl_guess_={};sl_sent_={};sl_prev_start_=0;sl_win_from_=0;sl_win_slots_=sl_win_holes_=0;sl_end_fail_run_=0;sl_blocked_ns_=0;sl_last_end_=cpu_time_ns();sl_depth_=2;sl_win_missed_=0;   // the entering frame was just ended
            if(own_device_active_) {sl_fence_=own_.copy_fence();if(!sl_stamps_ || sl_stamps_->fence.Get()!=sl_fence_.Get()) sl_stamps_=std::make_unique<FenceStamps>(sl_fence_.Get());} else {sl_fence_.Reset();sl_stamps_.reset();}
            sl_prev_d_=0;   // v1688: no display step across the menu
            if(own_device_active_ && slot_lazy_copies) own_.lazy(true);   // v1689: copies queued only once the game's frame is done (no GPU wait ahead of xrEndFrame)
            sl_mode_=true;++sl_entries_;sw_job_cv_.notify_all();
        } catch(...) {}
    }
    // Leaving (menu, cutscene, focus, resize, session end, the safety net): the pending frame shows first (2 s), the thread finishes its slot and goes back
    // to its job wait; anything still held goes back unseen
    void slot_leave_() noexcept {
        if(!sl_mode_) return;
        try {
            std::unique_lock<std::mutex> l(sw_job_mutex_);const auto from=cpu_time_ns();
            // headset v1683: the wheel closed by itself 330 ms after opening. This wait (up to 2 s) held the Present thread, so the pad went
            // stale (the XInput bridge neutralises it after 250 ms), the game saw the wheel button released and committed. The pending
            // gameplay frame gets at most three display periods; after that it is dropped (the menu's own frame follows).
            const auto per=sl_grid_.period>0?sl_grid_.period:11'111'111;
            sw_job_cv_.wait_for(l,std::chrono::nanoseconds(3*per),[&] {return !sl_pending_on_ || !sl_in_loop_ || !sw_thread_alive_;});
            sl_mode_=false;sw_job_cv_.notify_all();
            if(!sw_job_cv_.wait_for(l,std::chrono::seconds(2),[&] {return !sl_in_loop_ || !sw_thread_alive_;})) ++spacewarp_stuck;   // the loop's xrWaitFrame/End (<= a throttled frame): two threads must never wait at once
            sl_leave_us_max_=std::max<std::uint64_t>(sl_leave_us_max_,static_cast<std::uint64_t>(std::max<std::int64_t>(cpu_time_ns()-from,0)/1000));
            sl_pending_on_=false;sl_gen_={};sl_last_pool_=-1;sl_staged_q_=-1;const auto held=sl_held_;sl_held_={};++sl_leaves_;l.unlock();
            if(own_device_active_) own_.lazy(false);   // v1689: the rest queued behind GPU waits, as before (the old pacer's eager copies)
            slot_release_(held);
            {std::lock_guard<std::mutex> rt(sw_rt_mutex_);slot_release_overlays_(XR_NULL_HANDLE,true);}
        } catch(...) {sl_mode_=false;}
    }
    std::string end_hist_json_() const {   /* [kind real|generated|repeat][pass in flight no|yes][bins <1,1-2,2-3,3-5,5-8,>8 ms] */
        std::ostringstream o;o<<'[';for(int k=0;k<3;++k) {o<<(k?",[":"[");for(int f=0;f<2;++f) {o<<(f?",[":"[");for(int b=0;b<6;++b) o<<(b?",":"")<<sl_end_hist_[static_cast<std::size_t>((k*2+f)*6+b)];o<<']';}o<<']';}o<<']';return o.str();}
    std::string slot_json_() const {
        std::ostringstream o;const double per=static_cast<double>(std::max<std::uint64_t>(1,sl_c_.slots));
        o<<"{\"on\":"<<(slot_pacing?"true":"false")<<",\"mode\":"<<(sl_mode_?"true":"false")<<",\"off\":\""<<(sl_off_.load()?sl_off_why_:"")<<"\",\"cool_leaves\":["<<sl_cool_leaves_[0]<<','<<sl_cool_leaves_[1]<<"],\"slots\":"<<sl_c_.slots<<",\"real\":"<<sl_c_.real_shown
         <<",\"on_time\":"<<sl_c_.on_time<<",\"late\":"<<sl_c_.late<<",\"holes\":"<<sl_c_.holes<<",\"missed\":"<<sl_missed_<<",\"depth\":"<<sl_depth_<<",\"holes_pct\":"<<100.*static_cast<double>(sl_c_.holes)/per
         <<",\"late_pct\":"<<100.*static_cast<double>(sl_c_.late)/static_cast<double>(std::max<std::uint64_t>(1,sl_c_.real_shown))
         <<",\"reserved\":"<<sl_c_.reserved<<",\"unreserved\":"<<sl_unreserved_<<",\"sleeps\":"<<sl_c_.present_sleeps<<",\"sleep_ms\":"<<static_cast<double>(sl_sleep_us_sum_)/1e3
         <<",\"free_wait_us\":["<<sl_free_waits_<<','<<sl_free_us_sum_/std::max<std::uint64_t>(1,sl_free_waits_)<<','<<sl_free_us_max_<<"],\"end_us\":["<<sl_end_us_sum_/std::max<std::uint64_t>(1,sl_c_.slots)<<','<<sl_end_us_max_
         <<"],\"end_after_open_us_max\":"<<sl_after_open_us_max_<<",\"submit\":"<<submit_json_()<<",\"guard_ms\":"<<static_cast<double>(sl_fc_.guard(sl_grid_.period))/1e6<<",\"gpu_lag_ms\":"<<static_cast<double>(sl_fc_.gpu_lag())/1e6
         <<",\"interval_ms\":"<<static_cast<double>(sl_fc_.frame_interval())/1e6<<",\"period_ms\":"<<static_cast<double>(sl_grid_.period)/1e6<<",\"entries\":"<<sl_entries_<<",\"leaves\":"<<sl_leaves_<<",\"leave_us_max\":"<<sl_leave_us_max_<<",\"orphans\":"<<sl_orphans_<<",\"overlays\":["<<sl_ov_held_<<','<<sl_ov_by_thread_<<','<<sl_ov_by_present_<<','<<sl_ov_waits_<<"],\"generated\":{\"posted\":"<<sl_gen_posted_<<",\"shown\":"<<sl_gen_shown_<<",\"early_shown\":"<<sl_early_shown_<<",\"dropped\":"<<sl_gen_dropped_<<",\"drops\":["<<sl_drop_[0]<<','<<sl_drop_[1]<<','<<sl_drop_[2]<<','<<sl_drop_[3]<<"],\"freezes\":["<<sl_freeze_[0]<<','<<sl_freeze_[1]<<','<<sl_freeze_[2]<<','<<sl_freeze_[3]<<"]"<<",\"failed\":"<<sl_gen_failed_<<",\"pool_skips\":"<<sl_c_.pool_skips<<",\"guessed\":"<<sl_gen_guessed_<<",\"fast_skips\":"<<sl_gen_fast_<<",\"end_hist\":"<<end_hist_json_()<<",\"gpu_meas\":"<<gpu_meas_json_()<<",\"gpu_gen\":"<<sw_gen_gpu_.json()<<",\"budget\":"<<gen_budget_json_()<<",\"cap\":{\"max\":"<<gen_max_per_real<<",\"cut\":"<<gc_cut_<<"},\"retarget\":{\"run\":"<<sl_retargeted_<<",\"skipped\":0}"<<",\"gen_broken\":"<<(sl_gen_broken_?1:0)<<",\"pools\":"<<sl_pools_<<"},\"skipped_refreshes\":"<<sl_skips_<<",\"close_ends\":"<<sl_close_ends_<<",\"end_split_us\":["<<(sl_split_n_?sl_pre_us_sum_/sl_split_n_:0)<<','<<(sl_split_n_?sl_call_us_sum_/sl_split_n_:0)<<']'<<",\"late_moved\":"<<sl_late_moved_<<",\"hole_moved\":"<<sl_hole_moved_<<",\"replaced\":"<<sl_replaced_<<",\"real_dropped\":"<<sl_real_dropped_<<",\"delivery_ab\":{\"variant\":"<<delivery_variant<<",\"switches\":"<<delivery_switches<<",\"replace\":"<<(slot_replace?1:0)<<",\"gen\":"<<(slot_gen_on?1:0)<<",\"pacing\":"<<(slot_pacing?1:0)<<"},\"retargeted\":"<<sl_retargeted_<<",\"fresh_repeats\":["<<sl_fresh_repeats_<<","<<sl_fresh_fail_<<","<<sl_rep_snaps_<<"]"<<",\"gen_stores\":"<<(gen_stores_on_()?1:0)<<",\"store_copies\":"<<own_.store_copies()<<",\"gen_out_fail\":"<<gen_out_fail_<<",\"gen_out_fixups\":"<<gen_out_fixups_<<",\"real_via_out\":"<<sl_real_via_out_<<",\"gen_dropped_order\":"<<sl_gen_drop_order_<<",\"pair_check\":"<<pair_check_json_()<<",\"pool_yields\":"<<sl_pool_yields_<<",\"pools\":"<<sl_pools_<<",\"pool_cap\":"<<sl_pool_cap_<<",\"pool_trims\":"<<pool_trims_<<",\"menu_sleeps\":"<<dormant_sleeps_<<",\"pred_drift\":"<<pred_drift_json_()<<",\"end_by_kind\":["<<[&] {std::string t;for(std::size_t k=0;k<3;++k) {const auto& c=sl_kind_end_[k];t+=(k?",[":"[")+std::to_string(c[0])+","+std::to_string(c[1]/std::max<std::uint64_t>(1,c[0]))+","+std::to_string(c[2])+"]";}return t;}()<<"]"<<",\"end_by_overlays\":["<<[&] {std::string t;for(std::size_t k=0;k<3;++k) {const auto& c=sl_end_ov_[k];t+=(k?",[":"[")+std::to_string(c[0][0])+","+std::to_string(c[0][1]/std::max<std::uint64_t>(1,c[0][0]))+","+std::to_string(c[1][0])+","+std::to_string(c[1][1]/std::max<std::uint64_t>(1,c[1][0]))+"]";}return t;}()<<"]"<<",\"late_end_stage_us\":["<<sl_stage_max_[0]<<','<<sl_stage_max_[1]<<','<<sl_stage_max_[2]<<','<<sl_stage_max_[3]<<','<<sl_stage_max_[4]<<','<<sl_stage_max_[5]<<','<<sl_stage_max_[6]<<"]}";
        return o.str();
    }
    // Every way out of present() with a promise that was never queued (a fault, a stopped session, a layer that cannot be copied) cancels it
    struct QueueGuard {GameXr& g;~QueueGuard() {g.queue_cancel_();}};
    void queue_cancel_() noexcept {
        if(!sw_q_mine_) return;
        sw_q_mine_=false;
        try {std::lock_guard<std::mutex> l(sw_job_mutex_);if(sw_q_.state==1) {if(sw_q_.in_slot) sw_q_.state=3;else {sw_q_.state=0;sw_no_hold_=false;}sw_job_cv_.notify_all();}} catch(...) {}   // before the slot opens: the old path (the generated job goes out, or the hold repeats on its deadline)
    }
    // One of the generated frame's images, to be released while the real frame is still queued: the mirror copy now (this thread), the runtime's release
    // by the thread once it has ended the real frame. false: nothing queued (anymore): release it as always.
    bool defer_release_(UINT eye) noexcept {
        try {
            {std::lock_guard<std::mutex> l(sw_job_mutex_);if(sw_q_.state!=2) return false;}
            if(own_device_active_) own_.released(chain_key_(chains_[eye]));   // the mirror copy first, outside the lock (a slot opening must not wait for it)
            if(auto* lease=find_lease_(chains_[eye])) {if(lease->waited) --lease->waited;if(lease->acquired) --lease->acquired;}
            eye_released_since_capture_=true;
            {std::lock_guard<std::mutex> l(sw_job_mutex_);if(sw_q_.state==2) {sw_q_.defer[eye]=true;return true;}}
            XrSwapchainImageReleaseInfo release{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};   // the thread ended the real frame meanwhile: release it here (copy done)
            if(!raw_release_image_ || XR_FAILED(raw_release_image_(chains_[eye],&release))) sw_fail_(5105);
            return true;
        } catch(...) {return false;}
    }
    bool drain_spacewarp_() noexcept {
        slot_leave_();   // 2026-12-08 reserved slots: the frame thread back to its job wait first
        try {
            std::unique_lock<std::mutex> l(sw_job_mutex_);
            if((sw_job_.state==SwJob::posted || sw_job_.state==SwJob::waiting) && sw_thread_alive_ &&
               !sw_job_cv_.wait_for(l,std::chrono::seconds(2),[&] {return sw_job_.state==SwJob::due || sw_job_.state==SwJob::done;})) return false;
            if(sw_job_.state==SwJob::due && !frame_open_) {l.unlock();submit_due_spacewarp_(true);l.lock();}  // a waited frame must be begun
            if(sw_full_ && sw_q_.state!=0) {   // 2026-12-05 (step 2): the queued real frame goes out first (its payload names the chains a resize destroys)
                if(sw_q_.state==1) {if(sw_q_.in_slot) sw_q_.state=3;else sw_q_.state=0;}
                sw_job_cv_.notify_all();
                if(!sw_job_cv_.wait_for(l,std::chrono::seconds(2),[&] {return sw_q_.state==0 || (sw_q_.state==3 && sw_pre_state_==0) || !sw_thread_alive_;})) return false;
                if(sw_q_.state!=0) queue_close_();
            }
            if(sw_full_) {l.unlock();const bool settled=quiesce_hold_(false);l.lock();if(!settled) return false;}   // v1583: a held slot ends first
            sw_job_.state=SwJob::idle;sw_handed_=false;spacewarp_due.store(false,std::memory_order_relaxed);
            return true;
        } catch(...) {return false;}
    }
    void stop_spacewarp_thread_() noexcept {
        try {
            const bool drained=drain_spacewarp_();
            {std::lock_guard<std::mutex> l(sw_job_mutex_);sw_quit_=true;if(!drained) {sw_q_.items.clear();sw_q_.defer={};sw_q_.state=0;}}   // Fable re-review N2: no payload End after a failed drain
            sw_job_cv_.notify_all();
            if(sw_thread_.joinable()) {if(drained) sw_thread_.join();else sw_thread_.detach();}  // stuck in the runtime: let it go
        } catch(...) {}
    }
    // At the next Present, before the real frame: the generated frame in its own slot. true = the runtime is already at the real
    // frame's slot, and this xrWaitFrame (in frame_) is the real frame's.
    bool submit_spacewarp_(bool at_safe_point=false) {
        const auto call_start=cpu_time_ns();const unsigned point=at_safe_point?sw_point_:static_cast<unsigned>(safe_mid::present_late);  // v1450
        spacewarp_inline_pending.store(false,std::memory_order_relaxed);
        if(!sw_pending_) {release_spacewarp_images_();return false;}
        sw_pending_=false;
        if(!spacewarp_enabled || alternate_enabled || !pacer_.active || pacer_.k<2) {release_spacewarp_images_();if(sw_mid_armed_) {sw_mid_armed_=false;safe_mid::abandon();}return false;}
        // too near the real frame's slot. v1440: on the SteamVR path (no waiting thread) only the last eighth of a period: the generated slot
        // stays open about a period after it opens, and v1419's half period dropped most of the user's late frames (1722 of 2170 on SteamVR);
        // a wait that comes back at the real frame's slot is still the real frame's (late_slot)
        const auto margin=sw_inline_mode_?pacer_.base/8:pacer_.base/2;
        if(pacer_.target && cpu_time_ns()>pacer_.target-margin) {
            release_spacewarp_images_();++spacewarp_late;++spacewarp_late_wait;record_mid_(safe_mid::dropped,cpu_time_ns(),0,0,call_start,point);return false;}
        // v1581 (SteamVR, headset v1580: 51 % of generated frames late, waits blocking the render thread up to 13 ms): a slot opened three
        // quarters of a period ago is gone. Its wait would block until the real frame's slot and hand that over early; the frame is dropped.
        if(sw_inline_mode_ && at_safe_point) if(const auto open=sw_steam_open_.open3(sw_target_time_);open>0 && cpu_time_ns()-open>=pacer_.base*3/4) {
            release_spacewarp_images_();++spacewarp_late;++spacewarp_late_wait;++spacewarp_steam_gone;record_mid_(safe_mid::dropped,cpu_time_ns(),0,0,call_start,point);return false;}
        XrFrameWaitInfo wait{XR_TYPE_FRAME_WAIT_INFO};XrFrameState slot{XR_TYPE_FRAME_STATE};
        const auto wait_start=cpu_time_ns();
        try {checked(xrWaitFrame(session_,&wait,&slot),"Wait spacewarp frame");}
        catch(...) {release_spacewarp_images_();if(sw_mid_armed_) {sw_mid_armed_=false;safe_mid::abandon();}throw;}
        const auto wait_ns=cpu_time_ns()-wait_start;
        if(sw_inline_mode_) {
            sw_steam_open_.add(wait_start+wait_ns,slot.predictedDisplayTime);
            // a wait for its own slot that blocked the render thread: the learned opening is wrong, learn it again
            if(at_safe_point && wait_ns>1'000'000 && slot.predictedDisplayTime<=sw_target_time_+pacer_.base/2) {sw_steam_open_.n=0;++spacewarp_steam_resets;}
        }
        if(at_safe_point) {  // v1444: what the wait point costs the main thread, and how near the due time it ran
            const auto waited_us=static_cast<std::uint64_t>(std::max<std::int64_t>(wait_ns,0)/1000);
            const auto after_us=static_cast<std::uint64_t>(std::max<std::int64_t>(wait_start-sw_inline_due_ns_,0)/1000);
            ++spacewarp_inline_measured;spacewarp_inline_wait_us_sum+=waited_us;spacewarp_inline_after_us_sum+=after_us;
            spacewarp_inline_wait_us_max=std::max(spacewarp_inline_wait_us_max,waited_us);spacewarp_inline_after_us_max=std::max(spacewarp_inline_after_us_max,after_us);
        }
        // 2026-12-07 (plan item 1, the inline path): a late slot that is still before the real frame's (pinned k >= 3: this frame's display + k periods) is a fill slot: the
        // generated frame goes in it now (whoever waited a slot ends it inside that slot); only the real frame's own slot is handed to it
        const bool late_fill=at_safe_point && sw_pinned_ && pacer_.k>=3 && slot.predictedDisplayTime>sw_target_time_+pacer_.base/2 &&
            slot.predictedDisplayTime<sw_target_time_+(pacer_.k-1)*pacer_.base-pacer_.base/2;
        if(late_fill) ++spacewarp_late_fills;
        else if(slot.predictedDisplayTime>sw_target_time_+pacer_.base/2) {
            release_spacewarp_images_();++spacewarp_late;++spacewarp_late_slot;record_mid_(safe_mid::late_slot,cpu_time_ns(),wait_start,wait_ns,call_start,point);
            if(at_safe_point) {  // v1440: the real frame's
                sw_handed_frame_=slot;sw_handed_=true;sw_handed_wait_ns_=cpu_time_ns();++spacewarp_inline_late;
                // v1451 (user, SteamVR on v1450: "better but not very stable"; late slots came in runs of up to 86 frames): the next
                // generated frame's due time follows SteamVR's slot grid, not the clock time of this late wait. This wait came well after
                // the slot opened, so a due time taken from it fell before the next frame was even generated (2,042 of 7,267 due times
                // inside the Present hook), that frame went out late too, and so on. The handed slot opens (its display time - this
                // frame's target) after this frame's due time.
                const auto clock=sw_handed_wait_ns_;
                sw_handed_wait_ns_=safe_mid::grid_handoff(sw_inline_due_ns_,slot.predictedDisplayTime-sw_target_time_,pacer_.base,clock);
                if(sw_handed_wait_ns_!=clock) ++spacewarp_grid_handoffs;
                return true;
            }
            frame_=slot;sw_real_wait_ns_=cpu_time_ns();return true;}
        XrFrameBeginInfo begin{XR_TYPE_FRAME_BEGIN_INFO};
        const auto begin_from=cpu_time_ns();
        if(const auto began=rt_timed_([&] {return xrBeginFrame(session_,&begin);});XR_FAILED(began)) {
            release_spacewarp_images_();if(sw_mid_armed_) {sw_mid_armed_=false;safe_mid::abandon();}throw XrSessionFault("Begin spacewarp frame: "+std::to_string(began));}
        const auto begin_ns=cpu_time_ns()-begin_from;
        frame_open_=true;
        release_spacewarp_images_();  // now: the runtime has the real frame; the generated images become the eyes' last released ones
        std::array<const XrCompositionLayerBaseHeader*,12> list{};uint32_t n=0;
        list[n++]=reinterpret_cast<const XrCompositionLayerBaseHeader*>(&sw_projection_);
        for(const auto& q:sw_layers_) if(n<list.size()) list[n++]=q.header();
        XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};end.displayTime=slot.predictedDisplayTime;end.environmentBlendMode=XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
        end.layerCount=n;end.layers=list.data();
        const auto end_from=cpu_time_ns();
        const auto ended=rt_timed_([&] {return xrEndFrame(session_,&end);});frame_open_=false;
        if(sw_inline_mode_) {   // v1582: µs per call (wait in inline_wait_us), sums and maxima
            const auto b=static_cast<std::uint64_t>(std::max<std::int64_t>(begin_ns,0)/1000),e=static_cast<std::uint64_t>(std::max<std::int64_t>(cpu_time_ns()-end_from,0)/1000);
            ++spacewarp_steam_calls;spacewarp_steam_begin_us[0]+=b;spacewarp_steam_end_us[0]+=e;
            spacewarp_steam_begin_us[1]=std::max(spacewarp_steam_begin_us[1],b);spacewarp_steam_end_us[1]=std::max(spacewarp_steam_end_us[1],e);
        }
        if(XR_FAILED(ended)) {
            if(sw_mid_armed_) {sw_mid_armed_=false;safe_mid::abandon();}
            if(xr_result_session_fatal(ended)) checked(ended,"Submit spacewarp frame");sw_fail_(5210);spacewarp_skip="frame rejected";return false;}
        ++spacewarp_submitted;if(at_safe_point) ++spacewarp_inline_frames;
        record_mid_(safe_mid::sent_ok,cpu_time_ns(),wait_start,wait_ns,call_start,point);
        return false;
    }
    // perf-mono-view diagnostic: the one engine view sits at the midpoint of the two eye poses, faces their mean orientation and
    // covers both eyes' FOV (the union), so the one image is valid for both projection layers (flat, no stereo depth).
    static XrView mono_centre_view(const std::array<XrView,2>& v) {
        const auto pose=[](const XrPosef& p){return TrackedPose{{p.position.x,p.position.y,p.position.z},{p.orientation.x,p.orientation.y,p.orientation.z,p.orientation.w}};};
        const auto centre=eye_centre_pose(pose(v[0].pose),pose(v[1].pose));
        XrView out=v[0];
        out.pose.position={static_cast<float>(centre.position.x),static_cast<float>(centre.position.y),static_cast<float>(centre.position.z)};
        out.pose.orientation={static_cast<float>(centre.orientation.x),static_cast<float>(centre.orientation.y),static_cast<float>(centre.orientation.z),static_cast<float>(centre.orientation.w)};
        out.fov={std::min(v[0].fov.angleLeft,v[1].fov.angleLeft),std::max(v[0].fov.angleRight,v[1].fov.angleRight),
                 std::max(v[0].fov.angleUp,v[1].fov.angleUp),std::min(v[0].fov.angleDown,v[1].fov.angleDown)};
        return out;
    }
    // alternate-eye: the view an eye image is rendered with (this frame's located view with the rendered FOV and, for a canted eye, the
    // rendered orientation). The probe records it in its PendingViews for the Present that shows the image (one engine frame later than
    // the next Present) and promotes it there with record_rendered_view, so the layer carries exactly the pose and FOV of its image.
    XrView rendered_view(UINT eye,XrFovf rendered_fov,const XrQuaternionf* rendered_orientation=nullptr) const {
        XrView view=views_[eye];view.fov=rendered_fov;
        if(rendered_orientation) view.pose.orientation=*rendered_orientation;
        return view;
    }
    std::int64_t locate_cpu_time() const noexcept {return locate_cpu_time_;}
    bool last_projection_usable() const {return last_good_projection_.usable(chains_,GetTickCount64(),pose_epoch());} // v1244: an empty frame would re-send it, not black
    bool rendered_pair_ready() const {return tracked_pair_();} // both eyes have a recorded rendered view for this Present (an authored scene requires it)
    XrView recorded_rendered_view(UINT eye) const {return rendered_views_[eye];} // diagnostic (alt-pose-trace): what the layer of `eye` will carry
    void record_rendered_view(UINT eye,const XrView& view,XrTime display_time,std::int64_t locate_cpu) {
        rendered_views_[eye]=view;rendered_mask_|=1u<<eye;
        rendered_display_times_[eye]=display_time;rendered_locate_cpu_times_[eye]=locate_cpu;
    }
    // rendered_position: mono only (both eyes record the same centre position; the orientation comes through rendered_orientation).
    void record_rendered_eye(UINT eye,XrFovf rendered_fov,const XrQuaternionf* rendered_orientation=nullptr,const XrVector3f* rendered_position=nullptr) {
        rendered_views_[eye]=views_[eye];rendered_views_[eye].fov=rendered_fov;rendered_mask_|=1u<<eye;
        if(rendered_orientation) rendered_views_[eye].pose.orientation=*rendered_orientation; // canted eye / mono centre
        if(rendered_position) rendered_views_[eye].pose.position=*rendered_position;
        rendered_display_times_[eye]=locate_display_time_;
        rendered_locate_cpu_times_[eye]=locate_cpu_time_;
    }
    bool ready_to_close() {return !session_ || gpu_retirement_ready(close_retirement_);}
    // v1393 (xr_fault_policy.hpp): a fault can be ridden through while the session exists and the runtime has not asked it to end
    // (also while it is idle/ready/stopping, as during a Steam Link reconnect: abandon_frame then has no frame to end).
    bool session_alive() const noexcept {return session_ && !exit_requested;}
    bool session_shows_frames() const noexcept {return session_alive() && running_ && xr_session_shows_frames(state);}
    bool force_frame_fault_once{}; // knob build/force-xr-frame-fault: one exception mid-frame, with eye 0's image leased (tests the ride-through)
    // Call only inside a catch handler: true when the exception being handled says the session or instance cannot be used again.
    static bool handling_session_fatal() noexcept {
        try {throw;}
        catch(const XrSessionFault&) {return true;}
        catch(const XrOperationError& error) {return xr_result_session_fatal(error.result);}
        catch(...) {return false;}
    }
    UINT64 abandoned_frames{},settled_images{};
    // v1393: a fault inside present() (or after it in the Present hook) left this frame open and maybe swapchain images leased. Hand the
    // images back and end the frame with the last good projection or a black quad (never zero layers: xr_frame_hardening.hpp), so the
    // runtime keeps getting frames and SteamVR / Steam Link never see the app leave VR. Throws only when the runtime says the session is gone.
    void abandon_frame() {
        if(!session_) return;
        drain_spacewarp_();  // v1420: the submit thread's frame first (its frame calls must not overlap this one's)
        ContextState::Scope graphics_scope(graphics_state_);
        for(std::size_t i=0;i<leases_.size();++i) if(!self_managed_chain_(leases_[i].chain)) settle_lease_(leases_[i].chain); // index: settle never adds leases
        if(!frame_open_) return;
        frame_open_=false;++abandoned_frames;
        XrFrameEndInfo end{};end.type=XR_TYPE_FRAME_END_INFO;end.displayTime=frame_.predictedDisplayTime;end.environmentBlendMode=XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
        const XrCompositionLayerBaseHeader* layer=nullptr;XrCompositionLayerQuad quad{};
        // The replay shows each eye chain's most recently released image: only when no eye image went back since the capture (else it
        // would be this faulted frame's, half drawn or with another pose) and none is still held. Otherwise one black frame.
        bool eyes_clean=!eye_released_since_capture_;
        for(const auto eye_chain:chains_) if(const auto* lease=find_lease_(eye_chain);lease && lease->acquired) eyes_clean=false;
        if(eyes_clean && last_good_projection_.usable(chains_,GetTickCount64(),pose_epoch())) layer=last_good_projection_.header();
        else if(const auto black=black_fallback_layer_()) {quad=*black;layer=reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quad);}
        if(layer) {end.layerCount=1;end.layers=&layer;}
        const auto ended=frame_call_(2,[&] {return rt_timed_([&] {return xrEndFrame(session_,&end);});});
        if(XR_FAILED(ended) && xr_result_session_fatal(ended)) checked(ended,"End abandoned XR frame");
    }
    void close() noexcept {
        stop_spacewarp_thread_();  // v1420: before the session and its swapchains go
        pr_trace_.stop();          /* v1729: the presenter trace's last 60 s go to presenter-trace.csv */
        spacewarp_inline_pending.store(false,std::memory_order_relaxed);if(sw_mid_armed_) {sw_mid_armed_=false;safe_mid::abandon();}  // v1450: no mid point sends into a closing session
        safe_mid::own_device.store(false,std::memory_order_release);  // v1456: the game's device rules again until a new session says otherwise
        PalmSaver::process().flush_for(200); // a fit confirmed just before stop reaches the disk (bounded wait)
        ContextState::Scope graphics_scope(graphics_state_);
        // Production polls ready_to_close on the owner Present thread first.
        // Direct fixture/partial-construction destruction gets a bounded drain.
        // An unretired runtime and loader must remain alive until process exit.
        try {
            const auto deadline=GetTickCount64()+1000;
            while(!ready_to_close()) {if(GetTickCount64()>=deadline)return;Sleep(1);}
        } catch(...) {return;}
        if(frame_open_ && xrEndFrame) {
            XrFrameEndInfo end{};end.type=XR_TYPE_FRAME_END_INFO;end.displayTime=frame_.predictedDisplayTime;
            end.environmentBlendMode=XR_ENVIRONMENT_BLEND_MODE_OPAQUE;rt_timed_([&] {return xrEndFrame(session_,&end);});frame_open_=false;
        }
        gpu_clock_.reset();context_.Reset();invalidate_overlays();chain_generations_.clear();leases_.clear(); // a restarted session re-renders every overlay
        imgui_menu_.reset();settings_texture_.Reset();settings_compositor_.reset();
        world_ui_source_.Reset();world_ui_images_.clear();
        hud_window_source_.Reset();hud_window_images_.clear();
        if(hud_window_chain_ && xrDestroySwapchain) xrDestroySwapchain(hud_window_chain_);
        hud_window_chain_=XR_NULL_HANDLE;hud_window_width_=hud_window_height_=0;hud_window_.reset();
        if(world_ui_chain_ && xrDestroySwapchain) xrDestroySwapchain(world_ui_chain_);
        world_ui_chain_=XR_NULL_HANDLE;world_ui_width_=world_ui_height_=0;world_ui_kind_=0;world_ui_pose_valid_=false;
        if(menu_band_chain_ && xrDestroySwapchain) xrDestroySwapchain(menu_band_chain_);
        menu_band_chain_=XR_NULL_HANDLE;menu_band_images_.clear();menu_band_width_=menu_band_height_=0;chain_sizes_.clear();
        pointer_images_.clear();
        if(pointer_chain_ && xrDestroySwapchain) {xrDestroySwapchain(pointer_chain_);pointer_chain_=XR_NULL_HANDLE;}
        for(unsigned h=0;h<2;++h) {holster_images_[h].clear();holster_hint_[h].reset();if(holster_chain_[h] && xrDestroySwapchain) {xrDestroySwapchain(holster_chain_[h]);holster_chain_[h]=XR_NULL_HANDLE;}}
        hint_images_.clear();hint_revisions_.clear();
        for(unsigned side=0;side<2;++side) {
            wrist_targets_[side].clear();
            wrist_images_[side].clear();wrist_pixels_[side].clear();wrist_image_ticks_[side]=0;
            if(wrist_chains_[side] && xrDestroySwapchain) xrDestroySwapchain(wrist_chains_[side]);
            wrist_chains_[side]=XR_NULL_HANDLE;
            wrist_acquired_[side]=false;native_wrist_sizes_[side]={};wrist_retry_ticks_[side]=0;
            wrist_retirement_[side].Reset();wrist_recreate_[side]=false;
        }
        wrist_watch_cluster_={};wrist_watch_blitter_.clear();
        wrist_watch_state_.reset();wrist_watch_pose_.reset();wrist_watch_tick_=0;wrist_watch_alpha_=0;wrist_watch_submitted_=false;
        if(hint_chain_ && xrDestroySwapchain) {xrDestroySwapchain(hint_chain_);hint_chain_=XR_NULL_HANDLE;}
        settings_images_.clear();
        if(settings_chain_ && xrDestroySwapchain) {xrDestroySwapchain(settings_chain_);settings_chain_=XR_NULL_HANDLE;}
        dot_images_.clear();dot_filled_.clear();wheel_cursor_.reset();
        blank_images_.clear();blank_filled_.clear();last_good_projection_.reset();
        if(blank_chain_ && xrDestroySwapchain) {xrDestroySwapchain(blank_chain_);blank_chain_=XR_NULL_HANDLE;}
        if(dot_chain_ && xrDestroySwapchain) {xrDestroySwapchain(dot_chain_);dot_chain_=XR_NULL_HANDLE;}
        vignette_images_.clear();vignette_filled_.clear();
        if(vignette_chain_ && xrDestroySwapchain) {xrDestroySwapchain(vignette_chain_);vignette_chain_=XR_NULL_HANDLE;}
        if(view_space_ && xrDestroySpace) {xrDestroySpace(view_space_);view_space_=XR_NULL_HANDLE;}
        for(auto& kind:hand_spaces_) for(auto& space:kind) if(space && xrDestroySpace) {xrDestroySpace(space);space=XR_NULL_HANDLE;}
        if(xrDestroySwapchain) destroy_gen_chains_();
        for(auto& chain:chains_) if(chain && xrDestroySwapchain) {xrDestroySwapchain(chain);chain=XR_NULL_HANDLE;}
        if(floor_space_ && xrDestroySpace) {xrDestroySpace(floor_space_);floor_space_=XR_NULL_HANDLE;}calibration_floor_y_.reset();grip_pose_tick_=0;grip_velocity_hands=0;
        if(local_ && xrDestroySpace) {xrDestroySpace(local_);local_=XR_NULL_HANDLE;}
        if(session_ && xrDestroySession) {xrDestroySession(session_);session_=XR_NULL_HANDLE;}
        if(own_device_active_ && own_frames_ended_<own_device_proving_frames && ++own_device_strikes>=2 && own_device_blocked.empty())
            try {own_device_blocked="2 sessions in a row closed before "+std::to_string(own_device_proving_frames)+" frames";} catch(...) {}  // v1453
        sl_stamps_.reset();sl_fence_.Reset();   // reserved slots: before the own device
        real_warp_.reset();real_warp_depth_={};real_warp_release_={};   // step a: before the own device its textures came from
        own_.reset();own_device_active_=false;  // v1453: the own device and the mirrors go with the session, never before it
        if(action_set_ && xrDestroyActionSet) {xrDestroyActionSet(action_set_);action_set_=XR_NULL_HANDLE;}
        if(instance_ && xrDestroyInstance) {xrDestroyInstance(instance_);instance_=XR_NULL_HANDLE;}
        if(loader_) {FreeLibrary(loader_);loader_=nullptr;}
        close_retirement_.Reset();
    }
    // Tracked frames use the pose/FOV recorded by the native Setup hook. Menu or
    // untracked frames retain the native symmetric FOV presentation.
    // desktop: the game's backbuffer; in gameplay it receives the processed eyes per the monitor-view setting.
    // authored_scene_render (docs/native-authored-scene-presentation.md section 5): an immersive authored scene outside gameplay (an exact
    // Cinematic32 frame the probe certified). It renders like the gameplay scene (projection layers, a mandatory tracked eye pair) but only with
    // the authored camera; the native menu pointer is off and the raw trigger passes. Raw gameplay keeps the settings/calibration semantics.
    void present(ID3D11Texture2D* left,ID3D11Texture2D* right,float hfov,float vfov,bool gameplay=true,bool authored_camera=false,bool settings_available=false,
        ID3D11Texture2D* desktop=nullptr,std::array<UINT,2> desktop_view={},bool cinematic=false,bool authored_scene_render=false) {
        struct InPresent {bool& f;explicit InPresent(bool& v):f(v) {f=true;} ~InPresent() {f=false;}} in_present(sw_in_present_);  // v1422: no safe-point submit inside
        present_thread_id_=std::this_thread::get_id();present_thread_id_set_=true;   // v1784: menu-chain give-way is Present-thread only
        if(!alternate_enabled && (alt_kept_[0] || alt_kept_[1])) {alt_kept_[0].Reset();alt_kept_[1].Reset();alt_records_={};alt_processing_={};} // fallen back: release the kept copies
        authored_scene_render=authored_scene_render && authored_camera && !gameplay;
        const auto scene_hold_now=scene_hold;const auto hold_scene=scene_id;scene_hold=SceneHold::none; // one frame only
        const bool scene_render=gameplay || authored_scene_render;
        const bool world_scene=scene_render || world_ui_kind_!=0;
        world_scene_live_=world_scene;   // v1784: menu-chain need/wake/give-way policy reads the current frame's surfaces, not the logic mask
        last_world_ui_layer=false;
        // v840: one frame in flight. GPU-bound, the render thread ran up to three frames ahead and then blocked in the desktop Present
        // after the next frame's views were located (v832 headset: 12-15 ms on every third frame), so images showed stale poses and the
        // queue added latency. Waiting here for the previous submit's fence moves that wait before xrWaitFrame and the locate; it stays
        // outside timing.wait_ns, so the perf governor counts it as frame work.
        // v1600: SteamVR one thread, knob on: also wait for this frame's own draws (queued after the last frame's fence, so one poll covers both)
        const bool ready_gate=steamvr_finished_gate && sw_full_ && (own_device_active_ || lab_gpu_done) && pacer_.active && pacer_.k>1;   // reserved slots: the one-frame-in-flight gate below (gpu_queue_limit) is theirs; this one would serialise CPU and GPU   // half rate only: at full rate nothing fills the slot and CPU+GPU would serialise (Fable review)
        if(ready_gate && !ready_fence_ && context_) {Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);D3D11_QUERY_DESC desc{D3D11_QUERY_EVENT,0};device->CreateQuery(&desc,&ready_fence_);}
        const bool gated=ready_gate && (ready_fence_ || lab_gpu_done);
        if(gated && ready_fence_) context_->End(ready_fence_.Get());
        std::uint64_t fence_gate_ns=0;
        if(frame_fence_pending_ || gated) {
            const auto gate_start=cpu_time_ns();const auto repeats0=spacewarp_one_thread_repeats;
            const auto done=[&] {return gated?(lab_gpu_done?lab_gpu_done():context_->GetData(ready_fence_.Get(),nullptr,0,0)!=S_FALSE):context_->GetData(frame_fence_.Get(),nullptr,0,0)!=S_FALSE;};
            frame_fence_pending_=false;
            const auto deadline=gate_start+40'000'000;
            while(!done() && cpu_time_ns()<deadline) {
                // v1444: the SteamVR path's generated frame, due while the GPU finishes the last submit (GPU-bound): out now, not after this
                // wait. No call of this Present's own frame is in flight yet, and the probe's XrGraphicsScope is on.
                if(spacewarp_inline_pending.load(std::memory_order_relaxed) && cpu_time_ns()>=sw_inline_due_ns_) {++spacewarp_fence_frames;submit_inline_spacewarp_(safe_mid::present_fence);}
                SwitchToThread();
            }
            if(gated) {
                const auto us=static_cast<std::uint64_t>((cpu_time_ns()-gate_start)/1000);++ready_waits;ready_wait_us_sum+=us;ready_wait_us_max=std::max(ready_wait_us_max,us);
                if(!done()) ++ready_timeouts;
                repeats_in_gate+=spacewarp_one_thread_repeats-repeats0;
            }
            {const auto us=static_cast<std::uint64_t>((cpu_time_ns()-gate_start)/1000);++spacewarp_fence_waits;spacewarp_fence_us_sum+=us;spacewarp_fence_us_max=std::max(spacewarp_fence_us_max,us);fence_gate_ns=us*1000;}
        }
        pr_fence_wait_ema_ns_=(pr_fence_wait_ema_ns_*7+fence_gate_ns)/8;
        if(pr_fence_wait_ema_ns_>kPresenterFenceGuardOnNs) pr_fence_gen_guard_=true;
        else if(pr_fence_wait_ema_ns_<kPresenterFenceGuardOffNs) pr_fence_gen_guard_=false;
        timing={};timing.start_ns=cpu_time_ns();++present_count_;
        /* G runs unpinned but its governor reads the same game GPU and pass measurements, so the same marks are kept. */
        if((sw_pinned_ || pr_free_run_()) && context_) {   /* plan "k=1": stamp this Present's GPU work (see GpuDoneClock) */
            auto& m=gpu_marks_[present_count_%gpu_marks_.size()];m={present_count_,0,0,timing.start_ns,sw_prev_ret_,0,sw_call_spent_ns_,0,0};   // calls: the runtime's Begin/End time since that slot, left out as from the work
            if(lab_gpu_done_ns) m.lab_done=lab_gpu_done_ns();
            else {if(!gpu_clock_) gpu_clock_=std::make_unique<GpuDoneClock>(context_.Get());m.value=gpu_clock_->mark();}
        }
        sw_waits_[1]=sw_waits_[0];sw_waits_[0]=timing.start_ns;   // 2026-11-29 truth mode: the game's frame intervals (Present to Present)
        if(tracked_pair_()) {
            timing.rendered_display_times=rendered_display_times_;
            timing.rendered_locate_cpu_times=rendered_locate_cpu_times_;
            if(alternate_enabled) { // the kept eye's times are those of the locate it was rendered from
                const auto records=alt_effective_();
                for(std::size_t eye=0;eye<2;++eye) {timing.rendered_display_times[eye]=records[eye].display_time;timing.rendered_locate_cpu_times[eye]=records[eye].locate_cpu_time;}
            }
        }
        ContextState::Scope graphics_scope(graphics_state_);
        last_should_render=false;last_views_valid=false;last_tracked_pair=false;
        native_menu_input={};
        last_pointer_layer=false;
        last_layer_submitted=false;last_menu_layer=false;last_authored_camera_layer=false;
        native_object_art_masks_={};native_wrist_art_shown_={};
        authored_camera=scene_render && authored_camera;
        if(!authored_camera) authored_panel_.reset();
        // v1421: the spacewarp submit thread's frame first: from here to the end of this Present the thread is idle, so no OpenXR call of the
        // Present thread (events, xrEndSession, overlays, input, haptics, the real frame) ever runs beside the thread's frame calls
        const auto collect_start=cpu_time_ns();
        sw_q_mine_=false;sw_q_sent_=false;sw_src_=0;QueueGuard queue_guard{*this};   // 2026-12-05 (step 2): a promise this Present makes is cancelled on every way out
        // 2026-12-05 (step 2, Fable 5.2 design): the queued real frame. Only on SteamVR's one thread, in half-rate variable gameplay with the session focused
        // 2026-12-08 reserved slots: this Present's real frame goes to the frame thread's slot loop; the Present that enters runs the old path and starts it after its End
        const bool slot_wanted=slot_pacing && !sl_gen_broken_ && spacewarp_thread && spacewarp_enabled && spacewarp_thread_ready_() && sw_full_ && sw_thread_ok_ /* the thread check runs once here too: a game at full rate never generates, so the generation path never made it */ && !spacewarp_always && !alternate_enabled && !spacewarp_truth && !sl_off_.load() && cpu_time_ns()>=sl_cool_until_.load() &&
            gameplay && !authored_camera && state==XR_SESSION_STATE_FOCUSED && running_ && !exit_requested && !runtime_timing_stalled_ && !resolution_change_ && capture_pending_.empty();
        if(sl_mode_ && !slot_wanted) slot_leave_();
        if(sl_off_.load() && !sl_off_logged_) {sl_off_logged_=true;refresh_log_((std::string("reserved slots: off for this session (")+sl_off_why_+")").c_str());}
        const bool slot_real=slot_wanted && sl_mode_,slot_entering=slot_wanted && !sl_mode_;
        // v1777: both games default to E + Auto. The DOTO G-vs-E test (16:18-16:25) measured G at 68.0 real fps with 22.7 % repeats
        // and E at 46.1 real fps with 0.4 % repeats and 88.3 new images/s, so DOTO's v1776 G default is reverted. Virtual Desktop
        // keeps its own E path. G remains selectable in the VR menu or with build/frame-delivery 6; the VR menu row overrides
        // the startup default for the session.
        if(!delivery_default_done_ && state==XR_SESSION_STATE_FOCUSED && spacewarp_enabled) {
            if(frame_delivery_knob>=0) {delivery_default_done_=true;if(frame_delivery_knob!=delivery_variant) set_delivery_variant(frame_delivery_knob);}
            else if(game_traits::default_free_run_delivery && xr_runtime_name.find("VirtualDesktop")==std::string::npos) {
                delivery_default_done_=true;
                if(delivery_variant!=6) set_delivery_variant(6);
            }
            else delivery_default_done_=true;
        }
        // Delivery F: the presenter starts after one normal End, which seeds the repeat image. The first F Present runs the
        // old path; every later one publishes a packet and never waits for the frame thread.
        const bool pr_selected=presenter_selected_();
        if(pr_selected && !pr_on_.load(std::memory_order_acquire) && !pr_start_pending_) pr_start_pending_=true;   /* this Present still runs the old End path; presenter_seed_ starts F after it */
        if(!pr_selected && (pr_on_.load(std::memory_order_acquire) || pr_start_pending_)) presenter_stop_();
        const bool pr_frame=pr_selected && pr_on_.load(std::memory_order_acquire);

        const bool queue_wanted=!slot_wanted && !pr_frame && steamvr_queued_real && sw_full_ && spacewarp_enabled && !alternate_enabled && !spacewarp_truth && (pacer_.variable || steamvr_queue_half || steamvr_pacing) && pacer_.active && pacer_.k>1 &&
            gameplay && !authored_camera && state==XR_SESSION_STATE_FOCUSED && running_ && !exit_requested && !sw_handed_ && !runtime_timing_stalled_ && !resolution_change_ && capture_pending_.empty() && !sw_q_off_.load();
        if(sw_q_off_.load() && !sw_q_off_logged_) {sw_q_off_logged_=true;refresh_log_("queued real frame: 3 Ends (or layer sets) in a row rejected, off for this session");}
        if(!pr_frame && steamvr_queued_real && sw_full_ && !queue_backpressure_()) {++spacewarp_stuck;return;}   // the previous queued real frame is out first
        if(pr_frame) {}   // the frame thread is in its presenter loop: nothing to collect, no hold
        else if(slot_real) {}   // the frame thread runs the slots: nothing to collect, no hold
        else if(queue_wanted && queue_yield_()) {}   // the slot the thread is waiting for the generated frame is this real frame's: no wait, the generated frame is dropped
        else {
            if(collect_spacewarp_()==2) {++spacewarp_stuck;return;}
            if(!quiesce_hold_(true,queue_wanted && !sw_handed_)) {++spacewarp_stuck;return;}   // v1583 (Fable 5.2): no runtime call of the thread beside this Present's own
        }
        const bool queued_real=sw_q_mine_ || slot_real;   // reserved slots: as a queued frame, no Wait/Begin/End here
        sw_collect_wait_ns_=cpu_time_ns()-collect_start;
        if(sw_full_ && spacewarp_enabled && !alternate_enabled) {if(sw_collect_wait_ns_>=500'000 && !queued_real) {++sw_hold_n_;sw_hold_ns_sum_+=static_cast<std::uint64_t>(sw_collect_wait_ns_);sw_hold_ns_max_=std::max<std::uint64_t>(sw_hold_ns_max_,static_cast<std::uint64_t>(sw_collect_wait_ns_));} else ++sw_direct_n_;}
        if(spacewarp_enabled && !alternate_enabled) {const auto ms=static_cast<double>(sw_collect_wait_ns_)/1e6;++spacewarp_block_hist[ms<.5?0u:ms<2?1u:ms<4?2u:ms<8?3u:ms<12?4u:5u];}
        std::string why;{std::lock_guard<std::mutex> l(sw_job_mutex_);why.swap(sw_inline_fault_);}   // Fable re-review N3: the thread writes it under this lock
        if(!why.empty()) {  // v1440: an OpenXR error at a safe point: the session's recovery, as a fault here would be
            sw_fail_(5445);spacewarp_skip="safe point fault";
            throw XrSessionFault("Spacewarp safe point: "+why);}
        flush_pulses_();
        XrEventDataBuffer event{};event.type=XR_TYPE_EVENT_DATA_BUFFER;
        XrResult result{};
        while((result=xrPollEvent(instance_,&event))==XR_SUCCESS) {
            if(event.type==XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) exit_requested=true;
            if(event.type==XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
                ++state_events;
                state=reinterpret_cast<XrEventDataSessionStateChanged*>(&event)->state;
                if(state!=XR_SESSION_STATE_VISIBLE && state!=XR_SESSION_STATE_FOCUSED) {
                    continuity_.suspend();menu_panel_.reset();authored_panel_.reset();world_ui_pose_valid_=false;views_valid_=false;rendered_mask_=0;
                    settings_.suspend();publish_palm_preview();
                }
                if(state==XR_SESSION_STATE_EXITING || state==XR_SESSION_STATE_LOSS_PENDING) exit_requested=true;
                if(state==XR_SESSION_STATE_READY && !running_) {
                    XrSessionBeginInfo begin{};begin.type=XR_TYPE_SESSION_BEGIN_INFO;begin.primaryViewConfigurationType=XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                    // v1393: a failed begin/end is a session fault, never ridden through (the READY/STOPPING event is already consumed)
                    if(const auto began=xrBeginSession(session_,&begin);XR_FAILED(began)) throw XrSessionFault("Begin game XR session: "+std::to_string(began));
                    running_=true;
                } else if(state==XR_SESSION_STATE_STOPPING) {
                    if(running_) {if(sw_q_mine_) {queue_cancel_();drain_spacewarp_();}running_=false;if(const auto ended=xrEndSession(session_);XR_FAILED(ended)) throw XrSessionFault("End game XR session: "+std::to_string(ended));}
                }
            }
            if(event.type==XR_TYPE_EVENT_DATA_VISIBILITY_MASK_CHANGED_KHR) {
                const auto* changed=reinterpret_cast<const XrEventDataVisibilityMaskChangedKHR*>(&event);
                if(changed->session==session_ && changed->viewIndex<2) visibility_mask_logged_[changed->viewIndex]=false;
            }
            if(event.type==XR_TYPE_EVENT_DATA_DISPLAY_REFRESH_RATE_CHANGED_FB) // plan 1.6 (only with build/auto-refresh-rate: the extension is opt-in)
                refresh_rate_changed_(reinterpret_cast<const XrEventDataDisplayRefreshRateChangedFB*>(&event)->toDisplayRefreshRate,"runtime event");
            if(event.type==XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) {
                const auto* change=reinterpret_cast<const XrEventDataReferenceSpaceChangePending*>(&event);
                if(change->session==session_ && (change->referenceSpaceType==XR_REFERENCE_SPACE_TYPE_LOCAL || (floor_space_ && change->referenceSpaceType==XR_REFERENCE_SPACE_TYPE_STAGE))) {
                    ++reference_events;continuity_.reference_change(change->changeTime);
                }
            }
            event={};event.type=XR_TYPE_EVENT_DATA_BUFFER;
        }
        if(result!=XR_EVENT_UNAVAILABLE) checked(result,"Poll game XR events");
        if(!running_ || exit_requested) {
            if(sw_q_mine_) {queue_cancel_();drain_spacewarp_();}   // step 2 (review M2): the thread idle again before the session goes
            if(!running_) sw_handed_=false;  // v1421: the session ended: a wait the thread handed on is void
            controller_input={};views_valid_=false;rendered_mask_=0;
            settings_.calibration_status(avatar_calibration_.synchronize(reference_epoch(),false));
            return;
        }
        prepare_overlays(gameplay && world_scene && !settings_.open() && !settings_.gameplay_panel_open() && !guide_open_.load());
        XrFrameWaitInfo wait{};wait.type=XR_TYPE_FRAME_WAIT_INFO;
        auto stage_start=cpu_time_ns();
        // Spacewarp: the frame generated after the last real one goes into its own slot first (counted as idle, like the pacing sleep).
        // If the runtime is already at the real frame's slot, that wait is the real frame's.
        bool spacewarp_waited=false;  // v1420/v1421: the thread's handed wait (collected at the start), else (no thread) the v1419 path
        if(pr_frame) {   // delivery F: no runtime call here, the pacer grid still sleeps the game; the presenter's last Wait gives the slot
            /* G: the game is not paced at all (the pre-pin path: thread_paced makes FramePacer::wake return 0); F still sleeps on the pacer grid */
            pacer_.thread_paced=pr_free_run_();
        } else if(slot_real) {frame_=slot_frame_state_(timing.start_ns);spacewarp_waited=true;sw_real_wait_ns_=cpu_time_ns();}   // reserved slots: this frame's slot, predicted
        else if(queued_real) {   // 2026-12-05 (step 2): the slot is promised, not here: this frame is posed for the predicted state; its Begin and End are the thread's
            {std::lock_guard<std::mutex> l(sw_job_mutex_);frame_=sw_q_.predicted;}
            spacewarp_waited=true;sw_real_wait_ns_=cpu_time_ns();
            if(sw_full_) ++spacewarp_slot_src[4];
        }
        else if(sw_handed_) {frame_=sw_handed_frame_;sw_handed_=false;spacewarp_waited=true;sw_real_wait_ns_=sw_handed_wait_ns_;if(sw_full_) ++spacewarp_slot_src[sw_src_?static_cast<std::size_t>(sw_src_):2u];}
        else {spacewarp_waited=submit_spacewarp_();if(sw_full_ && !spacewarp_waited) ++spacewarp_slot_src[0];}
        if(!spacewarp_waited) {
            frame_={};frame_.type=XR_TYPE_FRAME_STATE;
            if(const auto wake=pacer_.wake(cpu_time_ns())) { // v841: sleep to the locked cadence (the bulk on a high-resolution timer, the rest spun)
                static thread_local const HANDLE timer=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);
                for(auto remaining=wake-cpu_time_ns();remaining>0;remaining=wake-cpu_time_ns()) {
                    LARGE_INTEGER due{};due.QuadPart=-(remaining-1'000'000)/100;
                    if(remaining>1'500'000 && timer && SetWaitableTimer(timer,&due,0,nullptr,nullptr,FALSE)) WaitForSingleObject(timer,50); else SwitchToThread();
                }
            }
            if(pr_frame) {presenter_unpaced_gate_();frame_=presenter_frame_state_();}
            else checked(frame_call_(0,[&] {return xrWaitFrame(session_,&wait,&frame_);}),"Wait game XR frame");
            sw_real_wait_ns_=cpu_time_ns();
            if(!pr_frame && sw_inline_mode_) sw_steam_open_.add(sw_real_wait_ns_,frame_.predictedDisplayTime);   // v1581: a measured wait only (a handed slot's time is computed)  // v1440: the next slot opens a display period after this
        }
        timing.waited=true;timing.wait_ns=cpu_time_ns()-stage_start; // includes the pacing sleep: the governor counts both as idle
        pacer_.miss_lock=pacer_miss_lock;
        // Spacewarp's own cadence rule: half rate as soon as the frame's work exceeds a period (the frames in between are generated, not
        // missed), full rate again below 0.8; `always` holds half rate. Without spacewarp the pacer's defaults (1.4 / 1.1).
        // Auto (headset 2026-11-19: "switching on and off in the wrong places"): the rule reads the 80th percentile of the frame's work
        // (the frames that miss are the slow ones; the median hovered at the threshold) and every change is held at least 5 s.
        const bool spacewarp_paced=spacewarp_enabled && !alternate_enabled && !spacewarp_truth;   // truth mode: the full rate
        // v1419 (user, headset v1418: "kicks in a little late"): Auto locks at 0.9 periods of work (80th percentile) and 0.5 s after an
        // unlock; it still leaves half rate only below 0.8 periods and 5 s after a lock
        pacer_.lock_tenths=spacewarp_paced?(spacewarp_always?0:9):FramePacer::default_lock_tenths;
        pacer_.unlock_tenths=spacewarp_paced?(spacewarp_always?0:8):FramePacer::default_unlock_tenths;
        pacer_.decide_percent=spacewarp_paced && !spacewarp_always?80u:50u;
        pacer_.min_hold_ns=spacewarp_paced?5'000'000'000:FramePacer::default_min_hold_ns;
        pacer_.lock_hold_ns=spacewarp_paced?500'000'000:-1;
        pacer_.fast_lock=spacewarp_paced;  // v1420: lock on the first missed slots, keep slow frames in the window
        const auto waited_ns=cpu_time_ns();
        // variable rate: a wait for the thread's slot is idle time (else the work never falls under the threshold that leaves spacewarp)
        // 2026-12-05 (user, SteamVR v1639: "variable mode should be enabled always. It's new default. Why it wasn't enabled?"): the automatic exit
        // below turned it off above 1.9 periods of work, and a GPU-bound SteamVR frame sat right there (on 19 % of the session, 61 switches).
        // v1641 kept it always on and was worse (empty slots, see spacewarp_variable_auto), so the exit is the default again;
        // build/spacewarp-variable-always keeps it on.
        if(!spacewarp_variable_auto) sw_variable_on_=true;
        else if(const bool fits=spacewarp_variable::fits(sw_variable_on_,pacer_.work_median(),pacer_.base);fits!=sw_variable_on_ && !(steamvr_pacing && sw_full_) && (!fits || waited_ns-sw_variable_off_at_>5'000'000'000)) {   // flow pacing: no variable enter/exit at all
            sw_variable_on_=fits;if(!fits) sw_variable_off_at_=waited_ns;++spacewarp_variable_switches[fits?1u:0u];  // held 5 s: this mode's own work (the retarget pass) is larger than half rate's, and the two would alternate
        }
        // 2026-12-07 (user): every runtime but Virtual Desktop is pinned, on the one thread (sw_full_) and on the inline path alike (SteamVR without the own device, Meta/Oculus, WMR, Pimax, Varjo, ...)
        // 2026-12-07 (plan, Virtual Desktop; knob build/vd-pin-k3): VD keeps its k 1<->2 and variable rate; a game that does not fit two periods (work median over 2.1 T for 1 s)
        // gets the pinned k rule for k >= 3 (variable off there; VD's own xrWaitFrame picks every slot, no hold), and goes back once the rule comes down to k=2
        if(vd_pin_k3 && spacewarp_paced && sw_thread_ok_ && !sw_full_) {
            if(!sw_vd_pin_) {
                // the work median is clipped at k periods there: what tells is the real frames' display step (> 2.5 T on most frames: the game misses k=2)
                const XrTime d=frame_.predictedDisplayTime;if(sw_vd_prev_disp_>0 && d>sw_vd_prev_disp_ && pacer_.base>0) sw_vd_slow_+=((d-sw_vd_prev_disp_)*2>pacer_.base*5?1.:0.)-sw_vd_slow_*.05;   // EMA x20
                sw_vd_prev_disp_=d;
                sw_vd_late_-=sw_vd_late_*.05;   // generated frames that missed their slot (EMA x20)
                const bool over=pacer_.k>=2 && (sw_vd_slow_>6 || sw_vd_late_>10);   // or half the generated frames late: the game does not fit 2T   // > 30 % of recent frames (a 2.4 T game alternates 2- and 3-period steps)
                if(!over) sw_vd_over_since_=0;else if(!sw_vd_over_since_) sw_vd_over_since_=waited_ns;
                else if(waited_ns-sw_vd_over_since_>1'000'000'000 && waited_ns-sw_vd_left_at_>5'000'000'000) {sw_vd_pin_=true;sw_vd_over_since_=0;pacer_.pin_restart();++spacewarp_vd_pins;}
            } else if(pacer_.pin_settled() && pacer_.pinned_k<=2) {sw_vd_pin_=false;sw_vd_left_at_=waited_ns;sw_vd_slow_=sw_vd_late_=0;sw_vd_prev_disp_=0;}
        } else sw_vd_pin_=false;
        /* v1724: the SteamVR cadence row's own value wins over a stale forced k. A row back on Auto (0) must clear a 2/3 from an
           earlier selection; otherwise pin_frozen kept the pinned cadence at that k for the rest of the session, and the Auto miss
           rule never ran (headset v1723: "auto":true,"k":2,"changes":0 while most real frames missed their k=2 slot). */
        if(settings_enabled_ && settings_.cadence()==0) steamvr_pinned_k_menu=0;
        sw_pinned_=steamvr_half_pinned && spacewarp_paced && (sw_full_ || (spacewarp_thread && spacewarp_inline && sw_thread_checked_ && !sw_thread_ok_) || sw_vd_pin_);pacer_.pin_auto=sw_pinned_ && !pr_free_run_();const int forced_k=steamvr_pinned_k_menu>0?steamvr_pinned_k_menu:steamvr_pinned_k_force;pacer_.pin_frozen=forced_k>0;pacer_.pin_auto_max_k=(!spacewarp_per_slot && (delivery_variant==3 || delivery_variant==4) && !pr_frame && !sw_vd_pin_ && forced_k<=0)?2:0;if(!pacer_.pin_auto) pacer_.pinned_k=0;else if(pacer_.pin_frozen) pacer_.pinned_k=forced_k;   // a forced k still measures (lab: the cost at a fixed k); v1776: E with one generated pass must not Auto-park at k=3 (the second gap would repeat); v1775: the unpaced G presenter must not corrupt Auto's pin state for E/D
        sw_flow_=steamvr_pacing && sw_full_ && spacewarp_paced && !sw_pinned_;   // flow: the one thread queues every real frame (queue_wanted); variable's claim/retarget machinery stays off, so there is no variable enter/exit to flap
        pacer_.variable=spacewarp_variable && spacewarp_paced && sw_thread_ok_ && sw_variable_on_ && !sw_flow_ && !sw_pinned_ && !pr_frame;   // v1589 (user 2026-12-02): with one thread too (SteamVR); v1741: never beside the F/G presenter, which owns the pacing
        if(spacewarp_variable && spacewarp_paced && pacer_.k>1) ++spacewarp_variable_frames[pacer_.variable?0u:1u];
        const bool steam=spacewarp_paced && ((spacewarp_thread && spacewarp_inline && sw_thread_checked_ && !sw_thread_ok_) || sw_full_);   // v1581: SteamVR's one-thread path
        pacer_.backoff_enabled=sw_flow_;
        if(sw_flow_) {pacer_.lock_tenths=10;pacer_.unlock_tenths=7;}   // flow hysteresis: lock above 1.0 periods of work, leave below 0.7 (was 0.9 / 0.8), read on the 80th percentile, 15 s hold
        if(steam) pacer_.min_hold_ns=15'000'000'000;   // headset v1580: 35 changes of rate in 8 min, each a visible hitch; leave half rate after 15 calm seconds
        const auto inline_spent=sw_inline_spent_ns_;sw_inline_spent_ns_=0;   // v1582 (Fable 5.2): SteamVR's call time inside the frame is not scene work
        // 2026-12-05 (Fable 5.2): on SteamVR's one thread the real frame waits for its slot in the collect/hold above, never in xrWaitFrame: idle
        // with variable off too (else the work read 2T, variable could never come back and the pacer never left half rate before a menu)
        if(const auto rc=render_change_ns_.load(std::memory_order_relaxed);rc!=render_change_seen_) {   // a render size / FSR mode change: the pacer drops the spike (frame_pacer.hpp begin_resize)
            render_change_seen_=rc;if(steamvr_resize_recover) {pacer_.begin_resize(waited_ns);for(auto& prev:sw_prev_) prev.valid=false;sw_settle_until_=GetTickCount64()+1000;sw_settle_min_=GetTickCount64()+250;
                /* v1764: the pass-cost meters describe the old scene; clear them so the scheduler re-learns the pass cost at the new size. */
                sw_gen_gpu_.reset_stats();sw_gen_own_gpu_.reset_stats();
                /* v1767: drop generated frames made at the old size / camera setup. Their stored views carry the old FOV/aspect,
                   so showing one after a resolution or upscale change left it misaligned with the camera view (2026-12-15 09:06).
                   Real frames and the presenter itself are untouched; fresh gaps regenerate at the new size. */
                try {std::lock_guard<std::mutex> l(pr_mutex_);for(auto& g:pr_gen_) {g.on=false;g.busy=false;}} catch(...) {}}}
        // 2026-12-07 (PLAN-pacing-crossreview): the one thread's slot is the only clock (no pacing sleep); the pinned cadence samples focused gameplay only, its work leaves the runtime's
        // Begin/End time out, and its down rule reads the GPU-inclusive cost of the Present before this one (max(arrival, GPU done) - the slot before; not done yet: now, a lower bound)
        pacer_.thread_paced=(sw_full_ && !pr_frame) || (pr_frame && pr_free_run_());pacer_.pin_k1=steamvr_pin_k1;pacer_.pin_rt_stall=sw_rt_max_ns_.exchange(0);   /* delivery F: no blocking Wait of the game, so the pacer grid is a real sleep; G: free-run, no sleep */
        pacer_.pin_sample=gameplay && !authored_camera && state==XR_SESSION_STATE_FOCUSED && !resolution_change_;
        pacer_.pin_tail_p95_ns=lab_tail_ns>=0?lab_tail_ns:(gm_game_us_.size()>=8?gm_game_us_.pct(95):0)*1000;
        pacer_.pin_fill_ns=lab_fill_ns>=0?lab_fill_ns:(gm_game_us_.size()>=8?gm_game_us_.pct(50):0)*1000+(gm_gen_us_.size()>=8?gm_gen_us_.pct(50):0)*1000;   /* v1720: the fill rule's tail + generation pass */
        pacer_.pin_gpu_cost=0;
        if(sw_pinned_) if(const auto& m=gpu_marks_[(present_count_-1)%gpu_marks_.size()];m.present==present_count_-1 && m.prev_ret>0) {
            std::int64_t done=m.lab_done?m.lab_done:gpu_clock_?gpu_clock_->done_at(m.value):0;
            if(m.lab_done || m.value) {if(!done || done>waited_ns) done=waited_ns;
                // the mod's own tail of the Present before (this frame's game work is queued behind it): its GPU-done time (FramePacer::pin_gpu_cost_of)
                std::int64_t ours_end=0,ours_done=0;
                if(const auto& o=gpu_marks_[(present_count_-2)%gpu_marks_.size()];o.present==present_count_-2 && o.ours_end>0) {ours_end=o.ours_end;ours_done=o.lab_ours_done?o.lab_ours_done:gpu_clock_?gpu_clock_->done_at(o.ours_value):0;if(!ours_done && o.ours_value) ours_done=waited_ns;}   // marked, not done yet: still stalling now
                gpu_ours_stall_ns_=ours_done>ours_end && ours_end>0?ours_done-ours_end:0;
                pacer_.pin_gpu_cost=gpu_cost_ns_=pacer_.pin_gpu_cost_of(m.prev_ret,m.arrival,done,m.calls,ours_end,ours_done);++gpu_cost_known_;}
        }
        if(sw_pinned_ || pr_free_run_()) gpu_meas_resolve_();
        const auto call_spent=sw_pinned_?sw_call_spent_ns_:0;sw_call_spent_ns_=0;
        const std::int64_t idle_ns=timing.wait_ns+inline_spent+call_spent+((pacer_.variable || sw_full_)?sw_collect_wait_ns_:0);
        pacer_.pin_work_override=0;
        if(sw_prev_ret_>0) {   /* the cost parts (status pacer.pin.cost_parts): the work splits into the game's CPU up to its Present and the time inside Present that no wait explains (the mod's own CPU, blocking on GPU / own-device fences) */
            const auto& mk=gpu_marks_[present_count_%gpu_marks_.size()];const std::int64_t calls_at_mark=mk.present==present_count_?mk.calls:0;
            /* G: sw_prev_ret_ is inside the previous hook, before its packet wait and pacing sleep; pr_game_work_from_ns_ is
               stamped after both, so this is the game's own work (the wait and the sleep must not count: a sleep folded
               into the measured work would cap the rate at the very cadence it made, R/2 forever). */
            const bool g=pr_free_run_();
            const std::int64_t from=g?pr_game_work_from_ns_:sw_prev_ret_;
            const std::int64_t game_cpu=from>0?std::max<std::int64_t>(0,timing.start_ns-from-(g?0:calls_at_mark)):0;
            if(game_cpu>0 && (sw_pinned_ || g) && pacer_.pin_sample) {
                pc_game_cpu_.add(game_cpu);
                if(g) {pc_game_cpu_recent_.add(game_cpu);pr_cpu_med_ns_=pc_game_cpu_recent_.size()>=16?pc_game_cpu_recent_.pct(50):0;
                    const auto now=cpu_time_ns();pr_cpu_win_[pr_cpu_win_n_++%pr_cpu_win_.size()]={now,game_cpu};
                    pr_cpu_p90_ns_=presenter_cpu_p90_(now);}
            }
            if(sw_pinned_ && pacer_.pin_sample) {pc_in_present_.add(waited_ns-timing.start_ns-idle_ns+calls_at_mark>0?waited_ns-timing.start_ns-(idle_ns-calls_at_mark):0);pc_call_.add(call_spent);pc_xr_wait_.add(timing.wait_ns);pc_inline_.add(inline_spent);pc_collect_.add(sw_collect_wait_ns_);pc_interval_.add(waited_ns-sw_prev_ret_);}
            if(sw_pinned_ && pin_cost_v2 && mk.present==present_count_ && game_cpu>0) pacer_.pin_work_override=game_cpu;}
        if(pr_free_run_() && !pacer_.pin_sample) {pr_cpu_med_ns_=0;pr_cpu_p90_ns_=0;pr_cpu_win_n_=0;pc_game_cpu_recent_.clear();}   /* a menu's work is not the game's: freeze the cap rather than let a stale median climb */
        pacer_.update(waited_ns,idle_ns,frame_.predictedDisplayTime,frame_.predictedDisplayPeriod,steady_pacing && !alternate_enabled && spacewarp_paced);   /* v1703 (user): without frame generation the game runs as fast as it can, no half-rate lock */
        sw_prev_ret_=waited_ns;
        if(pacer_.period_changes!=sw_period_changes_) {   // v1584: the measured refresh period changed (the user switched the rate)
            sw_period_changes_=pacer_.period_changes;char text[96];std::snprintf(text,sizeof text,"xr-refresh: measured display period -> %.1f Hz",pacer_.base>0?1e9/static_cast<double>(pacer_.base):0.);refresh_log_(text);}
        if(pacer_.variable && sw_real_wait_ns_>0 && !queued_real) sw_opening_.add(sw_real_wait_ns_,frame_.predictedDisplayTime);   // step 2: a promised slot has no measured opening
        if(pacer_.variable && pacer_.k>1 && pacer_.base>0) {
            ++spacewarp_claim_frames;const auto base=pacer_.base;
            if(sw_variable_prev_>0) {const auto step=(frame_.predictedDisplayTime-sw_variable_prev_+base/2)/base;++spacewarp_variable_steps[step<=1?0u:step==2?1u:step==3?2u:3u];}
            sw_variable_prev_=frame_.predictedDisplayTime;
            if(rendered_display_times_[0]>0) {const auto off=frame_.predictedDisplayTime-rendered_display_times_[0];
                ++spacewarp_variable_miss[off>-base/2 && off<base/2?0u:off>=base/2 && off<base+base/2?1u:off<=-base/2 && off>-base-base/2?2u:3u];}
        } else sw_variable_prev_=0;
        update_refresh_rate_(waited_ns,timing.wait_ns); // plan 1.6: no-op unless build/auto-refresh-rate and the runtime offers rates
        timing.display_time=frame_.predictedDisplayTime;timing.display_period=frame_.predictedDisplayPeriod;
        /* G's frame state is the game's own target line, not the runtime's Wait: a free-running game presents several packets per
           throttled refresh and the same target repeats, which the runtime stall watchdog read as a frozen runtime. The presenter's
           last Wait display is the runtime's clock there. */
        watch_runtime_timing_(pr_free_run_()?pr_display_.load(std::memory_order_relaxed):frame_.predictedDisplayTime);  // v1456
        XrFrameBeginInfo begin{};begin.type=XR_TYPE_FRAME_BEGIN_INFO;
        stage_start=cpu_time_ns();
        // v1393: a failed xrBeginFrame after a successful xrWaitFrame leaves a waited frame that was never begun (the next xrWaitFrame may
        // block on it), and there is no open frame to abandon: a session fault.
        if(!queued_real && !pr_frame) {   // step 2: a queued frame's Begin is the thread's, at the slot's opening; delivery F: the presenter's
            if(const auto began=frame_call_(1,[&] {return rt_timed_([&] {return xrBeginFrame(session_,&begin);});});XR_FAILED(began)) throw XrSessionFault("Begin game XR frame: "+std::to_string(began));
            frame_open_=true;
        }
        timing.begin_ns=cpu_time_ns()-stage_start;stage_start=cpu_time_ns();
        XrViewLocateInfo locate{};locate.type=XR_TYPE_VIEW_LOCATE_INFO;locate.viewConfigurationType=XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        // Native eyes are prepared after this Present, rendered in the next interval and submitted at the Present after that (the engine
        // pipeline is one frame deep, alternate_display_frame): v794 locates views and hands for that display, two of the runtime's periods
        // ahead. locate_periods 1 (knob build/legacy-locate-horizon) is the pre-v794 horizon, one period short of the image.
        // v890: unlocked, the median measured step (frame_pacer.hpp DisplayHorizon; knob build/legacy-display-horizon = the period rule).
        display_horizon_.add(frame_.predictedDisplayTime);
        const bool queued_half=queued_real && !pacer_.variable && steamvr_queue_half_horizon;   // 2026-12-06 (SV): a queued real frame at half rate is shown at the next free slot, one period after the last End, as in variable mode: locate for that slot, not k periods ahead
        const auto period_horizon=(queued_half?(pacer_.base>0?pacer_.base:frame_.predictedDisplayPeriod):pacer_.period(frame_.predictedDisplayPeriod))*locate_periods; // v841: the locked cadence, not the runtime's flip-flopping period
        if(slot_real) locate_display_time_=slot_reserve_(cpu_time_ns(),frame_.predictedDisplayTime);else   // reserved slots: located for the slot it is reserved
        locate_display_time_=frame_.predictedDisplayTime+(median_horizon && !(pacer_.active && pacer_.k>1 && !pacer_.variable && !queued_half)?
            display_horizon_.ahead(static_cast<unsigned>(locate_periods),period_horizon):period_horizon);
        locate.displayTime=locate_display_time_;locate.space=local_;
        XrViewState view_state{};view_state.type=XR_TYPE_VIEW_STATE;
        for(auto& view:views_) {view={};view.type=XR_TYPE_VIEW;}
        uint32_t count{};checked(xrLocateViews(session_,&locate,&view_state,2,&count,views_.data()),"Locate game XR views");
        located_view_flags_=view_state.viewStateFlags;
        locate_cpu_time_=cpu_time_ns();
        pred_drift_sample_();   // v1690
        constexpr XrViewStateFlags valid=XR_VIEW_STATE_ORIENTATION_VALID_BIT|XR_VIEW_STATE_POSITION_VALID_BIT;
        views_valid_=count==2 && (view_state.viewStateFlags&valid)==valid;
        last_should_render=frame_.shouldRender!=XR_FALSE;last_views_valid=views_valid_;
        log_visibility_mask_();
        update_visibility_stamp_();
        update_fovea_();
        if(continuity_.advance(state==XR_SESSION_STATE_VISIBLE || state==XR_SESSION_STATE_FOCUSED,
            last_should_render,views_valid_,frame_.predictedDisplayTime)) {
            menu_panel_.reset();authored_panel_.reset();world_ui_pose_valid_=false;rendered_mask_=0;
        }
        last_tracked_pair=tracked_pair_();
        sample_input();
        // User's illustrated guide owns the right stick before settings or native menu navigation can see it.
        guide_temple_input=controller_input;
        const auto guide_nav=guide_navigation_.update(guide_open() || combined_settings_page_(),controller_input.turn_x,controller_input.turn_y,controller_input.right_click,
            controller_input.active && state==XR_SESSION_STATE_FOCUSED);
        guide_page_delta(guide_nav.delta);
        if(guide_nav.consume) {controller_input.turn_x=controller_input.turn_y=0;controller_input.right_click=false;}
        // Preserve squeeze actions before the paused overlay consumes controls.
        // Recognize raw Y before settings consumes input. Only the exact native pause state permits the paused shortcut;
        // wheel/title/loading are not Pause. Legacy keeps the previous gameplay settings panel and paused short-Y shortcut.
        const bool panel_drawable=SettingsMenuLayout::gameplay_drawable(gameplay,authored_camera,continuity_.usable() && ((left && right) || (alternate_enabled && (left || right))), // alternate eye: one fresh eye per frame
           
            !tracked_gameplay_required_ || tracked_pair_(),views_valid_,settings_chain_!=XR_NULL_HANDLE);
        const bool hold_ready=y_hold_enabled && state==XR_SESSION_STATE_FOCUSED && controller_input.active;
        const bool hold_gameplay=gameplay && !authored_camera && continuity_.usable() && views_valid_ &&
            (!legacy_hold_y_settings || (settings_enabled_ && panel_drawable));
        const auto hold_screen=!hold_ready?YHoldMenu::Screen::unavailable:
            hold_gameplay?YHoldMenu::Screen::gameplay:
            !gameplay && settings_available && settings_enabled_?YHoldMenu::Screen::pause:YHoldMenu::Screen::unavailable;
        const auto hold=y_hold_menu_.update(controller_input.y,y_hold_blocked.load(),hold_screen,settings_.open(),legacy_hold_y_settings,
            std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(),
            [&]() {const auto owned=y_hold_owned_now.load();return controller_input.menu_modifier || (owned && owned());});
        if(hold.blocked_press) ++y_hold_blocked_presses;
        if(hold.pause || hold.settings) {++y_hold_fires;y_hold_last_ms=static_cast<UINT64>(hold.held_s*1000);}
        if(hold.settings) y_hold_settings_pending_=true;
        controller_input.pause_request=hold.pause;
        // An opening settings update must see the held Y to seed its edge state. A native Pause event suppresses it immediately.
        if(hold.suppress_y && !hold.settings) {controller_input.y=false;controller_input.suppress_y=true;}
        const bool raw_both_grips_held=controller_input.left_grip>=.8f && controller_input.right_grip>=.8f;
        // In menus a left-grip squeeze re-places the menu where the user is looking.
        const bool menu_grip=controller_input.left_grip>=.6f;
        if(menu_grip && !menu_grip_was_ && (!scene_render || settings_.open()) && controller_input.right_grip<.5f) {
            menu_panel_.summon();
        }
        menu_grip_was_=menu_grip;
        const float raw_right_trigger=controller_input.right_trigger;
        const bool raw_input_active=controller_input.active;
        bool settings_consumed=false;
        std::optional<PanelPointer> pointer;
        // The game's own options page shows these rows (also without saved settings: then changes last for this session).
        {const auto now_ms=GetTickCount64();if(now_ms>=native_rows_tick_) {
            native_rows_tick_=now_ms+250;
            // While the page is open it also gets the rule for what its rows become after a change (a copy of the settings, read by the drain thread).
            NativeOptionsPage::publish(native_settings::rows(settings_),NativeOptionsPage::showing.load()?native_settings::resolver(settings_):NativeOptionsPage::Resolver{});}}
        if(settings_enabled_) {
            // v1073 (user: "delete the old VR menu; the user must not see it when holding any buttons; the only way to VR settings is Pause >
            // VR Settings"): nothing opens the drawn panel any more - not the menu item's fallback request, not a Y hold, not a Y press.
            settings_requested.store(false);
            // never consume input while the panel is not drawn (v1248: a flat-fallback frame keeps it). ImGui menu: opening it switches alternate eye to
            // paired rendering, and that hand-off frame has no drawable pair, so only a run of undrawable frames closes it (the old panel closed on the first one).
            undrawable_run_=settings_.gameplay_panel_open() && !panel_drawable && !unpaired_flat_frame?undrawable_run_+1:0;
            if(undrawable_run_>(imgui_menu_enabled?10u:0u)) {settings_.suspend();++imgui_undrawable_closes;undrawable_run_=0;}
            settings_in_world_=gameplay && settings_.open();
            if(settings_.open()) {
                constexpr XrSpaceLocationFlags valid_pose=XR_SPACE_LOCATION_ORIENTATION_VALID_BIT|XR_SPACE_LOCATION_POSITION_VALID_BIT;
                const auto& aim=aim_locations[1];
                if((aim.locationFlags&valid_pose)==valid_pose) {
                    const auto& p=aim.pose;
                    const auto view=menu_view();
                    if(const auto hit=panel_pointer({{p.position.x,p.position.y,p.position.z},{p.orientation.x,p.orientation.y,p.orientation.z,p.orientation.w}},native_menu_pose(),view.width,view.height)) pointer=SettingsMenuLayout::pointer(*hit);
                }
            }
            const auto current_reference=reference_epoch();
            if(avatar_prompt_reference_epoch_ && current_reference!=avatar_prompt_reference_epoch_) {
                avatar_calibration_.synchronize(current_reference,false);
                settings_.calibration_status(avatar_calibration_.state());settings_.calibration_identity_changed();
            }
            avatar_prompt_reference_epoch_=current_reference;
            {   // the fit starts from what the game uses now (palm_offsets() is ignored while the page is open)
                const auto now=std::chrono::steady_clock::now();
                palm_fit_dt_=settings_update_time_.time_since_epoch().count()?std::clamp(std::chrono::duration<double>(now-settings_update_time_).count(),0.,.1):0.;
                settings_update_time_=now;
                settings_.palm_offsets(palm_offset_stored(0),palm_offset_stored(1));
            }
            auto settings_input=controller_input;
            // A paused tap of Y must not bypass the new hold, but Y still closes an open panel and serves calibration pages.
            if(!settings_.open()) settings_input.y=false;   // v1073: Y never opens the drawn panel
            if(combined_close_pending_.exchange(false) && settings_.gameplay_panel_open()) settings_.suspend(); // combined menu: the temple gesture closes page 1
            if(combined_open_pending_.exchange(false) && imgui_menu_enabled) y_hold_settings_pending_=true; // page 1 opens like the Y hold
            if(imgui_menu_enabled && y_hold_settings_pending_) {y_hold_settings_pending_=false;if(gameplay && !settings_.open()) {settings_.open_from_gameplay();settings_input.y=controller_input.y;++imgui_hold_opens;}} // the held Y seeds the panel's edge state, so it does not read as a closing press // ImGui VR menu: the gameplay hold opens it
            auto changes=settings_.update(settings_input,gameplay || unpaired_flat_frame,state==XR_SESSION_STATE_FOCUSED,pointer,settings_available,palm_fit_dt_);
            // v1073: the drawn panel may show only the avatar calibration page started from the game's own VR Settings page (its Calibrate row).
            // Anything else - the old settings page, the automatic recalibration prompt in a menu - is closed before it is ever drawn.
            if(settings_.open() && !imgui_menu_enabled && !(settings_.calibration_page() && settings_.native_calibration())) {settings_.suspend();changes.opened=false;++old_panel_blocked;}
            if(changes.palm_offset) confirm_palm_offset(changes.palm_offset->side,changes.palm_offset->value);
            // The game's own options page ("VR Settings"): its values and actions take the panel's path (apply, save, calibrate).
            {std::vector<NativeOptionsPage::Kind> page_kinds;
             if(const auto values=NativeOptionsPage::take_values(&page_kinds))
                native_settings::merge(changes,native_settings::apply(settings_,*values,page_kinds.size()>static_cast<std::size_t>(native_settings::edge_aa) && page_kinds[native_settings::edge_aa]==NativeOptionsPage::Kind::slider));}
            for(const int row:NativeOptionsPage::take_actions()) native_settings::merge(changes,native_settings::action(settings_,row));
            const auto old_calibration_state=avatar_calibration_.state();
            const auto calibration_state=avatar_calibration_.synchronize(reference_epoch(),
                settings_.open() && settings_.calibration_page() && !settings_.measurements_page() && !settings_.hand_fit_page() && !gameplay && state==XR_SESSION_STATE_FOCUSED);
            if(calibration_state!=old_calibration_state) settings_.calibration_status(calibration_state);
            if(changes.calibrate) {
                calibration_floor_y_.reset();
                if(floor_space_) {
                    XrSpaceLocation floor{};floor.type=XR_TYPE_SPACE_LOCATION;
                    if(xrLocateSpace(floor_space_,local_,locate_display_time_,&floor)==XR_SUCCESS)calibration_floor_y_=xr_floor_datum(floor);
                }
                if(avatar_measurements_) avatar_calibration_.begin(reference_epoch(),*avatar_measurements_,calibration_floor_y_,settings_.player_measurements());
                else settings_.calibration_status(AvatarCalibrationState::dimensions_unsupported);
            }
            if(settings_.open() && !gameplay && settings_.calibration_page() && !settings_.measurements_page() && !settings_.hand_fit_page() && avatar_measurements_) {
                std::array<TrackedPose,2> hands{};
                for(unsigned side=0;side<2;++side) {
                    const auto& p=grip_locations[side].pose;
                    hands[side]={{p.position.x,p.position.y,p.position.z},{p.orientation.x,p.orientation.y,p.orientation.z,p.orientation.w}};
                }
                TrackedPose head{};
                if(views_valid_) head=eye_centre_pose(
                    {{views_[0].pose.position.x,views_[0].pose.position.y,views_[0].pose.position.z},{views_[0].pose.orientation.x,views_[0].pose.orientation.y,views_[0].pose.orientation.z,views_[0].pose.orientation.w}},
                    {{views_[1].pose.position.x,views_[1].pose.position.y,views_[1].pose.position.z},{views_[1].pose.orientation.x,views_[1].pose.orientation.y,views_[1].pose.orientation.z,views_[1].pose.orientation.w}});
                constexpr XrViewStateFlags tracked_head=XR_VIEW_STATE_ORIENTATION_TRACKED_BIT|XR_VIEW_STATE_POSITION_TRACKED_BIT;
                const auto observed=avatar_calibration_.observe(head,hands,grip_tracked_hands,
                    views_valid_ && (view_state.viewStateFlags&tracked_head)==tracked_head && state==XR_SESSION_STATE_FOCUSED,
                    raw_both_grips_held,GetTickCount64(),reference_epoch());
                settings_.calibration_status(observed,avatar_calibration_.progress());
                settings_.calibration_environment(avatar_calibration_.stage(),calibration_floor_y_.has_value());
            }
            if(changes.resolution) resolution_change_=changes.resolution;
            if(changes.turning) turning_change_=changes.turning;
            if(changes.temporal_aa) {temporal_change_=changes.temporal_aa;upscale_due_=0;} // a picked mode carries its own scale (the preset)
            if(changes.upscale_percent) upscale_due_=GetTickCount64()+250;
            if(upscale_due_ && GetTickCount64()>=upscale_due_) {upscale_due_=0;temporal_change_=settings_.temporal_aa();} // same path as an AA mode change (FSR 4 Native <-> Quality)
            if(changes.hud_percent) hud_change_=changes.hud_percent;
            if(changes.controls_guide) {if(combined_settings_page_()) guide_page_delta(1);else toggle_guide(!gameplay);} // combined menu: the row is page 2
            if(guide_stick_blocked()) {controller_input.turn_x=controller_input.turn_y=0;controller_input.right_click=false;}
            if(guide_from_menu_ && gameplay) {guide_open_=false;guide_from_menu_=false;} // opened over the pause menu: back in the game, it goes
            if(changes.recenter) {
                continuity_.recenter();rendered_mask_=0;menu_panel_.reset();world_ui_pose_valid_=false;guide_placed_=false;
                settings_.calibration_status(avatar_calibration_.synchronize(reference_epoch(),false));
            }
            if(changes.antialiasing) {
                if(*changes.antialiasing && !antialiasing_) {
                    Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);
                    antialiasing_=std::make_unique<EyeAntialiasing>(device.Get());
                }
                antialiasing_enabled_=*changes.antialiasing;
            }
            if(!preferences_file_.empty() && (changes.resolution || changes.antialiasing || changes.turning || changes.mirror || changes.sharpness || changes.temporal_aa || changes.upscale_percent || changes.hud_percent || changes.controls_hint || changes.crosshair || changes.scripted_recenter || changes.cutscene_mode || changes.player_measurements || changes.renderer))
                save_preferences(preferences_file_,settings_.preferences());
            // Includes squeeze: holding the calibration pose must not open the native weapon selector.
            if(changes.consume) {controller_input={};settings_consumed=true;}
            if(changes.test_unlock) test_unlock_requested=true;
            if(changes.cadence) {steamvr_pinned_k_menu=*changes.cadence;try {refresh_log_((std::string("steamvr cadence: ")+(steamvr_pinned_k_menu?std::to_string(steamvr_pinned_k_menu):std::string("auto"))).c_str());} catch(...) {}}
            if(changes.delivery) set_delivery_variant(*changes.delivery);   // v1690 frame delivery test (session only)
            if(changes.renderer) {renderer_live_=settings_.renderer_capable()?*changes.renderer:0;afw::runtime().requested=renderer_live_.load()==2;} // Apply: live
            publish_palm_preview(); // the fit page opened, was nudged, confirmed or left
        }
        // Notes (2) get no pointer: pointer input switches the game to keyboard glyphs ("Esc Close") and a note has nothing to click.
        // The wheel keeps it: its sector selection runs through the native pointer (without it the wheel ignored the cursor).
        if(wheel_dial_on_.load()) { // v1129 diagnostic: on frames the hand points at an item, which check below holds the pointer back (journal wheel_pointer)
            const unsigned fail=(!native_pointer_enabled_?1u:0u)|(world_ui_kind_==2?2u:0u)|(world_ui_kind_==1 && !wheel_native_pointer?4u:0u)|
                (world_ui_kind_!=0 && !world_ui_source_?8u:0u)|(scene_render?16u:0u)|(cinematic?32u:0u)|(settings_.open()?64u:0u)|
                (!continuity_.usable()?128u:0u)|(state!=XR_SESSION_STATE_FOCUSED?256u:0u)|(!controller_input.active?512u:0u)|
                (world_ui_kind_!=1?1024u:0u)|(!hand_wheel_mode.load()?2048u:0u);
            wheel_gate_fail_or.fetch_or(fail);wheel_gate_frames.fetch_add(1);if(!fail) wheel_gate_pass.fetch_add(1);
        }
        if(native_pointer_enabled_ && world_ui_kind_!=2 && (world_ui_kind_!=1 || wheel_native_pointer) && (world_ui_kind_==0 || world_ui_source_) && !scene_render && !cinematic && !settings_.open() && continuity_.usable() && state==XR_SESSION_STATE_FOCUSED && controller_input.active) {
            constexpr XrSpaceLocationFlags valid_pose=XR_SPACE_LOCATION_ORIENTATION_VALID_BIT|XR_SPACE_LOCATION_POSITION_VALID_BIT;
            const auto& aim=aim_locations[menu_pointer_hand&1];
            if(world_ui_kind_==1 && hand_wheel_mode.load()) { // the hand wheel: the hand's direction (wheel_dial), never the aim ray (also in its closing tail)
                if(wheel_dial_on_.load()) {
                    const auto view=displayed_menu_view();const double r=wheel_dial_r_.load()*.9; // just inside the ring: on the item
                    const double u=std::clamp(.5+wheel_dial_x_.load()*r/view.width,0.,1.),v=std::clamp(.5-wheel_dial_y_.load()*r/view.height,0.,1.);
                    native_menu_input={u,view.v0+v*view.vspan,GetTickCount64(),continuity_.epoch(),true,
                        ((menu_pointer_hand&1)?controller_input.right_trigger:controller_input.left_trigger)>.55f};
                }
            } else if((aim.locationFlags&valid_pose)==valid_pose) {
                const auto& p=aim.pose;const auto view=displayed_menu_view();
                const auto hit=panel_pointer({{p.position.x,p.position.y,p.position.z},{p.orientation.x,p.orientation.y,p.orientation.z,p.orientation.w}},world_ui_kind_?world_ui_pose():native_menu_pose(),view.width,view.height);
                // The panel shows the middle band; the game expects coordinates over the whole image.
                if(hit) native_menu_input={hit->u,view.v0+hit->v*view.vspan,GetTickCount64(),continuity_.epoch(),true,
                    ((menu_pointer_hand&1)?controller_input.right_trigger:controller_input.left_trigger)>.55f};
            }
        }
        const bool note_input=note_tablet_enabled_ && world_ui_kind_==2 && world_ui_source_ &&
            !settings_.open() && !settings_consumed && continuity_.usable() && state==XR_SESSION_STATE_FOCUSED && controller_input.active;
        const auto now_note=GetTickCount64();
        std::optional<Vec3> touch;
        note_models_active_=note_input && note_binding_ && note_panel_ &&
            note_panel_->generation==note_generation_ &&
            note_panel_->current(now_note,pose_epoch(),reference_epoch(),alternate_frame) &&
            note_hands_[0].current(now_note,pose_epoch(),reference_epoch(),alternate_frame) &&
            note_hands_[1].current(now_note,pose_epoch(),reference_epoch(),alternate_frame);
        if(note_models_active_)touch=note_index_tip_;
        else {note_panel_.reset();note_hands_={};note_index_tip_.reset();}
        note_scroll_axis_=note_touch_scroll_.update(note_input,touch,note_panel_,controller_input.turn_y,
            now_note,pose_epoch(),reference_epoch(),alternate_frame);
        note_index_tip_=touch;
        controller_input.right_trigger=menu_trigger_gate_.update(raw_right_trigger,!scene_render || settings_.open() || settings_consumed,raw_input_active);
        timing.locate_input_ns=cpu_time_ns()-stage_start;stage_start=cpu_time_ns();
        XrCompositionLayerProjection projection{};projection.type=XR_TYPE_COMPOSITION_LAYER_PROJECTION;
        XrCompositionLayerQuad menu{};menu.type=XR_TYPE_COMPOSITION_LAYER_QUAD;
        std::optional<XrCompositionLayerQuad> world_ui_panel,hud_window_panel;
        const bool composite_note=note_composition_ready() && world_scene && !authored_camera && tracked_pair_();
        // v776: the hand wheel at its hand goes into each eye (no quad layer); wheel_ring is its pose, none = the quad layer as before
        const auto wheel_ring=wheel_eye_ready() && world_scene && !authored_camera && tracked_pair_()?wheel_hand_pose():std::optional<TrackedPose>{};
        std::optional<XrCompositionLayerQuad> hint_panel,dot_panel,vignette_panel;
        std::array<std::optional<XrCompositionLayerQuad>,2> wrist_panels,holster_panels;
        std::array<const XrCompositionLayerBaseHeader*,16> menu_layers_with_pointer{};   // 16 = the OpenXR minimum maxLayerCount
        projection.space=local_;projection.viewCount=2;
        std::array<XrCompositionLayerProjectionView,2> layers{};projection.views=layers.data();
        XrFrameEndInfo end{};end.type=XR_TYPE_FRAME_END_INFO;end.displayTime=frame_.predictedDisplayTime;
        end.environmentBlendMode=XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
        const XrCompositionLayerBaseHeader* layer=reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection);
        if(scene_render && !settings_.open()) menu_panel_.reset();
        const bool settings_world=gameplay && settings_.open();settings_in_world_=settings_world;
        // The watch is a gameplay layer: a menu, the wheel, a cutscene or a non-world frame hides it at once.
        update_wrist_watch(gameplay && world_scene && !authored_camera && !settings_.open() && world_ui_kind_==0);
        std::optional<XrCompositionLayerQuad> settings_panel;
        EmptyFrameFacts gates;gates.should_render=frame_.shouldRender!=XR_FALSE;
        // v1021: a resolution change resizes the XR eye chains at once; the game's own swapchain follows on its next resize.
        // A source still smaller than the new eye (an upscale with no image) is that transient, not a session fault: hold the
        // frame (the empty-frame fallback below) instead of throwing "Game eye source does not match" into recover_xr_session.
        // A larger source keeps working (internal SSAA resolves it down).
        const auto source_holds=[&](ID3D11Texture2D* texture) {
            if(!texture) return false;
            D3D11_TEXTURE2D_DESC desc{};texture->GetDesc(&desc);
            return eye_source_holds(desc,width_,height_,format_);
        };
        const bool sources_hold=left && right && source_holds(left) && source_holds(right);
        if(left && right && !sources_hold) ++eye_source_pending;
        gates.continuity_usable=continuity_.usable();gates.have_sources=sources_hold;
        gates.tracked_ok=!world_scene || (!tracked_gameplay_required_ && !authored_scene_render) || tracked_pair_();
        gates.alternate_ok=alt_kept_ok_(authored_camera || settings_.open());
        if(spacewarp_enabled) {++spacewarp_presents;if(gameplay) ++spacewarp_gameplay_presents;}
        if(spacewarp_enabled && gameplay && !(gates.continuity_usable && gates.have_sources && gates.tracked_ok && gates.alternate_ok)) ++spacewarp_gated;
        if(gates.continuity_usable && gates.have_sources && gates.tracked_ok && gates.alternate_ok) {
            std::array<ID3D11Texture2D*,2> sources{left,right};bool menu_band_ready=false;
            if(settings_.open()) {update_settings_image(pointer);++settings_layers;}
            const auto sharpness=static_cast<float>(settings_.sharpness());
            if(sharpness>0 && !sharpen_) {
                Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);sharpen_=std::make_unique<EyeSharpen>(device.Get());
            }
            std::array<std::optional<MirrorRect>,2> mirror_rects{};D3D11_TEXTURE2D_DESC desktop_desc{};
            if(gameplay && desktop && mirror_draws(static_cast<int>(settings_.mirror()))) { // monitor view off: no layout, canvas or copy
                desktop->GetDesc(&desktop_desc);
                // Lay out in the displayed window's pixels, then map into the stretched backbuffer.
                const auto view=desktop_view[0] && desktop_view[1]?desktop_view:std::array<UINT,2>{desktop_desc.Width,desktop_desc.Height};
                mirror_rects=mirror_layout(static_cast<int>(settings_.mirror()),view[0],view[1],width_,height_);
                const float sx=static_cast<float>(desktop_desc.Width)/view[0],sy=static_cast<float>(desktop_desc.Height)/view[1];
                for(auto& r:mirror_rects) if(r) *r={r->x*sx,r->y*sy,r->width*sx,r->height*sy};
                if(!mirror_) {Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);mirror_=std::make_unique<DesktopMirror>(device.Get());}
                // Composed off-screen: the right eye's source may be this backbuffer.
                if(mirror_rects[0] || mirror_rects[1]) mirror_->begin(desktop_desc.Width,desktop_desc.Height,desktop_desc.Format);
            }
            // Spacewarp: this Present's eyes are the next generated frame's source while the pacer holds half rate in true-stereo gameplay
            sw_keep_=spacewarp_enabled && !alternate_enabled && pacer_.active && (pacer_.k>1 || pr_frame || spacewarp_truth || slot_real) && gameplay && world_scene && !authored_camera &&
                !authored_scene_render && !settings_.open() && tracked_pair_() && !slot_entering;   // reserved slots: planned frames (slot_generate_), none in the Present that enters
            sw_kept_={false,false};
            if(spacewarp_enabled && gameplay && !sw_keep_) {
                ++spacewarp_not_kept;
                spacewarp_not_kept_why=alternate_enabled?"performance mode":!pacer_.active?"pacer off":pacer_.k<2?"full rate":!world_scene?"no world scene":
                    authored_camera?"authored camera":settings_.open()?"settings open":!tracked_pair_()?"no tracked pair":"other";
            }
            /* The late warp's decision and its fresh locate are made once per frame, before either eye is processed (the alternate-eye
               order can put eye 1 first). Its head-motion data is per eye and applied in that eye's pass. */
            if(real_late_warp) real_warp_frame_ok_=real_warp_decide_(frame_.predictedDisplayTime,gameplay,world_scene,authored_camera);
            else {real_warp_frame_ok_=false;real_warp_eye_ok_={false,false};real_warp_release_={0,0};real_warp_lab_ready_=false;}
            std::array<bool,2> real_warp_held{};
            std::array<XrSwapchainImageReleaseInfo,2> real_warp_held_release{};
            for(UINT pass=0;pass<2;++pass) {
                // v798: alternate-eye processes the fresh eye first, so the stale eye's warp can take near content from its kept image
                const UINT eye=alternate_enabled && alternate_fresh_eye==1?1u-pass:pass;
                // alternate-eye: the eye that was not rendered this frame is resubmitted from its kept image (sources[eye] is that copy)
                const bool alt_stale=alternate_enabled && alternate_fresh_eye>=0 && static_cast<int>(eye)!=alternate_fresh_eye;
                if(alt_stale) sources[eye]=alt_kept_[eye].Get();
                XrSwapchainImageAcquireInfo acquire{};acquire.type=XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO;uint32_t index{};
                {SpanClock span(xr_spans,XrSpan::acquire_wait);
                if(slot_real && pass==0) slot_wait_free_();   // reserved slots: the frame thread showed the frame before (one image held per chain)
                checked(xrAcquireSwapchainImage(chains_[eye],&acquire,&index),"Acquire game eye");
                XrSwapchainImageWaitInfo image_wait{};image_wait.type=XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO;image_wait.timeout=1'000'000'000;
                auto ready=xrWaitSwapchainImage(chains_[eye],&image_wait);checked(ready,"Wait game eye");
                if(ready==XR_TIMEOUT_EXPIRED) throw std::runtime_error("Game eye wait timed out");
                if(force_frame_fault_once) {force_frame_fault_once=false;throw std::runtime_error("Forced mid-frame fault with a leased eye image (build/force-xr-frame-fault)");}}
                XrSwapchainImageReleaseInfo release{};release.type=XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO;
                try {
                D3D11_TEXTURE2D_DESC desc{};sources[eye]->GetDesc(&desc);source_eye_sizes[eye]={desc.Width,desc.Height};
                ID3D11Texture2D* processed=sources[eye];
                if(!eye_texture_matches(desc,width_,height_,format_)) {
                    // v976: internal supersampling. The game rendered larger than the XR maxImageRect clamped eye;
                    // resolve it down before sharpening/SMAA/submission. Alternate-eye keeps exact-size kept images.
                    if(alt_stale || desc.Width<width_ || desc.Height<height_ || desc.SampleDesc.Count!=1 ||
                       !rgba8_copy_compatible(desc.Format,format_))
                        throw std::runtime_error("Game eye source does not match the current XR swapchain");
                    if(!resolve_) {
                        Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);
                        resolve_=std::make_unique<EyeResolve>(device.Get(),width_,height_);
                    }
                    processed=resolve_->apply(sources[eye]);++eye_resolves;
                }
                // Independent per-eye processing; menus retain the exact native image.
                // v965: start from the eye source. v963 moved sharpening before SMAA but left this null, so CAS was
                // handed a null input every frame ("CAS input is missing"): no layer was submitted and VR never started.
                auto processing=alt_stale?alt_processing_[eye]:EyeTransferProcessing{true,false,false,false,settings_.effective_temporal_aa(),0};
                processing.kept=alt_stale;
                {ModGpuScope aa_scope(context_.Get(),ModSpan::aa_sharpen); // task 3b
                SpanClock span(xr_spans,XrSpan::aa_sharpen);
                // Sharpening also helps menu text (menus get no SMAA), but it must not undo the edge AA: CAS
                // re-steepens every edge it touches, so the 0.5 Medium default sharpening on top of SMAA was
                // the reason the SMAA row looked like it "did nothing". Sharpen first, then let SMAA be the
                // last spatial step (v963).
                if(sharpness>0 && !alt_stale) {
                    const auto prior_sharpen=processed;processed=sharpen_->apply(processed,sharpness);
                    processing.cas_applied=processed!=prior_sharpen;processing.cas_sharpness=processing.cas_applied?sharpness:0;
                }
                const auto prior_smaa_passes=antialiasing_?antialiasing_->eye_passes:0;
                processed=gameplay && antialiasing_enabled_ && alternate_smaa_applies(alternate_enabled,settings_.effective_temporal_aa()) && !alt_stale?antialiasing_->apply(processed):processed;
                if(!alt_stale)processing.smaa_applied=antialiasing_ && antialiasing_->eye_passes>prior_smaa_passes;
                }
                // v792: the kept image of the eye not rendered now, warped to the view that eye has at the fresh eye's Setup (one head pose for
                // both layers). A failure keeps the kept image and its own view, and turns the warp off for the session.
                if(alt_stale && stale_eye_warp_enabled && !stale_warp_failed_ && stale_target_frame_[eye]==alternate_frame && alt_records_[eye].valid) try {
                    const auto q=[](const XrQuaternionf& o) {return Quaternion{o.x,o.y,o.z,o.w};};
                    const auto f=[](const XrFovf& v) {return WarpFov{v.angleLeft,v.angleRight,v.angleUp,v.angleDown};};
                    const auto& from=alt_records_[eye].view;const auto& to=stale_target_[eye];
                    const auto h=stale_eye_homography(q(from.pose.orientation),f(from.fov),q(to.pose.orientation),f(to.fov));
                    const auto back=stale_eye_homography(q(to.pose.orientation),f(to.fov),q(from.pose.orientation),f(from.fov));
                    if(h && back) {
                        if(!stale_warp_) {Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);stale_warp_=std::make_unique<StaleEyeWarp>(device.Get());}
                        stale_layers_[eye].reset();
                        // v798: the fresh eye was processed first (see the loop), so its kept image is this Present's; with its camera and depth
                        // it gives the near content of this eye as it is now.
                        const UINT fresh_eye=static_cast<UINT>(alternate_fresh_eye);
                        const bool fresh_now=alt_records_[fresh_eye].valid && alt_records_[fresh_eye].frame==alternate_frame && alt_kept_[fresh_eye] &&
                            rendered_camera_frame_[fresh_eye]==alternate_frame && stale_depth_frame_[fresh_eye]==alternate_frame && stale_depth_[fresh_eye];
                        if(stale_eye_parallax_enabled) { // v796: with parallax (both game cameras and the kept depth, for this Present)
                            if(kept_camera_valid_[eye] && stale_target_camera_frame_[eye]==alternate_frame && stale_depth_frame_[eye]==alternate_frame && stale_depth_[eye])
                                stale_layers_[eye]=stale_eye_layers(kept_cameras_[eye],f(from.fov),stale_target_cameras_[eye],f(to.fov),
                                    fresh_now?&rendered_cameras_[fresh_eye]:nullptr,f(alt_records_[fresh_eye].view.fov),stale_near_range);
                            if(stale_layers_[eye]) { // v802: the hands held still; v803: and how much they moved (diagnostic)
                                stale_layers_[eye]->near_from_kept=stale_hands_still(kept_cameras_[eye],stale_target_cameras_[eye]);
                                stale_layers_[eye]->hands_motion=stale_hands_motion(kept_cameras_[eye],stale_target_cameras_[eye]);
                                { // v1177 diagnostic: how far the rebuilt eye's camera moved (m) and turned (deg) from the kept to the target tick
                                    const auto& a=kept_cameras_[eye].pose;const auto& b=stale_target_cameras_[eye].pose;
                                    const double turn=std::acos(std::clamp(std::min(dot(a.basis[0],b.basis[0]),dot(a.basis[2],b.basis[2])),-1.,1.))*180/3.14159265358979;
                                    stale_camera_motion_[eye]={length(a.position-b.position),turn};
                                }
                                stale_layers_[eye]->frame=alternate_frame;stale_layers_[eye]->eye=eye; // v811: the hand-fit read-backs' tags
                                stale_layers_[eye]->fresh_part=stale_fresh_part;stale_layers_[eye]->kept_part=stale_kept_part; // v1151
                                stale_layers_[eye]->motion_rules=stale_motion_rules;
                                stale_layers_[eye]->rig_motion_rules=stale_rig_motion_rules; // v1167: rig pixels by their own motion (knob no-stale-eye-rig-motion)
                                stale_layers_[eye]->rig_motion={stale_rig_motion(eye),fresh_now && stale_rig_motion(fresh_eye)};
                                stale_layers_[eye]->afw2=stale_afw2; // v1184: knob build/afw2
                                stale_layers_[eye]->rig_target=static_cast<bool>(stale_rig_target(eye).texture); // v1190: the exact rig in this eye's target camera
                            }
                            if(!stale_layers_[eye]) ++stale_eye_parallax_misses;
                        }
                        // AFW (alternate frame warping, afw_vsh.hpp: the open held-eye rebuild): this eye rebuilt from the fresh eye
                        // captured this present and its own last image. Any refusal leaves the built-in warp below for this frame.
                        ID3D11Texture2D* afw_image=nullptr;
                        if(afw::runtime().requested.load() && !afw::runtime().hard_failed() && fresh_now) {
                            D3D11_TEXTURE2D_DESC want{};alt_kept_[fresh_eye]->GetDesc(&want);
                            if(afw_out_[eye]) {D3D11_TEXTURE2D_DESC have{};afw_out_[eye]->GetDesc(&have);if(have.Width!=want.Width || have.Height!=want.Height || have.Format!=want.Format) afw_out_[eye].Reset();}
                            if(!afw_out_[eye]) {Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);want.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET;device->CreateTexture2D(&want,nullptr,&afw_out_[eye]);}
                            ModGpuScope afw_scope(context_.Get(),ModSpan::afw_rebuild); // its own span (the PR timed it as aa_sharpen, the sharpen pass's)
                            {static bool fov_logged=false;if(!fov_logged && dvr::log::sink()) {fov_logged=true;char line[300];const auto& ff=alt_records_[fresh_eye].view.fov;
                             std::snprintf(line,sizeof line,"d2 geometry: held eye %u target fov L %.4f R %.4f U %.4f D %.4f; fresh eye %u rendered fov L %.4f R %.4f U %.4f D %.4f",eye,to.fov.angleLeft,to.fov.angleRight,to.fov.angleUp,to.fov.angleDown,fresh_eye,ff.angleLeft,ff.angleRight,ff.angleUp,ff.angleDown);
                             dvr::log::sink()(line);}}
                            const auto tans=[](const XrFovf& f) {return std::array<float,4>{std::tan(f.angleLeft),std::tan(f.angleRight),std::tan(f.angleUp),std::tan(f.angleDown)};};
                            if(afw_out_[eye] && afw::runtime().rebuild(context_.Get(),static_cast<int>(eye),static_cast<int>(fresh_eye),alternate_frame,afw_out_[eye].Get(),
                                   want.Width,want.Height,tans(to.fov),tans(alt_records_[fresh_eye].view.fov)))
                                afw_image=afw_out_[eye].Get();
                        }
                        if(afw_image) {
                            stale_layers_[eye].reset(); // the reticle follows the rotation-only mapping
                            processed=afw_image;++afw_rebuilds;
                            if(afw_capture_requested.load()>0 && !afw_capture_.pending && !afw_capture_dir.empty()) { // keep it until this eye renders natively
                                D3D11_TEXTURE2D_DESC d{};afw_image->GetDesc(&d);d.BindFlags=0;
                                if(!afw_capture_.rebuilt) {Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);device->CreateTexture2D(&d,nullptr,&afw_capture_.rebuilt);}
                                if(!afw_capture_.prev) {Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);D3D11_TEXTURE2D_DESC k{};alt_kept_[eye]->GetDesc(&k);k.BindFlags=0;device->CreateTexture2D(&k,nullptr,&afw_capture_.prev);}
                                if(afw_capture_.rebuilt && afw_capture_.prev) {context_->CopyResource(afw_capture_.rebuilt.Get(),afw_image);context_->CopyResource(afw_capture_.prev.Get(),alt_kept_[eye].Get());
                                    if(!afw_capture_.fresh) {Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);D3D11_TEXTURE2D_DESC k{};alt_kept_[fresh_eye]->GetDesc(&k);k.BindFlags=0;device->CreateTexture2D(&k,nullptr,&afw_capture_.fresh);}
                                    if(afw_capture_.fresh) context_->CopyResource(afw_capture_.fresh.Get(),alt_kept_[fresh_eye].Get());
                                    auto keep=[&](ID3D11Texture2D* src,Microsoft::WRL::ComPtr<ID3D11Texture2D>& dst){ // diagnostics: the fresh eye's depth and rig mask
                                        if(!src) {dst.Reset();return;}D3D11_TEXTURE2D_DESC k{};src->GetDesc(&k);k.BindFlags=0;k.Usage=D3D11_USAGE_DEFAULT;k.CPUAccessFlags=0;k.MiscFlags=0;
                                        D3D11_TEXTURE2D_DESC have{};if(dst) dst->GetDesc(&have);
                                        if(!dst || have.Width!=k.Width || have.Height!=k.Height || have.Format!=k.Format) {dst.Reset();Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);device->CreateTexture2D(&k,nullptr,&dst);}
                                        if(dst) context_->CopyResource(dst.Get(),src);};
                                    keep(stale_depth_frame_[fresh_eye]==alternate_frame?stale_depth_[fresh_eye].Get():nullptr,afw_capture_.fresh_depth);
                                    keep(stale_rig_frame_[fresh_eye]==alternate_frame?stale_rig_[fresh_eye].Get():nullptr,afw_capture_.fresh_rig);afw_capture_.frame=alternate_frame;afw_capture_.eye=eye;afw_capture_.pending=true;}
                            }
                            stale_warped_frame_[eye]=alternate_frame;stale_back_[eye]=*back;
                        } else {
                        const auto parallax_before=stale_warp_->parallax_passes;
                        const StaleDepth kept_depth{stale_depth_[eye].Get(),stale_depth_width_[eye],stale_depth_height_[eye]};
                        const StaleDepth fresh_depth{fresh_now?stale_depth_[fresh_eye].Get():nullptr,stale_depth_width_[fresh_eye],stale_depth_height_[fresh_eye]};
                        ID3D11Texture2D* const fresh_image=fresh_now?alt_kept_[fresh_eye].Get():nullptr;
                        // v1151: the kept frame's motion and the fresh frame's (both, or the mover rules stay off)
                        const StaleMotion kept_motion=stale_motion(eye),fresh_motion=fresh_now?stale_motion(fresh_eye):StaleMotion{};
                        // v1162: both rig masks (marked renders of this Present), else none: the warp keeps its palm-sphere ownership
                        StaleRig kept_rig=stale_rig_mask(eye),fresh_rig=fresh_now?stale_rig_mask(fresh_eye):StaleRig{};
                        if(!kept_rig.texture || !fresh_rig.texture) {if(kept_rig.texture || fresh_rig.texture) ++stale_rig_one_sided;kept_rig={};fresh_rig={};}
                        else if(stale_layers_[eye]) ++stale_rig_warps;
                        {ModGpuScope warp_scope(context_.Get(),ModSpan::stale_warp); // v1191 timing (old path or AFW v2)
                        processed=stale_layers_[eye]?stale_warp_->apply(processed,*h,&*stale_layers_[eye],kept_depth,fresh_image,fresh_depth,kept_motion,fresh_motion,kept_rig,fresh_rig,stale_rig_target(eye)):stale_warp_->apply(processed,*h);}
                        if(stale_warp_->parallax_passes==parallax_before) stale_layers_[eye].reset(); // depth refused: rotation only, the reticle too
                        if(stale_layers_[eye] && observe_stale_warp) observe_stale_warp(eye,sources[eye],processed,fresh_image,kept_depth,fresh_depth,*stale_layers_[eye]);
                        stale_warped_frame_[eye]=alternate_frame;stale_back_[eye]=*back;++stale_eye_warps;
                        if(afw_capture_requested.load()>0 && !afw_capture_.pending && !afw_capture_dir.empty() && processed) { // v1414: the built-in warp's rebuilt eye, for the same capture sheet as AFW
                            D3D11_TEXTURE2D_DESC d{};processed->GetDesc(&d);d.BindFlags=0;
                            if(!afw_capture_.rebuilt) {Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);device->CreateTexture2D(&d,nullptr,&afw_capture_.rebuilt);}
                            if(!afw_capture_.prev) {Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);D3D11_TEXTURE2D_DESC k{};alt_kept_[eye]->GetDesc(&k);k.BindFlags=0;device->CreateTexture2D(&k,nullptr,&afw_capture_.prev);}
                            if(afw_capture_.rebuilt && afw_capture_.prev) {context_->CopyResource(afw_capture_.rebuilt.Get(),processed);context_->CopyResource(afw_capture_.prev.Get(),alt_kept_[eye].Get());afw_capture_.frame=alternate_frame;afw_capture_.eye=eye;afw_capture_.pending=true;}
                        }
                        }
                    }
                } catch(const std::exception& e) {stale_warp_failed_=true;stale_warped_frame_[eye]=0;++stale_eye_warp_failures;processed=sources[eye];
                    try {stale_warp_error=std::string(e.what()).substr(0,300);} catch(...) {}} // v1197: the reason, for the status
                transfer_processing_[eye]=processing;
                // v808 (headset v806: canted eyes "clearly sharper", but "the eyes felt pulled toward the centre"): a canted eye is rendered
                // turned and goes out in its own located view, resampled here (the turn taken back off, the runtime's own FOV), so the
                // runtime gets the layers any application submits. Only images rendered turned (authored cameras keep the enclosing frustum).
                ID3D11Texture2D* eye_image=processed;uncanted_[eye]=false;XrPosef straight_pose{};XrFovf straight_fov{};
                std::array<float,2> scope_axis{0.f,0.f}; // v1040: where the rendered view's axis falls in the straight layer (a canted view is turned)
                if(canted_views && tracked_pair_() && !settings_.open()) {
                    const auto turned=tracked_view_(eye);const auto& lf=views_[eye].fov;
                    const auto c=canted_fov(lf.angleLeft,lf.angleRight,lf.angleUp,lf.angleDown);
                    if(c && std::abs(turned.fov.angleRight-c->half_x)<1e-4f && std::abs(turned.fov.angleUp-c->half_y)<1e-4f) {
                        const Quaternion t{turned.pose.orientation.x,turned.pose.orientation.y,turned.pose.orientation.z,turned.pose.orientation.w};
                        const Quaternion s=normalized(multiplied(t,Quaternion{-c->rotation[0],-c->rotation[1],-c->rotation[2],c->rotation[3]}));
                        const WarpFov tf{turned.fov.angleLeft,turned.fov.angleRight,turned.fov.angleUp,turned.fov.angleDown},sf{lf.angleLeft,lf.angleRight,lf.angleUp,lf.angleDown};
                        const auto h=stale_eye_homography(t,tf,s,sf),back=stale_eye_homography(s,sf,t,tf);
                        if(h && back) {
                            if(!uncant_) {Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);uncant_=std::make_unique<StaleEyeWarp>(device.Get());}
                            eye_image=uncant_->apply(processed,*h);uncant_back_[eye]=*back;uncanted_[eye]=true;++uncanted_eyes;
                            scope_axis=spyglass_scope::axis_tangent(c->rotation);
                            straight_pose=turned.pose;straight_pose.orientation={static_cast<float>(s.x),static_cast<float>(s.y),static_cast<float>(s.z),static_cast<float>(s.w)};straight_fov=lf;
                        }
                    }
                }
                {ModGpuScope copy_scope(context_.Get(),ModSpan::eye_copy); // task 3b
                SpanClock span(xr_spans,XrSpan::copy);
                if(settings_.open() && !gameplay) {
                    const auto view=menu_view();
                    const auto rect=SettingsMenuLayout::image_rect(width_,height_,view.y,view.rows);
                    settings_compositor_->begin(width_,height_,format_);
                    settings_compositor_->draw(processed,{0,0,static_cast<float>(width_),static_cast<float>(height_)});
                    settings_compositor_->draw(settings_texture_.Get(),{static_cast<float>(rect.x),static_cast<float>(rect.y),static_cast<float>(rect.width),static_cast<float>(rect.height)});
                    settings_compositor_->end(images_[eye].at(index).texture);
                    if(observe_settings_composition) observe_settings_composition(processed,images_[eye].at(index).texture,rect);
                } else context_->CopyResource(images_[eye].at(index).texture,eye_image);}
                layers[eye].type=XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW;
                layers[eye].pose=uncanted_[eye]?straight_pose:tracked_pair_()?tracked_view_(eye).pose:views_[eye].pose;
                layers[eye].fov=uncanted_[eye]?straight_fov:tracked_pair_()?tracked_view_(eye).fov:XrFovf{-hfov*.5f,hfov*.5f,vfov*.5f,-vfov*.5f};
                /* The depth buffer and the game image were rendered in the canted space, then the image was resampled into its submitted
                   pose and fov (the turn taken off): this is that same layer-image pixel -> rendered-image pixel mapping, so the depth
                   texel read is the one under the colour texel. */
                real_warp_depth_map_ok_[eye]=false;
                if(real_late_warp) {
                    const WarpFov depth_fov{rendered_views_[eye].fov.angleLeft,rendered_views_[eye].fov.angleRight,
                        rendered_views_[eye].fov.angleUp,rendered_views_[eye].fov.angleDown};
                    const auto& ro=rendered_views_[eye].pose.orientation;const auto& lo=layers[eye].pose.orientation;
                    const auto h=stale_eye_homography(Quaternion{ro.x,ro.y,ro.z,ro.w},depth_fov,
                        Quaternion{lo.x,lo.y,lo.z,lo.w},WarpFov{layers[eye].fov.angleLeft,layers[eye].fov.angleRight,
                            layers[eye].fov.angleUp,layers[eye].fov.angleDown});
                    if(h) {real_warp_depth_map_[eye]=*h;real_warp_depth_map_ok_[eye]=true;}
                }
                layers[eye].subImage.swapchain=chains_[eye];
                layers[eye].subImage.imageRect.extent={static_cast<int32_t>(width_),static_cast<int32_t>(height_)};
                // Validate the exact base transfer before ANY destination
                // composition. Overlay pixels are independently verified.
                if(observe_transfer && !settings_.open()) {SpanClock span(xr_spans,XrSpan::transfer_observer);observe_transfer(eye,eye_image,images_[eye].at(index).texture,layers[eye],gameplay,tracked_pair_(),sources[eye]);}
                if(alternate_enabled && !alt_stale && gameplay) {
                    if(alternate_may_keep(gameplay,authored_camera,settings_.open())) {
                        keep_alternate_eye_(eye,processed);
                        if(observe_fresh_eye) observe_fresh_eye(eye,processed,alternate_frame); // v802 diagnostic: the frame after a stale-warp dump
                    }
                    else alt_records_[eye]={}; // a cut, takedown or settings image is shown now and never kept
                }
                {ModGpuScope overlay_scope(context_.Get(),ModSpan::eye_overlay); // task 3b: native object art + desktop mirror draws
                SpanClock span(xr_spans,XrSpan::overlay_draws);
                // v880: the spyglass lens over the copied image, under every overlay; a fault turns it off for the session.
                if(gameplay && tracked_pair_() && !authored_camera && !settings_.open() && spyglass_magnification>1.02f && !spyglass_lens_failures) try {
                    if(!spyglass_lens_) {Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);spyglass_lens_=std::make_unique<SpyglassLens>(device.Get());}
                    spyglass_lens_->draw(images_[eye].at(index).texture,eye_image,layers[eye].fov,spyglass_magnification);++spyglass_lens_draws;
                } catch(const std::exception&) {++spyglass_lens_failures;}
                // v1040: the right-eye scope: the right view was rendered with the zoom-narrowed projection, so its image is already the magnified
                // scene; here everything outside the round scope goes dark. The left eye keeps its normal view.
                if(eye==1 && gameplay && tracked_pair_() && !authored_camera && !settings_.open() && spyglass_scope_mag>1.001f && !spyglass_scope_failures) try {
                    if(!spyglass_scope_mask_) {Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);spyglass_scope_mask_=std::make_unique<SpyglassScopeMask>(device.Get());}
                    spyglass_scope_mask_->draw(images_[eye].at(index).texture,layers[eye].fov,scope_axis,spyglass_art_probe().art());++spyglass_scope_draws;
                } catch(const std::exception&) {++spyglass_scope_failures;}
                // v1432: spacewarp warps this image as it is now, without the overlays below; they are recorded and drawn again on the generated
                // frame at its own pose (v1431 warped them with the scene behind them: the UI ghosted)
                sw_overlays_[eye].clear();const bool sw_record=sw_keep_ && spacewarp_overlays;
                if(sw_record) keep_spacewarp_eye_(eye,images_[eye].at(index).texture,layers[eye]);
                if(composite_note && !native_note_art_disabled_) try { // v685: a note-art fault disables the note overlay, never the frame
                    if(!note_eye_art_) {Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);note_eye_art_=std::make_unique<NoteEyeArt>(device.Get());}
                    D3D11_TEXTURE2D_DESC art_desc{};world_ui_source_->GetDesc(&art_desc);
                    const auto rows=static_cast<UINT>(world_ui_rows(art_desc)),top=(art_desc.Height-rows)/2;
                    XrView note_view{XR_TYPE_VIEW};note_view.pose=layers[eye].pose;note_view.fov=layers[eye].fov;
                    note_eye_art_->draw(images_[eye].at(index).texture,world_ui_source_.Get(),format_,
                        {0,top,0,art_desc.Width,top+rows,1},note_view,*note_panel_,note_hands_);++note_eye_draws;
                    if(sw_record) sw_overlays_[eye].push_back([this,crop=D3D11_BOX{0,top,0,art_desc.Width,top+rows,1},panel=*note_panel_,hands=note_hands_](ID3D11Texture2D* t,const XrView& v,const SwSteps&) {
                        if(!note_eye_art_ || !world_ui_source_) return false;note_eye_art_->draw(t,world_ui_source_.Get(),format_,crop,v,panel,hands);return true;});
                } catch(const std::exception& error) {
                    native_note_art_disabled_=true;++native_note_eye_art_failures;
                    if(observe_eye_art_failure) {
                        const std::string text=std::string("Note eye art disabled (")+error.what()+"); VR keeps presenting";
                        observe_eye_art_failure(text.c_str());
                    }
                }
                if(wheel_ring && !wheel_eye_art_disabled_) try { // v776: a ring-art fault disables the wheel's eye art (the quad layer takes over), never the frame
                    if(!note_eye_art_) {Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);note_eye_art_=std::make_unique<NoteEyeArt>(device.Get());}
                    D3D11_TEXTURE2D_DESC art_desc{};world_ui_source_->GetDesc(&art_desc);
                    const auto rows=static_cast<UINT>(world_ui_rows(art_desc)),top=(art_desc.Height-rows)/2;
                    XrView ring_view{XR_TYPE_VIEW};ring_view.pose=layers[eye].pose;ring_view.fov=layers[eye].fov;
                    const double ring_width=world_ui_width();const auto now_ring=GetTickCount64();
                    const NotePanelReceipt ring_panel{*wheel_ring,ring_width,ring_width*rows/art_desc.Width,now_ring,pose_epoch(),reference_epoch(),alternate_frame,0};
                    std::array<NoteHandReceipt,2> over{};unsigned over_count=0;bool grace=false;
                    for(unsigned side=0;side<2;++side) { // the hands drawn this frame, or (a frame's hands missing) the last frame's: a hand never flickers over/under the ring
                        const auto& hand=wheel_hands_[side];
                        if(hand.current(now_ring,pose_epoch(),reference_epoch(),alternate_frame)) {over[side]=hand;++over_count;}
                        else if(alternate_frame>1 && hand.current(now_ring,pose_epoch(),reference_epoch(),alternate_frame-1)) {over[side]=hand;++over_count;grace=true;}
                    }
                    note_eye_art_->draw(images_[eye].at(index).texture,world_ui_source_.Get(),format_,{0,top,0,art_desc.Width,top+rows,1},ring_view,ring_panel,over,true);
                    if(sw_record) sw_overlays_[eye].push_back([this,crop=D3D11_BOX{0,top,0,art_desc.Width,top+rows,1},panel=ring_panel,hands=over](ID3D11Texture2D* t,const XrView& v,const SwSteps&) {
                        if(!note_eye_art_ || !world_ui_source_) return false;note_eye_art_->draw(t,world_ui_source_.Get(),format_,crop,v,panel,hands,true);return true;});
                    ++wheel_eye_draws;if(over_count)++wheel_eye_occluded;if(grace)++wheel_eye_grace;
                } catch(const std::exception& error) {
                    wheel_eye_art_disabled_=true;++wheel_eye_failures;
                    if(observe_eye_art_failure) {
                        const std::string text=std::string("Hand wheel eye art disabled (")+error.what()+"); the quad layer takes over";
                        observe_eye_art_failure(text.c_str());
                    }
                }
                // v718 (headset v717: Dr. Hypatia's "Press [Grip] to inject counter-serum." is shown by the game only during the choke,
                // whose camera is authored, and was never drawn): head-locked messages need no world anchor and draw in any gameplay camera.
                // The reticle and world-anchored art (prompts, markers) still wait for the player's own camera.
                if(gameplay && tracked_pair_()) {
                    const auto now=GetTickCount64();XrView view{XR_TYPE_VIEW};view.pose=layers[eye].pose;view.fov=layers[eye].fov;
                    if(!authored_camera && eye_reticle_available() && settings_.crosshair() && !settings_.open() && state==XR_SESSION_STATE_FOCUSED && controller_input.active) try {
                        const auto image_frame=alternate_enabled?alt_effective_()[eye].frame:alternate_frame;
                        // v792/v796/v808: a point placed in the kept image moves into the warped one (with parallax at its own distance), then
                        // from the turned image into the one submitted. Shared by the game's reticle and the copy rings (v1387).
                        const auto into_submitted=[&](std::optional<EyeReticle>& reticle) {
                        if(reticle && stale_warped_(eye)) { // v792: the point was placed in the kept image; move it into the warped one
                            const double ru=(reticle->x+1.)*.5,rv=(1.-reticle->y)*.5; // v796: with parallax, at the reticle's own distance
                            const auto moved=stale_layers_[eye] && reticle->depth>0?parallax_target(stale_layers_[eye]->world,ru,rv,reticle->depth):warp_point(stale_back_[eye],ru,rv);
                            if(moved) {reticle->x=static_cast<float>((*moved)[0]*2.-1.);reticle->y=static_cast<float>(1.-(*moved)[1]*2.);}
                            else reticle.reset();
                        }
                        if(reticle && uncanted_[eye]) { // v808: and from the turned image into the one submitted
                            const auto moved=warp_point(uncant_back_[eye],(reticle->x+1.)*.5,(1.-reticle->y)*.5);
                            if(moved) {reticle->x=static_cast<float>((*moved)[0]*2.-1.);reticle->y=static_cast<float>(1.-(*moved)[1]*2.);}
                            else reticle.reset();
                        }
                        };
                        auto reticle=eye_reticles_.find(eye,image_frame,pose_epoch(),reference_epoch(),now);
                        into_submitted(reticle);
                        bool game_crosshair=false;
                        if(reticle && crosshair_art_.texture && crosshair_art_.epoch==pose_epoch() && now>=crosshair_art_.tick && now-crosshair_art_.tick<=150 && ensure_native_eye_art()) {
                            // The element's anchor sits on the reticle point at the game's own pixel size.
                            const auto& a=crosshair_art_;const float w=static_cast<float>(width_),h=static_cast<float>(height_);
                            const float px=(reticle->x+1.f)*.5f*w-a.anchor_x*a.scale,py=(1.f-reticle->y)*.5f*h-a.anchor_y*a.scale;
                            const float cw=static_cast<float>(a.crop.right-a.crop.left)*a.scale,ch=static_cast<float>(a.crop.bottom-a.crop.top)*a.scale;
                            const auto art_result=native_eye_art_->draw(images_[eye].at(index).texture,a.texture.Get(),a.crop,
                                {px/w*2.f-1.f,1.f-py/h*2.f,(px+cw)/w*2.f-1.f,1.f-(py+ch)/h*2.f},format_,true,DXGI_FORMAT_UNKNOWN,false,false,true);   // v1387: whitened
                            if(art_result.drawn) {++eye_reticle_draws;++crosshair_art_draws;game_crosshair=true;
                                if(sw_record) sw_overlays_[eye].push_back([this,a=crosshair_art_,x=reticle->x,y=reticle->y,depth=reticle->depth,from=view](ID3D11Texture2D* t,const XrView& v,const SwSteps&) {
                                    // v1432: fixed in the tracked space, not in the game world: the aim ray is the hand's, so walking past a wall the hit
                                    // point stays on the ray (a point fixed in the world would slide with the wall)
                                    const auto q=sw_reproject(from,x,y,depth,SwRigid{},v);if(!q || !native_eye_art_) return false;
                                    const float w=static_cast<float>(width_),h=static_cast<float>(height_);
                                    const float px=((*q)[0]+1.f)*.5f*w-a.anchor_x*a.scale,py=(1.f-(*q)[1])*.5f*h-a.anchor_y*a.scale;
                                    const float cw=static_cast<float>(a.crop.right-a.crop.left)*a.scale,ch=static_cast<float>(a.crop.bottom-a.crop.top)*a.scale;
                                    return native_eye_art_->draw(t,a.texture.Get(),a.crop,{px/w*2.f-1.f,1.f-py/h*2.f,(px+cw)/w*2.f-1.f,1.f-(py+ch)/h*2.f},format_,true,DXGI_FORMAT_UNKNOWN,false,false,true).drawn;});
                            }
                            else {note_eye_art_fault(art_result,"game crosshair");crosshair_art_={};}
                        }
                        if(reticle && !game_crosshair)
                            if(const auto rect=eye_reticle_rect(reticle->x,reticle->y,width_,height_,10.f)) { // the game dot reads as large as the old ring
                                if(!eye_reticle_texture_) {
                                    Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);
                                    if(!device) throw std::runtime_error("Missing eye reticle device");
                                    const auto pixels=eye_reticle_pixels();D3D11_TEXTURE2D_DESC d{};
                                    d.Width=d.Height=32;d.MipLevels=d.ArraySize=1;d.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
                                    d.SampleDesc.Count=1;d.Usage=D3D11_USAGE_IMMUTABLE;d.BindFlags=D3D11_BIND_SHADER_RESOURCE;
                                    D3D11_SUBRESOURCE_DATA initial{};initial.pSysMem=pixels.data();initial.SysMemPitch=32*4;
                                    if(FAILED(device->CreateTexture2D(&d,&initial,&eye_reticle_texture_))) throw std::runtime_error("Cannot create eye reticle");
                                }
                                if(ensure_native_eye_art()) {
                                    const D3D11_BOX crop{0,0,0,32,32,1};
                                    const auto art_result=native_eye_art_->draw(images_[eye].at(index).texture,eye_reticle_texture_.Get(),crop,
                                        {(*rect)[0],(*rect)[1],(*rect)[2],(*rect)[3]},format_,false,DXGI_FORMAT_R8G8B8A8_UNORM);
                                    if(art_result.drawn) {++eye_reticle_draws;
                                        if(sw_record) sw_overlays_[eye].push_back([this,tex=eye_reticle_texture_,x=reticle->x,y=reticle->y,depth=reticle->depth,from=view](ID3D11Texture2D* t,const XrView& v,const SwSteps&) {
                                            const auto q=sw_reproject(from,x,y,depth,SwRigid{},v);if(!q || !native_eye_art_) return false;  // v1432 (as the crosshair)
                                            const auto r=eye_reticle_rect((*q)[0],(*q)[1],width_,height_,10.f);
                                            return r && native_eye_art_->draw(t,tex.Get(),D3D11_BOX{0,0,0,32,32,1},{(*r)[0],(*r)[1],(*r)[2],(*r)[3]},format_,false,DXGI_FORMAT_R8G8B8A8_UNORM).drawn;});
                                    }
                                    else note_eye_art_fault(art_result,"eye reticle"); // the game crosshair child still draws
                                }
                            }
                        for(unsigned hand=0;hand<2;++hand) {   // v1387: the dual-wield copy guns' ring reticles
                            auto ring=copy_reticles_[hand].find(eye,image_frame,pose_epoch(),reference_epoch(),now);
                            into_submitted(ring);
                            if(!ring) continue;
                            const auto rect=eye_reticle_rect(ring->x,ring->y,width_,height_,std::max(10.f,static_cast<float>(width_)*.0045f));
                            if(!rect || !ensure_native_eye_art()) continue;
                            if(!copy_reticle_texture_) {
                                Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);
                                if(!device) throw std::runtime_error("Missing copy reticle device");
                                const auto pixels=eye_copy_reticle_pixels();D3D11_TEXTURE2D_DESC d{};
                                d.Width=d.Height=32;d.MipLevels=d.ArraySize=1;d.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
                                d.SampleDesc.Count=1;d.Usage=D3D11_USAGE_IMMUTABLE;d.BindFlags=D3D11_BIND_SHADER_RESOURCE;
                                D3D11_SUBRESOURCE_DATA initial{};initial.pSysMem=pixels.data();initial.SysMemPitch=32*4;
                                if(FAILED(device->CreateTexture2D(&d,&initial,&copy_reticle_texture_))) throw std::runtime_error("Cannot create copy reticle");
                            }
                            const D3D11_BOX crop{0,0,0,32,32,1};
                            const auto art_result=native_eye_art_->draw(images_[eye].at(index).texture,copy_reticle_texture_.Get(),crop,
                                {(*rect)[0],(*rect)[1],(*rect)[2],(*rect)[3]},format_,false,DXGI_FORMAT_R8G8B8A8_UNORM);
                            if(art_result.drawn) {++copy_reticle_draws;
                                if(sw_record) sw_overlays_[eye].push_back([this,tex=copy_reticle_texture_,x=ring->x,y=ring->y,depth=ring->depth,from=view,hand](ID3D11Texture2D* t,const XrView& v,const SwSteps& st) {
                                    const auto q=sw_reproject(from,x,y,depth,st.hand[hand],v);if(!q || !native_eye_art_) return false;  // v1432
                                    const auto r=eye_reticle_rect((*q)[0],(*q)[1],width_,height_,std::max(10.f,static_cast<float>(width_)*.0045f));
                                    return r && native_eye_art_->draw(t,tex.Get(),D3D11_BOX{0,0,0,32,32,1},{(*r)[0],(*r)[1],(*r)[2],(*r)[3]},format_,false,DXGI_FORMAT_R8G8B8A8_UNORM).drawn;});
                            }
                            else note_eye_art_fault(art_result,"copy reticle");
                        }
                    } catch(...) {
                        // Fail locally. The following prepared frame restores
                        // the engine's own validated crosshair child.
                        eye_reticle_failed_=true;eye_reticle_texture_.Reset();copy_reticle_texture_.Reset();eye_reticles_.clear();for(auto& c:copy_reticles_) c.clear();crosshair_art_={};
                    }
                    for(unsigned art_slot=0;art_slot<native_object_art_.size();++art_slot) if(const auto& art=native_object_art_[art_slot];art.fresh(pose_epoch(),now)) {
                        if(authored_camera && !art.locked) continue;
                        const auto aspect=static_cast<double>(art.crop.right-art.crop.left)/(art.crop.bottom-art.crop.top);
                        const auto locked=art.locked?head_locked_art_point(tracked_view_(0).pose,tracked_view_(1).pose,art.lock_offset):std::optional<Vec3>{};
                        if(art.locked && !locked) {++native_object_art_slot_unlocked[art_slot];continue;}
                        const auto rect=native_art_rect(view,locked?*locked:art.point,art.width*hud_scale(),aspect);
                        if(!rect) ++native_object_art_slot_norect[art_slot];
                        else native_object_art_slot_rect[art_slot]={rect->left,rect->top,rect->right,rect->bottom};
                        if(rect) {
                            if(ensure_native_eye_art()) {
                                const auto art_result=native_eye_art_->draw(images_[eye].at(index).texture,art.texture.Get(),art.crop,*rect,format_,art.premultiplied);
                                if(art_result.drawn) {++native_object_art_draws;++native_object_art_slot_draws[art_slot];native_object_art_masks_[art_slot]|=1u<<eye;
                                    const Vec3 at=locked?*locked:art.point;
                                    if(sw_record) sw_overlays_[eye].push_back([this,tex=art.texture,crop=art.crop,premultiplied=art.premultiplied,at,head_locked=locked.has_value(),
                                                                              width=art.width*hud_scale(),aspect](ID3D11Texture2D* t,const XrView& v,const SwSteps& st) {
                                        const auto q=(head_locked?st.head:st.world).apply({at.x,at.y,at.z});  // v1432: with the head, or fixed in the game world
                                        const auto r=native_art_rect(v,Vec3{q[0],q[1],q[2]},width,aspect);
                                        return r && native_eye_art_ && native_eye_art_->draw(t,tex.Get(),crop,*r,format_,premultiplied).drawn;});
                                }
                                else {note_eye_art_fault(art_result,"native object art");native_object_art_[art_slot]={};}
                            }
                        }
                    }
                }
                if(mirror_rects[eye]) mirror_->draw(images_[eye].at(index).texture,*mirror_rects[eye]);}
                if(composite_note && observe_note_composition)observe_note_composition(eye,images_[eye].at(index).texture,layers[eye],*note_panel_);
                if(observe_final_eye && world_scene)observe_final_eye(eye,images_[eye].at(index).texture);
                if(eye==0 && !world_scene) gates.band_ready=menu_band_ready=copy_menu_band(images_[0].at(index).texture);
                if(sw_keep_ && !spacewarp_overlays) keep_spacewarp_eye_(eye,images_[eye].at(index).texture,layers[eye]);  // v1431: the final image, overlays included
                if(real_late_warp && real_warp_frame_ok_) real_warp_eye_(eye,index,layers);
                if(eye==0 && sw_capture_next_ui_>=0) {  // v1432 `spacewarp capture`: the next real frame as submitted (overlays included)
                    wchar_t n[64];swprintf_s(n,L"sw-capture-%02d-next-ui",sw_capture_next_ui_);afw_capture_save_(images_[eye].at(index).texture,n);sw_capture_next_ui_=-1;}
                } catch(...) {xrReleaseSwapchainImage(chains_[eye],&release);throw;}
                if(slot_real) {sl_eye_tex_[eye]=images_[eye].at(index).texture;slot_hold_eye_(eye);sl_eye_mirror_[eye]=own_device_active_?own_.last_mirror(chain_key_(chains_[eye])):nullptr;}   // reserved slots: the frame thread releases it before the End that shows it
                else if(real_late_warp && real_warp_eye_ok_[eye]) {   /* held until the other eye's warp decided: either both or neither go out */real_warp_held[eye]=true;real_warp_held_release[eye]=release;}
                else {SpanClock span(xr_spans,XrSpan::release);checked(xrReleaseSwapchainImage(chains_[eye],&release),"Release game eye");}
            }
            for(UINT e=0;e<2;++e) if(real_warp_held[e]) {
                SpanClock span(xr_spans,XrSpan::release);checked(xrReleaseSwapchainImage(chains_[e],&real_warp_held_release[e]),"Release game eye");}
            if(mirror_rects[0] || mirror_rects[1]) {mirror_->end(desktop);++mirrored_frames;}
            if(!world_scene) {
                // A quad frame copied its duplicated mono image into both eye chains: an older projection replayed later would show that mono
                // image with its own stereo poses, so it is dropped here (Ruling 15: only after quad frames). A scene frame keeps the previous
                // projection until its own is captured below, so a frame whose projection the guard drops (a non-finite pose) still replays
                // stereo (the chains hold this frame's stereo images); a cutscene hold replays only its own scene's layer (last_good_scene_).
                last_good_projection_.reset();last_good_scene_=0;
                // Native menus use a pointer-enabled panel; cutscenes play on a larger, farther "TV".
                const auto& pose=cinematic?panel_pose(authored_panel_):native_menu_pose();
                const auto view=menu_view(cinematic);
                if(!authored_camera) last_menu_pose=pose;
                menu.space=local_;menu.eyeVisibility=XR_EYE_VISIBILITY_BOTH;
                menu.pose.orientation={static_cast<float>(pose.orientation.x),static_cast<float>(pose.orientation.y),
                    static_cast<float>(pose.orientation.z),static_cast<float>(pose.orientation.w)};
                menu.pose.position={static_cast<float>(pose.position.x),static_cast<float>(pose.position.y),static_cast<float>(pose.position.z)};
                menu.size={view.width,view.height};menu.subImage.swapchain=menu_band_chain_; // the band chain shows whole (no sub-rect)
                menu.subImage.imageRect.extent={static_cast<int32_t>(width_),view.rows};
                layer=reinterpret_cast<const XrCompositionLayerBaseHeader*>(&menu);
            }
            end.layerCount=world_scene || menu_band_ready?1:0;end.layers=&layer; // no band chain yet (between a resize and prepare_overlays): nothing this frame
            if(!world_scene && menu_band_ready && (hint_panel=hint_layer())) { // the controls page opened from VR Settings shows over the pause menu
                menu_layers_with_pointer[0]=layer;menu_layers_with_pointer[1]=reinterpret_cast<const XrCompositionLayerBaseHeader*>(&*hint_panel);
                end.layerCount=2;end.layers=menu_layers_with_pointer.data();++hint_layers;}
            sw_layer_anchors_=0;  // v1432
            if(world_scene && !authored_camera) {
                ModGpuScope layers_scope(context_.Get(),ModSpan::layer_overlays); // task 3b: HUD/wrist/vignette panel updates
                SpanClock layers_span(xr_spans,XrSpan::overlay_layers);
                // Projection first, then the wrist controls card.
                end.layerCount=0;menu_layers_with_pointer[end.layerCount++]=layer;
                if(world_ui_kind_ && world_ui_source_ && !composite_note && !(wheel_ring && !wheel_eye_art_disabled_) &&
                   world_ui_quad_allowed(world_ui_kind_==1,hand_wheel_mode.load(),wheel_hand_)) {
                    if((world_ui_panel=world_ui_layer())) {
                        menu_layers_with_pointer[end.layerCount++]=reinterpret_cast<const XrCompositionLayerBaseHeader*>(&*world_ui_panel);
                        ++world_ui_layers;++world_ui_layers_by_kind[world_ui_kind_-1];last_world_ui_layer=true;
                    }
                }
                if(gameplay && !world_ui_kind_ && hud_window_source_) {
                    if((hud_window_panel=hud_window_layer())) {
                        menu_layers_with_pointer[end.layerCount++]=cylinder_supported_?reinterpret_cast<const XrCompositionLayerBaseHeader*>(&hud_cylinder_):
                            reinterpret_cast<const XrCompositionLayerBaseHeader*>(&*hud_window_panel);
                        ++hud_window_layers;
                    }
                }
                if(gameplay) {
                    if(legacy_wrist_hud) { // A/B: the old health/mana right wrist and ammo left wrist, inner side
                        for(unsigned side:{1u,0u}) {
                            wrist_panels[side]=optional_wrist_layer(side);
                            if(wrist_panels[side]) {
                                menu_layers_with_pointer[end.layerCount++]=reinterpret_cast<const XrCompositionLayerBaseHeader*>(&*wrist_panels[side]);++wrist_layers[side];
                                sw_anchor_layer_(menu_layers_with_pointer[end.layerCount-1],static_cast<std::uint8_t>(2+side));}
                        }
                    } else { // v1013: one watch on the back of the left wrist
                        wrist_panels[0]=optional_wrist_layer(0);
                        if(wrist_panels[0]) {
                            menu_layers_with_pointer[end.layerCount++]=reinterpret_cast<const XrCompositionLayerBaseHeader*>(&*wrist_panels[0]);++wrist_layers[0];
                            sw_anchor_layer_(menu_layers_with_pointer[end.layerCount-1],2);}  // v1432: the left wrist
                    }
                }
                if((hint_panel=hint_layer())) {
                    menu_layers_with_pointer[end.layerCount++]=reinterpret_cast<const XrCompositionLayerBaseHeader*>(&*hint_panel);++hint_layers;
                }
                if(settings_world && (settings_panel=settings_layer())) {
                    menu_layers_with_pointer[end.layerCount++]=reinterpret_cast<const XrCompositionLayerBaseHeader*>(&*settings_panel);++settings_world_layers;
                }
                if((gameplay || world_ui_kind_==1) && wheel_cursor_ && (dot_panel=dot_layer())) // last: drawn over the wheel (open wheel is not gameplay)
                    menu_layers_with_pointer[end.layerCount++]=reinterpret_cast<const XrCompositionLayerBaseHeader*>(&*dot_panel);
                if(gameplay) for(unsigned h=0;h<2;++h) if(end.layerCount+2<menu_layers_with_pointer.size() && (holster_panels[h]=holster_layer(h)))
                    menu_layers_with_pointer[end.layerCount++]=reinterpret_cast<const XrCompositionLayerBaseHeader*>(&*holster_panels[h]);
                if(gameplay && (vignette_panel=vignette_layer())) { // submitted last: the ring sits over the HUD panels too
                    menu_layers_with_pointer[end.layerCount++]=reinterpret_cast<const XrCompositionLayerBaseHeader*>(&*vignette_panel);++vignette_layers;
                    sw_anchor_layer_(menu_layers_with_pointer[end.layerCount-1],1);  // v1432: head-locked
                }
                end.layers=menu_layers_with_pointer.data();
                overlay_stats.end_frame();
            } else if(scene_render && authored_camera && (vignette_panel=vignette_layer())) {
                // An authored scene (a G1 scripted moment's 0.4 s ease, a VR comfort cutscene's moving camera) shows no HUD panels, only
                // the comfort ring over the projection; the probe keeps its opacity 0 everywhere else.
                end.layerCount=0;menu_layers_with_pointer[end.layerCount++]=layer;
                menu_layers_with_pointer[end.layerCount++]=reinterpret_cast<const XrCompositionLayerBaseHeader*>(&*vignette_panel);++vignette_layers;
                    sw_anchor_layer_(menu_layers_with_pointer[end.layerCount-1],1);  // v1432: head-locked
                end.layers=menu_layers_with_pointer.data();
                overlay_stats.end_frame();
            }
        }
        sw_retargeted_=false;
        if(pacer_.variable && pacer_.k>1 && sw_keep_ && world_scene && end.layerCount) {   // adaptive spacewarp: this frame to the moment it is displayed at
            const auto& c=rendered_cameras_[0].clock;const double at=static_cast<double>(frame_.predictedDisplayTime)*1e-9,per=static_cast<double>(pacer_.base)*1e-9;
            if(rendered_camera_frame_[0]==alternate_frame && c.valid) {sw_turn_line_.add(c.global,at,per);sw_walk_line_.add(c.game,at,per);} else {sw_turn_line_.reset();sw_walk_line_.reset();}
            if(spacewarp_retarget) {
                const unsigned redrawn=retarget_real_(end);
                for(UINT e=0;e<2;++e) if(redrawn>>e&1u) layers[e].pose=sw_views_[e].pose;
                if(redrawn) {sw_retargeted_=true;++spacewarp_retargeted;}
            }
        } else if(slot_real && sw_keep_ && end.layerCount && rendered_camera_frame_[0]==alternate_frame && rendered_camera_frame_[1]==alternate_frame) {
            slot_replace_(layers);   // reserved slots, stage 6 (the walk/turn lines and the play history; the layer pose moves only with build/slot-replace)
            // v1695 (headset v1692-v1694: real frames as drawn beat against the game's clock, 'bad frames at an even period'; moving the layer moved the hands):
            // Virtual Desktop's path (retarget_real_, release notes v1589 "every frame, real or generated, is placed at the moment it is actually shown")
            // on the slot grid: the real image redrawn for its slot, the world along the lines, the hands by their own step, drawn into the held eye
            // image and copied to the runtime again. build/slot-no-retarget: as drawn.
            if(slot_retarget && !slot_replace && spacewarp_retarget && world_scene && sl_eye_tex_[0] && sl_eye_tex_[1]) {
                sw_retarget_into_=sl_eye_tex_;const unsigned redrawn=retarget_real_(end);sw_retarget_into_={};
                for(UINT e=0;e<2;++e) if(redrawn>>e&1u) {layers[e].pose=sw_views_[e].pose;if(own_device_active_) own_.recopy(chain_key_(chains_[e]));}
                if(redrawn) {sw_retargeted_=true;++spacewarp_retargeted;++sl_retargeted_;}
            }
            sl_eye_tex_={};
        }
        else {sw_turn_line_.reset();sw_walk_line_.reset();if(slot_real) sl_play_={};}
        timing.transfer_ns=cpu_time_ns()-stage_start;stage_start=cpu_time_ns();
        xr_spans.end_frame();
        std::array<const XrCompositionLayerBaseHeader*,12> kept{}; // end.layers points here through xrEndFrame and the failure dump
        {static const char* const kinds[]={"projection","quad","cylinder","other"};
        const auto guard=guard_frame_layers(end,kept.data(),kept.size());
        subrect_layers+=count_subrect_layers(end,chain_sizes_);
        for(size_t k=0;k<4;++k) {layer_pose_repaired[k]+=guard.repaired[k];layer_pose_dropped[k]+=guard.dropped[k];}
        if(guard.submit_none) ++layer_pose_no_submit;
        if(guard.bad_kind>=0) {char text[160];std::snprintf(text,sizeof(text),"%s q=(%g,%g,%g,%g) p=(%g,%g,%g)",kinds[guard.bad_kind],guard.bad_pose.orientation.x,guard.bad_pose.orientation.y,guard.bad_pose.orientation.z,guard.bad_pose.orientation.w,guard.bad_pose.position.x,guard.bad_pose.position.y,guard.bad_pose.position.z);layer_pose_last=text;}}
        // Never an empty frame while the session shows frames (xr_frame_hardening.hpp): the runtime answers zero layers by rebuilding its direct-mode
        // swap sets, and on Linux that was followed by "Couldn't find a backbuffer" / "Connection inactive". Re-send the last real projection (its own
        // poses) or, with none, an opaque black quad. Every frame that would have been empty is counted and logged with a reason.
        XrCompositionLayerQuad fallback_quad{};const XrCompositionLayerBaseHeader* fallback_layer=nullptr;
        const unsigned real_layers=end.layerCount;
        if(real_layers && end.layers[0]->type==XR_TYPE_COMPOSITION_LAYER_PROJECTION &&
           last_good_projection_.capture(*reinterpret_cast<const XrCompositionLayerProjection*>(end.layers[0]),GetTickCount64(),pose_epoch())) {
            last_good_scene_=authored_scene_render?scene_id:0;eye_released_since_capture_=false;
        }
        if(!real_layers) {
            gates.layer_count=0;
            const auto reason=classify_empty_frame(gates);
            const auto now_ms=GetTickCount64();
            // A cutscene hold replays only this scene's own immersive layer (replay), or nothing but black (black).
            const bool replay_ok=scene_hold_replays(scene_hold_now==SceneHold::none?0u:scene_hold_now==SceneHold::black?1u:2u,hold_scene,last_good_scene_);
            auto choice=choose_frame_fallback({0,state,gates.should_render,reason,replay_ok && last_good_projection_.usable(chains_,now_ms,pose_epoch()),blank_ready_()});
            if(choice==FrameFallback::last_projection) {
                fallback_layer=last_good_projection_.header();end.layers=&fallback_layer;end.layerCount=1;
            } else if(choice==FrameFallback::black_quad) {
                if(const auto quad=black_fallback_layer_()) {
                    fallback_quad=*quad;fallback_layer=reinterpret_cast<const XrCompositionLayerBaseHeader*>(&fallback_quad);end.layers=&fallback_layer;end.layerCount=1;
                } else choice=FrameFallback::none;
            }
            ++empty_frames_seen;++empty_frames_by_reason[static_cast<unsigned>(reason)];
            if(choice==FrameFallback::last_projection) ++empty_fallback_projection;else if(choice==FrameFallback::black_quad) ++empty_fallback_black;else ++empty_fallback_none;
            if(observe_xr_event) {
                const auto decision=empty_event_limiter_.admit(now_ms);
                if(decision.final_notice) observe_xr_event("xr-event empty-frame log cap reached; further empty frames are counted in xr-live-status.json only");
                else if(decision.emit) {
                    const auto [utc,local]=wall_stamps_();
                    observe_xr_event(format_empty_frame_event(present_count_,state,reason,choice,gates.should_render,gameplay,authored_camera,world_scene,gates.band_ready,utc,local,decision.suppressed_before).c_str());
                }
            }
        }
        bool real_frame_ended=false;
        XrResult ended=XR_SUCCESS;bool queue_dropped=false;bool pr_published=false;
        if(pr_frame) {   // delivery F: the End becomes a packet for the frame thread, nothing is submitted here
            std::int64_t blocked=0;
            pr_published=presenter_publish_(end,timing.rendered_display_times[0],blocked);
            presenter_block_(blocked);
            real_frame_ended=pr_published;ended=pr_published?XR_SUCCESS:XR_ERROR_RUNTIME_FAILURE;
        }
        else if(slot_real) {if(!slot_post_(end,timing.start_ns,timing.rendered_display_times[0])) queue_dropped=true;}   // reserved slots: the frame thread's pending frame
        else if(queued_real) {   // 2026-12-05 (step 2): the End as a payload; no frame call here
            sw_q_.rendered=timing.rendered_display_times[0];
            if(!queue_real_(end)) {queue_dropped=true;queue_cancel_();}
        } else {lab_real_end.store(true);ended=frame_call_(2,[&] {if(sw_full_ && std::this_thread::get_id()==sw_thread_id_) {auto wr=sw_real_wait_ns_;pre_end_(end,wr,0);frame_.predictedDisplayTime=end.displayTime;}   /* v1720: stale-cycle renewal runs on the frame thread only (an E End on the game thread is only counted) */
            return rt_timed_([&] {return xrEndFrame(session_,&end);});});lab_real_end.store(false);}
        if(queue_dropped) {}   // the thread repeats the last frame in the promised slot; nothing of this frame is shown
        else if(pr_frame) {
            if(pr_published) {sw_last_end_display_=sw_last_real_display_=end.displayTime;}
            else {++spacewarp_unusable;spacewarp_skip="presenter: layer set not copied";}
        }
        else if(XR_SUCCEEDED(ended)) {
            real_frame_ended=true;if(!queued_real) {sw_last_end_display_=sw_last_real_display_=frame_.predictedDisplayTime;if(observe_real && timing.rendered_display_times[0]) observe_real(timing.rendered_display_times[0],frame_.predictedDisplayTime);}
            if(own_device_active_ && ++own_frames_ended_==own_device_proving_frames) own_device_strikes=0;  // v1453: the own device works here
        }
        else {
            // SteamVR fails single frames with layer errors ("compositor failed EndFrame()"): drop that frame instead of recreating the
            // session (the user sees SteamVR home). The layer dump goes to xr-recoveries.log either way.
            // v1393: any code that leaves the session usable drops only that frame (a Steam Link hitch can fail frames with other codes,
            // e.g. XR_ERROR_RUNTIME_FAILURE, and each of those used to destroy the XR instance). A lost session recovers at once; frames
            // rejected for 3 s on end (and at least 30 of them) recover too.
            const auto name="Submit game XR frame ["+describe_frame_layers(end)+"]";
            const bool layer_error=ended==XR_ERROR_POSE_INVALID || ended==XR_ERROR_SWAPCHAIN_RECT_INVALID || ended==XR_ERROR_LAYER_INVALID || ended==XR_ERROR_LAYER_LIMIT_EXCEEDED;
            if(layer_error && vignette_panel && !vignette_runtime_off_) { // the optional ring is the likeliest culprit and costs nothing to lose
                vignette_runtime_off_=true;end_frame_rejected_run_=0;
                if(observe_frame_rejection) observe_frame_rejection("Comfort vignette disabled for this session after the runtime rejected a frame carrying it");
            }
            if(legacy_frame_rejection) {
                if(!layer_error || ++end_frame_rejected_run_>30) checked(ended,name.c_str());
            } else {
                if(xr_result_session_fatal(ended)) checked(ended,name.c_str());
                const auto now_ms=GetTickCount64();
                if(!end_frame_rejected_run_++) end_frame_rejected_since_=now_ms;
                if(end_frame_rejected_run_>30 && now_ms-end_frame_rejected_since_>=3000)
                    throw XrSessionFault(name+": "+std::to_string(ended)+" (every frame rejected for 3 s)");
            }
            ++end_frame_rejections;if(observe_frame_rejection) observe_frame_rejection((name+": "+std::to_string(ended)+" (frame dropped)").c_str());
        }
        if(real_frame_ended) end_frame_rejected_run_=0;
        bool pr_seeded_now=false;
        if(real_frame_ended && pr_start_pending_) {pr_start_pending_=false;presenter_seed_(end);pr_seeded_now=true;}   /* delivery F: this End seeds the repeat image and starts the presenter */
        frame_open_=false;
        if(slot_entering && real_frame_ended && !queued_real) slot_start_(end);   // reserved slots: from the next Present on
        // Spacewarp: the next slot's frame from this one, while the GPU is free and this frame's depth is still in place
        if(sw_keep_) {
            if(slot_real) {if(real_frame_ended && real_layers && !queue_dropped && !runtime_timing_stalled_) slot_generate_(end,frame_.predictedDisplayTime);}   // reserved slots: one frame per planned slot
            else if(pr_frame) {if(real_frame_ended && real_layers && !runtime_timing_stalled_) presenter_generate_(end);else sw_pending_=false;}   /* delivery F: into the generated stores, for the presenter's next gap */
            else if(real_frame_ended && real_layers && !runtime_timing_stalled_ && !pr_seeded_now) {
                // pinned path D: planned = this frame's pass + the per-slot extras; the budget keeps an evenly spread subset (bit 0 = the main pass, bit j-1 = extra j), the rest repeat
                const int pl=(spacewarp_per_slot && sw_full_ && sw_pinned_ && !pacer_.variable && pacer_.k>=3 && !spacewarp_truth)?std::min(pacer_.k-1,3):1;
                const int b=std::min(gen_budget_(pl),gen_cap_(pl));d_pass_mask_=b>=pl?~0u:gen_pick_(pl,b);
                generate_extra_slots_(end);
                if(d_pass_mask_&1u) generate_spacewarp_(end);else sw_pending_=false;
                d_pass_mask_=~0u;}
            else {sw_pending_=false;spacewarp_skip=runtime_timing_stalled_?"runtime timing stalled":"real frame not shown";++spacewarp_unusable;if(sw_mid_armed_) {sw_mid_armed_=false;safe_mid::abandon();}}
        }
        if(pr_frame) presenter_headroom_pace_();   /* G: the only pacing (a no-op in F, after its grid sleep) */
        /* v1735: the game's own next interval starts here: the packet's one-frame-in-flight wait and the pacing sleep above are
           behind this stamp (the CPU governor reads the next Present's start against it). */
        if(pr_frame) pr_game_work_from_ns_=cpu_time_ns();
        if((sw_pinned_ || pr_free_run_()) && context_) if(auto& m=gpu_marks_[present_count_%gpu_marks_.size()];m.present==present_count_) {   /* the mod's own tail of this Present is queued (pin_gpu_cost_of) */
            m.passes=gm_passes_acc_;gm_passes_acc_=0;m.ours_end=cpu_time_ns();if(lab_gpu_ours_done_ns) m.lab_ours_done=lab_gpu_ours_done_ns();else if(gpu_clock_) m.ours_value=gpu_clock_->mark(false);}   // no Flush: the mod's tail goes to the GPU when it did before (the game's next flush); its idle wait is bounded in pin_gpu_cost_of
        if(gpu_queue_limit && context_) {
            if(!frame_fence_) {Microsoft::WRL::ComPtr<ID3D11Device> device;context_->GetDevice(&device);D3D11_QUERY_DESC desc{D3D11_QUERY_EVENT,0};device->CreateQuery(&desc,&frame_fence_);}
            if(frame_fence_) {context_->End(frame_fence_.Get());frame_fence_pending_=true;}
        }
        timing.submit_ns=cpu_time_ns()-stage_start;timing.end_ns=cpu_time_ns();
        last_layer_submitted=real_layers!=0;last_menu_layer=last_layer_submitted && !world_scene; // real mod layers only: a fallback frame is not content
        last_authored_camera_layer=last_layer_submitted && authored_camera && !authored_scene_render && !settings_.open(); // gameplay's authored camera; a cutscene counts apart
        if(last_authored_camera_layer) ++authored_camera_layers;
        rendered_mask_=0;
        if(real_layers) {++submitted;if(!world_scene) ++menu_layers;}else ++dropped;
    }
};
} // namespace d2vr
