#pragma once

#include <vector>

#include <juce_core/juce_core.h>

namespace ce::scene
{
// A production material assigned to one surface of a model part: surfaceId is the source's stable surface id (the glTF
// primitive's material name; DjehutiCAD writes "<body>/surface:<n>"-style ids), materialName an installed material graph.
struct SurfaceMaterial {
    juce::String surfaceId;
    juce::String materialName;
    bool operator==(const SurfaceMaterial&) const = default;
};

// Persisted form, shared by Object Definitions and scenes: [{surface, material}].
inline juce::var SurfaceMaterialsToVar(const std::vector<SurfaceMaterial>& list)
{
    juce::Array<juce::var> out;
    for (const auto& entry : list) {
        auto* object = new juce::DynamicObject();
        object->setProperty("surface", entry.surfaceId);
        object->setProperty("material", entry.materialName);
        out.add(juce::var(object));
    }
    return out;
}

inline std::vector<SurfaceMaterial> SurfaceMaterialsFromVar(const juce::var& value)
{
    std::vector<SurfaceMaterial> out;
    if (const auto* array = value.getArray())
        for (const auto& entry : *array) {
            const auto surface = entry.getProperty("surface", {}).toString().trim();
            const auto material = entry.getProperty("material", {}).toString().trim();
            if (surface.isNotEmpty() && material.isNotEmpty()) out.push_back({ surface, material });
        }
    return out;
}

// The material named for surfaceId, else the part's materialName, else empty (draw the model's own).
inline juce::String MaterialForSurface(const std::vector<SurfaceMaterial>& list, const juce::String& partMaterial,
                                       const juce::String& surfaceId)
{
    for (const auto& entry : list)
        if (entry.surfaceId == surfaceId) return entry.materialName;
    return partMaterial;
}
} // namespace ce::scene
