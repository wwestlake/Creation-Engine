#pragma once

#include <juce_core/juce_core.h>
#include <juce_data_structures/juce_data_structures.h>

#include "engine/world.h"
#include "engine/zones.h"
#include "Scene/Components.h"

namespace ce::scene
{
class EngineSceneSerializer final
{
public:
    static juce::ValueTree serializeScene(ce::engine::World& world);
    static bool restoreScene(ce::engine::World& world, const juce::ValueTree& state);
    // With `zones`, root entities are placed by their absolute (double) saved position into zones; without, positions are local.
    static bool appendScene(ce::engine::World& world, const juce::ValueTree& state, ce::engine::ZoneManager* zones = nullptr);

private:
    static bool applyScene(ce::engine::World& world, const juce::ValueTree& state, bool replace, ce::engine::ZoneManager* zones = nullptr);
};
}
