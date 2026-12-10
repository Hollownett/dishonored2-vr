#pragma once
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include "slot_schedule.hpp"

namespace d2vr {
/* v1720: a read-only OpenVR background client for two SteamVR facts the OpenXR API does not give: how SteamVR presented our frames (IVRCompositor::GetFrameTimings)
   and where its vsync edge is (IVRSystem::GetTimeSinceLastVsync). Written from the public OpenVR API (openvr.h: VR_InitInternal2, VR_GetGenericInterface, the two
   interfaces' method order and Compositor_FrameTiming's leading fields); the DLL is the one SteamVR ships (runtime path of openvrpaths.vrpath, bin\win64), loaded at run
   time. It calls no function that changes state, and any failure leaves it off with one logged line. Never shut down: the process owns the connection until it ends. */
struct SteamVrMeter {
    inline static std::wstring lab_dll_override;                          /* lab: load only this path (no fallback, no real OpenVR) */
    inline static bool (*lab_vsync)(float*,std::uint64_t*){};             /* lab: stands in for GetTimeSinceLastVsync (and for the whole init) */
    static SteamVrMeter& get() {static SteamVrMeter* m=new SteamVrMeter;return *m;}
    static std::int64_t now_ns() noexcept {return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();}

    std::atomic<int> state{0};                                            /* 0 not started, 1 starting, 2 ready, 3 failed */
    std::string message;bool logged{};                                    /* the one init line (message is written before state leaves 1) */
    std::string dll_path;
    void* comp{};void* sys{};int comp_size{};
    std::mutex m;
    std::int64_t last_poll{},first_at{};
    std::uint64_t presented{},unshown{},mispresented{},dropped{},reprojected{},polls{};
    std::uint32_t last_index{};bool have_index{};
    /* vsync model: edge n = anchor + n * period (steady clock) */
    bool have_model{};std::int64_t anchor{},period_est{};std::uint64_t ctr{};std::int64_t last_vs_poll{};
    slot_schedule::Ring<64> phase_err;std::atomic<std::uint64_t> ends_timed{};

