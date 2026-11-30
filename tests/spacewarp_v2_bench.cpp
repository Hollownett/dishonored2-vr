// GPU time of spacewarp v1 (src/spacewarp_pass.hpp) and v2 (src/spacewarp_v2.hpp) on the real adapter (the one with the most dedicated
// memory, not WARP): one eye at a 2016 x 2224 render and output, an exact rig mask (a hand 254 and a held bar 253 near the camera, the
// player's body 255 at the bottom), a slanted wall, a mover with motion vectors, and a fast hand step (~60 px holes). Median and p90 of
// 200 timed runs per case (timestamp queries around run()), after a warm-up.
// Build and run: build\check-one.cmd spacewarp_v2_bench (no other build script needed).
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "../src/spacewarp_v2.hpp"
#include <dxgi1_6.h>
#include <algorithm>
#include <cstdio>
#include <functional>
#include <vector>
#pragma comment(lib,"d3d11.lib")
#pragma comment(lib,"d3dcompiler.lib")
#pragma comment(lib,"dxgi.lib")
using Microsoft::WRL::ComPtr;

int main() {
    ComPtr<IDXGIFactory1> factory;if(FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {std::puts("no DXGI factory");return 1;}
    ComPtr<IDXGIAdapter1> best;SIZE_T best_mem=0;DXGI_ADAPTER_DESC1 best_desc{};
    for(UINT i=0;;++i) {
        ComPtr<IDXGIAdapter1> a;if(factory->EnumAdapters1(i,&a)==DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC1 d{};a->GetDesc1(&d);if(d.Flags&DXGI_ADAPTER_FLAG_SOFTWARE) continue;
        if(d.DedicatedVideoMemory>best_mem) {best_mem=d.DedicatedVideoMemory;best=a;best_desc=d;}
    }
    if(!best) {std::puts("no hardware adapter");return 1;}
    std::wprintf(L"adapter: %ls (%llu MB)\n",best_desc.Description,static_cast<unsigned long long>(best_mem>>20));
    ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> context;
    if(FAILED(D3D11CreateDevice(best.Get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context))) {std::puts("no device");return 1;}
    const unsigned W=2016,H=2224;
    // tangents +-1: texel x at tan -1 + 2 (x + .5) / W
    const auto tx=[&](unsigned x) {return -1+2*(x+.5)/W;};const auto ty=[&](unsigned y) {return 1-2*(y+.5)/H;};
    std::vector<unsigned char> colour(W*H*4),rig(W*H,0);std::vector<float> depth(W*H);std::vector<std::uint16_t> motion(W*H*4,0);
    const auto half=[](float f) {if(f==0) return std::uint16_t{0};std::uint32_t x;std::memcpy(&x,&f,4);
        return static_cast<std::uint16_t>(((x>>16)&0x8000u)|(static_cast<std::uint32_t>(static_cast<int>((x>>23)&0xff)-112)<<10)|((x&0x7fffffu)>>13));};
    for(unsigned y=0;y<H;++y) for(unsigned x=0;x<W;++x) {
        const unsigned i=y*W+x;const double a=tx(x),b=ty(y);
        double dist=3/(1+.2*a+.1*b);unsigned char m=0;   // a slanted wall
        if(b>.75) dist=0;                                   // sky at the top
        if(a>.1 && a<.45 && b<-.1 && b>-.45) {dist=.5;m=254;}            // the hand
        if(a>-.2 && a<.12 && b<-.18 && b>-.24) {dist=.55;m=253;}         // a held bar (a blade)
        if(b<-.7) {dist=.8;m=255;}                                         // the player's body at the bottom
        const bool mover=a>-.6 && a<-.35 && b>.1 && b<.4 && m==0;if(mover) dist=2.2;
        depth[i]=dist>0?static_cast<float>(1/dist):0.f;rig[i]=m;
        colour[i*4]=static_cast<unsigned char>(x*7);colour[i*4+1]=static_cast<unsigned char>(y*5);colour[i*4+2]=static_cast<unsigned char>(m?255:40);colour[i*4+3]=255;
        if(mover) {motion[i*4]=half(.04f);motion[i*4+3]=half(12.f);}
    }
    const auto tex=[&](DXGI_FORMAT f,const void* data,unsigned bpp,UINT bind) {
        D3D11_TEXTURE2D_DESC d{};d.Width=W;d.Height=H;d.MipLevels=d.ArraySize=1;d.Format=f;d.SampleDesc.Count=1;d.BindFlags=bind;
        D3D11_SUBRESOURCE_DATA s{data,W*bpp,0};ComPtr<ID3D11Texture2D> t;device->CreateTexture2D(&d,data?&s:nullptr,&t);return t;
    };
    const auto srv=[&](ID3D11Texture2D* t,DXGI_FORMAT f) {D3D11_SHADER_RESOURCE_VIEW_DESC v{};v.Format=f;v.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;v.Texture2D.MipLevels=1;
        ComPtr<ID3D11ShaderResourceView> s;device->CreateShaderResourceView(t,&v,&s);return s;};
    const auto ct=tex(DXGI_FORMAT_R8G8B8A8_TYPELESS,colour.data(),4,D3D11_BIND_SHADER_RESOURCE),dt=tex(DXGI_FORMAT_R32_FLOAT,depth.data(),4,D3D11_BIND_SHADER_RESOURCE);
    const auto mt=tex(DXGI_FORMAT_R16G16B16A16_FLOAT,motion.data(),8,D3D11_BIND_SHADER_RESOURCE),rt=tex(DXGI_FORMAT_R8_UINT,rig.data(),1,D3D11_BIND_SHADER_RESOURCE);
    const auto out=tex(DXGI_FORMAT_R8G8B8A8_TYPELESS,nullptr,4,D3D11_BIND_RENDER_TARGET);
    const auto cs=srv(ct.Get(),DXGI_FORMAT_R8G8B8A8_UNORM_SRGB),ds=srv(dt.Get(),DXGI_FORMAT_R32_FLOAT),ms=srv(mt.Get(),DXGI_FORMAT_R16G16B16A16_FLOAT),rs=srv(rt.Get(),DXGI_FORMAT_R8_UINT);
    ComPtr<ID3D11RenderTargetView> rtv;{D3D11_RENDER_TARGET_VIEW_DESC r{};r.Format=DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;r.ViewDimension=D3D11_RTV_DIMENSION_TEXTURE2D;device->CreateRenderTargetView(out.Get(),&r,&rtv);}

    const auto time=[&](const char* name,const std::function<void()>& run) {
        D3D11_QUERY_DESC qd{D3D11_QUERY_TIMESTAMP_DISJOINT,0},qt{D3D11_QUERY_TIMESTAMP,0};
        std::vector<double> ms_;
        for(int i=0;i<230;++i) {
            ComPtr<ID3D11Query> dj,t0,t1;device->CreateQuery(&qd,&dj);device->CreateQuery(&qt,&t0);device->CreateQuery(&qt,&t1);
            context->Begin(dj.Get());context->End(t0.Get());run();context->End(t1.Get());context->End(dj.Get());
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT d{};UINT64 a{},b{};
            while(context->GetData(dj.Get(),&d,sizeof d,0)!=S_OK) {}
            while(context->GetData(t0.Get(),&a,sizeof a,0)!=S_OK) {}
            while(context->GetData(t1.Get(),&b,sizeof b,0)!=S_OK) {}
            if(i>=30 && !d.Disjoint) ms_.push_back(static_cast<double>(b-a)*1000./static_cast<double>(d.Frequency));
        }
        std::sort(ms_.begin(),ms_.end());
        std::printf("%-44s median %.3f ms  p90 %.3f ms (one eye, %u runs)\n",name,ms_[ms_.size()/2],ms_[ms_.size()*9/10],static_cast<unsigned>(ms_.size()));
    };
    // shared motion: camera 1 cm right, hand 3 cm right (a ~60 px hole at 0.5 m), the play space still, movers at half their motion
    const std::array<double,3> palm0{.14,-.14,-.5};
    d2vr::SpacewarpPass v1(device.Get());d2vr::SpacewarpV2 v2(device.Get());
    d2vr::SpacewarpParams p1{};p1.source_tan=p1.target_tan={-1,1,1,-1};p1.m10=0;p1.m11=1;p1.c={.01,0,0};p1.depth_jitter={.3,-.2};
    p1.hand_on={true,false};p1.hand[0].t={.03,0,0};p1.palm[0]={palm0[0],palm0[1],palm0[2],.25};p1.rest_on=true;p1.motion_share=.5;
    p1.weapon[0]={-.05,-.11,-.55,.1,-.11,-.55,.04};
    p1.body_on=true;p1.body_up={0,1,0};p1.body_axis={0,-1.2,-.6};
    d2vr::SpacewarpInputs in1{cs.Get(),ds.Get(),ms.Get(),rs.Get(),W,H};in1.rig_body=true;
    for(int warm=0;warm<3;++warm) time("(warm-up: GPU clocks)",[&] {v1.run(context.Get(),in1,p1,rtv.Get(),W,H);});
    time("v1 (rig mask, body rule)",[&] {v1.run(context.Get(),in1,p1,rtv.Get(),W,H);});
    {   // v1 as production runs it (v1545+ defaults): + the previous frame (carry, held far part), stereo and temporal fill, hand skeleton
        d2vr::SpacewarpParams q=p1;d2vr::SpacewarpInputs in=in1;
        in.prev_depth=ds.Get();in.prev_width=W;in.prev_height=H;in.prev_colour=cs.Get();in.other_colour=cs.Get();in.other_depth=ds.Get();in.other_width=W;in.other_height=H;
        q.prev_on=true;q.prev_tan=q.prev_colour_tan={-1,1,1,-1};q.prev_m10=0;q.prev_m11=1;q.carry_on=true;q.temporal_fill=true;q.near_scenery=true;
        q.stereo_fill=true;q.other_from_source.t={-.064,0,0};q.other_tan=q.other_colour_tan={-1,1,1,-1};q.other_m10=0;q.other_m11=1;
        q.hand_joints_on={true,false};for(unsigned j=0;j<16;++j) q.hand_joint[0][j]={palm0[0]+.01*(j%4),palm0[1]+.01*(j/4),palm0[2]};
        time("v1 production-like (+prev, stereo, temporal)",[&] {v1.run(context.Get(),in,q,rtv.Get(),W,H);});
    }
    d2vr::SpacewarpV2Params p2{};p2.source_tan=p2.target_tan={-1,1,1,-1};p2.m10=0;p2.m11=1;p2.c={.01,0,0};p2.jitter={.3,-.2};
    p2.hand_on={true,false};p2.hand[0].t={.03,0,0};p2.palm[0]=palm0;p2.tip[0]={.1,-.11,-.55};p2.tip_on={true,false};p2.motion_share=.5;
    p2.elbow_at[0]={.3,-.4,-.3,1};p2.body_on=true;p2.body_up={0,1,0};p2.body_axis={0,-1.2,-.6};
    p2.torso_on=true;p2.torso_step={.005,0,0};p2.torso_rho=.5;p2.torso_pelvis_h=.9;p2.torso_neck_h=1.4;
    p2.legs_on=true;p2.legs_local=true;
    for(unsigned i=0;i<8;++i) {p2.leg_point[i]={(i<4?-.1:.1),-.3-.2*(i%4),-.7+.05*(i%4),i%4==3?0.:.1};p2.leg_step[i]={.01,0,0};}
    const d2vr::SpacewarpV2Inputs in2{cs.Get(),ds.Get(),ms.Get(),rs.Get(),W,H};
    time("v2 (pull-push, arm blend, body rule)",[&] {v2.run(context.Get(),in2,p2,rtv.Get(),W,H);});
    {d2vr::SpacewarpV2Params q=p2;q.pull_push=false;time("v2 without pull-push",[&] {v2.run(context.Get(),in2,q,rtv.Get(),W,H);});}
    {d2vr::SpacewarpV2Params q=p2;q.body_on=false;time("v2 without the body rule",[&] {v2.run(context.Get(),in2,q,rtv.Get(),W,H);});}
    return 0;
}
