// SteamVR xrEndFrame cost under game-like GPU load: D3D11 session vs D3D12 session (queue priority), 2 eye swapchains, new images every frame.
// usage: endcost.exe <loader.dll> <mode: d11 | d11p | d12 | d12h | d12rt> <load 0|1> [frames]
#define XR_USE_PLATFORM_WIN32
#define XR_USE_GRAPHICS_API_D3D11
#define XR_USE_GRAPHICS_API_D3D12
#define NOMINMAX
#include <windows.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <cstring>
#include <string>
#include <thread>
#include <vector>
using Microsoft::WRL::ComPtr;
static void ck(XrResult r,const char* w) {if(XR_FAILED(r)) throw std::runtime_error(std::string(w)+" "+std::to_string(r));}
static PFN_xrGetInstanceProcAddr gpa;
template<class T> T fn(XrInstance i,const char* n) {PFN_xrVoidFunction p{};ck(gpa(i,n,&p),n);return reinterpret_cast<T>(p);}
static double now_ms() {return std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();}

int main(int argc,char** argv) {
    if(argc<4) {std::printf("usage\n");return 2;}
    const std::string mode=argv[2];const bool load=argv[3][0]=='1';const int frames=argc>4?atoi(argv[4]):720;
    const bool d12=mode.rfind("d12",0)==0;
    std::wstring wl(argv[1],argv[1]+strlen(argv[1]));
    HMODULE lib=LoadLibraryExW(wl.c_str(),nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);if(!lib) return 3;
    auto sym=GetProcAddress(lib,"xrGetInstanceProcAddr");std::memcpy(&gpa,&sym,sizeof gpa);
    try {
        const char* ext=d12?XR_KHR_D3D12_ENABLE_EXTENSION_NAME:XR_KHR_D3D11_ENABLE_EXTENSION_NAME;
        XrInstanceCreateInfo ici{XR_TYPE_INSTANCE_CREATE_INFO};std::strcpy(ici.applicationInfo.applicationName,"d2vr-endcost");ici.applicationInfo.apiVersion=XR_MAKE_VERSION(1,0,0);
        ici.enabledExtensionCount=1;ici.enabledExtensionNames=&ext;
        XrInstance inst{};ck(fn<PFN_xrCreateInstance>(XR_NULL_HANDLE,"xrCreateInstance")(&ici,&inst),"instance");
        XrSystemGetInfo sgi{XR_TYPE_SYSTEM_GET_INFO};sgi.formFactor=XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;XrSystemId sys{};ck(fn<PFN_xrGetSystem>(inst,"xrGetSystem")(inst,&sgi,&sys),"system");
        LUID luid{};
        if(d12) {XrGraphicsRequirementsD3D12KHR r{XR_TYPE_GRAPHICS_REQUIREMENTS_D3D12_KHR};ck(fn<PFN_xrGetD3D12GraphicsRequirementsKHR>(inst,"xrGetD3D12GraphicsRequirementsKHR")(inst,sys,&r),"req12");luid=r.adapterLuid;}
        else {XrGraphicsRequirementsD3D11KHR r{XR_TYPE_GRAPHICS_REQUIREMENTS_D3D11_KHR};ck(fn<PFN_xrGetD3D11GraphicsRequirementsKHR>(inst,"xrGetD3D11GraphicsRequirementsKHR")(inst,sys,&r),"req11");luid=r.adapterLuid;}
        ComPtr<IDXGIFactory4> fac;CreateDXGIFactory1(IID_PPV_ARGS(&fac));ComPtr<IDXGIAdapter> ad;fac->EnumAdapterByLuid(luid,IID_PPV_ARGS(&ad));
        // the "game": another D3D11 device, heavy copies, about 1-2 frames queued
        ComPtr<ID3D11Device> g;ComPtr<ID3D11DeviceContext> gc;D3D_FEATURE_LEVEL fl=D3D_FEATURE_LEVEL_11_1;
        D3D11CreateDevice(ad.Get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,0,&fl,1,D3D11_SDK_VERSION,&g,nullptr,&gc);
        std::atomic<bool> stop{false};std::thread game;
        if(load) game=std::thread([&] {
            D3D11_TEXTURE2D_DESC b{};b.Width=b.Height=4096;b.MipLevels=b.ArraySize=1;b.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;b.SampleDesc.Count=1;b.BindFlags=D3D11_BIND_SHADER_RESOURCE;
            ComPtr<ID3D11Texture2D> t0,t1;g->CreateTexture2D(&b,nullptr,&t0);g->CreateTexture2D(&b,nullptr,&t1);
            ComPtr<ID3D11Query> q[2];D3D11_QUERY_DESC qd{D3D11_QUERY_EVENT};g->CreateQuery(&qd,&q[0]);g->CreateQuery(&qd,&q[1]);int k=0;
            while(!stop) {for(int i=0;i<24;++i) gc->CopyResource(i&1?t0.Get():t1.Get(),i&1?t1.Get():t0.Get());gc->End(q[k&1].Get());gc->Flush();++k;
                if(k>1) while(gc->GetData(q[k&1].Get(),nullptr,0,0)==S_FALSE && !stop) Sleep(0);}   // two "frames" in flight
        });
        ComPtr<ID3D11Device> d11;ComPtr<ID3D11DeviceContext> c11;ComPtr<ID3D12Device> d12d;ComPtr<ID3D12CommandQueue> q12;
        XrGraphicsBindingD3D11KHR b11{XR_TYPE_GRAPHICS_BINDING_D3D11_KHR};XrGraphicsBindingD3D12KHR b12{XR_TYPE_GRAPHICS_BINDING_D3D12_KHR};
        if(d12) {
            if(FAILED(D3D12CreateDevice(ad.Get(),D3D_FEATURE_LEVEL_11_0,IID_PPV_ARGS(&d12d)))) throw std::runtime_error("d3d12 device");
            D3D12_COMMAND_QUEUE_DESC qd{};qd.Type=D3D12_COMMAND_LIST_TYPE_DIRECT;qd.Priority=mode=="d12h"?D3D12_COMMAND_QUEUE_PRIORITY_HIGH:mode=="d12rt"?D3D12_COMMAND_QUEUE_PRIORITY_GLOBAL_REALTIME:D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
            HRESULT hr=d12d->CreateCommandQueue(&qd,IID_PPV_ARGS(&q12));if(FAILED(hr)) {std::printf("queue priority %d refused 0x%08lx, normal\n",qd.Priority,(unsigned long)hr);qd.Priority=0;d12d->CreateCommandQueue(&qd,IID_PPV_ARGS(&q12));}
            b12.device=d12d.Get();b12.queue=q12.Get();
        } else {
            D3D11CreateDevice(ad.Get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,&fl,1,D3D11_SDK_VERSION,&d11,nullptr,&c11);
            if(mode=="d11p") {ComPtr<IDXGIDevice> dx;d11.As(&dx);dx->SetGPUThreadPriority(7);}
            b11.device=d11.Get();
        }
        XrSessionCreateInfo sci{XR_TYPE_SESSION_CREATE_INFO};sci.next=d12?static_cast<const void*>(&b12):static_cast<const void*>(&b11);sci.systemId=sys;
        XrSession s{};ck(fn<PFN_xrCreateSession>(inst,"xrCreateSession")(inst,&sci,&s),"session");
        auto xrWaitFrame=fn<PFN_xrWaitFrame>(inst,"xrWaitFrame");auto xrBeginFrame=fn<PFN_xrBeginFrame>(inst,"xrBeginFrame");auto xrEndFrame=fn<PFN_xrEndFrame>(inst,"xrEndFrame");
        auto xrPollEvent=fn<PFN_xrPollEvent>(inst,"xrPollEvent");auto xrBeginSession=fn<PFN_xrBeginSession>(inst,"xrBeginSession");
        auto xrAcq=fn<PFN_xrAcquireSwapchainImage>(inst,"xrAcquireSwapchainImage");auto xrWaitImg=fn<PFN_xrWaitSwapchainImage>(inst,"xrWaitSwapchainImage");auto xrRel=fn<PFN_xrReleaseSwapchainImage>(inst,"xrReleaseSwapchainImage");
        XrReferenceSpaceCreateInfo rs{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};rs.referenceSpaceType=XR_REFERENCE_SPACE_TYPE_LOCAL;rs.poseInReferenceSpace.orientation.w=1;XrSpace space{};ck(fn<PFN_xrCreateReferenceSpace>(inst,"xrCreateReferenceSpace")(s,&rs,&space),"space");
        uint32_t vn=2;XrViewConfigurationView vcv[2]{{XR_TYPE_VIEW_CONFIGURATION_VIEW},{XR_TYPE_VIEW_CONFIGURATION_VIEW}};
        ck(fn<PFN_xrEnumerateViewConfigurationViews>(inst,"xrEnumerateViewConfigurationViews")(inst,sys,XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,2,&vn,vcv),"views");
        uint32_t fc=0;auto xrEnumFmt=fn<PFN_xrEnumerateSwapchainFormats>(inst,"xrEnumerateSwapchainFormats");xrEnumFmt(s,0,&fc,nullptr);std::vector<int64_t> fm(fc);xrEnumFmt(s,fc,&fc,fm.data());
        int64_t format=fm[0];for(auto p:{DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,DXGI_FORMAT_R8G8B8A8_UNORM}) if(std::find(fm.begin(),fm.end(),(int64_t)p)!=fm.end()) {format=p;break;}
        XrSwapchain sc[2]{};std::vector<ComPtr<ID3D11RenderTargetView>> rtv11[2];std::vector<ID3D12Resource*> img12[2];
        ComPtr<ID3D12DescriptorHeap> heap;UINT inc=0;
        if(d12) {D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_RTV,16};d12d->CreateDescriptorHeap(&hd,IID_PPV_ARGS(&heap));inc=d12d->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);}
        for(int e=0;e<2;++e) {
            XrSwapchainCreateInfo ci{XR_TYPE_SWAPCHAIN_CREATE_INFO};ci.usageFlags=XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT|XR_SWAPCHAIN_USAGE_SAMPLED_BIT;ci.format=format;ci.sampleCount=1;
            ci.width=vcv[e].recommendedImageRectWidth;ci.height=vcv[e].recommendedImageRectHeight;ci.faceCount=ci.arraySize=ci.mipCount=1;
            ck(fn<PFN_xrCreateSwapchain>(inst,"xrCreateSwapchain")(s,&ci,&sc[e]),"swapchain");
            uint32_t n=0;auto en=fn<PFN_xrEnumerateSwapchainImages>(inst,"xrEnumerateSwapchainImages");en(sc[e],0,&n,nullptr);
            if(d12) {std::vector<XrSwapchainImageD3D12KHR> im(n,{XR_TYPE_SWAPCHAIN_IMAGE_D3D12_KHR});en(sc[e],n,&n,reinterpret_cast<XrSwapchainImageBaseHeader*>(im.data()));
                for(uint32_t i=0;i<n;++i) {img12[e].push_back(im[i].texture);D3D12_RENDER_TARGET_VIEW_DESC rd{};rd.Format=(DXGI_FORMAT)format;rd.ViewDimension=D3D12_RTV_DIMENSION_TEXTURE2D;
                    D3D12_CPU_DESCRIPTOR_HANDLE h=heap->GetCPUDescriptorHandleForHeapStart();h.ptr+=(e*8+i)*inc;d12d->CreateRenderTargetView(im[i].texture,&rd,h);}}
            else {std::vector<XrSwapchainImageD3D11KHR> im(n,{XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR});en(sc[e],n,&n,reinterpret_cast<XrSwapchainImageBaseHeader*>(im.data()));
                for(uint32_t i=0;i<n;++i) {D3D11_RENDER_TARGET_VIEW_DESC rd{};rd.Format=(DXGI_FORMAT)format;rd.ViewDimension=D3D11_RTV_DIMENSION_TEXTURE2D;ComPtr<ID3D11RenderTargetView> v;d11->CreateRenderTargetView(im[i].texture,&rd,&v);rtv11[e].push_back(v);}}
            std::printf("eye %d %ux%u images %u\n",e,ci.width,ci.height,n);
        }
        ComPtr<ID3D12CommandAllocator> al[3];ComPtr<ID3D12GraphicsCommandList> cl;ComPtr<ID3D12Fence> f12;UINT64 fv=0;HANDLE fev=CreateEventW(nullptr,FALSE,FALSE,nullptr);
        if(d12) {for(auto& a:al) d12d->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,IID_PPV_ARGS(&a));d12d->CreateCommandList(0,D3D12_COMMAND_LIST_TYPE_DIRECT,al[0].Get(),nullptr,IID_PPV_ARGS(&cl));cl->Close();d12d->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&f12));}
        // wait for READY
        bool running=false;const double t_end=now_ms()+15000;
        while(!running && now_ms()<t_end) {XrEventDataBuffer ev{XR_TYPE_EVENT_DATA_BUFFER};
            while(xrPollEvent(inst,&ev)==XR_SUCCESS) {if(ev.type==XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED && reinterpret_cast<XrEventDataSessionStateChanged&>(ev).state==XR_SESSION_STATE_READY) {
                XrSessionBeginInfo bi{XR_TYPE_SESSION_BEGIN_INFO};bi.primaryViewConfigurationType=XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;ck(xrBeginSession(s,&bi),"begin session");running=true;}ev={XR_TYPE_EVENT_DATA_BUFFER};}
            Sleep(10);}
        if(!running) throw std::runtime_error("never READY");
        std::vector<double> endms,waitms;int steps2=0,frames_done=0;XrTime prev=0;
        for(int fr=0;fr<frames;++fr) {
            XrEventDataBuffer ev{XR_TYPE_EVENT_DATA_BUFFER};while(xrPollEvent(inst,&ev)==XR_SUCCESS) ev={XR_TYPE_EVENT_DATA_BUFFER};
            XrFrameState fs{XR_TYPE_FRAME_STATE};const double w0=now_ms();ck(xrWaitFrame(s,nullptr,&fs),"wait");const double w1=now_ms();ck(xrBeginFrame(s,nullptr),"beginframe");
            XrCompositionLayerProjectionView pv[2]{{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
            uint32_t vc=2;XrView views[2]{{XR_TYPE_VIEW},{XR_TYPE_VIEW}};XrViewLocateInfo li{XR_TYPE_VIEW_LOCATE_INFO};li.viewConfigurationType=XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;li.displayTime=fs.predictedDisplayTime;li.space=space;XrViewState vs{XR_TYPE_VIEW_STATE};
            fn<PFN_xrLocateViews>(inst,"xrLocateViews")(s,&li,&vs,2,&vc,views);
            const float col[4]={0.2f,0.2f,0.22f,1};
            if(d12) {auto& a=al[fr%3];if(fv>=3) {f12->SetEventOnCompletion(fv-2,fev);if(f12->GetCompletedValue()<fv-2) WaitForSingleObject(fev,100);}a->Reset();cl->Reset(a.Get(),nullptr);}
            for(int e=0;e<2;++e) {uint32_t idx=0;XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};ck(xrAcq(sc[e],&ai,&idx),"acq");XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};wi.timeout=XR_INFINITE_DURATION;ck(xrWaitImg(sc[e],&wi),"waitimg");
                if(d12) {D3D12_CPU_DESCRIPTOR_HANDLE h=heap->GetCPUDescriptorHandleForHeapStart();h.ptr+=(e*8+idx)*inc;cl->ClearRenderTargetView(h,col,0,nullptr);}
                else c11->ClearRenderTargetView(rtv11[e][idx].Get(),col);
                if(d12 && e==1) {cl->Close();ID3D12CommandList* l[]={cl.Get()};q12->ExecuteCommandLists(1,l);q12->Signal(f12.Get(),++fv);}
                if(!d12 && e==1) c11->Flush();
                (void)idx;}
            for(int e=0;e<2;++e) {XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};ck(xrRel(sc[e],&ri),"rel");
                pv[e].pose=views[e].pose;pv[e].fov=views[e].fov;pv[e].subImage.swapchain=sc[e];pv[e].subImage.imageRect.extent={(int32_t)vcv[e].recommendedImageRectWidth,(int32_t)vcv[e].recommendedImageRectHeight};}
            XrCompositionLayerProjection lp{XR_TYPE_COMPOSITION_LAYER_PROJECTION};lp.space=space;lp.viewCount=2;lp.views=pv;const XrCompositionLayerBaseHeader* ls[]={reinterpret_cast<XrCompositionLayerBaseHeader*>(&lp)};
            XrFrameEndInfo ei{XR_TYPE_FRAME_END_INFO};ei.displayTime=fs.predictedDisplayTime;ei.environmentBlendMode=XR_ENVIRONMENT_BLEND_MODE_OPAQUE;ei.layerCount=fs.shouldRender?1:0;ei.layers=ls;
            const double e0=now_ms();ck(xrEndFrame(s,&ei),"end");const double e1=now_ms();
            if(fr>60) {endms.push_back(e1-e0);waitms.push_back(w1-w0);if(prev && fs.predictedDisplayTime-prev>fs.predictedDisplayPeriod*3/2) ++steps2;++frames_done;}
            prev=fs.predictedDisplayTime;
        }
        stop=true;if(game.joinable()) game.join();
        auto pct=[](std::vector<double> v,double q) {std::sort(v.begin(),v.end());return v[std::min(v.size()-1,(size_t)(v.size()*q))];};
        int over=0;for(double x:endms) if(x>4.17) ++over;
        std::printf("RESULT mode=%s load=%d frames=%d end p50 %.2f p90 %.2f p99 %.2f max %.2f ms, over T/2 %.1f%%, display skips %.1f%%, wait p50 %.2f\n",mode.c_str(),load,frames_done,
            pct(endms,.5),pct(endms,.9),pct(endms,.99),pct(endms,1.),100.*over/endms.size(),100.*steps2/frames_done,pct(waitms,.5));
        fn<PFN_xrDestroySession>(inst,"xrDestroySession")(s);fn<PFN_xrDestroyInstance>(inst,"xrDestroyInstance")(inst);
    } catch(const std::exception& e) {std::printf("ERROR %s\n",e.what());return 1;}
    return 0;
}
