#include "Environment/EnvironmentScene.h"

#include "Scene/Components.h"
#include "Scene/TransformHierarchy.h"
#include "Water/WaterScene.h"

#include <algorithm>

namespace ce::environment
{
std::vector<Volume> CollectVolumes(const entt::registry& registry)
{
    std::vector<Volume> volumes;
    const auto identify = [&registry](entt::entity entity, Volume& v) {
        if (const auto* instance = registry.try_get<const scene::InstanceId>(entity); instance && instance->value.isNotEmpty())
            v.id = instance->value.toStdString();
        else
            v.id = std::to_string(static_cast<std::uint32_t>(entity));
        if (const auto* name = registry.try_get<const scene::Name>(entity)) v.name = name->value.toStdString();
    };
    for (const auto [entity, source] : registry.view<const scene::EnvironmentVolume>().each()) {
        if (const auto* flags = registry.try_get<const scene::SceneFlags>(entity); flags && !flags->visible) continue;
        const auto world = scene::WorldModelMatrix(registry, entity);
        Volume v;
        identify(entity, v);
        v.global = source.global;
        const float cx = world.mat[12], cy = world.mat[13], cz = world.mat[14];
        v.minimum = { cx - source.size.x * 0.5f, cy - source.size.y * 0.5f, cz - source.size.z * 0.5f };
        v.maximum = { cx + source.size.x * 0.5f, cy + source.size.y * 0.5f, cz + source.size.z * 0.5f };
        v.priority = source.priority;
        v.blendDistance = std::max(0.0f, source.blend);
        v.transition = std::max(0.0f, source.transition);
        auto& m = v.medium;
        m.extinction = { source.extinction.x, source.extinction.y, source.extinction.z };
        m.scatter = { source.scatter.x, source.scatter.y, source.scatter.z };
        m.anisotropy = source.anisotropy;
        m.heightFalloff = source.heightFalloff;
        m.heightBase = (source.global ? cy : v.minimum[1]) + source.heightOffset;
        m.noise = source.noise;
        m.noiseScale = source.noiseScale;
        m.wind = { source.wind.x, source.wind.y, source.wind.z };
        m.ambient = source.ambient;
        m.shafts = source.shafts;
        m.lowpassHz = source.lowpass;
        m.gain = source.gain;
        m.reverbWet = source.reverbWet;
        m.reverbRoom = source.reverbRoom;
        m.precipitation = source.precipitation;
        m.snow = source.snow;
        m.clouds = source.clouds;
        volumes.push_back(std::move(v));
    }
    // Water: the space below each body's surface (an ocean's reaches down without end), at a priority above ordinary volumes.
    for (const auto [entity, source] : registry.view<const scene::WaterBody>().each()) {
        if (const auto* flags = registry.try_get<const scene::SceneFlags>(entity); flags && !flags->visible) continue;
        const auto world = scene::WorldModelMatrix(registry, entity);
        Volume v;
        identify(entity, v);
        v.water = true;
        v.priority = 1000;
        v.blendDistance = 0.0f;   // the surface is a hard edge; the transition eases the crossing
        v.transition = std::max(0.0f, source.transition);
        const bool ocean = source.kind == scene::WaterBody::Kind::ocean;
        const float cx = world.mat[12], y = world.mat[13], cz = world.mat[14];
        const float hx = std::max(0.0f, source.size.x * 0.5f), hz = std::max(0.0f, source.size.z * 0.5f);
        const float bottom = ocean ? -1e6f : y - std::max(0.0f, source.size.y);
        const float level = ocean ? y : water::LakeLevel(bottom, y, hx, hz, source.volume);
        if (!ocean && !(level > bottom)) continue;
        v.surface = level;
        v.minimum = { ocean ? -1e6f : cx - hx, bottom, ocean ? -1e6f : cz - hz };
        v.maximum = { ocean ? 1e6f : cx + hx, level, ocean ? 1e6f : cz + hz };
        Colour surfaceColour{};
        if (!WaterPreset(source.preset.toStdString(), v.medium, surfaceColour)) {
            WaterPreset("clear", v.medium, surfaceColour);   // the audio and scattering shape; the fields below replace the look
            v.medium.extinction = { source.extinction.x, source.extinction.y, source.extinction.z };
            v.medium.scatter = { source.scatter.x, source.scatter.y, source.scatter.z };
            v.medium.shafts = source.shafts;
            v.medium.caustics = source.caustics;
            v.medium.lowpassHz = source.lowpass;
        }
        volumes.push_back(std::move(v));
    }
    return volumes;
}
} // namespace ce::environment
