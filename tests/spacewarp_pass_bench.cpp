// GPU time of the spacewarp pass (src/spacewarp_pass.hpp) on the real adapter: one eye at the headset sizes of plan sections 18/20
// (render 1672 x 1800, output 2496 x 2688), a synthetic scene with a near "hand" block moving over a far wall, the options off and on
// (2026-11-29: the edge gather costs every output pixel up to 27 loads before its early-out). Prints the median ms of 60 runs per case.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "../src/spacewarp_pass.hpp"
#include <algorithm>
#include <cstdio>
#include <vector>
#pragma comment(lib,"d3d11.lib")
#pragma comment(lib,"d3dcompiler.lib")
using Microsoft::WRL::ComPtr;

int main() {
    ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> context;
    if(FAILED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context))) {std::puts("no hardware device");return 1;}
    const unsigned W=1672,H=1800,OW=2496,OH=2688;
    std::vector<unsigned char> colour(W*H*4);std::vector<float> depth(W*H);
    for(unsigned y=0;y<H;++y) for(unsigned x=0;x<W;++x) {
        const unsigned i=y*W+x;const bool hand=x>W/3 && x<W/2 && y>H/2;   // a near block (0.5 m) over a wall (3 m)
        depth[i]=hand?1/.5f:1/3.f;colour[i*4]=static_cast<unsigned char>(x*7);colour[i*4+1]=static_cast<unsigned char>(y*5);colour[i*4+2]=hand?255:40;colour[i*4+3]=255;
    }
    const auto tex=[&](DXGI_FORMAT f,const void* data,unsigned w,unsigned h,unsigned bpp,UINT bind) {
        D3D11_TEXTURE2D_DESC d{};d.Width=w;d.Height=h;d.MipLevels=d.ArraySize=1;d.Format=f;d.SampleDesc.Count=1;d.BindFlags=bind;
        D3D11_SUBRESOURCE_DATA s{data,w*bpp,0};ComPtr<ID3D11Texture2D> t;device->CreateTexture2D(&d,data?&s:nullptr,&t);return t;
    };
    const auto ct=tex(DXGI_FORMAT_R8G8B8A8_UNORM,colour.data(),W,H,4,D3D11_BIND_SHADER_RESOURCE),dt=tex(DXGI_FORMAT_R32_FLOAT,depth.data(),W,H,4,D3D11_BIND_SHADER_RESOURCE);
    const auto out=tex(DXGI_FORMAT_R8G8B8A8_UNORM,nullptr,OW,OH,4,D3D11_BIND_RENDER_TARGET);
    ComPtr<ID3D11ShaderResourceView> cs,ds;device->CreateShaderResourceView(ct.Get(),nullptr,&cs);device->CreateShaderResourceView(dt.Get(),nullptr,&ds);
    ComPtr<ID3D11RenderTargetView> rtv;device->CreateRenderTargetView(out.Get(),nullptr,&rtv);
    d2vr::SpacewarpPass pass(device.Get());
    d2vr::SpacewarpInputs in{cs.Get(),ds.Get(),nullptr,nullptr,W,H};
    const auto time_case=[&](const char* name,d2vr::SpacewarpParams p) {
        p.source_tan=p.target_tan={-1,1,1,-1};p.m10=0;p.m11=1;p.hand_on={true,false};p.hand[0].t={.02,0,0};p.palm[0]={-.15,-.4,-.5,.25};
        p.rig_near=.5;p.rest_on=true;p.soft_edges=true;p.sharp_resample=true;
        D3D11_QUERY_DESC qd{D3D11_QUERY_TIMESTAMP_DISJOINT,0},qt{D3D11_QUERY_TIMESTAMP,0};
        std::vector<double> ms;
        for(int run=0;run<70;++run) {
            ComPtr<ID3D11Query> dj,t0,t1;device->CreateQuery(&qd,&dj);device->CreateQuery(&qt,&t0);device->CreateQuery(&qt,&t1);
            context->Begin(dj.Get());context->End(t0.Get());pass.run(context.Get(),in,p,rtv.Get(),OW,OH);context->End(t1.Get());context->End(dj.Get());
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT d{};UINT64 a{},b{};
            while(context->GetData(dj.Get(),&d,sizeof d,0)!=S_OK) {}
            while(context->GetData(t0.Get(),&a,sizeof a,0)!=S_OK) {}
            while(context->GetData(t1.Get(),&b,sizeof b,0)!=S_OK) {}
            if(run>=10 && !d.Disjoint) ms.push_back(double(b-a)*1000./double(d.Frequency));
        }
        std::sort(ms.begin(),ms.end());
        std::printf("%-28s median %.3f ms  p90 %.3f ms (one eye, %u runs)\n",name,ms[ms.size()/2],ms[ms.size()*9/10],static_cast<unsigned>(ms.size()));
    };
    d2vr::SpacewarpParams base{};
    for(int warm=0;warm<4;++warm) time_case("(warm-up: GPU clocks)",base);   // 2026-11-29: the first cases ran at a low boost clock
    time_case("edge gather off",base);
    d2vr::SpacewarpParams gather{};gather.edge_gather=true;time_case("edge gather on",gather);
    d2vr::SpacewarpParams all{};all.edge_gather=true;all.carry_fix=true;all.forearm=true;time_case("gather + carry fix + forearm",all);
    // 2026-11-29 (v1545 defaults): the hand skeleton, then the hole fills - the other eye's image (6.4 cm to the right, the same pictures)
    // and this eye's previous real frame (the same pictures): their marches run only where a texel is empty or refused
    d2vr::SpacewarpParams skel=all;skel.hand_joints_on={true,false};
    for(unsigned j=0;j<16;++j) skel.hand_joint[0][j]={-.15+.01*(j%4),-.4+.01*(j/4),-.5};
    time_case("+ hand skeleton",skel);
    in.other_colour=cs.Get();in.other_depth=ds.Get();in.other_width=W;in.other_height=H;
    d2vr::SpacewarpParams stereo=skel;stereo.stereo_fill=true;stereo.other_from_source.t={-.064,0,0};
    stereo.other_tan=stereo.other_colour_tan={-1,1,1,-1};stereo.other_m10=0;stereo.other_m11=1;
    time_case("+ stereo fill",stereo);
    in.prev_depth=ds.Get();in.prev_width=W;in.prev_height=H;in.prev_colour=cs.Get();
    d2vr::SpacewarpParams temporal=stereo;temporal.prev_on=true;temporal.prev_tan=temporal.prev_colour_tan={-1,1,1,-1};temporal.prev_m10=0;temporal.prev_m11=1;
    temporal.carry_on=true;temporal.temporal_fill=true;temporal.near_scenery=true;
    time_case("+ temporal fill + near scenery",temporal);
    return 0;
}
