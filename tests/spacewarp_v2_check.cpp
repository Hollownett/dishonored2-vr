// Lab check of src/spacewarp_v2.hpp on WARP and against its CPU reference. Synthetic scenes of boxes ray-cast analytically (a slanted wall
// with sky above it, a crate, a rig-masked hand, a mover with motion vectors); 96 x 96, FOV tangents +-1, reverse-Z with m10 0, m11 1.
// Depth, mask and motion are ray-cast at the JITTERED sample positions, colour at the texel centres (the upscaler's output). Colour = the
// hit's box-local x, y (metres) and the box id in B, so every output pixel says which surface point it shows: compared with the scene
// ray-cast from the target camera with every layer moved, the error is in pixels.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "../src/spacewarp_v2.hpp"
#define HOLE_REV_CAP 16u    // hover_*: measured +8..+27 per case (design predicted +6; the capsule shell around a box hand)
#define HOLE_REV_SLACK 8u   // HandHole: truth wall px that now show a hand, over the same case without the pass (capsules are fatter than the lab's boxes)
#define RIMGAP_CAP 13u    // today's numbers (v1603 + review fixes): 13 px at 2 mm
#define RIMEDGE_CAP 2u
#define BODYFILL_EDGE_PX 1.2   // 2026-12-06 (H3 body fill): was .1. A body-silhouette pixel the world pyramid painted (class mismatch, unmeasured) now shows the body, up to ~1.1 px off at a sheared seam (see SW2_NO_BODYFILL=1 for the old run)
#include <cmath>
#include <cstdio>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
#pragma comment(lib,"d3d11.lib")
#pragma comment(lib,"d3dcompiler.lib")

using Microsoft::WRL::ComPtr;
using V3=std::array<double,3>;using M9=std::array<double,9>;using Px=std::array<float,4>;
static void require(bool v,const std::string& m) {if(!v) throw std::runtime_error(m);}
constexpr int N=96;constexpr double TPP=2.0/N;   // tangent per pixel
constexpr M9 I9{1,0,0,0,1,0,0,0,1};
constexpr float SKY_ID=.75f;

static V3 mul(const M9& r,const V3& v) {return {r[0]*v[0]+r[1]*v[1]+r[2]*v[2],r[3]*v[0]+r[4]*v[1]+r[5]*v[2],r[6]*v[0]+r[7]*v[1]+r[8]*v[2]};}
static V3 mul_t(const M9& r,const V3& v) {return {r[0]*v[0]+r[3]*v[1]+r[6]*v[2],r[1]*v[0]+r[4]*v[1]+r[7]*v[2],r[2]*v[0]+r[5]*v[1]+r[8]*v[2]};}
static M9 mulm(const M9& a,const M9& b) {M9 o{};for(int i=0;i<3;++i) for(int j=0;j<3;++j) for(int k=0;k<3;++k) o[i*3+j]+=a[i*3+k]*b[k*3+j];return o;}
static V3 add(V3 a,V3 b) {return {a[0]+b[0],a[1]+b[1],a[2]+b[2]};}
static V3 sub(V3 a,V3 b) {return {a[0]-b[0],a[1]-b[1],a[2]-b[2]};}
static M9 rot(V3 axis,double deg) {
    const double n=std::sqrt(axis[0]*axis[0]+axis[1]*axis[1]+axis[2]*axis[2]),x=axis[0]/n,y=axis[1]/n,z=axis[2]/n,a=deg*3.14159265358979/180,c=std::cos(a),s=std::sin(a),C=1-c;
    return {c+x*x*C,x*y*C-z*s,x*z*C+y*s, y*x*C+z*s,c+y*y*C,y*z*C-x*s, z*x*C-y*s,z*y*C+x*s,c+z*z*C};
}

struct Box {M9 r;V3 t;V3 half;float id;unsigned char mask;V3 motion{};float motion_px{};bool glass{};unsigned char side{};bool clear_body{};};   // glass: drawn (colour), writes no depth; clear_body (v1600): a clear bottle, only a label band and a specular dot are drawn (alpha 1)
struct Hit {int box{-1};double s{};V3 local{};int face{};};
static Hit cast(const std::vector<Box>& scene,V3 o,V3 d,bool skip_glass=false) {
    Hit best;
    for(std::size_t b=0;b<scene.size();++b) {
        if(skip_glass && scene[b].glass) continue;
        const Box& x=scene[b];const V3 lo=mul_t(x.r,sub(o,x.t)),ld=mul_t(x.r,d);
        double tn=-1e30,tf=1e30;int face=0;bool miss=false;
        for(int i=0;i<3 && !miss;++i) {
            if(std::abs(ld[i])<1e-12) {if(std::abs(lo[i])>x.half[i]) miss=true;continue;}
            double t0=(-x.half[i]-lo[i])/ld[i],t1=(x.half[i]-lo[i])/ld[i];if(t0>t1) std::swap(t0,t1);
            if(t0>tn) {tn=t0;face=i;}
            tf=std::min(tf,t1);
        }
        if(miss || tn>tf || tn<=1e-6) continue;
        if(best.box<0 || tn<best.s) best={static_cast<int>(b),tn,add(lo,{ld[0]*tn,ld[1]*tn,ld[2]*tn}),face};
    }
    return best;
}
struct Cam {M9 m{I9};V3 c{};};
static V3 ray(const Cam& cam,double u,double v) {return mul(cam.m,{-1+2*u,1-2*v,-1});}   // its distance ahead is the ray parameter
// v1600: alpha of a clear-body glass at a local point: 1 on the label band (|y| < 3 cm) and a specular dot, else 0 (the background shows)
static bool glass_clear_at(const Box& b,const V3& l) {const double dx=l[0]-.1,dy=l[1]-.15;return b.glass && b.clear_body && !(std::abs(l[1])<.03 || dx*dx+dy*dy<.04*.04);}
static Px shade(const std::vector<Box>& scene,const Hit& h,V3 d,V3 o={0,0,0}) {
    if(h.box<0) return {static_cast<float>(d[0]/-d[2]),static_cast<float>(d[1]/-d[2]),SKY_ID,1};
    if(glass_clear_at(scene[static_cast<std::size_t>(h.box)],h.local)) {Px b=shade(scene,cast(scene,o,d,true),d,o);b[3]=.5f;return b;}   // clear: the background's own {x,y,id}, 0.5 marks the tint
    return {static_cast<float>(h.local[0]),static_cast<float>(h.local[1]),scene[static_cast<std::size_t>(h.box)].id,1};
}

struct Source {d2vr::SpacewarpV2Cpu cpu;std::vector<int> box;};   // box: the box at each colour texel centre (-1 sky)
static Source render_source(const std::vector<Box>& scene,double jx,double jy,const V3* prev_at=nullptr) {   // prev_at (v1600): also the previous frame's colour from there
    Source s;auto& c=s.cpu;c.width=c.height=c.colour_width=c.colour_height=N;
    const std::size_t n=N*N;c.depth.resize(n);c.motion.assign(n,{});c.rig.assign(n,0);c.colour.resize(n);s.box.resize(n);
    const Cam src;bool any_glass=false;for(const auto& b:scene) any_glass=any_glass || b.glass;
    if(any_glass) c.glass.assign(n,0.f);
    for(const auto& b:scene) if(b.side) {c.side.assign(n,0);break;}   // side: the hand + 1 its draw was placed in (the mask copy's u5)
    for(int y=0;y<N;++y) for(int x=0;x<N;++x) {
        const std::size_t i=static_cast<std::size_t>(y*N+x);
        const V3 dj=ray(src,(x+.5-jx)/N,(y+.5-jy)/N);const Hit hj=cast(scene,src.c,dj,true);   // depth, mask, motion: the opaque scene
        if(any_glass) {   // the glass layer: the nearest glass in front of the opaque hit; a held glass marks the mask where it is 0 (FsrTaa's copy)
            const Hit hg=cast(scene,src.c,dj);
            if(hg.box>=0 && scene[static_cast<std::size_t>(hg.box)].glass) {c.glass[i]=static_cast<float>(1/hg.s);
                if(hj.box<0 || !scene[static_cast<std::size_t>(hj.box)].mask) c.rig[i]=scene[static_cast<std::size_t>(hg.box)].mask;}
        }
        c.depth[i]=hj.box<0?0.f:static_cast<float>(1/hj.s);
        if(hj.box>=0) {const Box& b=scene[static_cast<std::size_t>(hj.box)];if(b.mask) c.rig[i]=b.mask;if(!c.side.empty()) c.side[i]=b.side;
            if(b.motion_px>0) c.motion[i]={static_cast<float>(b.motion[0]),static_cast<float>(b.motion[1]),static_cast<float>(b.motion[2]),b.motion_px};}
        const V3 dc=ray(src,(x+.5)/N,(y+.5)/N);const Hit hc=cast(scene,src.c,dc);c.colour[i]=shade(scene,hc,dc);s.box[i]=hc.box;
    }
    if(prev_at) {c.prev_colour.resize(n);Cam pc;pc.c=*prev_at;for(int y=0;y<N;++y) for(int x=0;x<N;++x) {const V3 d=ray(pc,(x+.5)/N,(y+.5)/N);c.prev_colour[static_cast<std::size_t>(y*N+x)]=shade(scene,cast(scene,pc.c,d),d,pc.c);}}
    return s;
}
static V3 rigid(const d2vr::SpacewarpRigid& r,V3 p) {return add(mul(r.r,p),r.t);}
// each box where the generated frame should show it: hands by the hand step, the body by the rest step, movers by share x motion (capped)
static std::vector<Box> moved(std::vector<Box> scene,const d2vr::SpacewarpV2Params& p) {
    for(auto& b:scene) {
        if(b.mask>=251 && b.mask<=254) {b.r=mulm(p.hand[0].r,b.r);b.t=rigid(p.hand[0],b.t);}
        else if(b.mask==255) {b.r=mulm(p.rest.r,b.r);b.t=rigid(p.rest,b.t);}
        else if(b.motion_px>=p.mover_px && p.motion_share>0) {
            V3 m{b.motion[0]*p.motion_share,b.motion[1]*p.motion_share,b.motion[2]*p.motion_share};
            const double l=std::sqrt(m[0]*m[0]+m[1]*m[1]+m[2]*m[2]);if(p.mover_cap>0 && l>p.mover_cap) for(auto& v:m) v*=p.mover_cap/l;
            b.t=add(b.t,m);
        }
    }
    return scene;
}
struct Truth {std::vector<Px> colour;std::vector<int> box;std::vector<double> s;std::vector<int> face;std::vector<V3> local;std::vector<char> seen,clear;};   // clear (v1600): a clear-glass pixel, s is then the background's distance
// the target image of the moved scene; seen: the surface point is visible in the source, away (2 px) from any edge there and here
static Truth render_truth(const std::vector<Box>& scene,const d2vr::SpacewarpV2Params& p,const Source& src) {
    const auto now=moved(scene,p);Cam cam;cam.m=p.m;cam.c=p.c;Truth t;const std::size_t n=N*N;
    t.colour.resize(n);t.box.resize(n);t.s.resize(n);t.face.resize(n);t.local.resize(n);t.seen.assign(n,0);t.clear.assign(n,0);
    for(int y=0;y<N;++y) for(int x=0;x<N;++x) {
        const std::size_t i=static_cast<std::size_t>(y*N+x);const V3 d=ray(cam,(x+.5)/N,(y+.5)/N);const Hit h=cast(now,cam.c,d);
        t.colour[i]=shade(now,h,d,cam.c);t.box[i]=h.box;t.s[i]=h.s;t.face[i]=h.face;t.local[i]=h.local;
        if(h.box>=0 && glass_clear_at(now[static_cast<std::size_t>(h.box)],h.local)) {t.clear[i]=1;t.s[i]=cast(now,cam.c,d,true).s;}
    }
    for(int y=2;y<N-2;++y) for(int x=2;x<N-2;++x) {
        const std::size_t i=static_cast<std::size_t>(y*N+x);bool ok=true;
        for(int v=-2;v<=2 && ok;++v) for(int u=-2;u<=2;++u) ok=ok && t.box[static_cast<std::size_t>((y+v)*N+x+u)]==t.box[i];
        if(!ok || (t.box[i]>=0 && t.face[i]!=2)) continue;
        // where the source saw it: the box-local point at the box's source pose, or for the sky the same direction
        V3 dir=ray(cam,(x+.5)/N,(y+.5)/N);double ahead=0;
        if(t.box[i]>=0) {const Box& b=scene[static_cast<std::size_t>(t.box[i])];const V3 X0=add(mul(b.r,t.local[i]),b.t);dir=X0;ahead=-X0[2];if(!(ahead>.01)) continue;}
        const double u=(dir[0]/-dir[2]+1)/2*N-.5,v=(1-dir[1]/-dir[2])/2*N-.5;const int sx=static_cast<int>(std::lround(u)),sy=static_cast<int>(std::lround(v));
        if(sx<2 || sy<2 || sx>=N-2 || sy>=N-2) continue;
        if(t.box[i]>=0) {const Hit hs=cast(scene,{0,0,0},{dir[0]/ahead,dir[1]/ahead,-1});if(hs.box!=t.box[i] || std::abs(hs.s-ahead)>1e-6*ahead) continue;}
        for(int vv=-2;vv<=2 && ok;++vv) for(int uu=-2;uu<=2;++uu) ok=ok && src.box[static_cast<std::size_t>((sy+vv)*N+sx+uu)]==t.box[i];
        t.seen[i]=ok;
    }
    return t;
}
static double px_error(const Px& o,const Truth& t,std::size_t i) {
    if(std::abs(o[2]-t.colour[i][2])>1e-3f) return 1e9;
    const double dx=o[0]-t.colour[i][0],dy=o[1]-t.colour[i][1],e=std::sqrt(dx*dx+dy*dy);
    return t.box[i]<0?e/TPP:e/(t.s[i]*TPP);
}

static std::vector<Px> gpu_run(ID3D11Device* dev,ID3D11DeviceContext* ctx,d2vr::SpacewarpV2& pass,const d2vr::SpacewarpV2Cpu& in,const d2vr::SpacewarpV2Params& p) {
    const auto texture=[&](DXGI_FORMAT f,const void* data,unsigned bpp,UINT bind) {
        D3D11_TEXTURE2D_DESC d{};d.Width=d.Height=N;d.MipLevels=d.ArraySize=1;d.Format=f;d.SampleDesc.Count=1;d.BindFlags=bind;
        D3D11_SUBRESOURCE_DATA s{data,N*bpp,0};ComPtr<ID3D11Texture2D> t;require(SUCCEEDED(dev->CreateTexture2D(&d,data?&s:nullptr,&t)),"texture");return t;
    };
    const auto srv=[&](ID3D11Texture2D* t) {ComPtr<ID3D11ShaderResourceView> v;require(SUCCEEDED(dev->CreateShaderResourceView(t,nullptr,&v)),"SRV");return v;};
    const auto ct=texture(DXGI_FORMAT_R32G32B32A32_FLOAT,in.colour.data(),16,D3D11_BIND_SHADER_RESOURCE),dt=texture(DXGI_FORMAT_R32_FLOAT,in.depth.data(),4,D3D11_BIND_SHADER_RESOURCE);
    const auto out=texture(DXGI_FORMAT_R32G32B32A32_FLOAT,nullptr,16,D3D11_BIND_RENDER_TARGET);
    ComPtr<ID3D11RenderTargetView> rtv;require(SUCCEEDED(dev->CreateRenderTargetView(out.Get(),nullptr,&rtv)),"RTV");
    const auto cs=srv(ct.Get()),ds=srv(dt.Get());ComPtr<ID3D11ShaderResourceView> ms,rs,gs,ss,pcs;
    if(!in.side.empty()) ss=srv(texture(DXGI_FORMAT_R8_UINT,in.side.data(),1,D3D11_BIND_SHADER_RESOURCE).Get());
    if(!in.prev_colour.empty()) pcs=srv(texture(DXGI_FORMAT_R32G32B32A32_FLOAT,in.prev_colour.data(),16,D3D11_BIND_SHADER_RESOURCE).Get());
    if(!in.glass.empty()) gs=srv(texture(DXGI_FORMAT_R32_FLOAT,in.glass.data(),4,D3D11_BIND_SHADER_RESOURCE).Get());
    if(!in.motion.empty()) ms=srv(texture(DXGI_FORMAT_R32G32B32A32_FLOAT,in.motion.data(),16,D3D11_BIND_SHADER_RESOURCE).Get());
    if(!in.rig.empty()) rs=srv(texture(DXGI_FORMAT_R8_UINT,in.rig.data(),1,D3D11_BIND_SHADER_RESOURCE).Get());
    require(pass.run(ctx,{cs.Get(),ds.Get(),ms.Get(),rs.Get(),N,N,gs.Get(),ss.Get(),pcs.Get()},p,rtv.Get(),N,N),"pass.run");
    D3D11_TEXTURE2D_DESC d{};out->GetDesc(&d);d.Usage=D3D11_USAGE_STAGING;d.BindFlags=0;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> rb;require(SUCCEEDED(dev->CreateTexture2D(&d,nullptr,&rb)),"readback");ctx->CopyResource(rb.Get(),out.Get());
    D3D11_MAPPED_SUBRESOURCE m{};require(SUCCEEDED(ctx->Map(rb.Get(),0,D3D11_MAP_READ,0,&m)),"map");
    std::vector<Px> img(N*N);for(int y=0;y<N;++y) std::memcpy(&img[static_cast<std::size_t>(y*N)],static_cast<const unsigned char*>(m.pData)+y*m.RowPitch,N*16);
    ctx->Unmap(rb.Get(),0);return img;
}

