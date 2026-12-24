#pragma once

#include "Character/HumanMorph.h"

#include "Render/Scene/Light.h"
#include "Render/TerrainDebug.h"
#include "Render/Vegetation.h"
#include "Water/Water.h"
#include "Environment/EnvironmentVolumes.h"

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <JuceHeader.h>
#include "Scene/GeneratedGeometry.h"
#include "Scene/Components.h"

namespace ce {
class Mesh;
class Material;
namespace gl { class Texture2D; }
}

namespace ce::render {

// One entity's fully-resolved, render-ready state, copied out of the live
// World registry once per update tick (ViewportComponent::PublishFrameSnapshot,
// called from MainComponent::timerCallback() every tick -- whether or not
// isPlaying_, since edit-mode changes need to reach the viewport too) so
// renderOpenGL()'s draw pass never touches world_.Registry() or
// world_.RegistryMutex() at all. Generalizes the double-buffer copy-out
// PhysicsRenderState already proves out for physics alone
// (Source/Physics/PhysicsComponents.h) to the whole draw pass. Engine Loop
// Decoupling plan, Phase 2.
//
// Desktop gizmo picking/dragging and mouse-click selection remain editor
// interaction state rather than renderable state. They execute on the JUCE
// message thread and publish only the tiny gizmo draw description the render
// thread needs; the renderer does not read world_.Registry() for desktop
// interaction. This snapshot is scoped to the continuous draw pass only --
// mesh rendering, materials, skeletal animation -- which is the actual
// "render and update everything
// at once" problem reported: physics/possession/animation and the render
// loop fighting over one shared, live registry every single frame.
struct RenderableEntity {
    juce::Matrix3D<float> worldTransform;
    std::shared_ptr<Mesh> mesh;
    std::shared_ptr<Material> material;
    // Selection highlight and any runtime engine::Tint are both already
    // resolved into this single color at snapshot-build time -- render
    // itself never needs to know which entity is selected.
    juce::Vector3D<float> tint{ 1.0f, 1.0f, 1.0f };
    float opacity = 1.0f;   // engine::Tint::opacity; below 1 the object draws blended
    std::unordered_map<std::string, float> parameterScalarOverrides;
    std::unordered_map<std::string, juce::Vector3D<float>> parameterColorOverrides;
    // Empty for a non-skinned entity. Already sampled/blended/skinned this
    // tick (Animator playback advances once per update tick here, at
    // snapshot-build time -- not once per render frame as before,
    // matching physics' own fixed-tick-not-render-tick cadence).
    std::vector<juce::Matrix3D<float>> boneMatrices;
    character::HumanMorph humanMorph;
    scene::Geometry generated;
    // Terrain chunks (scene::TerrainChunk): their level of detail and an id for the chunk view; -1 for anything else. `overlay`
    // marks a collision-geometry overlay drawn over a terrain chunk rather than a surface of its own.
    int terrainLevel = -1;
    std::uint32_t terrainId = 0;
    bool overlay = false;
    std::array<float, 3> wave{ 0.0f, 0.0f, 0.0f };   // a water surface's waves: height, length, speed (metres, metres, m/s)
    bool twoSided = false;                            // drawn from both sides (a water surface, seen from below too)
};

// A particle emitter as the render thread needs it: settings, where it is, what to draw with, and this tick's requests.
// The render thread keeps each emitter's particles between snapshots, keyed by id.
struct ParticleEmitterSnapshot {
    std::uint32_t id = 0;
    juce::Matrix3D<float> worldTransform;
    scene::ParticleEmitter settings;            // runtime request fields cleared
    int burst = 0;                              // extra particles requested since the last snapshot
    int restartSerial = 0;
    std::vector<std::array<float, 4>> spawns;   // one-shot copies: world x, y, z, particle count
    const gl::Texture2D* texture = nullptr;     // owned by the asset catalog
    std::shared_ptr<Mesh> mesh;                 // RenderMode::mesh
    std::shared_ptr<Material> material;
};

// Collision geometry particles bounce off: an authored collider (placed by position and rotation, as physics places it) or a
// generated static triangle collider (placed by its full transform). Collected only while an emitter asks for collision.
struct ParticleColliderSnapshot {
    enum class Kind { box, sphere, capsule, triangles };
    Kind kind = Kind::box;
    juce::Matrix3D<float> world;
    std::array<float, 3> halfExtents{};
    float radius = 0.0f, halfHeight = 0.0f;
    std::shared_ptr<const scene::GeometryData> geometry;   // triangles
};

// A decal as the render thread needs it: its box (world transform with the decal's size applied) and settings.
struct DecalSnapshot {
    juce::Matrix3D<float> worldTransform;
    scene::Decal settings;
    const gl::Texture2D* texture = nullptr;   // held by the viewport's effect textures
};

// A vegetation entity (scene::Vegetation) with its template models resolved at snapshot time.
struct VegetationSnapshot {
    std::uint64_t id = 0;
    std::string entity;   // the entity's instance id (empty when it has none): names its copies' state
    std::shared_ptr<const VegetationStates> states;   // copies changed by the server; null = all intact
    Matrix world{};
    VegetationSettings settings;
    bool castShadows = true;
    VegetationModel near, far;
    std::string problem;   // why it draws nothing (no such template, template has no mesh); empty when fine
};

struct FrameSnapshot {
    bool gameplayReferenceGrid = false;
    std::vector<RenderableEntity> renderables;
    std::vector<DecalSnapshot> decals;
    std::vector<ParticleEmitterSnapshot> emitters;
    std::vector<ParticleColliderSnapshot> particleColliders;
    std::vector<VegetationSnapshot> vegetation;
    std::vector<water::Body> water;   // the scene's water bodies
    std::vector<environment::Volume> volumes;   // the scene's environmental volumes, water included
    std::vector<LocalLight> lights;   // the scene's enabled light entities, in world space
    std::shared_ptr<const TerrainDebugState> terrainDebug;
};

} // namespace ce::render
