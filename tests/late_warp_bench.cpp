/* Step 0 bench for docs/research/PRESENTER-DESIGN.md: the cheap late warp's GPU cost for both eyes at 2268 x 2432 per eye,
   on the real adapter (the one with the most dedicated memory, not WARP). One dispatch per eye, 8 x 8 threads, R8G8B8A8 colour
   and R32F depth in, an R8G8B8A8 UAV of the same size out. Variant A is rotation only; variant B adds two fixed-point depth
   iterations. Both are timed for both eyes together with D3D11 timestamps: 200 runs after 20 warm-up runs. The source colour is
   deterministic noise and the source depth a plausible 0.45-6.1 m ramp with one near box; content does not matter for cost.
   Build like tests/swcost_v1603.cpp, but this file is standalone (the mod objects are not needed):
     build\build-only.cmd late_warp_bench */
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <tlhelp32.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
#pragma comment(lib,"d3d11.lib")
#pragma comment(lib,"d3dcompiler.lib")
#pragma comment(lib,"dxgi.lib")
using Microsoft::WRL::ComPtr;
namespace {
constexpr unsigned kWidth=2268;
constexpr unsigned kHeight=2432;
constexpr unsigned kThreads=8;
constexpr int kWarmup=20;
constexpr int kRuns=200;
constexpr double kPi=3.14159265358979323846;
bool game_running() {
    const HANDLE h=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0);if(h==INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W e{};e.dwSize=sizeof e;bool found=false;
    for(BOOL ok=Process32FirstW(h,&e);ok;ok=Process32NextW(h,&e)) if(_wcsicmp(e.szExeFile,L"Dishonored2.exe")==0) {found=true;break;}
    CloseHandle(h);return found;
}
const char* kShader=R"HLSL(
cbuffer Warp : register(b0) {
    float4 oldVP[4];       /* rows: clip = mul(world, oldVP) */
    float4 invOldVP[4];    /* rows: world = mul(clip, invOldVP) */
    float4 newVP[4];       /* rows: clip = mul(world, newVP) */
    float4 oldFromNew[3];  /* rows: new-view camera ray -> old camera ray */
    float4 tanHalf;        /* x, y */
    float4 texSize;        /* w, h, 1/w, 1/h */
    uint4 flags;           /* x: 1 = depth-aware */
};
Texture2D<float4> colourTex : register(t0);
Texture2D<float> depthTex : register(t1);
SamplerState linearClamp : register(s0);
RWTexture2D<float4> outTex : register(u0);
float3 RayNew(float2 uv) {
    const float2 ndc=float2(uv.x*2.0-1.0,1.0-uv.y*2.0);
    return float3(ndc.x*tanHalf.x,ndc.y*tanHalf.y,-1.0);
}
float2 RotationUv(float2 uv) {
    const float3 d=RayNew(uv);
    const float3 o=float3(dot(oldFromNew[0].xyz,d),dot(oldFromNew[1].xyz,d),dot(oldFromNew[2].xyz,d));
    const float2 a=o.xy/(-o.z);
    return float2(a.x/tanHalf.x*0.5+0.5,0.5-a.y/tanHalf.y*0.5);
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
            const float3 world=WorldFromOld(src,d);
            const float2 projected=ProjectNew(world);
            src+=uv-projected;
            src=clamp(src,float2(0.0,0.0),float2(1.0,1.0));
        }
    }
    outTex[id.xy]=colourTex.SampleLevel(linearClamp,src,0.0);
}
)HLSL";
struct Mat4 {double m[16]{};};
Mat4 identity_matrix() {
    Mat4 r;
    r.m[0]=r.m[5]=r.m[10]=r.m[15]=1.0;
    return r;
}
Mat4 multiply(const Mat4& a,const Mat4& b) {
    Mat4 r;
    for(int i=0;i<4;++i) for(int j=0;j<4;++j) {
        double s=0.0;
        for(int k=0;k<4;++k) s+=a.m[i*4+k]*b.m[k*4+j];
        r.m[i*4+j]=s;
    }
    return r;
}
Mat4 rotation_camera_to_world(double yaw,double pitch) {
    const double cy=std::cos(yaw),sy=std::sin(yaw),cx=std::cos(pitch),sx=std::sin(pitch);
    Mat4 r;
    r.m[0]=cy;r.m[1]=sy*sx;r.m[2]=sy*cx;
    r.m[4]=0.0;r.m[5]=cx;r.m[6]=-sx;
    r.m[8]=-sy;r.m[9]=cy*sx;r.m[10]=cy*cx;
    r.m[15]=1.0;
    return r;
}
Mat4 view_matrix(double yaw,double pitch,const double position[3]) {
    const Mat4 r=rotation_camera_to_world(yaw,pitch);
    Mat4 v=identity_matrix();
    for(int i=0;i<3;++i) for(int j=0;j<3;++j) v.m[i*4+j]=r.m[j*4+i];
    for(int i=0;i<3;++i) {
        double t=0.0;
        for(int j=0;j<3;++j) t+=r.m[j*4+i]*position[j];
        v.m[i*4+3]=-t;
    }
    return v;
}
Mat4 inverse_view(double yaw,double pitch,const double position[3]) {
    const Mat4 r=rotation_camera_to_world(yaw,pitch);
    Mat4 v=identity_matrix();
    for(int i=0;i<3;++i) for(int j=0;j<3;++j) v.m[i*4+j]=r.m[i*4+j];
    for(int i=0;i<3;++i) v.m[i*4+3]=position[i];
    return v;
}
Mat4 projection(double tan_x,double tan_y,double near_z,double far_z) {
    Mat4 p;
    p.m[0]=1.0/tan_x;
    p.m[5]=1.0/tan_y;
    p.m[10]=far_z/(near_z-far_z);
    p.m[11]=near_z*far_z/(near_z-far_z);
    p.m[14]=-1.0;
    return p;
}
Mat4 inverse_projection(double tan_x,double tan_y,double near_z,double far_z) {
    const double a=far_z/(near_z-far_z),b=near_z*far_z/(near_z-far_z);
    Mat4 p;
    p.m[0]=tan_x;
    p.m[5]=tan_y;
    p.m[11]=-1.0;
    p.m[14]=1.0/b;
    p.m[15]=a/b;
    return p;
}
Mat4 relative_rotation(const Mat4& old_view,const Mat4& new_view) {
    Mat4 r;
    for(int i=0;i<3;++i) for(int j=0;j<3;++j) {
        double s=0.0;
        for(int k=0;k<3;++k) s+=old_view.m[i*4+k]*new_view.m[j*4+k];
        r.m[i*4+j]=s;
    }
    r.m[15]=1.0;
    return r;
}
struct Pose {std::array<double,3> position{};double yaw{};double pitch{};};
struct alignas(16) WarpConstants {
    float old_vp[4][4];
    float inv_old_vp[4][4];
    float new_vp[4][4];
    float old_from_new[3][4];
    float tan_half[4];
    float tex_size[4];
    std::uint32_t flags[4];
};
static_assert(sizeof(WarpConstants)==288,"constant buffer layout");
static_assert(sizeof(WarpConstants)%16==0,"constant buffer alignment");
struct Stats {double p50{};double p90{};double p99{};std::size_t n{};};
double percentile(const std::vector<double>& sorted,double p) {
    if(sorted.empty()) return 0.0;
    const std::size_t index=std::min(sorted.size()-1,static_cast<std::size_t>(p*static_cast<double>(sorted.size())));
    return sorted[index];
}
struct Eye {
    ComPtr<ID3D11Texture2D> colour;
    ComPtr<ID3D11Texture2D> depth;
    ComPtr<ID3D11Texture2D> out;
    ComPtr<ID3D11ShaderResourceView> colour_srv;
    ComPtr<ID3D11ShaderResourceView> depth_srv;
    ComPtr<ID3D11UnorderedAccessView> out_uav;
    ComPtr<ID3D11Buffer> constants;
};
}
int main() {
    if(game_running()) {std::puts("Dishonored2.exe is running: bench stopped");return 2;}
    ComPtr<IDXGIFactory1> factory;if(FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {std::puts("no DXGI factory");return 1;}
    ComPtr<IDXGIAdapter1> adapter;SIZE_T best_memory=0;DXGI_ADAPTER_DESC1 best_desc{};
    for(UINT i=0;;++i) {
        ComPtr<IDXGIAdapter1> candidate;if(factory->EnumAdapters1(i,&candidate)==DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC1 desc{};candidate->GetDesc1(&desc);if(desc.Flags&DXGI_ADAPTER_FLAG_SOFTWARE) continue;
        if(desc.DedicatedVideoMemory>best_memory) {best_memory=desc.DedicatedVideoMemory;adapter=candidate;best_desc=desc;}
    }
    if(!adapter) {std::puts("no hardware adapter");return 1;}
    std::wprintf(L"adapter: %ls (%llu MB), late warp bench, %u x %u per eye\n",best_desc.Description,
                 static_cast<unsigned long long>(best_memory>>20),kWidth,kHeight);
    ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> context;
    if(FAILED(D3D11CreateDevice(adapter.Get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context))) {
        std::puts("no device");return 1;
    }
    ComPtr<ID3DBlob> code,errors;
    const HRESULT compile_hr=D3DCompile(kShader,std::strlen(kShader),"late_warp.hlsl",nullptr,nullptr,"main","cs_5_0",
                                        D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&errors);
    if(FAILED(compile_hr)) {
        std::printf("shader compile failed (0x%08lx): %s\n",static_cast<unsigned long>(compile_hr),
                    errors?static_cast<const char*>(errors->GetBufferPointer()):"");
        return 1;
    }
    ComPtr<ID3D11ComputeShader> shader;
    if(FAILED(device->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&shader))) {
        std::puts("compute shader creation failed");return 1;
    }
    ComPtr<ID3D11SamplerState> sampler;
    D3D11_SAMPLER_DESC sampler_desc{};
    sampler_desc.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler_desc.AddressU=sampler_desc.AddressV=sampler_desc.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler_desc.ComparisonFunc=D3D11_COMPARISON_NEVER;
    sampler_desc.MaxLOD=D3D11_FLOAT32_MAX;
    if(FAILED(device->CreateSamplerState(&sampler_desc,&sampler))) {std::puts("sampler creation failed");return 1;}
    const auto make_texture=[&](DXGI_FORMAT format,const void* data,unsigned bytes_per_pixel,UINT bind) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width=kWidth;desc.Height=kHeight;desc.MipLevels=1;desc.ArraySize=1;desc.Format=format;desc.SampleDesc.Count=1;desc.BindFlags=bind;
        D3D11_SUBRESOURCE_DATA initial{};
        initial.pSysMem=data;initial.SysMemPitch=kWidth*bytes_per_pixel;
        ComPtr<ID3D11Texture2D> texture;
        device->CreateTexture2D(&desc,data?&initial:nullptr,&texture);
        return texture;
    };
    const auto make_srv=[&](ID3D11Texture2D* texture,DXGI_FORMAT format) {
        D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
        desc.Format=format;desc.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;desc.Texture2D.MipLevels=1;
        ComPtr<ID3D11ShaderResourceView> view;
        device->CreateShaderResourceView(texture,&desc,&view);
        return view;
    };
    const auto make_uav=[&](ID3D11Texture2D* texture,DXGI_FORMAT format) {
        D3D11_UNORDERED_ACCESS_VIEW_DESC desc{};
        desc.Format=format;desc.ViewDimension=D3D11_UAV_DIMENSION_TEXTURE2D;desc.Texture2D.MipSlice=0;
        ComPtr<ID3D11UnorderedAccessView> view;
        device->CreateUnorderedAccessView(texture,&desc,&view);
        return view;
    };
    const auto make_constant_buffer=[&]() {
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth=sizeof(WarpConstants);desc.Usage=D3D11_USAGE_DYNAMIC;desc.BindFlags=D3D11_BIND_CONSTANT_BUFFER;desc.CPUAccessFlags=D3D11_CPU_ACCESS_WRITE;
        ComPtr<ID3D11Buffer> buffer;
        device->CreateBuffer(&desc,nullptr,&buffer);
        return buffer;
    };
    const double tan_y=1.0;
    const double tan_x=tan_y*static_cast<double>(kWidth)/static_cast<double>(kHeight);
    const double near_z=0.05;
    const double far_z=100.0;
    const Mat4 proj=projection(tan_x,tan_y,near_z,far_z);
    const Mat4 inv_proj=inverse_projection(tan_x,tan_y,near_z,far_z);
    Pose old_pose[2];
    for(unsigned eye=0;eye<2;++eye) {
        old_pose[eye].position[0]=eye==0?-0.032:0.032;
        old_pose[eye].position[1]=1.65;
        old_pose[eye].position[2]=0.0;
        old_pose[eye].yaw=0.0;
        old_pose[eye].pitch=0.0;
    }
    Pose new_pose[2];
    for(unsigned eye=0;eye<2;++eye) {
        new_pose[eye]=old_pose[eye];
        new_pose[eye].position[0]+=0.028;
        new_pose[eye].position[1]+=0.012;
        new_pose[eye].position[2]+=0.018;
        new_pose[eye].yaw+=0.35*kPi/180.0;
        new_pose[eye].pitch-=0.18*kPi/180.0;
    }
    std::array<std::vector<unsigned char>,2> colour_data;
    std::array<std::vector<float>,2> depth_data;
    std::array<Mat4,2> old_vp,new_vp,inv_old_vp,rel_rot;
    for(unsigned eye=0;eye<2;++eye) {
        colour_data[eye].assign(static_cast<std::size_t>(kWidth)*kHeight*4,0);
        depth_data[eye].assign(static_cast<std::size_t>(kWidth)*kHeight,0.0f);
        const Mat4 old_view=view_matrix(old_pose[eye].yaw,old_pose[eye].pitch,old_pose[eye].position.data());
        const Mat4 new_view=view_matrix(new_pose[eye].yaw,new_pose[eye].pitch,new_pose[eye].position.data());
        old_vp[eye]=multiply(proj,old_view);
        new_vp[eye]=multiply(proj,new_view);
        inv_old_vp[eye]=multiply(inverse_view(old_pose[eye].yaw,old_pose[eye].pitch,old_pose[eye].position.data()),inv_proj);
        rel_rot[eye]=relative_rotation(old_view,new_view);
        const Mat4 R=rotation_camera_to_world(old_pose[eye].yaw,old_pose[eye].pitch);
        for(unsigned y=0;y<kHeight;++y) for(unsigned x=0;x<kWidth;++x) {
            const std::size_t i=static_cast<std::size_t>(y)*kWidth+x;
            const double nx=2.0*(static_cast<double>(x)+0.5)/static_cast<double>(kWidth)-1.0;
            const double ny=1.0-2.0*(static_cast<double>(y)+0.5)/static_cast<double>(kHeight);
            double distance=0.6+5.5*(0.55*static_cast<double>(x)/static_cast<double>(kWidth)+0.45*static_cast<double>(y)/static_cast<double>(kHeight));
            const bool near_box=x>=kWidth*12u/100u && x<kWidth*34u/100u && y>=kHeight*55u/100u && y<kHeight*85u/100u;
            if(near_box) distance=0.45;
            const double cx=nx*tan_x*distance,cy=ny*tan_y*distance,cz=-distance;
            const double wx=R.m[0]*cx+R.m[1]*cy+R.m[2]*cz+old_pose[eye].position[0];
            const double wy=R.m[4]*cx+R.m[5]*cy+R.m[6]*cz+old_pose[eye].position[1];
            const double wz=R.m[8]*cx+R.m[9]*cy+R.m[10]*cz+old_pose[eye].position[2];
            const double clip_z=old_vp[eye].m[8]*wx+old_vp[eye].m[9]*wy+old_vp[eye].m[10]*wz+old_vp[eye].m[11];
            const double clip_w=old_vp[eye].m[12]*wx+old_vp[eye].m[13]*wy+old_vp[eye].m[14]*wz+old_vp[eye].m[15];
            depth_data[eye][i]=static_cast<float>(std::clamp(clip_z/clip_w,0.0,1.0));
            for(unsigned c=0;c<3;++c) {
                std::uint32_t h=x*374761393u+y*668265263u+c*3266489917u+eye*2246822519u;
                h^=h>>13;h*=1274126177u;h^=h>>16;
                colour_data[eye][i*4+c]=static_cast<unsigned char>(h&255u);
            }
            colour_data[eye][i*4+3]=255u;
        }
    }
    std::array<Eye,2> eyes;
    for(unsigned eye=0;eye<2;++eye) {
        eyes[eye].colour=make_texture(DXGI_FORMAT_R8G8B8A8_TYPELESS,colour_data[eye].data(),4,D3D11_BIND_SHADER_RESOURCE);
        eyes[eye].depth=make_texture(DXGI_FORMAT_R32_FLOAT,depth_data[eye].data(),4,D3D11_BIND_SHADER_RESOURCE);
        eyes[eye].out=make_texture(DXGI_FORMAT_R8G8B8A8_UNORM,nullptr,4,D3D11_BIND_UNORDERED_ACCESS);
        if(eyes[eye].colour) eyes[eye].colour_srv=make_srv(eyes[eye].colour.Get(),DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
        if(eyes[eye].depth) eyes[eye].depth_srv=make_srv(eyes[eye].depth.Get(),DXGI_FORMAT_R32_FLOAT);
        if(eyes[eye].out) eyes[eye].out_uav=make_uav(eyes[eye].out.Get(),DXGI_FORMAT_R8G8B8A8_UNORM);
        eyes[eye].constants=make_constant_buffer();
        if(!eyes[eye].colour || !eyes[eye].depth || !eyes[eye].out || !eyes[eye].colour_srv || !eyes[eye].depth_srv ||
           !eyes[eye].out_uav || !eyes[eye].constants) {
            std::printf("resource creation failed for eye %u\n",eye);return 1;
        }
    }
    const auto upload=[&](unsigned eye,bool depth_aware) {
        WarpConstants constants{};
        for(int r=0;r<4;++r) for(int c=0;c<4;++c) {
            constants.old_vp[r][c]=static_cast<float>(old_vp[eye].m[c*4+r]);
            constants.inv_old_vp[r][c]=static_cast<float>(inv_old_vp[eye].m[c*4+r]);
            constants.new_vp[r][c]=static_cast<float>(new_vp[eye].m[c*4+r]);
        }
        for(int r=0;r<3;++r) for(int c=0;c<3;++c) constants.old_from_new[r][c]=static_cast<float>(rel_rot[eye].m[c*4+r]);
        constants.tan_half[0]=static_cast<float>(tan_x);
        constants.tan_half[1]=static_cast<float>(tan_y);
        constants.tex_size[0]=static_cast<float>(kWidth);
        constants.tex_size[1]=static_cast<float>(kHeight);
        constants.tex_size[2]=1.0f/static_cast<float>(kWidth);
        constants.tex_size[3]=1.0f/static_cast<float>(kHeight);
        constants.flags[0]=depth_aware?1u:0u;
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if(FAILED(context->Map(eyes[eye].constants.Get(),0,D3D11_MAP_WRITE_DISCARD,0,&mapped))) return false;
        std::memcpy(mapped.pData,&constants,sizeof constants);
        context->Unmap(eyes[eye].constants.Get(),0);
        return true;
    };
    for(unsigned eye=0;eye<2;++eye) if(!upload(eye,false)) {std::puts("constant buffer map failed");return 1;}
    context->CSSetShader(shader.Get(),nullptr,0);
    ID3D11SamplerState* sampler_ptr=sampler.Get();
    context->CSSetSamplers(0,1,&sampler_ptr);
    const UINT groups_x=(kWidth+kThreads-1)/kThreads;
    const UINT groups_y=(kHeight+kThreads-1)/kThreads;
    const auto measure=[&]() {
        D3D11_QUERY_DESC disjoint_desc{D3D11_QUERY_TIMESTAMP_DISJOINT,0};
        D3D11_QUERY_DESC timestamp_desc{D3D11_QUERY_TIMESTAMP,0};
        ComPtr<ID3D11Query> disjoint,start,end;
        device->CreateQuery(&disjoint_desc,&disjoint);
        device->CreateQuery(&timestamp_desc,&start);
        device->CreateQuery(&timestamp_desc,&end);
        std::vector<double> samples;
        samples.reserve(kRuns);
        for(int i=0;i<kWarmup+kRuns;++i) {
            context->Begin(disjoint.Get());
            context->End(start.Get());
            for(unsigned eye=0;eye<2;++eye) {
                ID3D11Buffer* cb=eyes[eye].constants.Get();
                context->CSSetConstantBuffers(0,1,&cb);
                ID3D11ShaderResourceView* srvs[2]={eyes[eye].colour_srv.Get(),eyes[eye].depth_srv.Get()};
                context->CSSetShaderResources(0,2,srvs);
                ID3D11UnorderedAccessView* uav=eyes[eye].out_uav.Get();
                context->CSSetUnorderedAccessViews(0,1,&uav,nullptr);
                context->Dispatch(groups_x,groups_y,1);
            }
            context->End(end.Get());
            context->End(disjoint.Get());
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT data{};
            UINT64 t0=0,t1=0;
            while(context->GetData(disjoint.Get(),&data,sizeof data,0)!=S_OK) {}
            while(context->GetData(start.Get(),&t0,sizeof t0,0)!=S_OK) {}
            while(context->GetData(end.Get(),&t1,sizeof t1,0)!=S_OK) {}
            if(i>=kWarmup && !data.Disjoint && data.Frequency!=0 && t1>=t0) {
                samples.push_back(static_cast<double>(t1-t0)*1000.0/static_cast<double>(data.Frequency));
            }
        }
        std::sort(samples.begin(),samples.end());
        Stats stats;
        stats.p50=percentile(samples,0.50);
        stats.p90=percentile(samples,0.90);
        stats.p99=percentile(samples,0.99);
        stats.n=samples.size();
        return stats;
    };
    const auto unbind=[&]() {
        ID3D11UnorderedAccessView* null_uav[1]={nullptr};
        context->CSSetUnorderedAccessViews(0,1,null_uav,nullptr);
        ID3D11ShaderResourceView* null_srvs[2]={nullptr,nullptr};
        context->CSSetShaderResources(0,2,null_srvs);
    };
    const auto checksum=[&](ID3D11Texture2D* texture) {
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        desc.Usage=D3D11_USAGE_STAGING;desc.BindFlags=0;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;desc.MiscFlags=0;
        ComPtr<ID3D11Texture2D> staging;
        if(FAILED(device->CreateTexture2D(&desc,nullptr,&staging))) return 0ull;
        context->CopyResource(staging.Get(),texture);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if(FAILED(context->Map(staging.Get(),0,D3D11_MAP_READ,0,&mapped))) return 0ull;
        unsigned long long sum=0;
        const unsigned char* base=static_cast<const unsigned char*>(mapped.pData);
        for(unsigned y=0;y<desc.Height;y+=97) {
            const unsigned char* row=base+static_cast<std::size_t>(y)*mapped.RowPitch;
            for(unsigned x=0;x<desc.Width*4;x+=131) sum+=row[x];
        }
        context->Unmap(staging.Get(),0);
        return sum;
    };
    const Stats a=measure();
    unbind();
    const unsigned long long checksum_a0=checksum(eyes[0].out.Get()),checksum_a1=checksum(eyes[1].out.Get());
    std::printf("%-46s median %.3f ms  p90 %.3f ms  p99 %.3f ms (both eyes, %zu runs)\n",
                "variant A (rotation only)",a.p50,a.p90,a.p99,a.n);
    std::printf("   output checksum: left %llu right %llu\n",checksum_a0,checksum_a1);
    for(unsigned eye=0;eye<2;++eye) if(!upload(eye,true)) {std::puts("constant buffer map failed");return 1;}
    const Stats b=measure();
    unbind();
    const unsigned long long checksum_b0=checksum(eyes[0].out.Get()),checksum_b1=checksum(eyes[1].out.Get());
    std::printf("%-46s median %.3f ms  p90 %.3f ms  p99 %.3f ms (both eyes, %zu runs)\n",
                "variant B (depth-aware, 2 iterations)",b.p50,b.p90,b.p99,b.n);
    std::printf("   output checksum: left %llu right %llu\n",checksum_b0,checksum_b1);
    return 0;
}
