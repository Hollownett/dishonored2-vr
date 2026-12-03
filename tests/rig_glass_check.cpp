// Lab check of the glass layer's capture (src/rig_mask.hpp glass_mode, replay_glass) and of its copy (rig_mask_copy_source u3/u4) on WARP:
// an opaque wall (depth 0.3, reverse-Z), then translucent draws that write no depth in pass 38 of the paired mask's eye view: a world glass
// with model rows (0.6), a held glass (0.7), a glass behind the wall (0.1), a draw without rows (a particle, 0.8). The copy must give the
// glass depth where a replayed glass lies in front of the wall, 253 in the mask where it is held, 0 elsewhere, and zero the keys.
// Build: cl /nologo /std:c++17 /utf-8 /EHsc /W4 /WX /O2 /MD tests\rig_glass_check.cpp /Fe:build\rig_glass_check.exe /link d3d11.lib d3dcompiler.lib
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "../src/rig_mask.hpp"
#include <cstdio>
#pragma comment(lib,"d3d11.lib")
#pragma comment(lib,"d3dcompiler.lib")
using Microsoft::WRL::ComPtr;
static int failures=0;
#define CHECK(x) do {if(!(x)) {std::printf("FAIL line %d: %s\n",__LINE__,#x);++failures;}} while(0)
constexpr UINT N=64;

