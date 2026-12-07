// Lab: the strict mode of the OpenXR simulator (src/simulated_xr.hpp, control.strict): several acquired images per chain, wait/release order, End blocks
// until the fences of the images it shows are finished, a late End skips the next slot, slot-skip injection, call-order errors. Fake clock = control.now_ns.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include "../src/simulated_xr.hpp"
#include <cstdio>
namespace sim=d2vr::simxr;
namespace {
int failures=0;
void require(bool ok,const char* what) {if(!ok) {std::printf("FAIL %s\n",what);++failures;}}
constexpr XrTime ms=1'000'000;
XrSwapchain chain{};
uint32_t acq() {uint32_t i=99;require(sim::acquire(chain,nullptr,&i)==XR_SUCCESS,"acquire");return i;}
XrResult wait_img() {return sim::wait_image(chain,nullptr);}
XrResult rel() {return sim::release(chain,nullptr);}
void show_one() {acq();wait_img();rel();}
XrTime run_frame() { // one whole frame showing the chain's last released image; returns the display time
    XrFrameState fs{XR_TYPE_FRAME_STATE};require(sim::wait_frame(sim::session,nullptr,&fs)==XR_SUCCESS,"wait_frame");
    require(sim::begin_frame(sim::session,nullptr)==XR_SUCCESS,"begin_frame");
    XrCompositionLayerProjectionView v[2]{};for(auto& e:v) {e.subImage.swapchain=chain;e.subImage.imageRect={{0,0},{64,64}};}
    XrCompositionLayerProjection p{XR_TYPE_COMPOSITION_LAYER_PROJECTION};p.viewCount=2;p.views=v;
    const XrCompositionLayerBaseHeader* layers[1]={reinterpret_cast<XrCompositionLayerBaseHeader*>(&p)};
    XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};end.displayTime=fs.predictedDisplayTime;end.layerCount=1;end.layers=layers;
    require(sim::end_frame(sim::session,&end)==XR_SUCCESS,"end_frame");return fs.predictedDisplayTime;
}
}
int main() {
    Microsoft::WRL::ComPtr<ID3D11Device> dev;
    if(FAILED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&dev,nullptr,nullptr))) {std::printf("FAIL no device\n");return 1;}
    sim::configure(dev.Get());sim::control.strict=true;
    XrInstance inst{};sim::create_instance(nullptr,&inst);
    XrGraphicsBindingD3D11KHR binding{XR_TYPE_GRAPHICS_BINDING_D3D11_KHR};binding.device=dev.Get();
    XrSessionCreateInfo sci{XR_TYPE_SESSION_CREATE_INFO};sci.next=&binding;XrSession s{};require(sim::create_session(inst,&sci,&s)==XR_SUCCESS,"session");
    XrEventDataBuffer ev{};sim::poll_event(inst,&ev); // READY (begin_session needs it)
    require(sim::begin_session(s,nullptr)==XR_SUCCESS,"begin_session");
    XrSwapchainCreateInfo ci{XR_TYPE_SWAPCHAIN_CREATE_INFO};ci.width=ci.height=64;ci.sampleCount=1;ci.format=DXGI_FORMAT_R8G8B8A8_UNORM;
    require(sim::create_chain(s,&ci,&chain)==XR_SUCCESS,"chain");
    auto& sm=sim::summary;auto& ch=*sim::chains.at(chain);

    // 1. several acquired images; wait oldest-first; a second wait before release is a call-order error; release oldest-first
    const auto a=acq(),b=acq(),c=acq();require(a==0 && b==1 && c==2,"acquire order 0,1,2");
    uint32_t extra{};require(sim::acquire(chain,nullptr,&extra)==XR_ERROR_CALL_ORDER_INVALID && sm.call_order_errors==1,"fourth acquire refused");
    require(wait_img()==XR_SUCCESS,"wait oldest");
    require(wait_img()==XR_ERROR_CALL_ORDER_INVALID && sm.call_order_errors==2,"second wait before release -> error");
    require(rel()==XR_SUCCESS && ch.shown==0,"release oldest, shown=0");
    require(wait_img()==XR_SUCCESS && rel()==XR_SUCCESS && ch.shown==1,"next wait+release shows image 1 (acquired later ones stay pending)");
    require(wait_img()==XR_SUCCESS && rel()==XR_SUCCESS && ch.shown==2,"third image shown");
    require(rel()==XR_ERROR_CALL_ORDER_INVALID && sm.call_order_errors==3,"release with nothing waited -> error");
    require(wait_img()==XR_ERROR_CALL_ORDER_INVALID && sm.call_order_errors==4,"wait with nothing acquired -> error");

    // 2+3. End blocks until the shown image's fence is finished; fake clock jumps to it; no late End within the fraction of a period
    sim::control.now_ns=100*ms;show_one();sim::sim_fence_finish(chain,ch.shown,sim::control.now_ns+3*ms);
    XrTime d0=run_frame();
    require(sm.end_block_ns==3*ms && sm.end_block_max_ns==3*ms && sm.blocked_ends==1,"End blocked for the fence (3 ms)");
    require(sim::control.now_ns==103*ms && sm.late_ends==0,"fake clock moved to the fence, End not late");
    // an already finished fence does not block
    sim::control.now_ns=200*ms;show_one();sim::sim_fence_finish(chain,ch.shown,150*ms);const XrTime d1=run_frame();
    require(sm.end_block_ns==3*ms && sm.blocked_ends==1 && d1==d0+sim::control.advance,"finished fence: no block, normal next slot");

    // 4. a late End (fence 8 ms after the slot opened > 0.5 period) skips the next slot: two periods on
    sim::control.now_ns=300*ms;show_one();sim::sim_fence_finish(chain,ch.shown,300*ms+8*ms);
    const XrTime d2=run_frame();require(sm.late_ends==1 && sm.end_block_max_ns==8*ms,"late End counted");
    XrFrameState fs{XR_TYPE_FRAME_STATE};sim::control.now_ns=400*ms;sim::wait_frame(s,nullptr,&fs);
    require(fs.predictedDisplayTime==d2+2*sim::control.advance && sm.slots_skipped==1,"next wait two periods on");
    sim::begin_frame(s,nullptr);XrFrameEndInfo none{XR_TYPE_FRAME_END_INFO};none.displayTime=fs.predictedDisplayTime;require(sim::end_frame(s,&none)==XR_SUCCESS,"end without layers");

    // 5. injected skip regardless of timing
    sim::control.skip_waits=1;sim::control.now_ns=500*ms;const XrTime before=sim::display_time;
    sim::wait_frame(s,nullptr,&fs);require(fs.predictedDisplayTime==before+2*sim::control.advance && sm.injected_skips==1 && sim::control.skip_waits==0,"injected skip");
    sim::begin_frame(s,nullptr);none.displayTime=fs.predictedDisplayTime;sim::end_frame(s,&none);
    sim::wait_frame(s,nullptr,&fs);require(fs.predictedDisplayTime==before+3*sim::control.advance,"only one slot skipped");
    sim::begin_frame(s,nullptr);none.displayTime=fs.predictedDisplayTime;sim::end_frame(s,&none);

    // 6. out-of-order frame calls are counted
    const auto errs=sm.protocol_errors;sim::wait_frame(s,nullptr,&fs);
    require(sim::wait_frame(s,nullptr,&fs)==XR_ERROR_CALL_ORDER_INVALID && sm.protocol_errors==errs+1,"second wait without Begin/End -> error");
    require(sim::end_frame(s,&none)==XR_ERROR_CALL_ORDER_INVALID && sm.protocol_errors==errs+2,"End without Begin -> error");

    if(failures) {std::printf("%d failed\n",failures);return 1;}
    std::printf("all passed\n");return 0;
}
