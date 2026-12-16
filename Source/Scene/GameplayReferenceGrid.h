#pragma once

#include <optional>
#include "Scene/Components.h"

namespace ce::scene
{
// A non-rendering scene settings entity travels through the existing
// persistent scene and multiplayer snapshot paths.
inline constexpr const char* kGameplayReferenceGrid = "engine.presentation.referenceGrid";

inline entt::entity GameplayReferenceGridEntity(const entt::registry& registry)
{
    const auto rows = registry.view<const InstanceId>();
    for (const auto entity : rows)
        if (rows.get<const InstanceId>(entity).value == kGameplayReferenceGrid) return entity;
    return entt::null;
}

inline std::optional<bool> GameplayReferenceGrid(const entt::registry& registry)
{
    const auto entity = GameplayReferenceGridEntity(registry);
    if (entity == entt::null) return std::nullopt;
    const auto* flags = registry.try_get<const SceneFlags>(entity);
    return flags != nullptr && flags->visible;
}
} // namespace ce::scene
