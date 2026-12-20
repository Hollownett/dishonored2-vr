// v1784 GameXr + simulated-OpenXR reproduction and validation of the holster gun-icon fix.
//
// Uses the mod's REAL slot icons (artifacts/game-art from the user's Dishonored 2 install) when present; falls back to
// synthetic art only in a clean checkout. The mod-only gun-at-the-hip icon can only come from holster_layer.
//
//   A. Fixed build (default):
//      - a hip hint beside the tracked hand is drawn (real gun icon);
//      - the same hint left behind as the head drops to the hip (stale hint near eye level) is rejected (zone);
//      - an eye-level 0.72 m point in front, with the hand down at the hip, is rejected (hand);
//      - with wrong/corrupt real art (full-screen UI artwork as the Heart icon, an opaque 256 px crop of real key art as
//        the gun blueprint) the invalid pieces are rejected and the gun hint is not drawn (no foreign content).
//   B. build/legacy-holster A/B (pre-v1784 distance-only guard + unchecked content), proving the reproduction:
//      - the 0.72 m eye-level front hint IS drawn in front for one frame, then the corrected hip hint is drawn;
//      - a stale hip hint after the head drops IS drawn near eye level;
//      - with the bad real art, the foreign gun content IS composed and drawn.
//
// cl /nologo /std:c++17 /EHsc /W4 /WX /O2 /MT /Ithird_party/minhook/include /Ithird_party/openxr/include /Ithird_party/imgui tests\holster_icon_xr_check.cpp
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#if defined(__clang__)
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#pragma clang diagnostic ignored "-Wshadow"
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include "../src/game_xr.hpp"
#include "../src/simulated_xr.hpp"
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;
namespace sim=d2vr::simxr;

