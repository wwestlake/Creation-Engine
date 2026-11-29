#include "engine/vr_gameplay.h"
#include <cmath>
#include <iostream>

namespace v=ce::engine::vr;
namespace
{
bool near(float a,float b) { return std::abs(a-b)<0.0005f; }
}

int main()
{
    v::GameplaySettings settings;
    settings.seated=true;
    settings.height=1.52f;
    settings.select=v::Button::primary;
    v::Rig rig;
    rig.configure(settings);
    v::FrameState frame;
    frame.headTracked=true;
    frame.head={{.12f,.75f,.08f},{}};
    auto& left=frame.leftController;
    left.connected=left.gripTracked=true;
    left.pose={{.2f,.6f,-.2f},{}};
    left.gripPose={{.1f,.62f,-.18f},{}};
    left.thumbstick={0,1,0};
    auto& right=frame.rightController;
    right.connected=true;
    auto state=rig.update(frame,{12,0,-6},0,.02f);
    if (!state.active || !near(state.tracking.head.position.y,1.52f) ||
        !near(state.tracking.head.position.x,12) || !near(state.movement.z,-1) ||
        !state.tracking.grip[0] || !near(state.tracking.grip[0]->position.x,11.98f)) return 1;

    frame.head.position.x+=.2f;
    state=rig.update(frame,{16,0,-6},0,.02f);
    if (!near(state.tracking.head.position.x,16.2f)) return 2;
    right.thumbstick.x=.9f;
    left.primaryPressed=true;
    state=rig.update(frame,{16,0,-6},0,.02f);
    if (!near(state.origin.yaw,-35*v::radians) || !state.selectPressed[0] ||
        !near(state.tracking.head.position.x,16.2f)) return 3;
    state=rig.update(frame,{16,0,-6},0,.02f);
    if (!near(state.origin.yaw,-35*v::radians) || state.selectPressed[0]) return 4;
    frame.headTracked=false;
    state=rig.update(frame,{16,0,-6},0,.02f);
    if (state.active || state.tracking.headValid || state.tracking.aim[0]) return 5;
    frame.headTracked=true;
    ++frame.referenceSpaceGeneration;
    right.thumbstick.x=0;
    state=rig.update(frame,{16,0,-6},0,.02f);
    if (!state.active || state.selectPressed[0] || !near(state.tracking.head.position.x,16)) return 6;
    frame.head.position.x+=.3f;
    rig.recenter();
    state=rig.update(frame,{16,0,-6},0,.02f);
    if (!near(state.tracking.head.position.x,16) || !near(state.origin.yaw,0)) return 7;
    if (v::ValidPose({{0,0,0},{0,0,0,0}})) return 8;
    std::cout << "VR tracking, action mapping, snap pivot, region continuity and recovery passed\n";
}
