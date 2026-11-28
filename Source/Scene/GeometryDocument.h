#pragma once

#include "GeneratedGeometry.h"
#include <juce_data_structures/juce_data_structures.h>

namespace ce::scene
{
[[nodiscard]] Geometry ValidateGeometry(GeometryData input, juce::String& error);
juce::ValueTree WriteGeometry(const juce::Identifier& tag, const GeometryData& data);
[[nodiscard]] Geometry ReadGeometry(const juce::ValueTree& state, juce::String& error);
} // namespace ce::scene
