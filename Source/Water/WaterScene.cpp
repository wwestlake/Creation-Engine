#include "Water/WaterScene.h"

#include "Environment/EnvironmentVolumes.h"
#include "Scene/Components.h"
#include "Scene/TransformHierarchy.h"

#include <algorithm>

namespace ce::water
{
std::vector<Body> CollectWaterBodies(const entt::registry& registry)
{
    std::vector<Body> bodies_;
    for (const auto [entity, water] : registry.view<const scene::WaterBody>().each()) {
        if (const auto* flags = registry.try_get<const scene::SceneFlags>(entity); flags && !flags->visible) continue;
        const auto world = scene::WorldModelMatrix(registry, entity);
        Body body;
        if (const auto* instance = registry.try_get<const scene::InstanceId>(entity); instance && instance->value.isNotEmpty())
            body.id = instance->value.toStdString();
        else
            body.id = std::to_string(static_cast<std::uint32_t>(entity));
        body.ocean = water.kind == scene::WaterBody::Kind::ocean;
        body.centreX = world.mat[12];
        body.centreZ = world.mat[14];
        body.halfX = std::max(0.0f, water.size.x * 0.5f);
        body.halfZ = std::max(0.0f, water.size.z * 0.5f);
        const float y = world.mat[13];
        if (body.ocean) {
            body.level = y;
            body.bottom = -1e30f;
            body.top = y;
        } else {
            // The entity marks the basin's rim; the basin is size.y deep below it.
            body.top = y;
            body.bottom = y - std::max(0.0f, water.size.y);
            body.volume = std::max(0.0f, water.volume);
            body.level = LakeLevel(body.bottom, body.top, body.halfX, body.halfZ, body.volume);
        }
        body.buoyancy = water.buoyancy;
        body.drag = water.drag;
        body.colour = { water.colour.x, water.colour.y, water.colour.z };
        if (environment::Medium medium; environment::WaterPreset(water.preset.toStdString(), medium, body.colour)) {}
        body.opacity = water.opacity;
        body.waveHeight = water.waveHeight;
        body.waveLength = water.waveLength;
        body.waveSpeed = water.waveSpeed;
        bodies_.push_back(std::move(body));
    }
    return bodies_;
}

} // namespace ce::water
