#pragma once
// Step a of docs/research/PRESENTER-DESIGN.md: the depth-aware backward warp of a real frame onto a fresh head pose, at the
// frame's End. This is variant B of tests/late_warp_bench.cpp (two fixed-point iterations, one bilinear colour sample) as a
// small compute pass: source colour and depth with the rendered view-projection, target the fresh view-projection with the
// same fov and the frame's depth terms. Sky / far pixels (no depth) take the rotation-only mapping; a source uv outside the
// image clamps to its edge. Both eyes get one dispatch each into the runtime image the frame is about to submit.
//
// The constants use the depth convention the spacewarp passes read: R32_FLOAT reverse-Z, distance ahead = m11 / (depth + m10),
// so depth <= 1e-6 is the far plane / sky. The fov may be asymmetric per axis (OpenXR angles); the projection and its inverse
// use tan(left), tan(right), tan(up), tan(down).
#include <d3d11.h>
#include <openxr/openxr.h>
#include <wrl/client.h>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include "shader_cache.hpp"
#include "slot_schedule.hpp"

namespace d2vr {
class LateWarp {
    template<class T> using Ptr=Microsoft::WRL::ComPtr<T>;
public:
    // Per eye: the source and target view-projection (row-major, clip = mul(world, VP)), the source inverse, the rotation
    // only mapping new camera ray -> old camera ray (row-major 3x3) and the fov tangents. Built on the CPU from the views.
    struct Eye {
        float old_vp[4][4]{};
        float inv_old_vp[4][4]{};
        float new_vp[4][4]{};
        float old_from_new[3][4]{};
        float tan4[4]{};
    };
    // The public HLSL constant block. Every field row-major; 4x4 matrices are float[4][4].
    struct Constants {
        float old_vp[4][4];
        float inv_old_vp[4][4];
        float new_vp[4][4];
        float old_from_new[3][4];
        float tan4[4];
        float tex_size[4];
        std::uint32_t flags[4];
    };
    static_assert(sizeof(Constants)==288,"late warp constant layout");
    static_assert(sizeof(Constants)%16==0,"late warp constant alignment");

