#include "Character/ServerCharacters.h"

#include "Character/CharacterAppearance.h"
#include "Scene/Components.h"
#include "engine/world.h"

#include <algorithm>
#include <cmath>
#include <set>

namespace ce::character
{
namespace
{
std::set<juce::String> SlotsWithCharacters(const entt::registry& registry)
{
    std::set<juce::String> slots;
    for (const auto entity : registry.view<const scene::CharacterInstanceRef>()) {
        const auto slot = registry.get<const scene::CharacterInstanceRef>(entity).state.getWithDefault("playerSlotId", "").toString();
        if (slot.isNotEmpty()) slots.insert(slot);
    }
    return slots;
}

entt::entity SpawnRoot(engine::World& world, const scene::PossessionSpawn& config, const scene::Transform& marker,
                       const juce::String& slotId, engine::Vec3 position)
{
    auto& registry = world.Registry();
    const auto character = world.CreateEntity();
    registry.emplace<scene::InstanceId>(character, scene::InstanceId{ juce::Uuid().toString() });
    registry.emplace<scene::Name>(character, scene::Name{ slotId + " Character" });
    registry.emplace<scene::Parent>(character, scene::Parent{});
    scene::Transform root = marker; // position and yaw only, as for a rendered spawn
    root.scale = { 1.0f, 1.0f, 1.0f };
    root.eulerRotationRadians.x = 0.0f;
    root.eulerRotationRadians.z = 0.0f;
    root.position = position;
    registry.emplace<scene::Transform>(character, root);
    scene::CharacterInstanceRef instance;
    instance.instanceId = juce::Uuid().toString();
    instance.definitionAssetId = config.characterAssetId;
    instance.state.set("capsuleRadiusMeters", 0.3);
    instance.state.set("capsuleHalfHeightMeters", 0.9);
    instance.state.set("playerSlotId", slotId);
    instance.state.set(kRuntimeSpawned, true);
    registry.emplace<scene::CharacterInstanceRef>(character, std::move(instance));
    registry.emplace<scene::RuntimeSpawnedCharacter>(character, scene::RuntimeSpawnedCharacter{ slotId });
    return character;
}
} // namespace

void SpawnServerPlayerRoots(engine::World& world, const std::function<void(const juce::String&)>& log)
{
    std::lock_guard lock(world.RegistryMutex());
    auto& registry = world.Registry();
    auto present = SlotsWithCharacters(registry);
    const auto starts = registry.view<const scene::PossessionSpawn, const engine::Transform>();
    std::vector<entt::entity> markers(starts.begin(), starts.end());
    for (const auto marker : markers) {
        const auto config = registry.get<const scene::PossessionSpawn>(marker);
        if (config.characterAssetId.isEmpty() || config.playerSlotId.isEmpty() || present.count(config.playerSlotId)) continue;
        const auto transform = registry.get<const engine::Transform>(marker);
        SpawnRoot(world, config, transform, config.playerSlotId, transform.position);
        present.insert(config.playerSlotId);
        if (log) log("Server character root for " + config.playerSlotId);
    }
}

bool AddServerPlayerSlot(engine::World& world, const juce::String& slotId, const std::function<void(const juce::String&)>& log)
{
    std::lock_guard lock(world.RegistryMutex());
    auto& registry = world.Registry();
    if (SlotsWithCharacters(registry).count(slotId)) return true;
    const auto starts = registry.view<const scene::PossessionSpawn, const engine::Transform>();
    entt::entity first = entt::null;
    for (const auto marker : starts)
        if (registry.get<const scene::PossessionSpawn>(marker).characterAssetId.isNotEmpty()) { first = marker; break; }
    if (first == entt::null) return false;
    const auto config = registry.get<const scene::PossessionSpawn>(first);
    const auto transform = registry.get<const engine::Transform>(first);
    // Beside the existing roots, across the marker's facing: 0, +1 m, -1 m, +2 m, ... from the marker.
    const auto count = static_cast<int>(SlotsWithCharacters(registry).size());
    const float across = static_cast<float>((count + 1) / 2) * 1.0f * (count % 2 == 1 ? 1.0f : -1.0f);
    const float yaw = transform.eulerRotationRadians.y;
    auto position = transform.position;
    position.x += std::cos(yaw) * across;
    position.z -= std::sin(yaw) * across;
    SpawnRoot(world, config, transform, slotId, position);
    if (log) log("Server character root for " + slotId + " added at the Player Start");
    return true;
}
}
