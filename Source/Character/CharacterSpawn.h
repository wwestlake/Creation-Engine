#pragma once

#include <juce_core/juce_core.h>

#include <entt/entt.hpp>

#include "Scene/AssetCatalog.h"
#include "Scene/Components.h"

namespace ce::engine { class World; }

namespace ce::character
{
struct SpawnRequest
{
    juce::String characterAssetId; // the PossessionSpawn's character asset
    juce::String slotId;           // the player slot this character belongs to
    juce::String displayName;
    scene::Transform marker;       // the Player Start's transform: supplies position and yaw only
};

// Builds a runtime character for a Player Start: one physics/possession root entity (scale 1, yaw only) with the asset's
// skinned mesh parts as children, each with an Animator over the locomotion clips (Character/CharacterClips) starting on
// Idle. The root carries CharacterInstanceRef (state "playerSlotId" binds it to the slot) and RuntimeSpawnedCharacter.
// Used by Play in Editor and by the standalone client, so both build the same character.
// The caller must hold world.RegistryMutex(). Returns entt::null and sets `error` on failure, leaving the World untouched.
entt::entity SpawnCharacter(engine::World& world, const scene::AssetCatalog& catalog, const SpawnRequest& request,
                            juce::String& error);

// The runtime-spawned character for `slotId`, or entt::null. The caller must hold world.RegistryMutex().
entt::entity FindSpawnedCharacter(const entt::registry& registry, const juce::String& slotId);
} // namespace ce::character
