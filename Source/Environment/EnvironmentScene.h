#pragma once

#include "Environment/EnvironmentVolumes.h"

#include <entt/entt.hpp>

namespace ce::environment
{
// The scene's environmental volumes in world space: every visible EnvironmentVolume entity, and the water under every water
// body's surface (docs/ENVIRONMENT_VOLUMES.md). Water volumes carry the transition of their body; others their own.
[[nodiscard]] std::vector<Volume> CollectVolumes(const entt::registry& registry);
} // namespace ce::environment
