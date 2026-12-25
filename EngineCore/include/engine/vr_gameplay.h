#pragma once

#include "engine/vr.h"
#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ce::engine::vr
{
enum class Presentation { desktop, immersive, both };
enum class Heading { headset, controller, world };
enum class Button { trigger, grip, primary, secondary, menu };
enum class Mirror { off, left, right };
// action: a game-declared semantic action (GameplaySettings::actions); the request carries its name.
enum class Command { select, grab, release, teleport, action };
enum class Hand { left, right };
enum class Hands { left, right, both };
// A game-declared semantic action: a name the game's script receives as `vr.action.<name>` when its button goes down, bound to
// a physical button on one hand (hand -1 is either). The game declares them in GameplayPresentation's `actions` attribute as
// `name=button[:left|right]` separated by semicolons, e.g. `recall=secondary:right;inspect=primary`.
struct ActionBinding {
    std::string name;
    Button button{Button::primary};
    int hand{-1};
};
struct GameplaySettings {
    Presentation presentation = Presentation::desktop;
    Heading heading = Heading::headset;
    Mirror mirror = Mirror::left;
    Button select = Button::trigger, grab = Button::grip, teleport = Button::primary;
    // The left controller's systemMenu button opens the Engine system menu (controls guide, settings, recenter).
    Button systemMenu = Button::menu;
    // Which stick moves the player. moveTurns: that stick's X axis turns and Y moves forward and back; otherwise X
    // strafes and the other stick turns. pointerHand: which controller(s) show a pointer ray and select, grab, teleport.
    Hand moveHand = Hand::left;
    bool moveTurns = false;
    Hands pointerHand = Hands::both;
    // Teleport: hold the button to aim an arc and see where you will land, release to go. Off teleports on the button press.
    bool teleportPreview = true;
    std::vector<ActionBinding> actions;
    bool seated = false, continuous = true, roomScale = true, snap = true, teleportEnabled = true, haptics = true;
    float height = 1.7f;
    // Stick locomotion. A game overrides any of these in its GameplayPresentation; defaults are comfort-first.
    // moveSpeed: top stick speed in metres per second (the character's run speed is the ceiling).
    // moveDeadzone: left-stick travel ignored around centre (0..1). moveCurve: response exponent past the deadzone,
    // 1 is linear, higher gives finer control near centre. accelerationTime / decelerationTime: seconds to reach full
    // speed from rest and to stop from full speed (0 is instant).
    float moveSpeed = 1.5f, moveDeadzone = 0.2f, moveCurve = 1.6f, accelerationTime = 0.25f, decelerationTime = 0.15f;
    // Turning with the right stick. Snap: turnDegrees per flick once the stick passes snapThreshold; it re-arms when the
    // stick returns below half that, and snapCooldown seconds must pass between snaps. Smooth: turnRate degrees per
    // second at full deflection, with turnDeadzone and turnCurve shaping the stick like the movement stick.
    float turnDegrees = 30.0f, snapThreshold = 0.75f, snapCooldown = 0.3f;
    float turnRate = 60.0f, turnDeadzone = 0.25f, turnCurve = 1.5f;
    // Analog trigger and grip: a pull presses above pressThreshold and releases only below releaseThreshold (hysteresis, so a
    // partial pull near one threshold cannot chatter and drop a held object).
    float pressThreshold = 0.65f, releaseThreshold = 0.45f;
    // Haptics. hapticStrength scales every pulse (the player's intensity setting, 0 is off). interactionHaptics: the Engine
    // pulses on acquiring a target, pressing UI, grabbing, releasing and teleporting; a game turns it off to script its own.
    float hapticStrength = 1.0f;
    // Comfort vignette: the view darkens toward its edges while the player is moved artificially. comfortMove scales with stick
    // speed, comfortTurn with turning (a snap turn gives a brief pulse), comfortTeleport is a short blink as a teleport
    // lands. 0 disables each (the default); 1 is the strongest. comfortOnset / comfortRecovery are the seconds to close in and
    // to open back out. It needs post-processing enabled in the scene.
    float comfortMove = 0.0f, comfortTurn = 0.0f, comfortTeleport = 0.0f, comfortOnset = 0.15f, comfortRecovery = 0.45f;
    bool interactionHaptics = true;
    float reach = 5.0f, nearReach = 0.5f, travel = 8.0f, interactionOffset = 0.0f;
    bool replicateTracking = false, pointerVisible = true;
    // Desktop play. desktopFirstPerson: the camera is the player's eyes (otherwise a follow camera behind them).
    // lookSensitivity: degrees of turn per mouse count while the mouse looks (click the game to look, Escape releases).
    bool desktopFirstPerson = true;
    float lookSensitivity = 0.15f;
    // First-person body (docs/PLAYER_BODY.md). firstPersonBody: the player sees their own animated body in first person
    // and VR, with the head the view is inside left undrawn for them; false hides the whole body from its own player.
    // eyeUp / eyeAhead: the eyes relative to the character's head joint, metres (the view is placed there, scaled with the
    // body). crouchDepth: how far the desktop Crouch action lowers the eyes; leanDistance: how far LeanLeft / LeanRight
    // move them sideways. The body follows the eyes through IK in every mode, the headset's own height and lean in VR.
    bool firstPersonBody = true;
    float eyeUp = 0.04f, eyeAhead = 0.09f;
    float crouchDepth = 0.45f, leanDistance = 0.3f;
};

// Maps a stick axis magnitude (0..1) through a deadzone and a response exponent to 0..1.
inline float StickResponse(float magnitude, float deadzone, float curve)
{
    const auto zone=std::clamp(deadzone,0.0f,0.95f);
    if (!(magnitude>zone)) return 0.0f;
    const auto linear=std::min(1.0f,(magnitude-zone)/(1.0f-zone));
    return std::pow(linear,std::max(1.0f,curve));
}

inline constexpr float radians = std::numbers::pi_v<float> / 180.0f;
inline constexpr std::string_view Description(Presentation p)
{
    switch (p) {
        case Presentation::desktop: return "desktop";
        case Presentation::immersive: return "vr";
        case Presentation::both: return "both";
    }
    return "desktop";
}
inline constexpr std::string_view Description(SessionState s)
{
    switch (s) {
        case SessionState::ready: return "ready";
        case SessionState::running: return "running";
        case SessionState::stopping: return "stopping";
        case SessionState::lost: return "lost";
        case SessionState::unavailable: return "unavailable";
    }
    return "unavailable";
}

inline Vec3 Add(Vec3 a, Vec3 b) { return {a.x+b.x,a.y+b.y,a.z+b.z}; }
inline Vec3 Subtract(Vec3 a, Vec3 b) { return {a.x-b.x,a.y-b.y,a.z-b.z}; }
inline Vec3 Scale(Vec3 a, float s) { return {a.x*s,a.y*s,a.z*s}; }
inline float Dot(Vec3 a, Vec3 b) { return a.x*b.x+a.y*b.y+a.z*b.z; }
inline float Length(Vec3 a) { return std::sqrt(Dot(a,a)); }
inline Vec3 Cross(Vec3 a, Vec3 b) { return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x}; }
inline Vec3 Unit(Vec3 a) { const auto length=Length(a); return length>0.0001f ? Scale(a,1.0f/length) : Vec3{}; }
inline Quaternion Multiply(Quaternion a, Quaternion b)
{
    return {a.w*b.x+a.x*b.w+a.y*b.z-a.z*b.y, a.w*b.y-a.x*b.z+a.y*b.w+a.z*b.x,
        a.w*b.z+a.x*b.y-a.y*b.x+a.z*b.w, a.w*b.w-a.x*b.x-a.y*b.y-a.z*b.z};
}
inline Vec3 Rotate(Quaternion q, Vec3 v)
{
    const Vec3 u{q.x,q.y,q.z};
    return Add(v,Scale(Add(Scale(Cross(u,v),q.w),Cross(u,Cross(u,v))),2.0f));
}
inline Quaternion Yaw(float angle) { return {0,std::sin(angle*0.5f),0,std::cos(angle*0.5f)}; }
inline float PlanarYaw(Quaternion rotation)
{
    const auto forward=Rotate(rotation,{0,0,-1});
    return std::atan2(-forward.x,-forward.z);
}
// True when the pose's forward axis is within `degrees` of straight up or down, where its planar yaw is unstable.
// The shortest rotation taking direction a to direction b (identity when either is degenerate).
inline Quaternion FromTo(Vec3 a, Vec3 b)
{
    const auto from=Unit(a), to=Unit(b);
    if (Length(from)<0.5f || Length(to)<0.5f) return {};
    const auto d=Dot(from,to);
    if (d<-0.99999f) {
        // Opposite: any perpendicular axis.
        auto axis=Cross(Vec3{1,0,0},from);
        if (Length(axis)<0.01f) axis=Cross(Vec3{0,1,0},from);
        axis=Unit(axis);
        return {axis.x,axis.y,axis.z,0};
    }
    const auto c=Cross(from,to);
    const Quaternion q{c.x,c.y,c.z,1.0f+d};
    const auto n=std::sqrt(q.x*q.x+q.y*q.y+q.z*q.z+q.w*q.w);
    return {q.x/n,q.y/n,q.z/n,q.w/n};
}
inline bool NearVertical(Quaternion rotation, float degrees=25.0f)
{
    return std::abs(Rotate(rotation,{0,0,-1}).y)>std::cos(degrees*radians);
}
inline bool ValidPose(const Pose& p, float reach=3.0f)
{
    const auto norm=p.orientation.x*p.orientation.x+p.orientation.y*p.orientation.y+
        p.orientation.z*p.orientation.z+p.orientation.w*p.orientation.w;
    return std::isfinite(norm) && norm>=0.90f && norm<=1.10f && Length(p.position)<=reach;
}

