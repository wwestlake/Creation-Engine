#pragma once

#include "engine/vr.h"
#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>
#include <string_view>

namespace ce::engine::vr
{
enum class Presentation { desktop, immersive, both };
enum class Heading { headset, controller, world };
enum class Button { trigger, grip, primary, menu };
enum class Mirror { off, left, right };
enum class Command { select, grab, release, teleport };
struct GameplaySettings {
    Presentation presentation = Presentation::desktop;
    Heading heading = Heading::headset;
    Mirror mirror = Mirror::left;
    Button select = Button::trigger, grab = Button::grip, teleport = Button::primary, recenter = Button::menu;
    bool seated = false, continuous = true, roomScale = true, snap = true, teleportEnabled = true, haptics = true;
    float height = 1.7f, speed = 1.0f, turnDegrees = 35.0f, turnRate = 90.0f;
    float reach = 5.0f, nearReach = 0.5f, travel = 8.0f, interactionOffset = 0.0f;
    bool replicateTracking = false, pointerVisible = true;
};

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
inline bool ValidPose(const Pose& p, float reach=3.0f)
{
    const auto norm=p.orientation.x*p.orientation.x+p.orientation.y*p.orientation.y+
        p.orientation.z*p.orientation.z+p.orientation.w*p.orientation.w;
    return std::isfinite(norm) && norm>=0.90f && norm<=1.10f && Length(p.position)<=reach;
}

struct Tracking {
    bool headValid{};
    Pose head;
    std::array<std::optional<Pose>,2> aim, grip;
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
        case Button::menu: return hand.menuPressed;
    }
    return false;
}
struct Controls {
    bool active{};
    Tracking tracking;
    Origin origin;
    Vec3 movement;
    std::array<bool,2> select{}, selectPressed{}, selectReleased{}, grabPressed{}, grabReleased{}, teleportPressed{};
    std::array<float,2> scroll{};
};

class Rig final {
public:
    void configure(GameplaySettings settings) { *this=Rig{}; settings_=settings; }
    void recenter() { recenter_=true; }
    void setLocomotion(const GameplaySettings& settings)
    {
        settings_.continuous=settings.continuous;
        settings_.roomScale=settings.roomScale;
        settings_.heading=settings.heading;
        settings_.snap=settings.snap;
        settings_.teleportEnabled=settings.teleportEnabled;
        settings_.speed=settings.speed;
        settings_.turnDegrees=settings.turnDegrees;
        settings_.turnRate=settings.turnRate;
    }
    [[nodiscard]] const GameplaySettings& settings() const { return settings_; }
    Controls update(const FrameState& frame, Vec3 anchor, float anchorYaw, float seconds)
    {
        Controls result;
        result.origin={anchor,anchorYaw};
        if (!frame.headTracked) {
            previous_={}; snapHeld_=false;
            tracking_=false;
            return result;
        }
        result.active=true;
        const auto head=frame.head;
        const auto hands=std::array{frame.leftController,frame.rightController};
        if (!calibrated_ || recenter_ || spaceGeneration_!=frame.referenceSpaceGeneration) {
            pivot_=head.position;
            seatHeight_=settings_.seated || !frame.floorOrigin ? settings_.height-head.position.y : 0.0f;
            centerYaw_=-PlanarYaw(head.orientation)-turn_;
            turnOffset_={};
            calibrated_=true;
            recenter_=false;
            spaceGeneration_=frame.referenceSpaceGeneration;
        }
        if (Pressed(hands[0],settings_.recenter) && !previous_[0][3]) {
            pivot_=head.position;
            centerYaw_=-PlanarYaw(head.orientation)-turn_;
            turnOffset_={};
            seatHeight_=settings_.seated || !frame.floorOrigin ? settings_.height-head.position.y : 0.0f;
        }
        const auto turnAxis=hands[1].connected ? hands[1].thumbstick.x : 0;
        const auto oldYaw=anchorYaw+centerYaw_+turn_;
        if (settings_.snap) {
            if (std::abs(turnAxis)>0.68f && !snapHeld_) {
                turn_-=std::copysign(settings_.turnDegrees*radians,turnAxis);
                snapHeld_=true;
            }
            if (std::abs(turnAxis)<0.25f) snapHeld_=false;
        } else if (std::abs(turnAxis)>0.2f) {
            turn_-=turnAxis*settings_.turnRate*radians*std::clamp(seconds,0.0f,0.1f);
        }
        turn_=std::remainder(turn_,2.0f*std::numbers::pi_v<float>);
        result.origin.yaw=anchorYaw+centerYaw_+turn_;
        auto offset=settings_.roomScale ? Vec3{-pivot_.x,seatHeight_,-pivot_.z}
            : Vec3{-head.position.x,seatHeight_,-head.position.z};
        if (settings_.roomScale && oldYaw!=result.origin.yaw) {
            const Vec3 movement{head.position.x-pivot_.x,0,head.position.z-pivot_.z};
            turnOffset_=Add(turnOffset_,Subtract(Rotate(Yaw(oldYaw),movement),Rotate(Yaw(result.origin.yaw),movement)));
        }
        result.origin.position=Add(Add(anchor,settings_.roomScale ? turnOffset_ : Vec3{}),Rotate(Yaw(result.origin.yaw),offset));
        result.tracking.headValid=true;
        result.tracking.head=ToWorld(result.origin,head);

        for (std::size_t i=0;i<hands.size();++i) {
            const auto& hand=hands[i];
            if (hand.connected) {
                result.tracking.aim[i]=ToWorld(result.origin,hand.pose);
                result.tracking.grip[i]=ToWorld(result.origin,hand.gripTracked ? hand.gripPose : hand.pose);
            }
            const std::array next{Pressed(hand,settings_.select),Pressed(hand,settings_.grab),
                Pressed(hand,settings_.teleport),Pressed(hand,settings_.recenter)};
            result.select[i]=next[0];
            result.selectPressed[i]=tracking_ && next[0] && !previous_[i][0];
            result.selectReleased[i]=tracking_ && !next[0] && previous_[i][0];
            result.grabPressed[i]=tracking_ && next[1] && !previous_[i][1];
            result.grabReleased[i]=tracking_ && !next[1] && previous_[i][1];
            result.teleportPressed[i]=tracking_ && next[2] && !previous_[i][2] && settings_.teleportEnabled;
            result.scroll[i]=hand.connected && std::abs(hand.thumbstick.y)>0.23f ? hand.thumbstick.y : 0.0f;
            previous_[i]=next;
        }
        tracking_=true;
        if (settings_.continuous && hands[0].connected) {
            auto stick=Vec3{hands[0].thumbstick.x,0,-hands[0].thumbstick.y};
            const auto magnitude=Length(stick);
            if (magnitude>0.18f) {
                auto basis=settings_.heading==Heading::world ? 0.0f : PlanarYaw(result.tracking.head.orientation);
                if (settings_.heading==Heading::controller && result.tracking.aim[0])
                    basis=PlanarYaw(result.tracking.aim[0]->orientation);
                result.movement=Rotate(Yaw(basis),Scale(Unit(stick),std::min(1.0f,(magnitude-0.18f)/0.82f)*settings_.speed));
            }
        }
        return result;
    }
private:
    GameplaySettings settings_;
    std::array<std::array<bool,4>,2> previous_{};
    Vec3 pivot_{}, turnOffset_{};
    float seatHeight_{}, centerYaw_{}, turn_{};
    std::uint64_t spaceGeneration_{};
    bool tracking_{}, calibrated_{}, snapHeld_{}, recenter_{};
};
}
