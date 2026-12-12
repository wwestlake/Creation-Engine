#pragma once

#include "Water/Water.h"

#include <entt/entt.hpp>

namespace ce::water
{
// Every visible WaterBody of a scene registry, in world space (docs/WATER.md).
[[nodiscard]] std::vector<Body> CollectWaterBodies(const entt::registry& registry);
} // namespace ce::water
