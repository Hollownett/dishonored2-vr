#pragma once
// 2026-11-28 the slot icons of the holster / pouch hint (user: "make belt icons slot relative: a gun icon on a hip, a heart icon on the heart,
// one mine/grenade icon on the belt; match the game style"; Fable 5.2 art consult). The weapon wheel's own look, from the user's imported art
// (launcher ArtImport, ui/lib_wheel.iggy): its dark disc (slot_plate) and ring (slot_ring) with the wheel's icon on top: the Heart (slot_heart)
// and the grenade (slot_gadget). The wheel has no gun icon (its pistol slot shows a bullet), so the hip's pistol is cut out of the pistol
// upgrade blueprint (slot_gun_blueprint) and drawn the wheel's way: pale fill, a hatched shadow side, a dark ink outline and the blueprint's
// own detail lines in ink. Only these detailed game icons (user, v1531: "I like these icons. Do not use other less detailed icons"): a slot
// whose art is not imported shows no icon. Pure pixels; game_xr caches and uploads.
#include "game_art.hpp"
#include "holster_hint.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace d2vr::slot_icon {
constexpr std::uint32_t side=128;   // the hint quad's texels
using Image=std::array<std::uint8_t,side*side*4>;   // straight RGBA8, sRGB, top row first

// ---- the pistol from a blueprint drawing
// The drawing's largest solid part: alpha >= 96 opened by a radius-2 disc (drops the thin dimension lines and the corner badge), its largest
// 4-connected part, the thin parts touching it restored (radius 1), holes filled. 1 = inside.
inline std::vector<std::uint8_t> blueprint_mask(const GameArt& a) {
    const int w=static_cast<int>(a.width),h=static_cast<int>(a.height);
    std::vector<std::uint8_t> m(static_cast<std::size_t>(w)*h);
    if(a.rgba.size()<m.size()*4) return {};
    for(std::size_t i=0;i<m.size();++i) m[i]=a.rgba[i*4+3]>=96;
    const auto morph=[&](const std::vector<std::uint8_t>& in,int r,bool erode) {
        std::vector<std::uint8_t> out(in.size());
        for(int y=0;y<h;++y) for(int x=0;x<w;++x) {
            bool v=erode;
            for(int dy=-r;dy<=r && v==erode;++dy) for(int dx=-r;dx<=r;++dx) {
                if(dx*dx+dy*dy>r*r+r) continue;
                const int X=x+dx,Y=y+dy;const bool s=X>=0 && Y>=0 && X<w && Y<h && in[static_cast<std::size_t>(Y)*w+X];
                if(erode?!s:s) {v=!erode;break;}
            }
            out[static_cast<std::size_t>(y)*w+x]=v;
        }
        return out;
    };
    const auto largest=[&](const std::vector<std::uint8_t>& in) {
        std::vector<int> label(in.size());std::vector<std::size_t> stack;int best=0,n=0;std::size_t best_size=0;
        for(std::size_t i=0;i<in.size();++i) {
            if(!in[i] || label[i]) continue;
            ++n;label[i]=n;stack.assign(1,i);std::size_t size=0;
            while(!stack.empty()) {
                const auto j=stack.back();stack.pop_back();++size;const int x=static_cast<int>(j%w),y=static_cast<int>(j/w);
                const int nx[4]{x+1,x-1,x,x},ny[4]{y,y,y+1,y-1};
                for(int k=0;k<4;++k) if(nx[k]>=0 && ny[k]>=0 && nx[k]<w && ny[k]<h) {
                    const auto q=static_cast<std::size_t>(ny[k])*w+nx[k];if(in[q] && !label[q]) {label[q]=n;stack.push_back(q);}
                }
            }
            if(size>best_size) {best_size=size;best=n;}
        }
        std::vector<std::uint8_t> out(in.size());for(std::size_t i=0;i<in.size();++i) out[i]=best && label[i]==best;return out;
    };
    auto s=largest(morph(morph(m,2,true),2,false));
    s=morph(s,1,false);for(std::size_t i=0;i<s.size();++i) s[i]=s[i] && m[i];
    s=largest(s);
    std::vector<std::uint8_t> outside(s.size());std::vector<std::size_t> stack;   // holes: whatever the border cannot reach
    for(int y=0;y<h;++y) for(int x=0;x<w;++x) if((x==0 || y==0 || x==w-1 || y==h-1) && !s[static_cast<std::size_t>(y)*w+x]) {
        const auto i=static_cast<std::size_t>(y)*w+x;outside[i]=1;stack.push_back(i);}
    while(!stack.empty()) {
        const auto j=stack.back();stack.pop_back();const int x=static_cast<int>(j%w),y=static_cast<int>(j/w);
        const int nx[4]{x+1,x-1,x,x},ny[4]{y,y,y+1,y-1};
        for(int k=0;k<4;++k) if(nx[k]>=0 && ny[k]>=0 && nx[k]<w && ny[k]<h) {
            const auto q=static_cast<std::size_t>(ny[k])*w+nx[k];if(!s[q] && !outside[q]) {outside[q]=1;stack.push_back(q);}
        }
    }
    for(std::size_t i=0;i<s.size();++i) s[i]=!outside[i];
    return s;
}
// Distance (texels) from each inside texel to the nearest outside one: two chamfer passes (1, 1.414); 0 outside.
inline std::vector<float> inside_distance(const std::vector<std::uint8_t>& m,int w,int h) {
    std::vector<float> d(m.size());constexpr float big=1e6f,diag=1.41421356f;
    for(std::size_t i=0;i<m.size();++i) d[i]=m[i]?big:0.f;
    const auto at=[&](int x,int y) {return x<0 || y<0 || x>=w || y>=h?0.f:d[static_cast<std::size_t>(y)*w+x];};
    for(int y=0;y<h;++y) for(int x=0;x<w;++x) {auto& v=d[static_cast<std::size_t>(y)*w+x];if(v>0) v=std::min({v,at(x-1,y)+1,at(x,y-1)+1,at(x-1,y-1)+diag,at(x+1,y-1)+diag});}
    for(int y=h-1;y>=0;--y) for(int x=w-1;x>=0;--x) {auto& v=d[static_cast<std::size_t>(y)*w+x];if(v>0) v=std::min({v,at(x+1,y)+1,at(x,y+1)+1,at(x+1,y+1)+diag,at(x-1,y+1)+diag});}
    return d;
}

