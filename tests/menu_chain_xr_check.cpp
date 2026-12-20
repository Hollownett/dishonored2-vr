// v1784 game-sim check: the real GameXr + simulated OpenXR runtime, no headset.
//
// Reproduces the post-1739 wheel freeze path and checks the fix in the actual GameXr state machine:
//   1. default: wheel open >3 s + 7 quick cycles -> zero menu-chain creates/destroys (the old 3 s fuse is gone);
//   2. build/menu-sleep A/B: the old timer destroys the three menu chains on the first gameplay frame, wakes them on a
//      wheel open and destroys them 3 s after the wake on the first gameplay frame (the old freeze cycle);
//   3. on-demand give-way: with a live swapchain limit (simulated runtime), creating a new surface retires ONE idle
//      menu chain and retries successfully; the retired surface is woken/recreated (retiring another idle chain) when
//      it is actually needed (VR Settings opens), and the menu chain is submitted as a real layer.
//
// cl /nologo /std:c++17 /EHsc /W4 /WX /O2 /MT /Ithird_party/minhook/include /Ithird_party/openxr/include /Ithird_party/imgui tests\menu_chain_xr_check.cpp
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
// The shared GameXr header carries pre-existing clang-only warnings (getenv deprecation / two -Wshadow names) that
// tools/build-msvc.cmd's /WX path raises only under clang-cl; this test is not the place to change them. MSVC builds
// are unaffected (guarded by __clang__).
#if defined(__clang__)
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#pragma clang diagnostic ignored "-Wshadow"
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include "../src/game_xr.hpp"
#include "../src/simulated_xr.hpp"
#include <cassert>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;
namespace sim=d2vr::simxr;

static bool has_field(const std::string& json,const char* key,long long value) {
    return json.find(std::string("\"")+key+"\":"+std::to_string(value))!=std::string::npos;
}
static bool has_text(const std::string& json,const std::string& text) {return json.find(text)!=std::string::npos;}
static ComPtr<ID3D11Texture2D> texture(ID3D11Device* device,unsigned size,unsigned char r,unsigned char g,unsigned char b) {
    std::vector<unsigned char> pixels(static_cast<std::size_t>(size)*size*4);
    for(std::size_t i=0;i<pixels.size();i+=4) {pixels[i]=r;pixels[i+1]=g;pixels[i+2]=b;pixels[i+3]=255;}
    D3D11_TEXTURE2D_DESC desc{};desc.Width=desc.Height=size;desc.MipLevels=desc.ArraySize=1;
    desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;desc.SampleDesc.Count=1;
    D3D11_SUBRESOURCE_DATA data{pixels.data(),size*4,0};ComPtr<ID3D11Texture2D> out;
    assert(SUCCEEDED(device->CreateTexture2D(&desc,&data,&out)));return out;
}
static ComPtr<ID3D11Texture2D> wheel_texture(ID3D11Device* device) {   // as the game's captured wheel movie: typeless + SRV, opaque grey
    D3D11_TEXTURE2D_DESC desc{};desc.Width=desc.Height=64;desc.MipLevels=desc.ArraySize=1;desc.SampleDesc.Count=1;
    desc.Format=DXGI_FORMAT_R8G8B8A8_TYPELESS;desc.BindFlags=D3D11_BIND_SHADER_RESOURCE;
    std::vector<unsigned char> grey(64*64*4,200);for(std::size_t i=3;i<grey.size();i+=4) grey[i]=255;
    D3D11_SUBRESOURCE_DATA data{grey.data(),64*4,0};ComPtr<ID3D11Texture2D> out;
    assert(SUCCEEDED(device->CreateTexture2D(&desc,&data,&out)));return out;
}

