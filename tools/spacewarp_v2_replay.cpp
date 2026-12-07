// Real-frame replay of Spacewarp v2 (2026-12-06, H3): runs the real v2 HLSL (src/spacewarp_v2.hpp) on a set saved with build/spacewarp-dump-v2-inputs
// (truth mode capture: `d2vr spacewarp capture N`) and scores the generated frame against the real next frame (-truth), with Fill's body-over-world
// rule (SpacewarpV2Params::body_fill) on and off.
//   spacewarp_v2_replay <dir> <prefix> [out dir]       prefix e.g. sw-truth-07-e0-   (files <prefix>source|truth|v2depth|v2rig|v2motion|v2glass|v2side .rgba/.json, v2params.bin)
// Scored: the mean |G-T| (0..255, RGB) and the share of px over 24 on three sets: HB = near a rig texel (hand, arm, held: 251-254; +-6 px) AND near the body (255, +-16 px)
// (a hand/weapon over the body), HW = near a rig texel and not near the body (a hand over the world), ALL. Writes <out>/<prefix>{off,on,truth}.ppm (RGB8) when an out dir is given.
// Formats: colour/truth 27 (RGBA8; sampled as sRGB) or 2 (RGBA32F, the lab), depth 41, rig/side 62, motion 10 (RGBA16F) or 2, glass 41.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "../src/spacewarp_v2.hpp"
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <type_traits>
#pragma comment(lib,"d3d11.lib")
#pragma comment(lib,"d3dcompiler.lib")
using Microsoft::WRL::ComPtr;
struct Img {unsigned w{},h{},fmt{};std::vector<char> d;bool ok{};};
static Img load(const std::string& base) {
    Img i;std::ifstream m(base+".json");if(!m) return i;std::string t((std::istreambuf_iterator<char>(m)),{});
    const auto num=[&](const char* k) {const auto p=t.find(k);return p==std::string::npos?0u:static_cast<unsigned>(std::strtoul(t.c_str()+p+std::strlen(k),nullptr,10));};
    i.w=num("\"width\":");i.h=num("\"height\":");i.fmt=num("\"format\":");
    std::ifstream f(base+".rgba",std::ios::binary);i.d.assign(std::istreambuf_iterator<char>(f),{});i.ok=i.w && i.h && !i.d.empty();return i;
}
static std::size_t bpp(unsigned f) {return f==62||f==61||f==63||f==64||f==65?1:f==10?8:f==2?16:4;}
int main(int argc,char** argv) {
    if(argc<3) {std::puts("usage: spacewarp_v2_replay <dir> <prefix> [out dir]");return 2;}
    const std::string pre=std::string(argv[1])+"\\"+argv[2],out=argc>3?argv[3]:"";
    try {
        const Img col=load(pre+"source"),tru=load(pre+"truth"),dep=load(pre+"v2depth"),rig=load(pre+"v2rig"),mot=load(pre+"v2motion"),gl=load(pre+"v2glass"),sd=load(pre+"v2side");
        if(!col.ok || !tru.ok || !dep.ok || !rig.ok) {std::printf("missing buffers: source %d truth %d v2depth %d v2rig %d (v2motion %d v2glass %d v2side %d optional)\n",col.ok,tru.ok,dep.ok,rig.ok,mot.ok,gl.ok,sd.ok);return 1;}
        d2vr::SpacewarpV2Params q{};{std::ifstream f(pre+"v2params.bin",std::ios::binary);std::vector<char> b((std::istreambuf_iterator<char>(f)),{});
            if(b.size()!=sizeof q) {std::printf("v2params.bin: %zu bytes, want %zu (built from another SpacewarpV2Params?)\n",b.size(),sizeof q);return 1;}std::memcpy(&q,b.data(),sizeof q);}
        ComPtr<ID3D11Device> dev;ComPtr<ID3D11DeviceContext> ctx;
        if(FAILED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&dev,nullptr,&ctx))) throw std::runtime_error("device");
        const auto tex=[&](const Img& im,DXGI_FORMAT f) {ComPtr<ID3D11ShaderResourceView> v;if(!im.ok) return v;D3D11_TEXTURE2D_DESC d{};d.Width=im.w;d.Height=im.h;d.MipLevels=d.ArraySize=1;d.Format=f;d.SampleDesc.Count=1;d.BindFlags=D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA s{im.d.data(),static_cast<UINT>(im.w*bpp(im.fmt)),0};ComPtr<ID3D11Texture2D> t;if(FAILED(dev->CreateTexture2D(&d,&s,&t))) throw std::runtime_error("texture");dev->CreateShaderResourceView(t.Get(),nullptr,&v);return v;};
        const bool f32=col.fmt==2;
        const auto cs=tex(col,f32?DXGI_FORMAT_R32G32B32A32_FLOAT:DXGI_FORMAT_R8G8B8A8_UNORM_SRGB),ds=tex(dep,DXGI_FORMAT_R32_FLOAT),rs=tex(rig,DXGI_FORMAT_R8_UINT),ms=tex(mot,mot.fmt==2?DXGI_FORMAT_R32G32B32A32_FLOAT:DXGI_FORMAT_R16G16B16A16_FLOAT),gs=tex(gl,DXGI_FORMAT_R32_FLOAT),ss=tex(sd,DXGI_FORMAT_R8_UINT);
        d2vr::SpacewarpV2 pass(dev.Get());
        const unsigned W=tru.w,H=tru.h;std::vector<std::vector<unsigned char>> res(2);   // RGB8 (or the float image * 255)
        for(int on=0;on<2;++on) {
            q.body_fill=on!=0;
            D3D11_TEXTURE2D_DESC d{};d.Width=W;d.Height=H;d.MipLevels=d.ArraySize=1;d.Format=f32?DXGI_FORMAT_R32G32B32A32_FLOAT:(q.encode_srgb?DXGI_FORMAT_R8G8B8A8_UNORM:DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);d.SampleDesc.Count=1;d.BindFlags=D3D11_BIND_RENDER_TARGET;
            ComPtr<ID3D11Texture2D> o;dev->CreateTexture2D(&d,nullptr,&o);ComPtr<ID3D11RenderTargetView> rtv;dev->CreateRenderTargetView(o.Get(),nullptr,&rtv);
            if(!pass.run(ctx.Get(),{cs.Get(),ds.Get(),ms.Get(),rs.Get(),dep.w,dep.h,gs.Get(),ss.Get(),nullptr},q,rtv.Get(),W,H)) throw std::runtime_error("pass.run refused");
            d.Usage=D3D11_USAGE_STAGING;d.BindFlags=0;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;ComPtr<ID3D11Texture2D> rb;dev->CreateTexture2D(&d,nullptr,&rb);ctx->CopyResource(rb.Get(),o.Get());
            D3D11_MAPPED_SUBRESOURCE m{};ctx->Map(rb.Get(),0,D3D11_MAP_READ,0,&m);res[on].resize(W*H*3);
            for(unsigned y=0;y<H;++y) for(unsigned x=0;x<W;++x) for(int c=0;c<3;++c) {const char* p=static_cast<const char*>(m.pData)+y*m.RowPitch+x*bpp(f32?2:27);
                res[on][(y*W+x)*3+c]=f32?static_cast<unsigned char>(std::clamp(reinterpret_cast<const float*>(p)[c]*255.f,0.f,255.f)):static_cast<unsigned char>(p[c]);}
            ctx->Unmap(rb.Get(),0);
        }
        std::vector<unsigned char> T(W*H*3);for(unsigned i=0;i<W*H;++i) for(int c=0;c<3;++c) T[i*3+c]=f32?static_cast<unsigned char>(std::clamp(reinterpret_cast<const float*>(tru.d.data())[i*4+c]*255.f,0.f,255.f)):static_cast<unsigned char>(tru.d[i*4+c]);
        // masks at the output size from the rig mask (depth size): rig = 251..254, body = 255, dilated by a separable box
        const auto dil=[&](const std::vector<unsigned char>& a,int r) {std::vector<unsigned char> t(W*H),b(W*H);
            for(unsigned y=0;y<H;++y) for(unsigned x=0;x<W;++x) {unsigned char v=0;for(int k=-r;k<=r && !v;++k) {const int xx=static_cast<int>(x)+k;if(xx>=0 && xx<static_cast<int>(W)) v=a[y*W+xx];}t[y*W+x]=v;}
            for(unsigned y=0;y<H;++y) for(unsigned x=0;x<W;++x) {unsigned char v=0;for(int k=-r;k<=r && !v;++k) {const int yy=static_cast<int>(y)+k;if(yy>=0 && yy<static_cast<int>(H)) v=t[yy*W+x];}b[y*W+x]=v;}return b;};
        std::vector<unsigned char> R(W*H),B(W*H);for(unsigned y=0;y<H;++y) for(unsigned x=0;x<W;++x) {const unsigned char k=static_cast<unsigned char>(rig.d[std::min(y*rig.h/H,rig.h-1)*rig.w+std::min(x*rig.w/W,rig.w-1)]);R[y*W+x]=k>=251 && k<=254;B[y*W+x]=k==255;}
        const auto dr=dil(R,6),db=dil(B,16);
        for(int on=0;on<2;++on) {unsigned n[3]{};double e[3]{};unsigned bad[3]{};
            for(unsigned i=0;i<W*H;++i) {int d=0;for(int c=0;c<3;++c) d+=std::abs(int(res[on][i*3+c])-int(T[i*3+c]));d/=3;
                const bool hb=dr[i] && db[i],hw=dr[i] && !db[i];for(int s=0;s<3;++s) if(s==2 || (s==0?hb:hw)) {++n[s];e[s]+=d;bad[s]+=d>24;}}
            std::printf("body_fill %s: hand-over-body px %u err %.3f bad %u | hand-over-world px %u err %.3f bad %u | all px %u err %.3f bad %u\n",on?"ON ":"OFF",n[0],n[0]?e[0]/n[0]:0.,bad[0],n[1],n[1]?e[1]/n[1]:0.,bad[1],n[2],n[2]?e[2]/n[2]:0.,bad[2]);}
        if(!out.empty()) {const auto ppm=[&](const char* tag,const std::vector<unsigned char>& im) {std::ofstream f(out+"\\"+argv[2]+tag+".ppm",std::ios::binary);f<<"P6\n"<<W<<" "<<H<<"\n255\n";f.write(reinterpret_cast<const char*>(im.data()),static_cast<std::streamsize>(im.size()));};ppm("off",res[0]);ppm("on",res[1]);ppm("truth",T);}
        return 0;
    } catch(const std::exception& e) {std::printf("error: %s\n",e.what());return 1;}
}