static bool has_text(const std::string& json,const std::string& text) {return json.find(text)!=std::string::npos;}
static ComPtr<ID3D11Texture2D> texture(ID3D11Device* device,unsigned size,unsigned char r,unsigned char g,unsigned char b) {
    std::vector<unsigned char> pixels(static_cast<std::size_t>(size)*size*4);
    for(std::size_t i=0;i<pixels.size();i+=4) {pixels[i]=r;pixels[i+1]=g;pixels[i+2]=b;pixels[i+3]=255;}
    D3D11_TEXTURE2D_DESC desc{};desc.Width=desc.Height=size;desc.MipLevels=desc.ArraySize=1;
    desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;desc.SampleDesc.Count=1;
    D3D11_SUBRESOURCE_DATA data{pixels.data(),size*4,0};ComPtr<ID3D11Texture2D> out;
    assert(SUCCEEDED(device->CreateTexture2D(&desc,&data,&out)));return out;
}
static void write_rgba(const std::filesystem::path& path,unsigned w,unsigned h,const std::vector<unsigned char>& pixels) {
    std::ofstream out(path,std::ios::binary|std::ios::trunc);assert(out);
    const std::uint32_t wh[2]{w,h};out.write(reinterpret_cast<const char*>(wh),sizeof wh);
    out.write(reinterpret_cast<const char*>(pixels.data()),static_cast<std::streamsize>(pixels.size()));assert(out);
}
static bool read_rgba(const std::filesystem::path& path,unsigned& w,unsigned& h,std::vector<unsigned char>& pixels) {
    std::ifstream in(path,std::ios::binary);if(!in) return false;
    std::uint32_t wh[2]{};if(!in.read(reinterpret_cast<char*>(wh),sizeof wh) || !wh[0] || !wh[1] || wh[0]>4096 || wh[1]>4096) return false;
    w=wh[0];h=wh[1];pixels.resize(static_cast<std::size_t>(w)*h*4);
    return static_cast<bool>(in.read(reinterpret_cast<char*>(pixels.data()),static_cast<std::streamsize>(pixels.size())));
}
// Synthetic fallback art, only used when the real extracted art is not available.
static std::vector<unsigned char> synthetic_art(unsigned w,unsigned h,int kind) {
    std::vector<unsigned char> p(static_cast<std::size_t>(w)*h*4);
    for(unsigned y=0;y<h;++y) for(unsigned x=0;x<w;++x) {
        unsigned char r=255,g=255,b=255,a=0;
        if(kind==0) {const double d=std::hypot(x+.5-w/2.,y+.5-h/2.);if(d<61) {a=d<57?255:static_cast<unsigned char>(255*(61-d)/4);const unsigned char q=static_cast<unsigned char>(18+18*(1-d/61));r=q;g=q+2;b=q+5;}}
        else if(kind==1) {const double d=std::hypot(x+.5-w/2.,y+.5-h/2.);if(std::fabs(d-61)<3.2) a=std::fabs(d-61)<2.2?255:static_cast<unsigned char>(255*(3.2-std::fabs(d-61)));}
        else if(kind==2) {const double u=(x+.5-w/2.)/(w*.42),v=(y+.5-h/2.)/(h*.42);if(u*u+v*v<=1) a=255;}
        else if(kind==3) {if(std::hypot(x+.5-w/2.,y+.5-h/2.)<w*.29) a=255;}
        else if(kind==4) {const bool slide=(70<=x&&x<=190&&80<=y&&y<=112),grip=(78<=x&&x<=118&&104<=y&&y<=190);if(slide||grip) {r=30;g=45;b=60;a=220;}}
        else if(kind==5) {r=40;g=40;b=40;a=255;}
        const auto i=(static_cast<std::size_t>(y)*w+x)*4;p[i]=r;p[i+1]=g;p[i+2]=b;p[i+3]=a;
    }
    return p;
}
static void write_synthetic_folder(const std::filesystem::path& dir,bool opaque_blueprint) {
    std::filesystem::create_directories(dir);
    write_rgba(dir/"slot_plate.rgba",132,132,synthetic_art(132,132,0));
    write_rgba(dir/"slot_ring.rgba",136,136,synthetic_art(136,136,1));
    write_rgba(dir/"slot_heart.rgba",80,100,synthetic_art(80,100,2));
    write_rgba(dir/"slot_gadget.rgba",114,114,synthetic_art(114,114,3));
    write_rgba(dir/"slot_gun_blueprint.rgba",256,256,synthetic_art(256,256,opaque_blueprint?5:4));
}
static bool real_art_available() {
    for(const char* k:{"slot_plate","slot_ring","slot_heart","slot_gadget","slot_gun_blueprint","key_art"})
        if(!std::filesystem::exists(std::filesystem::path("artifacts/game-art")/(std::string(k)+".rgba"))) return false;
    return true;
}
// Bad real art: the Heart slot gets the real full-screen key art (1920x1080 opaque), and the gun blueprint gets a
// 256x256 opaque centre crop of that key art (right size, no transparent background -> old mask fills the frame).
static void prepare_bad_real_folder(const std::filesystem::path& dir) {
    std::filesystem::create_directories(dir);
    const std::filesystem::path src="artifacts/game-art";
    for(const char* k:{"slot_plate","slot_ring","slot_gadget"}) std::filesystem::copy_file(src/(std::string(k)+".rgba"),dir/(std::string(k)+".rgba"),std::filesystem::copy_options::overwrite_existing);
    std::filesystem::copy_file(src/"key_art.rgba",dir/"slot_heart.rgba",std::filesystem::copy_options::overwrite_existing);
    unsigned w{},h{};std::vector<unsigned char> key;
    if(read_rgba(src/"key_art.rgba",w,h,key) && w>=256 && h>=256) {
        std::vector<unsigned char> crop(256u*256u*4);
        const unsigned x0=(w-256)/2,y0=(h-256)/2;
        for(unsigned y=0;y<256;++y) for(unsigned x=0;x<256;++x) {
            const auto s=(static_cast<std::size_t>(y0+y)*w+(x0+x))*4,d=(static_cast<std::size_t>(y)*256+x)*4;
            crop[d]=key[s];crop[d+1]=key[s+1];crop[d+2]=key[s+2];crop[d+3]=255;
        }
        write_rgba(dir/"slot_gun_blueprint.rgba",256,256,crop);
    } else {
        write_rgba(dir/"slot_gun_blueprint.rgba",256,256,synthetic_art(256,256,5));
    }
}
static std::optional<XrCompositionLayerQuad> holster_quad() {
    for(const auto& q:sim::summary.overlays)
        if(q.subImage.imageRect.extent.width==128 && q.subImage.imageRect.extent.height==128) return q;
    return std::nullopt;
}
static d2vr::RgbaPixels icon_pixels(const XrCompositionLayerQuad& q) {
    const auto at=sim::chains.find(q.subImage.swapchain);assert(at!=sim::chains.end());
    return d2vr::readback_rgba(at->second->textures[at->second->current].Get());
}
static void write_icon_raw(const std::filesystem::path& path,const d2vr::RgbaPixels& p) {
    std::ofstream out(path,std::ios::binary|std::ios::trunc);assert(out);
    const std::uint32_t wh[2]{p.width,p.height};out.write(reinterpret_cast<const char*>(wh),sizeof wh);
    out.write(reinterpret_cast<const char*>(p.bytes.data()),static_cast<std::streamsize>(p.bytes.size()));assert(out);
}