int main() {
    ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> context;D3D_FEATURE_LEVEL level{};
    assert(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,&level,&context)));
    auto left=texture(device.Get(),64,23,147,81),right=texture(device.Get(),64,98,34,231),wheel=wheel_texture(device.Get());
    auto make_frame=[&](d2vr::GameXr& xr) {
        return [&](bool gameplay,bool wheel_open,bool settings_available=true) {
            if(wheel_open) xr.world_ui(wheel.Get(),1,false,930);
            if(xr.tracking_views()) {const auto& views=*xr.tracking_views();xr.record_rendered_eye(0,views[0].fov);xr.record_rendered_eye(1,views[1].fov);}
            xr.present(left.Get(),right.Get(),1.6f,1.6f,gameplay,false,settings_available);
        };
    };

    // 1. Default: the old wheel sequence (including a >3 s wheel) no longer arms or fires any menu-chain timer.
    {   sim::configure(device.Get());
        d2vr::GameXr xr(device.Get(),64,64,DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,nullptr,true,true,true,true,1,{}, {},true,&sim::dispatch);
        auto frame=make_frame(xr);
        frame(true,false);frame(true,false);
        // Warm the world-UI chain once (a wheel opens it), then close it; record the baseline.
        frame(false,true);frame(false,true);xr.world_ui(nullptr,0);frame(true,false);
        assert(xr.chain_create_events>0 && !sim::summary.protocol_errors);
        const auto creates0=xr.chain_create_events,destroys0=xr.chain_destroy_events;
        // A wheel held >3 s: in v1739 this woke all three chains and the first gameplay frame destroyed them 3 s later.
        frame(false,true);Sleep(3100);frame(false,true);xr.world_ui(nullptr,0);frame(true,false);frame(true,false);
        const auto mc1=xr.menu_chains_json_();
        assert(has_field(mc1,"sleeps",0) && has_field(mc1,"give_ways",0) && has_field(mc1,"timer_sleep",0));
        assert(has_text(mc1,"\"asleep\":[0,0,0]"));
        // Seven quick open/close cycles.
        for(int k=0;k<7;++k) {frame(true,false);frame(false,true);frame(false,true);xr.world_ui(nullptr,0);frame(true,false);}
        const auto mc2=xr.menu_chains_json_();
        assert(xr.chain_create_events==creates0 && xr.chain_destroy_events==destroys0);
        assert(has_field(mc2,"sleeps",0) && has_field(mc2,"give_ways",0) && has_text(mc2,"\"asleep\":[0,0,0]"));
        assert(sim::summary.chain_ops_in_frame==0);
        std::cout<<"default: cycle creates="<<(xr.chain_create_events-creates0)<<" destroys="<<(xr.chain_destroy_events-destroys0)
                 <<" menu="<<mc2<<"\n";
    }

    // 2. build/menu-sleep A/B: the old timer runs again: first gameplay destroys; wheel wakes; 3 s later the first gameplay
    //    frame destroys again (the exact old freeze cycle).
    {   sim::configure(device.Get());
        d2vr::GameXr::menu_chain_sleep=true;
        {   d2vr::GameXr xr(device.Get(),64,64,DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,nullptr,true,true,true,true,1,{}, {},true,&sim::dispatch);
            auto frame=make_frame(xr);
            const auto destroys_start=xr.chain_destroy_events;
            frame(true,false);   // first gameplay: never-used chains have used=woke=0 -> old timer destroys all three
            const auto mc1=xr.menu_chains_json_();
            assert(has_field(mc1,"timer_sleep",1) && has_field(mc1,"sleeps",3) && has_text(mc1,"\"asleep\":[1,1,1]"));
            assert(xr.chain_destroy_events-destroys_start>=3);
            // Wheel opens: old wake-all behavior wakes and recreates all three.
            frame(false,true);frame(false,true);
            const auto mc2=xr.menu_chains_json_();
            assert(has_field(mc2,"sleeps",3) && has_text(mc2,"\"asleep\":[0,0,0]"));
            assert(xr.chain_create_events>0);
            // Hold the wheel >3 s: menus_idle=false, so the timer cannot fire while the wheel is open...
            Sleep(3100);frame(false,true);
            const auto mc3=xr.menu_chains_json_();
            assert(has_field(mc3,"sleeps",3) && has_text(mc3,"\"asleep\":[0,0,0]"));
            // ...then the first gameplay frame after close destroys all three at once (old deferred deadline).
            xr.world_ui(nullptr,0);frame(true,false);
            const auto mc4=xr.menu_chains_json_();
            assert(has_field(mc4,"sleeps",6) && has_text(mc4,"\"asleep\":[1,1,1]"));
            assert(xr.chain_destroy_events-destroys_start>=6);
            std::cout<<"A/B timer: sleeps=6 destroys="<<(xr.chain_destroy_events-destroys_start)<<"\n";
        }
        d2vr::GameXr::menu_chain_sleep=false;
    }

    // 3. On-demand give-way with a real live swapchain limit: creating world UI at the limit retires one idle menu chain and
    //    succeeds; opening VR Settings recreates the retired chain (retiring another idle menu chain) and draws it.
    {   sim::configure(device.Get());
        d2vr::GameXr xr(device.Get(),64,64,DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,nullptr,true,true,true,true,1,{}, {},true,&sim::dispatch);
        auto frame=make_frame(xr);
        frame(true,false);frame(true,false);
        const auto base_live=sim::chains.size();
        sim::control.live_chain_limit=static_cast<unsigned>(base_live);
        // Creating the world UI chain at the live limit: give-way retires settings (idle, never used, not needed in gameplay).
        xr.world_ui(wheel.Get(),1,false,930);frame(true,false);
        const auto mc1=xr.menu_chains_json_();
        assert(sim::control.chain_limit_refusals>=1);
        assert(has_field(mc1,"give_ways",1) && has_field(mc1,"give_way_failures",0) && has_field(mc1,"give_way_retry_failures",0));
        assert(has_text(mc1,"\"asleep\":[1,0,0]"));
        assert(sim::chains.size()==base_live);   // one chain retired, the world UI chain created
        assert(sim::summary.chain_ops_in_frame==0);
        // A following gameplay frame does not wake or retire anything else.
        frame(true,false);
        assert(has_field(xr.menu_chains_json_(),"give_ways",1));
        // Close world UI, ask for VR Settings: first frame opens it after prepare_overlays; second frame wakes settings,
        // hits the limit again, retires controls (idle), retries and draws the settings panel.
        xr.world_ui(nullptr,0);
        const auto settings_layers0=xr.settings_world_layers;
        xr.open_vr_menu();
        frame(true,false);
        assert(xr.settings_open());
        frame(true,false);
        const auto mc2=xr.menu_chains_json_();
        assert(has_field(mc2,"give_ways",2) && has_field(mc2,"give_way_failures",0) && has_field(mc2,"give_way_retry_failures",0));
        assert(has_text(mc2,"\"asleep\":[0,1,0]"));   // settings recreated, controls retired
        assert(xr.settings_world_layers>settings_layers0);
        assert(sim::chains.size()==base_live);
        assert(sim::summary.chain_ops_in_frame==0 && !sim::summary.protocol_errors);
        std::cout<<"give-way: menu="<<mc2<<" settings_layers="<<xr.settings_world_layers<<"\n";
    }

    std::cout<<"PASS: GameXr + simulated XR menu-chain freeze fix (default wheel = 0 churn; build/menu-sleep = old timer; on-demand give-way + wake + settings layer)\n";
    return 0;
}