// A hand's linear and angular velocity in the world, metres and radians per second.
struct Motion { Vec3 linear{}, angular{}; };
struct Tracking {
    bool headValid{};
    Pose head;
    std::array<std::optional<Pose>,2> aim, grip;
    std::array<std::optional<Motion>,2> motion;   // grip velocity, for throwing
    std::array<std::array<float,2>,2> curl{};     // per hand { trigger, grip } 0..1, finger curl for the body's hands (replicated)
};
struct Origin { Vec3 position{}; float yaw{}; };

inline Pose ToWorld(const Origin& origin, Pose pose)
{
    const auto rotate=Yaw(origin.yaw);
    return {Add(origin.position,Rotate(rotate,pose.position)),Multiply(rotate,pose.orientation)};
}
inline Pose Relative(Pose pose,Vec3 anchor) { pose.position=Subtract(pose.position,anchor); return pose; }
inline bool Pressed(const ControllerState& hand, Button button)
{
    if (!hand.connected) return false;
    switch (button) {
        case Button::trigger: return hand.selectPressed;
        case Button::grip: return hand.gripPressed;
        case Button::primary: return hand.primaryPressed;
        case Button::secondary: return hand.secondaryPressed;
        case Button::menu: return hand.menuPressed;
    }
    return false;
}
struct Controls {
    bool active{};
    Tracking tracking;
    Origin origin;
    Vec3 movement;  // requested horizontal stick velocity, metres per second
    Vec3 follow;    // room scale: horizontal velocity that brings the body under the headset, metres per second
    std::array<bool,2> select{}, selectPressed{}, selectReleased{}, grabPressed{}, grabReleased{}, teleportPressed{}, teleportHeld{}, teleportReleased{};
    std::array<float,2> scroll{};
    std::array<bool,2> pointing{};   // the hand shows a pointer and may select, grab and teleport
    bool menuPressed{};              // the left controller's system menu button went down this frame
    // Semantic action edges this frame, in declaration order of GameplaySettings::actions.
    struct ActionEvent { std::size_t action{}; std::size_t hand{}; bool pressed{}; };
    std::vector<ActionEvent> actionEvents;
    float comfort{};                 // comfort vignette strength this frame, 0..1 (see GameplaySettings::comfortMove)
};
inline std::size_t Index(Hand hand) { return hand==Hand::left ? 0 : 1; }
inline bool Points(Hands hands, std::size_t index)
{
    return hands==Hands::both || (hands==Hands::left)==(index==0);
}