    static std::wstring runtime_dll() {
        wchar_t base[MAX_PATH]{};if(!GetEnvironmentVariableW(L"LOCALAPPDATA",base,MAX_PATH)) return {};
        std::ifstream f(std::wstring(base)+L"\\openvr\\openvrpaths.vrpath",std::ios::binary);if(!f) return {};
        std::stringstream s;s<<f.rdbuf();const std::string t=s.str();
        const auto k=t.find("\"runtime\"");if(k==std::string::npos) return {};
        const auto q1=t.find('"',t.find('[',k));if(q1==std::string::npos) return {};
        std::string p;for(auto i=q1+1;i<t.size() && t[i]!='"';++i) {if(t[i]=='\\' && i+1<t.size()) ++i;p+=t[i];}
        if(p.empty()) return {};
        return std::wstring(p.begin(),p.end())+L"\\bin\\win64\\openvr_api.dll";
    }
    void fail(const std::string& why) {message="steamvr meter off: "+why;state=3;}
    /* one-shot, on its own thread: VR_InitInternal2 may block while SteamVR starts */
    void start() {int z=0;if(!state.compare_exchange_strong(z,1)) return;try {std::thread([this] {init_();}).detach();} catch(...) {fail("thread");}}
    void init_() {
        try {
            if(lab_vsync) {state=2;message="steamvr meter: lab clock";return;}
            HMODULE mod=nullptr;
            if(!lab_dll_override.empty()) mod=LoadLibraryW(lab_dll_override.c_str());
            else {const auto p=runtime_dll();if(!p.empty()) mod=LoadLibraryW(p.c_str());if(!mod) mod=LoadLibraryW(L"openvr_api.dll");}
            if(!mod) {fail("openvr_api.dll not found");return;}
            using InitFn=std::intptr_t(*)(int*,int,const char*);using IfaceFn=std::intptr_t(*)(const char*,int*);
            const auto init=reinterpret_cast<InitFn>(GetProcAddress(mod,"VR_InitInternal2"));const auto iface=reinterpret_cast<IfaceFn>(GetProcAddress(mod,"VR_GetGenericInterface"));
            if(!init || !iface) {fail("openvr_api.dll exports missing");return;}
            int err=0;init(&err,3 /* VRApplication_Background */,nullptr);
            if(err) {char b[48];std::snprintf(b,sizeof b,"VR_InitInternal2 error %d",err);fail(b);return;}
            for(const char* v:{"IVRCompositor_029"}) {err=0;comp=reinterpret_cast<void*>(iface(v,&err));if(comp && !err) break;comp=nullptr;}
            for(const char* v:{"IVRSystem_026"}) {err=0;sys=reinterpret_cast<void*>(iface(v,&err));if(sys && !err) break;sys=nullptr;}
            if(!comp && !sys) {fail("no interface");return;}
            message="steamvr meter on";state=2;
        } catch(...) {fail("exception");}
    }
    static void* slot(void* o,int i) noexcept {return (*static_cast<void***>(o))[i];}
    /* Compositor_FrameTiming's leading fields: size, frame index, presents, mispresented, dropped, reprojection flags (4 bytes each) */
    static std::uint32_t fld(const unsigned char* e,int i) noexcept {std::uint32_t v;std::memcpy(&v,e+4*i,4);return v;}
    void poll_frames_(std::int64_t now) {
        if(!comp) return;
        using Fn=std::uint32_t(*)(void*,void*,std::uint32_t);const auto get=reinterpret_cast<Fn>(slot(comp,11));   /* GetFrameTimings: index 11 of IVRCompositor_029 (openvr.h: 10 is GetFrameTiming) */
        constexpr std::uint32_t N=16;std::vector<unsigned char> buf;std::uint32_t n=0;
        const int sizes[]{comp_size,184,192,196,200,208,216,224};
        for(const int s:sizes) {
            if(s<=0) continue;buf.assign(static_cast<std::size_t>(s)*N,0);
            for(std::uint32_t i=0;i<N;++i) {const std::uint32_t sz=static_cast<std::uint32_t>(s);std::memcpy(buf.data()+static_cast<std::size_t>(s)*i,&sz,4);}
            n=get(comp,buf.data(),N);
            if(n>0 && fld(buf.data(),1)!=0) {comp_size=s;break;}
            n=0;
        }
        if(!n) return;
        const auto at=[&](std::uint32_t i) {return buf.data()+static_cast<std::size_t>(comp_size)*i;};
        const std::uint32_t newest=fld(at(0),1);
        if(!have_index) {last_index=newest>=2?newest-2:0;have_index=true;first_at=now;return;}
        std::uint32_t top=last_index;
        for(std::uint32_t i=n;i-->0;) {   /* oldest first; the two newest frames may still change */
            const auto* e=at(i);const std::uint32_t idx=fld(e,1);
            if(idx<=last_index || idx+2>newest) continue;
            if(fld(e,2)==0) ++unshown;else ++presented;
            mispresented+=fld(e,3);dropped+=fld(e,4);if(fld(e,5)) ++reprojected;
            top=std::max(top,idx);
        }
        last_index=top;
    }
    void poll_vsync_(std::int64_t now,std::int64_t period_hint) {
        float s=0;std::uint64_t c=0;
        const bool got=lab_vsync?lab_vsync(&s,&c):(sys && reinterpret_cast<bool(*)(void*,float*,std::uint64_t*)>(slot(sys,6))(sys,&s,&c));   /* GetTimeSinceLastVsync: index 6 of IVRSystem_026 (openvr.h: 5 is GetEyeToHeadTransform) */
        if(!got || s<0) return;
        const std::int64_t edge=now-static_cast<std::int64_t>(static_cast<double>(s)*1e9);
        const std::int64_t per=period_est>0?period_est:period_hint;
        if(have_model && per>0) {
            const std::int64_t pred=anchor+static_cast<std::int64_t>(std::llround(static_cast<double>(edge-anchor)/static_cast<double>(per)))*per;
            phase_err.add(std::llabs(edge-pred));
            if(c>ctr && c-ctr<1000) {const std::int64_t p=(edge-anchor)/static_cast<std::int64_t>(c-ctr);
                if(period_hint>0 && p>period_hint*9/10 && p<period_hint*11/10) period_est=period_est>0?period_est+(p-period_est)/8:p;}
        }
        anchor=edge;ctr=c;have_model=true;last_vs_poll=now;
    }
    /* frame thread: at most every 250 ms. want_grid: the vsync model too. Returns the init line once (empty otherwise). */
    std::string poll(std::int64_t now,bool want_grid,std::int64_t period_hint) {
        std::string line;
        try {
            if(state==0) start();
            const int st=state.load();
            if(st==3 || st==2) {if(!logged) {logged=true;line=message;}}
            if(st!=2 || now-last_poll<250'000'000) return line;
            std::lock_guard<std::mutex> l(m);last_poll=now;++polls;
            if(!lab_vsync) poll_frames_(now);
            if(want_grid) poll_vsync_(now,period_hint);
        } catch(...) {}
        return line;
    }
    /* seconds-fresh vsync model, else false */
    bool grid_ready(std::int64_t now) const noexcept {return state==2 && have_model && now-last_vs_poll<2'000'000'000;}
    std::int64_t period_ns(std::int64_t hint) const noexcept {return period_est>0?period_est:hint;}
    /* sleep until lead_ns before the next vsync edge (never more than one period ahead); false when there is no model */
    bool sleep_to_edge(std::int64_t lead_ns,std::int64_t period_hint) {
        const std::int64_t now=now_ns();std::int64_t anch,per;
        {std::lock_guard<std::mutex> l(m);if(!grid_ready(now)) return false;anch=anchor;per=period_ns(period_hint);}
        if(per<=0) return false;
        std::int64_t t=anch+((now-anch)/per+1)*per-lead_ns;if(t<=now) t+=per;
        if(t-now>per) return false;
        sleep_until(t);++ends_timed;return true;
    }
    static void sleep_until(std::int64_t t) {
        static HANDLE timer=CreateWaitableTimerExW(nullptr,nullptr,0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */,TIMER_ALL_ACCESS);
        const std::int64_t early=t-1'000'000-now_ns();
        if(timer && early>0) {LARGE_INTEGER rel{};rel.QuadPart=-(early/100);if(SetWaitableTimer(timer,&rel,0,nullptr,nullptr,FALSE)) WaitForSingleObject(timer,100);}
        while(now_ns()<t) YieldProcessor();
    }
    std::string meter_json() {
        std::lock_guard<std::mutex> l(m);
        const double secs=first_at>0?static_cast<double>(now_ns()-first_at)*1e-9:0;const auto r=[&](std::uint64_t v) {return secs>1?static_cast<double>(v)/secs:0.;};
        std::ostringstream o;o<<"{\"ok\":"<<(state==2 && comp?1:0)<<",\"presented\":"<<presented<<",\"unshown\":"<<unshown<<",\"mispresented\":"<<mispresented<<",\"dropped\":"<<dropped<<",\"reprojected\":"<<reprojected
         <<",\"per_s\":{\"presented\":"<<r(presented)<<",\"unshown\":"<<r(unshown)<<",\"mispresented\":"<<r(mispresented)<<",\"dropped\":"<<r(dropped)<<",\"reprojected\":"<<r(reprojected)<<"},\"polls\":"<<polls<<'}';
        return o.str();}
    std::string vsync_json() {
        std::lock_guard<std::mutex> l(m);
        std::ostringstream o;o<<"{\"ok\":"<<(state==2 && have_model?1:0)<<",\"phase_err_us\":{\"p50\":"<<phase_err.pct(50)/1000<<",\"p90\":"<<phase_err.pct(90)/1000<<"},\"ends_timed\":"<<ends_timed.load()<<",\"period_us\":"<<period_est/1000<<'}';
        return o.str();}
};
}