    // Reverse-Z projection from the depth terms and the (possibly asymmetric) fov, around `pose` (local space, -z forward).
    // false: a non-finite or degenerate pose / fov / depth term.
    static bool build_eye(const XrPosef& old_pose,const XrFovf& fov,double m10,double m11,const XrPosef& new_pose,Eye& out) noexcept {
        try {
            const double tan_l=std::tan(static_cast<double>(fov.angleLeft)),tan_r=std::tan(static_cast<double>(fov.angleRight));
            const double tan_u=std::tan(static_cast<double>(fov.angleUp)),tan_d=std::tan(static_cast<double>(fov.angleDown));
            const double rl=tan_r-tan_l,tu=tan_u-tan_d;
            if(!(rl>1e-6) || !(tu>1e-6) || !(m11>1e-9) || !std::isfinite(m10) || !std::isfinite(m11)) return false;
            double ro[3][3],rn[3][3];
            if(!basis_(old_pose,ro) || !basis_(new_pose,rn)) return false;
            const double po[3]{old_pose.position.x,old_pose.position.y,old_pose.position.z};
            const double pn[3]{new_pose.position.x,new_pose.position.y,new_pose.position.z};
            // view = world -> camera: rotation transpose, translation -R^T p
            double vo[4][4]{},vn[4][4]{};
            for(int i=0;i<3;++i) for(int j=0;j<3;++j) {vo[i][j]=ro[j][i];vn[i][j]=rn[j][i];}
            for(int i=0;i<3;++i) {vo[i][3]=-(vo[i][0]*po[0]+vo[i][1]*po[1]+vo[i][2]*po[2]);vn[i][3]=-(vn[i][0]*pn[0]+vn[i][1]*pn[1]+vn[i][2]*pn[2]);}
            vo[3][3]=vn[3][3]=1.0;
            // reverse-Z projection: z_ndc = m10 + m11 / ahead (ahead = -z_view), w_clip = -z_view
            double p[4][4]{};
            p[0][0]=2.0/rl;p[0][2]=(tan_r+tan_l)/rl;
            p[1][1]=2.0/tu;p[1][2]=(tan_u+tan_d)/tu;
            p[2][2]=m10;p[2][3]=m11;p[3][2]=-1.0;
            // its inverse: view from (ndc, depth, 1)
            double ip[4][4]{};
            ip[0][0]=.5*rl*m11;ip[0][3]=.5*(tan_r+tan_l)*m11;
            ip[1][1]=.5*tu*m11;ip[1][3]=.5*(tan_u+tan_d)*m11;
            ip[2][3]=-m11;ip[3][2]=1.0;ip[3][3]=m10;
            const auto mul=[](const double a[4][4],const double b[4][4],double o[4][4]) {
                for(int i=0;i<4;++i) for(int j=0;j<4;++j) {double s=0;for(int k=0;k<4;++k) s+=a[i][k]*b[k][j];o[i][j]=s;}};
            double ovp[4][4],nvp[4][4],ovo[4][4];
            mul(p,vo,ovp);mul(p,vn,nvp);
            // world = R v + p: the inverse view, then multiply by the inverse projection
            double inv_view[4][4]{};
            for(int i=0;i<3;++i) {for(int j=0;j<3;++j) inv_view[i][j]=ro[i][j];inv_view[i][3]=po[i];}
            inv_view[3][3]=1.0;
            mul(inv_view,ip,ovo);
            for(int i=0;i<4;++i) for(int j=0;j<4;++j) {
                out.old_vp[i][j]=static_cast<float>(ovp[i][j]);
                out.inv_old_vp[i][j]=static_cast<float>(ovo[i][j]);
                out.new_vp[i][j]=static_cast<float>(nvp[i][j]);
            }
            for(int i=0;i<3;++i) for(int j=0;j<3;++j) {double s=0;for(int k2=0;k2<3;++k2) s+=vo[i][k2]*rn[j][k2];out.old_from_new[i][j]=static_cast<float>(s);}
            out.tan4[0]=static_cast<float>(tan_l);out.tan4[1]=static_cast<float>(tan_r);
            out.tan4[2]=static_cast<float>(tan_u);out.tan4[3]=static_cast<float>(tan_d);
            for(int i=0;i<4;++i) for(int j=0;j<4;++j) if(!std::isfinite(out.old_vp[i][j]) || !std::isfinite(out.inv_old_vp[i][j]) || !std::isfinite(out.new_vp[i][j])) return false;
            return true;
        } catch(...) {return false;}
    }
    bool prepared() const noexcept {return static_cast<bool>(shader_);}
    // Why the last run() refused (a literal, for the status block).
    const char* error() const noexcept {return error_;}
    // The compute shader, sampler, constant buffer and timestamp queries, on the device that owns the destination image.
    bool prepare(ID3D11Device* device) noexcept {
        try {
            error_="no device";
            if(!device) return false;
            if(device_.Get()==device) return true;
            clear();
            Ptr<ID3DBlob> code,errors;
            error_="compile";
            if(FAILED(shader_cache::compile(shader_source(),"late_warp","main","cs_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,&code,&errors)) || !code) return false;
            error_="shader";if(FAILED(device->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&shader_))) return false;
            D3D11_SAMPLER_DESC sd{};
            sd.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;
            sd.AddressU=sd.AddressV=sd.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;
            sd.ComparisonFunc=D3D11_COMPARISON_NEVER;sd.MaxLOD=D3D11_FLOAT32_MAX;
            error_="sampler";if(FAILED(device->CreateSamplerState(&sd,&sampler_))) {clear();return false;}
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth=sizeof(Constants);bd.Usage=D3D11_USAGE_DYNAMIC;bd.BindFlags=D3D11_BIND_CONSTANT_BUFFER;bd.CPUAccessFlags=D3D11_CPU_ACCESS_WRITE;
            error_="constants";if(FAILED(device->CreateBuffer(&bd,nullptr,&constants_))) {clear();return false;}
            error_="queries";
            for(auto& q:queries_) {
                D3D11_QUERY_DESC d{D3D11_QUERY_TIMESTAMP_DISJOINT,0};
                if(FAILED(device->CreateQuery(&d,&q.disjoint))) {clear();return false;}
                D3D11_QUERY_DESC t{D3D11_QUERY_TIMESTAMP,0};
                if(FAILED(device->CreateQuery(&t,&q.start)) || FAILED(device->CreateQuery(&t,&q.end))) {clear();return false;}
            }
            error_="context";
            device_=device;device->GetImmediateContext(&context_);return context_!=nullptr;
        } catch(...) {clear();return false;}
    }
    // One eye: `colour` (the rendered image, on this device) and `depth` (R32_FLOAT) in, the fresh view in `eye`, into `dst`.
    // false: no supported destination (no UAV bind, an sRGB-only format), or a resource/view failed: the caller keeps the copy.
    bool run(ID3D11DeviceContext* ctx,ID3D11Texture2D* dst,ID3D11Texture2D* colour,ID3D11ShaderResourceView* depth_srv,const Eye& eye) noexcept {
        try {
            error_="missing resource";
            if(!ctx || !dst || !colour || !depth_srv) return false;
            Ptr<ID3D11Device> device;dst->GetDevice(&device);
            error_="prepare";if(!prepare(device.Get())) return false;
            D3D11_TEXTURE2D_DESC dd{};dst->GetDesc(&dd);
            error_="uav bind";if(!(dd.BindFlags&D3D11_BIND_UNORDERED_ACCESS) || !dd.Width || !dd.Height) return false;
            error_="uav format";const auto out_format=linear_(dd.Format);
            if(out_format==DXGI_FORMAT_UNKNOWN) return false;
            D3D11_TEXTURE2D_DESC cd{};colour->GetDesc(&cd);
            error_="colour format";const auto colour_format=linear_(cd.Format);
            if(colour_format==DXGI_FORMAT_UNKNOWN) return false;
            Ptr<ID3D11ShaderResourceView> colour_srv;
            error_="colour view";
            {D3D11_SHADER_RESOURCE_VIEW_DESC sd{};sd.Format=colour_format;sd.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;sd.Texture2D.MipLevels=1;
             if(FAILED(device->CreateShaderResourceView(colour,&sd,&colour_srv))) return false;}
            Ptr<ID3D11UnorderedAccessView> dst_uav;
            error_="uav view";
            {D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};ud.Format=out_format;ud.ViewDimension=D3D11_UAV_DIMENSION_TEXTURE2D;ud.Texture2D.MipSlice=0;
             if(FAILED(device->CreateUnorderedAccessView(dst,&ud,&dst_uav))) return false;}
            error_="constants";if(!upload_(ctx,eye,dd.Width,dd.Height)) return false;
            begin_(ctx);
            ID3D11Buffer* cb=constants_.Get();
            ctx->CSSetConstantBuffers(0,1,&cb);
            ID3D11ShaderResourceView* srvs[2]{colour_srv.Get(),depth_srv};
            ctx->CSSetShaderResources(0,2,srvs);
            ID3D11UnorderedAccessView* uav=dst_uav.Get();
            ctx->CSSetUnorderedAccessViews(0,1,&uav,nullptr);
            ctx->CSSetShader(shader_.Get(),nullptr,0);
            ID3D11SamplerState* sampler=sampler_.Get();
            ctx->CSSetSamplers(0,1,&sampler);
            const UINT gx=(dd.Width+7)/8,gy=(dd.Height+7)/8;
            ctx->Dispatch(gx,gy,1);
            ID3D11UnorderedAccessView* none[1]{nullptr};
            ctx->CSSetUnorderedAccessViews(0,1,none,nullptr);
            ID3D11ShaderResourceView* no_srvs[2]{nullptr,nullptr};
            ctx->CSSetShaderResources(0,2,no_srvs);
            end_(ctx);
            error_="ok";
            return true;
        } catch(...) {return false;}
    }
    double p50_ms() const noexcept {return static_cast<double>(gpu_us_.pct(50))/1000.0;}
    double p90_ms() const noexcept {return static_cast<double>(gpu_us_.pct(90))/1000.0;}
    void poll(ID3D11DeviceContext* ctx) noexcept {poll_(ctx);}
    std::uint64_t samples() const noexcept {return gpu_us_.size();}
private:
    struct Query {Ptr<ID3D11Query> disjoint,start,end;bool pending{},recording{};};
    template<class T> using Ptr2=Microsoft::WRL::ComPtr<T>;
    static bool basis_(const XrPosef& pose,double r[3][3]) noexcept {
        double x=pose.orientation.x,y=pose.orientation.y,z=pose.orientation.z,w=pose.orientation.w;
        const double n=std::sqrt(x*x+y*y+z*z+w*w);if(!(n>1e-9) || !std::isfinite(n)) return false;
        x/=n;y/=n;z/=n;w/=n;
        r[0][0]=1-2*(y*y+z*z);r[0][1]=2*(x*y-z*w);r[0][2]=2*(x*z+y*w);
        r[1][0]=2*(x*y+z*w);r[1][1]=1-2*(x*x+z*z);r[1][2]=2*(y*z-x*w);
        r[2][0]=2*(x*z-y*w);r[2][1]=2*(y*z+x*w);r[2][2]=1-2*(x*x+y*y);
        for(int i=0;i<3;++i) for(int j=0;j<3;++j) if(!std::isfinite(r[i][j])) return false;
        return std::isfinite(pose.position.x) && std::isfinite(pose.position.y) && std::isfinite(pose.position.z);
    }
    // A destination format a UAV may view in linear light; sRGB-only images have none (fallback: the plain copy).
    static DXGI_FORMAT linear_(DXGI_FORMAT f) noexcept {
        switch(f) {
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:case DXGI_FORMAT_R8G8B8A8_UNORM:return DXGI_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:case DXGI_FORMAT_B8G8R8A8_UNORM:return DXGI_FORMAT_B8G8R8A8_UNORM;
        default:return DXGI_FORMAT_UNKNOWN;
        }
    }
    bool upload_(ID3D11DeviceContext* ctx,const Eye& eye,UINT w,UINT h) noexcept {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if(FAILED(ctx->Map(constants_.Get(),0,D3D11_MAP_WRITE_DISCARD,0,&mapped)) || !mapped.pData) return false;
        Constants c{};
        std::memcpy(c.old_vp,eye.old_vp,sizeof c.old_vp);
        std::memcpy(c.inv_old_vp,eye.inv_old_vp,sizeof c.inv_old_vp);
        std::memcpy(c.new_vp,eye.new_vp,sizeof c.new_vp);
        std::memcpy(c.old_from_new,eye.old_from_new,sizeof c.old_from_new);
        std::memcpy(c.tan4,eye.tan4,sizeof c.tan4);
        c.tex_size[0]=static_cast<float>(w);c.tex_size[1]=static_cast<float>(h);
        c.tex_size[2]=1.f/static_cast<float>(w);c.tex_size[3]=1.f/static_cast<float>(h);
        c.flags[0]=1u;
        std::memcpy(mapped.pData,&c,sizeof c);
        ctx->Unmap(constants_.Get(),0);
        return true;
    }
    void begin_(ID3D11DeviceContext* ctx) noexcept {
        poll_(ctx);
        for(auto& q:queries_) if(!q.pending && !q.recording) {q.recording=true;ctx->Begin(q.disjoint.Get());ctx->End(q.start.Get());return;}
    }
    void end_(ID3D11DeviceContext* ctx) noexcept {
        for(auto& q:queries_) if(q.recording) {ctx->End(q.end.Get());ctx->End(q.disjoint.Get());q.recording=false;q.pending=true;return;}
    }
    void poll_(ID3D11DeviceContext* ctx) noexcept {
        if(context_.Get()!=ctx) return;
        for(auto& q:queries_) if(q.pending) {
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT clock{};
            const HRESULT h=ctx->GetData(q.disjoint.Get(),&clock,sizeof clock,D3D11_ASYNC_GETDATA_DONOTFLUSH);
            if(FAILED(h)) {q.pending=false;continue;}
            if(h!=S_OK) continue;
            if(clock.Disjoint || !clock.Frequency) {q.pending=false;++disjoint_;continue;}
            UINT64 a{},b{};
            if(ctx->GetData(q.start.Get(),&a,sizeof a,D3D11_ASYNC_GETDATA_DONOTFLUSH)!=S_OK ||
               ctx->GetData(q.end.Get(),&b,sizeof b,D3D11_ASYNC_GETDATA_DONOTFLUSH)!=S_OK) continue;
            q.pending=false;
            if(b>=a) gpu_us_.add(static_cast<std::int64_t>((b-a)*1000000ull/clock.Frequency));
        }
    }
    void clear() noexcept {
        for(auto& q:queries_) {if(q.recording && context_) {context_->End(q.end.Get());context_->End(q.disjoint.Get());}q={};}
        context_.Reset();device_.Reset();constants_.Reset();sampler_.Reset();shader_.Reset();
    }
    static const std::string& shader_source() noexcept {
        static const std::string source=R"HLSL(
cbuffer Warp : register(b0) {
    float4 oldVP[4];
    float4 invOldVP[4];
    float4 newVP[4];
    float4 oldFromNew[3];
    float4 tan4;      /* left, right, up, down (positive tangents) */
    float4 texSize;   /* w, h, 1/w, 1/h */
    uint4 flags;      /* x: 1 = depth aware */
};
Texture2D<float4> colourTex : register(t0);
Texture2D<float> depthTex : register(t1);
SamplerState linearClamp : register(s0);
RWTexture2D<float4> outTex : register(u0);
float3 RayNew(float2 uv) {
    const float2 ndc=float2(uv.x*2.0-1.0,1.0-uv.y*2.0);
    return float3(ndc.x*(ndc.x<0.0?tan4.x:tan4.y),ndc.y*(ndc.y<0.0?tan4.w:tan4.z),-1.0);
}
float2 UvFromRay(float3 o) {
    const float2 a=o.xy/(-o.z);
    const float x=a.x/(a.x<0.0?tan4.x:tan4.y);
    const float y=a.y/(a.y<0.0?tan4.w:tan4.z);
    return float2(0.5+x*0.5,0.5-y*0.5);
}
float2 RotationUv(float2 uv) {
    const float3 d=RayNew(uv);
    const float3 o=float3(dot(oldFromNew[0].xyz,d),dot(oldFromNew[1].xyz,d),dot(oldFromNew[2].xyz,d));
    return UvFromRay(o);
}
float3 WorldFromOld(float2 uv,float depth) {
    const float2 ndc=float2(uv.x*2.0-1.0,1.0-uv.y*2.0);
    const float4 clip=float4(ndc,depth,1.0);
    const float4 w=float4(dot(invOldVP[0],clip),dot(invOldVP[1],clip),dot(invOldVP[2],clip),dot(invOldVP[3],clip));
    return w.xyz/w.w;
}
float2 ProjectNew(float3 world) {
    const float4 p=float4(world,1.0);
    const float4 clip=float4(dot(newVP[0],p),dot(newVP[1],p),dot(newVP[2],p),dot(newVP[3],p));
    const float2 ndc=clip.xy/clip.w;
    return float2(ndc.x*0.5+0.5,0.5-ndc.y*0.5);
}
[numthreads(8,8,1)] void main(uint3 id : SV_DispatchThreadID) {
    if (id.x>=(uint)texSize.x || id.y>=(uint)texSize.y) return;
    const float2 uv=(float2(id.xy)+0.5)*texSize.zw;
    float2 src=RotationUv(uv);
    if (flags.x!=0u) {
        [unroll] for (int i=0;i<2;++i) {
            const float d=depthTex.SampleLevel(linearClamp,src,0.0);
            if (d<=1e-6) break;   /* far plane / sky: rotation only */
            const float3 world=WorldFromOld(src,d);
            const float2 projected=ProjectNew(world);
            src+=uv-projected;
            src=clamp(src,float2(0.0,0.0),float2(1.0,1.0));
        }
    }
    outTex[id.xy]=colourTex.SampleLevel(linearClamp,src,0.0);
}
)HLSL";
        return source;
    }
    Ptr<ID3D11Device> device_;Ptr<ID3D11DeviceContext> context_;
    Ptr<ID3D11ComputeShader> shader_;Ptr<ID3D11SamplerState> sampler_;Ptr<ID3D11Buffer> constants_;
    const char* error_="?";
    std::array<Query,4> queries_{};std::uint64_t disjoint_{};
    slot_schedule::Ring<64> gpu_us_{};
};
} /* namespace d2vr */