class Rig final {
public:
    void configure(GameplaySettings settings) { *this=Rig{}; settings_=settings; }
    void recenter() { recenter_=true; }
    // How far the possessed body's eyes are ahead of its centre, metres (from the body itself, docs/PLAYER_BODY.md).
    void setEyeAhead(float metres) { eyeAhead_=std::isfinite(metres) ? std::clamp(metres,-0.5f,0.6f) : 0.0f; }
    void setLocomotion(const GameplaySettings& settings)
    {
        settings_.continuous=settings.continuous;
        settings_.roomScale=settings.roomScale;
        settings_.heading=settings.heading;
        settings_.snap=settings.snap;
        settings_.teleportEnabled=settings.teleportEnabled;
        settings_.moveSpeed=settings.moveSpeed;
        settings_.moveDeadzone=settings.moveDeadzone;
        settings_.moveCurve=settings.moveCurve;
        settings_.accelerationTime=settings.accelerationTime;
        settings_.decelerationTime=settings.decelerationTime;
        settings_.turnDegrees=settings.turnDegrees;
        settings_.snapThreshold=settings.snapThreshold;
        settings_.snapCooldown=settings.snapCooldown;
        settings_.turnRate=settings.turnRate;
        settings_.turnDeadzone=settings.turnDeadzone;
        settings_.turnCurve=settings.turnCurve;
        settings_.moveHand=settings.moveHand;
        settings_.moveTurns=settings.moveTurns;
        settings_.pointerHand=settings.pointerHand;
        settings_.pressThreshold=settings.pressThreshold;
        settings_.releaseThreshold=settings.releaseThreshold;
        settings_.hapticStrength=settings.hapticStrength;
        settings_.actions=settings.actions;
        settings_.comfortMove=settings.comfortMove;
        settings_.comfortTurn=settings.comfortTurn;
        settings_.comfortTeleport=settings.comfortTeleport;
        settings_.comfortOnset=settings.comfortOnset;
        settings_.comfortRecovery=settings.comfortRecovery;
    }
    [[nodiscard]] const GameplaySettings& settings() const { return settings_; }
    Controls update(const FrameState& frame, Vec3 anchor, float anchorYaw, float seconds)
    {
        Controls result;
        result.origin={anchor,anchorYaw};
        const auto dt=std::clamp(seconds,0.0f,0.1f);
        snapWait_=std::max(0.0f,snapWait_-dt);
        if (!frame.headTracked) {
            previous_={}; snapHeld_=false; velocity_={}; lastGrip_={};
            tracking_=false;
            return result;
        }
        result.active=true;
        const auto head=frame.head;
        const auto hands=std::array{frame.leftController,frame.rightController};
        if (!calibrated_ || recenter_ || spaceGeneration_!=frame.referenceSpaceGeneration) {
            // The player's facing is read only here: the headset then faces the way the player character faced. After
            // that the rig owns the view's heading (snap or smooth turn). It must not follow the character's yaw every
            // frame, because the character turns to face where it moves: with head-relative movement and the head turned,
            // that feedback spins the player and the stick appears not to move them forward (2026-12-09 headset test).
            baseYaw_=anchorYaw;
            pivot_=head.position;
            seatHeight_=settings_.seated || !frame.floorOrigin ? settings_.height-head.position.y : 0.0f;
            centerYaw_=-PlanarYaw(head.orientation)-turn_;
            placed_=false;
            calibrated_=true;
            recenter_=false;
            spaceGeneration_=frame.referenceSpaceGeneration;
        }
        const auto moveIndex=Index(settings_.moveHand);
        const auto turnIndex=settings_.moveTurns ? moveIndex : 1-moveIndex;
        const auto turnAxis=hands[turnIndex].connected ? hands[turnIndex].thumbstick.x : 0;
        const auto oldYaw=baseYaw_+centerYaw_+turn_;
        float turnActivity=0.0f;
        if (settings_.snap) {
            if (std::abs(turnAxis)>settings_.snapThreshold && !snapHeld_ && snapWait_<=0.0f) {
                turn_-=std::copysign(settings_.turnDegrees*radians,turnAxis);
                snapHeld_=true;
                snapWait_=settings_.snapCooldown;
                snapPulse_=1.0f;
            }
            if (std::abs(turnAxis)<settings_.snapThreshold*0.5f) snapHeld_=false;
        } else {
            const auto amount=StickResponse(std::abs(turnAxis),settings_.turnDeadzone,settings_.turnCurve);
            turn_-=std::copysign(amount,turnAxis)*settings_.turnRate*radians*dt;
            turnActivity=amount;
        }
        snapPulse_=std::max(0.0f,snapPulse_-dt/0.25f);
        turnActivity=std::max(turnActivity,snapPulse_);
        turn_=std::remainder(turn_,2.0f*std::numbers::pi_v<float>);
        result.origin.yaw=baseYaw_+centerYaw_+turn_;
        // The view is the player's eyes: the headset must stay over the player's body. Without room scale the head's
        // horizontal tracking position is ignored, so the view is always over the anchor. With room scale the play space
        // is a world-space origin of its own (stage_): physical steps move the view, and the body follows the head
        // (Controls::follow, an authoritative, collision-checked movement), so they never part. Before 2026-12-14 the
        // body did not follow, so a step, or a session calibrated before the headset was put on, left the view ahead of
        // the body (Bill's Quest 2 report: "forward and to the right, my own body standing behind me").
        const Vec3 flatHead{head.position.x,0,head.position.z};
        // The eyes are eyeAhead_ ahead of the body's centre (the avatar's own eye point, setEyeAhead), the way the headset
        // faces (level): the body stands behind the view the way a body stands behind its eyes.
        auto facing=result.origin;
        facing.position={};
        const auto ahead=Rotate(Yaw(PlanarYaw(ToWorld(facing,head).orientation)),Vec3{0,0,-eyeAhead_});
        const Vec3 eye{anchor.x+ahead.x,anchor.y,anchor.z+ahead.z};
        if (!settings_.roomScale) {
            result.origin.position=Add(eye,Rotate(Yaw(result.origin.yaw),Vec3{-head.position.x,seatHeight_,-head.position.z}));
        } else {
            // Placed: the head over the anchor. On calibration, and when the body is moved by something other than this
            // rig (a server placement, teleport, respawn or scene change), which shows as a jump of the anchor.
            const Vec3 jump{anchor.x-lastAnchor_.x,0,anchor.z-lastAnchor_.z};
            if (!placed_ || Length(jump)>kPlacementJump)
                stage_=Subtract(Vec3{eye.x,0,eye.z},Rotate(Yaw(result.origin.yaw),flatHead));
            placed_=true;
            // Turning pivots around the headset: the head keeps its place in the world.
            if (oldYaw!=result.origin.yaw)
                stage_=Add(stage_,Subtract(Rotate(Yaw(oldYaw),flatHead),Rotate(Yaw(result.origin.yaw),flatHead)));
            // The body cannot be where the head is (a wall, a ledge): the view is held within reach of the body.
            const auto headWorld=Add(stage_,Rotate(Yaw(result.origin.yaw),flatHead));
            const Vec3 apart{headWorld.x-eye.x,0,headWorld.z-eye.z};
            const auto distance=Length(apart);
            if (distance>kHeadReach) stage_=Subtract(stage_,Scale(apart,1.0f-kHeadReach/distance));
            result.origin.position={stage_.x,anchor.y+seatHeight_,stage_.z};
            const auto gap=std::min(distance,kHeadReach);
            if (gap>kFollowDeadzone && dt>0.0f) {
                const auto speed=std::min(gap*kFollowRate,kFollowSpeed);
                result.follow=Scale(Unit(apart),speed);
            }
        }
        lastAnchor_=anchor;
        result.tracking.headValid=true;
        result.tracking.head=ToWorld(result.origin,head);

        for (std::size_t i=0;i<hands.size();++i) {
            const auto& hand=hands[i];
            if (hand.connected) {
                result.tracking.aim[i]=ToWorld(result.origin,hand.pose);
                result.tracking.grip[i]=ToWorld(result.origin,hand.gripTracked ? hand.gripPose : hand.pose);
                const auto turn=Yaw(result.origin.yaw);
                if (hand.gripVelocityValid) {
                    result.tracking.motion[i]=Motion{Rotate(turn,hand.gripLinearVelocity),Rotate(turn,hand.gripAngularVelocity)};
                } else if (lastGrip_[i] && dt>0.001f) {
                    // Estimate from the previous frame's pose (in the tracking space, so turning does not add motion).
                    const auto& now=hand.gripTracked ? hand.gripPose : hand.pose;
                    const auto& before=*lastGrip_[i];
                    const auto linear=Scale(Subtract(now.position,before.position),1.0f/dt);
                    // Angular: the rotation taking the old orientation to the new one, as axis * angle / dt.
                    auto delta=Multiply(now.orientation,Quaternion{-before.orientation.x,-before.orientation.y,-before.orientation.z,before.orientation.w});
                    if (delta.w<0) delta={-delta.x,-delta.y,-delta.z,-delta.w};
                    const auto sine=std::sqrt(delta.x*delta.x+delta.y*delta.y+delta.z*delta.z);
                    Vec3 angular{};
                    if (sine>1.0e-5f) angular=Scale(Vec3{delta.x,delta.y,delta.z},2.0f*std::atan2(sine,delta.w)/sine/dt);
                    result.tracking.motion[i]=Motion{Rotate(turn,linear),Rotate(turn,angular)};
                }
                lastGrip_[i]=hand.gripTracked ? hand.gripPose : hand.pose;
            } else lastGrip_[i].reset();
            const std::array next{Pressed(hand,settings_.select),Pressed(hand,settings_.grab),
                Pressed(hand,settings_.teleport),i==0 && Pressed(hand,settings_.systemMenu)};
            const auto points=Points(settings_.pointerHand,i);
            result.pointing[i]=points && hand.connected;
            result.select[i]=points && next[0];
            result.selectPressed[i]=points && tracking_ && next[0] && !previous_[i][0];
            result.selectReleased[i]=tracking_ && !next[0] && previous_[i][0];
            result.grabPressed[i]=points && tracking_ && next[1] && !previous_[i][1];
            result.grabReleased[i]=tracking_ && !next[1] && previous_[i][1];
            result.teleportPressed[i]=points && tracking_ && next[2] && !previous_[i][2] && settings_.teleportEnabled;
            result.teleportHeld[i]=points && hand.connected && next[2] && settings_.teleportEnabled;
            result.teleportReleased[i]=points && tracking_ && !next[2] && previous_[i][2] && settings_.teleportEnabled;
            // The stick that moves the player never scrolls lists. A stick that only turns scrolls on its Y axis while its X axis
            // rests inside the turn deadzone, so turning the player does not also scroll a list.
            const auto locomotion=i==moveIndex || (i==turnIndex && std::abs(hand.thumbstick.x)>settings_.turnDeadzone);
            result.scroll[i]=!locomotion && points && hand.connected && std::abs(hand.thumbstick.y)>0.23f
                ? hand.thumbstick.y : 0.0f;
            if (i==0) result.menuPressed=tracking_ && next[3] && !previous_[i][3];
            // Game-declared actions: edges of their bound buttons (a lost hand releases).
            previousActions_.resize(settings_.actions.size());
            for (std::size_t a=0;a<settings_.actions.size();++a) {
                const auto& binding=settings_.actions[a];
                const bool down=(binding.hand<0 || static_cast<std::size_t>(binding.hand)==i) && Pressed(hand,binding.button);
                if (tracking_ && down!=previousActions_[a][i]) result.actionEvents.push_back({a,i,down});
                previousActions_[a][i]=down;
            }
            previous_[i]=next;
        }
        tracking_=true;
        Vec3 target{};
        if (settings_.continuous && hands[moveIndex].connected) {
            const auto& axes=hands[moveIndex].thumbstick;
            auto stick=Vec3{settings_.moveTurns ? 0.0f : axes.x,0,-axes.y};
            const auto amount=StickResponse(Length(stick),settings_.moveDeadzone,settings_.moveCurve);
            if (amount>0.0f) {
                auto basis=settings_.heading==Heading::world ? 0.0f : PlanarYaw(result.tracking.head.orientation);
                if (settings_.heading==Heading::controller) {
                    // A controller pointing near-vertical has no stable planar yaw: use the grip yaw, then the last
                    // good controller heading, then the head's.
                    const auto& aim=result.tracking.aim[moveIndex];
                    const auto& grip=result.tracking.grip[moveIndex];
                    if (aim && !NearVertical(aim->orientation)) { basis=PlanarYaw(aim->orientation); controllerYaw_=basis; haveControllerYaw_=true; }
                    else if (grip && !NearVertical(grip->orientation)) { basis=PlanarYaw(grip->orientation); controllerYaw_=basis; haveControllerYaw_=true; }
                    else if (haveControllerYaw_) basis=controllerYaw_;
                }
                target=Rotate(Yaw(basis),Scale(Unit(stick),amount*settings_.moveSpeed));
            }
        }
        // Ease toward the stick's velocity: speeding up takes accelerationTime from rest to moveSpeed, slowing down
        // takes decelerationTime from moveSpeed to rest. Direction changes follow the same limit.
        const auto change=Subtract(target,velocity_);
        const auto distance=Length(change);
        const auto speeding=Length(target)>=Length(velocity_);
        const auto time=speeding ? settings_.accelerationTime : settings_.decelerationTime;
        const auto limit=time>0.0f ? std::max(settings_.moveSpeed,0.01f)/time*dt : distance;
        velocity_=distance<=limit ? target : Add(velocity_,Scale(change,limit/distance));
        result.movement=velocity_;
        // Comfort vignette: close in fast while moving artificially, open out slowly when it stops.
        const auto speedFraction=std::min(1.0f,Length(velocity_)/std::max(settings_.moveSpeed,0.1f));
        float wanted=std::max(settings_.comfortMove*speedFraction,settings_.comfortTurn*turnActivity);
        for (const auto released : result.teleportReleased) if (released) blink_=1.0f;
        blink_=std::max(0.0f,blink_-dt/0.3f);
        wanted=std::max(wanted,settings_.comfortTeleport*blink_);
        const auto fadeTime=wanted>comfort_ ? settings_.comfortOnset : settings_.comfortRecovery;
        comfort_=wanted>comfort_ ? std::min(wanted,comfort_+dt/std::max(fadeTime,0.02f)) : std::max(wanted,comfort_-dt/std::max(fadeTime,0.02f));
        result.comfort=std::clamp(comfort_,0.0f,1.0f);
        // The play space travels with the stick, as the body does; the follow then corrects what the body really did.
        if (settings_.roomScale) stage_=Add(stage_,Scale(velocity_,dt));
        return result;
    }
private:
    GameplaySettings settings_;
    float eyeAhead_{};
    std::array<std::array<bool,4>,2> previous_{};
    std::vector<std::array<bool,2>> previousActions_;
    // Pose history for estimating a hand's velocity when the runtime does not supply one.
    std::array<std::optional<Pose>,2> lastGrip_{};
    float controllerYaw_{};
    bool haveControllerYaw_{};
    // Room scale tuning: the body follows the head beyond kFollowDeadzone at kFollowRate (per second) up to kFollowSpeed;
    // the view is held within kHeadReach of the body; an anchor jump over kPlacementJump in one frame re-places the view.
    static constexpr float kFollowDeadzone=0.03f, kFollowRate=4.0f, kFollowSpeed=2.5f, kHeadReach=0.45f, kPlacementJump=1.5f;
    Vec3 pivot_{}, stage_{}, lastAnchor_{}, velocity_{};
    float seatHeight_{}, centerYaw_{}, turn_{}, snapWait_{}, baseYaw_{}, snapPulse_{}, blink_{}, comfort_{};
    std::uint64_t spaceGeneration_{};
    bool tracking_{}, calibrated_{}, snapHeld_{}, recenter_{}, placed_{};
};
}
