#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace ce
{
class Mesh;
class Material;
}

namespace ce::render
{
// Vegetation and scatter (scene::Vegetation, docs/VEGETATION.md). Pure arithmetic on column-major 4x4 matrices, so it is tested
// without a GL context; the viewport hands the result to its instanced mesh path (lit, shadowed).
using Matrix = std::array<float, 16>;

struct VegetationSettings {
    float sizeX = 20.0f, sizeZ = 20.0f;
    int count = 200;
    int seed = 1;
    float minScale = 0.8f, maxScale = 1.2f;
    bool randomYaw = true;
    float lodDistance = 30.0f, maxDistance = 80.0f;
    float windStrength = 0.15f, windSpeed = 1.5f, windDirectionDegrees = 0.0f;
};

// One copy, in the vegetation entity's space.
struct VegetationInstance {
    float x = 0, z = 0, yaw = 0, scale = 1;
    float keep = 0;    // 0..1: copies with smaller values survive thinning longest
    float phase = 0;   // wind phase
    std::uint32_t index = 0;   // position in the scatter: with the entity, the copy's stable identity (gameplay::VegetationWorld)
};

// Copies the server has changed (felled, harvested ...): scatter index -> state byte. Absent = intact. Drawn copies skip them.
using VegetationStates = std::unordered_map<std::uint32_t, std::uint8_t>;

// A template's mesh part: its mesh, its material and where it sits relative to the template.
struct VegetationPart {
    std::shared_ptr<Mesh> mesh;
    std::shared_ptr<Material> material;
    Matrix local{};
};

struct VegetationModel {
    std::vector<VegetationPart> parts;
    float baseY = 0.0f, height = 1.0f;   // of the whole template, in its own space (sway grows from base to top)
};

// The copies of one vegetation entity drawn this frame, by part.
struct VegetationDraw {
    std::shared_ptr<Mesh> mesh;
    std::shared_ptr<Material> material;
    std::vector<float> matrices;   // 16 floats per copy
    std::size_t count = 0;
    bool castShadows = true;
};

struct VegetationFrameStats {
    int near = 0, far = 0, culled = 0, removed = 0;
};

[[nodiscard]] std::vector<VegetationInstance> ScatterVegetation(const VegetationSettings& settings);

// Appends this frame's draws: copies within lodDistance use `near`, those up to maxDistance use `far` (or `near` when `far`
// has no parts) after even thinning, those beyond are culled. Wind shears each copy about the model's base.
void BuildVegetationFrame(const VegetationSettings& settings, const std::vector<VegetationInstance>& instances, const Matrix& world,
                          const VegetationModel& near, const VegetationModel& far, const std::array<float, 3>& camera, double seconds,
                          bool castShadows, std::vector<VegetationDraw>& out, VegetationFrameStats& stats,
                          const VegetationStates* states = nullptr);

[[nodiscard]] Matrix Multiply(const Matrix& a, const Matrix& b);
[[nodiscard]] Matrix AffineInverse(const Matrix& m);
} // namespace ce::render
