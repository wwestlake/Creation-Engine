#pragma once

#include "Scene/Components.h"
#include "engine/vr_gameplay.h"

#include <array>

// docs/PLAYER_BODY.md §5: a headset and two controllers pose a character's BodyPose, for the player's own body and for
// other players' bodies from their replicated tracking. One mapping, so every viewer sees the same reach.
namespace ce::character
{
// Where the wrist sits in a controller's grip space (OpenXR grip: -Z along the closed fist, +X out of the left palm and
// into the right one): 8 cm behind the grip centre and 2 cm toward the back of the hand. Mirrored for the right hand.
inline const engine::Vec3 kGripToWristLeft{ -0.02f, 0.0f, 0.08f };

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
                                 float eyeUp, bool hideHead, const std::array<std::array<float, 2>, 2>& curls = {})
{
    namespace v = engine::vr;
    if (!tracking.headValid) {
        body.active = false;
        body.hideHead = false;
        for (auto& hand : body.hands) hand.active = false;
        return;
    }
    const auto& h = tracking.head;
    const auto eyes = v::Add(h.position, offset);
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