// ---- the wheel's drawing style: pale fill, the lower-left side shaded and hatched, a dark ink edge, ink detail lines
struct Rgb {double r,g,b;};
constexpr Rgb fill_lit{206,220,216},fill_shade{184,198,196},hatch{146,158,160},ink{30,26,27};
// n x n icon; sdf(x,y): signed distance in output texels (negative inside); detail(x,y): an ink line of the drawing there. 4x4 samples per texel.
template<class Sdf,class Detail>
GameArt styled(std::uint32_t n,Sdf sdf,Detail detail,double ink_width=2.4) {
    GameArt out;out.width=out.height=n;out.rgba.assign(static_cast<std::size_t>(n)*n*4,0);
    const double c=n/2.;
    for(std::uint32_t y=0;y<n;++y) for(std::uint32_t x=0;x<n;++x) {
        double r=0,g=0,b=0,a=0;
        for(int sy=0;sy<4;++sy) for(int sx=0;sx<4;++sx) {
            const double px=x+(sx+.5)/4,py=y+(sy+.5)/4,d=sdf(px,py);
            if(!(d<0)) continue;
            Rgb col=fill_lit;
            if(d>-ink_width || detail(px,py)) col=ink;
            else if((px-c)+.6*(py-c)<-.06*n) col=(static_cast<int>(x)+static_cast<int>(y))%3==0?hatch:fill_shade;   // the shadow side, hatched at 45 deg
            r+=col.r;g+=col.g;b+=col.b;a+=1;
        }
        if(a<=0) continue;
        auto* p=&out.rgba[(static_cast<std::size_t>(y)*n+x)*4];
        p[0]=static_cast<std::uint8_t>(std::lround(r/a));p[1]=static_cast<std::uint8_t>(std::lround(g/a));p[2]=static_cast<std::uint8_t>(std::lround(b/a));
        p[3]=static_cast<std::uint8_t>(std::lround(a/16*255));
    }
    return out;
}
// The pistol of a blueprint drawing in the wheel style, n x n (empty when the drawing has no solid part).
inline GameArt pistol_from_blueprint(const GameArt& bp,std::uint32_t n=side,bool legacy=false) {
    const auto m=blueprint_mask(bp);if(m.empty()) return {};
    const int w=static_cast<int>(bp.width),h=static_cast<int>(bp.height);
    int x0=w,x1=-1,y0=h,y1=-1;
    for(int y=0;y<h;++y) for(int x=0;x<w;++x) if(m[static_cast<std::size_t>(y)*w+x]) {x0=std::min(x0,x);x1=std::max(x1,x);y0=std::min(y0,y);y1=std::max(y1,y);}
    if(x1<x0 || x1-x0<8 || y1-y0<8) return {};
    // A real blueprint has a transparent background: the pistol is a solid body in a partly empty drawing. An opaque/wrong
    // bitmap (or an image whose alpha was lost) makes the mask the whole frame; drawing that would fill the slot with a pale
    // square instead of a pistol. Reject it rather than showing foreign content.
    if(!legacy) {
        std::size_t solid{};for(const auto v:m) solid+=v?1u:0u;
        if(!solid || solid>static_cast<std::size_t>(w)*static_cast<std::size_t>(h)*3/5) return {};
        if(x1-x0+1>w*9/10 || y1-y0+1>h*9/10) return {};
    }
    const auto dist=inside_distance(m,w,h);
    const double span=std::max(x1-x0+1,y1-y0+1)*1.04,scale=span/n,cx=(x0+x1+1)/2.,cy=(y0+y1+1)/2.;   // texels of the drawing per output texel
    const auto src=[&](double x,double y,int& X,int& Y) {X=static_cast<int>(std::floor(cx+(x-n/2.)*scale));Y=static_cast<int>(std::floor(cy+(y-n/2.)*scale));return X>=0 && Y>=0 && X<w && Y<h;};
    // the edge lies half a texel outside the first inside texel's centre (chamfer distance 1): a magnified drawing keeps its ink too
    return styled(n,[&](double x,double y) {int X,Y;if(!src(x,y,X,Y)) return 1.;const float d=dist[static_cast<std::size_t>(Y)*w+X];return d>0?-(d-.5)/scale:1.;},
        [&](double x,double y) {   // the drawing's own bright lines (barrel, lock, grip panels)
            int X,Y;if(!src(x,y,X,Y)) return false;const auto* p=&bp.rgba[(static_cast<std::size_t>(Y)*w+X)*4];
            return p[3]>150 && p[0]+p[1]+p[2]>330;});
}

