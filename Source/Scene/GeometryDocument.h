#pragma once

#include "GeneratedGeometry.h"
#include <juce_data_structures/juce_data_structures.h>

namespace ce::scene
{
[[nodiscard]] Geometry ValidateGeometry(GeometryData input, juce::String& error);
// exact: every float as stored (persistence). compact: quantized normals and material weights, deflated; for replication to
// clients, which only draw it.
enum class GeometryEncoding { exact, compact };
juce::ValueTree WriteGeometry(const juce::Identifier& tag, const GeometryData& data, GeometryEncoding encoding = GeometryEncoding::exact);
[[nodiscard]] Geometry ReadGeometry(const juce::ValueTree& state, juce::String& error);
} // namespace ce::scene