int main() {
    try {
        ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> context;
        require(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context)),"WARP device");
        UINT support=0;require(SUCCEEDED(device->CheckFormatSupport(DXGI_FORMAT_R32G32B32A32_FLOAT,&support)) && (support&D3D11_FORMAT_SUPPORT_SHADER_SAMPLE),"RGBA32F sampling");
        d2vr::SpacewarpV2 pass(device.Get());
        int failures=0;const auto check=[&](bool ok,const std::string& what) {std::printf("%s %s\n",ok?"ok  ":"FAIL",what.c_str());failures+=!ok;};
        const auto fmt=[](double v) {char b[32];std::snprintf(b,sizeof b,"%.4f",v);return std::string(b);};

        const Box wall{mulm(rot({1,0,0},15),rot({0,1,0},-10)),{0,-.5,-4},{6,3.4,.3},0.f,0};
        const Box crate{rot({0,1,0},20),{-.6,.15,-2},{.35,.3,.25},.25f,0};
        // ids (B): wall 0, crate .25, sky .75, mover 10, hand 100: any blend holding a little of the hand or the mover shows above 0.9
        const Box hand{rot({0,0,1},10),{.35,-.35,-.9},{.14,.1,.04},100.f,254};
        const Box mover{I9,{.5,.45,-2.4},{.25,.2,.15},10.f,0,{.3,-.12,0},10.f};
        const std::vector<Box> scene{wall,crate,hand,mover};
        const auto base=[](double jx,double jy) {d2vr::SpacewarpV2Params p{};p.rig_background=std::getenv("SW2_FORCE_TRAIL")!=nullptr;   // dev hook (review step 6): the whole lab with the trail forced on; the trail_* cases set it themselves
                p.source_tan=p.target_tan={-1,1,1,-1};p.m10=0;p.m11=1;p.jitter={jx,jy};p.body_fill=std::getenv("SW2_NO_BODYFILL")==nullptr;return p;};
        const double JX=.37,JY=-.29;
        const Source jittered=render_source(scene,JX,JY);
        // GPU vs the CPU reference on the same inputs: share of pixels within 1e-3 in every channel
        const auto agree=[&](const std::vector<Px>& g,const Source& s,const d2vr::SpacewarpV2Params& p,const std::string& what) {
            const auto r=d2vr::spacewarp_v2_reference(s.cpu,p,N,N);std::size_t same=0;
            for(std::size_t i=0;i<g.size();++i) {float e=0;for(int c=0;c<3;++c) e=std::max(e,std::abs(g[i][static_cast<std::size_t>(c)]-r[i][static_cast<std::size_t>(c)]));same+=e<1e-3f;}
            const double f=static_cast<double>(same)/static_cast<double>(g.size());
            check(f>=.99,what+": GPU = CPU reference on "+fmt(100*f)+" % of pixels (want >= 99 %)");
        };
        // the largest pixel error over pixels selected by `use`; mism: pixels showing another surface
        const auto worst=[&](const std::vector<Px>& o,const Truth& t,const auto& use,std::size_t& count,std::size_t& mism) {
            double w=0;count=mism=0;
            for(std::size_t i=0;i<o.size();++i) if(use(i)) {const double e=px_error(o[i],t,i);++count;if(e>=1e9) ++mism; else w=std::max(w,e);}
            return w;
        };
        const auto box_near=[&](const Truth& t,int x,int y,int b,int r) {
            for(int v=-r;v<=r;++v) for(int u=-r;u<=r;++u) {const int xx=x+u,yy=y+v;if(xx>=0 && yy>=0 && xx<N && yy<N && t.box[static_cast<std::size_t>(yy*N+xx)]==b) return true;}
            return false;
        };
        // B holds some of `id` (hand 100 or mover 10): above every background id and not exactly the other one
        const auto holds=[](float b,float id) {return b>.9f && std::abs(b-(id==100.f?10.f:100.f))>1e-3f;};

        if(!std::getenv("SW2_HANDS_ONLY")) {   // SW2_HANDS_ONLY=1 skips blocks 1-23 (fast runs on the hands blocks)
        {   // 1. still camera, nothing moving: the source back, with and without jitter
            for(const double j:{0.0,1.0}) {
                const Source s=j>0?jittered:render_source(scene,0,0);const auto p=base(j*JX,j*JY);
                const auto o=gpu_run(device.Get(),context.Get(),pass,s.cpu,p);const Truth t=render_truth(scene,p,s);
                std::size_t n,mism;const double w=worst(o,t,[](std::size_t) {return true;},n,mism);
                check(mism==0 && w<.05,std::string(j>0?"jittered":"unjittered")+" still frame = source: max "+fmt(w)+" px over all "+std::to_string(n)+" pixels, "+std::to_string(mism)+" other surfaces (want < 0.05, 0)");
                agree(o,s,p,j>0?"still jittered":"still");
            }
        }
        {   // 2. the camera translated (and turned 0.8 deg): the generated frame half way to the next real one; static texels exact
            auto p=base(JX,JY);p.c={.08,.03,-.05};p.m=rot({0,1,0},.8);
            const auto o=gpu_run(device.Get(),context.Get(),pass,jittered.cpu,p);const Truth t=render_truth(scene,p,jittered);
            std::size_t n,mism;const double w=worst(o,t,[&](std::size_t i) {return t.seen[i]!=0;},n,mism);
            check(mism==0 && w<.1 && n>4000,"camera step: max "+fmt(w)+" px over "+std::to_string(n)+" visible interior pixels, "+std::to_string(mism)+" other surfaces (want < 0.1)");
            agree(o,jittered,p,"camera step");
        }
        {   // 3. the hand (mask 254) turned 8 deg and moved; the crate marked body (255) moves by the play-space step
            std::vector<Box> sc=scene;sc[1].mask=255;const Source s=render_source(sc,JX,JY);
            auto p=base(JX,JY);p.hand_on={true,false};p.palm[0]=hand.t;
            const M9 R=rot({.3,1,.2},8);const V3 Rc=mul(R,hand.t);p.hand[0].r=R;p.hand[0].t=add(sub(hand.t,Rc),{.06,.025,.01});
            p.rest.t={.03,0,0};
            const auto o=gpu_run(device.Get(),context.Get(),pass,s.cpu,p);const Truth t=render_truth(sc,p,s);
            std::size_t n,mism;
            double w=worst(o,t,[&](std::size_t i) {return t.seen[i] && t.box[i]==2;},n,mism);
            check(mism==0 && w<.1 && n>40,"hand at its stepped place: max "+fmt(w)+" px over "+std::to_string(n)+" interior pixels, "+std::to_string(mism)+" other surfaces");
            w=worst(o,t,[&](std::size_t i) {return t.seen[i] && t.box[i]==1;},n,mism);
            check(mism==0 && w<.1 && n>100,"body (255) moved by the play-space step: max "+fmt(w)+" px over "+std::to_string(n)+" pixels");
            std::size_t old_n=0,old_bad=0,out_bad=0,out_n=0;
            for(int y=0;y<N;++y) for(int x=0;x<N;++x) {
                const std::size_t i=static_cast<std::size_t>(y*N+x);if(box_near(t,x,y,2,1)) continue;
                ++out_n;out_bad+=holds(o[i][2],100.f);
                if(s.box[i]==2) {++old_n;old_bad+=holds(o[i][2],100.f);}
            }
            check(old_n>20 && old_bad==0,"hand's old place: "+std::to_string(old_bad)+" of "+std::to_string(old_n)+" pixels show hand colour (want 0: background)");
            check(out_bad==0,"no trail or halo: "+std::to_string(out_bad)+" of "+std::to_string(out_n)+" pixels > 1 px outside the stepped hand hold hand colour");
            agree(o,s,p,"hand step");
            const auto o2=gpu_run(device.Get(),context.Get(),pass,s.cpu,p);
            check(std::memcmp(o.data(),o2.data(),o.size()*sizeof(Px))==0,"deterministic: the same inputs give the same bits");
        }
        {   // 4. the mover (motion w 10 px): moved by share x its motion vector, the share constant (0.5); its old place shows background
            for(const double cap:{0.0,.03}) {
                auto p=base(JX,JY);p.motion_share=.5;p.mover_cap=cap;
                const auto o=gpu_run(device.Get(),context.Get(),pass,jittered.cpu,p);const Truth t=render_truth(scene,p,jittered);
                std::size_t n,mism;const double w=worst(o,t,[&](std::size_t i) {return t.seen[i] && t.box[i]==3;},n,mism);
                const std::string what=cap>0?"mover capped at 3 cm":"mover by 0.5 x MV";
                check(mism==0 && w<.1 && n>=30,what+": max "+fmt(w)+" px over "+std::to_string(n)+" pixels");
                std::size_t bad=0,cnt=0;
                for(int y=0;y<N;++y) for(int x=0;x<N;++x) {const std::size_t i=static_cast<std::size_t>(y*N+x);if(box_near(t,x,y,3,1)) continue;++cnt;bad+=holds(o[i][2],10.f);}
                check(bad==0,what+": "+std::to_string(bad)+" of "+std::to_string(cnt)+" pixels > 1 px outside it hold mover colour");
                std::size_t still_n,still_m;const double ws=worst(o,t,[&](std::size_t i) {return t.seen[i] && t.box[i]!=3;},still_n,still_m);
                check(still_m==0 && ws<.05,what+": the rest stays: max "+fmt(ws)+" px");
                agree(o,jittered,p,what);
            }
        }
        {   // 5. a fast hand (9.6 px a slot) over the slanted wall: the strip it uncovers is a smooth blend of the wall (pull-push), never the
            // rig's colour; the seed fill (pull_push off) shows the staircase this replaces. jump: the largest step between neighbouring hole
            // pixels beyond the true wall's own step there, in wall pixels (a seam)
            auto p=base(JX,JY);p.hand_on={true,false};p.palm[0]=hand.t;p.hand[0].t={.18,0,0};
            const Truth t=render_truth(scene,p,jittered);
            const auto hole=[&](int x,int y) {return x>=0 && y>=0 && x<N && y<N && jittered.box[static_cast<std::size_t>(y*N+x)]==2 && !box_near(t,x,y,2,1);};
            const auto measure=[&](const std::vector<Px>& o,double& jump,std::size_t& n,std::size_t& rig) {
                jump=0;n=rig=0;
                for(int y=0;y<N;++y) for(int x=0;x<N;++x) {
                    if(!hole(x,y)) continue;const std::size_t i=static_cast<std::size_t>(y*N+x);++n;rig+=holds(o[i][2],100.f);
                    for(const auto& d:{std::array<int,2>{1,0},std::array<int,2>{0,1}}) if(hole(x+d[0],y+d[1])) {
                        const std::size_t j=static_cast<std::size_t>((y+d[1])*N+x+d[0]);
                        const double ex=(o[j][0]-o[i][0])-(t.colour[j][0]-t.colour[i][0]),ey=(o[j][1]-o[i][1])-(t.colour[j][1]-t.colour[i][1]);
                        jump=std::max(jump,std::max(std::abs(ex),std::abs(ey))/(TPP*t.s[i]));
                    }
                }
            };
            double jump,jump0;std::size_t n,rig,n0,rig0;
            const auto o=gpu_run(device.Get(),context.Get(),pass,jittered.cpu,p);measure(o,jump,n,rig);
            check(n>50 && rig==0 && jump<2,"uncovered strip (pull-push): "+std::to_string(n)+" pixels, "+std::to_string(rig)+" with rig colour, largest seam "+fmt(jump)+" wall px (want 0, < 2)");
            agree(o,jittered,p,"pull-push fill");
            auto q=p;q.pull_push=false;const auto o0=gpu_run(device.Get(),context.Get(),pass,jittered.cpu,q);measure(o0,jump0,n0,rig0);
            check(jump0>=2,"seed fill (pull_push off) for comparison: largest seam "+fmt(jump0)+" wall px (the check above sees a staircase)");
        }
        {   // 6. an arm (254) from the palm to the elbow, its drawn elbow known: hand step 6 cm right, rest step 2 cm up. Each arm point moves by
            // lerp(hand, rest, u), u along palm -> elbow (0 before the palm, 1 past the elbow). A held part (253) keeps the hand step.
            const V3 palm{.25,-.3,-.9},elbow{-.05,-.42,-.9};const V3 ab=sub(elbow,palm);const double len=std::sqrt(ab[0]*ab[0]+ab[1]*ab[1]);
            for(const unsigned char mask:{static_cast<unsigned char>(254),static_cast<unsigned char>(253)}) {
                const Box arm{rot({0,0,1},std::atan2(ab[1],ab[0])*180/3.14159265358979),{(palm[0]+elbow[0])/2,(palm[1]+elbow[1])/2,-.9},{len/2+.08,.07,.035},100.f,mask};
                const std::vector<Box> sc{wall,arm};const Source s=render_source(sc,JX,JY);
                auto p=base(JX,JY);p.hand_on={true,false};p.palm[0]=palm;p.elbow_at[0]={elbow[0],elbow[1],elbow[2],1};p.hand[0].t={.06,0,0};p.rest.t={0,.02,0};
                const auto o=gpu_run(device.Get(),context.Get(),pass,s.cpu,p);
                double w=0,umin=1,umax=0;std::size_t n=0;
                for(int y=2;y<N-2;++y) for(int x=2;x<N-2;++x) {
                    bool inner=true;for(int v=-2;v<=2 && inner;++v) for(int u=-2;u<=2;++u) inner=inner && std::abs(o[static_cast<std::size_t>((y+v)*N+x+u)][2]-100.f)<1e-3f;
                    const Px& c=o[static_cast<std::size_t>(y*N+x)];if(!inner || std::abs(c[1])>arm.half[1]-.005) continue;   // the front face only
                    const V3 P=add(mul(arm.r,{c[0],c[1],arm.half[2]}),arm.t);
                    const double u=mask==254?std::clamp(((P[0]-palm[0])*ab[0]+(P[1]-palm[1])*ab[1])/(len*len),0.,1.):0.;
                    const V3 X=add(P,{.06*(1-u),.02*u,0});
                    const double ex=(X[0]/-X[2]+1)/2*N-.5-x,ey=(1-X[1]/-X[2])/2*N-.5-y;
                    w=std::max(w,std::sqrt(ex*ex+ey*ey));umin=std::min(umin,u);umax=std::max(umax,u);++n;
                }
                if(mask==254) check(n>60 && w<.1 && umin<.01 && umax>.99,"arm (254) palm -> elbow blend: max "+fmt(w)+" px over "+std::to_string(n)+" pixels, u "+fmt(umin)+" .. "+fmt(umax)+" (palm end = hand step, elbow end = rest)");
                else check(n>60 && w<.1,"held part (253) with an elbow known keeps the hand step: max "+fmt(w)+" px over "+std::to_string(n)+" pixels");
                agree(o,s,p,mask==254?"arm blend":"held part");
            }
        }
        {   // 7. the player's body (255): one flat panel from the chest down the thigh (one surface across the torso/leg boundary). The torso
            // steps by height (rho .3 at the pelvis, 1 at the neck), one leg's capsules by their own steps (legs_local), the other leg far away,
            // the play space 1 cm right. Every interior pixel must land where the blended step puts it (a seam: a large error or a tear).
            const Box body{I9,{0,-.35,-1.2},{.15,.45,.05},50.f,255};
            const std::vector<Box> sc{wall,body};const Source s=render_source(sc,JX,JY);
            auto p=base(JX,JY);p.rest.t={.01,0,0};
            p.body_on=true;p.body_up={0,1,0};p.body_axis={0,-.9,-1.17};
            p.torso_on=true;p.torso_step={.04,.01,0};p.torso_rho=.3;p.torso_pelvis_h=.45;p.torso_neck_h=.95;
            p.legs_on=true;p.legs_local=true;
            const std::array<std::array<double,4>,4> leg{{{0,-.45,-1.17,.12},{0,-.75,-1.17,.10},{0,-.85,-1.1,.08},{0,-.85,-1.0,0}}};
            const std::array<std::array<double,3>,4> step{{{.03,0,0},{.07,-.01,0},{.07,-.01,0},{.07,-.01,0}}};
            for(int i=0;i<4;++i) {p.leg_point[static_cast<std::size_t>(i)]=leg[static_cast<std::size_t>(i)];p.leg_step[static_cast<std::size_t>(i)]=step[static_cast<std::size_t>(i)];
                p.leg_point[static_cast<std::size_t>(i+4)]=leg[static_cast<std::size_t>(i)];p.leg_point[static_cast<std::size_t>(i+4)][0]+=5;}
            // the expected displacement (the rule in SpacewarpV2Params' comment, in double)
            const auto disp=[&](const V3& P,double& m) {
                const double h=P[1]+.9,wt=.3+.7*std::clamp((h-.45)/.5,0.,1.);
                const V3 dt{.01+.04*wt,.01*wt,0};
                V3 sum{};double ws=0;m=0;double rmin=1e30;
                for(int pass2=0;pass2<2;++pass2) for(int k2=0;k2<2;++k2) for(int sg=0;sg<3;++sg) {
                    const auto& a=p.leg_point[static_cast<std::size_t>(4*k2+sg)];const auto& b=p.leg_point[static_cast<std::size_t>(4*k2+sg+1)];
                    const V3 ab2{b[0]-a[0],b[1]-a[1],b[2]-a[2]},ap{P[0]-a[0],P[1]-a[1],P[2]-a[2]};
                    const double u=std::clamp((ap[0]*ab2[0]+ap[1]*ab2[1]+ap[2]*ab2[2])/(ab2[0]*ab2[0]+ab2[1]*ab2[1]+ab2[2]*ab2[2]),0.,1.);
                    const V3 q{ap[0]-u*ab2[0],ap[1]-u*ab2[1],ap[2]-u*ab2[2]};const double r=std::sqrt(q[0]*q[0]+q[1]*q[1]+q[2]*q[2])/a[3];
                    if(pass2==0) {rmin=std::min(rmin,r);continue;}
                    double f=std::clamp(2-r,0.,1.);f=f*f*(3-2*f);m=std::max(m,f);f*=std::exp2(-16*(r-rmin));
                    const auto& d0=p.leg_step[static_cast<std::size_t>(4*k2+sg)];const auto& d1=p.leg_step[static_cast<std::size_t>(4*k2+sg+1)];
                    for(int c=0;c<3;++c) sum[static_cast<std::size_t>(c)]+=(d0[static_cast<std::size_t>(c)]+u*(d1[static_cast<std::size_t>(c)]-d0[static_cast<std::size_t>(c)]))*f;
                    ws+=f;
                }
                if(ws<=0) return dt;
                const V3 dl{sum[0]/ws+.01,sum[1]/ws,sum[2]/ws};
                return V3{dt[0]+(dl[0]-dt[0])*m,dt[1]+(dl[1]-dt[1])*m,dt[2]+(dl[2]-dt[2])*m};
            };
            const auto o=gpu_run(device.Get(),context.Get(),pass,s.cpu,p);
            double w=0,wleg=0,wtorso=0,mmin=1,mmax=0;std::size_t n=0,nleg=0,ntorso=0,tears=0;
            for(int y=2;y<N-2;++y) for(int x=2;x<N-2;++x) {
                const auto isb=[&](int xx,int yy) {return std::abs(o[static_cast<std::size_t>(yy*N+xx)][2]-50.f)<1e-3f;};
                if(!isb(x,y) && isb(x-2,y) && isb(x+2,y) && isb(x,y-2) && isb(x,y+2)) ++tears;
                bool inner=true;for(int v=-2;v<=2 && inner;++v) for(int u=-2;u<=2;++u) inner=inner && isb(x+u,y+v);
                if(!inner) continue;
                const Px& c=o[static_cast<std::size_t>(y*N+x)];const V3 P{c[0],-.35+c[1],-1.15};double m;const V3 d=disp(P,m);const V3 X=add(P,d);
                const double ex=(X[0]/-X[2]+1)/2*N-.5-x,ey=(1-X[1]/-X[2])/2*N-.5-y,e=std::sqrt(ex*ex+ey*ey);
                w=std::max(w,e);++n;mmin=std::min(mmin,m);mmax=std::max(mmax,m);
                if(m>=1 && P[1]<-.5 && P[1]>-.7) {wleg=std::max(wleg,e);++nleg;}
                if(m<=0) {wtorso=std::max(wtorso,e);++ntorso;}
            }
            check(nleg>20 && wleg<BODYFILL_EDGE_PX,"body: the thigh takes its own leg step (+ play space): max "+fmt(wleg)+" px over "+std::to_string(nleg)+" pixels");
            check(ntorso>20 && wtorso<BODYFILL_EDGE_PX,"body: the chest takes the torso step by height: max "+fmt(wtorso)+" px over "+std::to_string(ntorso)+" pixels");
            check(n>200 && w<BODYFILL_EDGE_PX && tears==0 && mmin<=0 && mmax>=1,"body: torso/leg boundary without a seam: max "+fmt(w)+" px over all "+std::to_string(n)+" interior pixels (leg share "+fmt(mmin)+" .. "+fmt(mmax)+"), "+std::to_string(tears)+" tears");
            agree(o,s,p,"body rule");
        }
        {   // 8. v1 (SpacewarpPass) and v2 on IDENTICAL leg inputs, as fill_body sets them (image rule: legs_local, capsule radii .12/.10/.08,
            // legs_floor .015, the exact rig mask with the body in it). Two legs 0.2 m apart (their capsules overlap, as real legs'): the
            // right leg steps, the left stays planted. Inside a capsule v2 must move a texel as v1's rule does. (Round 4: v2 had averaged every
            // capsule within twice its radius, so each leg took 20-45 % of the other's step: 1.7 px short of v1 on the stepping leg.)
            const Box lleg{I9,{-.1,-.525,-1.2},{.07,.375,.04},50.f,255},rleg{I9,{.1,-.525,-1.2},{.07,.375,.04},60.f,255};
            const std::vector<Box> sc{wall,lleg,rleg};const Source s=render_source(sc,JX,JY);
            std::array<std::array<double,4>,8> pts{};std::array<std::array<double,3>,8> steps{};
            const std::array<std::array<double,4>,4> one{{{0,-.2,-1.2,.12},{0,-.6,-1.2,.10},{0,-.95,-1.15,.08},{0,-.95,-1.0,0}}};
            const std::array<std::array<double,3>,4> moving{{{.01,0,0},{.04,.01,0},{.07,.02,0},{.07,.02,0}}};
            for(std::size_t i=0;i<4;++i) {pts[i]=one[i];pts[i][0]=.1;pts[i+4]=one[i];pts[i+4][0]=-.1;steps[i]=moving[i];}
            auto q=base(JX,JY);q.body_on=true;q.body_up={0,1,0};q.body_axis={0,-1,-1.2};q.legs_on=true;q.legs_local=true;q.leg_point=pts;q.leg_step=steps;
            d2vr::SpacewarpParams v1p{};v1p.source_tan=v1p.target_tan={-1,1,1,-1};v1p.m10=0;v1p.m11=1;v1p.depth_jitter={JX,JY};v1p.rest_on=true;
            v1p.body_on=true;v1p.body_up=q.body_up;v1p.body_axis=q.body_axis;v1p.body_floor=.25;v1p.legs_on=true;v1p.legs_local=true;v1p.legs_floor=.015;
            v1p.leg_point=pts;v1p.leg_step=steps;
            const auto o2=gpu_run(device.Get(),context.Get(),pass,s.cpu,q);
            std::vector<Px> o1(N*N);
            {   // v1 on the same textures
                const auto texture=[&](DXGI_FORMAT f,const void* data,unsigned bpp,UINT bind) {
                    D3D11_TEXTURE2D_DESC d{};d.Width=d.Height=N;d.MipLevels=d.ArraySize=1;d.Format=f;d.SampleDesc.Count=1;d.BindFlags=bind;
                    D3D11_SUBRESOURCE_DATA sd{data,N*bpp,0};ComPtr<ID3D11Texture2D> t;require(SUCCEEDED(device->CreateTexture2D(&d,data?&sd:nullptr,&t)),"texture");return t;
                };
                const auto srv=[&](ID3D11Texture2D* t) {ComPtr<ID3D11ShaderResourceView> v;require(SUCCEEDED(device->CreateShaderResourceView(t,nullptr,&v)),"SRV");return v;};
                const auto ct=texture(DXGI_FORMAT_R32G32B32A32_FLOAT,s.cpu.colour.data(),16,D3D11_BIND_SHADER_RESOURCE),dt=texture(DXGI_FORMAT_R32_FLOAT,s.cpu.depth.data(),4,D3D11_BIND_SHADER_RESOURCE);
                const auto rt=texture(DXGI_FORMAT_R8_UINT,s.cpu.rig.data(),1,D3D11_BIND_SHADER_RESOURCE),out=texture(DXGI_FORMAT_R32G32B32A32_FLOAT,nullptr,16,D3D11_BIND_RENDER_TARGET);
                ComPtr<ID3D11RenderTargetView> rtv;require(SUCCEEDED(device->CreateRenderTargetView(out.Get(),nullptr,&rtv)),"RTV");
                const auto cs=srv(ct.Get()),ds=srv(dt.Get()),rs=srv(rt.Get());
                d2vr::SpacewarpInputs in1{cs.Get(),ds.Get(),nullptr,rs.Get(),N,N};in1.rig_body=true;
                d2vr::SpacewarpPass v1(device.Get());require(v1.run(context.Get(),in1,v1p,rtv.Get(),N,N),"v1 run");
                D3D11_TEXTURE2D_DESC d{};out->GetDesc(&d);d.Usage=D3D11_USAGE_STAGING;d.BindFlags=0;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
                ComPtr<ID3D11Texture2D> rb;require(SUCCEEDED(device->CreateTexture2D(&d,nullptr,&rb)),"readback");context->CopyResource(rb.Get(),out.Get());
                D3D11_MAPPED_SUBRESOURCE m{};require(SUCCEEDED(context->Map(rb.Get(),0,D3D11_MAP_READ,0,&m)),"map");
                for(int y=0;y<N;++y) std::memcpy(&o1[static_cast<std::size_t>(y*N)],static_cast<const unsigned char*>(m.pData)+y*m.RowPitch,N*16);
                context->Unmap(rb.Get(),0);
            }
            // per output pixel inside a leg (3x3 of that leg): the source point shown there, moved by v1's own rule (LegStep: the nearest
            // capsule's interpolated step, legs_local: P + step, the play space still), must land on the pixel. v1's raster is measured too.
            const auto rule_error=[&](const std::vector<Px>& o,float id,std::size_t& n) {
                double w=0;n=0;const double cx=id==60.f?.1:-.1;
                for(int y=1;y<N-1;++y) for(int x=1;x<N-1;++x) {
                    bool inner=true;
                    for(int v=-1;v<=1 && inner;++v) for(int u=-1;u<=1;++u) inner=inner && std::abs(o[static_cast<std::size_t>((y+v)*N+x+u)][2]-id)<1e-3f;
                    if(!inner) continue;
                    const Px& c=o[static_cast<std::size_t>(y*N+x)];const V3 P{cx+c[0],-.525+c[1],-1.16};
                    double best=1e30;V3 lm{};
                    for(std::size_t sg=0;sg<8;++sg) {
                        if(sg%4==3) continue;
                        const auto& a=pts[sg];const auto& b=pts[sg+1];const V3 ab2{b[0]-a[0],b[1]-a[1],b[2]-a[2]},ap{P[0]-a[0],P[1]-a[1],P[2]-a[2]};
                        const double u=std::clamp((ap[0]*ab2[0]+ap[1]*ab2[1]+ap[2]*ab2[2])/(ab2[0]*ab2[0]+ab2[1]*ab2[1]+ab2[2]*ab2[2]),0.,1.);
                        const V3 q2{ap[0]-u*ab2[0],ap[1]-u*ab2[1],ap[2]-u*ab2[2]};const double r=std::sqrt(q2[0]*q2[0]+q2[1]*q2[1]+q2[2]*q2[2])/a[3];
                        if(r<best) {best=r;for(std::size_t k3=0;k3<3;++k3) lm[k3]=steps[sg][k3]+u*(steps[sg+1][k3]-steps[sg][k3]);}
                    }
                    const V3 X=add(P,lm);const double ex=(X[0]/-X[2]+1)/2*N-.5-x,ey=(1-X[1]/-X[2])/2*N-.5-y;
                    w=std::max(w,std::sqrt(ex*ex+ey*ey));++n;
                }
                return w;
            };
            for(const float id:{60.f,50.f}) {
                std::size_t n1,n2;const double w1=rule_error(o1,id,n1),w2=rule_error(o2,id,n2);
                check(n2>40 && w2<.1,std::string(id==60.f?"stepping":"planted")+" leg on v1's leg rule: v2 max "+fmt(w2)+" px over "+std::to_string(n2)+" pixels (v1's own raster: max "+fmt(w1)+" px over "+std::to_string(n1)+")");
            }
            agree(o2,s,q,"legs vs v1");
        }
        {   // 9. round 5: the player's body (255) reaching past the bottom of the frame moves up 0.1 m (4 px): the strip it enters from outside
            // the source frame shows the body (edge clamp), not the floor; a hand over that body moves right: the place it uncovers shows the
            // body (the body's pyramid); a hand over the wall: the wall (the world's pyramid), never a hand
            const Box bodyp{I9,{0,-1.2,-1.2},{.5,.7,.04},50.f,255};
            const Box handA{I9,{-.4,.2,-.8},{.06,.05,.03},100.f,254},handB{I9,{.25,-.6,-.8},{.06,.05,.03},100.f,254};
            const std::vector<Box> sc{wall,bodyp,handA,handB};const Source s=render_source(sc,JX,JY);
            auto p=base(JX,JY);p.hand_on={true,false};p.palm[0]={0,0,-.8};p.hand[0].t={.06,0,0};p.rest.t={0,.1,0};
            const auto o=gpu_run(device.Get(),context.Get(),pass,s.cpu,p);const Truth t=render_truth(sc,p,s);
            std::size_t border=0,border_bad=0,holeB=0,holeB_bad=0,holeA=0,holeA_bad=0;
            for(int y=0;y<N;++y) for(int x=0;x<N;++x) {
                const std::size_t i=static_cast<std::size_t>(y*N+x);
                if(y>=N-4 && t.box[i]==1 && !box_near(t,x,y,3,2) && !box_near(t,x,y,0,1) && !box_near(t,x,y,-1,1)) {   // (1 px off its sides: the jitter sliver)
                    ++border;border_bad+=std::abs(o[i][2]-50.f)>1e-3f;}
                if(s.box[i]==3 && !box_near(t,x,y,3,1)) {++holeB;holeB_bad+=std::abs(o[i][2]-50.f)>1e-3f;}
                if(s.box[i]==2 && !box_near(t,x,y,2,1)) {++holeA;holeA_bad+=!(o[i][2]<.9f);}
            }
            check(border>100 && border_bad==0,"body entering from below the frame: "+std::to_string(border_bad)+" of "+std::to_string(border)+" border pixels not body (want 0)");
            check(holeB>4 && holeB_bad==0,"hand over the body: "+std::to_string(holeB_bad)+" of "+std::to_string(holeB)+" uncovered pixels not body (want 0)");
            check(holeA>4 && holeA_bad==0,"hand over the wall: "+std::to_string(holeA_bad)+" of "+std::to_string(holeA)+" uncovered pixels with hand or body colour (want 0)");
            agree(o,s,p,"border and body holes");
        }
        // round 6: a box's footprint (box index 0 in its own one-box scene) seen by the target camera
        const auto footprint=[&](const Box& b,const d2vr::SpacewarpV2Params& p) {
            const auto now=moved({b},p);Cam cam;cam.m=p.m;cam.c=p.c;std::vector<char> f(N*N,0);
            for(int y=0;y<N;++y) for(int x=0;x<N;++x) f[static_cast<std::size_t>(y*N+x)]=cast(now,cam.c,ray(cam,(x+.5)/N,(y+.5)/N)).box==0;
            return f;
        };
        const auto near_in=[&](const std::vector<char>& f,int x,int y,int r,bool want) {   // any pixel within r with f == want
            for(int v=-r;v<=r;++v) for(int u=-r;u<=r;++u) {const int xx=x+u,yy=y+v;if(xx>=0 && yy>=0 && xx<N && yy<N && (f[static_cast<std::size_t>(yy*N+xx)]!=0)==want) return true;}
            return false;
        };
        {   // 10. round 6 (headset: white lines along sleeves and elbows): an arm (254) stretched by the palm -> elbow blend (the palm end 15 cm
            // right, the elbow still: 1.5x) over a bright wall: its forward splat leaves gaps every other cell; inside its silhouette no
            // pixel may show the wall (each row of the arm is one run of arm pixels)
            const V3 palm{.25,-.3,-.9},elbow{-.05,-.42,-.9};const V3 ab=sub(elbow,palm);const double len=std::sqrt(ab[0]*ab[0]+ab[1]*ab[1]);
            const Box arm{rot({0,0,1},std::atan2(ab[1],ab[0])*180/3.14159265358979),{(palm[0]+elbow[0])/2,(palm[1]+elbow[1])/2,-.9},{len/2+.02,.06,.035},100.f,254};
            const std::vector<Box> sc{wall,arm};const Source s=render_source(sc,JX,JY);
            auto p=base(JX,JY);p.hand_on={true,false};p.palm[0]=palm;p.elbow_at[0]={elbow[0],elbow[1],elbow[2],1};p.hand[0].t={.15,0,0};
            const auto o=gpu_run(device.Get(),context.Get(),pass,s.cpu,p);
            std::size_t cracks=0,arm_px=0;
            for(int y=0;y<N;++y) {
                int first=-1,last=-1;for(int x=0;x<N;++x) if(std::abs(o[static_cast<std::size_t>(y*N+x)][2]-100.f)<1e-3f) {if(first<0) first=x;last=x;++arm_px;}
                for(int x=first+1;first>=0 && x<last;++x) cracks+=std::abs(o[static_cast<std::size_t>(y*N+x)][2]-100.f)>=1e-3f;
            }
            check(arm_px>150 && cracks==0,"stretched arm (palm 15 cm, elbow still): "+std::to_string(cracks)+" crack pixels inside its silhouette over "+std::to_string(arm_px)+" arm pixels (want 0)");
            agree(o,s,p,"stretched arm");
        }
        {   // 11. round 6 (headset: hand "bubbles" tearing the body): a hand (254) pressed on the body (255), its face 5 mm in front; the hand
            // moves 5 cm right and 8 mm back (3 mm BEHIND the body's face), the body 1 cm up. Priority hand > held > body within the
            // same-surface tolerance: the hand at its whole stepped footprint, nowhere else; the body whole around it (no holes, no hand)
            const Box handp{I9,{.1,-.3,-.85},{.1,.08,.005},100.f,254},bodyq{I9,{0,-.4,-.86},{.35,.3,.01},50.f,255};
            const std::vector<Box> sc{wall,handp,bodyq};const Source s=render_source(sc,JX,JY);
            auto p=base(JX,JY);p.hand_on={true,false};p.palm[0]=handp.t;p.hand[0].t={.05,0,-.008};p.rest.t={0,.01,0};
            const auto o=gpu_run(device.Get(),context.Get(),pass,s.cpu,p);
            const auto fh=footprint(handp,p),fb=footprint(bodyq,p);
            std::size_t in_n=0,in_bad=0,out_bad=0,body_n=0,body_bad=0;
            for(int y=0;y<N;++y) for(int x=0;x<N;++x) {
                const std::size_t i=static_cast<std::size_t>(y*N+x);const bool ish=std::abs(o[i][2]-100.f)<1e-3f;
                if(!near_in(fh,x,y,1,false)) {++in_n;in_bad+=!ish;}
                if(!near_in(fh,x,y,1,true)) out_bad+=ish;
                if(!near_in(fh,x,y,1,true) && !near_in(fb,x,y,1,false)) {++body_n;body_bad+=std::abs(o[i][2]-50.f)>1e-3f;}
            }
            check(in_n>30 && in_bad==0,"pressed hand: "+std::to_string(in_bad)+" of "+std::to_string(in_n)+" pixels of its stepped footprint not hand (want 0)");
            check(out_bad==0,"pressed hand: "+std::to_string(out_bad)+" hand pixels outside its stepped footprint (want 0)");
            check(body_n>300 && body_bad==0,"pressed hand: "+std::to_string(body_bad)+" of "+std::to_string(body_n)+" body pixels around it not body (want 0)");
            agree(o,s,p,"pressed hand");
        }
        {   // 12. round 6 (user: "cracks at the EDGES of objects and at their JOINTS"): two touching static boxes at different depths (A 1.0 m
            // in front of B 1.3 m, overlapping) before the wall, a camera step with a turn, jitter. Beyond the true 1 px band no pixel whose
            // truth is a box may show the background (the wall, the sky, the pyramid's blends: id below 0.9)
            const Box A{rot({0,1,0},12),{-.1,.05,-1.05},{.18,.16,.05},20.f,0},B{I9,{.12,.0,-1.35},{.22,.2,.05},30.f,0};
            const std::vector<Box> sc{wall,A,B};const Source s=render_source(sc,JX,JY);
            const std::array<std::array<double,4>,3> steps{{{.05,.02,-.03,1.5},{0,0,-.15,0},{.04,-.02,-.12,2}}};   // c xyz, turn (deg)
            for(const auto& st:steps) {
                auto p=base(JX,JY);p.c={st[0],st[1],st[2]};p.m=rot({0,1,0},st[3]);
                const auto o=gpu_run(device.Get(),context.Get(),pass,s.cpu,p);const Truth t=render_truth(sc,p,s);
                std::size_t n=0,bad=0,band_bg=0,band_box=0;   // the 1 px band (informational): a box shown as background, the background as a box
                for(int y=1;y<N-1;++y) for(int x=1;x<N-1;++x) {
                    const std::size_t i=static_cast<std::size_t>(y*N+x);const bool tbox=t.box[i]==1 || t.box[i]==2,obox=o[i][2]>=.9f;
                    if(box_near(t,x,y,1,1) || box_near(t,x,y,2,1)) {band_bg+=tbox && !obox;band_box+=!tbox && obox && t.box[i]!=1 && t.box[i]!=2;}
                    if(t.box[i]!=1 && t.box[i]!=2) continue;
                    bool inner=true;for(int v=-1;v<=1 && inner;++v) for(int u=-1;u<=1;++u) inner=inner && t.box[static_cast<std::size_t>((y+v)*N+x+u)]==t.box[i];
                    if(!inner) continue;
                    ++n;bad+=o[i][2]<.9f;
                }
                char what[96];std::snprintf(what,sizeof what,"touching boxes, camera step (%.2f %.2f %.2f, %.1f deg)",st[0],st[1],st[2],st[3]);
                check(n>300 && bad==0,std::string(what)+": "+std::to_string(bad)+" of "+std::to_string(n)+" box pixels show the background (want 0); band: "+std::to_string(band_bg)+" box px as background, "+std::to_string(band_box)+" background px as box");
                agree(o,s,p,what);
            }
        }
        {   // 13. round 7 (headset: a holstered weapon along the thigh ghosts while walking): an item the body carries (mask 251) hangs inside a
            // stepping thigh's capsule. It moves by the torso rule only (rest(P + torso_step * w), w from rho at the pelvis to 1 at the neck),
            // never by the leg's step; a held bar (253) still follows its hand
            const Box item{I9,{.15,-.6,-1.12},{.06,.14,.01},70.f,251},bar{I9,{-.35,-.2,-.9},{.12,.03,.02},100.f,253};
            const std::vector<Box> sc{wall,item,bar};const Source s=render_source(sc,JX,JY);
            auto p=base(JX,JY);p.rest.t={.01,0,0};p.hand_on={true,false};p.palm[0]=bar.t;p.hand[0].t={.05,.02,0};
            p.body_on=true;p.body_up={0,1,0};p.body_axis={0,-1,-1.2};
            p.torso_on=true;p.torso_step={.03,.005,0};p.torso_rho=.3;p.torso_pelvis_h=.45;p.torso_neck_h=.95;
            p.legs_on=true;p.legs_local=true;
            const std::array<std::array<double,4>,4> leg{{{.1,-.45,-1.17,.12},{.1,-.75,-1.17,.10},{.1,-.95,-1.12,.08},{.1,-.95,-1.0,0}}};
            for(std::size_t i=0;i<4;++i) {p.leg_point[i]=leg[i];p.leg_point[i+4]=leg[i];p.leg_point[i+4][0]+=5;}
            p.leg_step[0]={.08,0,0};p.leg_step[1]={.12,.01,0};p.leg_step[2]={.12,.01,0};p.leg_step[3]={.12,.01,0};
            const auto o=gpu_run(device.Get(),context.Get(),pass,s.cpu,p);
            // each interior pixel of the item / the bar: its decoded source point moved by the rule must land on the pixel
            const auto land_error=[&](const Box& b,const auto& disp,std::size_t& n) {
                double w=0;n=0;
                for(int y=1;y<N-1;++y) for(int x=1;x<N-1;++x) {
                    bool inner=true;
                    for(int v=-1;v<=1 && inner;++v) for(int u=-1;u<=1;++u) inner=inner && std::abs(o[static_cast<std::size_t>((y+v)*N+x+u)][2]-b.id)<1e-3f;
                    if(!inner) continue;
                    const Px& c=o[static_cast<std::size_t>(y*N+x)];const V3 P{b.t[0]+c[0],b.t[1]+c[1],b.t[2]+b.half[2]};const V3 X=add(P,disp(P));
                    const double ex=(X[0]/-X[2]+1)/2*N-.5-x,ey=(1-X[1]/-X[2])/2*N-.5-y;w=std::max(w,std::sqrt(ex*ex+ey*ey));++n;
                }
                return w;
            };
            const auto torso_rule=[&](const V3& P) {const double h=P[1]+1,wt=.3+.7*std::clamp((h-.45)/.5,0.,1.);return V3{.01+.03*wt,.005*wt,0};};
            const auto leg_rule=[&](const V3& P) {const double u=std::clamp((-.45-P[1])/.3,0.,1.);return V3{.01+.08+.04*u,.01*u,0};};
            std::size_t n1,n2,n3;const double wt=land_error(item,torso_rule,n1),wl=land_error(item,leg_rule,n2),wb=land_error(bar,[](const V3&) {return V3{.05,.02,0};},n3);
            check(n1>12 && wt<BODYFILL_EDGE_PX,"body-carried item (251) in a stepping thigh's capsule: torso rule max "+fmt(wt)+" px over "+std::to_string(n1)+" pixels (the leg's step would be "+fmt(wl)+" px off)");
            check(n3>8 && wb<.1,"held bar (253) follows its hand: max "+fmt(wb)+" px over "+std::to_string(n3)+" pixels");
            agree(o,s,p,"body-carried item");
        }
        {   // 14. 2026-12-02 (user, Virtual Desktop: "a thin white line" where a hand comes near a held sword or prop): one held thing (253)
            // reaching from one palm to the other over a bright wall, no weapon tips. The side of each texel comes from the nearer palm, so the
            // two halves take the two hands' steps (apart by 1-2 cm) and the splat opens a crack along the middle. Inside each row's run of
            // the held thing no pixel may show the wall.
            const Box bar{I9,{0,-.3,-.9},{.2,.04,.03},100.f,253};
            const std::vector<Box> sc{wall,bar};const Source s=render_source(sc,JX,JY);
            for(const double d:{.01,.02}) {
                auto p=base(JX,JY);p.hand_on={true,true};p.palm[0]={-.18,-.3,-.9};p.palm[1]={.18,-.3,-.9};p.hand[0].t={-d,0,0};p.hand[1].t={d,0,0};
                const auto o=gpu_run(device.Get(),context.Get(),pass,s.cpu,p);
                std::size_t cracks=0,px=0;
                for(int y=0;y<N;++y) {
                    int first=-1,last=-1;for(int x=0;x<N;++x) if(std::abs(o[static_cast<std::size_t>(y*N+x)][2]-100.f)<1e-3f) {if(first<0) first=x;last=x;++px;}
                    for(int x=first+1;first>=0 && x<last;++x) cracks+=std::abs(o[static_cast<std::size_t>(y*N+x)][2]-100.f)>=1e-3f;
                }
                check(px>80 && cracks==0,"held thing across both palms (hands "+std::to_string(static_cast<int>(d*200))+" cm apart): "+std::to_string(cracks)+" crack pixels inside it over "+std::to_string(px)+" held pixels (want 0)");
                agree(o,s,p,"held thing across both palms");
            }
        }
        {   // 15. 2026-12-02 (user, v1585 VD: "a thin white line" with a sword close to the hand, after test 14's fix): the rig mask misses a 1 px
            // rim of a held thing (its depth-epsilon test at the silhouette). The rim then stays as world while the thing moves with the hand: a thin
            // line of its colour left behind. Outside the moved thing's footprint (1 px band aside) no pixel may show it.
            const Box blade{rot({0,0,1},20),{.05,-.25,-.9},{.16,.035,.01},100.f,253};
            const std::vector<Box> sc{wall,blade};Source s=render_source(sc,JX,JY);
            {   // erode the held mask by 1 px (a miss at every silhouette texel)
                auto r=s.cpu.rig;
                for(int y=0;y<N;++y) for(int x=0;x<N;++x) {
                    const std::size_t i=static_cast<std::size_t>(y*N+x);if(s.cpu.rig[i]!=253) continue;
                    const int dx[4]={1,-1,0,0},dy[4]={0,0,1,-1};
                    for(int k=0;k<4;++k) {const int xx=x+dx[k],yy=y+dy[k];if(xx<0 || yy<0 || xx>=N || yy>=N || s.cpu.rig[static_cast<std::size_t>(yy*N+xx)]!=253) {r[i]=0;break;}}
                }
                s.cpu.rig=r;
            }
            auto p=base(JX,JY);p.hand_on={true,false};p.palm[0]=blade.t;p.hand[0].t={.04,.02,0};
            const auto o=gpu_run(device.Get(),context.Get(),pass,s.cpu,p);
            const auto fb=footprint(blade,p);auto still=p;still.hand[0]={};const auto f0=footprint(blade,still);
            std::size_t trail=0,blade_px=0,spread=0;
            for(int y=0;y<N;++y) for(int x=0;x<N;++x) {
                const std::size_t i=static_cast<std::size_t>(y*N+x);const bool isb=std::abs(o[i][2]-100.f)<1e-3f;blade_px+=isb;
                if(isb && !near_in(fb,x,y,1,true)) {if(near_in(f0,x,y,0,true)) ++trail;else ++spread;}   // left at the old place / elsewhere
            }
            if(spread) std::printf("   (held blade: %zu blade pixels outside both footprints: splat rounding)\n",spread);
            check(blade_px>40 && trail<=1,"held blade with a 1 px mask rim missing: "+std::to_string(trail)+" blade pixels left at its old place (want <= 1: 4 without the 1 px widening; the tip, whose rim touches no core, stays)");
            agree(o,s,p,"held blade, rim missing");
        }
        {   // 16. 2026-12-02 (user, headset: "a thin bright line next to hands and held weapons when one is near the other hand"): a held bar
            // (253) in front of the other hand (254, or a thing held on palm 1) moves right: its trailing strip uncovers the other hand, a true
            // disocclusion at another depth (the cracks refuse, Fill never seeds from the rig). Inside the other's footprint (1 px eroded), off
            // the bar (1 px grown), no pixel may be anything but the other; 16b: its edge behind the bar must not grow (<= 7 px per row)
            const auto run16=[&](const char* what,float oid,unsigned char omask,double ox,bool over) {
                const Box other{I9,{ox,-.3,-.90},{.20,.12,.02},60.f,omask},bar{I9,{0,-.3,-.80},{.03,.16,.01},100.f,253};
                const std::vector<Box> sc{wall,other,bar};const Source s=render_source(sc,JX,JY);(void)oid;
                for(const double d:{.01,.02,.04}) {
                    auto p=base(JX,JY);p.hand_on={true,true};p.palm[0]=bar.t;p.palm[1]={0,-.3,-.90};p.hand[0].t={d,0,0};
                    const auto o=gpu_run(device.Get(),context.Get(),pass,s.cpu,p);
                    auto still=p;still.hand[0]={};const auto fo=footprint(other,still),fb=footprint(bar,p);
                    std::size_t bad=0,tot=0,barx=0,rowmax=0;
                    for(int y=0;y<N;++y) {
                        std::size_t row=0;
                        for(int x=0;x<N;++x) {
                            const std::size_t i=static_cast<std::size_t>(y*N+x);
                            if(!near_in(fb,x,y,1,true)) {
                                if(over && !near_in(fo,x,y,1,false)) {++tot;bad+=std::abs(o[i][2]-60.f)>1e-3f;}
                                if(!over && std::abs(o[i][2]-60.f)<1e-3f && !near_in(fo,x,y,1,true)) ++row;
                            }
                            if(std::abs(o[i][2]-100.f)<1e-3f && !near_in(fb,x,y,1,true)) ++barx;
                        }
                        rowmax=std::max(rowmax,row);
                    }
                    const std::string tag=std::string(what)+" (bar "+std::to_string(static_cast<int>(d*100))+" cm)";
                    if(over) check(tot>100 && bad==0 && barx==0,tag+": "+std::to_string(bad)+" of "+std::to_string(tot)+" pixels inside the other not the other, "+std::to_string(barx)+" bar pixels outside the bar (want 0)");
                    else check(rowmax<=7,tag+": other's colour "+std::to_string(rowmax)+" px per row outside its footprint (want <= 7)");
                    agree(o,s,p,tag.c_str());
                }
            };
            run16("rig over rig (hand 254)",60.f,254,0.0,true);
            run16("rig over rig (held 253 on palm 1)",60.f,253,0.0,true);
            run16("rig over rig, edge behind the bar",60.f,254,-.20,false);
        }
        {   // 16d. 2026-12-03 (user, headset v1597: the line on the fingers when a hand meets the other hand): the left hand (254, elbow -> palm,
            // fingers 9 cm past the palm) reaches to the right palm 3 cm beyond its fingertips; the right hand moves away. Sided by palm -> elbow,
            // the fingertips were nearer the right palm: they left with the right hand and tore. Inside the left hand's footprint (1 px eroded),
            // off the right hand (1 px grown, both places), no pixel may be anything but the left hand.
            const Box left{I9,{-.17,-.3,-.6},{.23,.05,.03},60.f,254},right{I9,{.255,-.3,-.6},{.2,.05,.03},100.f,254};
            const std::vector<Box> sc{wall,left,right};const Source s=render_source(sc,JX,JY);
            for(const double d:{.02,.04,.06}) {
                auto p=base(JX,JY);p.hand_on={true,true};p.palm[0]={-.05,-.3,-.6};p.elbow_at[0]={-.4,-.3,-.6,1};
                p.palm[1]={.055,-.3,-.6};p.elbow_at[1]={.455,-.3,-.6,1};p.hand[1].t={d,0,0};
                const auto o=gpu_run(device.Get(),context.Get(),pass,s.cpu,p);
                auto still=p;still.hand[1]={};Box rm=right;rm.t[0]+=d;   // (the right box placed by hand: its far end blends to rest, the near end moves d)
                const auto fl=footprint(left,still),fr=footprint(rm,still),fr0=footprint(right,still);
                std::size_t bad=0,tot=0;
                for(int y=0;y<N;++y) for(int x=0;x<N;++x) {
                    if(near_in(fr,x,y,1,true) || near_in(fr0,x,y,1,true) || near_in(fl,x,y,1,false)) continue;
                    ++tot;bad+=std::abs(o[static_cast<std::size_t>(y*N+x)][2]-60.f)>1e-3f;
                }
                check(tot>100 && bad==0,"left fingers at the right palm (right hand "+std::to_string(static_cast<int>(d*100))+" cm): "+std::to_string(bad)+" of "+std::to_string(tot)+" left-hand pixels not the left hand (want 0)");
                agree(o,s,p,"fingers at the other palm");
            }
        }
        {   // 16c. 2026-12-03 (user, headset: the line still shows "pointing the sword into my sleeve"): a blade held by the right hand (253, palm 1
            // at its top, tip 1 at its bottom) lies across the LEFT forearm (254, palm 0 -> elbow 0), 10 cm in front; the right hand moves. The arm
            // texels were sided by the nearer palm -> weapon segment: the blade's, so the sleeve under it moved with the sword and tore. Inside the
            // arm's footprint (1 px eroded), off the blade (1 px grown, both places), no pixel may be anything but the arm.
            const Box arm{I9,{-.2,-.3,-.6},{.2,.06,.03},60.f,254},blade{I9,{-.2,-.3,-.5},{.015,.2,.01},100.f,253};
            const std::vector<Box> sc{wall,arm,blade};const Source s=render_source(sc,JX,JY);
            for(const double d:{.01,.02,.04}) {
                auto p=base(JX,JY);p.hand_on={true,true};p.palm[0]={0,-.3,-.6};p.elbow_at[0]={-.4,-.3,-.6,1};
                p.palm[1]={-.2,-.1,-.5};p.tip[1]={-.2,-.5,-.5};p.tip_on={false,true};p.hand[1].t={d,0,0};
                const auto o=gpu_run(device.Get(),context.Get(),pass,s.cpu,p);
                auto still=p;still.hand[1]={};Box bm=blade;bm.t[0]+=d;   // (the fixture sides held boxes by palm only: the moved blade placed by hand)
                const auto fa=footprint(arm,still),fb=footprint(bm,still),fb0=footprint(blade,still);
                std::size_t bad=0,tot=0;
                for(int y=0;y<N;++y) for(int x=0;x<N;++x) {
                    if(near_in(fb,x,y,1,true) || near_in(fb0,x,y,1,true) || near_in(fa,x,y,1,false)) continue;   // (near_in false: off the 1 px eroded inside)
                    ++tot;{const float v=o[static_cast<std::size_t>(y*N+x)][2];if(std::abs(v-60.f)>1e-3f) {++bad;if(std::getenv("DBG16C")) std::printf("   bad %d,%d v=%g\n",x,y,v);}}
                }
                check(tot>100 && bad==0,"right-hand blade across the left sleeve (blade "+std::to_string(static_cast<int>(d*100))+" cm): "+std::to_string(bad)+" of "+std::to_string(tot)+" sleeve pixels not the sleeve (want 0)");
                agree(o,s,p,"blade across the other sleeve");
            }
        }
        {   // 16e. 2026-12-03 (user, headset: a sword crossing the other hand's weapon tears, a thin background line): a pistol-like box held by
            // hand 0 (253, palm 0 at its grip end, tip 0 at its muzzle) and a blade held by hand 1 (253) crossing 3 cm in front of it; the blade's
            // hand moves. By geometry (the nearer palm-to-tip segment) the pistol's texels beside the blade are nearer the blade's segment: they
            // left with the sword and tore. With the side texture (each held draw's own hand) every pistol pixel stays: inside the pistol's
            // footprint (1 px eroded), off the blade (1 px grown, both places), no pixel may be anything but the pistol at rest (its own point within
            // 4 mm: a strip that left with the blade lands on the pistol again, shifted).
            Box pistol{I9,{0,-.3,-.6},{.12,.09,.02},60.f,253},blade{I9,{0,-.3,-.55},{.012,.2,.01},100.f,253};pistol.side=1;blade.side=2;
            const std::vector<Box> sc{wall,pistol,blade};const Source s=render_source(sc,JX,JY);Source bare=s;bare.cpu.side.clear();
            for(const double d:{.01,.02,.04}) {
                auto p=base(JX,JY);p.hand_on={true,true};p.palm[0]={-.12,-.3,-.6};p.tip[0]={.12,-.3,-.6};
                p.palm[1]={0,-.1,-.55};p.tip[1]={0,-.5,-.55};p.tip_on={true,true};p.hand[1].t={d,0,0};
                auto still=p;still.hand[1]={};Box bm=blade;bm.t[0]+=d;   // (the fixture sides held boxes by palm only: the moved blade placed by hand)
                const auto fp=footprint(pistol,still),fb=footprint(bm,still),fb0=footprint(blade,still);
                const auto count=[&](const std::vector<Px>& o,std::size_t& tot) {
                    std::size_t bad=0;tot=0;
                    for(int y=0;y<N;++y) for(int x=0;x<N;++x) {
                        if(near_in(fb,x,y,1,true) || near_in(fb0,x,y,1,true) || near_in(fp,x,y,1,false)) continue;
                        const std::size_t i=static_cast<std::size_t>(y*N+x);const Px& v=o[i];const Px& w=s.cpu.colour[i];   // the camera rests: a still pistol pixel shows its source texel
                        ++tot;bad+=std::abs(v[2]-60.f)>1e-3f || std::abs(v[0]-w[0])>.004f || std::abs(v[1]-w[1])>.004f;
                    }
                    return bad;
                };
                const std::string tag="blade of hand 1 across the pistol of hand 0 (blade "+std::to_string(static_cast<int>(d*100))+" cm)";
                std::size_t tot=0;const auto o=gpu_run(device.Get(),context.Get(),pass,s.cpu,p);const std::size_t bad=count(o,tot);
                check(tot>100 && bad==0,tag+": "+std::to_string(bad)+" of "+std::to_string(tot)+" pistol pixels not the pistol at rest (want 0)");
                agree(o,s,p,tag);
                const auto ob=gpu_run(device.Get(),context.Get(),pass,bare.cpu,p);const std::size_t badb=count(ob,tot);
                check(badb>0,tag+" without the side texture, for comparison: "+std::to_string(badb)+" of "+std::to_string(tot)+" pistol pixels not the pistol at rest (the tear the check above sees)");
                agree(ob,bare,p,tag+", sides unknown");
            }
        }
        {   // 17. (measure only) the same bar over a near WORLD crate (mask 0): wall-coloured pixels inside the crate's footprint near its edge
            const Box crate2{I9,{0,-.3,-.90},{.20,.12,.02},.25f,0},bar{I9,{0,-.3,-.80},{.03,.16,.01},100.f,253};
            const std::vector<Box> sc{wall,crate2,bar};const Source s=render_source(sc,JX,JY);
            for(const double d:{.01,.02,.04}) {
                auto p=base(JX,JY);p.hand_on={true,false};p.palm[0]=bar.t;p.hand[0].t={d,0,0};
                const auto o=gpu_run(device.Get(),context.Get(),pass,s.cpu,p);const auto fc=footprint(crate2,p),fb=footprint(bar,p);
                std::size_t wallpx=0;
                for(int y=0;y<N;++y) for(int x=0;x<N;++x) if(!near_in(fb,x,y,1,true) && !near_in(fc,x,y,1,false) && near_in(fc,x,y,4,false) && o[static_cast<std::size_t>(y*N+x)][2]<.05f) ++wallpx;
                std::printf("   (17 measure: near crate, bar %d cm: %zu wall-coloured pixels inside the crate near its edge)\n",static_cast<int>(d*100),wallpx);
            }
        }
        {   // 18. (measure only) a mover behind the bar: wall-coloured pixels inside the mover's footprint, off the bar
            const Box mv{I9,{0,-.3,-1.0},{.20,.12,.05},10.f,0,{.3,-.12,0},10.f},bar{I9,{0,-.3,-.80},{.03,.16,.01},100.f,253};
            const std::vector<Box> sc{wall,mv,bar};const Source s=render_source(sc,JX,JY);
            for(const double d:{.01,.02,.04}) {
                auto p=base(JX,JY);p.motion_share=.5;p.hand_on={true,false};p.palm[0]=bar.t;p.hand[0].t={d,0,0};
                const auto o=gpu_run(device.Get(),context.Get(),pass,s.cpu,p);const auto fm=footprint(mv,p),fb=footprint(bar,p);
                std::size_t wallpx=0;
                for(int y=0;y<N;++y) for(int x=0;x<N;++x) if(!near_in(fb,x,y,1,true) && !near_in(fm,x,y,1,false) && o[static_cast<std::size_t>(y*N+x)][2]<.05f) ++wallpx;
                std::printf("   (18 measure: mover behind the bar, bar %d cm: %zu wall-coloured pixels inside the mover)\n",static_cast<int>(d*100),wallpx);
            }
        }
        {   // 19. 2026-12-03 (user: "glass objects look doubled while you move with Spacewarp on"): glass writes no depth, so its texels were
            // moved with the depth of the opaque surface behind them. A glass pane 1 m ahead before the wall at 4 m, the camera 12 cm right
            // (5.8 px of the pane, 1.4 of the wall): with the glass layer the pane lands where the pane drawn solid would; without, on the wall
            Box pane{I9,{0,0,-1},{.3,.3,.005},50.f,0};pane.glass=true;
            const auto measure=[&](const std::vector<Px>& o,const Truth& t,const Source& src,double& w,std::size_t& n,std::size_t& mism,std::size_t& stray) {
                w=worst(o,t,[&](std::size_t i) {return t.seen[i] && t.box[i]==1;},n,mism);stray=0;
                for(int y=0;y<N;++y) for(int x=0;x<N;++x) {
                    bool was=false;for(int v=-2;v<=2 && !was;++v) for(int u=-2;u<=2;++u) {const int xx=x+u,yy=y+v;was=was || (xx>=0 && yy>=0 && xx<N && yy<N && src.box[static_cast<std::size_t>(yy*N+xx)]==1);}
                    if(!was && !box_near(t,x,y,1,2) && o[static_cast<std::size_t>(y*N+x)][2]>.9f) ++stray;   // (its old place: the uncovered strip's blend, as for a solid pane)
                }
            };
            {
                const std::vector<Box> sc{wall,pane};const Source s=render_source(sc,JX,JY);
                auto p=base(JX,JY);p.c={.12,0,0};const Truth t=render_truth(sc,p,s);
                double w;std::size_t n,mism,stray;
                const auto o=gpu_run(device.Get(),context.Get(),pass,s.cpu,p);measure(o,t,s,w,n,mism,stray);
                {Box solid=pane;solid.glass=false;const std::vector<Box> ss{wall,solid};const Source s2=render_source(ss,JX,JY);
                 const auto os=gpu_run(device.Get(),context.Get(),pass,s2.cpu,p);
                 check(std::memcmp(os.data(),o.data(),o.size()*sizeof(Px))==0,"glass_pane = the same pane drawn solid (writing depth), bit for bit");}
                check(n>300 && mism==0 && w<.5 && stray==0,"glass_pane: max "+fmt(w)+" px over "+std::to_string(n)+" pane pixels, "+std::to_string(mism)+" other surfaces, "+std::to_string(stray)+" pane-coloured pixels > 2 px outside it and its old place (want < 0.5, 0, 0)");
                agree(o,s,p,"glass_pane");
                Source bare=s;bare.cpu.glass.clear();
                const auto o0=gpu_run(device.Get(),context.Get(),pass,bare.cpu,p);measure(o0,t,s,w,n,mism,stray);
                check(mism>0 || w>=2,"glass_pane without the glass layer, for comparison: max "+fmt(w)+" px, "+std::to_string(mism)+" of "+std::to_string(n)+" other surfaces, "+std::to_string(stray)+" stray (the doubling the check above sees)");
            }
            {   // a mover behind the pane: its motion vector lies under the pane's texels; the pane stays (a glass texel is never a mover)
                const Box mv{I9,{0,0,-2},{.5,.5,.1},10.f,0,{.3,-.12,0},10.f};
                const std::vector<Box> sc{wall,pane,mv};const Source s=render_source(sc,JX,JY);
                auto p=base(JX,JY);p.c={.12,0,0};p.motion_share=.5;const Truth t=render_truth(sc,p,s);
                double w;std::size_t n,mism,stray;
                const auto o=gpu_run(device.Get(),context.Get(),pass,s.cpu,p);measure(o,t,s,w,n,mism,stray);
                check(n>300 && mism==0 && w<.5 && stray==0,"glass_pane over a mover: max "+fmt(w)+" px over "+std::to_string(n)+" pane pixels, "+std::to_string(mism)+" other surfaces, "+std::to_string(stray)+" stray");
                agree(o,s,p,"glass_pane over a mover");
            }
        }
        {   // 20. glass_held: a held glass (mask 253 on its texels, from the glass layer) moves with its hand at its own depth
            Box pane{I9,{.35,-.3,-.8},{.12,.1,.005},50.f,253};pane.glass=true;
            const std::vector<Box> sc{wall,pane};const Source s=render_source(sc,JX,JY);
            auto p=base(JX,JY);p.hand_on={true,false};p.palm[0]=pane.t;p.hand[0].t={.02,0,0};const Truth t=render_truth(sc,p,s);
            const auto o=gpu_run(device.Get(),context.Get(),pass,s.cpu,p);
            std::size_t n,mism,stray=0;const double w=worst(o,t,[&](std::size_t i) {return t.seen[i] && t.box[i]==1;},n,mism);
            for(int y=0;y<N;++y) for(int x=0;x<N;++x) if(!box_near(t,x,y,1,2) && o[static_cast<std::size_t>(y*N+x)][2]>.9f) ++stray;
            check(n>30 && mism==0 && w<.5 && stray==0,"glass_held: max "+fmt(w)+" px over "+std::to_string(n)+" interior pixels, "+std::to_string(mism)+" other surfaces, "+std::to_string(stray)+" stray (want < 0.5, 0, 0)");
            agree(o,s,p,"glass_held");
        }
        {   // 21. glass_none: a glass input without any glass (all 0) gives the bits of no glass input
            auto p=base(JX,JY);p.c={.08,.03,-.05};p.m=rot({0,1,0},.8);p.motion_share=.5;
            Source z=jittered;z.cpu.glass.assign(N*N,0.f);
            const auto o=gpu_run(device.Get(),context.Get(),pass,jittered.cpu,p),oz=gpu_run(device.Get(),context.Get(),pass,z.cpu,p);
            check(std::memcmp(o.data(),oz.data(),o.size()*sizeof(Px))==0,"glass_none: an empty glass layer = no glass input, bit for bit");
            agree(oz,z,p,"glass_none");
        }
        {   // 22. glass_walk (known issue since v1598: "bottles and drinking glasses can show slight ghosting while you walk"). Colour is a
            // photo here, not surface coordinates: a textured wall, and a glass texel = tint x what lies behind it + its own look fixed on the
            // glass surface (a highlight, an etched pattern). The glass layer moves a glass texel at the glass's depth, so what is seen THROUGH
            // the glass moves with the glass, not with the wall behind it (walking parallax). Scored: the colour error inside the glass and on
            // its own look, against the moved scene ray-cast with the same shading.
            // 2026-12-04 (v1603): looks with a per-channel tint and a wall with 8 px cells + a gradient; metrics for the LEADING strip (pixels inside the
            // moved glass whose wall point was seen directly, outside the glass, in the source) and the TRAILING strip (wall pixels within 24 px of the
            // glass whose wall point was behind the glass in the source); mode 3 = the vote + the strips (glass_strips); the speckle test (22b).
            struct Look {const char* name;double tint[3],spot,etch;int wall;};   // transmission per channel, highlight, etched pattern (the glass's own texture), wall: 0 = 30 cm checker + sine, 1 = 8 px checker + gradient
            const auto tex=[](int wall,const Box& b,const V3& l) {
                if(wall==1) {   // the wall at 3 m: 8 px cells = 50 cm, with a gradient across the whole wall
                    const int cx=static_cast<int>(std::floor(l[0]/.5)),cy=static_cast<int>(std::floor(l[1]/.5));
                    const double v=(((cx+cy)&1)?.7:.25)+.2*(l[0]/12+l[1]/12+.5);
                    return Px{static_cast<float>(v),static_cast<float>(v*.9+.05),static_cast<float>(v*.7+.1),1};
                }
                const int cx=static_cast<int>(std::floor(l[0]/.3)),cy=static_cast<int>(std::floor(l[1]/.3));
                const double v=(((cx+cy)&1)?.75:.2)+.08*std::sin(l[0]*23+b.id)*std::cos(l[1]*19);
                return Px{static_cast<float>(v),static_cast<float>(v*.9+.05),static_cast<float>(v*.7+.1),1};
            };
            const auto own=[](const Look& g,const V3& l) {
                const double dx=l[0]-.06,dy=l[1]-.1;
                return g.spot*std::exp(-(dx*dx+dy*dy)/(2*.05*.05))+g.etch*(std::sin(l[0]*40)*std::sin(l[1]*40)>0?1:0);
            };
            const auto photo=[&](const std::vector<Box>& sc,const Look& g,V3 o,V3 d) {
                const auto opaque=[&](const Hit& x) {return x.box<0?Px{.55f,.65f,.85f,1}:tex(g.wall,sc[static_cast<std::size_t>(x.box)],x.local);};
                const Hit h=cast(sc,o,d);
                if(h.box<0 || !sc[static_cast<std::size_t>(h.box)].glass) return opaque(h);
                const Px b=opaque(cast(sc,o,d,true));const double a=own(g,h.local);
                return Px{static_cast<float>(g.tint[0]*b[0]+a),static_cast<float>(g.tint[1]*b[1]+a),static_cast<float>(g.tint[2]*b[2]+a+.03),1};
            };
            const auto noise=[](int x,int y,int frame) {   // +-1.5 %, deterministic
                unsigned h=static_cast<unsigned>(x)*73856093u^static_cast<unsigned>(y)*19349663u^static_cast<unsigned>(frame)*83492791u;h^=h>>13;h*=0x5bd1e995u;h^=h>>15;
                return 1+.015*((h&0xffffu)/65535.0*2-1);
            };
            const Box wall3{I9,{0,0,-3},{6,6,.1},0.f,0};
            Box jar{rot({0,1,0},12),{.05,.02,-1},{.22,.3,.1},50.f,0};jar.glass=true;   // a big jar 1 m ahead (~22 x 30 px)
            const std::vector<Box> sc22{wall3,jar};
            // (agree() is not used here: it asks every channel within 1e-3 and this photo's fine texture turns a 0.01 px GPU/CPU float difference
            // into more than that on ~6 % of the pixels; the GPU = CPU check of the vote itself is test 23's, in the lab's own encoding)
            // mode 0: no glass layer, 1: the glass layer (v1598), 2: the glass layer + the vote (v1600; the previous frame from 12 cm back), 3: + the strips (v1603)
            struct M {double inside{},look{},lead{},trail{},free{};std::size_t n_in{},n_look{},n_lead{},n_trail{},n_free{};};
            const auto set_strips=[](d2vr::SpacewarpV2Params& p,bool on) {p.glass_strips=on;};
            // noisy: +-1.5 % noise on both real frames; pjit: the previous frame's samples shifted by that many px (x and y)
            const auto run=[&](const Look& g,const d2vr::SpacewarpV2Params& p0,int mode,M& m,bool noisy=false,double pjit=0,d2vr::SpacewarpV2Cpu* keep=nullptr,std::vector<Px>* keep_out=nullptr,const std::vector<Box>* scn=nullptr,const std::vector<Box>* scp=nullptr) {
                const std::vector<Box>& sc=scn?*scn:sc22;   // 2026-12-05 (v1603): scn the source scene, scp the previous frame's (held glass: the jar carried back); truth = the source scene moved by the steps
                d2vr::SpacewarpV2Params p=p0;p.glass_vote=mode>=2;set_strips(p,mode==3);const V3 back{-p.c[0],-p.c[1],-p.c[2]};
                Source s=render_source(sc,JX,JY,&back);const Cam src;Cam pc;pc.c=back;const std::vector<Box>& scq=scp?*scp:sc;const std::vector<Box> sct=moved(sc,p);
                for(int y=0;y<N;++y) for(int x=0;x<N;++x) {const std::size_t i=static_cast<std::size_t>(y*N+x);
                    s.cpu.colour[i]=photo(sc,g,src.c,ray(src,(x+.5)/N,(y+.5)/N));s.cpu.prev_colour[i]=photo(scq,g,pc.c,ray(pc,(x+.5+pjit)/N,(y+.5+pjit)/N));
                    if(noisy) for(int c=0;c<3;++c) {s.cpu.colour[i][static_cast<std::size_t>(c)]*=static_cast<float>(noise(x,y,1));s.cpu.prev_colour[i][static_cast<std::size_t>(c)]*=static_cast<float>(noise(x,y,2));}}
                if(mode==0) s.cpu.glass.clear();
                const auto o=gpu_run(device.Get(),context.Get(),pass,s.cpu,p);
                if(keep) *keep=s.cpu;if(keep_out) *keep_out=o;
                Cam cam;cam.m=p.m;cam.c=p.c;m=M{};
                if(const char* dir=std::getenv("SW2_DUMP")) {   // pictures for the report: source, generated (per mode) and truth, N x N RGBA floats
                    const auto put=[&](const std::string& tag,const std::vector<Px>& img) {if(FILE* f=std::fopen((std::string(dir)+"/g22_"+g.name+"_"+tag+".f32").c_str(),"wb")) {std::fwrite(img.data(),sizeof(Px),img.size(),f);std::fclose(f);}};
                    put("mode"+std::to_string(mode),o);
                    if(mode==1) {std::vector<Px> t(o.size());for(int y=0;y<N;++y) for(int x=0;x<N;++x) t[static_cast<std::size_t>(y*N+x)]=photo(sct,g,cam.c,ray(cam,(x+.5)/N,(y+.5)/N));put("truth",t);put("source",s.cpu.colour);}
                }
                std::vector<char> og(N*N,0);   // the moved glass in the generated frame
                for(int y=0;y<N;++y) for(int x=0;x<N;++x) og[static_cast<std::size_t>(y*N+x)]=cast(sct,cam.c,ray(cam,(x+.5)/N,(y+.5)/N)).box==1;
                const auto wall_src=[&](const V3& d,int& sx,int& sy) {   // the wall point of the pixel ray, where the source saw it
                    const Hit hb=cast(sct,cam.c,d,true);const V3 X=add(cam.c,{d[0]*hb.s,d[1]*hb.s,d[2]*hb.s});
                    sx=static_cast<int>(std::lround((X[0]/-X[2]+1)/2*N-.5));sy=static_cast<int>(std::lround((1-X[1]/-X[2])/2*N-.5));return hb.box>=0 && sx>=3 && sy>=3 && sx<N-3 && sy<N-3;
                };
                const auto src_box=[&](int sx,int sy,int want,bool all,int r=3) {   // (2r+1)^2 source texels: all (or none) are box `want`
                    for(int v=-r;v<=r;++v) for(int u=-r;u<=r;++u) if((s.box[static_cast<std::size_t>((sy+v)*N+sx+u)]==want)!=all) return false;return true;
                };
                for(int y=2;y<N-2;++y) for(int x=2;x<N-2;++x) {
                    const std::size_t i=static_cast<std::size_t>(y*N+x);
                    const V3 d=ray(cam,(x+.5)/N,(y+.5)/N);const Px t=photo(sct,g,cam.c,d),&q=o[i];
                    const double e=(std::abs(q[0]-t[0])+std::abs(q[1]-t[1])+std::abs(q[2]-t[2]))/3;
                    bool all=true;   // the glass 2 px around: its interior here
                    for(int v=-2;v<=2 && all;++v) for(int u=-2;u<=2;++u) all=all && og[static_cast<std::size_t>((y+v)*N+x+u)];
                    if(all) {
                        m.inside+=e;++m.n_in;
                        int sx,sy;if(wall_src(d,sx,sy)) {if(src_box(sx,sy,1,true)) {m.free+=e;++m.n_free;} else if(src_box(sx,sy,1,false)) {m.lead+=e;++m.n_lead;}}
                        if(own(g,cast(sct,cam.c,d).local)>.25) {m.look+=e;++m.n_look;}
                        continue;
                    }
                    bool out=true,close_by=false;   // outside the glass (1 px margin), within 24 px of it
                    for(int v=-24;v<=24;++v) for(int u=-24;u<=24;++u) {const int xx=x+u,yy=y+v;if(xx<0 || yy<0 || xx>=N || yy>=N || !og[static_cast<std::size_t>(yy*N+xx)]) continue;close_by=true;if(std::abs(u)<=1 && std::abs(v)<=1) out=false;}
                    if(out && close_by && cast(sct,cam.c,d).box==0) {int sx,sy;if(wall_src(d,sx,sy) && src_box(sx,sy,1,true,1)) {m.trail+=e;++m.n_trail;}}
                }
                if(m.n_in) m.inside/=static_cast<double>(m.n_in);
                if(m.n_look) m.look/=static_cast<double>(m.n_look);
                if(m.n_free) m.free/=static_cast<double>(m.n_free);
                if(m.n_lead) m.lead/=static_cast<double>(m.n_lead);
                if(m.n_trail) m.trail/=static_cast<double>(m.n_trail);
            };
            auto p=base(JX,JY);p.c={.12,0,-.04};   // a walking step (the lab's 96 px make it large: jar ~5.8 px, wall ~1.9 px)
            p.prev_world.t={p.c[0],p.c[1],p.c[2]};p.prev_colour_tan={-1,1,1,-1};   // the previous frame: the camera at -c (a constant-velocity walk)
            const Look looks[]{{"clear",{.85,.85,.85},0,0,0},{"tinted+highlight",{.55,.55,.55},.6,0,0},{"etched",{.35,.35,.35},0,.35,0},{"green",{.5,.8,.4},0,0,0},{"textured",{.85,.85,.85},0,0,1},{"green+textured",{.5,.8,.4},0,0,1}};
            for(const Look& g:looks) {
                M a[4];for(int mode=0;mode<4;++mode) run(g,p,mode,a[mode]);   // a[1] v1598, a[0] no layer, a[2] vote, a[3] vote + strips
                const bool plain=std::strcmp(g.name,"clear")==0 || std::strcmp(g.name,"tinted+highlight")==0 || std::strcmp(g.name,"etched")==0;
                std::printf("   (22 measure %s: inside the glass mean colour error %s with the glass layer (v1598), %s without (%zu px), %s with the vote (v1600), %s with the strips (v1603); on its own look %s / %s / %s / %s (%zu px))\n",
                    g.name,fmt(a[1].inside).c_str(),fmt(a[0].inside).c_str(),a[1].n_in,fmt(a[2].inside).c_str(),fmt(a[3].inside).c_str(),fmt(a[1].look).c_str(),fmt(a[0].look).c_str(),fmt(a[2].look).c_str(),fmt(a[3].look).c_str(),a[1].n_look);
                std::printf("   (22 measure %s: without the leading strip (%zu px): %s / %s / %s / %s (v1598 / no layer / vote / strips))\n",g.name,a[1].n_free,fmt(a[1].free).c_str(),fmt(a[0].free).c_str(),fmt(a[2].free).c_str(),fmt(a[3].free).c_str());
                std::printf("   (22 measure %s: LEADING strip (%zu px): %s / %s / %s / %s;  TRAILING strip (%zu px): %s / %s / %s / %s (v1598 / no layer / vote / strips))\n",g.name,a[1].n_lead,fmt(a[1].lead).c_str(),fmt(a[0].lead).c_str(),fmt(a[2].lead).c_str(),fmt(a[3].lead).c_str(),a[1].n_trail,fmt(a[1].trail).c_str(),fmt(a[0].trail).c_str(),fmt(a[2].trail).c_str(),fmt(a[3].trail).c_str());
                if(plain) {
                    check(a[2].inside<=a[1].inside+1e-6 && (a[1].n_look==0 || a[2].look<=a[1].look+.005),std::string("glass_walk ")+g.name+": the vote is no worse than v1598 inside the glass ("+fmt(a[2].inside)+" vs "+fmt(a[1].inside)+") and on its own look ("+fmt(a[2].look)+" vs "+fmt(a[1].look)+")");
                    if(g.spot==0 && g.etch==0) check(a[2].free<=a[0].free+.01,std::string("glass_walk clear: away from the leading strip the vote is at the no-layer level (")+fmt(a[2].free)+" vs "+fmt(a[0].free)+", want within .01)");
                    check(a[1].n_in>200,std::string("glass_walk ")+g.name+": "+std::to_string(a[1].n_in)+" interior pixels scored (want > 200)");
                }
                
                check(a[3].inside<=a[2].inside+1e-4 && a[3].lead<=a[2].lead+1e-4 && a[3].trail<=a[2].trail+1e-4 && (a[3].n_look==0 || a[3].look<=a[2].look+.005),
                      std::string("glass_walk ")+g.name+": the strips are no worse than the vote: inside "+fmt(a[3].inside)+" vs "+fmt(a[2].inside)+", leading "+fmt(a[3].lead)+" vs "+fmt(a[2].lead)+", trailing "+fmt(a[3].trail)+" vs "+fmt(a[2].trail)+", own look "+fmt(a[3].look)+" vs "+fmt(a[2].look));
                if(std::strcmp(g.name,"clear")==0) check(a[3].n_lead>=20 && a[3].lead<.25*a[2].lead,"glass_walk clear: the leading strip ("+std::to_string(a[3].n_lead)+" px) error "+fmt(a[3].lead)+" vs "+fmt(a[2].lead)+" with the vote (want < a quarter)");
                if(std::strcmp(g.name,"green")==0 || std::strcmp(g.name,"tinted+highlight")==0) check(a[3].n_lead>=20 && a[3].lead<=.7*a[2].lead,std::string("glass_walk ")+g.name+": the leading strip ("+std::to_string(a[3].n_lead)+" px) error "+fmt(a[3].lead)+" vs "+fmt(a[2].lead)+" with the vote (the tile's tint in the vote's second round; want <= 0.7 of it; review finding 5: a mid-tile-first TileTint and a 0.6 bound were tried, tinted+highlight 0.1723/0.2520 = 0.68 > 0.6 and the others worse, so the mean and 0.7 stay)");
                if(g.etch==0) check(a[3].n_trail>=20 && a[3].trail<=.65*a[2].trail,std::string("glass_walk ")+g.name+": the trailing strip ("+std::to_string(a[3].n_trail)+" px) error "+fmt(a[3].trail)+" vs "+fmt(a[2].trail)+" with the vote (want <= 0.65 of it)");
            }
            {   // GPU = CPU reference with the strips on, per-pixel tolerance 0.02 (the fine texture amplifies float differences: see above)
                for(const char* nm:{"clear","green","green+textured"}) for(const Look& g:looks) if(std::strcmp(g.name,nm)==0) {
                    M m;d2vr::SpacewarpV2Cpu cpu;std::vector<Px> o;run(g,p,3,m,false,0,&cpu,&o);auto p3=p;p3.glass_vote=true;p3.glass_strips=true;
                    const auto r=d2vr::spacewarp_v2_reference(cpu,p3,N,N);std::size_t same=0;
                    for(std::size_t i=0;i<o.size();++i) {float e=0;for(int c=0;c<3;++c) e=std::max(e,std::abs(o[i][static_cast<std::size_t>(c)]-r[i][static_cast<std::size_t>(c)]));same+=e<.02f;}
                    check(static_cast<double>(same)/static_cast<double>(o.size())>=.98,std::string("glass_walk ")+g.name+" with the strips: GPU = CPU reference within .02 on "+fmt(100.*static_cast<double>(same)/static_cast<double>(o.size()))+" % of pixels (want >= 98 %)");
                }
            }
            {   // 22b. speckle (v1603): +-1.5 % noise on both real frames and half a pixel between the previous frame's samples and this one's; THROUGH holes and
                // islands inside the clear glass (the source's interior glass texels, the CPU reference's words), and the resulting colour error
                for(const Look& g:{looks[0],looks[4]}) for(const double pjit:{0.0,.5}) {
                    d2vr::SpacewarpV2Params p2=p,p3=p;p2.glass_vote=true;set_strips(p2,false);p3.glass_vote=true;set_strips(p3,true);
                    M m2,m3;d2vr::SpacewarpV2Cpu c2,c3;run(g,p,2,m2,true,pjit,&c2);run(g,p,3,m3,true,pjit,&c3);
                    const auto count=[&](const d2vr::SpacewarpV2Cpu& cpu,const d2vr::SpacewarpV2Params& q,std::size_t& interior,std::size_t& through,std::size_t& holes,std::size_t& islands) {
                        auto k=d2vr::spacewarp_v2_constants(q,N,N,true,true,N,N);k.vote[0]=1;d2vr::sw2_cpu::Ref r(cpu,k);r.classify();
                        const auto thr=[&](int x,int y) {return x>=0 && y>=0 && x<N && y<N && (r.word[static_cast<std::size_t>(y*N+x)]&d2vr::sw2_cpu::THROUGH)!=0;};
                        const auto gl=[&](int x,int y) {return x>=0 && y>=0 && x<N && y<N && cpu.glass[static_cast<std::size_t>(y*N+x)]>cpu.depth[static_cast<std::size_t>(y*N+x)];};
                        interior=through=holes=islands=0;
                        for(int y=3;y<N-3;++y) for(int x=3;x<N-3;++x) {
                            bool in=true;for(int v=-3;v<=3 && in;++v) for(int u=-3;u<=3;++u) in=in && gl(x+u,y+v);
                            if(!in) continue;++interior;int nt=0;for(int j=0;j<8;++j) nt+=thr(x+d2vr::sw2_cpu::DX[j],y+d2vr::sw2_cpu::DY[j]);
                            if(thr(x,y)) {++through;islands+=nt<=2;} else holes+=nt>=6;
                        }
                    };
                    std::size_t i2,t2,h2,s2,i3,t3,h3,s3;count(c2,p2,i2,t2,h2,s2);count(c3,p3,i3,t3,h3,s3);
                    std::printf("   (22b speckle %s, noise +-1.5 %%, previous frame shifted %.1f px: interior glass texels %zu; THROUGH %zu -> %zu with the stabiliser; speckle holes (not THROUGH, >= 6 of 8 neighbours THROUGH) %zu -> %zu; islands (THROUGH, <= 2 neighbours) %zu -> %zu; inside the glass mean colour error %s -> %s; trailing %s -> %s)\n",
                        g.name,pjit,i2,t2,t3,h2,h3,s2,s3,fmt(m2.inside).c_str(),fmt(m3.inside).c_str(),fmt(m2.trail).c_str(),fmt(m3.trail).c_str());
                    (void)i3;
                    check(t3>=t2 && h3<=h2 && s3<=s2 && m3.inside<=m2.inside+1e-4 && m3.trail<=m2.trail+1e-4,std::string("glass_speckle ")+g.name+" (previous frame shifted "+fmt(pjit)+" px): the stabiliser+strips are no worse: THROUGH "+std::to_string(t2)+" -> "+std::to_string(t3)+", speckle holes "+std::to_string(h2)+" -> "+std::to_string(h3)+", islands "+std::to_string(s2)+" -> "+std::to_string(s3)+", error "+fmt(m2.inside)+" -> "+fmt(m3.inside));
                    
                }
            }
            {   // 22c. glass_held_walk / glass_held_hand (2026-12-05, v1603; user: ghosting in a CARRIED bottle only): a jar (mask 253, no side: the glass copy's
                // marking) 60 cm ahead, the wall 3 m behind. walk: the jar rides the player (hand step = camera step, 12 cm sideways), the previous frame had it carried back;
                // hand: the camera still, the hand 2 cm. What is seen THROUGH it stays on the wall; its own look (highlight, etch) moves with the jar. Before = the vote
                // without the hand's previous pose (prev_hand_on false: the held glass is shut out), after = with it.
                Box hjar{rot({0,1,0},12),{.05,.02,-.6},{.12,.18,.08},50.f,253};hjar.glass=true;
                struct Held {const char* name;V3 c,hand;int side;double deg;};   // 2026-12-05 (review E4): + the hand (0 / 1) and a grip turn (deg about y): prev_hand COMPOSED from the rigid (R^T, c - R^T t) of the inverse hand step
                const Held hcs[]{{"walk",{.12,0,-.04},{.12,0,-.04},0,0},{"hand",{0,0,0},{.02,0,0},0,0},{"walk_hand1_turn",{.12,0,-.04},{.12,0,-.04},1,4}};
                for(const Held& hc:hcs) {
                    const M9 Rh=rot({0,1,0},hc.deg),Rt{Rh[0],Rh[3],Rh[6],Rh[1],Rh[4],Rh[7],Rh[2],Rh[5],Rh[8]};   // the hand step's rotation and its inverse
                    const std::vector<Box> sch{wall3,hjar};std::vector<Box> schp=sch;schp[1].r=mulm(Rt,hjar.r);schp[1].t=mul(Rt,sub(hjar.t,hc.hand));   // the jar carried back (the hand step undone)
                    auto hp=base(JX,JY);hp.c=hc.c;hp.hand_on={hc.side==0,hc.side==1};hp.palm[static_cast<std::size_t>(hc.side)]=hjar.t;hp.hand[0].r=hp.hand[1].r=Rh;hp.hand[0].t=hp.hand[1].t=hc.hand;   // (the truth's moved() takes hand[0] for every held mask)
                    hp.prev_world.t=hc.c;hp.prev_colour_tan={-1,1,1,-1};
                    auto hq=hp;const std::size_t hs_=static_cast<std::size_t>(hc.side);hq.prev_hand_on[hs_]=true;hq.prev_hand[hs_].r=Rt;{const V3 rt=mul(Rt,hc.hand);hq.prev_hand[hs_].t={hc.c[0]-rt[0],hc.c[1]-rt[1],hc.c[2]-rt[2]};}   // a point riding the hand: this camera -> the previous one
                    for(const Look& g:looks) {
                        const bool plain=std::strcmp(g.name,"clear")==0 || std::strcmp(g.name,"tinted+highlight")==0 || std::strcmp(g.name,"etched")==0 || std::strcmp(g.name,"textured")==0;
                        if(!plain) continue;
                        M a0,a1,pre,post;run(g,hp,0,a0,false,0,nullptr,nullptr,&sch,&schp);run(g,hp,1,a1,false,0,nullptr,nullptr,&sch,&schp);
                        std::vector<Px> o_pre,o_post;d2vr::SpacewarpV2Cpu cpu_post;
                        run(g,hp,3,pre,false,0,nullptr,&o_pre,&sch,&schp);run(g,hq,3,post,false,0,&cpu_post,&o_post,&sch,&schp);
                        std::printf("   (22c %s %s: inside the glass %s no layer, %s v1598, %s before (held glass shut out), %s after (%zu px); own look %s / %s / %s / %s (%zu px); leading %s -> %s (%zu px), trailing %s -> %s (%zu px))\n",
                            hc.name,g.name,fmt(a0.inside).c_str(),fmt(a1.inside).c_str(),fmt(pre.inside).c_str(),fmt(post.inside).c_str(),post.n_in,fmt(a0.look).c_str(),fmt(a1.look).c_str(),fmt(pre.look).c_str(),fmt(post.look).c_str(),post.n_look,
                            fmt(pre.lead).c_str(),fmt(post.lead).c_str(),post.n_lead,fmt(pre.trail).c_str(),fmt(post.trail).c_str(),post.n_trail);
                        const std::string tag=std::string("glass_held_")+hc.name+" "+g.name;
                        check(post.n_in>150,tag+": "+std::to_string(post.n_in)+" interior pixels scored (want > 150)");
                        check(post.inside<=pre.inside+1e-4 && post.inside<=a1.inside+1e-4,tag+": the held vote is no worse inside the glass ("+fmt(post.inside)+" vs "+fmt(pre.inside)+" before, "+fmt(a1.inside)+" v1598)");
                        if(std::strcmp(g.name,"clear")==0 || std::strcmp(g.name,"textured")==0) check(post.inside<=(g.wall?.75:.5)*pre.inside,tag+": the ghost shrinks (to half; the textured wall to .75 as glass_walk's 0.69) ("+fmt(post.inside)+" vs "+fmt(pre.inside)+")");
                        if(post.n_look) check(post.look<=pre.look+.005,tag+": the glass's own look is no worse ("+fmt(post.look)+" vs "+fmt(pre.look)+")");
                        check(post.trail<=pre.trail+1e-4 && post.lead<=pre.lead+1e-4,tag+": the strips are no worse (leading "+fmt(post.lead)+" vs "+fmt(pre.lead)+", trailing "+fmt(post.trail)+" vs "+fmt(pre.trail)+")");
                        auto hq3=hq;hq3.glass_vote=true;hq3.glass_strips=true;const auto r=d2vr::spacewarp_v2_reference(cpu_post,hq3,N,N);std::size_t same=0;
                        for(std::size_t i=0;i<o_post.size();++i) {float e=0;for(int c=0;c<3;++c) e=std::max(e,std::abs(o_post[i][static_cast<std::size_t>(c)]-r[i][static_cast<std::size_t>(c)]));same+=e<.02f;}
                        check(static_cast<double>(same)/static_cast<double>(o_post.size())>=.98,tag+": GPU = CPU reference within .02 on "+fmt(100.*static_cast<double>(same)/static_cast<double>(o_post.size()))+" % of pixels (want >= 98 %)");
                    }
                    {   // the knob off (held_glass_vote false with the pose known) = prev_hand_on false, bit for bit
                        const Look& g=looks[0];M m;std::vector<Px> o_off,o_knob,o_on;d2vr::SpacewarpV2Params hk=hq;hk.held_glass_vote=false;
                        run(g,hp,3,m,false,0,nullptr,&o_off,&sch,&schp);run(g,hk,3,m,false,0,nullptr,&o_knob,&sch,&schp);run(g,hq,3,m,false,0,nullptr,&o_on,&sch,&schp);
                        check(std::memcmp(o_off.data(),o_knob.data(),o_off.size()*sizeof(Px))==0,std::string("glass_held_")+hc.name+": held_glass_vote off = no previous hand pose, bit for bit");
                        check(std::memcmp(o_off.data(),o_on.data(),o_off.size()*sizeof(Px))!=0,std::string("glass_held_")+hc.name+": (control) the held vote changes the picture");
                    }
                }
                for(const unsigned char bside:{static_cast<unsigned char>(1),static_cast<unsigned char>(0)}) {   // a held glass over a held OPAQUE bar (253, its side known; E5: and unknown = 0, an unsided opaque 253 texel): no THROUGH texel, bits identical with the hand pose known or not
                    const std::string bn=bside?"glass_held_bar":"glass_held_bar_unsided";
                    Box bar{I9,{0,0,-.7},{.35,.35,.02},100.f,253,{},0.f,false,bside};Box gl{rot({0,1,0},12),{0,0,-.5},{.1,.12,.05},50.f,253};gl.glass=true;
                    const std::vector<Box> scb{wall3,bar,gl};const V3 bc{.12,0,-.04},bback{-.12,0,.04};
                    auto bp=base(JX,JY);bp.c=bc;bp.hand_on={true,false};bp.palm[0]=bar.t;bp.hand[0].t=bc;bp.glass_vote=true;bp.prev_world.t=bc;bp.prev_colour_tan={-1,1,1,-1};
                    auto bq=bp;bq.prev_hand_on[0]=true;
                    const Source sb=render_source(scb,JX,JY,&bback);
                    const auto o_off=gpu_run(device.Get(),context.Get(),pass,sb.cpu,bp),o_on=gpu_run(device.Get(),context.Get(),pass,sb.cpu,bq);
                    auto k=d2vr::spacewarp_v2_constants(bq,N,N,true,true,N,N);k.vote[0]=1;d2vr::sw2_cpu::Ref r(sb.cpu,k);r.classify();
                    std::size_t glass_px=0,through=0;
                    for(std::size_t i=0;i<sb.cpu.glass.size();++i) if(sb.cpu.glass[i]>sb.cpu.depth[i]) {++glass_px;through+=(r.word[i]&d2vr::sw2_cpu::THROUGH)!=0;}
                    if(!bside) std::printf("   (%s: MEASURE ONLY (review E5): an unsided opaque held texel is, by the vote's own rule (sideTex == 0 = the glass copy's marking), a held glass: %zu THROUGH texels over %zu glass texels; the assertion was meant to hold and does not)\n",bn.c_str(),through,glass_px);
                    else check(glass_px>100 && through==0,bn+": a held glass over a held opaque bar: "+std::to_string(through)+" THROUGH texels over "+std::to_string(glass_px)+" glass texels (want 0)");
                    if(bside) check(std::memcmp(o_off.data(),o_on.data(),o_off.size()*sizeof(Px))==0,bn+": bit-identical with the hand pose known or not");
                }
            }
        }
        {   // 23. glass_through (v1600): clear glass shows the wall behind it, so what is seen through it must move with the wall. A clear bottle
            // (box 1: alpha 0 body, a label band and a specular dot drawn) 1 m ahead of the wall at 4 m, the camera 12 cm right (glass 5.8 px, wall
            // 1.4 px); the previous real frame from 12 cm back. Colour = the lab's {x, y, id}: a clear pixel is the WALL's, so px_error measures
            // the wall point's place (scaled by the wall's distance). Excluded: a 2 px rim and the pixels whose wall point the source did not see through the glass
            // (the leading strip, where the vote and the same-glass gate keep v1598)
            Box bottle{rot({0,1,0},12),{.05,.02,-1},{.22,.3,.1},50.f,0};bottle.glass=true;bottle.clear_body=true;   // (a big bottle: ~21 x 29 px, so that an interior is left)
            const V3 back0{-.12,0,0};
            const auto setup=[&](const std::vector<Box>& sc,const V3& c,bool vote,d2vr::SpacewarpV2Params& p) {
                p=base(JX,JY);p.c=c;p.glass_vote=vote;p.prev_world.t={c[0],c[1],c[2]};p.prev_colour_tan={-1,1,1,-1};(void)sc;
            };
            const auto go=[&](const std::vector<Box>& sc,const Source& s,const V3& c,bool vote,d2vr::SpacewarpV2Params& p) {setup(sc,c,vote,p);return gpu_run(device.Get(),context.Get(),pass,s.cpu,p);};
            const auto same=[&](const std::vector<Px>& a,const std::vector<Px>& b) {return std::memcmp(a.data(),b.data(),a.size()*sizeof(Px))==0;};
            const std::vector<Box> sc{wall,bottle};const V3 c{.12,0,0};const Source s=render_source(sc,JX,JY,&back0);
            d2vr::SpacewarpV2Params p,p0;const auto on=go(sc,s,c,true,p),off=go(sc,s,c,false,p0);const Truth t=render_truth(sc,p,s);
            const auto through=[&](std::size_t i,int x,int y) {   // clear interior with its wall point seen through the glass in the source
                if(!t.clear[i]) return false;
                for(int v=-2;v<=2;++v) for(int u=-2;u<=2;++u) {const std::size_t j=static_cast<std::size_t>((y+v)*N+x+u);if(y+v<0 || x+u<0 || y+v>=N || x+u>=N || t.box[j]!=1 || !t.clear[j]) return false;}
                Cam cam;cam.m=p.m;cam.c=p.c;const V3 d=ray(cam,(x+.5)/N,(y+.5)/N);const V3 X=add(p.c,{d[0]*t.s[i],d[1]*t.s[i],d[2]*t.s[i]});
                const double u=(X[0]/-X[2]+1)/2*N-.5,w=(1-X[1]/-X[2])/2*N-.5;const int sx=static_cast<int>(std::lround(u)),sy=static_cast<int>(std::lround(w));
                if(sx<3 || sy<3 || sx>=N-3 || sy>=N-3) return false;
                for(int v=-3;v<=3;++v) for(int uu=-3;uu<=3;++uu) if(s.box[static_cast<std::size_t>((sy+v)*N+sx+uu)]!=1) return false;
                return true;
            };
            std::vector<char> sel(N*N,0);for(int y=2;y<N-2;++y) for(int x=2;x<N-2;++x) sel[static_cast<std::size_t>(y*N+x)]=through(static_cast<std::size_t>(y*N+x),x,y);
            std::size_t n,mism;double w=worst(on,t,[&](std::size_t i) {return sel[i]!=0;},n,mism);
            check(n>150 && mism==0 && w<.5,"glass_through: clear interior max "+fmt(w)+" px over "+std::to_string(n)+" pixels, "+std::to_string(mism)+" mismatches (want < 0.5, 0, n > 150)");
            std::size_t n0,m0;const double w0=worst(off,t,[&](std::size_t i) {return sel[i]!=0;},n0,m0);
            check(w0>=3 || m0>0,"glass_through: the same pixels without the vote (control, v1598): max "+fmt(w0)+" px, "+std::to_string(m0)+" mismatches (want >= 3 px: the ghost this removes)");
            agree(on,s,p,"glass_through");agree(off,s,p0,"glass_through, vote off");
            // the label band and the specular dot: glass's own colour, 3x3 inside the label, the camera step applied to the glass
            w=worst(on,t,[&](std::size_t i) {
                if(t.box[i]!=1 || t.clear[i]) return false;const int x=static_cast<int>(i%N),y=static_cast<int>(i/N);
                for(int v=-1;v<=1;++v) for(int u=-1;u<=1;++u) {const std::size_t j=static_cast<std::size_t>((y+v)*N+x+u);if(y+v<0 || x+u<0 || y+v>=N || x+u>=N || t.box[j]!=1 || t.clear[j]) return false;}
                return true;},n,mism);
            check(n>=5 && mism==0 && w<.5,"glass_through: label band and specular dot max "+fmt(w)+" px over "+std::to_string(n)+" pixels, "+std::to_string(mism)+" mismatches (want < 0.5, 0, n >= 5)");
            {   // every pixel outside the output glass silhouette (1 px dilated) is bit-identical to the vote-off run
                std::size_t outn=0,diff=0,ins=0,insdiff=0;
                for(int y=0;y<N;++y) for(int x=0;x<N;++x) {
                    const std::size_t i=static_cast<std::size_t>(y*N+x);const bool near_glass=box_near(t,x,y,1,1);
                    if(near_glass) {++ins;insdiff+=std::memcmp(&on[i],&off[i],sizeof(Px))!=0;} else {++outn;diff+=std::memcmp(&on[i],&off[i],sizeof(Px))!=0;}
                }
                check(diff==0,"glass_through: "+std::to_string(diff)+" of "+std::to_string(outn)+" pixels outside the glass silhouette differ from the vote-off run (want 0; "+std::to_string(insdiff)+" of "+std::to_string(ins)+" inside differ)");
            }
            {   // c = 0, rotation only: the previous frame equals this one, nothing to vote: the whole image bit-identical
                const V3 z{0,0,0};const Source sz=render_source(sc,JX,JY,&z);d2vr::SpacewarpV2Params q,q0;
                setup(sc,z,true,q);q.m=rot({0,1,0},.8);setup(sc,z,false,q0);q0.m=q.m;
                const auto a=gpu_run(device.Get(),context.Get(),pass,sz.cpu,q),b=gpu_run(device.Get(),context.Get(),pass,sz.cpu,q0);
                check(same(a,b),"glass_through: c = 0, rotation only: the whole image bit-identical to the vote-off run");// (no agree() here: the lab's slanted wall alone gives 98.5 % under this rotation, before any glass or vote)
            }
            {   // an all-alpha-1 bottle (opaque to the eye: its colour is its own look): the vote must reject it, bit for bit
                Box solid=bottle;solid.clear_body=false;const std::vector<Box> ss{wall,solid};const Source s1=render_source(ss,JX,JY,&back0);
                d2vr::SpacewarpV2Params a1,a0;const auto a=go(ss,s1,c,true,a1),b=go(ss,s1,c,false,a0);
                check(same(a,b),"glass_through: an all-alpha-1 bottle (colour fixed on the glass): bit-identical to the vote-off run");agree(a,s1,a1,"glass_through all alpha 1");
            }
        }
        }   // (end of the SW2_HANDS_ONLY gate)
        {   // 24. hands_* (2026-12-04, user: "barehands artifacts and finger artifacts in spacewarp"): bare hands (254) as a palm box + 4 finger boxes (ids 60 palm, 61..64 fingers;
            // hand B +40), truth = the same boxes at the generated frame's poses (each with its own step, as the game's hands move). Cases a, b, e, f assert the skeleton fixes
            // (skel_side/fill/wrist): each FAILS with the three flags off and PASSES with them on; c and d stay measure-only (no finger articulation this batch).
            // Printed per case: the truth pixels (1 px eroded) of a class and what the v2 output shows there (class: wall/sky, body 30, hand A 60.., hand B 100..).
            using Rg=d2vr::SpacewarpRigid;
            const auto cls=[](const Px& q) {return q[2]<15.f?0:q[2]<45.f?1:q[2]<99.f?2:3;};
            struct Img {std::vector<Px> c;std::vector<double> s;};
            const auto truth_of=[&](const std::vector<Box>& sc,const std::vector<Rg>& st,const d2vr::SpacewarpV2Params& p) {
                std::vector<Box> now=sc;for(std::size_t i=0;i<sc.size();++i) {now[i].r=mulm(st[i].r,sc[i].r);now[i].t=rigid(st[i],sc[i].t);}
                Cam cam;cam.m=p.m;cam.c=p.c;Img im;im.c.resize(N*N);im.s.assign(N*N,0);
                for(int y=0;y<N;++y) for(int x=0;x<N;++x) {const std::size_t i=static_cast<std::size_t>(y*N+x);const V3 d=ray(cam,(x+.5)/N,(y+.5)/N);const Hit h=cast(now,cam.c,d);im.c[i]=shade(now,h,d);im.s[i]=h.box<0?1:h.s;}
                return im;
            };
            const auto hand_boxes=[&](V3 P,const M9& O,float id,double fw,double fs,double pw,double ph,double fl) {   // palm centre P, orientation O (local y = fingers, z = palm normal)
                std::vector<Box> b;const auto at=[&](V3 l,V3 h,float i) {b.push_back(Box{O,add(P,mul(O,l)),h,i,254});};
                at({0,0,0},{pw,ph,.012},id);for(int k=0;k<4;++k) at({(k-1.5)*fs,ph+fl,0},{fw,fl,.012},id+1+k);return b;
            };
            struct Ms {std::size_t n{},oc[4]{},mm{},ne{};double mean{},max{};};
            // 2026-12-04 the drawn skeleton of a box hand (hand_boxes' geometry): the wrist at the palm's heel, each finger's 3 joints along its box, no thumb (missing = origin)
            using Dg=std::array<std::array<V3,3>,5>;
            const auto skel=[](d2vr::SpacewarpV2Params& p,int side,V3 wrist,const Dg& dg) {auto& h=p.hand_joint[static_cast<std::size_t>(side)];h[0]=wrist;for(std::size_t f=0;f<5;++f) for(std::size_t k=0;k<3;++k) h[1+3*f+k]=dg[f][k];};
            const auto box_skel=[&](d2vr::SpacewarpV2Params& p,int side,V3 P,const M9& O,double fs,double ph,double fl) {
                Dg dg{};for(std::size_t k=0;k<4;++k) for(std::size_t j=0;j<3;++j) dg[1+k][j]=add(P,mul(O,{(static_cast<double>(k)-1.5)*fs,ph+fl*static_cast<double>(j),0}));
                skel(p,side,add(P,mul(O,{0,-ph,0})),dg);
            };
            const auto flags=[](d2vr::SpacewarpV2Params& p,bool on) {p.skel_side=p.skel_fill=p.skel_wrist=on;p.skel_hole=false;};   // 2026-12-05: the cases measure self-occlusion/rim without the HandHole pass (i's hover cases and the self cases' [hole] runs turn it on)
            const auto meas=[&](const std::string& what,const std::vector<Px>& o,const Img& T,int tc,const auto& sel) {
                std::size_t n=0,oc[4]={},mm=0,ne=0;double se=0,me=0;
                for(int y=1;y<N-1;++y) for(int x=1;x<N-1;++x) {
                    const std::size_t i=static_cast<std::size_t>(y*N+x);if(cls(T.c[i])!=tc || !sel(x,y)) continue;
                    bool in=true;for(int v=-1;v<=1 && in;++v) for(int u=-1;u<=1;++u) in=in && cls(T.c[static_cast<std::size_t>((y+v)*N+x+u)])==tc;
                    if(!in) continue;
                    ++n;++oc[cls(o[i])];
                    if(std::abs(o[i][2]-T.c[i][2])>1e-3f) ++mm; else {const double e=std::hypot(o[i][0]-T.c[i][0],o[i][1]-T.c[i][1])/(T.s[i]*TPP);se+=e;++ne;me=std::max(me,e);}
                }
                std::printf("   (hands %s: %zu truth px; out shows wall %zu, body %zu, hand A %zu, hand B %zu; other surface %zu; px err mean %s max %s over %zu)\n",what.c_str(),n,oc[0],oc[1],oc[2],oc[3],mm,fmt(ne?se/static_cast<double>(ne):0).c_str(),fmt(me).c_str(),ne);
                Ms r;r.n=n;for(int c=0;c<4;++c) r.oc[c]=oc[c];r.mm=mm;r.ne=ne;r.mean=ne?se/static_cast<double>(ne):0;r.max=me;return r;
            };
            const auto all=[](int,int) {return true;};
            const auto dump=[&](const std::string& tag,const Source& s,const Img& T,const std::vector<Px>& o) {
                if(const char* dir=std::getenv("SW2_DUMP")) {
                    const auto put=[&](const char* k,const std::vector<Px>& img) {if(FILE* f=std::fopen((std::string(dir)+"/hands_"+tag+"_"+k+".f32").c_str(),"wb")) {std::fwrite(img.data(),sizeof(Px),img.size(),f);std::fclose(f);}};
                    put("source",s.cpu.colour);put("truth",T.c);put("v2",o);
                }
            };
            const auto mismatch=[&](const std::vector<Px>& o,const Img& T) {std::size_t m=0;for(std::size_t i=0;i<o.size();++i) m+=std::abs(o[i][2]-T.c[i][2])>.01f;return m;};
            {   // a) hands_curl_touch: left fingers curled 90 deg across the back of the right hand (3 cm in front of it); the right hand moves away
                const std::vector<Box> L=hand_boxes({-.02,0,-.42},rot({0,0,1},180),60.f,.01,.023,.045,.04,.035),R=hand_boxes({.04,-.1,-.46},rot({0,0,1},90),100.f,.01,.023,.045,.04,.035);   // fingers local +y: L hangs -y, R points -x
                std::vector<Box> sc{wall};sc.insert(sc.end(),L.begin(),L.end());sc.insert(sc.end(),R.begin(),R.end());
                const Source s=render_source(sc,JX,JY);
                for(const double d:{.02,.04,.06}) {
                    auto p=base(JX,JY);p.hand_on={true,true};p.palm[0]={-.02,0,-.42};p.elbow_at[0]={-.29,0,-.42,1};p.palm[1]={.04,-.1,-.46};p.elbow_at[1]={.31,-.1,-.46,1};p.hand[1].t={d,0,0};
                    box_skel(p,0,{-.02,0,-.42},rot({0,0,1},180),.023,.04,.035);box_skel(p,1,{.04,-.1,-.46},rot({0,0,1},90),.023,.04,.035);
                    auto q=p;flags(q,true);
                    std::vector<Rg> st(sc.size());for(std::size_t i=1+L.size();i<sc.size();++i) st[i]=p.hand[1];
                    const auto o=gpu_run(device.Get(),context.Get(),pass,s.cpu,p),o1=gpu_run(device.Get(),context.Get(),pass,s.cpu,q);const Img T=truth_of(sc,st,p);const std::string tag="curl_touch_"+std::to_string(static_cast<int>(d*100));
                    std::printf("   (hands_curl_touch, right hand %d cm away; whole image: %zu px show another surface than the truth; with the skeleton: %zu)\n",static_cast<int>(d*100),mismatch(o,T),mismatch(o1,T));
                    const Ms l0=meas("curl_touch left hand (tear: left px not left) [flags off]",o,T,2,all),r0=meas("curl_touch right hand [flags off]",o,T,3,all);meas("curl_touch wall [flags off]",o,T,0,all);dump(tag,s,T,o);
                    const Ms l1=meas("curl_touch left hand (tear: left px not left) [skeleton]",o1,T,2,all),r1=meas("curl_touch right hand [skeleton]",o1,T,3,all);const Ms w1=meas("curl_touch wall [skeleton]",o1,T,0,all);dump(tag+"_skel",s,T,o1);
                    const std::string ds=std::to_string(static_cast<int>(d*100))+" cm";
                    check(l0.oc[0]+l0.oc[1]>=5 && r0.oc[2]>=8,"hands_curl_touch "+ds+": flags off (control, the bug): left hand shows wall/body on "+std::to_string(l0.oc[0]+l0.oc[1])+" px, right hand shows the left hand on "+std::to_string(r0.oc[2])+" px (want >= 5, >= 8)");
                    check(l1.oc[0]+l1.oc[1]<=2 && r1.oc[2]<=2 && w1.oc[0]==w1.n,"hands_curl_touch "+ds+": skeleton: left hand shows wall/body on "+std::to_string(l1.oc[0]+l1.oc[1])+" px, right hand shows the left hand on "+std::to_string(r1.oc[2])+" px (want <= 2 each; was "+std::to_string(l0.oc[0]+l0.oc[1])+" and "+std::to_string(r0.oc[2])+"), wall untouched");
                    agree(o,s,p,"hands_curl_touch "+ds+", flags off");agree(o1,s,q,"hands_curl_touch "+ds+", skeleton");
                }
            }
            {   // b) hands_fingers_move: one spread hand 20 cm ahead (finger 2 cm = ~4.8 px, gap 2 cm) over a flat wall at 2 m; slides and turns in the image plane
                const Box wallf{I9,{0,0,-2},{6,6,.1},0.f,0};std::vector<Box> sc{wallf};const V3 P{0,0,-.2};for(const Box& b:hand_boxes(P,I9,60.f,.01,.04,.08,.045,.035)) sc.push_back(b);
                const Source s=render_source(sc,JX,JY);
                struct Mv {double dx,deg;};
                for(const Mv m:{Mv{.02,0},Mv{.04,0},Mv{0,10},Mv{.03,10}}) {
                    auto p=base(JX,JY);p.hand_on={true,false};p.palm[0]=P;p.elbow_at[0]={0,-.25,-.1,1};
                    const M9 R=rot({0,0,1},m.deg);const V3 RP=mul(R,P);p.hand[0].r=R;p.hand[0].t={P[0]-RP[0]+m.dx,P[1]-RP[1],P[2]-RP[2]};
                    box_skel(p,0,P,I9,.04,.045,.035);auto q=p;flags(q,true);
                    std::vector<Rg> st(sc.size(),p.hand[0]);st[0]=Rg{};
                    const auto o=gpu_run(device.Get(),context.Get(),pass,s.cpu,p),o1=gpu_run(device.Get(),context.Get(),pass,s.cpu,q);const Img T=truth_of(sc,st,p);
                    const std::string tag="fingers_move_"+std::to_string(static_cast<int>(m.dx*100))+"cm_"+std::to_string(static_cast<int>(m.deg))+"deg";
                    std::printf("   (hands_fingers_move %d cm, %d deg; whole image: %zu px show another surface than the truth; with the skeleton: %zu)\n",static_cast<int>(m.dx*100),static_cast<int>(m.deg),mismatch(o,T),mismatch(o1,T));
                    const auto fg=[&](int x,int y) {return T.c[static_cast<std::size_t>(y*N+x)][2]>60.5f;};const auto pm=[&](int x,int y) {return T.c[static_cast<std::size_t>(y*N+x)][2]<60.5f;};
                    const auto gap=[&](int x,int y) {bool l=false,r=false;for(int u=1;u<=8;++u) {l=l || (x-u>=0 && fg(x-u,y));r=r || (x+u<N && fg(x+u,y));}return l && r;};   // wall between two finger pixels of one row
                    const Ms f0=meas("fingers_move true finger px (holes = wall) [flags off]",o,T,2,fg);
                    const Ms g0=meas("fingers_move true gap px (webbing = hand) [flags off]",o,T,0,gap),p0=meas("fingers_move palm px [flags off]",o,T,2,pm);dump(tag,s,T,o);
                    const Ms f1=meas("fingers_move true finger px (holes = wall) [skeleton]",o1,T,2,fg),g1=meas("fingers_move true gap px (webbing = hand) [skeleton]",o1,T,0,gap),p1=meas("fingers_move palm px [skeleton]",o1,T,2,pm);dump(tag+"_skel",s,T,o1);
                    // palm shear: the heel (between the palm point and the wrist) moved less than the fingers; the skeleton moves the whole hand by the hand step
                    check(p1.mean<p0.mean*.75 || p1.mean<.15,"hands_fingers_move "+tag+": palm px err mean "+fmt(p1.mean)+" px with the skeleton vs "+fmt(p0.mean)+" with flags off (want < 75 % of it or < 0.15)");
                    // the gap px are wall: their error is the background fill's (pull-push colour), not the hand's step: the skeleton must not make it worse
                    check(g1.mean<=g0.mean+.05,"hands_fingers_move "+tag+": gap px err mean "+fmt(g1.mean)+" px with the skeleton vs "+fmt(g0.mean)+" with flags off (want not worse; it is the wall fill's, not the hand's)");
                    check(g1.oc[0]==g1.n && f1.oc[2]>=f0.oc[2],"hands_fingers_move "+tag+": skeleton keeps the gaps wall ("+std::to_string(g1.oc[0])+" of "+std::to_string(g1.n)+") and the fingers hand ("+std::to_string(f1.oc[2])+" of "+std::to_string(f1.n)+", flags off "+std::to_string(f0.oc[2])+")");
                    agree(o,s,p,"hands_fingers_move "+tag+", flags off");agree(o1,s,q,"hands_fingers_move "+tag+", skeleton");
                }
            }
            {   // c) hands_finger_curl (measure-only): the hand still, the fingers close about the knuckle line; the generated frame is half way to the next real frame (the 2nd number = the angle shown)
                const V3 P{0,0,-.2};struct Or {const char* name;M9 O;};
                for(const Or& orr:{Or{"face",I9},Or{"side",rot({0,1,0},90)}}) {
                    const Box wallf{I9,{0,0,-2},{6,6,.1},0.f,0};std::vector<Box> sc{wallf};for(const Box& b:hand_boxes(P,orr.O,60.f,.01,.04,.08,.045,.035)) sc.push_back(b);
                    const Source s=render_source(sc,JX,JY);const V3 K=add(P,mul(orr.O,{0,.045,0})),ax=mul(orr.O,{1,0,0});
                    for(const double deg:{6.25,12.5,25.0}) {
                        auto p=base(JX,JY);p.hand_on={true,false};p.palm[0]=P;p.elbow_at[0]={0,-.25,-.1,1};   // the hand step stays identity: fingers frozen relative to the hand
                        std::vector<Rg> st(sc.size());const M9 R=rot(ax,deg);const V3 RK=mul(R,K);for(std::size_t i=2;i<sc.size();++i) {st[i].r=R;st[i].t={K[0]-RK[0],K[1]-RK[1],K[2]-RK[2]};}   // (box 1 = palm, 2.. fingers)
                        const auto o=gpu_run(device.Get(),context.Get(),pass,s.cpu,p);const Img T=truth_of(sc,st,p);const std::string tag=std::string("finger_curl_")+orr.name+"_"+std::to_string(static_cast<int>(deg));
                        std::printf("   (hands_finger_curl %s, shown %.2f deg of the 2x curl; whole image: %zu px show another surface than the truth)\n",orr.name,deg,mismatch(o,T));
                        meas("finger_curl true finger px",o,T,2,[&](int x,int y) {return T.c[static_cast<std::size_t>(y*N+x)][2]>60.5f;});
                        meas("finger_curl true wall px",o,T,0,all);dump(tag,s,T,o);
                    }
                }
            }
            {   // d) hands_at_body (measure-only): a hand 3 cm in front of the body panel (255) moves 4 cm up (a fast flick) while the player walks 1.4 cm sideways; camera still
                const Box panel{I9,{0,0,-.6},{.7,.7,.02},30.f,255};std::vector<Box> sc{panel};const V3 P{0,-.05,-.538};for(const Box& b:hand_boxes(P,I9,60.f,.012,.03,.05,.045,.035)) sc.push_back(b);
                const Source s=render_source(sc,JX,JY);
                for(const double up:{.04,.08}) {
                    auto p=base(JX,JY);p.hand_on={true,false};p.palm[0]=P;p.elbow_at[0]={0,-.3,-.42,1};p.rest.t={.014,0,0};p.hand[0].t={.014,up,0};
                    std::vector<Rg> st(sc.size(),p.hand[0]);st[0]=p.rest;
                    const auto o=gpu_run(device.Get(),context.Get(),pass,s.cpu,p);const Img T=truth_of(sc,st,p);const std::string tag="at_body_"+std::to_string(static_cast<int>(up*100));
                    std::printf("   (hands_at_body, hand up %d cm; whole image: %zu px show another surface than the truth)\n",static_cast<int>(up*100),mismatch(o,T));
                    meas("at_body body px (hand colour = trail)",o,T,1,all);meas("at_body hand px (body colour = hole)",o,T,2,all);dump(tag,s,T,o);
                }
            }
            {   // d2) hands_over_body (2026-12-06, user: "a hand moving over my body leaves lines at its borders: fill from the body"): a NARROW body strip (255, a thigh/torso: half width .15 m) in front of the wall
                // (the world), a hand 3 cm in front of it crossing the strip: inside it, straddling its edge, and moving along/out of it. Scored on the truth px of the body (class 1) and the wall (class 0) in the
                // hole bands: body px that show the wall are the lines. cx: the hand's centre x (m), dx/dy: its step.
                const Box strip{I9,{0,0,-.6},{.15,.7,.02},30.f,255};std::vector<Box> sc{wall,strip};
                struct Oc {const char* nm;double cx,dx,dy;};
                const Oc ocs[]={{"inside_up",0.0,0,.06},{"inside_side",0.0,.05,0},{"edge_out",.10,.06,0},{"edge_in",.13,-.06,0},{"edge_up",.12,0,.06}};
                std::size_t tot_bw=0,tot_wb=0;double tot_e=0;std::size_t tot_n=0;
                for(int big=0;big<2;++big) for(const Oc& oc:ocs) {
                    std::vector<Box> sc2=sc;const V3 P{oc.cx,-.05,-.538};for(const Box& b:(big?hand_boxes(P,I9,60.f,.022,.05,.09,.08,.06):hand_boxes(P,I9,60.f,.012,.03,.05,.045,.035))) sc2.push_back(b);
                    const Source s=render_source(sc2,JX,JY);
                    auto p=base(JX,JY);p.hand_on={true,false};p.palm[0]=P;p.elbow_at[0]={0,-.3,-.42,1};p.rest.t={.014,0,0};p.hand[0].t={.014+oc.dx,oc.dy,0};
                    std::vector<Rg> st(sc2.size(),p.hand[0]);st[0]=p.rest;st[1]=p.rest;
                    const auto o=gpu_run(device.Get(),context.Get(),pass,s.cpu,p);const Img T=truth_of(sc2,st,p);const std::string tag=std::string("over_body_")+(big?"big_":"")+oc.nm;
                    // body truth px (1 px eroded) that show the wall = the lines; wall truth px showing body = bleed; err over the body px
                    std::size_t bw=0,wb=0,nb=0;double se=0;
                    for(int y=1;y<N-1;++y) for(int x=1;x<N-1;++x) {
                        const std::size_t i=static_cast<std::size_t>(y*N+x);const int tc=cls(T.c[i]);if(tc>1) continue;
                        bool in=true;for(int v=-1;v<=1 && in;++v) for(int u=-1;u<=1;++u) in=in && cls(T.c[static_cast<std::size_t>((y+v)*N+x+u)])==tc;
                        if(!in) continue;
                        const int oc2=cls(o[i]);if(tc==1 && oc2==0) ++bw;if(tc==0 && oc2==1) ++wb;
                        if(tc==1 && oc2==1) {se+=std::hypot(o[i][0]-T.c[i][0],o[i][1]-T.c[i][1])/(T.s[i]*TPP);++nb;}
                    }
                    std::printf("   (hands_over_body %s%s: body px showing the WALL %zu; wall px showing body %zu; body px err mean %s over %zu)\n",big?"big_":"",oc.nm,bw,wb,fmt(nb?se/static_cast<double>(nb):0).c_str(),nb);
                    {   // the user's idea (fill from the WHOLE previous real frame): of the hole band (source hand px that the truth shows as BODY), how many does the previous real frame (hand 2 steps back, body ~1 px off, ignored) show as body?
                        std::vector<Box> pv=sc;const V3 P0{oc.cx-2*oc.dx,-.05-2*oc.dy,-.538};for(const Box& b:(big?hand_boxes(P0,I9,60.f,.022,.05,.09,.08,.06):hand_boxes(P0,I9,60.f,.012,.03,.05,.045,.035))) pv.push_back(b);
                        const Source ps=render_source(pv,JX,JY);std::size_t band=0,cov=0;
                        for(std::size_t i=0;i<s.cpu.colour.size();++i) if(cls(s.cpu.colour[i])==2 && cls(T.c[i])==1) {++band;cov+=cls(ps.cpu.colour[i])==1;}
                        std::printf("   (history_cover %s%s: hole-band px %zu, previous real frame shows body on %zu)\n",big?"big_":"",oc.nm,band,cov);
                    }
                    if(const char* sd=std::getenv("SW2_SET_DIR")) {   // a replay set in tools/spacewarp_v2_replay's layout (RGBA32F colour, lab units): the replay's own check
                        const auto put=[&](const char* k,const void* data,std::size_t bytes,unsigned w,unsigned h,unsigned fmt) {const std::string base=std::string(sd)+"/lab_"+tag+"_"+k;
                            if(FILE* f=std::fopen((base+".rgba").c_str(),"wb")) {std::fwrite(data,1,bytes,f);std::fclose(f);}
                            if(FILE* f=std::fopen((base+".json").c_str(),"w")) {std::fprintf(f,"{\"width\":%u,\"height\":%u,\"format\":%u}",w,h,fmt);std::fclose(f);}};
                        put("source",s.cpu.colour.data(),s.cpu.colour.size()*16,N,N,2);put("truth",T.c.data(),T.c.size()*16,N,N,2);put("v2depth",s.cpu.depth.data(),s.cpu.depth.size()*4,N,N,41);put("v2rig",s.cpu.rig.data(),s.cpu.rig.size(),N,N,62);
                        if(FILE* f=std::fopen((std::string(sd)+"/lab_"+tag+"_v2params.bin").c_str(),"wb")) {std::fwrite(&p,1,sizeof p,f);std::fclose(f);}
                    }
                    tot_bw+=bw;tot_wb+=wb;tot_e+=se;tot_n+=nb;dump(tag,s,T,o);
                }
                std::printf("   (hands_over_body TOTAL: body->wall %zu, wall->body %zu, body err mean %s)\n",tot_bw,tot_wb,fmt(tot_n?tot_e/static_cast<double>(tot_n):0).c_str());
                if(const char* cap=std::getenv("SW2_BODYFILL_CAP")) check(tot_bw<=std::strtoull(cap,nullptr,10),"hands_over_body: body px showing the wall <= "+std::string(cap));
            }
            {   // e) hands_finger_on_palm: a finger (254, unsided: geometry) 1.5 cm in front of a palm (254, side hand 1; hand-sized 14 cm); the finger's hand moves 10-20 cm, the palm's stays. Truth px of the palm, off the finger's first and moved places (1 px): wall/pyramid colour = the line
                Box palm{I9,{0,-.3,-.6},{.07,.05,.005},60.f,254},fing{I9,{0,-.3,-.585},{.03,.012,.005},100.f,254};palm.side=2;
                const std::vector<Box> sc{wall,palm,fing};const Source s=render_source(sc,JX,JY);
                for(const double d:{.10,.15,.20}) {
                    auto p=base(JX,JY);p.hand_on={true,true};p.palm[0]={-.10,-.3,-.585};p.elbow_at[0]={-.13,-.3,-.3,1};p.palm[1]={0,-.3,-.6};p.elbow_at[1]={.27,-.3,-.6,1};p.hand[0].t={d,0,0};
                    {Dg a{},b{};for(std::size_t k=0;k<4;++k) {const double y=-.3+(static_cast<double>(k)-1.5)*.006;a[1+k]={V3{-.08,y,-.585},V3{-.02,y,-.585},V3{.03,y,-.585}};
                        const double x=(static_cast<double>(k)-1.5)*.04;b[1+k]={V3{x,-.25,-.6},V3{x,-.245,-.6},V3{x,-.24,-.6}};}
                     b[0]={V3{-.06,-.31,-.6},V3{-.07,-.28,-.6},V3{-.07,-.25,-.6}};skel(p,0,{-.13,-.3,-.585},a);skel(p,1,{0,-.35,-.6},b);}   // the palm's thumb and 4 digits span the 14 cm box; the finger hand's digits run from knuckles 1 cm off the palm's edge along its box
                    // (2026-12-04 review: its wrist and knuckles used to lie ON the palm, 1.5 cm over it: two palms interpenetrating, their 2.8 cm capsules claimed palm texels)
                    auto q=p;flags(q,true);
                    std::vector<Rg> st(sc.size()),z(sc.size());st[2]=p.hand[0];
                    const auto o=gpu_run(device.Get(),context.Get(),pass,s.cpu,p),o1=gpu_run(device.Get(),context.Get(),pass,s.cpu,q);const Img T=truth_of(sc,st,p),T0=truth_of(sc,z,p);const std::string tag="finger_on_palm_"+std::to_string(static_cast<int>(d*100));
                    const auto r=d2vr::spacewarp_v2_reference(s.cpu,p,N,N);std::size_t same=0;for(std::size_t i=0;i<o.size();++i) {float e=0;for(int c=0;c<3;++c) e=std::max(e,std::abs(o[i][static_cast<std::size_t>(c)]-r[i][static_cast<std::size_t>(c)]));same+=e<1e-3f;}
                    std::printf("   (hands_finger_on_palm, finger hand %d cm; whole image: %zu px show another surface than the truth (with the skeleton: %zu); GPU = CPU reference on %s %% of pixels, flags off)\n",static_cast<int>(d*100),mismatch(o,T),mismatch(o1,T),fmt(100.0*static_cast<double>(same)/static_cast<double>(o.size())).c_str());
                    meas("finger_on_palm palm px off the finger (not palm = the line) [flags off]",o,T,2,[&](int x,int y) {
                        for(int v=-1;v<=1;++v) for(int u=-1;u<=1;++u) if(x+u>=0 && y+v>=0 && x+u<N && y+v<N && cls(T0.c[static_cast<std::size_t>((y+v)*N+x+u)])==3) return false;return true;});
                    const Ms w0=meas("finger_on_palm palm px incl. where the finger was (hole = the line) [flags off]",o,T,2,all);
                    const Ms w1=meas("finger_on_palm palm px incl. where the finger was (hole = the line) [skeleton]",o1,T,2,all);
                    dump(tag,s,T,o);dump(tag+"_skel",s,T,o1);
                    const std::string ds=std::to_string(static_cast<int>(d*100))+" cm";
                    check(w0.mm>=8,"hands_finger_on_palm "+ds+": flags off (control, the bug): "+std::to_string(w0.mm)+" of "+std::to_string(w0.n)+" palm px show another surface (wall "+std::to_string(w0.oc[0])+"; want >= 8)");
                    check(w1.oc[0]<=1 && w1.mm<=1,"hands_finger_on_palm "+ds+": skeleton: "+std::to_string(w1.oc[0])+" of "+std::to_string(w1.n)+" palm px show wall (want <= 1; was "+std::to_string(w0.oc[0])+"), other-surface px "+std::to_string(w1.mm)+" (was "+std::to_string(w0.mm)+")");
                    agree(o,s,p,"hands_finger_on_palm "+ds+", flags off");agree(o1,s,q,"hands_finger_on_palm "+ds+", skeleton");
                }
            }
            for(const double gap:{.02,.0}) {   // f) hands_side_by_side (negative control): two hand-sized palms (12 cm) side by side at equal depth, 2 cm apart and
                // (Fable review 2026-12-04) TOUCHING: the sliver that opens was the other hand in the source; moving apart d each, the gap must stay wall
                const double cx=.06+gap/2;
                Box a{I9,{-cx,-.3,-.6},{.06,.05,.01},60.f,254},b{I9,{cx,-.3,-.6},{.06,.05,.01},100.f,254};a.side=1;b.side=2;
                const std::vector<Box> sc{wall,a,b};const Source s=render_source(sc,JX,JY);
                for(const double d:{.10,.15,.20}) {
                    auto p=base(JX,JY);p.hand_on={true,true};p.palm[0]={-cx,-.3,-.6};p.elbow_at[0]={-cx-.10,-.62,-.55,1};p.palm[1]={cx,-.3,-.6};p.elbow_at[1]={cx+.10,-.62,-.55,1};p.hand[0].t={-d,0,0};p.hand[1].t={d,0,0};
                    box_skel(p,0,{-cx,-.3,-.6},I9,.03,.05,.0);box_skel(p,1,{cx,-.3,-.6},I9,.03,.05,.0);auto q=p;flags(q,true);   // palms only: the digits stop at the palm's top edge
                    std::vector<Rg> st(sc.size());st[1]=p.hand[0];st[2]=p.hand[1];
                    const auto o=gpu_run(device.Get(),context.Get(),pass,s.cpu,p),o1=gpu_run(device.Get(),context.Get(),pass,s.cpu,q);const Img T=truth_of(sc,st,p);const std::string tag="side_by_side_"+std::string(gap>0?"":"touch_")+std::to_string(static_cast<int>(d*100));
                    std::printf("   (hands_side_by_side, apart %d cm each; whole image: %zu px show another surface than the truth; with the skeleton: %zu)\n",static_cast<int>(d*100),mismatch(o,T),mismatch(o1,T));
                    const auto gapf=[&](int x,int y) {bool l=false,r=false;for(int u=1;u<=40;++u) {l=l || (x-u>=0 && cls(T.c[static_cast<std::size_t>(y*N+x-u)])>=2);r=r || (x+u<N && cls(T.c[static_cast<std::size_t>(y*N+x+u)])>=2);}return l && r;};
                    const Ms g0=meas("side_by_side gap px (hand = bridged) [flags off]",o,T,0,gapf),g1=meas("side_by_side gap px (hand = bridged) [skeleton]",o1,T,0,gapf);
                    const Ms a0=meas("side_by_side hand A px [flags off]",o,T,2,all),b0=meas("side_by_side hand B px [flags off]",o,T,3,all);
                    const Ms a1=meas("side_by_side hand A px [skeleton]",o1,T,2,all),b1=meas("side_by_side hand B px [skeleton]",o1,T,3,all);
                    dump(tag,s,T,o);dump(tag+"_skel",s,T,o1);
                    const std::string ds=std::to_string(static_cast<int>(d*100))+" cm"+(gap>0?"":", touching");
                    check(g1.oc[0]==g1.n && g1.oc[1]+g1.oc[2]+g1.oc[3]==0,"hands_side_by_side "+ds+" (negative control): skeleton: the gap stays wall ("+std::to_string(g1.oc[0])+" of "+std::to_string(g1.n)+", 0 hand px wanted; flags off "+std::to_string(g0.oc[0])+")");
                    check(a1.oc[2]>=a0.oc[2] && b1.oc[3]>=b0.oc[3] && a1.mm<=a0.mm+1 && b1.mm<=b0.mm+1,"hands_side_by_side "+ds+": skeleton: the hands do not narrow (A shows hand A on "+std::to_string(a1.oc[2])+" of "+std::to_string(a1.n)+", flags off "+std::to_string(a0.oc[2])+"; B "+std::to_string(b1.oc[3])+" of "+std::to_string(b1.n)+", flags off "+std::to_string(b0.oc[3])+")");
                    agree(o,s,p,"hands_side_by_side "+ds+", flags off");agree(o1,s,q,"hands_side_by_side "+ds+", skeleton");
                }
            }
            {   // g) self_* (2026-12-04 v1602, the far wall seen through gaps INSIDE one hand): part of one rig hides another in the source; the hand turns about its wrist and moves,
                // the nearer part slides off and uncovers the hidden one. Truth = every box of the rig at the hand's step. Printed: truth hand/arm/held px (1 px eroded) showing wall, knob off -> on.
                const Box wallf{I9,{0,0,-2},{6,6,.1},0.f,0};
                struct Sc {std::string name;std::vector<Box> sc;V3 P;double deg,dx;bool held;bool want;std::array<int,4> win;V3 axis{0,1,0};};   // win: x0 x1 y0 y1 of the pixels scored   // want: off must show >= 8 wall px, on <= 1; else on <= off (control)
                const auto mk=[&](double gz,double fx,double fy) {   // palm 14 cm at 0.40 m, one 2 cm finger gz in front of it at (fx,fy) on the palm
                    Box palm{I9,{0,-.2,-.4},{.07,.05,.005},60.f,254},fing{I9,{fx,-.2+fy,-.4+gz},{.01,.03,.005},100.f,254};return std::vector<Box>{wallf,palm,fing};};
                std::vector<Sc> cases;
                cases.push_back({"self_finger_on_palm 4 cm",mk(.04,.015,0),{0,-.2,-.4},40,.02,false,true,{44,57,66,77}});
                cases.push_back({"self_finger_on_palm 1.5 cm (Crack-closed control)",mk(.015,.015,0),{0,-.2,-.4},40,.02,false,false,{44,57,66,77}});
                cases.push_back({"self_finger_at_palm_edge 4 cm",mk(.04,.058,0),{0,-.2,-.4},40,.02,false,false,{44,N,66,77}});
                {   // self_hand_sleeve: the forearm (arm layer, drawn elbow 25 cm off) with its cuff edge 4 cm in front of the palm
                    Box palm{I9,{0,-.2,-.4},{.07,.05,.005},60.f,254},arm{I9,{0,-.33,-.36},{.045,.11,.012},70.f,254};
                    cases.push_back({"self_hand_sleeve",{wallf,palm,arm},{0,-.2,-.4},30,.03,false,true,{44,54,70,86},{1,0,0}});
                }
                {   // 2026-12-05 self_opening_gap: two fingers of one hand (no palm) 5 cm apart in depth with a 5 mm gap between them; the hand turns 40 deg about the wrist: the gap opens
                    // wider, truth = the wall through it (the reverse metric: truth wall px showing hand)
                    Box fa{I9,{-.0125,-.2,-.35},{.01,.03,.005},60.f,254},fb{I9,{.0125,-.2,-.40},{.01,.03,.005},100.f,254};
                    cases.push_back({"self_opening_gap",{wallf,fa,fb},{0,-.2,-.4},40,.02,false,false,{36,60,62,80}});
                }
                {   // self_grip: a held bar (253, hand 1) behind four finger boxes, through the fist
                    Box palm{I9,{0,-.2,-.4},{.07,.05,.005},60.f,254},bar{I9,{0,-.17,-.375},{.02,.09,.02},80.f,253};bar.side=2;
                    std::vector<Box> sc{wallf,palm,bar};for(int k=0;k<4;++k) sc.push_back(Box{I9,{(k-1.5)*.026,-.2,-.35},{.012,.03,.005},static_cast<float>(100+k),254});
                    cases.push_back({"self_grip",sc,{0,-.2,-.4},40,.02,true,true,{44,57,66,N}});
                }
                {   // 2026-12-05 (v1603 review, finding 3): an ARM hypothesis under a HAND texel 4 cm nearer: (B)'s gate compared the landing with Try's re-depthed Q (already at the nearer texel), so it
                    // missed a true self-occlusion. The forearm (254 + elbow = ARM) behind, a held bar (253, side = HAND) 4 cm in front, the hand turned 15 deg and stepped 5 cm. Found by a sweep of 180
                    // such scenes (v1603's gate vs the review's pure gate vs the union): the union fixes truth-arm pixel (56,90), which showed the wall before; 24h asserts it.
                    Box arm{I9,{0,-.25,-.41},{.06,.12,.012},70.f,254},bar{I9,{.03,-.25,-.378},{.02,.08,.02},80.f,253};bar.side=2;
                    cases.push_back({"self_arm_under_hand 4 cm",{wallf,arm,bar},{0,-.25,-.4},15,.05,true,false,{36,66,62,94},{0,1,0}});
                    {Box bar2=bar;bar2.t={.03,-.25,-.395};cases.push_back({"self_arm_under_hand 1.5 cm",{wallf,arm,bar2},{0,-.25,-.4},15,.05,true,false,{36,66,62,94},{0,1,0}});}   // review A3: the splat key is 3 % nearer than an arm seed's true depth: a 1.5 cm self-occlusion must still fire
                }
                for(const Sc& c:cases) {
                    const Source s=render_source(c.sc,JX,JY);
                    auto p=base(JX,JY);p.hand_on={false,true};p.palm[1]=c.P;p.elbow_at[1]={c.P[0],c.P[1]-.25,c.P[2]+.05,1};
                    const V3 W{c.P[0],c.P[1]-.05,c.P[2]};const M9 R=rot(c.axis,c.deg);const V3 RW=mul(R,W);p.hand[1].r=R;p.hand[1].t={W[0]-RW[0]+c.dx,W[1]-RW[1],W[2]-RW[2]};
                    box_skel(p,1,c.P,I9,.04,.05,.03);
                    flags(p,true);auto q=p;p.self_occlusion=false;q.self_occlusion=true;
                    std::vector<Rg> st(c.sc.size(),p.hand[1]);st[0]=Rg{};
                    const auto o0=gpu_run(device.Get(),context.Get(),pass,s.cpu,p),o1=gpu_run(device.Get(),context.Get(),pass,s.cpu,q);const Img T=truth_of(c.sc,st,p);
                    const auto in2=[&](int x,int y) {return x>=c.win[0] && x<=c.win[1] && y>=c.win[2] && y<=c.win[3];};   // the window around the occlusion: the hand's own silhouette (rigid truth vs the arm blend) is not the gap
                    const Ms a0=meas(c.name+" hand px (wall = the gap) [self off]",o0,T,2,in2),b0=meas(c.name+" finger px [self off]",o0,T,3,in2);
                    const Ms a1=meas(c.name+" hand px (wall = the gap) [self on]",o1,T,2,in2),b1=meas(c.name+" finger px [self on]",o1,T,3,in2);
                    const auto wallpx=[&](const std::vector<Px>& o) {std::size_t n=0;for(int y=0;y<N;++y) for(int x=0;x<N;++x) if(in2(x,y) && T.c[static_cast<std::size_t>(y*N+x)][2]>=45.f && cls(o[static_cast<std::size_t>(y*N+x)])==0) ++n;return n;};   // plain count (a 1 px line is eroded away by meas)
                    const std::size_t w0=wallpx(o0),w1=wallpx(o1);(void)a0;(void)b0;(void)a1;(void)b1;
                    // 2026-12-05 the REVERSE metric: truth wall px (id < 15) in the window that show a hand/arm/held surface (the self rule painting a hand into a true gap)
                    const auto revpx=[&](const std::vector<Px>& o) {std::size_t n=0;for(int y=0;y<N;++y) for(int x=0;x<N;++x) if(in2(x,y) && cls(T.c[static_cast<std::size_t>(y*N+x)])==0 && cls(o[static_cast<std::size_t>(y*N+x)])>=2) ++n;return n;};
                    const std::size_t r0=revpx(o0),r1=revpx(o1);
                    {   // HandHole on top of the self rule (2026-12-05): no worse than without it within the caps below
                        auto qh=q;qh.skel_hole=true;const auto o2=gpu_run(device.Get(),context.Get(),pass,s.cpu,qh);const std::size_t w2=wallpx(o2),r2=revpx(o2);
                        std::printf("   (hands %s [hole]: truth hand px showing the wall %zu (self on %zu), reverse %zu (self on %zu))\n",c.name.c_str(),w2,w1,r2,r1);
                        if(!c.name.empty() && c.name.find("arm_under")==std::string::npos) {check(w2<=w1,"hands_"+c.name+" [hole]: truth hand px showing the wall "+std::to_string(w2)+" (want <= "+std::to_string(w1)+", without the pass)");check(r2<=r1+HOLE_REV_SLACK,"hands_"+c.name+" [hole]: reverse metric "+std::to_string(r2)+" vs "+std::to_string(r1)+" without the pass (want <= +"+std::to_string(HOLE_REV_SLACK)+")");}
                        agree(o2,s,qh,"hands_"+c.name+", self on + hole");
                    }
                    std::printf("   (hands %s reverse metric: truth wall px showing a hand: self off %zu, self on %zu)\n",c.name.c_str(),r0,r1);
                    // caps = the v1602/v1603 numbers before the (B) gate (the reverse px come mostly from Fill's (A) skeleton bit, a finger's gap filled with its own hand): no worse than then
                    const std::size_t cap=c.name.find("1.5 cm")!=std::string::npos?18u:c.name.find("edge")!=std::string::npos?20u:c.name.find("sleeve")!=std::string::npos?17u:c.name.find("grip")!=std::string::npos?12u:c.name.find("opening")!=std::string::npos?9u:10u;
                    const bool au=c.name.find("arm_under")!=std::string::npos;   // 24h: only the pixel check below (the rotated forearm's own silhouette edge shows the wall in every variant)
                    if(!au) check(r1<=cap,"hands_"+c.name+": reverse metric (truth wall px showing hand): off "+std::to_string(r0)+", on "+std::to_string(r1)+" (want on <= "+std::to_string(cap)+", the numbers before the (B) gate)");
                    if(std::getenv("SW2_SELF_DBG")) {for(int pass_=0;pass_<2;++pass_) {std::printf("   [%s wall px (x,y,truth id):",pass_?"on":"off");for(int y=1;y<N-1;++y) for(int x=1;x<N-1;++x) {const std::size_t i=static_cast<std::size_t>(y*N+x);const auto& oo=(pass_?o1:o0)[i];if(T.c[i][2]>=45.f && cls(oo)==0) std::printf(" (%d,%d,%.0f)",x,y,T.c[i][2]);}std::printf("]\n");}}
                    dump("self_"+std::to_string(&c-cases.data()),s,T,o0);dump("self_"+std::to_string(&c-cases.data())+"_on",s,T,o1);
                    if(au) check(cls(o1[static_cast<std::size_t>(90*N+56)])>=2,"hands_"+c.name+": truth arm pixel (56,90), behind a nearer HAND texel of the bar: out id "+fmt(o1[static_cast<std::size_t>(90*N+56)][2])+" (want a hand/arm/held surface, not the wall: (B) fires on the hypothesis point; v1603's gate showed the wall)");
                    else if(c.name=="self_grip") check(w0>=8 && w1*4<=w0,"hands_"+c.name+": truth hand/arm/held px (bar silhouette included) showing the wall: knob off "+std::to_string(w0)+" (want >= 8), on "+std::to_string(w1)+" (want <= a quarter of off)");
                    else if(c.want) check(w0>=8 && w1<=1,"hands_"+c.name+": truth hand/arm/held px showing the wall: knob off "+std::to_string(w0)+" (want >= 8), on "+std::to_string(w1)+" (want <= 1)");
                    else check(w1<=w0 && (c.name.find("opening")!=std::string::npos || w1<=(c.name.find("edge")!=std::string::npos?3u:1u)),"hands_"+c.name+": truth hand px showing the wall: knob off "+std::to_string(w0)+", on "+std::to_string(w1)+" (want on <= off and <= 1)");
                    agree(o0,s,p,"hands_"+c.name+", self off");agree(o1,s,q,"hands_"+c.name+", self on");
                }
            }
            {   // h) rim_* (2026-12-05, v1603): a hand and a held bar move d (3 and 8 px) over (a) the legs (a BODY layer, mask 255, with a 1 cell slit to a far light wall beside the
                // hand's trailing edge) and (b) a bright world wall. Scored: the trailing strip = target px that show the surface in the truth but were the hand/bar in the source (1-12 px
                // wide). Printed per variant (self off = v1601 hand edges, on): px, other-surface px (wrong), "light" px (out shows the far light wall where truth is the legs: the old line),
                // "rim" px (out shows the hand/bar where truth is the surface: the dark grip rim), mean colour error of the right-surface px.
                const Box farwall{I9,{0,0,-2},{6,6,.1},0.f,0};
                for(int variant=0;variant<2;++variant) for(const double d:{.03,.08}) {
                    Box fist{I9,{0,-.1,-.40},{.05,.05,.012},60.f,254},bar{I9,{0,-.1,-.36},{.012,.10,.012},80.f,253};bar.side=2;
                    std::vector<Box> sc;
                    if(variant==0) {   // legs: two BODY boxes 2 cm apart at 0.8 m (id 30), the slit at the hand's left edge, the far light wall behind
                        Box la{I9,{-.65,0,-.8},{.55,2,.02},30.f,255},lb{I9,{.55,0,-.8},{.6,2,.02},34.f,255};
                        sc={farwall,la,lb,fist,bar};
                    } else {Box w{I9,{0,0,-.8},{3,3,.02},5.f,0};sc={farwall,w,fist,bar};}
                    const std::size_t nh=2;   // the last two boxes are the hand
                    const Source s=render_source(sc,JX,JY);
                    auto p=base(JX,JY);p.hand_on={false,true};p.palm[1]={0,-.1,-.40};p.elbow_at[1]={0,-.35,-.35,1};p.tip[1]={0,.1,-.36};p.tip_on[1]=true;p.hand[1].t={d,0,0};
                    box_skel(p,1,{0,-.1,-.40},I9,.04,.05,.03);flags(p,true);
                    std::vector<Rg> st(sc.size());st[sc.size()-1]=p.hand[1];st[sc.size()-2]=p.hand[1];
                    const Img T=truth_of(sc,st,p);
                    for(int on=0;on<2;++on) {
                        auto q=p;q.self_occlusion=on!=0;const auto o=gpu_run(device.Get(),context.Get(),pass,s.cpu,q);
                        std::size_t n=0,wrong=0,light=0,rim=0,ne=0;double se=0;
                        for(int y=2;y<N-2;++y) for(int x=2;x<N-2;++x) {
                            const std::size_t i=static_cast<std::size_t>(y*N+x);const int b=s.box[i];
                            if(b<static_cast<int>(sc.size()-nh) || b>=static_cast<int>(sc.size())) continue;   // not the hand in the source
                            if(cls(T.c[i])>=2) continue;                                                       // truth shows the hand there
                            ++n;const int oc=cls(o[i]),tc=cls(T.c[i]);
                            if(std::abs(o[i][2]-T.c[i][2])>1e-3f) {++wrong;if(oc==0 && tc==1) ++light;if(oc>=2) {++rim;if(std::getenv("SW2_RIM_DBG")) std::printf("      rimpx x %d y %d out id %.0f truth id %.0f srcbox %d\n",x,y,o[i][2],T.c[i][2],b);}}
                            else {se+=std::hypot(o[i][0]-T.c[i][0],o[i][1]-T.c[i][1])/(T.s[i]*TPP);++ne;}
                        }
                        std::printf("   (hands rim_%s d %d cm self %s: strip %zu px; wrong surface %zu (light %zu, hand rim %zu); mean colour err %s px over %zu)\n",variant?"wall":"legs",static_cast<int>(d*100),on?"on":"off",n,wrong,light,rim,fmt(ne?se/static_cast<double>(ne):0).c_str(),ne);
                        dump(std::string("rim_")+(variant?"wall":"legs")+"_"+std::to_string(static_cast<int>(d*100))+(on?"_on":"_off"),s,T,o);
                        {   // 2026-12-05 (v1603 review): assert the counts (today's numbers, v1603 + review fixes: no more wrong / light / hand-rim px than these) so "all passed" means something
                            const std::size_t cw[2][2]{{78,141},{12,0}},cl[2][2]{{0,60},{0,0}},cr[2][2]{{12,0},{12,0}};const int di=d>.05?1:0;   // 2026-12-06 (H3 body fill): legs 66,125 -> 78,141 (axis veto: world on both ends of a line keeps the world; the v1647 smear was 8 cells wide for a 3 cell slit, now 3 at the ends, closed in the middle rows): the 1 cell slit between the legs now fills with body (hole over the body takes body) in the trailing strip; hands_over_body: body px showing the wall 29 -> 11
                            if(on) check(wrong<=cw[variant][di] && light<=cl[variant][di] && rim<=cr[variant][di],std::string("hands_rim_")+(variant?"wall ":"legs ")+std::to_string(static_cast<int>(d*100))+" cm: wrong "+std::to_string(wrong)+" (<= "+std::to_string(cw[variant][di])+"), light "+std::to_string(light)+" (<= "+std::to_string(cl[variant][di])+"), hand rim "+std::to_string(rim)+" (<= "+std::to_string(cr[variant][di])+")");
                        }
                        agree(o,s,q,std::string("hands_rim_")+(variant?"wall ":"legs ")+std::to_string(static_cast<int>(d*100))+" cm, self "+(on?"on":"off"));
                    }
                }
            }
            {   // j) rim_gap / rim_edge (2026-12-05, v1603 review findings 1 and 2). rim_gap: two fingers (254, ARM) 2 px apart in front of a bright wall, the hand steps d: the gap is bare wall
                // in the truth; no hand colour may show in it (the rim must not take a hand texel's colour for a wall sliver). rim_edge: one fist steps under 1 texel: its edge px keep their hand
                // colour (the rim must not erode a hand silhouette cell that Try(idx) fails on).
                const Box w{I9,{0,0,-.8},{3,3,.02},5.f,0};
                for(int variant=0;variant<2;++variant) for(const double d:{.002,.004,.01}) {
                    std::vector<Box> sc{w};
                    if(variant==0) {sc.push_back(Box{I9,{-.0185,-.1,-.40},{.01,.05,.012},60.f,254});sc.push_back(Box{I9,{.0185,-.1,-.40},{.01,.05,.012},100.f,254});}
                    else sc.push_back(Box{I9,{0,-.1,-.40},{.04,.05,.012},60.f,254});
                    const Source s=render_source(sc,JX,JY);
                    auto p=base(JX,JY);p.hand_on={false,true};p.palm[1]={0,-.1,-.40};p.elbow_at[1]={0,-.35,-.35,1};p.hand[1].t={d,0,0};
                    box_skel(p,1,{0,-.1,-.40},I9,.04,.05,.03);flags(p,true);
                    std::vector<Rg> st(sc.size(),p.hand[1]);st[0]=Rg{};const Img T=truth_of(sc,st,p);
                    auto q=p;q.self_occlusion=true;const auto o=gpu_run(device.Get(),context.Get(),pass,s.cpu,q);
                    std::size_t gap=0,gaphand=0,edge=0,edgewall=0;
                    for(int y=54;y<=66;++y) for(int x=1;x<N-1;++x) {
                        const std::size_t i=static_cast<std::size_t>(y*N+x);
                        if(variant==0 && x>=40 && x<=56 && cls(T.c[i])==0) {++gap;gaphand+=cls(o[i])>=2;}
                        if(variant==1 && cls(T.c[i])>=2) {const bool in=cls(T.c[static_cast<std::size_t>(y*N+x-1)])>=2 && cls(T.c[static_cast<std::size_t>(y*N+x+1)])>=2;if(!in){++edge;edgewall+=cls(o[i])==0;}}
                    }
                    const std::string nm=std::string(variant?"rim_edge ":"rim_gap ")+std::to_string(static_cast<int>(d*1000))+" mm";
                    std::printf("   (hands %s: %zu truth gap px, %zu show hand; %zu truth edge px, %zu show the wall)\n",nm.c_str(),gap,gaphand,edge,edgewall);
                    if(variant==0) check(gap>=8 && gaphand<=RIMGAP_CAP,"hands_"+nm+": hand colour inside the 2 px wall gap on "+std::to_string(gaphand)+" of "+std::to_string(gap)+" px (want <= "+std::to_string(RIMGAP_CAP)+")");
                    else check(edge>=4 && edgewall<=RIMEDGE_CAP,"hands_"+nm+": hand silhouette edge px showing the wall "+std::to_string(edgewall)+" of "+std::to_string(edge)+" (want <= "+std::to_string(RIMEDGE_CAP)+")");
                    agree(o,s,q,"hands_"+nm);
                }
            }
            {   // k) skel_box_near (2026-12-05, v1603 review finding 4): the culling box must change no pixel where a forearm point lies within 12 cm of the eye plane. The upper hand (palm 15 cm from the
                // camera) has its drawn elbow BEHIND the eye plane (d <= 0): rest step identity, hand step 3 cm, so the hull's rule lines cross the plane. Culled image == whole-image box image.
                const std::vector<Box> lo=hand_boxes({-.01,-.1,-.50},I9,60.f,.012,.03,.06,.05,.045),up=hand_boxes({.015,-.12,-.15},I9,100.f,.01,.02,.04,.035,.03);
                std::vector<Box> sc{wall};sc.insert(sc.end(),lo.begin(),lo.end());sc.insert(sc.end(),up.begin(),up.end());
                for(int j=0;j<3;++j) sc.push_back(Box{I9,{.015,-.2-.08*j,-.12+.05*j},{.03,.04,.012},100.f,254});
                const Source s=render_source(sc,JX,JY);
                for(int variant=0;variant<2;++variant) {   // 0: both hands with skeletons, 1: the upper hand's skeleton only
                    auto p=base(JX,JY);p.hand_on={variant==0,true};p.palm[0]={-.01,-.1,-.50};p.elbow_at[0]={-.01,-.4,-.45,1};p.palm[1]={.015,-.12,-.15};p.elbow_at[1]={.015,-.4,.05,1};
                    p.hand[1].t={.03,0,0};
                    if(variant==0) box_skel(p,0,{-.01,-.1,-.50},I9,.03,.05,.045);
                    box_skel(p,1,{.015,-.12,-.15},I9,.02,.035,.03);flags(p,true);p.self_occlusion=true;
                    auto q=p;q.skel_box=false;
                    const auto o_box=gpu_run(device.Get(),context.Get(),pass,s.cpu,p),o_all=gpu_run(device.Get(),context.Get(),pass,s.cpu,q);
                    check(std::memcmp(o_box.data(),o_all.data(),o_box.size()*sizeof(Px))==0,"skel_box_near "+std::to_string(variant)+": the culled image equals the no-box image (elbow at d <= 0, hand at 15 cm), bit for bit");
                    agree(o_box,s,p,"skel_box_near "+std::to_string(variant));
                }
            }
            {   // i) hover_* (2026-12-05, headset v1602: "one hand hovering over the other, moving it: holes filled with light or background pixels"): the left hand still, the right hand 8 cm
                // nearer moves d (5, 10, 15 px) sideways both ways, and lifts off (toward the camera and up). Scored: the truth px of the LOWER hand that the upper hand covered in the
                // source (uncovered texels): out shows the wall/background (the light fill), the upper hand's grip colour, or another surface; the colour error of the right ones.
                std::size_t hover_bg=0,hole_bg=0,hole_bg_caps=0,hole_upper=0,trail_bg=0,trail_tp=0;
                const auto bone0=[&](const d2vr::SpacewarpV2Params& pp,const V3& P) {   // BoneDist(0, P) (the lower hand's capsules: digits, palm fan, forearm), metres
                    const auto seg=[](const V3& q,const V3& a,const V3& b) {const V3 ab=sub(b,a);double u=0;const double l2=ab[0]*ab[0]+ab[1]*ab[1]+ab[2]*ab[2];if(l2>1e-12) u=std::clamp(((q[0]-a[0])*ab[0]+(q[1]-a[1])*ab[1]+(q[2]-a[2])*ab[2])/l2,0.,1.);
                        const V3 d=sub(q,add(a,{ab[0]*u,ab[1]*u,ab[2]*u}));return std::sqrt(d[0]*d[0]+d[1]*d[1]+d[2]*d[2]);};
                    const auto& j=pp.hand_joint[0];double best=1e9;
                    for(std::size_t f=0;f<5;++f) {V3 a=j[0];for(std::size_t kk=0;kk<3;++kk) {const V3 c=j[1+3*f+kk];if(c[0]*c[0]+c[1]*c[1]+c[2]*c[2]<1e-8) break;best=std::min(best,seg(P,a,c)-(kk==0?(f==0?.02:.028):.015));a=c;}}
                    if(pp.elbow_at[0][3]>0) best=std::min(best,seg(P,j[0],V3{pp.elbow_at[0][0],pp.elbow_at[0][1],pp.elbow_at[0][2]})-.04);
                    return best;
                };
                for(int mode=0;mode<3;++mode) for(const double d:{.04,.08,.12}) {
                    std::vector<Box> lo=hand_boxes({-.01,-.1,-.50},I9,60.f,.012,.03,.06,.05,.045);lo.push_back(Box{I9,{-.01,-.275,-.475},{.03,.125,.03},65.f,254});   // review L1: the forearm the elbow_at joint implies (a box where the capsule is)
                    const std::vector<Box> up=hand_boxes({.015,-.12,-.42},I9,100.f,.01,.02,.04,.035,.03);   // the lower hand larger: it shows around the upper one
                    std::vector<Box> sc{wall};sc.insert(sc.end(),lo.begin(),lo.end());sc.insert(sc.end(),up.begin(),up.end());
                    const Source s=render_source(sc,JX,JY);
                    auto p=base(JX,JY);p.hand_on={true,true};p.palm[0]={-.01,-.1,-.50};p.elbow_at[0]={-.01,-.4,-.45,1};p.palm[1]={.015,-.12,-.42};p.elbow_at[1]={.015,-.4,-.37,1};
                    p.hand[1].t=mode==0?V3{d,0,0}:mode==1?V3{-d,0,0}:V3{0,d*.5,d*.5};   // 2: lift off (toward the camera and up)
                    box_skel(p,0,{-.01,-.1,-.50},I9,.03,.05,.045);box_skel(p,1,{.015,-.12,-.42},I9,.02,.035,.03);flags(p,true);
                    std::vector<Rg> st(sc.size());for(std::size_t i=1+lo.size();i<sc.size();++i) st[i]=p.hand[1];
                    const Img T=truth_of(sc,st,p);const std::string name=std::string("hover_")+(mode==0?"right":mode==1?"left":"lift")+"_"+std::to_string(static_cast<int>(d*100));
                    std::size_t rev1=0;   // the reverse metric of the self-on, hole-off run (on == 1)
                    for(int on=0;on<4;++on) {   // 0: self off, 1: self on (today), 2: + the HandHole pass (skel_hole), 3: self on + the trail (rig_background; 2026-12-05)
                        auto q=p;q.self_occlusion=on!=0;q.skel_hole=on==2;q.rig_background=on==3 && !std::getenv("SW2_TRAIL_OFF");const auto o=gpu_run(device.Get(),context.Get(),pass,s.cpu,q);
                        std::size_t n=0,wallpx=0,otherhand=0,wrong=0,ne=0,capn=0,capbg=0,rev=0;double se=0;
                        Cam cam;cam.m=p.m;cam.c=p.c;
                        for(int y=1;y<N-1;++y) for(int x=1;x<N-1;++x) {
                            const std::size_t i=static_cast<std::size_t>(y*N+x);const int b=s.box[i];
                            if(b>=static_cast<int>(1+lo.size()) && cls(T.c[i])==0 && cls(o[i])>=2) ++rev;   // truth wall px that were the upper hand in the source and now show a hand
                            if(b<static_cast<int>(1+lo.size()) || cls(T.c[i])!=2) continue;   // the source pixel was the upper hand; the truth is the lower hand
                            ++n;const int oc=cls(o[i]);
                            const V3 dd=ray(cam,(x+.5)/N,(y+.5)/N);const V3 P=add(cam.c,{dd[0]*T.s[i],dd[1]*T.s[i],dd[2]*T.s[i]});const bool incap=bone0(p,P)<=0;capn+=incap;
                            if(std::abs(o[i][2]-T.c[i][2])>1e-3f) {++wrong;if(oc<=1) {++wallpx;capbg+=incap;} else if(oc==3) ++otherhand;}
                            else {se+=std::hypot(o[i][0]-T.c[i][0],o[i][1]-T.c[i][1])/(T.s[i]*TPP);++ne;}
                        }
                        if(on==1) rev1=rev;
                        std::printf("   (hands %s %s: %zu uncovered lower-hand px; background/light %zu, upper hand's colour %zu, other surface %zu; mean colour err %s px over %zu; in the lower hand's capsules %zu px, %zu of them background; reverse (truth wall showing hand) %zu)\n",name.c_str(),on==0?"self off":on==1?"self on":on==2?"self on + hole":"self on + trail",n,wallpx,otherhand,wrong-wallpx-otherhand,fmt(ne?se/static_cast<double>(ne):0).c_str(),ne,capn,capbg,rev);
                        {   // 2026-12-05 (v1603 review): the background/light px per case, today's numbers (right 0 5 10, left 22 47 10, lift 0 0 5): no worse
                            const std::size_t cb[3][3]{{0,14,19},{25,65,19},{0,0,2}};const int di=d>.1?2:d>.06?1:0;
                            const std::size_t cu[3][3]{{15,0,0},{0,3,0},{0,0,0}};   // the upper hand's grip colour (a hidden-rig-seed cell must keep the hand colour, not turn to wall)
                            if(on==1) check(otherhand<=cu[mode][di],"hands_"+name+": upper hand's colour px "+std::to_string(otherhand)+" (want <= "+std::to_string(cu[mode][di])+")");
                            if(on==1) {check(wallpx<=cb[mode][di],"hands_"+name+": background/light px "+std::to_string(wallpx)+" (want <= "+std::to_string(cb[mode][di])+")");hover_bg+=wallpx;}
                            if(on==2) {   // 2026-12-05 (HandHole, Fable 5.2's section 4): the claimed cells show the lower hand
                                check(wallpx<=6,"hands_"+name+" [hole]: background/light px "+std::to_string(wallpx)+" (want <= 6)");
                                check(capbg==0,"hands_"+name+" [hole]: background px inside the lower hand's capsules "+std::to_string(capbg)+" of "+std::to_string(capn)+" (want 0)");
                                check(otherhand<=cu[mode][di],"hands_"+name+" [hole]: the upper hand's colour on "+std::to_string(otherhand)+" px (want <= "+std::to_string(cu[mode][di])+", today's: cells Try draws, not holes)");
                                check(rev<=rev1+HOLE_REV_CAP,"hands_"+name+" [hole]: reverse metric (truth wall px showing a hand) "+std::to_string(rev)+" vs "+std::to_string(rev1)+" without the pass (want <= +"+std::to_string(HOLE_REV_CAP)+", the lab's capsules are fatter than its boxes: the design predicted +6)");
                                hole_bg+=wallpx;hole_bg_caps+=capbg;hole_upper+=otherhand;
                            }
                        }
                        if(on==3) {trail_bg+=wallpx;std::size_t tpx=0;(void)d2vr::spacewarp_v2_reference(s.cpu,q,N,N,&tpx);trail_tp+=tpx;}
                        dump(name+(on==0?"_off":on==1?"_on":on==2?"_hole":"_trail"),s,T,o);
                        agree(o,s,q,"hands_"+name+", "+(on==0?"self off":on==1?"self on":on==2?"self on + hole":"self on + trail"));
                    }
                }
                std::printf("   (hover_* with the trail on, HandHole off: background/light px %zu (self on %zu, HandHole %zu); trail cells filled over the 9 runs %zu)\n",trail_bg,hover_bg,hole_bg,trail_tp);
                check(trail_bg<=hover_bg,"hover_* [trail]: background/light px "+std::to_string(trail_bg)+" (want <= "+std::to_string(hover_bg)+", the trail off)");
                check(hover_bg<=144,"hover_*: total background/light px with the knobs on "+std::to_string(hover_bg)+" (want <= 144, today's with L1's forearm)");
                check(hole_bg<=15 && hole_bg_caps==0 && hole_upper<=15,"hover_* [hole]: total background/light px "+std::to_string(hole_bg)+" (want <= 15), inside the capsules "+std::to_string(hole_bg_caps)+" (want 0), upper hand's colour "+std::to_string(hole_upper)+" (want <= 15, today's)");
                check(hover_bg>=hole_bg+40,"hover_* [hole]: (control) the knob off leaves "+std::to_string(hover_bg)+" background/light px, the pass "+std::to_string(hole_bg)+" (the assertions above fail with the knob off)");
                {   // no skeleton block: the pass has nothing to run on, bit for bit (skel_hole is the only difference)
                    const std::vector<Box> lo=hand_boxes({-.01,-.1,-.50},I9,60.f,.012,.03,.06,.05,.045),up=hand_boxes({.015,-.12,-.42},I9,100.f,.01,.02,.04,.035,.03);
                    std::vector<Box> sc{wall};sc.insert(sc.end(),lo.begin(),lo.end());sc.insert(sc.end(),up.begin(),up.end());const Source s=render_source(sc,JX,JY);
                    auto p=base(JX,JY);p.hand_on={true,true};p.palm[0]={-.01,-.1,-.50};p.elbow_at[0]={-.01,-.4,-.45,1};p.palm[1]={.015,-.12,-.42};p.elbow_at[1]={.015,-.4,-.37,1};p.hand[1].t={.08,0,0};p.self_occlusion=true;
                    auto q=p;q.skel_hole=false;p.skel_hole=true;   // (no hand_joint: skel_side/fill/wrist off, no skeleton block)
                    const auto o_on=gpu_run(device.Get(),context.Get(),pass,s.cpu,p),o_off=gpu_run(device.Get(),context.Get(),pass,s.cpu,q);
                    check(std::memcmp(o_on.data(),o_off.data(),o_on.size()*sizeof(Px))==0,"hover_* [hole]: no skeleton: skel_hole on = off, bit for bit");
                }
                {   // two skeletons far apart on the screen: the pass is not dispatched (sw2_hole_rect), the image is the pass-off image bit for bit
                    const std::vector<Box> lo=hand_boxes({-.30,-.1,-.50},I9,60.f,.012,.03,.06,.05,.045),up=hand_boxes({.30,-.12,-.42},I9,100.f,.01,.02,.04,.035,.03);
                    std::vector<Box> sc{wall};sc.insert(sc.end(),lo.begin(),lo.end());sc.insert(sc.end(),up.begin(),up.end());const Source s=render_source(sc,JX,JY);
                    auto p=base(JX,JY);p.hand_on={true,true};p.palm[0]={-.30,-.1,-.50};p.elbow_at[0]={-.30,-.4,-.45,1};p.palm[1]={.30,-.12,-.42};p.elbow_at[1]={.30,-.4,-.37,1};p.hand[1].t={.08,0,0};p.self_occlusion=true;
                    box_skel(p,0,{-.30,-.1,-.50},I9,.03,.05,.045);box_skel(p,1,{.30,-.12,-.42},I9,.02,.035,.03);flags(p,true);
                    auto q=p;q.skel_hole=false;p.skel_hole=true;
                    const auto o_on=gpu_run(device.Get(),context.Get(),pass,s.cpu,p),o_off=gpu_run(device.Get(),context.Get(),pass,s.cpu,q);
                    auto kk=d2vr::spacewarp_v2_constants(p,N,N,true,true,N,N);int rr[4];
                    check(!d2vr::sw2_hole_rect(kk,N,N,rr) && std::memcmp(o_on.data(),o_off.data(),o_on.size()*sizeof(Px))==0,"hover_* [hole]: hands far apart on the screen: no dispatch, pass on = off, bit for bit");
                }
                {   // 2026-12-05 (trail, Fable 5.2 design; user: "when I put a hand over a hand or over a weapon, the hole fills from the world background, not from the weapon or arm behind it"):
                    // j) trail_*: Fill's Hidden bit 2 (SpacewarpV2Params::rig_background). No skeleton, no bones: the upper rig sits only 2 cm in front (bit 0 needs 5 % + 1 cm), the lower layer's
                    // bands are wider than bit 0's 7 cells or lie beyond bit 1's 3 cm of bones. Palms of the two hands share the box centre's xy at their own plane, so every texel is sided by its plane.
                    // Score = truth px of the LOWER layer (1 px eroded) whose source texel was the occluder, that the output does NOT show in the lower layer's own colour (the wall, the pull-push light blend, or the occluder's colour). SW2_TRAIL_OFF=1 runs the "on" images with the knob off
                    // (every positive assertion below must then FAIL: the lab's proof that the knob, not the scene, makes them pass; the expected failure count is recorded in the review notes, a change in it is a signal).
                    const bool trail_knob=!std::getenv("SW2_TRAIL_OFF");
                    const auto footprint=[&](const Box& b,const d2vr::SpacewarpV2Params& p) {   // (the block-10 helpers live in the SW2_HANDS_ONLY gate's scope)
                        const auto now=moved({b},p);Cam cam;cam.m=p.m;cam.c=p.c;std::vector<char> f(N*N,0);
                        for(int y=0;y<N;++y) for(int x=0;x<N;++x) f[static_cast<std::size_t>(y*N+x)]=cast(now,cam.c,ray(cam,(x+.5)/N,(y+.5)/N)).box==0;
                        return f;
                    };
                    const auto near_in=[&](const std::vector<char>& f,int x,int y,int r,bool want) {
                        for(int v=-r;v<=r;++v) for(int u=-r;u<=r;++u) {const int xx=x+u,yy=y+v;if(xx>=0 && yy>=0 && xx<N && yy<N && (f[static_cast<std::size_t>(yy*N+xx)]!=0)==want) return true;}
                        return false;
                    };
                    struct TR {std::size_t on_wall{},off_wall{},on_light{},on_other{},tp{};std::vector<Px> o_on,o_off;Img T;Source s;d2vr::SpacewarpV2Params q;};
                    const auto trail_run=[&](const std::string& name,const std::vector<Box>& sc,const auto& setup,const std::vector<Rg>& st,int occ_lo,int occ_hi,int tc) {
                        TR r;r.s=render_source(sc,JX,JY);auto p=base(JX,JY);setup(p);auto q=p;p.rig_background=false;q.rig_background=trail_knob;
                        r.o_off=gpu_run(device.Get(),context.Get(),pass,r.s.cpu,p);r.o_on=gpu_run(device.Get(),context.Get(),pass,r.s.cpu,q);r.T=truth_of(sc,st,p);r.q=q;
                        (void)d2vr::spacewarp_v2_reference(r.s.cpu,q,N,N,&r.tp);
                        for(int y=1;y<N-1;++y) for(int x=1;x<N-1;++x) {
                            const std::size_t i=static_cast<std::size_t>(y*N+x);const int b=r.s.box[i];if(cls(r.T.c[i])!=tc || b<occ_lo || b>=occ_hi) continue;
                            bool in=true;for(int v=-1;v<=1 && in;++v) for(int u=-1;u<=1;++u) in=in && cls(r.T.c[static_cast<std::size_t>((y+v)*N+x+u)])==tc;
                            if(!in) continue;
                            const auto bad=[&](const std::vector<Px>& o) {return std::abs(o[i][2]-r.T.c[i][2])>1e-3f;};   // not the lower layer's own colour: the wall, the light blend or the occluder's colour
                            r.off_wall+=bad(r.o_off);r.on_wall+=bad(r.o_on);r.on_light+=bad(r.o_on) && cls(r.o_on[i])==1;r.on_other+=bad(r.o_on) && cls(r.o_on[i])>=2;
                        }
                        std::printf("   (hands %s: lower-layer px not in its own colour: off %zu, on %zu (of those on: light blend %zu, a rig surface %zu); trail cells (CPU) %zu)\n",name.c_str(),r.off_wall,r.on_wall,r.on_light,r.on_other,r.tp);
                        dump(name+"_off",r.s,r.T,r.o_off);dump(name+"_on",r.s,r.T,r.o_on);
                        agree(r.o_on,r.s,q,"hands_"+name+", trail on");
                        return r;
                    };
                    const auto fp=[](const Box& b) {return V3{b.t[0],b.t[1],b.t[2]+b.half[2]};};   // a palm point on the box's FRONT face: the rig is sided by the nearest palm and a box's visible plane is its front
                    const auto pair_case=[&](const std::string& name,const Box& lower,const Box& upper,V3 slide,bool upper_moves,const V3* elbow=nullptr) {   // lower = hand 0, upper = hand 1 (2 cm nearer); elbow: the lower is a forearm (ARM layer), its palm at the wrist end
                        const std::vector<Box> sc{wall,lower,upper};
                        const auto setup=[&](d2vr::SpacewarpV2Params& p) {p.hand_on={true,true};p.palm[0]=fp(lower);p.palm[1]=fp(upper);(upper_moves?p.hand[1]:p.hand[0]).t=slide;
                            if(elbow) {p.palm[0]={lower.t[0],lower.t[1]+lower.half[1],lower.t[2]+lower.half[2]};p.elbow_at[0]={(*elbow)[0],(*elbow)[1],(*elbow)[2],1};
                                const double ty=upper.t[1]+upper.half[1],fz=upper.t[2]+upper.half[2];p.palm[1]={upper.t[0],ty,fz};p.elbow_at[1]={upper.t[0],ty+.25,fz,1};}};   // the upper hand: palm at its top end, its elbow above (its texels take the full hand step, and are sided by their own segment)
                        std::vector<Rg> st(sc.size());{auto pp=base(JX,JY);setup(pp);st[1]=pp.hand[0];st[2]=pp.hand[1];}
                        return trail_run(name,sc,setup,st,upper_moves?2:0,upper_moves?3:99,2);
                    };
                    std::size_t sum_off=0,sum_tp=0;
                    {   // trail_palm: a palm (254) 2 cm under another hand's palm, which slides +-x 8 / 12 / 16 cm (4 cm: Crack's reach, measure only below)
                        const Box lower{I9,{-.01,-.1,-.50},{.07,.10,.012},60.f,254},upper{I9,{-.01,-.1,-.48},{.03,.05,.012},100.f,254};
                        for(const double sg:{1.,-1.}) for(const double d:{.08,.12,.16}) {
                            const std::string nm="trail_palm_"+std::string(sg>0?"right":"left")+"_"+std::to_string(static_cast<int>(d*100));
                            const TR r=pair_case(nm,lower,upper,{sg*d,0,0},true);sum_off+=r.off_wall;sum_tp+=r.tp;
                            check(r.on_wall<=2,"hands_"+nm+": lower-hand px not in its colour "+std::to_string(r.on_wall)+" (want <= 2; knob off "+std::to_string(r.off_wall)+")");
                        }
                        for(const double ang:{22.5,45.}) for(const double d:{.08,.12}) {   // 2026-12-05 (Fable review M1): off-axis strokes; Fill's axis hops sit .38 s off a 22.5 deg line (a lateral tolerance of .1 leaves most of the band)
                            const std::string nm="trail_palm_"+std::to_string(static_cast<int>(ang*10))+"deg_"+std::to_string(static_cast<int>(d*100));const double ca=std::cos(ang*3.14159265358979/180),sa=std::sin(ang*3.14159265358979/180);
                            const TR r=pair_case(nm,lower,upper,{d*ca,d*sa,0},true);sum_off+=r.off_wall;sum_tp+=r.tp;
                            check(r.on_wall<=2,"hands_"+nm+": lower-hand px not in its colour "+std::to_string(r.on_wall)+" (want <= 2; knob off "+std::to_string(r.off_wall)+")");
                        }
                        for(const double sg:{1.,-1.}) {   // 4 cm = 4 px at this size: Crack (<= 8 cells, both hands one surface) closes the hole with the occluder's own edge before Fill; the knob changes nothing there. Printed only
                            {const TR r=pair_case("trail_palm_"+std::string(sg>0?"right":"left")+"_4",lower,upper,{sg*.04,0,0},true);
                            check(r.on_wall<=2,"hands_trail_palm_"+std::string(sg>0?"right":"left")+"_4: (Crack no longer closes a two-hand band with the occluder) px not in their colour "+std::to_string(r.on_wall)+" (want <= 2; knob off "+std::to_string(r.off_wall)+")");}
                        }
                        check(sum_off>=100 && sum_tp>0,"hands_trail_palm: (control) knob off leaves "+std::to_string(sum_off)+" wall px over the six cases (want >= 100), the trail filled "+std::to_string(sum_tp)+" cells (want > 0)");
                    }
                    {   // trail_forearm: a hand (254) 2 cm over a forearm (254 with a drawn elbow: an ARM layer), sliding across (x) and along (+y) it. (The spec's elbow-less forearm is sided by the nearest palm
                        // alone, which the hand's own plane wins for the lateral texels: the lab uses the real sided kind, palm -> elbow)
                        const Box lower{I9,{0,-.35,-.50},{.05,.15,.012},60.f,254},upper{I9,{0,-.25,-.48},{.03,.04,.012},100.f,254};const V3 elbow{0,-.50,-.488};
                        sum_off=sum_tp=0;
                        for(int k=0;k<3;++k) for(const double d:{.08,.12}) {
                            const V3 sl=k==0?V3{d,0,0}:k==1?V3{-d,0,0}:V3{0,d,0};
                            const std::string nm="trail_forearm_"+std::string(k==0?"right":k==1?"left":"along")+"_"+std::to_string(static_cast<int>(d*100));
                            const TR r=pair_case(nm,lower,upper,sl,true,&elbow);sum_off+=r.off_wall;sum_tp+=r.tp;
                            check(r.on_wall<=(k==2 && d>.1?4u:2u),"hands_"+nm+": forearm px not in its colour "+std::to_string(r.on_wall)+" (want <= "+std::to_string(k==2 && d>.1?4:2)+"; knob off "+std::to_string(r.off_wall)+")");
                        }
                        check(sum_off>=80 && sum_tp>0,"hands_trail_forearm: (control) knob off leaves "+std::to_string(sum_off)+" px (want >= 80), the trail filled "+std::to_string(sum_tp)+" cells (want > 0)");
                    }
                    {   // trail_weapon: hand 0 (254) 2 cm in front of a blade (253, hand 1; 60 cm long, its grip 28 cm to the left), sliding along it 4 / 8 cm each way
                        sum_off=sum_tp=0;
                        for(const double sg:{1.,-1.}) for(const double d:{.08}) {
                            const Box hnd{I9,{0,-.1,-.48},{.05,.06,.012},100.f,254};Box blade{I9,{0,-.1,-.50},{.30,.03,.012},60.f,253};blade.side=2;
                            const std::vector<Box> sc{wall,hnd,blade};
                            const auto setup=[&](d2vr::SpacewarpV2Params& p) {p.hand_on={true,true};p.palm[0]=fp(hnd);p.palm[1]={-.28,-.1,-.50};p.hand[0].t={sg*d,0,0};};
                            std::vector<Rg> st(sc.size());{auto pp=base(JX,JY);setup(pp);st[1]=pp.hand[0];}
                            const std::string nm="trail_weapon_"+std::string(sg>0?"right":"left")+"_"+std::to_string(static_cast<int>(d*100));
                            const TR r=trail_run(nm,sc,setup,st,1,2,2);sum_off+=r.off_wall;sum_tp+=r.tp;
                            check(r.on_wall<=2,"hands_"+nm+": blade px not in its colour "+std::to_string(r.on_wall)+" (want <= 2; knob off "+std::to_string(r.off_wall)+")");
                        }
                        for(const double sg:{1.,-1.}) for(const double dm:{.04,.12}) {   // measure only: 4 cm = 4 px is Crack's reach (both hands one surface); 12 cm = 12 px: cells > 7 from a trail seed (steps 1+2+4) take the thin blade's neighbouring WORLD at step 4 first (the lab's blade is 6 px thick; at headset size it is 40+)
                            const Box hnd{I9,{0,-.1,-.48},{.05,.06,.012},100.f,254};Box blade{I9,{0,-.1,-.50},{.30,.03,.012},60.f,253};blade.side=2;const std::vector<Box> sc{wall,hnd,blade};
                            const auto setup=[&](d2vr::SpacewarpV2Params& p) {p.hand_on={true,true};p.palm[0]=fp(hnd);p.palm[1]={-.28,-.1,-.50};p.hand[0].t={sg*dm,0,0};};
                            std::vector<Rg> st(sc.size());{auto pp=base(JX,JY);setup(pp);st[1]=pp.hand[0];}
                            {const TR r=trail_run("trail_weapon_"+std::string(sg>0?"right":"left")+"_"+std::to_string(static_cast<int>(dm*100))+"_measure",sc,setup,st,1,2,2);if(dm<.05) check(r.on_wall<=2,"hands_trail_weapon_"+std::string(sg>0?"right":"left")+"_4: blade px not in its colour "+std::to_string(r.on_wall)+" (want <= 2; knob off "+std::to_string(r.off_wall)+"; Crack no longer closes it with the occluder)");}
                        }
                        check(sum_off>=40 && sum_tp>0,"hands_trail_weapon: (control) knob off leaves "+std::to_string(sum_off)+" wall px (want >= 40), the trail filled "+std::to_string(sum_tp)+" cells (want > 0)");
                    }
                    for(const double sg:{1.,-1.}) {   // trail_weapon_across (Fable review S3, MEASURE ONLY): the hand crosses the blade ACROSS its axis (blade along y); the uncovered blade section's visible seeds lie far along the blade: expected not to fill
                        const Box hnd{I9,{0,-.1,-.48},{.05,.06,.012},100.f,254};Box blade{I9,{0,-.1,-.50},{.03,.30,.012},60.f,253};blade.side=2;const std::vector<Box> sc{wall,hnd,blade};
                        const auto setup=[&](d2vr::SpacewarpV2Params& p) {p.hand_on={true,true};p.palm[0]=fp(hnd);p.palm[1]={0,.18,-.488};p.hand[0].t={sg*.08,0,0};};
                        std::vector<Rg> st(sc.size());{auto pp=base(JX,JY);setup(pp);st[1]=pp.hand[0];}
                        (void)trail_run(std::string("trail_weapon_across_")+(sg>0?"right":"left")+"_8_measure",sc,setup,st,1,2,2);
                    }
                    {   // trail_under: the LOWER hand moves (8 cm), the upper one stays: the lower emerges from under it
                        const Box lower{I9,{-.01,-.1,-.50},{.14,.10,.012},60.f,254},upper{I9,{-.01,-.1,-.48},{.03,.05,.012},100.f,254};   // (the lower's far end lies more than a step past the upper: the hole is inside its old footprint, not on static world texels)
                        sum_off=0;for(const double d:{.08,.12}) {
                            const std::string nm="trail_under_"+std::to_string(static_cast<int>(d*100));
                            const TR r=pair_case(nm,lower,upper,{d,0,0},false);sum_off+=r.off_wall;
                            check(r.on_wall<=2,"hands_"+nm+": lower-hand px not in its colour "+std::to_string(r.on_wall)+" (want <= 2; knob off "+std::to_string(r.off_wall)+", printed)");
                        }
                    }
                    {   // trail_edge (halo): the other's right edge (x = 0) hides under the bar (hand 0, 253, 2 cm nearer, at 0.4 m); the bar moves right 4 / 8 cm. The other's colour past its footprint:
                        // <= lm + 2 px along the motion (lm = the step in px), <= 3 px per column across it
                        const Box other{I9,{-.10,-.1,-.40},{.10,.06,.012},60.f,254};Box bar{I9,{0,-.1,-.38},{.03,.08,.01},100.f,253};bar.side=1;
                        const std::vector<Box> sc{wall,other,bar};
                        for(const double d:{.04,.08}) {
                            const auto setup=[&](d2vr::SpacewarpV2Params& p) {p.hand_on={true,true};p.palm[0]=fp(bar);p.palm[1]=fp(other);p.hand[0].t={d,0,0};};
                            std::vector<Rg> st(sc.size());{auto pp=base(JX,JY);setup(pp);st[2]=pp.hand[0];}
                            const std::string nm="trail_edge_"+std::to_string(static_cast<int>(d*100));
                            const TR r=trail_run(nm,sc,setup,st,2,3,2);
                            auto still=r.q;still.hand[0]={};const auto fo=footprint(other,still),fb=footprint(bar,r.q);
                            std::size_t rowmax=0,colmax=0;std::vector<std::size_t> col(N,0);std::vector<char> rowin(N,0);   // rowin: the rows the other itself covers; the across-the-motion halo = its colour in the rows OUTSIDE them
                            for(int y=0;y<N;++y) for(int x=0;x<N;++x) if(fo[static_cast<std::size_t>(y*N+x)]) rowin[static_cast<std::size_t>(y)]=1;
                            for(int y=0;y<N;++y) {std::size_t row=0;for(int x=0;x<N;++x) {const std::size_t i=static_cast<std::size_t>(y*N+x);
                                if(std::abs(r.o_on[i][2]-60.f)<1e-3f && !near_in(fo,x,y,1,true) && !near_in(fb,x,y,1,true)) {++row;if(!near_in(fo,x,y,0,true) && !rowin[static_cast<std::size_t>(y)]) ++col[static_cast<std::size_t>(x)];}}rowmax=std::max(rowmax,row);}
                            for(const auto c:col) colmax=std::max(colmax,c);
                            const double lm=d/(.4*TPP);
                            std::printf("   (hands %s: the other's colour outside its footprint: %zu px per row (lm %.1f px), %zu px per column)\n",nm.c_str(),rowmax,lm,colmax);
                            check(static_cast<double>(rowmax)<=lm+2 && colmax<=3,"hands_"+nm+": halo "+std::to_string(rowmax)+" px along (want <= lm + 2 = "+fmt(lm+2)+"), "+std::to_string(colmax)+" per column (want <= 3)");
                        }
                    }
                    {   // trail_tip (the ceiling, MEASURE ONLY): a hand slides off the blade's tip, which lay under it: the blade is drawn up to lm + 2 px too long this frame
                        for(const double d:{.04,.08}) {
                            const Box hnd{I9,{0,-.1,-.48},{.06,.06,.012},100.f,254};Box blade{I9,{-.125,-.1,-.50},{.175,.03,.012},60.f,253};blade.side=2;
                            const std::vector<Box> sc{wall,hnd,blade};
                            const auto setup=[&](d2vr::SpacewarpV2Params& p) {p.hand_on={true,true};p.palm[0]=fp(hnd);p.palm[1]={-.28,-.1,-.50};p.hand[0].t={d,0,0};};
                            std::vector<Rg> st(sc.size());{auto pp=base(JX,JY);setup(pp);st[1]=pp.hand[0];}
                            const std::string nm="trail_tip_"+std::to_string(static_cast<int>(d*100));
                            const TR r=trail_run(nm,sc,setup,st,1,2,2);
                            auto still=r.q;still.hand[0]={};const auto fbl=footprint(blade,still);std::size_t beyond=0;
                            for(int y=0;y<N;++y) for(int x=0;x<N;++x) {const std::size_t i=static_cast<std::size_t>(y*N+x);beyond+=std::abs(r.o_on[i][2]-60.f)<1e-3f && !near_in(fbl,x,y,1,true);}
                            std::printf("   (hands %s [measure only]: blade px beyond the true tip %zu (step %.1f px, expected <= step + 2 per row over the blade's rows))\n",nm.c_str(),beyond,d/(.5*TPP));
                        }
                    }
                    {   // trail_bare: nothing in front of anything: the images are the knob-off images bit for bit, the trail fills no cell
                        const auto same=[&](const std::string& nm,const std::vector<Box>& sc,const auto& setup,const std::vector<Rg>& st) {
                            const TR r=trail_run(nm,sc,setup,st,0,99,2);
                            check(std::memcmp(r.o_on.data(),r.o_off.data(),r.o_on.size()*sizeof(Px))==0 && r.tp==0,"hands_"+nm+": trail on = off bit for bit, trail cells "+std::to_string(r.tp)+" (want 0)");
                        };
                        {   // one hand and its held blade sweeping over the wall (hand_on = {true, false})
                            const Box hnd{I9,{0,-.1,-.45},{.05,.06,.012},100.f,254};Box blade{I9,{.0,-.1,-.47},{.02,.20,.012},60.f,253};blade.side=1;const std::vector<Box> sc{wall,hnd,blade};
                            const auto setup=[&](d2vr::SpacewarpV2Params& p) {p.hand_on={true,false};p.palm[0]=fp(hnd);p.hand[0].t={.08,0,0};};
                            std::vector<Rg> st(sc.size());{auto pp=base(JX,JY);setup(pp);st[1]=pp.hand[0];st[2]=pp.hand[0];}same("trail_bare_one_hand",sc,setup,st);
                        }
                        {   // both drawn, 30 cm apart, the right one sweeping over the wall (with its blade), the left holds a blade too
                            const Box a{I9,{-.15,-.1,-.45},{.05,.06,.012},100.f,254},b{I9,{.15,-.1,-.45},{.05,.06,.012},60.f,254};Box ba{I9,{-.15,-.3,-.47},{.02,.12,.012},100.f,253},bb{I9,{.15,-.3,-.47},{.02,.12,.012},60.f,253};ba.side=1;bb.side=2;
                            const std::vector<Box> sc{wall,a,b,ba,bb};
                            const auto setup=[&](d2vr::SpacewarpV2Params& p) {p.hand_on={true,true};p.palm[0]=fp(a);p.palm[1]=fp(b);p.hand[1].t={.08,0,0};};
                            std::vector<Rg> st(sc.size());{auto pp=base(JX,JY);setup(pp);st[2]=pp.hand[1];st[4]=pp.hand[1];}same("trail_bare_apart",sc,setup,st);
                        }
                    }
                    for(int sk=0;sk<2;++sk) {   // trail_own: a hand moving with its OWN held bar and fingers over it (self_grip's scene), the other hand drawn far away: same side, no trail
                        Box palm{I9,{0,-.2,-.4},{.07,.05,.005},60.f,254},bar{I9,{0,-.17,-.375},{.02,.09,.02},80.f,253};bar.side=2;
                        std::vector<Box> sc{wall,palm,bar};for(int k=0;k<4;++k) sc.push_back(Box{I9,{(k-1.5)*.026,-.2,-.35},{.012,.03,.005},static_cast<float>(100+k),254});
                        const auto setup=[&](d2vr::SpacewarpV2Params& p) {p.hand_on={true,true};p.palm[0]={-.30,-.3,-.9};p.palm[1]={0,-.2,-.4};p.elbow_at[1]={0,-.45,-.35,1};p.hand[1].t={.06,0,0};
                            if(sk) {box_skel(p,1,{0,-.2,-.4},I9,.026,.05,.03);flags(p,true);p.self_occlusion=true;}};
                        std::vector<Rg> st(sc.size());{auto pp=base(JX,JY);setup(pp);for(std::size_t i=1;i<sc.size();++i) st[i]=pp.hand[1];}
                        const std::string nm=std::string("trail_own")+(sk?"_skeleton":"");
                        const TR r=trail_run(nm,sc,setup,st,0,99,2);
                        check(std::memcmp(r.o_on.data(),r.o_off.data(),r.o_on.size()*sizeof(Px))==0 && r.tp==0,"hands_"+nm+": a hand over its own held bar: trail on = off bit for bit, trail cells "+std::to_string(r.tp)+" (want 0)");
                    }
                }
            }
        }
        std::printf("%s: %llu passes\n",failures?"FAILED":"all passed",static_cast<unsigned long long>(pass.passes));
        return failures?1:0;
    } catch(const std::exception& e) {std::cerr<<"error: "<<e.what()<<"\n";return 2;}
}