int main() {
    const std::filesystem::path art_root="build/holster_icon_sim_art";
    const bool real=real_art_available();
    std::filesystem::path good_dir,bad_dir;
    if(real) {good_dir="artifacts/game-art";bad_dir=art_root/"real_bad";prepare_bad_real_folder(bad_dir);}
    else {good_dir=art_root/"good";bad_dir=art_root/"opaque";write_synthetic_folder(good_dir,false);write_synthetic_folder(bad_dir,true);}
    std::cout<<"holster sim art: "<<(real?"REAL game-art":"synthetic fallback")<<"\n";
    ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> context;D3D_FEATURE_LEVEL level{};
    assert(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,&level,&context)));
    auto left=texture(device.Get(),64,23,147,81),right=texture(device.Get(),64,98,34,231);

    const d2vr::Vec3 hip_place{0.20,1.00,-0.25},eye_front{0.0,1.58,-0.72},near_eye_place{0.0,1.63,-0.08},close_front{0.0,1.58,-0.33},raised_place{0.20,1.36,-0.25};
    d2vr::HolsterHint hip{};hip.centre=hip_place;hip.place=d2vr::HolsterPlace::hip_left;hip.icon=d2vr::HintIcon::gun;hip.inside=true;hip.strength=1.f;
    d2vr::HolsterHint front=hip;front.centre=eye_front;
    d2vr::HolsterHint near_eye=hip;near_eye.centre=near_eye_place;
    d2vr::HolsterHint close_in=hip;close_in.centre=close_front;
    d2vr::HolsterHint raised=hip;raised.centre=raised_place;   // yellow inside hint lifted 0.36 m off the hand/hip
    d2vr::HolsterHint hip_approach=hip;hip_approach.inside=false;hip_approach.strength=.5f;   // pale approach hip hint: general guard
    d2vr::HolsterHint forward_inside=hip;forward_inside.centre={0.20,1.00,-0.61};             // +0.36 m forward (v1783 root-step size)
    d2vr::HolsterHint pouch_approach{};pouch_approach.centre={0.09,1.05,-0.14};pouch_approach.place=d2vr::HolsterPlace::pouch_left;
    pouch_approach.icon=d2vr::HintIcon::gadget;pouch_approach.inside=false;pouch_approach.strength=.5f;
    d2vr::HolsterHint heart_approach{};heart_approach.centre={0.07,1.24,-0.12};heart_approach.place=d2vr::HolsterPlace::heart_pocket;
    heart_approach.icon=d2vr::HintIcon::heart;heart_approach.inside=false;heart_approach.strength=.5f;

    // A. FIXED build: the real gun icon at the hip; stale/eye-level-front/foreign-content cases rejected.
    {   sim::configure(device.Get());d2vr::game_art().folder(good_dir);
        d2vr::GameXr xr(device.Get(),64,64,DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,nullptr,true,true,true,true,1,{}, {},true,&sim::dispatch);
        auto frame=[&](bool gameplay=true) {
            if(xr.tracking_views()) {const auto& views=*xr.tracking_views();xr.record_rendered_eye(0,views[0].fov);xr.record_rendered_eye(1,views[1].fov);}
            xr.present(left.Get(),right.Get(),1.6f,1.6f,gameplay,false,true);
        };
        sim::control.head={{0,0,0,1},{0,1.65f,0}};
        sim::control.grips[0]={{0,0,0,1},{static_cast<float>(hip_place.x),static_cast<float>(hip_place.y),static_cast<float>(hip_place.z)}};sim::control.aims[0]=sim::control.grips[0];sim::control.hands=3;
        frame();frame();
        xr.holster_hints({hip,std::nullopt});frame();
        assert(xr.holster_hint_layers==1 && xr.holster_hint_rejected==0);
        const auto good=holster_quad();assert(good && std::fabs(good->pose.position.x-.20f)<.02f && std::fabs(good->pose.position.y-1.00f)<.02f);
        const auto good_px=icon_pixels(*good);assert(good_px.width==128 && good_px.height==128 && !good_px.bytes.empty());
        {const auto tr=xr.holster_hint_trace_json();assert(has_text(tr,"\"drawn\":1") && has_text(tr,"\"why\":\"ok\""));}
        // Stale hint after the head drops to the hip: at eye level; rejected by the body-place zone.
        const auto layers_a=xr.holster_hint_layers,rej_a=xr.holster_hint_rejected;
        sim::control.head.position.y=1.05f;frame();
        assert(xr.holster_hint_layers==layers_a && xr.holster_hint_rejected==rej_a+1 && xr.holster_hint_zone_rejected>=1);
        assert(has_text(xr.holster_hint_trace_json(),"\"drawn\":0") && has_text(xr.holster_hint_trace_json(),"\"why\":\"zone\""));
        sim::control.head.position.y=1.65f;xr.holster_hints({hip,std::nullopt});frame();
        assert(xr.holster_hint_layers==layers_a+1);
        // Very close (0.083 m from the head) and within-range but close (0.26 m): the v1739 unguarded layer would draw these huge.
        const auto rej_near=xr.holster_hint_rejected;
        xr.holster_hints({near_eye,std::nullopt});frame();
        assert(xr.holster_hint_layers==layers_a+1 && xr.holster_hint_rejected==rej_near+1);
        assert(has_text(xr.holster_hint_trace_json(),"\"drawn\":0") && has_text(xr.holster_hint_trace_json(),"\"why\":\"range\""));
        const auto rej_close=xr.holster_hint_rejected;
        xr.holster_hints({close_in,std::nullopt});frame();
        assert(xr.holster_hint_layers==layers_a+1 && xr.holster_hint_rejected==rej_close+1 && xr.holster_hint_hand_rejected>=1);
        assert(has_text(xr.holster_hint_trace_json(),"\"drawn\":0") && has_text(xr.holster_hint_trace_json(),"\"why\":\"hand\""));
        // A 0.36 m upward body/root/pelvis displacement (the v1783 step magnitude) with the hand still at the hip and inside=true:
        // the yellow inside gun icon lands at chest height (~0.43 m from the eye, 0.29 m below it). v1784's loose hand/zone bounds
        // (max_hand .48, max_vertical .40, hip min drop .12) still drew this; it must be rejected.
        const auto rej_raised=xr.holster_hint_rejected,layers_raised=xr.holster_hint_layers;
        xr.holster_hints({raised,std::nullopt});frame();
        std::cout<<"raised trace: "<<xr.holster_hint_trace_json()<<" layers="<<xr.holster_hint_layers<<" rejected="<<xr.holster_hint_rejected<<std::endl;
        assert(xr.holster_hint_layers==layers_raised && xr.holster_hint_rejected==rej_raised+1);
        assert(has_text(xr.holster_hint_trace_json(),"\"drawn\":0") && has_text(xr.holster_hint_trace_json(),"\"why\":\"hand\""));
        // Eye-level 0.72 m in front while the hand stays at the hip: the old distance-only guard accepted this.
        const auto rej_b=xr.holster_hint_rejected;
        xr.holster_hints({front,std::nullopt});frame();
        assert(xr.holster_hint_layers==layers_a+1 && xr.holster_hint_rejected==rej_b+1 && xr.holster_hint_hand_rejected>=1);
        assert(has_text(xr.holster_hint_trace_json(),"\"drawn\":0") && has_text(xr.holster_hint_trace_json(),"\"why\":\"hand\""));
        // v1788: the hip uses the same general approach guard as the other hints (no hip-specific inside-only path).
        // A pale approach hip hint with the hand 0.20 m from the hip draws at the hip; a +0.36 m forward shift is rejected
        // by the same 0.32 m approach hand margin as the pouch. Pouch/Heart approach hints also still draw.
        const auto layers_extra=xr.holster_hint_layers,rej_extra=xr.holster_hint_rejected;
        sim::control.grips[0].position={static_cast<float>(hip_place.x),static_cast<float>(hip_place.y),static_cast<float>(hip_place.z+.20)};
        xr.holster_hints({hip_approach,std::nullopt});frame();
        assert(xr.holster_hint_layers==layers_extra+1 && xr.holster_hint_rejected==rej_extra);
        {const auto q=holster_quad();assert(q && std::fabs(q->pose.position.x-.20f)<.02f && std::fabs(q->pose.position.y-1.00f)<.02f && std::fabs(q->size.width-.07f)<.005f);}
        assert(has_text(xr.holster_hint_trace_json(),"\"place\":3") && has_text(xr.holster_hint_trace_json(),"\"inside\":0") && has_text(xr.holster_hint_trace_json(),"\"drawn\":1") && has_text(xr.holster_hint_trace_json(),"\"why\":\"ok\""));
        sim::control.grips[0].position={static_cast<float>(hip_place.x),static_cast<float>(hip_place.y),static_cast<float>(hip_place.z)};
        xr.holster_hints({forward_inside,std::nullopt});frame();
        assert(xr.holster_hint_layers==layers_extra+1 && xr.holster_hint_rejected==rej_extra+1);
        assert(has_text(xr.holster_hint_trace_json(),"\"why\":\"hand\""));
        sim::control.grips[0].position={static_cast<float>(pouch_approach.centre.x),static_cast<float>(pouch_approach.centre.y),static_cast<float>(pouch_approach.centre.z-.20)};
        xr.holster_hints({pouch_approach,std::nullopt});frame();
        assert(xr.holster_hint_layers==layers_extra+2 && xr.holster_hint_rejected==rej_extra+1);
        {const auto q=holster_quad();assert(q && std::fabs(q->pose.position.x-.09f)<.02f && std::fabs(q->pose.position.y-1.05f)<.02f && std::fabs(q->size.width-.07f)<.005f);}
        assert(has_text(xr.holster_hint_trace_json(),"\"place\":5") && has_text(xr.holster_hint_trace_json(),"\"inside\":0") && has_text(xr.holster_hint_trace_json(),"\"drawn\":1") && has_text(xr.holster_hint_trace_json(),"\"why\":\"ok\""));
        sim::control.grips[0].position={static_cast<float>(heart_approach.centre.x),static_cast<float>(heart_approach.centre.y),static_cast<float>(heart_approach.centre.z-.20)};
        xr.holster_hints({heart_approach,std::nullopt});frame();
        assert(xr.holster_hint_layers==layers_extra+3 && xr.holster_hint_rejected==rej_extra+1);
        {const auto q=holster_quad();assert(q && std::fabs(q->pose.position.x-.07f)<.02f && std::fabs(q->pose.position.y-1.24f)<.02f && std::fabs(q->size.width-.07f)<.005f);}
        assert(has_text(xr.holster_hint_trace_json(),"\"place\":7") && has_text(xr.holster_hint_trace_json(),"\"inside\":0") && has_text(xr.holster_hint_trace_json(),"\"drawn\":1") && has_text(xr.holster_hint_trace_json(),"\"why\":\"ok\""));
        sim::control.grips[0].position={static_cast<float>(hip_place.x),static_cast<float>(hip_place.y),static_cast<float>(hip_place.z)};
        // Wrong/corrupt art: invalid pieces rejected; the gun hint is not drawn (no foreign content).
        const auto art0=xr.slot_art_rejected;
        d2vr::game_art().folder(bad_dir);frame();
        assert(xr.slot_art_rejected>art0);
        const auto layers_c=xr.holster_hint_layers;
        xr.holster_hints({hip,std::nullopt});frame();
        assert(xr.holster_hint_layers==layers_c && has_text(xr.holster_hint_trace_json(),"\"why\":\"missing\""));
        assert(sim::summary.chain_ops_in_frame==0 && !sim::summary.protocol_errors);
        std::cout<<"fixed: hip drawn; stale zone rejected; 0.083 m near-eye range rejected; 0.34 m close front hand rejected; 0.36 m raised yellow inside hint rejected; 0.72 m front hand rejected; approach hip (hand 0.20 m) drawn at hip; +0.36 m forward hip rejected by the general 0.32 m hand guard; pouch/Heart approach hints drawn; bad art slot_art_rejected="<<xr.slot_art_rejected
                 <<" layers="<<xr.holster_hint_layers<<" rejected="<<xr.holster_hint_rejected<<"\n";
    }

    // B. LEGACY A/B: reproduce the pre-v1784 behavior with the same real icons and bad real art.
    {   sim::configure(device.Get());d2vr::GameXr::legacy_holster_icon=true;d2vr::game_art().folder(good_dir);
        {   d2vr::GameXr xr(device.Get(),64,64,DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,nullptr,true,true,true,true,1,{}, {},true,&sim::dispatch);
            auto frame=[&](bool gameplay=true) {
                if(xr.tracking_views()) {const auto& views=*xr.tracking_views();xr.record_rendered_eye(0,views[0].fov);xr.record_rendered_eye(1,views[1].fov);}
                xr.present(left.Get(),right.Get(),1.6f,1.6f,gameplay,false,true);
            };
            sim::control.head={{0,0,0,1},{0,1.65f,0}};
            sim::control.grips[0]={{0,0,0,1},{static_cast<float>(hip_place.x),static_cast<float>(hip_place.y),static_cast<float>(hip_place.z)}};sim::control.aims[0]=sim::control.grips[0];sim::control.hands=3;
            frame();frame();
            // Reproduce the one-frame front icon: the 0.72 m eye-level hint is drawn by the old distance-only guard...
            xr.holster_hints({front,std::nullopt});frame();
            assert(xr.holster_hint_layers==1 && xr.holster_hint_rejected==0);
            const auto bad_quad=holster_quad();assert(bad_quad);
            assert(std::fabs(bad_quad->pose.position.x)<.02f && std::fabs(bad_quad->pose.position.y-1.58f)<.02f && std::fabs(bad_quad->pose.position.z+.72f)<.02f);
            assert(std::fabs(bad_quad->size.width-.08f)<.005f);
            const auto front_icon=icon_pixels(*bad_quad);assert(front_icon.width==128 && !front_icon.bytes.empty());
            // ...then the corrected hip hint is drawn on the next frame: a one-frame icon in front, corrected.
            xr.holster_hints({hip,std::nullopt});frame();
            assert(xr.holster_hint_layers==2);
            const auto hip_quad=holster_quad();assert(hip_quad && std::fabs(hip_quad->pose.position.y-1.00f)<.02f && std::fabs(hip_quad->pose.position.z+.25f)<.02f);
            const auto good_icon=icon_pixels(*hip_quad);assert(good_icon.bytes==front_icon.bytes);   // same real gun icon, only the place was wrong
            // Very close (0.083 m) and close (0.26 m): the old unguarded layer draws the real icon huge/opaque near the eye.
            xr.holster_hints({near_eye,std::nullopt});frame();
            assert(xr.holster_hint_layers==3);
            const auto near_quad=holster_quad();assert(near_quad && std::fabs(near_quad->pose.position.y-1.63f)<.02f && std::fabs(near_quad->pose.position.z+.08f)<.02f);
            const auto near_icon=icon_pixels(*near_quad);assert(near_icon.bytes==good_icon.bytes);
            const double near_deg=2.0*std::atan(0.04/0.0825)*57.2957795;   // ~51.7 deg quad at 0.083 m
            xr.holster_hints({close_in,std::nullopt});frame();
            assert(xr.holster_hint_layers==4);
            const auto close_quad=holster_quad();assert(close_quad && std::fabs(close_quad->pose.position.z+.33f)<.02f);
            // Legacy draws the raised inside hint too.
            xr.holster_hints({raised,std::nullopt});frame();
            assert(xr.holster_hint_layers==5);
            const auto raised_quad=holster_quad();assert(raised_quad && std::fabs(raised_quad->pose.position.y-1.36f)<.02f);
            // Reproduce a genuine stale hint: the head drops to the hip while the old hip hint is still published.
            xr.holster_hints({hip,std::nullopt});frame();
            const auto layers_before=xr.holster_hint_layers;
            sim::control.head.position.y=1.05f;frame();
            assert(xr.holster_hint_layers==layers_before+1);   // legacy draws the stale icon near eye level
            const auto stale_quad=holster_quad();assert(stale_quad && std::fabs(stale_quad->pose.position.y-1.00f)<.02f);
            sim::control.head.position.y=1.65f;
            // Legacy A/B: the old unguarded layer draws the pale approach hip hint regardless of the hand guard.
            xr.holster_hints({hip_approach,std::nullopt});frame();
            assert(xr.holster_hint_layers==layers_before+2);
            const auto approach_quad=holster_quad();assert(approach_quad && std::fabs(approach_quad->size.width-.07f)<.005f && std::fabs(approach_quad->pose.position.z+.25f)<.02f);
            // Reproduce the bad real art: the foreign image IS composed into the gun icon and drawn.
            d2vr::game_art().folder(bad_dir);frame();
            assert(xr.slot_art_rejected==0);   // legacy skips the art checks
            const auto layers_bad=xr.holster_hint_layers;
            xr.holster_hints({hip,std::nullopt});frame();
            assert(xr.holster_hint_layers==layers_bad+1);
            const auto bad_quad2=holster_quad();assert(bad_quad2);
            const auto bad_icon=icon_pixels(*bad_quad2);assert(bad_icon.width==128 && !bad_icon.bytes.empty());
            assert(bad_icon.bytes!=good_icon.bytes);   // the icon content is the foreign artwork, not the pistol cutout
            std::filesystem::create_directories(art_root);
            write_icon_raw(art_root/"legacy_front_icon.rgba",front_icon);
            write_icon_raw(art_root/"legacy_near_icon.rgba",near_icon);
            write_icon_raw(art_root/"good_icon.rgba",good_icon);
            write_icon_raw(art_root/"legacy_bad_icon.rgba",bad_icon);
            assert(sim::summary.chain_ops_in_frame==0 && !sim::summary.protocol_errors);
            std::cout<<"legacy: front icon at ("<<bad_quad->pose.position.x<<','<<bad_quad->pose.position.y<<','<<bad_quad->pose.position.z<<") size="<<bad_quad->size.width
                     <<" -> next frame hip; near-eye icon at (0,1.63,-0.08) ~"<<near_deg<<" deg; close 0.34 m and raised 0.36 m yellow drawn; stale crouch drawn; white approach hip drawn; bad art draw layers="<<xr.holster_hint_layers<<" slot_art_rejected=0; bad icon != good icon\n";
        }
        d2vr::GameXr::legacy_holster_icon=false;
    }
    std::cout<<"PASS: holster gun icon reproduced (legacy: near-eye/close/raised/front one-frame/stale/pale approach/bad content) and fixed (general guard: approach hip drawn at hip within 0.32/0.28 m, +0.36 m forward hip rejected; pouch/Heart approach still drawn; 0.083 m near-eye, 0.34/0.72 m front, raised inside, stale and corrupt art rejected)\n";
    return 0;
}