int main() {
    ComPtr<ID3D11Device> dev;ComPtr<ID3D11DeviceContext> c;
    if(FAILED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&dev,nullptr,&c))) {std::printf("FAIL: WARP device\n");return 2;}
    const auto compile=[&](const char* src,const char* target) {ComPtr<ID3DBlob> b,e;
        if(FAILED(D3DCompile(src,std::strlen(src),nullptr,nullptr,nullptr,"main",target,0,0,&b,&e))) {std::printf("FAIL compile: %s\n",e?static_cast<const char*>(e->GetBufferPointer()):"");++failures;}
        return b;};
    D3D11_TEXTURE2D_DESC t{};t.Width=t.Height=N;t.MipLevels=t.ArraySize=1;t.SampleDesc.Count=1;t.Format=DXGI_FORMAT_R32_TYPELESS;t.BindFlags=D3D11_BIND_DEPTH_STENCIL|D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> depth,colour,rig,glass;dev->CreateTexture2D(&t,nullptr,&depth);
    D3D11_DEPTH_STENCIL_VIEW_DESC dv{};dv.Format=DXGI_FORMAT_D32_FLOAT;dv.ViewDimension=D3D11_DSV_DIMENSION_TEXTURE2D;ComPtr<ID3D11DepthStencilView> dsv;dev->CreateDepthStencilView(depth.Get(),&dv,&dsv);
    D3D11_SHADER_RESOURCE_VIEW_DESC sv{};sv.Format=DXGI_FORMAT_R32_FLOAT;sv.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;sv.Texture2D.MipLevels=1;ComPtr<ID3D11ShaderResourceView> depth_srv;dev->CreateShaderResourceView(depth.Get(),&sv,&depth_srv);
    t.Format=DXGI_FORMAT_R8G8B8A8_UNORM;t.BindFlags=D3D11_BIND_RENDER_TARGET;dev->CreateTexture2D(&t,nullptr,&colour);ComPtr<ID3D11RenderTargetView> rtv;dev->CreateRenderTargetView(colour.Get(),nullptr,&rtv);
    t.BindFlags=D3D11_BIND_UNORDERED_ACCESS;t.Format=DXGI_FORMAT_R8_UINT;dev->CreateTexture2D(&t,nullptr,&rig);t.Format=DXGI_FORMAT_R32_FLOAT;dev->CreateTexture2D(&t,nullptr,&glass);
    ComPtr<ID3D11UnorderedAccessView> rig_uav,glass_uav,count_uav;dev->CreateUnorderedAccessView(rig.Get(),nullptr,&rig_uav);dev->CreateUnorderedAccessView(glass.Get(),nullptr,&glass_uav);
    D3D11_BUFFER_DESC cd{};cd.ByteWidth=32;cd.BindFlags=D3D11_BIND_UNORDERED_ACCESS;cd.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;ComPtr<ID3D11Buffer> count,kb,cb;dev->CreateBuffer(&cd,nullptr,&count);
    D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};ud.Format=DXGI_FORMAT_R32_TYPELESS;ud.ViewDimension=D3D11_UAV_DIMENSION_BUFFER;ud.Buffer.NumElements=8;ud.Buffer.Flags=D3D11_BUFFER_UAV_FLAG_RAW;dev->CreateUnorderedAccessView(count.Get(),&ud,&count_uav);
    D3D11_BUFFER_DESC bd{};bd.ByteWidth=16;bd.BindFlags=D3D11_BIND_CONSTANT_BUFFER;dev->CreateBuffer(&bd,nullptr,&kb);bd.ByteWidth=32;dev->CreateBuffer(&bd,nullptr,&cb);
    static const char vs_src[]="cbuffer C:register(b0){float4 r;float4 z;};float4 main(uint i:SV_VertexID):SV_Position{const float2 q[6]={float2(0,0),float2(1,0),float2(0,1),float2(1,0),float2(1,1),float2(0,1)};"
        "const float2 u=q[i];return float4(lerp(r.x,r.z,u.x),lerp(r.y,r.w,u.y),z.x,1);}";
    static const char ps_src[]="float4 main():SV_Target{return float4(1,0,1,.5);}";
    const auto vb=compile(vs_src,"vs_5_0"),pb=compile(ps_src,"ps_5_0"),kc=compile(d2vr::rig_mask_copy_source,"cs_5_0");if(failures) return 2;
    ComPtr<ID3D11VertexShader> vs;ComPtr<ID3D11PixelShader> ps;ComPtr<ID3D11ComputeShader> copy;
    dev->CreateVertexShader(vb->GetBufferPointer(),vb->GetBufferSize(),nullptr,&vs);dev->CreatePixelShader(pb->GetBufferPointer(),pb->GetBufferSize(),nullptr,&ps);dev->CreateComputeShader(kc->GetBufferPointer(),kc->GetBufferSize(),nullptr,&copy);
    D3D11_DEPTH_STENCIL_DESC ds{};ds.DepthEnable=TRUE;ds.DepthWriteMask=D3D11_DEPTH_WRITE_MASK_ALL;ds.DepthFunc=D3D11_COMPARISON_GREATER;ComPtr<ID3D11DepthStencilState> opaque,alpha;dev->CreateDepthStencilState(&ds,&opaque);
    ds.DepthWriteMask=D3D11_DEPTH_WRITE_MASK_ZERO;ds.DepthFunc=D3D11_COMPARISON_GREATER_EQUAL;dev->CreateDepthStencilState(&ds,&alpha);
    D3D11_RASTERIZER_DESC rd{};rd.FillMode=D3D11_FILL_SOLID;rd.CullMode=D3D11_CULL_NONE;rd.DepthClipEnable=TRUE;ComPtr<ID3D11RasterizerState> rs;dev->CreateRasterizerState(&rd,&rs);
    const D3D11_VIEWPORT vp{0,0,float(N),float(N),0,1};c->RSSetViewports(1,&vp);c->RSSetState(rs.Get());c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->VSSetShader(vs.Get(),nullptr,0);c->PSSetShader(ps.Get(),nullptr,0);c->VSSetConstantBuffers(0,1,cb.GetAddressOf());
    const auto draw=[](ID3D11DeviceContext* x,const d2vr::RigMask::DrawArgs& a) noexcept {x->Draw(a.count,a.start);};
    const auto targets=[](ID3D11DeviceContext* x,UINT n,ID3D11RenderTargetView* const* r,ID3D11DepthStencilView* d) noexcept {x->OMSetRenderTargets(n,r,d);};
    d2vr::RigMask::glass_pane_max=0;   // these quads (6 vertices) are glass objects; the pane rule is checked at the end
    static_assert(d2vr::RigMask::glass_is_pane(6,false,36) && d2vr::RigMask::glass_is_pane(36,false,36) && !d2vr::RigMask::glass_is_pane(37,false,36));
    static_assert(!d2vr::RigMask::glass_is_pane(6,true,36) && !d2vr::RigMask::glass_is_pane(6,false,0));   // held glass and knob 0: never a pane
    d2vr::RigMask::enabled=true;d2vr::RigMask::view=0;d2vr::RigMask::paired=true;d2vr::RigMask::paired_view[0]=7;
    // what: 0 opaque, 1 world glass (rows), 2 held glass, 3 no rows (a particle), 4 a body item; x0..x1, y0..y1 in pixels (y down)
    const auto quad=[&](int what,UINT x0,UINT y0,UINT x1,UINT y1,float z,int pass=38) {
        const float k[8]{x0*2.f/N-1,1-y0*2.f/N,x1*2.f/N-1,1-y1*2.f/N,z,0,0,0};c->UpdateSubresource(cb.Get(),0,nullptr,k,0,0);
        c->OMSetDepthStencilState(what?alpha.Get():opaque.Get(),0);
        d2vr::RigMask::Scope scope(c.Get(),7,what?pass:20);
        if(what==1 || what==2 || what==4) d2vr::RigMask::glass_rows();
        if(what==2) d2vr::RigMask::mark_held();
        if(what==4) d2vr::RigMask::mark_body_item();
        const d2vr::RigMask::DrawArgs a{2,6,1,0,0,0};draw(c.Get(),a);scope.after(a,draw,targets);
        ID3D11PixelShader* now{};c->PSGetShader(&now,nullptr,nullptr);CHECK(now==ps.Get());if(now) now->Release();   // the engine's state again
        ID3D11DepthStencilState* st{};UINT ref{};c->OMGetDepthStencilState(&st,&ref);CHECK(st==(what?alpha.Get():opaque.Get()));if(st) st->Release();
    };
    std::vector<float> g(N*N);std::vector<std::uint8_t> m(N*N);std::uint32_t n[8]{};
    const auto render=[&] {
        ID3D11RenderTargetView* r[1]{rtv.Get()};c->OMSetRenderTargets(1,r,dsv.Get());c->ClearDepthStencilView(dsv.Get(),D3D11_CLEAR_DEPTH,0.f,0);
        quad(0,0,0,N,48,.3f);            // the wall: rows 0..47 (below it: sky)
        quad(1,0,0,32,32,.6f);           // world glass, top left
        quad(2,32,0,64,16,.7f);          // held glass, top right
        quad(1,32,16,64,32,.1f);         // behind the wall: nothing
        quad(3,0,32,32,48,.8f);          // no model rows: nothing
        quad(1,0,48,32,64,.4f,33);       // world glass before the sky, the depth+alpha pass
        quad(1,32,48,64,64,.5f,41);      // the distortion pass: nothing
        quad(4,32,32,64,48,.9f);         // an item on the body: nothing
        c->OMSetRenderTargets(0,nullptr,nullptr);
    };
    const auto take=[&] {   // FsrTaa's copy
        ComPtr<ID3D11ShaderResourceView> srv;ComPtr<ID3D11RenderTargetView> none;ComPtr<ID3D11UnorderedAccessView> keys,gkeys;
        const bool have=d2vr::RigMask::target(depth.Get(),srv,none,&keys,&gkeys);
        float k[4]{0,0,float(N),float(N)};d2vr::rig_mask_eps(DXGI_FORMAT_R32_FLOAT,k[0],k[1]);c->UpdateSubresource(kb.Get(),0,nullptr,k,0,0);
        const UINT zero[4]{};c->ClearUnorderedAccessViewUint(count_uav.Get(),zero);
        ID3D11ShaderResourceView* in[1]{depth_srv.Get()};ID3D11UnorderedAccessView* out[5]{rig_uav.Get(),count_uav.Get(),keys.Get(),gkeys.Get(),glass_uav.Get()},*no[5]{};ID3D11ShaderResourceView* nos[1]{};
        c->CSSetShader(copy.Get(),nullptr,0);c->CSSetShaderResources(0,1,in);c->CSSetUnorderedAccessViews(0,5,out,nullptr);c->CSSetConstantBuffers(0,1,kb.GetAddressOf());
        c->Dispatch(N/8,N/8,1);c->CSSetUnorderedAccessViews(0,5,no,nullptr);c->CSSetShaderResources(0,1,nos);
        const auto read=[&](ID3D11Resource* res,void* dst,UINT bpp,bool buffer) {
            ComPtr<ID3D11Resource> st;
            if(buffer) {D3D11_BUFFER_DESC d{};d.ByteWidth=32;d.Usage=D3D11_USAGE_STAGING;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;ComPtr<ID3D11Buffer> b;dev->CreateBuffer(&d,nullptr,&b);st=b;}
            else {D3D11_TEXTURE2D_DESC d{};static_cast<ID3D11Texture2D*>(res)->GetDesc(&d);d.Usage=D3D11_USAGE_STAGING;d.BindFlags=0;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;ComPtr<ID3D11Texture2D> x;dev->CreateTexture2D(&d,nullptr,&x);st=x;}
            c->CopyResource(st.Get(),res);D3D11_MAPPED_SUBRESOURCE mp{};if(FAILED(c->Map(st.Get(),0,D3D11_MAP_READ,0,&mp))) {CHECK(false);return;}
            if(buffer) std::memcpy(dst,mp.pData,32);else for(UINT y=0;y<N;++y) std::memcpy(static_cast<std::uint8_t*>(dst)+y*N*bpp,static_cast<const std::uint8_t*>(mp.pData)+y*mp.RowPitch,N*bpp);
            c->Unmap(st.Get(),0);};
        read(glass.Get(),g.data(),4,false);read(rig.Get(),m.data(),1,false);read(count.Get(),n,4,true);
        return have;
    };
    // expected glass depth at a pixel for mode 2 (all), 1 (held), 0 (off)
    const auto want=[](UINT x,UINT y,int mode) {return mode<1?0.f:y<16 && x>=32?.7f:mode<2?0.f:x<32 && y<32?.6f:x<32 && y>=48?.4f:0.f;};
    for(const int mode:{2,1,0,2}) {
        d2vr::RigMask::glass_mode=mode;render();const bool have=take();
        unsigned bad=0,bad_rig=0,texels=0,held=0;
        for(UINT y=0;y<N;++y) for(UINT x=0;x<N;++x) {const float w=want(x,y,mode);bad+=g[y*N+x]!=w;bad_rig+=m[y*N+x]!=(w==.7f?253:0);texels+=w>0;held+=w==.7f;}
        std::printf("mode %d: target %d, %u wrong glass texels, %u wrong mask texels, counted %u glass / %u held (want %u / %u)\n",mode,int(have),bad,bad_rig,n[4],n[5],texels,held);
        CHECK(mode==0 || have);CHECK(bad==0);CHECK(bad_rig==0);CHECK(n[4]==texels);CHECK(n[5]==held);
        CHECK(d2vr::RigMask::eye_had_glass(0)==(mode>0));CHECK(!d2vr::RigMask::eye_had_glass(1));
        take();unsigned left=0;for(const float v:g) left+=v!=0;CHECK(left==0);   // the copy zeroed the keys: a render without glass has none
        d2vr::RigMask::eye_had_glass(0);
    }
    d2vr::RigMask::glass_mode=2;d2vr::RigMask::glass_lens=true;render();take();   // a lens: all behaves as held
    {unsigned bad=0;for(UINT y=0;y<N;++y) for(UINT x=0;x<N;++x) bad+=g[y*N+x]!=want(x,y,1);CHECK(bad==0);}
    d2vr::RigMask::glass_lens=false;d2vr::RigMask::glass_pane_max=36;render();take();   // panes: world glass quads keep the depth behind them, held glass its own
    {unsigned bad=0;for(UINT y=0;y<N;++y) for(UINT x=0;x<N;++x) bad+=g[y*N+x]!=want(x,y,1);std::printf("panes: %u wrong glass texels (want only the held glass)\n",bad);CHECK(bad==0);}
    std::printf("status %s\n",d2vr::RigMask::glass_json().c_str());
    d2vr::RigMask::reset();
    std::printf("%s: rig_glass_check\n",failures?"FAILED":"PASS");return failures?1:0;
}
