#pragma once

#include "Scene/Components.h"
#include "engine/vr_gameplay.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

// docs/PLAYER_BODY.md §5: a headset and two controllers pose a character's BodyPose, for the player's own body and for
// other players' bodies from their replicated tracking. One mapping, so every viewer sees the same reach.
namespace ce::character
{
// Where the wrist sits in a controller's grip space (OpenXR grip: -Z along the closed fist, +X out of the left palm and
// into the right one): 8 cm behind the grip centre and 2 cm toward the back of the hand. Mirrored for the right hand.
inline const engine::Vec3 kGripToWristLeft{ -0.02f, 0.0f, 0.08f };

// Physical-height calibration for the body (EMB-2). The player's eyes sit `standingEye` above the floor when standing;
// the avatar's eyes sit `avatarEye` above its feet. The body's head target follows the player's crouch in proportion
// (a player halfway down to the floor puts the avatar halfway down), and a rise above standing height lifts the body by
// the same amount. The headset's own pose is never moved: only the body's target changes.
struct BodyCalibration {
    float standingEye = 0.0f;  // metres, floor to eyes, standing (0 = not calibrated: no change)
    float avatarEye = 0.0f;    // metres, feet to eyes of the avatar
    float feetY = 0.0f;        // world height of the floor under the player
    [[nodiscard]] bool active() const { return standingEye > 0.3f && avatarEye > 0.3f; }
    // The world height the body's eyes should be at for a tracked eye height `eyeY` (world).
    [[nodiscard]] float BodyEyeY(float eyeY) const
    {
        if (!active()) return eyeY;
        const float above = eyeY - feetY;
        const float scaled = above < standingEye ? avatarEye * std::max(above, 0.0f) / standingEye : above - standingEye + avatarEye;
        return feetY + scaled;
    }
};

// Tracking-loss and glitch guard (EMB-2): a head or hand that jumps further than a person can move in one frame, or
// reports a non-finite pose, keeps its last good pose; a head that stays lost longer than `holdSeconds` drops the body
// (the caller then falls back to the desktop body). Hands are held the same way. One guard per tracked player.
class TrackingGuard {
public:
    float maxHeadSpeed = 20.0f;   // metres per second
    float maxHandSpeed = 40.0f;
    float holdSeconds = 0.5f;
    [[nodiscard]] engine::vr::Tracking Filter(const engine::vr::Tracking& in, float seconds)
    {
        namespace v = engine::vr;
        const float dt = std::clamp(seconds, 0.001f, 0.25f);
        v::Tracking out = in;
        const auto bad = [](const v::Pose& p) {
            return !std::isfinite(p.position.x) || !std::isfinite(p.position.y) || !std::isfinite(p.position.z)
                || !std::isfinite(p.orientation.x) || !std::isfinite(p.orientation.y) || !std::isfinite(p.orientation.z) || !std::isfinite(p.orientation.w);
        };
        const auto jump = [&](const v::Pose& a, const v::Pose& b, float speed) { return v::Length(v::Subtract(a.position, b.position)) > speed * dt; };
        if (in.headValid && !bad(in.head) && !(lastHead_ && jump(in.head, *lastHead_, maxHeadSpeed))) {
            lastHead_ = in.head; lost_ = 0.0f;
        } else if (lastHead_ && lost_ < holdSeconds) {
            out.headValid = true; out.head = *lastHead_; lost_ += dt; ++held_;
        } else {
            out.headValid = false; lastHead_.reset();
        }
        for (std::size_t i = 0; i < 2; ++i) {
            for (int kind = 0; kind < 2; ++kind) {
                auto& pose = kind == 0 ? out.aim[i] : out.grip[i];
                auto& last = kind == 0 ? lastAim_[i] : lastGrip_[i];
                if (pose.has_value() && !bad(*pose) && !(last && jump(*pose, *last, maxHandSpeed))) last = *pose;
                else if (last && out.headValid) { pose = last; ++held_; }
                else { pose.reset(); last.reset(); }
            }
        }
        return out;
    }
    [[nodiscard]] int heldSamples() const { return held_; }
private:
    std::optional<engine::vr::Pose> lastHead_;
    std::array<std::optional<engine::vr::Pose>, 2> lastAim_, lastGrip_;
    float lost_ = 0.0f;
    int held_ = 0;
};

// Remote-player tracking arrives at the replication rate (a few times a second to a few tens); drawn as it arrives the
// body steps. Smoothing eases the drawn pose toward each new sample: positions and curls linearly, orientations by
// shortest-path normalized lerp. A move larger than `snapDistance` (a teleport or a respawn) snaps instead of gliding.
[[nodiscard]] inline engine::vr::Pose SmoothPose(const engine::vr::Pose& from, const engine::vr::Pose& to, float alpha)
{
    namespace v = engine::vr;
    v::Pose out;
    out.position = v::Add(from.position, v::Scale(v::Subtract(to.position, from.position), alpha));
    const float dot = from.orientation.x * to.orientation.x + from.orientation.y * to.orientation.y
                    + from.orientation.z * to.orientation.z + from.orientation.w * to.orientation.w;
    const float sign = dot < 0.0f ? -1.0f : 1.0f;
    float q[4] = { from.orientation.x + (sign * to.orientation.x - from.orientation.x) * alpha,
                   from.orientation.y + (sign * to.orientation.y - from.orientation.y) * alpha,
                   from.orientation.z + (sign * to.orientation.z - from.orientation.z) * alpha,
                   from.orientation.w + (sign * to.orientation.w - from.orientation.w) * alpha };
    const float length = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (length < 1e-6f) return to;
    out.orientation = { q[0] / length, q[1] / length, q[2] / length, q[3] / length };
    return out;
}

[[nodiscard]] inline engine::vr::Tracking SmoothTracking(const engine::vr::Tracking& from, const engine::vr::Tracking& to, float alpha,
                                                         float snapDistance = 3.0f)
{
    namespace v = engine::vr;
    if (!from.headValid || !to.headValid || v::Length(v::Subtract(from.head.position, to.head.position)) > snapDistance) return to;
    alpha = std::clamp(alpha, 0.0f, 1.0f);
    v::Tracking out = to;
    out.head = SmoothPose(from.head, to.head, alpha);
    for (std::size_t i = 0; i < 2; ++i) {
        if (from.aim[i] && to.aim[i]) out.aim[i] = SmoothPose(*from.aim[i], *to.aim[i], alpha);
        if (from.grip[i] && to.grip[i]) out.grip[i] = SmoothPose(*from.grip[i], *to.grip[i], alpha);
        for (std::size_t k = 0; k < 2; ++k) out.curl[i][k] = from.curl[i][k] + (to.curl[i][k] - from.curl[i][k]) * alpha;
    }
    return out;
}

inline scene::BodyHand BodyHandFromGrip(const engine::vr::Pose& grip, int side, float trigger, float squeeze)
{
    namespace v = engine::vr;
    const float mirror = side == 0 ? 1.0f : -1.0f;
    scene::BodyHand hand;
    hand.active = true;
    hand.wrist = v::Add(grip.position, v::Rotate(grip.orientation, { kGripToWristLeft.x * mirror, kGripToWristLeft.y, kGripToWristLeft.z }));
    hand.along = v::Rotate(grip.orientation, { 0.0f, 0.0f, -1.0f });
    hand.palm = v::Rotate(grip.orientation, { mirror, 0.0f, 0.0f });
    hand.trigger = trigger;
    hand.grip = squeeze;
    return hand;
}

// Poses `body` from tracking. `offset` is added to every tracked position: zero for the local player's world-space
// tracking, the player's anchor (feet) for tracking replicated relative to it. eyeAhead / eyeUp put the head joint behind
// and below the eyes. curls: { trigger, grip } per hand, when the controllers' buttons are known (the local player).
inline void PoseBodyFromTracking(scene::BodyPose& body, const engine::vr::Tracking& tracking, engine::Vec3 offset, float eyeAhead,
                                 float eyeUp, bool hideHead, const std::array<std::array<float, 2>, 2>& curls = {}, const BodyCalibration* calibration = nullptr)
{
    namespace v = engine::vr;
    if (!tracking.headValid) {
        body.active = false;
        body.hideHead = false;
        for (auto& hand : body.hands) hand.active = false;
        return;
    }
    const auto& h = tracking.head;
    auto eyes = v::Add(h.position, offset);
    if (calibration != nullptr) eyes.y = calibration->BodyEyeY(eyes.y);
    const auto level = v::Rotate(v::Yaw(v::PlanarYaw(h.orientation)), { 0.0f, 0.0f, -1.0f });
    body.active = true;
    body.hideHead = hideHead;
    body.maxCrouch = 0.75f;
    body.maxLean = 0.45f;
    body.head = { eyes.x - level.x * eyeAhead, eyes.y - eyeUp, eyes.z - level.z * eyeAhead };
    body.look = v::Rotate(h.orientation, { 0.0f, 0.0f, -1.0f });
    body.facing = level;
    for (std::size_t i = 0; i < 2; ++i) {
        const auto& pose = tracking.grip[i] ? tracking.grip[i] : tracking.aim[i];
        if (!pose) { body.hands[i].active = false; continue; }
        auto grip = *pose;
        grip.position = v::Add(grip.position, offset);
        body.hands[i] = BodyHandFromGrip(grip, static_cast<int>(i), curls[i][0], curls[i][1]);
    }
}

} // namespace ce::character
