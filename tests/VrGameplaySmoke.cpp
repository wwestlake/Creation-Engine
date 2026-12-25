#include "engine/vr_gameplay.h"
#include "engine/vr_teleport.h"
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
    settings.accelerationTime=0;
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
        !near(state.tracking.head.position.x,12) || !near(state.movement.z,-settings.moveSpeed) ||
        !state.tracking.grip[0] || !near(state.tracking.grip[0]->position.x,11.98f)) return 1;

    frame.head.position.x+=.2f;
    state=rig.update(frame,{16,0,-6},0,.02f);
    if (!near(state.tracking.head.position.x,16)) return 2;   // the 4 m anchor jump is a placement: view over the body
    right.thumbstick.x=.9f;
    left.primaryPressed=true;
    state=rig.update(frame,{16,0,-6},0,.02f);
    if (!near(state.origin.yaw,-30*v::radians) || !state.selectPressed[0] ||
        !near(state.tracking.head.position.x,16)) return 3;
    state=rig.update(frame,{16,0,-6},0,.02f);
    if (!near(state.origin.yaw,-30*v::radians) || state.selectPressed[0]) return 4;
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
    // Stick response: deadzone, curve, acceleration and deceleration, snap threshold and cooldown, smooth-turn deadzone.
    if (v::StickResponse(.19f,.2f,1.6f)!=0 || !near(v::StickResponse(1,.2f,1.6f),1) ||
        !near(v::StickResponse(.6f,.2f,2),.25f)) return 9;
    v::GameplaySettings tuned;
    tuned.moveSpeed=2; tuned.moveDeadzone=.2f; tuned.moveCurve=1; tuned.accelerationTime=.5f; tuned.decelerationTime=.25f;
    tuned.snapThreshold=.75f; tuned.snapCooldown=.3f; tuned.turnDegrees=45;
    rig.configure(tuned);
    left.thumbstick={0,.15f,0};
    right.thumbstick={.7f,0,0};
    state=rig.update(frame,{0,0,0},0,.05f);
    if (v::Length(state.movement)!=0 || !near(state.origin.yaw,0)) return 10;  // inside the deadzone, below the snap threshold
    left.thumbstick={0,1,0};
    state=rig.update(frame,{0,0,0},0,.05f);
    if (!near(state.movement.z,-.2f)) return 11;                               // 2 m/s over 0.5 s: 0.2 m/s after 0.05 s
    for (int i=0;i<12;++i) state=rig.update(frame,{0,0,0},0,.05f);
    if (!near(state.movement.z,-2)) return 12;                                 // reaches and holds moveSpeed
    left.thumbstick={0,0,0};
    state=rig.update(frame,{0,0,0},0,.05f);
    if (!near(state.movement.z,-1.6f)) return 13;                              // 2 m/s over 0.25 s: loses 0.4 m/s per 0.05 s
    right.thumbstick={.8f,0,0};
    state=rig.update(frame,{0,0,0},0,.05f);
    const auto snapped=state.origin.yaw;
    if (!near(snapped,-45*v::radians)) return 14;
    right.thumbstick={.2f,0,0};
    state=rig.update(frame,{0,0,0},0,.05f);
    right.thumbstick={.8f,0,0};
    state=rig.update(frame,{0,0,0},0,.05f);
    if (!near(state.origin.yaw,snapped)) return 15;                            // re-armed but still cooling down
    right.thumbstick={.2f,0,0};
    for (int i=0;i<6;++i) state=rig.update(frame,{0,0,0},0,.05f);
    right.thumbstick={.8f,0,0};
    state=rig.update(frame,{0,0,0},0,.05f);
    if (!near(state.origin.yaw,-90*v::radians)) return 16;
    tuned.snap=false; tuned.turnRate=60; tuned.turnDeadzone=.25f; tuned.turnCurve=1;
    rig.configure(tuned);
    right.thumbstick={.2f,0,0};
    state=rig.update(frame,{0,0,0},0,.05f);
    const auto still=state.origin.yaw;
    state=rig.update(frame,{0,0,0},0,.05f);
    if (!near(state.origin.yaw,still)) return 17;                              // smooth turn ignores the deadzone
    right.thumbstick={1,0,0};
    state=rig.update(frame,{0,0,0},0,.05f);
    if (!near(state.origin.yaw,still-3*v::radians)) return 18;                 // 60 deg/s for 0.05 s
    // The turning stick scrolls a pointed-at list on its Y axis while it is not turning; the moving stick never scrolls.
    v::GameplaySettings scrolling;
    scrolling.pointerHand=v::Hands::both; scrolling.snap=false; scrolling.turnDeadzone=.25f;
    rig.configure(scrolling);
    left.thumbstick={0,0,0}; right.thumbstick={0,1,0};
    state=rig.update(frame,{0,0,0},0,.05f);
    if (state.scroll[1]!=1) return 90;
    right.thumbstick={1,1,0};
    state=rig.update(frame,{0,0,0},0,.05f);
    if (state.scroll[1]!=0) return 91;
    left.thumbstick={0,1,0}; right.thumbstick={0,0,0};
    state=rig.update(frame,{0,0,0},0,.05f);
    if (state.scroll[0]!=0) return 92;
    // One-stick movement on the right hand, left-hand pointer, and the system menu button.
    v::GameplaySettings handed;
    handed.moveHand=v::Hand::right; handed.moveTurns=true; handed.pointerHand=v::Hands::left;
    handed.snap=false; handed.turnRate=60; handed.turnDeadzone=0; handed.turnCurve=1;
    handed.accelerationTime=0; handed.decelerationTime=0; handed.moveCurve=1; handed.moveDeadzone=0;
    rig.configure(handed);
    left.thumbstick={1,0,0}; right.thumbstick={0,1,0};
    left.selectPressed=right.selectPressed=false; left.menuPressed=false;
    state=rig.update(frame,{0,0,0},0,.05f);
    if (!near(state.movement.z,-handed.moveSpeed) || !near(state.movement.x,0) || !near(state.origin.yaw,0)) return 19;
    right.thumbstick={1,0,0};
    state=rig.update(frame,{0,0,0},0,.05f);
    if (!near(state.origin.yaw,-3*v::radians) || !near(v::Length(state.movement),0)) return 20;   // right X turns, no strafe
    left.selectPressed=true; right.selectPressed=true;
    state=rig.update(frame,{0,0,0},0,.05f);
    if (!state.selectPressed[0] || state.selectPressed[1] || !state.pointing[0] || state.pointing[1]) return 21;
    if (state.scroll[1]!=0) return 22;                                                         // the moving stick never scrolls
    left.menuPressed=true;
    state=rig.update(frame,{0,0,0},0,.05f);
    if (!state.menuPressed) return 23;
    state=rig.update(frame,{0,0,0},0,.05f);
    if (state.menuPressed) return 24;                                                          // one press, one toggle
    // Room scale (standing): the view is the body's eyes. Calibrated with the head away from the stage centre (the
    // 2026-12-14 Quest 2 report), the view starts over the body; a physical step moves the view and the body follows it;
    // a server placement re-places the view; a wall holds the view within reach of the body.
    {
        v::GameplaySettings standing;
        standing.accelerationTime=0; standing.decelerationTime=0;
        v::Rig room;
        room.configure(standing);
        v::FrameState stage;
        stage.headTracked=stage.floorOrigin=true;
        stage.head={{.6f,1.7f,-.7f},{}};
        ce::engine::Vec3 body{10,0,5};
        auto s=room.update(stage,body,0,.02f);
        if (!near(s.tracking.head.position.x,10) || !near(s.tracking.head.position.z,5) || !near(s.tracking.head.position.y,1.7f)
            || v::Length(s.follow)!=0) return 25;
        stage.head.position.x+=.3f;                                   // one step to the right
        s=room.update(stage,body,0,.02f);
        if (!near(s.tracking.head.position.x,10.3f) || s.follow.x<=0) return 26;
        for (int i=0;i<300 && v::Length(s.follow)>0;++i) {           // the body walks under the head (as the server moves it)
            body=v::Add(body,v::Scale(s.follow,.02f));
            s=room.update(stage,body,0,.02f);
            if (!near(s.tracking.head.position.x,10.3f)) return 27;   // the view itself stays where the head is
        }
        if (std::abs(body.x-10.3f)>.031f || v::Length(s.follow)!=0) return 28;
        body={40,0,40};                                               // a server placement (teleport, scene change)
        s=room.update(stage,body,0,.02f);
        if (!near(s.tracking.head.position.x,40) || !near(s.tracking.head.position.z,40)) return 29;
        stage.head.position.z-=2.0f;                                  // walks into a wall: the body does not move
        for (int i=0;i<10;++i) s=room.update(stage,body,0,.02f);
        if (std::abs(v::Length(v::Subtract({s.tracking.head.position.x,0,s.tracking.head.position.z},body))-.45f)>.001f) return 30;
    }
    // The second face button (Touch Y / right B) is its own button; it can be bound to any command.
    {
        v::ControllerState pad;
        pad.connected=true;
        pad.secondaryPressed=true;
        if (!v::Pressed(pad,v::Button::secondary) || v::Pressed(pad,v::Button::primary) || v::Pressed(pad,v::Button::menu)) return 40;
    }
    // Controller-relative heading: a controller pointing straight down has no stable yaw, so the heading falls back to the
    // grip, then holds the last good controller heading, instead of swinging.
    {
        v::GameplaySettings aimed;
        aimed.heading=v::Heading::controller; aimed.accelerationTime=0; aimed.decelerationTime=0; aimed.moveCurve=1; aimed.moveDeadzone=0;
        aimed.roomScale=false;
        v::Rig walker;
        walker.configure(aimed);
        v::FrameState walking;
        walking.headTracked=true;
        walking.head={{0,1.6f,0},{}};
        auto& hand=walking.leftController;
        hand.connected=hand.gripTracked=true;
        hand.thumbstick={0,1,0};
        hand.pose={{0,1,-.2f},v::Yaw(90*v::radians)};
        hand.gripPose=hand.pose;
        auto s=walker.update(walking,{0,0,0},0,.02f);
        if (!near(s.movement.x,-aimed.moveSpeed) || !near(s.movement.z,0)) return 41;      // walks the way the hand points
        const v::Quaternion down{-0.70710678f,0,0,0.70710678f};
        hand.pose.orientation=down; hand.gripPose.orientation=down;
        if (!v::NearVertical(down) || v::NearVertical(v::Yaw(90*v::radians))) return 42;
        s=walker.update(walking,{0,0,0},0,.02f);
        if (!near(s.movement.x,-aimed.moveSpeed) || !near(s.movement.z,0)) return 43;      // hand lowered: heading is held
        hand.gripPose.orientation=v::Yaw(-90*v::radians);
        s=walker.update(walking,{0,0,0},0,.02f);
        if (!near(s.movement.x,aimed.moveSpeed) || !near(s.movement.z,0)) return 44;       // grip is still usable: it steers
    }
    // Teleport aiming: held while the button is down, released on the edge; the arc is ballistic and falls.
    {
        v::GameplaySettings aiming;
        aiming.teleport=v::Button::primary;
        aiming.pointerHand=v::Hands::both;
        v::Rig rig2;
        rig2.configure(aiming);
        v::FrameState f;
        f.headTracked=true;
        f.head={{0,1.6f,0},{}};
        f.leftController.connected=true;
        f.leftController.pose={{0,1,-.2f},{}};
        auto s2=rig2.update(f,{0,0,0},0,.02f);
        if (s2.teleportHeld[0] || s2.teleportReleased[0]) return 50;
        f.leftController.primaryPressed=true;
        s2=rig2.update(f,{0,0,0},0,.02f);
        if (!s2.teleportPressed[0] || !s2.teleportHeld[0] || s2.teleportReleased[0]) return 51;
        f.leftController.primaryPressed=false;
        s2=rig2.update(f,{0,0,0},0,.02f);
        if (s2.teleportHeld[0] || !s2.teleportReleased[0]) return 52;
        const auto arc=v::TeleportArc({0,1.2f,0},{0,0,-1});
        if (!near(arc[0].y,1.2f) || !(arc.back().z<-6.0f) || !(arc.back().y<arc[1].y)) return 53;   // forward and falling
        if (!v::TeleportLandingAllowed(1.0f,false,{0,0,-5},{0,0,0},8) || v::TeleportLandingAllowed(0.5f,false,{0,0,-5},{0,0,0},8)
            || v::TeleportLandingAllowed(1.0f,true,{0,0,-5},{0,0,0},8) || v::TeleportLandingAllowed(1.0f,false,{0,0,-9},{0,0,0},8)
            || v::TeleportLandingAllowed(1.0f,false,{0,3,-5},{0,0,0},8)) return 54;
    }
    // Trigger hysteresis settings exist with the documented defaults.
    { v::GameplaySettings d; if (!near(d.pressThreshold,.65f) || !near(d.releaseThreshold,.45f) || !d.interactionHaptics) return 55; }
    // Comfort vignette: closes in while moved artificially, opens out after, and stays off when not enabled.
    {
        v::GameplaySettings cozy;
        cozy.comfortMove=1.0f; cozy.comfortOnset=.1f; cozy.comfortRecovery=.4f; cozy.accelerationTime=0; cozy.decelerationTime=0;
        cozy.moveCurve=1; cozy.moveDeadzone=0; cozy.roomScale=false;
        v::Rig comfortable;
        comfortable.configure(cozy);
        v::FrameState f;
        f.headTracked=true;
        f.head={{0,1.6f,0},{}};
        f.leftController.connected=true;
        f.leftController.thumbstick={0,1,0};
        v::Controls c;
        for (int i=0;i<10;++i) c=comfortable.update(f,{0,0,0},0,.02f);
        if (!(c.comfort>.99f)) return 60;                       // 0.2 s at a 0.1 s onset: fully closed
        f.leftController.thumbstick={0,0,0};
        c=comfortable.update(f,{0,0,0},0,.1f);
        if (!(c.comfort>.6f && c.comfort<.9f)) return 61;       // a quarter of the way back out
        for (int i=0;i<30;++i) c=comfortable.update(f,{0,0,0},0,.05f);
        if (c.comfort!=0) return 62;
        v::Rig off;
        off.configure(v::GameplaySettings{});
        f.leftController.thumbstick={0,1,0};
        for (int i=0;i<10;++i) c=off.update(f,{0,0,0},0,.02f);
        if (c.comfort!=0) return 63;
    }
    // Game-declared semantic actions: edges of their bound button on the bound hand, in declaration order.
    {
        v::GameplaySettings declared;
        declared.actions={{"recall",v::Button::secondary,1},{"inspect",v::Button::primary,-1}};
        v::Rig mapper;
        mapper.configure(declared);
        v::FrameState f;
        f.headTracked=true;
        f.head={{0,1.6f,0},{}};
        f.leftController.connected=f.rightController.connected=true;
        auto c=mapper.update(f,{0,0,0},0,.02f);
        if (!c.actionEvents.empty()) return 70;
        f.leftController.secondaryPressed=true;                                   // wrong hand for "recall"
        f.leftController.primaryPressed=true;                                     // "inspect" takes either hand
        c=mapper.update(f,{0,0,0},0,.02f);
        if (c.actionEvents.size()!=1 || c.actionEvents[0].action!=1 || c.actionEvents[0].hand!=0 || !c.actionEvents[0].pressed) return 71;
        f.rightController.secondaryPressed=true;
        c=mapper.update(f,{0,0,0},0,.02f);
        if (c.actionEvents.size()!=1 || c.actionEvents[0].action!=0 || c.actionEvents[0].hand!=1) return 72;
        f.leftController.primaryPressed=false;
        c=mapper.update(f,{0,0,0},0,.02f);
        if (c.actionEvents.size()!=1 || c.actionEvents[0].action!=1 || c.actionEvents[0].pressed) return 73;
    }
    // Two-handed manipulation: the swing between two hand-to-hand vectors rotates one onto the other.
    {
        const ce::engine::Vec3 a{1,0,0}, b{0,0,-1}, c{-1,0,0};
        const auto q=v::FromTo(a,b);
        const auto r=v::Rotate(q,a);
        if (!near(r.x,b.x) || !near(r.y,b.y) || !near(r.z,b.z)) return 80;
        const auto flip=v::Rotate(v::FromTo(a,c),a);
        if (!near(flip.x,c.x) || !near(flip.y,c.y) || !near(flip.z,c.z)) return 81;                // opposite vectors still resolve
        const auto none=v::FromTo({0,0,0},b);
        if (none.w!=1 || none.x!=0) return 82;                                                     // a degenerate vector is no rotation
    }
    std::cout << "VR tracking, action mapping, snap pivot, region continuity, recovery, stick tuning and room-scale body follow passed\n";
}
