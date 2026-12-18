// v1080 real prop shapes (src/prop_hull.hpp): hull planes and signed distance, the own frame, the slab pieces and their sections, the database key
// against the launcher's (launcher/PropShapes.cs, the book's real Havok hull), and the pinch seat on a thin handle (finger_sphere.hpp natural_seat).
#include "../src/finger_sphere.hpp"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>
using d2vr::Vec3;
namespace r=d2vr::rig;
static bool near(double a,double b,double t=1e-6) {return std::abs(a-b)<=t;}
int main() {
    // a 20 x 10 x 4 cm box, turned and moved in its body frame: 6 planes, exact distances, its own frame back
    const Vec3 c{.1,-.2,.05};const double s=std::sqrt(.5);const Vec3 ex{s,s,0},ey{-s,s,0},ez{0,0,1};
    std::vector<Vec3> box;for(int i=-1;i<=1;i+=2) for(int j=-1;j<=1;j+=2) for(int k=-1;k<=1;k+=2) box.push_back(c+ex*(.1*i)+ey*(.05*j)+ez*(.02*k));
    const auto h=d2vr::build_hull(box,.01);assert(h && h->solid && h->planes.size()==6);
    assert(near(h->half.x,.11) && near(h->half.y,.06) && near(h->half.z,.03));       // radius included
    assert(near(h->distance(h->to_own(c)),-.03));                                    // the centre: the thinnest half deep
    assert(near(h->distance(h->to_own(c+ez*.05)),.02));                             // 3 cm off the face (2 cm out of the radius)
    assert(near(std::abs(d2vr::dot(h->axes[0],ex)),1,1e-9));
    assert(near(h->support({0,0,1}),.03));
    const auto sec=h->section(0);assert(sec && near(sec->hy,.06) && near(sec->hz,.03));
    // a sphere (one vertex) and a capsule (two): exact
    const auto ball=d2vr::build_hull({{.1,.2,.3}},.05);assert(ball && !ball->solid && near(ball->distance(ball->to_own({.1,.2,.4})),.05));
    const auto cap=d2vr::build_hull({{0,0,0},{.2,0,0}},.03);assert(cap && !cap->solid && near(cap->half.x,.13) && near(cap->distance(cap->to_own({.1,.05,0})),.02));
    // the key the launcher wrote for book_01's Havok hull (artifacts/prop-meshes/keys.txt: 0x07e0c36ef067ea03)
    const std::vector<Vec3> book{{0.14094177,0.11311249,0.045188155},{0.14094177,-0.11311249,0.045188155},{0.14094177,0.11311249,0.010000002},
        {-0.14094183,0.11311249,0.045188155},{0.14094177,-0.11311249,0.010000002},{-0.14094183,0.11311249,0.010000002},
        {-0.14094183,-0.11311249,0.045188155},{-0.14094183,-0.11311249,0.010000002}};
    assert(d2vr::hull_key(book)==0x07e0c36ef067ea03ull);
    // a spoon-like cloud: an 11 cm handle 1.2 x 0.4 cm, a 6 x 4 x 1.5 cm bowl; pieces along it, the handle's section thin
    std::vector<Vec3> spoon;
    for(double x=-.1;x<=.01;x+=.005) for(int j=-1;j<=1;j+=2) for(int k=-1;k<=1;k+=2) spoon.push_back({x,.006*j,.002*k});
    for(double a=0;a<6.283;a+=.3) for(int k=-1;k<=1;k+=2) spoon.push_back({.04+.03*std::cos(a),.02*std::sin(a),.0075*k});
    const auto ps=d2vr::build_prop_shape(spoon,0,true);assert(ps && ps->pieces.size()>=3 && ps->pieces.size()<=d2vr::prop_max_pieces);
    const double handle_x=ps->whole.to_own({-.06,0,0}).x;const auto hs=ps->section(handle_x);
    assert(hs && std::min(hs->hy,hs->hz)<=r::seat_pinch_thin && std::max(hs->hy,hs->hz)<=r::seat_pinch_wide);
    const auto bs=ps->section(ps->whole.to_own({.04,0,0}).x);assert(bs && std::max(bs->hy,bs->hz)>r::seat_pinch_wide);
    // the natural seat pinches it by the handle (the centre line at the pinch point), and lays it in the palm by the bowl
    d2vr::WorldTrackedPose body{};body.basis={Vec3{1,0,0},Vec3{0,1,0},Vec3{0,0,1}};
    const Vec3 n{0,0,1},fw{0,1,0},skin{-.06,0,-.004};const d2vr::NativeGrabBounds b{{-1,-1,-1},{1,1,1}};
    bool pinch=false;const auto seat=r::natural_seat(body,b,skin,fw,n,&*ps,&pinch);assert(seat && pinch);
    const Vec3 grip=skin+fw*r::seat_pinch_reach+n*r::seat_pinch_lift,on=seat->position+seat->basis[0]*-.06; // the handle point that was taken
    assert(d2vr::length(on-grip)<.01);
    // v1082 grip map: taken by its bowl, it slides to its handle span and is pinched there too (v1080 laid it in the palm by the bowl)
    pinch=false;const auto bowl=r::natural_seat(body,b,{.04,0,-.0075},fw,n,&*ps,&pinch);assert(bowl && pinch);
    {const Vec3 taken=Vec3{.04,0,-.0075}+fw*r::seat_pinch_reach+n*r::seat_pinch_lift;const double along=ps->whole.to_own(d2vr::grab_local(*bowl,taken-bowl->position)).x;assert(along>=ps->grip.x0-1e-6 && along<=ps->grip.x1+1e-6);}
    // the pieces as contact shapes: valid, and the fingers meet the handle's surface (2 mm thick half) above its centre line
    std::array<r::HeldShape,d2vr::prop_max_pieces> got{};const unsigned count=r::prop_grip_shapes(body,*ps,got.data(),static_cast<unsigned>(got.size()));
    assert(count==ps->pieces.size());double d=1e9;for(unsigned i=0;i<count;++i) {r::require_shape(got[i]);d=std::min(d,r::shape_distance(got[i],{-.06,0,.012}));}
    assert(near(d,.01,1e-3));
    // v1082 compounds: the bottle's two hulls (its neck and body, bottle_01.lwo.hkt._100_100_100.10.hkx) give the key the launcher wrote
    // (artifacts/prop-meshes/keys.txt, PropShapes.CompoundKey), in either order and with Havok's padding on a child
    std::vector<Vec3> neck{{0.014096318,0.011822495,0.31633687},{0.014096318,-0.0118221855,0.31633687},{0.014096318,0.011822495,0.2153992},{-0.014096318,0.011822495,0.31633687},
        {0.014096318,-0.0118221855,0.2153992},{-0.014096318,0.011822495,0.2153992},{-0.014096318,-0.0118221855,0.31633687},{-0.014096318,-0.0118221855,0.2153992}};
    const std::vector<Vec3> body_hull{{0.031198787,0.040871885,0.20197116},{0.031198787,-0.04087158,0.20197116},{0.031198787,0.040871885,0.00999999},{-0.031198787,0.040871885,0.20197116},
        {0.031198787,-0.04087158,0.00999999},{-0.031198787,0.040871885,0.00999999},{-0.031198787,-0.04087158,0.20197116},{-0.031198787,-0.04087158,0.00999999}};
    const auto k1=d2vr::hull_key(d2vr::hull_unpadded(neck)),k2=d2vr::hull_key(d2vr::hull_unpadded(body_hull));
    assert(d2vr::compound_key({k1,k2})==0xd62581342ac8b80cull && d2vr::compound_key({k2,k1})==0xd62581342ac8b80cull);
    {auto padded=body_hull;padded.push_back(padded.back());padded.push_back(padded.back());assert(d2vr::hull_key(d2vr::hull_unpadded(padded))==k2);}
    // v1082 grip map (prop_grip): the spoon is pinched by its handle, a bottle-like bar is held anywhere along it, a book lies flat, a skull is a ball
    {const double hx=ps->whole.to_own({-.06,0,0}).x,bx=ps->whole.to_own({.04,0,0}).x;assert(ps->grip.kind==d2vr::GripKind::pinch && ps->grip.span && hx>=ps->grip.x0 && hx<=ps->grip.x1 && (bx<ps->grip.x0 || bx>ps->grip.x1));}
    {std::vector<Vec3> stick;for(double z=0;z<=.3;z+=.01) for(double a=0;a<6.283;a+=.4) stick.push_back({.015*std::cos(a),.015*std::sin(a),z});   // a candlestick: anywhere along it
     const auto st=d2vr::build_prop_shape(stick,0,true);assert(st && st->grip.kind==d2vr::GripKind::power && st->grip.span && st->grip.x1-st->grip.x0>.25);
     std::vector<Vec3> bottle;for(double z=0;z<=.3;z+=.01) for(double a=0;a<6.283;a+=.4) {const double rr=z<.2?.035:.012;bottle.push_back({rr*std::cos(a),rr*std::sin(a),z});}
     const auto bt=d2vr::build_prop_shape(bottle,0,true);assert(bt && bt->grip.kind==d2vr::GripKind::power && bt->grip.span && bt->grip.x1-bt->grip.x0>.25);   // a bottle: anywhere, body or neck
     std::vector<Vec3> jug;for(double z=0;z<=.3;z+=.01) for(double a=0;a<6.283;a+=.4) {const double rr=z<.2?.07:.012;jug.push_back({rr*std::cos(a),rr*std::sin(a),z});}
     const auto jg=d2vr::build_prop_shape(jug,0,true);assert(jg && jg->grip.kind==d2vr::GripKind::power && jg->grip.span && jg->grip.x1-jg->grip.x0<.11);   // a 14 cm jug: by its neck
     const double nx=jg->whole.to_own({0,0,.25}).x;assert(nx>=jg->grip.x0 && nx<=jg->grip.x1);}
    {const auto bk=d2vr::build_prop_shape(box,0,true);assert(bk && bk->grip.kind==d2vr::GripKind::flat);}   // the 20 x 10 x 4 cm box above
    {std::vector<Vec3> skull;for(double a=0;a<6.283;a+=.3) for(double e=-1.4;e<=1.4;e+=.3) skull.push_back({.09*std::cos(a)*std::cos(e),.075*std::sin(a)*std::cos(e),.1*std::sin(e)});
     const auto sk=d2vr::build_prop_shape(skull,0,true);assert(sk && sk->grip.kind==d2vr::GripKind::ball);}
    // v1781 prop-hull cache and diagnostics gate. A new Havok shape pointer for a model instance is not new geometry: the built
    // hull is reused by its geometry key instead of rerunning the O(n^3) plane and slab build, and an identical instance adds no
    // duplicate line to prop-hulls.jsonl. The lab dump is written only when prop_hull_dump is enabled (diagnostics on).
    {
        struct Memory {
            std::vector<unsigned char> bytes;
            bool read(std::uintptr_t address,void* data,std::size_t size) const {
                if(address<0x10000000u || address-0x10000000u+size>bytes.size()) return false;
                std::memcpy(data,bytes.data()+(address-0x10000000u),size);return true;
            }
            void put(std::uintptr_t address,const void* data,std::size_t size) {
                std::memcpy(bytes.data()+(address-0x10000000u),data,size);
            }
        } memory;
        memory.bytes.assign(0x20000,0);
        auto shape=[&](std::uintptr_t at,const std::vector<Vec3>& vertices,float radius) {
            const std::uintptr_t vtable=0x10003000u+at;std::uint32_t head=1u<<16,rel=(16u<<16)|static_cast<std::uint32_t>(vertices.size());
            memory.put(at,&vtable,sizeof vtable);memory.put(at+0x20,&head,sizeof head);const unsigned char dispatch=2;memory.put(at+0x24,&dispatch,sizeof dispatch);
            memory.put(at+0x28,&radius,sizeof radius);memory.put(at+0x40,&rel,sizeof rel);
            for(std::size_t i=0;i<vertices.size();++i) {const std::array<float,4> p{{static_cast<float>(vertices[i].x),static_cast<float>(vertices[i].y),static_cast<float>(vertices[i].z),0}};memory.put(at+0x50+i*16,p.data(),sizeof p);}
        };
        auto record=[&](std::uintptr_t at,std::uintptr_t shape_ptr) {memory.put(at+0x60,&shape_ptr,sizeof shape_ptr);};
        const std::uintptr_t base=0x10000000u,s1=0x10001000u,s2=0x10001400u,s3=0x10001800u,r1=0x10002000u,r2=0x10002100u,r3=0x10002200u;
        const std::vector<Vec3> hull{{-.05,0,0},{.05,0,0},{0,-.03,0},{0,.03,0},{0,0,-.02},{0,0,.02},{.05,.03,0},{- .05,-.03,0}};
        shape(s1,hull,.01f);shape(s2,hull,.01f);shape(s3,hull,.02f);record(r1,s1);record(r2,s2);record(r3,s3);
        auto reader=[&](std::uintptr_t address,void* data,std::size_t size) {return memory.read(address,data,size);};
        const auto dump=std::filesystem::temp_directory_path()/L"d2vr-prop-hull-check.jsonl";std::error_code ec;std::filesystem::remove(dump,ec);
        d2vr::prop_hull_dump=dump;
        const auto before=d2vr::prop_hull_stats.built.load();
        const auto* a=d2vr::prop_hull(reader,base,r1);assert(a && a->mesh==false && d2vr::prop_hull_stats.built.load()==before+1);
        const auto* b_shape=d2vr::prop_hull(reader,base,r2);assert(b_shape==a && d2vr::prop_hull_stats.built.load()==before+1);  // new shape pointer, same geometry
        const auto* again=d2vr::prop_hull(reader,base,r1);assert(again==a && d2vr::prop_hull_stats.built.load()==before+1); // same shape pointer
        const auto* wider=d2vr::prop_hull(reader,base,r3);assert(wider && wider!=a && d2vr::prop_hull_stats.built.load()==before+2); // radius is part of the key
        {std::ifstream lines(dump);const auto bytes=std::string(std::istreambuf_iterator<char>(lines),std::istreambuf_iterator<char>());
         assert(std::count(bytes.begin(),bytes.end(),'\n')==2);}
        d2vr::prop_hull_dump.clear();std::filesystem::remove(dump,ec);
    }
    std::puts("prop_hull_check: ok");
    return 0;
}
