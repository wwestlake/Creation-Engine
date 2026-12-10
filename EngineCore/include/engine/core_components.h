#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>

#include "engine/math.h"

namespace ce::engine {

// Framework-agnostic transform component. The scene-composition layer's
// own ce::scene::Transform (Source/Scene/Components.h) is JUCE-facing
// (juce::Vector3D<float>) and unreachable from CreationEngineServer or
// EngineCore. It is shared with the scene composition layer through a type
// alias so host capabilities and editor controls update one component pool.
// The simulation zone an entity belongs to (see large_world.h). An entity without one is in zone 0, whose frame is the world
// origin, so worlds that never create a zone behave exactly as before. A Transform is local to its zone's frame.
struct ZoneMember {
    std::uint32_t zone = 0;
};

struct Transform {
    Vec3 position;
    Vec3 eulerRotationRadians;
    Vec3 scale{ 1.0f, 1.0f, 1.0f };
};

// Per-entity runtime color multiplier, applied on top of whatever
// Material a MeshRenderer references (Render/Scene/Material.h) rather
// than mutating the Material itself -- a Material is a shared asset
// (MeshRenderer's own comment: "several entities can point at the same
// Mesh/Material without duplicating GPU resources"), so a script tinting
// one entity red must never bleed into every other entity sharing that
// Material. Same "share the immutable asset data, not the per-instance
// state" split as Animator vs its shared clip data. Defaults to
// {1,1,1}: identity multiply, i.e. no visible change until a script/node
// graph updates it. The render boundary multiplies it into the material
// albedo at draw time.
struct Tint {
    Vec3 color{ 1.0f, 1.0f, 1.0f };
    // Per-instance opacity, multiplied into the material's. Below 1 the object is drawn in the sorted blended pass, so any
    // object can fade in or out without its own translucent material.
    float opacity = 1.0f;
};

// Per-entity overrides for a compiled material graph's named Scalar/
// Vector Parameter nodes (ce::material::CompileMaterialGraph), applied
// on top of ce::Material's own current parameterFloatValues/
// parameterColorValues the same way Tint overrides albedo above -- same
// shared-asset-vs-per-instance-override split, same reason (a Material
// can be shared by many entities; a script driving one entity's color
// must not bleed into the rest). Set by FRust via
// EngineFrustHost::setMaterialColorParameter/setMaterialScalarParameter.
// Absent entirely for entities nothing has ever driven -- they just read
// straight from the Material's own values.
struct MaterialParameterOverrides {
    std::unordered_map<std::string, Vec3> colors;
    std::unordered_map<std::string, float> scalars;
};

} // namespace ce::engine
