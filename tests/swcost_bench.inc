// GPU cost of spacewarp v2 in a production-like scene (2026-12-04, user: v1601 costs fps on VD and Steam Link): two hands drawn from
// their skeletons (curled grip on a held bar in hand 0), forearms to off-screen elbows, the body, a glass bottle in front of a slanted
// wall, a mover, a 1 cm walk step and 3 cm hand steps. Built twice: swcost_v1598.cpp (HEAD's shader) and swcost_v1601.cpp (this tree).
#include <dxgi1_6.h>
#include <tlhelp32.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <vector>
#pragma comment(lib,"d3d11.lib")
#pragma comment(lib,"d3dcompiler.lib")
#pragma comment(lib,"dxgi.lib")
using Microsoft::WRL::ComPtr;
namespace {
// never bench while the user plays (2026-12-04: a bench run hit their Steam Link session)
bool game_running() {
    const HANDLE h=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0);if(h==INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W e{};e.dwSize=sizeof e;bool found=false;
    for(BOOL ok=Process32FirstW(h,&e);ok;ok=Process32NextW(h,&e)) if(_wcsicmp(e.szExeFile,L"Dishonored2.exe")==0) {found=true;break;}
    CloseHandle(h);return found;
}
struct V {double x,y,z;};
V operator-(V a,V b) {return {a.x-b.x,a.y-b.y,a.z-b.z};}
V operator+(V a,V b) {return {a.x+b.x,a.y+b.y,a.z+b.z};}
V operator*(V a,double s) {return {a.x*s,a.y*s,a.z*s};}
double dot(V a,V b) {return a.x*b.x+a.y*b.y+a.z*b.z;}
double seg(V p,V a,V b) {const V ab=b-a;const double u=std::clamp(dot(p-a,ab)/std::max(dot(ab,ab),1e-12),0.,1.);const V d=p-(a+ab*u);return std::sqrt(dot(d,d));}
struct Hand {V j[16];V elbow;};
// wrist, thumb 01/02/end, index/medium/ring/pinky 01/03/end; the hand lies in a plane at depth z (fingers up), curl: fingertips toward the camera
Hand make_hand(V wrist,double mirror,double curl,V elbow) {
    Hand h{};h.j[0]=wrist;h.elbow=elbow;
    const auto at=[&](double x,double y,double dz) {return V{wrist.x+mirror*x,wrist.y+y,wrist.z+dz};};
    h.j[1]=at(-.03,.02,0);h.j[2]=at(-.05,.05,.005);h.j[3]=at(-.065,.075,.01+curl*.5);
    const double xs[4]{-.03,-.01,.01,.03};
    for(int f=0;f<4;++f) {h.j[4+3*f]=at(xs[f],.08,0);h.j[5+3*f]=at(xs[f],.08+.045*(1-curl*.6),.02*curl);h.j[6+3*f]=at(xs[f],.08+.08*(1-curl),.035*curl);}
    return h;
}
double bone(const Hand& h,V p) {
    double best=1e9;
    for(int f=0;f<5;++f) {V a=h.j[0];for(int k=0;k<3;++k) {const V c=h.j[1+3*f+k];best=std::min(best,seg(p,a,c)-(k==0?(f==0?.02:.028):.015));a=c;}}
    return std::min(best,seg(p,h.j[0],h.elbow)-.04);
}
}
int main() {
    if(game_running()) {std::puts("Dishonored2.exe is running: bench stopped");return 2;}
    ComPtr<IDXGIFactory1> factory;if(FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {std::puts("no DXGI factory");return 1;}
    ComPtr<IDXGIAdapter1> best;SIZE_T best_mem=0;DXGI_ADAPTER_DESC1 best_desc{};
    for(UINT i=0;;++i) {
        ComPtr<IDXGIAdapter1> a;if(factory->EnumAdapters1(i,&a)==DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC1 d{};a->GetDesc1(&d);if(d.Flags&DXGI_ADAPTER_FLAG_SOFTWARE) continue;
        if(d.DedicatedVideoMemory>best_mem) {best_mem=d.DedicatedVideoMemory;best=a;best_desc=d;}
    }
    if(!best) {std::puts("no hardware adapter");return 1;}
    std::wprintf(L"adapter: %ls, shader v%d\n",best_desc.Description,SWV);
    ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> context;
    if(FAILED(D3D11CreateDevice(best.Get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context))) {std::puts("no device");return 1;}
    const unsigned W=2268,H=2432;
    const auto tx=[&](unsigned x) {return -1+2*(x+.5)/W;};const auto ty=[&](unsigned y) {return 1-2*(y+.5)/H;};
    // SWCOST_OVERLAP=1: the worst case for the skeleton fill, hand 1 in front of hand 0 on screen (reference files get the suffix -overlap)
    const bool overlap=std::getenv("SWCOST_OVERLAP") && std::getenv("SWCOST_OVERLAP")[0]=='1';
    if(overlap) std::puts("case: hands overlapping on screen (hand 1 in front of hand 0)");
    const Hand h0=make_hand({.16,-.30,-.50},1,.8,{.45,-.75,-.20}),h1=overlap?make_hand({.15,-.29,-.40},-1,.15,{.30,-.75,-.15}):std::getenv("SWCOST_APART")?make_hand({-.62,-.28,-.42},-1,.15,{-.85,-.75,-.15}):make_hand({-.18,-.28,-.42},-1,.15,{-.45,-.75,-.15});   // SWCOST_APART=1: the hands far apart on screen (HandHole not dispatched)
    const V bar_a{.06,-.24,-.515},bar_b{.40,-.16,-.53};   // the held bar through hand 0's grip (a sword hilt and blade)
    std::vector<unsigned char> colour(W*H*4),rig(W*H,0),side(W*H,0);std::vector<float> depth(W*H),glass(W*H,0);std::vector<std::uint16_t> motion(W*H*4,0);
    const auto half=[](float f) {if(f==0) return std::uint16_t{0};std::uint32_t x;std::memcpy(&x,&f,4);
        return static_cast<std::uint16_t>(((x>>16)&0x8000u)|(static_cast<std::uint32_t>(static_cast<int>((x>>23)&0xff)-112)<<10)|((x&0x7fffffu)>>13));};
    unsigned counts[5]{};
    for(unsigned y=0;y<H;++y) for(unsigned x=0;x<W;++x) {
        const unsigned i=y*W+x;const double a=tx(x),b=ty(y);const V r{a,b,-1};
        double dist=3/(1+.2*a+.1*b);unsigned char m=0,sd=0;
        if(b>.8) dist=0;
        const bool mover=a>-.75 && a<-.5 && b>.2 && b<.5;if(mover) dist=2.2;
        if(b<-.85) {dist=.8;m=255;}
        // nearest rig surface along the ray: each hand at its wrist depth (+ its curl), the bar on its line
        const auto try_hand=[&](const Hand& h,unsigned char) {for(double z=-h.j[0].z-.04;z<=-h.j[0].z+.02;z+=.005) {const V p=r*z;if(bone(h,p)<=0) return z;}return 0.;};
        if(const double z=try_hand(h0,1);z>0 && (dist==0 || z<dist)) {dist=z;m=254;++counts[0];}
        if(const double z=try_hand(h1,2);z>0 && (dist==0 || z<dist)) {dist=z;m=254;++counts[1];}
        {const double z=.52;const V p=r*z;if(seg(p,bar_a,bar_b)<=.018 && (dist==0 || z<dist)) {dist=z;m=253;sd=1;++counts[2];}}
        const bool bottle=a>-.45 && a<-.2 && b>-.2 && b<.35 && m==0;if(bottle) {glass[i]=1.f/1.2f;++counts[3];}
        if(mover && m==0) ++counts[4];
        depth[i]=dist>0?static_cast<float>(1/dist):0.f;rig[i]=m;side[i]=sd;
        colour[i*4]=static_cast<unsigned char>(x*7);colour[i*4+1]=static_cast<unsigned char>(y*5);colour[i*4+2]=static_cast<unsigned char>(m?255:40);colour[i*4+3]=255;
        if(mover && m==0) {motion[i*4]=half(.04f);motion[i*4+3]=half(12.f);}
    }
    std::printf("texels: hand0 %.1f%% hand1 %.1f%% bar %.1f%% glass %.1f%% mover %.1f%%\n",100.*counts[0]/(W*H),100.*counts[1]/(W*H),100.*counts[2]/(W*H),100.*counts[3]/(W*H),100.*counts[4]/(W*H));
    const auto tex=[&](DXGI_FORMAT f,const void* data,unsigned bpp,UINT bind) {
        D3D11_TEXTURE2D_DESC d{};d.Width=W;d.Height=H;d.MipLevels=d.ArraySize=1;d.Format=f;d.SampleDesc.Count=1;d.BindFlags=bind;
        D3D11_SUBRESOURCE_DATA s{data,W*bpp,0};ComPtr<ID3D11Texture2D> t;device->CreateTexture2D(&d,data?&s:nullptr,&t);return t;
    };
    const auto srv=[&](ID3D11Texture2D* t,DXGI_FORMAT f) {D3D11_SHADER_RESOURCE_VIEW_DESC v{};v.Format=f;v.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;v.Texture2D.MipLevels=1;
        ComPtr<ID3D11ShaderResourceView> s;device->CreateShaderResourceView(t,&v,&s);return s;};
    const auto ct=tex(DXGI_FORMAT_R8G8B8A8_TYPELESS,colour.data(),4,D3D11_BIND_SHADER_RESOURCE),dt=tex(DXGI_FORMAT_R32_FLOAT,depth.data(),4,D3D11_BIND_SHADER_RESOURCE);
    const auto mt=tex(DXGI_FORMAT_R16G16B16A16_FLOAT,motion.data(),8,D3D11_BIND_SHADER_RESOURCE),rt=tex(DXGI_FORMAT_R8_UINT,rig.data(),1,D3D11_BIND_SHADER_RESOURCE);
    const auto gt=tex(DXGI_FORMAT_R32_FLOAT,glass.data(),4,D3D11_BIND_SHADER_RESOURCE),st=tex(DXGI_FORMAT_R8_UINT,side.data(),1,D3D11_BIND_SHADER_RESOURCE);
    const auto out=tex(DXGI_FORMAT_R8G8B8A8_TYPELESS,nullptr,4,D3D11_BIND_RENDER_TARGET);
    const auto cs=srv(ct.Get(),DXGI_FORMAT_R8G8B8A8_UNORM_SRGB),ds=srv(dt.Get(),DXGI_FORMAT_R32_FLOAT),ms=srv(mt.Get(),DXGI_FORMAT_R16G16B16A16_FLOAT),rs=srv(rt.Get(),DXGI_FORMAT_R8_UINT);
    const auto gs=srv(gt.Get(),DXGI_FORMAT_R32_FLOAT),ss=srv(st.Get(),DXGI_FORMAT_R8_UINT);
    ComPtr<ID3D11RenderTargetView> rtv;{D3D11_RENDER_TARGET_VIEW_DESC r{};r.Format=DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;r.ViewDimension=D3D11_RTV_DIMENSION_TEXTURE2D;device->CreateRenderTargetView(out.Get(),&r,&rtv);}
    const auto time=[&](const char* name,const std::function<void()>& run) {
        if(game_running()) {std::puts("Dishonored2.exe is running: bench stopped");std::exit(2);}
        D3D11_QUERY_DESC qd{D3D11_QUERY_TIMESTAMP_DISJOINT,0},qt{D3D11_QUERY_TIMESTAMP,0};
        std::vector<double> ms_;
        for(int i=0;i<330;++i) {
            ComPtr<ID3D11Query> dj,t0,t1;device->CreateQuery(&qd,&dj);device->CreateQuery(&qt,&t0);device->CreateQuery(&qt,&t1);
            context->Begin(dj.Get());context->End(t0.Get());run();context->End(t1.Get());context->End(dj.Get());
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT d{};UINT64 a{},b{};
            while(context->GetData(dj.Get(),&d,sizeof d,0)!=S_OK) {}
            while(context->GetData(t0.Get(),&a,sizeof a,0)!=S_OK) {}
            while(context->GetData(t1.Get(),&b,sizeof b,0)!=S_OK) {}
            if(i>=30 && !d.Disjoint) ms_.push_back(static_cast<double>(b-a)*1000./static_cast<double>(d.Frequency));
        }
        std::sort(ms_.begin(),ms_.end());
        std::printf("%-40s median %.3f ms  p10 %.3f  p90 %.3f  p99 %.3f (one eye)\n",name,ms_[ms_.size()/2],ms_[ms_.size()/10],ms_[ms_.size()*9/10],ms_[ms_.size()*99/100]);
    };
    d2vr::SpacewarpV2 v2(device.Get());
    d2vr::SpacewarpV2Params p{};p.source_tan=p.target_tan={-1,1,1,-1};p.m10=0;p.m11=1;p.c={.01,0,0};p.jitter={.3,-.2};
    p.hand_on={true,true};p.hand[0].t={.03,0,0};p.hand[1].t={-.02,.02,0};
    const auto a3=[](V v) {return std::array<double,3>{v.x,v.y,v.z};};
    const V pc0=(h0.j[0]+h0.j[10])*.5,pc1=(h1.j[0]+h1.j[10])*.5;   // the palm centres (wrist -> middle knuckle)
    p.palm[0]=a3(pc0);p.palm[1]=a3(pc1);p.tip[0]=a3(bar_b);p.tip_on={true,false};
    p.elbow_at[0]={h0.elbow.x,h0.elbow.y,h0.elbow.z,1};p.elbow_at[1]={h1.elbow.x,h1.elbow.y,h1.elbow.z,1};
    p.motion_share=.5;p.body_on=true;p.body_up={0,1,0};p.body_axis={0,-1.2,-.6};
    p.torso_on=true;p.torso_step={.005,0,0};p.torso_rho=.5;p.torso_pelvis_h=.9;p.torso_neck_h=1.4;p.legs_on=true;p.legs_local=true;
    for(unsigned i=0;i<8;++i) {p.leg_point[i]={(i<4?-.1:.1),-.3-.2*(i%4),-.7+.05*(i%4),i%4==3?0.:.1};p.leg_step[i]={.01,0,0};}
    d2vr::SpacewarpV2Inputs in{cs.Get(),ds.Get(),ms.Get(),rs.Get(),W,H,gs.Get(),ss.Get()};
    for(int warm=0;warm<3;++warm) time("(warm-up: GPU clocks)",[&] {v2.run(context.Get(),in,p,rtv.Get(),W,H);});
#if SWV==1598
    time("v1598",[&] {v2.run(context.Get(),in,p,rtv.Get(),W,H);});
    {auto q=p;q.hand[0].t={.06,0,0};q.hand[1].t={-.04,.04,0};time("v1598, fast hands (6 cm)",[&] {v2.run(context.Get(),in,q,rtv.Get(),W,H);});}
    time("v1598",[&] {v2.run(context.Get(),in,p,rtv.Get(),W,H);});
#else
    for(unsigned s=0;s<2;++s) for(unsigned j=0;j<16;++j) p.hand_joint[s][j]=a3((s?h1:h0).j[j]);
    p.prev_colour_tan={-1,1,1,-1};
    d2vr::SpacewarpV2Inputs vin=in;vin.prev_colour=cs.Get();
    const auto with=[&](bool vote,bool sd,bool fill,bool wrist) {auto q=p;q.glass_vote=vote;q.skel_side=sd;q.skel_fill=fill;q.skel_wrist=wrist;
#ifdef SWV_SELF
        q.body_fill=!std::getenv("SWCOST_NO_BODYFILL");   // 2026-12-06 (H3): SWCOST_NO_BODYFILL=1 = the body fill rule off
        q.self_occlusion=!std::getenv("SWCOST_NO_SELF");   // v1602: SWCOST_NO_SELF=1 = the knob off
#endif
#ifdef SWV_STRIPS
        q.glass_strips=!std::getenv("SWCOST_NO_STRIPS");   // v1603: SWCOST_NO_STRIPS=1 = the knob off
#endif
#ifdef SWV_HOLE
        q.skel_hole=!std::getenv("SWCOST_NO_HOLE");   // 2026-12-05: SWCOST_NO_HOLE=1 = the HandHole pass off
#else
        q.skel_hole=false;   // the older variants never had the pass
#endif
        return q;};
    {const auto q=with(false,false,false,false);time("v1601, all new off",[&] {v2.run(context.Get(),in,q,rtv.Get(),W,H);});}
    {const auto q=with(true,false,false,false);time("v1601, glass vote",[&] {v2.run(context.Get(),vin,q,rtv.Get(),W,H);});}
    {const auto q=with(false,true,false,false);time("v1601, skeleton side",[&] {v2.run(context.Get(),in,q,rtv.Get(),W,H);});}
    {const auto q=with(false,false,true,false);time("v1601, skeleton fill",[&] {v2.run(context.Get(),in,q,rtv.Get(),W,H);});}
    {const auto q=with(false,false,false,true);time("v1601, skeleton wrist",[&] {v2.run(context.Get(),in,q,rtv.Get(),W,H);});}
    {const auto q=with(true,true,true,true);time("v1601, all on (production)",[&] {v2.run(context.Get(),vin,q,rtv.Get(),W,H);});}
    {auto q=with(true,true,true,true);q.hand[0].t={.06,0,0};q.hand[1].t={-.04,.04,0};time("v1601 all on, fast hands (6 cm)",[&] {v2.run(context.Get(),vin,q,rtv.Get(),W,H);});}
    {const auto q=with(false,false,false,false);time("v1601, all new off (again)",[&] {v2.run(context.Get(),in,q,rtv.Get(),W,H);});}
    // per stage: a timestamp after each (SpacewarpV2::mark), medians of 200 runs
    struct Prof {ID3D11Device* d;ID3D11DeviceContext* c;std::vector<std::pair<const char*,ComPtr<ID3D11Query>>> q;};
    const auto profile=[&](const char* title,const d2vr::SpacewarpV2Params& q,const d2vr::SpacewarpV2Inputs& vi) {
        if(game_running()) {std::puts("Dishonored2.exe is running: bench stopped");std::exit(2);}
        Prof pr{device.Get(),context.Get(),{}};v2.mark_ctx=&pr;
        v2.mark=[](void* ctx,const char* name) {auto& f=*static_cast<Prof*>(ctx);D3D11_QUERY_DESC qt{D3D11_QUERY_TIMESTAMP,0};ComPtr<ID3D11Query> t;f.d->CreateQuery(&qt,&t);f.c->End(t.Get());f.q.emplace_back(name,t);};
        std::vector<std::pair<const char*,std::vector<double>>> acc;
        for(int i=0;i<230;++i) {
            pr.q.clear();D3D11_QUERY_DESC qd{D3D11_QUERY_TIMESTAMP_DISJOINT,0},qt{D3D11_QUERY_TIMESTAMP,0};ComPtr<ID3D11Query> dj,t0;device->CreateQuery(&qd,&dj);device->CreateQuery(&qt,&t0);
            context->Begin(dj.Get());context->End(t0.Get());v2.run(context.Get(),vi,q,rtv.Get(),W,H);context->End(dj.Get());
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT d{};while(context->GetData(dj.Get(),&d,sizeof d,0)!=S_OK) {}
            UINT64 prev{};while(context->GetData(t0.Get(),&prev,sizeof prev,0)!=S_OK) {}
            if(i<30 || d.Disjoint) continue;
            for(std::size_t k=0;k<pr.q.size();++k) {UINT64 t{};while(context->GetData(pr.q[k].second.Get(),&t,sizeof t,0)!=S_OK) {}
                if(acc.size()<=k) acc.emplace_back(pr.q[k].first,std::vector<double>{});acc[k].second.push_back(static_cast<double>(t-prev)*1000./static_cast<double>(d.Frequency));prev=t;}
        }
        v2.mark=nullptr;double total=0;std::printf("%s:\n",title);
        for(auto& [n,v]:acc) {std::sort(v.begin(),v.end());total+=v[v.size()/2];std::printf("   %-10s %.3f ms\n",n,v[v.size()/2]);}
        std::printf("   %-10s %.3f ms\n","sum",total);
    };
    // identity: the output must stay bit-identical across optimisations (SWCOST_WRITE_REF=1 writes build/swcost-ref-<case>.bin, otherwise compare)
    const auto ident=[&](const char* name,const d2vr::SpacewarpV2Params& q,const d2vr::SpacewarpV2Inputs& vi) {
        D3D11_TEXTURE2D_DESC sd{};out->GetDesc(&sd);sd.Usage=D3D11_USAGE_STAGING;sd.BindFlags=0;sd.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> stg;device->CreateTexture2D(&sd,nullptr,&stg);
        v2.run(context.Get(),vi,q,rtv.Get(),W,H);context->CopyResource(stg.Get(),out.Get());
        D3D11_MAPPED_SUBRESOURCE mp{};context->Map(stg.Get(),0,D3D11_MAP_READ,0,&mp);
        std::vector<unsigned char> img(static_cast<std::size_t>(W)*H*4);
        for(unsigned y=0;y<H;++y) std::memcpy(&img[static_cast<std::size_t>(y)*W*4],static_cast<unsigned char*>(mp.pData)+static_cast<std::size_t>(y)*mp.RowPitch,W*4);
        context->Unmap(stg.Get(),0);
        char path[128];std::snprintf(path,sizeof path,"build/swcost-ref-%s%s.bin",name,overlap?"-overlap":"");
        const char* w=std::getenv("SWCOST_WRITE_REF");
        if(w && w[0]=='1') {if(FILE* f=std::fopen(path,"wb")) {std::fwrite(img.data(),1,img.size(),f);std::fclose(f);std::printf("identity %s: reference written\n",name);}return;}
        FILE* f=std::fopen(path,"rb");if(!f) {std::printf("identity %s: NO REFERENCE\n",name);return;}
        std::vector<unsigned char> ref(img.size());const std::size_t n=std::fread(ref.data(),1,ref.size(),f);std::fclose(f);
        if(n!=ref.size()) {std::printf("identity %s: reference size mismatch\n",name);return;}
        std::size_t diff=0;int mx=0;
        for(std::size_t i=0;i<img.size();i+=4) {int m=0;for(int c=0;c<4;++c) m=std::max(m,std::abs(int(img[i+c])-int(ref[i+c])));if(m) ++diff;mx=std::max(mx,m);}
        std::printf("identity %s: %zu differing pixels, max channel diff %d\n",name,diff,mx);
    };
    ident("allon",with(true,true,true,true),vin);
    ident("alloff",with(false,false,false,false),in);
    {auto q=with(true,true,true,true);q.hand[0].t={.06,0,0};q.hand[1].t={-.04,.04,0};ident("fast",q,vin);}
    profile("stages, all new off",with(false,false,false,false),in);
    profile("stages, all on",with(true,true,true,true),vin);
    {   // the vote switched on with a glass texture that holds no glass texel: what its tile list and Resolve's THROUGH check cost
        const std::vector<float> none(static_cast<std::size_t>(W)*H,0.f);const auto g0=tex(DXGI_FORMAT_R32_FLOAT,none.data(),4,D3D11_BIND_SHADER_RESOURCE);const auto g0s=srv(g0.Get(),DXGI_FORMAT_R32_FLOAT);
        d2vr::SpacewarpV2Inputs v0=vin;v0.glass=g0s.Get();
        profile("stages, all on, glass texture without glass",with(true,true,true,true),v0);
        profile("stages, vote off, glass texture without glass",with(false,true,true,true),v0);
    }
    // 2026-12-05 (v1603): the GLASS-HEAVY case. ~30 % of the screen is glass/THROUGH (two panes at 1.2 m in front of the 3 m wall), several edges, a tinted band across pane A, the
    // target camera 2 cm to the side (the glass moves 17 px, the wall 7), the previous real frame a camera step of 2.38 cm away (glass 20 px, wall 8) so the vote finds the wall
    // THROUGH the glass. Colour = a block hash (4 px blocks) of the wall's coordinates times the pane's tint, the previous frame likewise. SWCOST_GLASS=0 skips the case.
    if(!(std::getenv("SWCOST_GLASS") && std::getenv("SWCOST_GLASS")[0]=='0')) {
        const auto hash=[](unsigned x,unsigned y,unsigned c) {unsigned h=x*374761393u+y*668265263u+c*2147483647u;h=(h^(h>>13))*1274126177u;h^=h>>16;return static_cast<double>(h&255u)/255.;};
        const auto srgb=[](double v) {return static_cast<unsigned char>(255.*std::pow(std::clamp(v,0.,1.),1/2.2)+.5);};
        const int SG=20,SW=8;   // the previous frame's shifts (px) of the glass and the wall
        const auto pane=[&](int x,int y) {   // the glass in the CURRENT frame's pixels: 0 none, 1 pane A, 2 the band across pane A, 3 pane B
            const double a=tx(static_cast<unsigned>(std::clamp(x,0,static_cast<int>(W)-1))),b=ty(static_cast<unsigned>(std::clamp(y,0,static_cast<int>(H)-1)));
            if(a>-.9 && a<-.3 && b>-.7 && b<.6) return (b>-.1 && b<.2)?2:1;
            if(a>.25 && a<.7 && b>-.5 && b<.4) return 3;
            return 0;
        };
        const double tint[4][3]{{1,1,1},{.6,.75,.5},{.35,.5,.8},{.6,.75,.5}};
        std::vector<unsigned char> colour2(W*H*4),prev2(W*H*4);std::vector<float> glass2(W*H,0);unsigned gcount=0;
        for(unsigned y=0;y<H;++y) for(unsigned x=0;x<W;++x) {
            const unsigned i=y*W+x;const int gp=rig[i]==0 && !(motion[i*4+3])?pane(static_cast<int>(x),static_cast<int>(y)):0;
            if(gp) {glass2[i]=1.f/1.2f;++gcount;}
            const int pp=pane(static_cast<int>(x)-SG,static_cast<int>(y));   // the previous frame: the glass shifted SG
            const int pg=(rig[i]==0 && !(motion[i*4+3]))?pp:0;
            for(unsigned c=0;c<3;++c) {
                const double cur=hash(x>>2,y>>2,c)*(gp?tint[gp][c]:1.),prv=hash((x-SW)>>2,y>>2,c)*(pg?tint[pg][c]:1.);
                colour2[i*4+c]=srgb(cur);prev2[i*4+c]=srgb(prv);
            }
            if(rig[i]) {colour2[i*4]=colour2[i*4+1]=colour2[i*4+2]=250;}   // the rig (hands, bar): a light grip colour
            colour2[i*4+3]=prev2[i*4+3]=255;
        }
        std::printf("glass-heavy case: %.1f %% of the screen is glass\n",100.*gcount/(W*H));
        const auto c2=tex(DXGI_FORMAT_R8G8B8A8_TYPELESS,colour2.data(),4,D3D11_BIND_SHADER_RESOURCE),p2=tex(DXGI_FORMAT_R8G8B8A8_TYPELESS,prev2.data(),4,D3D11_BIND_SHADER_RESOURCE),g2=tex(DXGI_FORMAT_R32_FLOAT,glass2.data(),4,D3D11_BIND_SHADER_RESOURCE);
        const auto c2s=srv(c2.Get(),DXGI_FORMAT_R8G8B8A8_UNORM_SRGB),p2s=srv(p2.Get(),DXGI_FORMAT_R8G8B8A8_UNORM_SRGB),g2s=srv(g2.Get(),DXGI_FORMAT_R32_FLOAT);
        d2vr::SpacewarpV2Inputs gin{c2s.Get(),ds.Get(),ms.Get(),rs.Get(),W,H,g2s.Get(),ss.Get()};gin.prev_colour=p2s.Get();
        const auto gq=[&](bool vote,bool strips) {auto q=with(vote,true,true,true);q.c={.02,0,0};q.prev_world.t={.0238095,0,0};q.glass_strips=strips;return q;};
        const auto count=[&](const char* what) {   // the THROUGH texels and the tiles with a tint, of the last run
            D3D11_TEXTURE2D_DESC wd{};v2.words()->GetDesc(&wd);wd.Usage=D3D11_USAGE_STAGING;wd.BindFlags=0;wd.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
            ComPtr<ID3D11Texture2D> stg;device->CreateTexture2D(&wd,nullptr,&stg);context->CopyResource(stg.Get(),v2.words());
            D3D11_MAPPED_SUBRESOURCE mp{};context->Map(stg.Get(),0,D3D11_MAP_READ,0,&mp);size_t through=0;
            for(unsigned y=0;y<H;++y) {const unsigned* row=reinterpret_cast<const unsigned*>(static_cast<const unsigned char*>(mp.pData)+static_cast<size_t>(y)*mp.RowPitch);for(unsigned x=0;x<W;++x) through+=(row[x]&32u)!=0;}
            context->Unmap(stg.Get(),0);
            std::printf("   (%s: %.1f %% THROUGH texels)\n",what,100.*static_cast<double>(through)/(W*H));
        };
        const auto image=[&](const d2vr::SpacewarpV2Params& q) {   // the output of one run
            D3D11_TEXTURE2D_DESC sd{};out->GetDesc(&sd);sd.Usage=D3D11_USAGE_STAGING;sd.BindFlags=0;sd.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
            ComPtr<ID3D11Texture2D> stg;device->CreateTexture2D(&sd,nullptr,&stg);
            v2.run(context.Get(),gin,q,rtv.Get(),W,H);context->CopyResource(stg.Get(),out.Get());
            D3D11_MAPPED_SUBRESOURCE mp{};context->Map(stg.Get(),0,D3D11_MAP_READ,0,&mp);std::vector<unsigned char> img(static_cast<size_t>(W)*H*4);
            for(unsigned y=0;y<H;++y) std::memcpy(&img[static_cast<size_t>(y)*W*4],static_cast<unsigned char*>(mp.pData)+static_cast<size_t>(y)*mp.RowPitch,W*4);
            context->Unmap(stg.Get(),0);return img;
        };
        const auto on=image(gq(true,true));count("strips on");const auto off=image(gq(true,false));count("strips off");const auto novote=image(gq(false,false));
        size_t d1=0,d2=0;for(size_t i=0;i<on.size();i+=4) {d1+=std::memcmp(&on[i],&off[i],3)!=0;d2+=std::memcmp(&off[i],&novote[i],3)!=0;}
        std::printf("   (pixels: strips on vs off %zu differ, vote on vs off %zu differ)\n",d1,d2);
        for(int rep=0;rep<2;++rep) {
            {const auto q=gq(true,true);time("glass-heavy, all on, strips on",[&] {v2.run(context.Get(),gin,q,rtv.Get(),W,H);});}
            {const auto q=gq(true,false);time("glass-heavy, all on, strips off",[&] {v2.run(context.Get(),gin,q,rtv.Get(),W,H);});}
            {const auto q=gq(false,false);time("glass-heavy, all on, vote off",[&] {v2.run(context.Get(),gin,q,rtv.Get(),W,H);});}
        }
        profile("stages, glass-heavy, strips on",gq(true,true),gin);
        profile("stages, glass-heavy, strips off",gq(true,false),gin);
        profile("stages, glass-heavy, vote off",gq(false,false),gin);
    }
    // 2026-12-05 (v1603, held glass vote): a near held bottle (50 cm, ~14 % of the screen, mask 253 where the glass copy marks it) while walking: the camera 2 cm, the hand with it, the previous
    // real frame a step of 2.38 cm away; the wall behind the bottle is what the vote finds. SWCOST_HELD=0 skips the case.
    if(!(std::getenv("SWCOST_HELD") && std::getenv("SWCOST_HELD")[0]=='0')) {
        const auto hash=[](unsigned x,unsigned y,unsigned c) {unsigned h=x*374761393u+y*668265263u+c*2147483647u;h=(h^(h>>13))*1274126177u;h^=h>>16;return static_cast<double>(h&255u)/255.;};
        const auto srgb=[](double v) {return static_cast<unsigned char>(255.*std::pow(std::clamp(v,0.,1.),1/2.2)+.5);};
        const int SW=8;const double tint[3]{.6,.75,.5};
        std::vector<unsigned char> colour3(W*H*4),prev3(W*H*4),rig3=rig;std::vector<float> glass3(W*H,0);unsigned hcount=0;
        for(unsigned y=0;y<H;++y) for(unsigned x=0;x<W;++x) {
            const unsigned i=y*W+x;const double a=tx(x),b=ty(y);
            const bool bottle=a>-.2 && a<.5 && b>0 && b<.8 && rig[i]==0 && !motion[i*4+3] && depth[i]>0;
            if(bottle) {glass3[i]=1.f/.5f;rig3[i]=253;++hcount;}
            for(unsigned c=0;c<3;++c) {colour3[i*4+c]=srgb(hash(x>>2,y>>2,c)*(bottle?tint[c]:1.));prev3[i*4+c]=srgb(hash((x-SW)>>2,y>>2,c)*(bottle?tint[c]:1.));}
            if(rig[i]) colour3[i*4]=colour3[i*4+1]=colour3[i*4+2]=250;
            colour3[i*4+3]=prev3[i*4+3]=255;
        }
        std::printf("held-glass case: %.1f %% of the screen is a held bottle\n",100.*hcount/(W*H));
        const auto c3=tex(DXGI_FORMAT_R8G8B8A8_TYPELESS,colour3.data(),4,D3D11_BIND_SHADER_RESOURCE),p3=tex(DXGI_FORMAT_R8G8B8A8_TYPELESS,prev3.data(),4,D3D11_BIND_SHADER_RESOURCE),g3=tex(DXGI_FORMAT_R32_FLOAT,glass3.data(),4,D3D11_BIND_SHADER_RESOURCE),r3=tex(DXGI_FORMAT_R8_UINT,rig3.data(),1,D3D11_BIND_SHADER_RESOURCE);
        const auto c3s=srv(c3.Get(),DXGI_FORMAT_R8G8B8A8_UNORM_SRGB),p3s=srv(p3.Get(),DXGI_FORMAT_R8G8B8A8_UNORM_SRGB),g3s=srv(g3.Get(),DXGI_FORMAT_R32_FLOAT),r3s=srv(r3.Get(),DXGI_FORMAT_R8_UINT);
        d2vr::SpacewarpV2Inputs hin{c3s.Get(),ds.Get(),ms.Get(),r3s.Get(),W,H,g3s.Get(),ss.Get()};hin.prev_colour=p3s.Get();
        const auto hq=[&](bool vote,bool held) {auto q=with(vote,true,true,true);q.c={.02,0,0};q.prev_world.t={.0238095,0,0};q.hand[0].t={.02,0,0};q.prev_hand_on={true,false};q.held_glass_vote=held;return q;};   // prev_hand: identity (the bottle rides the camera)
        {   // the THROUGH texels with the held vote on and off
            for(const bool held:{false,true}) {
                v2.run(context.Get(),hin,hq(true,held),rtv.Get(),W,H);
                D3D11_TEXTURE2D_DESC wd{};v2.words()->GetDesc(&wd);wd.Usage=D3D11_USAGE_STAGING;wd.BindFlags=0;wd.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
                ComPtr<ID3D11Texture2D> stg;device->CreateTexture2D(&wd,nullptr,&stg);context->CopyResource(stg.Get(),v2.words());
                D3D11_MAPPED_SUBRESOURCE mp{};context->Map(stg.Get(),0,D3D11_MAP_READ,0,&mp);size_t through=0;
                for(unsigned y=0;y<H;++y) {const unsigned* row=reinterpret_cast<const unsigned*>(static_cast<const unsigned char*>(mp.pData)+static_cast<size_t>(y)*mp.RowPitch);for(unsigned x=0;x<W;++x) through+=(row[x]&32u)!=0;}
                context->Unmap(stg.Get(),0);std::printf("   (held vote %s: %.1f %% THROUGH texels)\n",held?"on":"off",100.*static_cast<double>(through)/(W*H));
            }
        }
        for(int rep=0;rep<2;++rep) {
            {const auto q=hq(true,false);time("held-glass, held vote off",[&] {v2.run(context.Get(),hin,q,rtv.Get(),W,H);});}
            {const auto q=hq(true,true);time("held-glass, held vote on",[&] {v2.run(context.Get(),hin,q,rtv.Get(),W,H);});}
            {const auto q=hq(false,false);time("held-glass, vote off",[&] {v2.run(context.Get(),hin,q,rtv.Get(),W,H);});}
        }
        profile("stages, held-glass, held vote off",hq(true,false),hin);
        profile("stages, held-glass, held vote on",hq(true,true),hin);
    }
#endif
    return 0;
}
