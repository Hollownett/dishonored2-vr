// Lab for src/slot_icon.hpp (2026-11-28): composes the holster hint's slot icons from a game-art folder (<key>.rgba as the launcher's art
// import writes them; a slot whose art is missing stays empty, v1531) and writes one contact sheet: columns gun, heart, gadget; rows
// approach (strength .55) and inside, on a dark and on a light background. Prints the build time.
// cl /nologo /std:c++17 /EHsc /O2 /I. tools\slot_icon_lab.cpp /Fe:build\slot_icon_lab.exe
// build\slot_icon_lab.exe <art folder> <out.rgba> [gun blueprint key] [legacy]
// "legacy" reproduces the pre-v1784 content checks (no art size/transparency/blueprint-mask/corner guards) for A/B.
#include "src/slot_icon.hpp"
#include <chrono>
#include <cstdio>
#include <fstream>
#include <string>
using namespace d2vr;
int main(int argc,char** argv) {
    if(argc<3) {std::printf("usage: slot_icon_lab <art folder> <out.rgba> [gun blueprint key] [legacy]\n");return 2;}
    GameArtCache art{argv[1]};
    const std::string arg3=argc>3?argv[3]:"";
    const bool legacy=arg3=="legacy" || (argc>4 && std::string(argv[4])=="legacy");
    const std::string bp_key=(!arg3.empty() && arg3!="legacy")?arg3:"slot_gun_blueprint";
    const auto t0=std::chrono::steady_clock::now();
    const auto plate=art.get("slot_plate"),ring=art.get("slot_ring"),heart=art.get("slot_heart"),gadget=art.get("slot_gadget"),bp=art.get(bp_key);
    // Mirror game_xr.hpp::ensure_slot_icons: fixed mode requires the extraction sizes/transparent backgrounds; legacy skips.
    const bool plate_ok=legacy?slot_icon::complete(plate.get()):slot_icon::art_expected(plate.get(),132,132,.12);
    const bool ring_ok=legacy?slot_icon::complete(ring.get()):slot_icon::art_expected(ring.get(),136,136,.25);
    const bool heart_ok=legacy?slot_icon::complete(heart.get()):slot_icon::art_expected(heart.get(),80,100,.05);
    const bool gadget_ok=legacy?slot_icon::complete(gadget.get()):slot_icon::art_expected(gadget.get(),114,114,.05);
    const bool blueprint_ok=legacy?slot_icon::complete(bp.get()):slot_icon::art_expected(bp.get(),256,256,.15);
    const GameArt gun=blueprint_ok?slot_icon::pistol_from_blueprint(*bp,slot_icon::side,legacy):GameArt{};
    const auto t1=std::chrono::steady_clock::now();
    constexpr unsigned cols=3;std::vector<slot_icon::Image> img(cols*2);unsigned shown=0;
    for(unsigned c=0;c<cols;++c) for(unsigned in=0;in<2;++in) {
        const auto k=static_cast<HintIcon>(c==0?1:c==1?2:0);   // gun, heart, gadget
        const GameArt* icon=k==HintIcon::gun?(gun.rgba.empty()?nullptr:&gun):k==HintIcon::heart?(heart_ok?heart.get():nullptr):(gadget_ok?gadget.get():nullptr);
        const bool ready=plate_ok && ring_ok && icon!=nullptr;
        if(ready && slot_icon::compose(img[c*2+in],k,in!=0,{plate_ok?plate.get():nullptr,ring_ok?ring.get():nullptr,icon},legacy)) ++shown;
        if(!in) slot_icon::with_strength(img[c*2+in],.55f);
    }
    const auto t2=std::chrono::steady_clock::now();
    std::printf("%s pistol %.1f ms, %u composes %.1f ms (%u of %u from art); art: plate %d ring %d heart %d gadget %d blueprint %d (pistol %ux%u)\n",legacy?"LEGACY":"fixed",
        std::chrono::duration<double,std::milli>(t1-t0).count(),cols*2,std::chrono::duration<double,std::milli>(t2-t1).count(),shown,cols*2,
        plate_ok,ring_ok,heart_ok,gadget_ok,blueprint_ok,gun.width,gun.height);
    constexpr unsigned n=slot_icon::side,rows=4;const unsigned W=cols*n,H=rows*n;
    std::vector<unsigned char> sheet(static_cast<std::size_t>(W)*H*4);
    const unsigned char bg[2][3]{{18,18,22},{170,160,140}};
    for(unsigned r=0;r<rows;++r) for(unsigned c=0;c<cols;++c) {
        const auto& im=img[c*2+(r&1u)];const auto* b=bg[r>>1];
        for(unsigned y=0;y<n;++y) for(unsigned x=0;x<n;++x) {
            const auto* s=&im[(y*n+x)*4];auto* d=&sheet[((static_cast<std::size_t>(r)*n+y)*W+c*n+x)*4];const double a=s[3]/255.;
            for(int k=0;k<3;++k) d[k]=static_cast<unsigned char>(std::lround(s[k]*a+b[k]*(1-a)));d[3]=255;
        }
    }
    std::ofstream out(argv[2],std::ios::binary);const std::uint32_t wh[2]{W,H};
    out.write(reinterpret_cast<const char*>(wh),8);out.write(reinterpret_cast<const char*>(sheet.data()),static_cast<std::streamsize>(sheet.size()));
    return out?0:1;
}