// ---- the slot: plate, ring, icon
// Straight-alpha art blended over a premultiplied float canvas: fitted (centred, aspect kept) into a size x size square.
// mono: recolour from the art's brightness (the ring); mul: multiply the colour (the gold tint inside).
inline void over(std::vector<double>& dst,std::uint32_t n,const GameArt& art,double size,double alpha,Rgb mul={1,1,1},const Rgb* mono=nullptr) {
    if(art.rgba.empty() || !art.width || !art.height) return;
    const double s=size/std::max(art.width,art.height),dw=art.width*s,dh=art.height*s,x0=(n-dw)/2,y0=(n-dh)/2;
    const auto tex=[&](int X,int Y,int ch) {X=std::clamp(X,0,static_cast<int>(art.width)-1);Y=std::clamp(Y,0,static_cast<int>(art.height)-1);
        return art.rgba[(static_cast<std::size_t>(Y)*art.width+X)*4+ch]/255.;};
    for(std::uint32_t y=0;y<n;++y) for(std::uint32_t x=0;x<n;++x) {
        if(x+1<x0 || x>x0+dw+1 || y+1<y0 || y>y0+dh+1) continue;
        const double u=(x+.5-x0)/s-.5,v=(y+.5-y0)/s-.5;const int u0=static_cast<int>(std::floor(u)),v0=static_cast<int>(std::floor(v));
        const double fu=u-u0,fv=v-v0;double p[4]{};   // bilinear in premultiplied space (no dark fringes)
        for(int k=0;k<4;++k) {
            const int X=u0+(k&1),Y=v0+(k>>1);const double wt=((k&1)?fu:1-fu)*((k>>1)?fv:1-fv);
            if(X<0 || Y<0 || X>=static_cast<int>(art.width) || Y>=static_cast<int>(art.height)) continue;
            const double a=tex(X,Y,3)*wt;p[0]+=tex(X,Y,0)*a;p[1]+=tex(X,Y,1)*a;p[2]+=tex(X,Y,2)*a;p[3]+=a;
        }
        if(p[3]<=0) continue;
        if(mono) {const double l=std::max({p[0],p[1],p[2]})/p[3];p[0]=mono->r/255*l*p[3];p[1]=mono->g/255*l*p[3];p[2]=mono->b/255*l*p[3];}
        p[0]*=mul.r;p[1]*=mul.g;p[2]*=mul.b;
        for(double& c:p) c*=alpha;
        double* d=&dst[(static_cast<std::size_t>(y)*n+x)*4];
        for(int k=0;k<4;++k) d[k]=p[k]+d[k]*(1-p[3]);
    }
}
constexpr Rgb ring_cream{237,227,209},ring_gold{255,204,92};
struct Art {const GameArt* plate{};const GameArt* ring{};const GameArt* icon{};};
inline bool complete(const GameArt* a) noexcept {return a && a->width && a->height && a->rgba.size()>=static_cast<std::size_t>(a->width)*a->height*4;}
// Extracted slot art must be the expected key (size) and have a transparent background. A wrong/mis-extracted bitmap (a
// full-screen UI frame or an opaque square) would otherwise be shown as the icon's content.
inline bool art_expected(const GameArt* a,std::uint32_t w,std::uint32_t h,double min_transparent) noexcept {
    if(!complete(a) || a->width!=w || a->height!=h) return false;
    std::size_t clear{};const std::size_t count=static_cast<std::size_t>(w)*h;
    for(std::size_t i=0;i<count;++i) if(a->rgba[i*4+3]<64) ++clear;
    return std::isfinite(min_transparent) && static_cast<double>(clear)/static_cast<double>(count)>=min_transparent;
}
// The slot image at full strength (game_xr scales its alpha by the hint's strength on the approach). inside: the gold ring and a warm icon.
// Written into out (64 KB: keep it off small thread stacks). False (and out empty) without all three pieces of art: no icon.
inline bool compose(Image& out,HintIcon icon,bool inside,const Art& art,bool legacy=false) {
    out.fill(0);
    if(!complete(art.plate) || !complete(art.ring) || !complete(art.icon)) return false;
    constexpr std::uint32_t n=side;std::vector<double> c(static_cast<std::size_t>(n)*n*4);
    const Rgb& tint=inside?ring_gold:ring_cream;
    over(c,n,*art.plate,n*132./136,.8);
    over(c,n,*art.ring,n,inside?1.:.85,{1,1,1},&tint);
    const double fill=icon==HintIcon::gun?.7:.62;   // the pistol lies diagonally: a little larger to weigh the same
    over(c,n,*art.icon,n*fill,1,inside?Rgb{1,.86,.5}:Rgb{1,1,1});
    for(std::size_t i=0;i<static_cast<std::size_t>(n)*n;++i) {
        const double a=c[i*4+3];if(a<=1e-6) continue;
        for(int k=0;k<3;++k) out[i*4+k]=static_cast<std::uint8_t>(std::lround(std::clamp(c[i*4+k]/a,0.,1.)*255));
        out[i*4+3]=static_cast<std::uint8_t>(std::lround(std::clamp(a,0.,1.)*255));
    }
    // The wheel's slot is a disc with transparent corners. Opaque corners mean the plate/icon art is not the expected
    // cutout (e.g. a full-screen or opaque-background image); draw nothing rather than a solid rectangle over the view.
    if(!legacy) {
        const auto corner_alpha=[&](std::uint32_t x,std::uint32_t y) {return out[(static_cast<std::size_t>(y)*n+x)*4+3];};
        if(corner_alpha(0,0)>32 || corner_alpha(n-1,0)>32 || corner_alpha(0,n-1)>32 || corner_alpha(n-1,n-1)>32) {
            out.fill(0);return false;
        }
    }
    return true;
}
// The image shown: the composed slot with its alpha scaled by the hint's strength (1 inside).
inline void with_strength(Image& img,float strength) {
    const double k=std::clamp(static_cast<double>(strength),0.,1.);if(k>=1) return;
    for(std::size_t i=3;i<img.size();i+=4) img[i]=static_cast<std::uint8_t>(std::lround(img[i]*k));
}
} // namespace d2vr::slot_icon
