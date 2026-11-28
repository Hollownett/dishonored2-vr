// The empty hand's rest pose (finger_ik.hpp finger_rest_degrees, 2026-11-28: CyberpunkVRPort's recorded rest grip): an open hand in the air is
// drawn in it, each joint closes from it to the fist without a step back, a palm on a surface fades it to v1523's relaxed floor, a contact still
// caps it, no_rest_pose is v1523 exactly, and the real rigs' contact result carries the hand's side.
#include "../src/finger_ik.hpp"
#include "../src/full_body_driver.hpp"
#include "../src/hand_bind.hpp"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <string>
namespace r=d2vr::rig;
namespace {
constexpr double deg=3.14159265358979323846/180;
bool near(double a,double b,double tol=1e-6) {return std::abs(a-b)<=tol;}
// The player's real arm, as dxgi_probe's refresh_finger_geometry builds it (tests/finger_ik_check.cpp real_hand).
r::HandGeometry real_geometry(bool right,unsigned rest_side,d2vr::WorldTrackedPose& palm) {
    namespace fb=d2vr::fullbody;
    const auto sk=fb::skeleton(right?fb::data::kRightArm:fb::data::kLeftArm);
    const std::string side=right?"right_":"left_";
    std::array<r::Transform,69> bind{};r::ArmHierarchy parents{};parents.fill(0);r::FingerChains chains{};
    for(unsigned j=0;j<69;++j) {bind[j]=fb::to_transform(sk.bind[j]);parents[j]=static_cast<std::int16_t>(sk.parent[j]);}
    const char* digits[5]={"thumb","index","medium","ring","pinky"};
    for(unsigned f=0;f<5;++f) for(unsigned s=0;s<3;++s) chains[f][s]=static_cast<unsigned>(sk.find(side+digits[f]+"_0"+std::to_string(s+(f?2:1))+"_jnt"));
    const auto wrist=static_cast<unsigned>(sk.find(side+"wrist_jnt"));
    std::array<r::Transform,4> knuckles{};for(unsigned i=0;i<4;++i) knuckles[i]=bind[chains[i+1][0]];
    const auto grip=r::hand_bind_grip(bind[wrist],knuckles);
    const r::HandJoints helpers{static_cast<unsigned>(sk.find(side+"helper_underwrist_jnt")),static_cast<unsigned>(sk.find(side+"helper_upperwrist_jnt"))};
    palm={r::position(grip),{r::column(grip,0),r::column(grip,1),r::column(grip,2)}};
    return r::hand_geometry(bind,parents,chains,helpers,wrist,grip,rest_side);
}
}
int main() {
    const std::array<float,5> open{};
    for(unsigned side=0;side<2;++side) {
        // 1. In the air, an open hand is drawn exactly in its hand's rest pose (the want path is below it at every joint).
        auto c=r::free_curls();c.rest_side=side;
        const auto drawn=r::finger_want_angles(c,open);
        for(unsigned f=0;f<5;++f) for(unsigned s=0;s<3;++s) assert(near(drawn[f][s],r::finger_rest_degrees[side][f][s]*deg,1e-5));
        // 2. Closing (one squeeze for the whole hand: the thumb folds onto the fingers): every joint grows with it, never below the rest pose,
        // and ends at the fist path.
        for(unsigned f=0;f<5;++f) {
            std::array<double,3> last{};for(unsigned s=0;s<3;++s) last[s]=r::finger_rest_degrees[side][f][s]*deg;
            for(int i=0;i<=20;++i) {
                std::array<float,5> w{};w.fill(static_cast<float>(i/20.));
                const auto a=r::finger_want_angles(c,w);
                for(unsigned s=0;s<3;++s) {assert(a[f][s]>=last[s]-1e-6);last[s]=a[f][s];}   // (float angles)
            }
            const auto fist=r::finger_angles(f,1.);for(unsigned s=0;s<3;++s) assert(near(last[s],fist[s],1e-6));
        }
        // 3. The palm flat on a surface (G3 open at its full share): v1523's relaxed floor, so the hand lies flat as before.
        auto flat=c;flat.open=r::resting_open_share;
        assert(near(r::rest_air(flat),0.));
        const auto on=r::finger_want_angles(flat,open);
        for(unsigned f=1;f<5;++f) {const auto relaxed=r::finger_angles(f,r::relaxed_share);for(unsigned s=0;s<3;++s) assert(near(on[f][s],relaxed[s],1e-6));}
        // 4. A contact still caps the rest pose: a finger stopped at 10 degrees per joint is drawn at 10 degrees (a joint resting below that, as is).
        const std::array<float,3> stop{static_cast<float>(10*deg),static_cast<float>(10*deg),static_cast<float>(10*deg)};
        for(unsigned f=0;f<5;++f) {const auto a=r::finger_free_pose_angles(side,f,0.,stop);for(unsigned s=0;s<3;++s) assert(near(a[s],std::min(10.,r::finger_rest_degrees[side][f][s])*deg,1e-6));}
        // 5. The real arm: the contact result carries the geometry's side, and the drawn open hand is that hand's rest pose.
        d2vr::WorldTrackedPose palm{};
        const auto g=real_geometry(side==1,side,palm);
        assert(g.rest_side==side);
        r::FingerIkState state{};
        const auto contact=r::finger_contact(g,palm,nullptr,0,0,state,1.f,r::finger_solve_all,&open);
        assert(contact.rest_side==side);
        const auto shown=r::finger_drawn_pose(g,contact,open);
        for(unsigned f=1;f<5;++f) for(unsigned s=0;s<3;++s) assert(near(shown[f][s],r::finger_rest_degrees[side][f][s]*deg,1e-5));
        std::printf("side %u: open hand in the rest pose, closes monotonically to the fist, flat on a surface = v1523, contact caps it, real rig carries side %u\n",side,contact.rest_side);
    }
    // 6. no_rest_pose is v1523 exactly: the path at max(want, relaxed_share), capped by the pose.
    for(unsigned f=0;f<5;++f) for(int i=0;i<=20;++i) {
        const double w=i/20.;const std::array<float,3> cap{2.f,static_cast<float>(40*deg),2.f};
        const auto now=r::finger_free_pose_angles(r::no_rest_pose,f,w,cap);const auto old=r::finger_pose_angles(f,std::max(w,static_cast<double>(r::relaxed_share)),cap);
        for(unsigned s=0;s<3;++s) assert(near(now[s],old[s],1e-12));
    }
    auto legacy=r::free_curls();
    const auto old_open=r::finger_want_angles(legacy,open);
    for(unsigned f=0;f<5;++f) {const auto relaxed=r::finger_angles(f,r::relaxed_share);for(unsigned s=0;s<3;++s) assert(near(old_open[f][s],relaxed[s],1e-6));}
    std::printf("no_rest_pose: v1523's relaxed floor exactly\n");
    std::printf("finger_rest_check: ok\n");
    return 0;
}
