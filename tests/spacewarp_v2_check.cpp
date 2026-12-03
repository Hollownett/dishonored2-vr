// Lab check of src/spacewarp_v2.hpp on WARP and against its CPU reference. Synthetic scenes of boxes ray-cast analytically (a slanted wall
// with sky above it, a crate, a rig-masked hand, a mover with motion vectors); 96 x 96, FOV tangents +-1, reverse-Z with m10 0, m11 1.
// Depth, mask and motion are ray-cast at the JITTERED sample positions, colour at the texel centres (the upscaler's output). Colour = the
// hit's box-local x, y (metres) and the box id in B, so every output pixel says which surface point it shows: compared with the scene
// ray-cast from the target camera with every layer moved, the error is in pixels.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "../src/spacewarp_v2.hpp"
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

struct Box {M9 r;V3 t;V3 half;float id;unsigned char mask;V3 motion{};float motion_px{};bool glass{};unsigned char side{};};   // glass: drawn (colour), writes no depth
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
static Px shade(const std::vector<Box>& scene,const Hit& h,V3 d) {
    if(h.box<0) return {static_cast<float>(d[0]/-d[2]),static_cast<float>(d[1]/-d[2]),SKY_ID,1};
    return {static_cast<float>(h.local[0]),static_cast<float>(h.local[1]),scene[static_cast<std::size_t>(h.box)].id,1};
}

struct Source {d2vr::SpacewarpV2Cpu cpu;std::vector<int> box;};   // box: the box at each colour texel centre (-1 sky)
static Source render_source(const std::vector<Box>& scene,double jx,double jy) {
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
struct Truth {std::vector<Px> colour;std::vector<int> box;std::vector<double> s;std::vector<int> face;std::vector<V3> local;std::vector<char> seen;};
// the target image of the moved scene; seen: the surface point is visible in the source, away (2 px) from any edge there and here
static Truth render_truth(const std::vector<Box>& scene,const d2vr::SpacewarpV2Params& p,const Source& src) {
    const auto now=moved(scene,p);Cam cam;cam.m=p.m;cam.c=p.c;Truth t;const std::size_t n=N*N;
    t.colour.resize(n);t.box.resize(n);t.s.resize(n);t.face.resize(n);t.local.resize(n);t.seen.assign(n,0);
    for(int y=0;y<N;++y) for(int x=0;x<N;++x) {
        const std::size_t i=static_cast<std::size_t>(y*N+x);const V3 d=ray(cam,(x+.5)/N,(y+.5)/N);const Hit h=cast(now,cam.c,d);
        t.colour[i]=shade(now,h,d);t.box[i]=h.box;t.s[i]=h.s;t.face[i]=h.face;t.local[i]=h.local;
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
    const auto cs=srv(ct.Get()),ds=srv(dt.Get());ComPtr<ID3D11ShaderResourceView> ms,rs,gs,ss;
    if(!in.side.empty()) ss=srv(texture(DXGI_FORMAT_R8_UINT,in.side.data(),1,D3D11_BIND_SHADER_RESOURCE).Get());
    if(!in.glass.empty()) gs=srv(texture(DXGI_FORMAT_R32_FLOAT,in.glass.data(),4,D3D11_BIND_SHADER_RESOURCE).Get());
    if(!in.motion.empty()) ms=srv(texture(DXGI_FORMAT_R32G32B32A32_FLOAT,in.motion.data(),16,D3D11_BIND_SHADER_RESOURCE).Get());
    if(!in.rig.empty()) rs=srv(texture(DXGI_FORMAT_R8_UINT,in.rig.data(),1,D3D11_BIND_SHADER_RESOURCE).Get());
    require(pass.run(ctx,{cs.Get(),ds.Get(),ms.Get(),rs.Get(),N,N,gs.Get(),ss.Get()},p,rtv.Get(),N,N),"pass.run");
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
        const auto base=[](double jx,double jy) {d2vr::SpacewarpV2Params p{};p.source_tan=p.target_tan={-1,1,1,-1};p.m10=0;p.m11=1;p.jitter={jx,jy};return p;};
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
            check(nleg>20 && wleg<.1,"body: the thigh takes its own leg step (+ play space): max "+fmt(wleg)+" px over "+std::to_string(nleg)+" pixels");
            check(ntorso>20 && wtorso<.1,"body: the chest takes the torso step by height: max "+fmt(wtorso)+" px over "+std::to_string(ntorso)+" pixels");
            check(n>200 && w<.1 && tears==0 && mmin<=0 && mmax>=1,"body: torso/leg boundary without a seam: max "+fmt(w)+" px over all "+std::to_string(n)+" interior pixels (leg share "+fmt(mmin)+" .. "+fmt(mmax)+"), "+std::to_string(tears)+" tears");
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
            check(n1>12 && wt<.1,"body-carried item (251) in a stepping thigh's capsule: torso rule max "+fmt(wt)+" px over "+std::to_string(n1)+" pixels (the leg's step would be "+fmt(wl)+" px off)");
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
        std::printf("%s: %llu passes\n",failures?"FAILED":"all passed",static_cast<unsigned long long>(pass.passes));
        return failures?1:0;
    } catch(const std::exception& e) {std::cerr<<"error: "<<e.what()<<"\n";return 2;}
}
