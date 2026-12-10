#pragma once

#include <juce_core/juce_core.h>
#include <juce_data_structures/juce_data_structures.h>

#include "engine/world.h"
#include "engine/zones.h"
#include "Scene/Components.h"
#include "Scene/SceneWriteMode.h"

namespace ce::scene
{
class EngineSceneSerializer final
{
public:
    static juce::ValueTree serializeScene(ce::engine::World& world, SceneWriteMode mode = SceneWriteMode::full);
    // Drops the cached compact surface encodings replication snapshots reuse (a world that stops no longer needs them).
    static void releaseReplicationEncodings();
    static bool restoreScene(ce::engine::World& world, const juce::ValueTree& state);
    // With `zones`, root entities are placed by their absolute (double) saved position into zones; without, positions are local.
    static bool appendScene(ce::engine::World& world, const juce::ValueTree& state, ce::engine::ZoneManager* zones = nullptr);

    // One entity, exactly as a scene save writes it (an "Entity" node; parentId is the live parent's id). Caller holds the registry lock.
    static juce::ValueTree writeEntity(entt::registry& registry, entt::entity entity, SceneWriteMode mode = SceneWriteMode::full);
    // Replaces every persisted component of a live entity with what `entityNode` describes: what writeEntity gives, edited.
    // parentId names a live entity (absent: unparented). For authoring (unzoned) worlds. Caller holds the registry lock.
    static bool applyEntity(entt::registry& registry, entt::entity entity, const juce::ValueTree& entityNode, juce::String& error);

private:
    static bool applyScene(ce::engine::World& world, const juce::ValueTree& state, bool replace, ce::engine::ZoneManager* zones = nullptr);
};
}
