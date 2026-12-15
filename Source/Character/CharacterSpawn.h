#pragma once

#include <functional>

#include <juce_core/juce_core.h>

#include <entt/entt.hpp>

#include "Character/CharacterAppearance.h"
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
    float areaWidth = 0.0f;        // the Player Start's arrival area (PossessionSpawn), metres
    float areaDepth = 0.0f;
};

// Builds a runtime character for a Player Start: one physics/possession root entity (scale 1, yaw only) with the asset's
// skinned mesh parts as children (BuildCharacterBody). The root carries CharacterInstanceRef (state "playerSlotId" binds it
// to the slot, "runtimeSpawned" marks it as made here) and RuntimeSpawnedCharacter. The root stands at a free spot of the
// Player Start's arrival area (ChooseArrivalSpot), facing the marker's way.
// Used by Play in Editor and by the standalone client, so both build the same character.
// The caller must hold world.RegistryMutex(). Returns entt::null and sets `error` on failure, leaving the World untouched.
entt::entity SpawnCharacter(engine::World& world, const scene::AssetCatalog& catalog, const SpawnRequest& request,
                            juce::String& error);

// Replaces the body of a character root: its CharacterBodyPart children are destroyed and the asset's mesh parts are made
// again, each with an Animator over the locomotion clips starting on Idle. Records the body facts the first-person view
// needs in the root's CharacterInstanceRef.state: "headHeightMeters" and "headForwardMeters" (the head joint in the bind
// pose, root space, body scale 1) and "visualGroundOffsetMeters". The caller must hold world.RegistryMutex().
bool BuildCharacterBody(engine::World& world, const scene::AssetCatalog& catalog, entt::entity root,
                        const juce::String& characterAssetId, const juce::String& displayName, juce::String& error);

// The runtime-spawned character for `slotId`, or entt::null. The caller must hold world.RegistryMutex().
entt::entity FindSpawnedCharacter(const entt::registry& registry, const juce::String& slotId);

// Where a character arriving at `marker` stands: the marker's point when the area is 0 x 0, otherwise the first spot of a
// fixed, slot-seeded sequence inside the area that is at least `clearance` metres from every other character root (the
// least crowded candidate when none is). Height and facing are the marker's.
engine::Vec3 ChooseArrivalSpot(const entt::registry& registry, const scene::Transform& marker, float areaWidth,
                               float areaDepth, const juce::String& slotId, float clearance = 0.9f);

// The one character per player slot, run whenever a world is started or its scene changes, before players are bound.
// A world checkpoint keeps spawned character roots (place, facing, appearance) without their bodies; each restored root is
// adopted again as its slot's character and given a fresh body. Restored copies beyond the first for a slot, which older
// checkpoints held because they saved the whole character each run, are removed. Then every Player Start slot that still
// has no character gets one. `log` receives problems. Takes world.RegistryMutex() itself.
void SpawnPlayerCharacters(engine::World& world, const scene::AssetCatalog& catalog,
                           const std::function<void(const juce::String&)>& log);

// Appearance setters and CharacterPartNames are defined inline in Character/CharacterAppearance.h so server-only
// targets can write replicated appearance state without pulling in rendering/asset catalog dependencies.

// Brings every spawned character's body up to date with its appearance: rebuilds it when the body asset changed, then
// applies scale, hidden parts and tints. Cheap when nothing changed (one serial compare per character). Takes the lock.
void RefreshCharacterBodies(engine::World& world, const scene::AssetCatalog& catalog,
                            const std::function<void(const juce::String&)>& log);

// The first-person eye of a character root, from its body facts and appearance: `eyeUp` and `eyeAhead` are the eye's
// offset from the head joint (game settings). Returns false when the root has no body facts.
struct EyePoint { float height = 0.0f, ahead = 0.0f; };
bool CharacterEye(const entt::registry& registry, entt::entity root, float eyeUp, float eyeAhead, EyePoint& eye);
} // namespace ce::character
