#pragma once

#include <juce_core/juce_core.h>
#include <functional>

namespace engine { class World; }

namespace ce::character
{
// A dedicated server has no renderable assets, so a player's character there is a bare root entity: a transform, a
// CharacterInstanceRef carrying the capsule and the player slot, and RuntimeSpawnedCharacter. Clients build the body from the
// replicated definition (RefreshCharacterBodies). Slots come from the scene's Player Starts (PossessionSpawn).

// One root per Player Start slot that has none yet. Takes world.RegistryMutex() itself.
void SpawnServerPlayerRoots(engine::World& world, const std::function<void(const juce::String&)>& log);

// Adds a character root for a further slot at the first Player Start, beside the roots already there, so a scene with
// one Player Start admits as many players as the server's capacity. False when the scene has no usable Player Start.
bool AddServerPlayerSlot(engine::World& world, const juce::String& slotId, const std::function<void(const juce::String&)>& log);
}
