// Host check of src/slot_icon.hpp (2026-11-28: the holster hint's slot icons). The blueprint cut (a thick body stays, its hole filled; thin
// lines and a separate badge go), the pistol in the wheel style, the slot composition (transparent corners, the ring cream on the approach and
// gold inside, the icon warm inside), the strength scaling, and three different procedural icons.
#include "src/slot_icon.hpp"
#include <cstdio>
using namespace d2vr;
static int failures=0;
#define EXPECT(c) do{if(!(c)){std::printf("FAIL %s:%d %s\n",__FILE__,__LINE__,#c);++failures;}}while(0)
static GameArt blank(std::uint32_t w,std::uint32_t h) {GameArt a;a.width=w;a.height=h;a.rgba.assign(static_cast<std::size_t>(w)*h*4,0);return a;}
static void put(GameArt& a,unsigned x,unsigned y,std::uint8_t r,std::uint8_t g,std::uint8_t b,std::uint8_t al) {auto* p=&a.rgba[(static_cast<std::size_t>(y)*a.width+x)*4];p[0]=r;p[1]=g;p[2]=b;p[3]=al;}
int main() {
    {   // the cut: body kept (hole filled), a 1-texel dimension line and a small separate badge dropped
        auto bp=blank(64,64);
        for(unsigned y=20;y<36;++y) for(unsigned x=8;x<56;++x) put(bp,x,y,30,45,60,200);
        put(bp,30,27,0,0,0,0);put(bp,31,27,0,0,0,0);put(bp,30,28,0,0,0,0);put(bp,31,28,0,0,0,0);   // a hole in the body
        for(unsigned x=5;x<60;++x) put(bp,x,50,120,160,180,255);                                     // a thin line
        for(unsigned y=4;y<7;++y) for(unsigned x=4;x<7;++x) put(bp,x,y,120,160,180,255);              // a small badge
        const auto m=slot_icon::blueprint_mask(bp);
        EXPECT(m.size()==64u*64u);
        EXPECT(m[27*64+20] && m[27*64+30]);          // the body and its filled hole
        EXPECT(!m[50*64+30] && !m[5*64+5]);          // the line and the badge
        EXPECT(!m[10*64+30]);
        const auto gun=slot_icon::pistol_from_blueprint(bp);
        EXPECT(gun.width==slot_icon::side && gun.height==slot_icon::side);
        const auto at=[&](unsigned x,unsigned y){return &gun.rgba[(static_cast<std::size_t>(y)*gun.width+x)*4];};
        EXPECT(at(0,0)[3]==0);                       // the corner stays empty
        const unsigned c=slot_icon::side/2;EXPECT(at(c,c)[3]==255 && at(c,c)[0]>150);   // pale fill in the middle
        unsigned edge_y=c;while(edge_y>0 && at(c,edge_y)[3]>0) --edge_y; // walk up to the edge: the last covered texels are ink
        EXPECT(at(c,edge_y+2)[0]<80);
        EXPECT(slot_icon::pistol_from_blueprint(blank(16,16)).rgba.empty());   // nothing solid: no pistol
        auto opaque=blank(64,64);for(unsigned y=0;y<64;++y) for(unsigned x=0;x<64;++x) put(opaque,x,y,220,220,210,255);
        EXPECT(slot_icon::pistol_from_blueprint(opaque).rgba.empty());          // a full/opaque frame is not a pistol cutout
    }
    {   // the slot from art: a dark disc, a white ring recoloured cream on the approach and gold inside, a white icon turning warm inside
        auto plate=blank(32,32),ring=blank(32,32),icon=blank(16,16);
        for(unsigned y=0;y<32;++y) for(unsigned x=0;x<32;++x) {const double r=std::hypot(x+.5-16,y+.5-16);
            if(r<15) put(plate,x,y,20,20,24,255);if(std::fabs(r-15)<1.5) put(ring,x,y,255,255,255,255);}
        for(unsigned y=0;y<16;++y) for(unsigned x=0;x<16;++x) put(icon,x,y,255,255,255,255);
        auto img=std::make_unique<slot_icon::Image>(),in=std::make_unique<slot_icon::Image>();
        EXPECT(slot_icon::compose(*img,HintIcon::gadget,false,{&plate,&ring,&icon}) && slot_icon::compose(*in,HintIcon::gadget,true,{&plate,&ring,&icon}));
        const auto px=[](const slot_icon::Image& i,unsigned x,unsigned y){return &i[(static_cast<std::size_t>(y)*slot_icon::side+x)*4];};
        EXPECT(px(*img,0,0)[3]==0 && px(*img,slot_icon::side-1,slot_icon::side-1)[3]==0);   // corners
        const unsigned c=slot_icon::side/2,ring_y=static_cast<unsigned>(c-slot_icon::side*15/32.);
        EXPECT(px(*img,c,ring_y)[3]>150 && px(*in,c,ring_y)[3]>200);                         // the ring
        EXPECT(px(*in,c,ring_y)[0]>px(*in,c,ring_y)[2]+100);                                  // gold inside
        EXPECT(std::abs(int(px(*img,c,ring_y)[0])-int(px(*img,c,ring_y)[2]))<60);             // cream on the approach
        EXPECT(px(*in,c,c)[3]==255 && px(*in,c,c)[0]==255 && px(*in,c,c)[2]<140);             // the white icon x (1, .86, .5)
        auto half=std::make_unique<slot_icon::Image>(*img);slot_icon::with_strength(*half,.5f);
        EXPECT(std::abs(int(px(*half,c,ring_y)[3])-int(px(*img,c,ring_y)[3])/2)<=1);
        // v1531 (user: only the detailed game icons): any piece of art missing, no icon
        EXPECT(!slot_icon::compose(*img,HintIcon::gun,false,{&plate,&ring,nullptr}) && (*img)[c*4*slot_icon::side+c*4+3]==0);
        EXPECT(!slot_icon::compose(*img,HintIcon::heart,true,{nullptr,&ring,&icon}) && !slot_icon::compose(*img,HintIcon::gadget,true,{&plate,nullptr,&icon}));
        // v1784 content guard: expected extraction sizes/transparent background; opaque corners reject the composition
        EXPECT(slot_icon::art_expected(&icon,16,16,.0) && !slot_icon::art_expected(&icon,32,32,.0) && !slot_icon::art_expected(&icon,16,16,.5));
        EXPECT(!slot_icon::art_expected(&plate,32,32,.5));   // a disc is mostly opaque; an opaque frame would fail a background test
        auto full=blank(32,32);for(unsigned y=0;y<32;++y) for(unsigned x=0;x<32;++x) put(full,x,y,20,20,24,255);
        EXPECT(!slot_icon::art_expected(&full,32,32,.12) && !slot_icon::art_expected(&full,32,32,.25));   // an opaque plate/ring is rejected before compose
        EXPECT(!slot_icon::compose(*img,HintIcon::gadget,false,{&plate,&full,&icon}) && (*img)[3]==0);   // an opaque ring would fill the quad's corners: no square over the view
    }
    if(failures) return 1;
    std::printf("slot_icon_check: ok\n");return 0;
}
