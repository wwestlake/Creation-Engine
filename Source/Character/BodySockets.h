#pragma once
// Body sockets on a viewer (docs/EQUIPMENT.md): where a character's sockets are this frame, from its posed joints, and
// where its equipment entities are drawn. The server only estimates sockets; anything that draws or reaches uses these.
#include <map>
#include <optional>
#include <vector>

#include <entt/entt.hpp>
#include <juce_core/juce_core.h>
#include <juce_opengl/juce_opengl.h>

#include "Items/Equipment.h"
#include "Scene/Components.h"

namespace ce::character
{
// Runtime-only, on an animated body part: each joint's world matrix from this frame's evaluation (written by the
// viewport while it draws).
struct EvaluatedJoints {
    std::vector<juce::Matrix3D<float>> world;
};

// The game's sockets for a viewer; a name not listed falls back to the Engine's standard set.
using SocketTable = std::map<juce::String, items::Socket>;
[[nodiscard]] const items::Socket* FindSocket(const SocketTable& table, const juce::String& name);

// Each joint's model-space matrix from the local transforms an evaluation produced.
[[nodiscard]] std::vector<juce::Matrix3D<float>> JointModelFromLocal(const scene::Skeleton& skeleton,
                                                                    const std::vector<juce::Matrix3D<float>>& local);

// The socket's pose in the world, from the posed body under character root `root`; nullopt until it is drawn.
[[nodiscard]] std::optional<items::Pose> SocketWorld(const entt::registry& registry, entt::entity root, const items::Socket& socket);

// After a frame's animation: where each equipment entity (AttachedComponent with an item) should be drawn instead of
// its own transform, keyed by entity. `hidden` gets the equipment the viewer should not see (at the head of a body whose
// head is hidden for its viewer).
[[nodiscard]] std::map<entt::entity, juce::Matrix3D<float>> EquipmentPlacements(const entt::registry& registry, const SocketTable& table,
                                                                                std::vector<entt::entity>& hidden);

[[nodiscard]] juce::Matrix3D<float> Inverse(const juce::Matrix3D<float>& m);
[[nodiscard]] juce::Matrix3D<float> PoseMatrix(const items::Pose& pose, const juce::Vector3D<float>& scale);
} // namespace ce::character
