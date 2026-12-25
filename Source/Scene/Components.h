#pragma once

#include <array>
#include <memory>
#include <vector>

#include <creation/assets/AssetTypes.h>
#include <entt/entt.hpp>
#include <juce_core/juce_core.h>
#include <juce_graphics/juce_graphics.h>
#include <juce_opengl/juce_opengl.h>

#include "engine/core_components.h"
#include "engine/math.h"
#include "Render/Scene/Animation.h"
#include "Scene/SurfaceMaterial.h"

namespace ce
{
class Material;
class Mesh;
}

namespace ce::scene {

// This folder (Source/Scene/) is the editable scene composition layer —
// entities placed by a designer, living in the same ce::engine::World
// the game itself will simulate against. It's distinct from
// Source/Render/Scene/, which holds rendering-primitive types (Mesh,
// Material, Camera, Light) with no notion of "a scene" at all.

struct Name {
    juce::String value;
};

// Scene/Game VFS Rearchitecture plan, Phase 1: a stable, persistent identity
// that survives across saves -- unlike the entt::entity handle (a live,
// per-session ECS identity that entt is free to reuse across
// create/destroy), this is minted exactly once, when an entity is first
// placed into a scene, and never regenerated. Two jobs: (1) the VFS
// filename segment for this entity's own instance entry once scene storage
// stops being one serialized blob per scene, (2) the serialized
// Parent-reference cross-key, replacing the ephemeral numeric entt id
// EngineSceneSerializer uses for that today (which only round-trips
// correctly within a single save/load pair). Every entity that persists
// into a saved scene gets one; the synthetic SceneRoot and purely
// transient entities (e.g. a possessed character, destroyed on Stop) don't
// need one and don't get one.
struct InstanceId {
    juce::String value;
};

// The editor and runtime share this component type, so inspector changes and
// host capability changes update the same EnTT component pool.
using Transform = engine::Transform;

inline juce::Vector3D<float> ToJuceVector3D(const engine::Vec3& v) { return { v.x, v.y, v.z }; }
inline engine::Vec3 ToVec3(const juce::Vector3D<float>& v) { return { v.x, v.y, v.z }; }

// Replaces the old Transform::ToModelMatrix() method -- ce::engine::Transform
// is a plain framework-agnostic POD with no JUCE-returning methods of its
// own, so the JUCE-specific matrix composition lives here instead, at
// the boundary where it's actually needed (ViewportComponent's render
// loop).
inline juce::Matrix3D<float> ToModelMatrix(const Transform& t) {
    const auto translation = juce::Matrix3D<float>::fromTranslation(ToJuceVector3D(t.position));
    const auto rotation = juce::Matrix3D<float>::rotation(ToJuceVector3D(t.eulerRotationRadians));
    const juce::Matrix3D<float> scaling(t.scale.x, 0.0f, 0.0f, 0.0f, 0.0f, t.scale.y, 0.0f, 0.0f, 0.0f, 0.0f, t.scale.z,
                                         0.0f, 0.0f, 0.0f, 0.0f, 1.0f);
    return translation * rotation * scaling;
}

// Non-owning references to catalog assets (AssetCatalog.h owns the
// shared_ptr originals) — several entities can point at the same Mesh/
// Material without duplicating GPU resources.
struct MeshRenderer {
    std::shared_ptr<Mesh> mesh;
    std::shared_ptr<Material> material;
    // A model part with several surfaces (one glTF primitive each): mesh/material above draw the first surface, these the
    // rest, with the same transform. Each surface's material is resolved per surface (see SurfaceMaterial).
    struct Section {
        std::shared_ptr<Mesh> mesh;
        std::shared_ptr<Material> material;
    };
    std::vector<Section> sections;
};

// Import-owned conversion from an asset's canonical model space to Djehuti
// render space. Applied after skinning so vertices, inverse binds, and
// animated joints remain in one untouched source coordinate system.
struct ImportedModelSpace {
    juce::Matrix3D<float> basis;
};

// A serializable asset identifier. Object definitions use this instead of
// embedding GPU resources, and the viewport resolves it through AssetCatalog.
struct MeshAssetReference {
    juce::String assetId;
    juce::String versionId;
    juce::String packId;
    juce::String packVersion;

    // Which part of the source model this reference addresses -- mirrors
    // ObjectComponentEntry's meshNodeIndex/meshNodeName (ObjectDefinitions.h)
    // exactly. -1 = whole model / first primitive (today's single-mesh
    // behavior). Carried here too, not just on the definition, because
    // ViewportComponent::ResolveProjectAssets resolves from the live
    // entity's component, not the original definition.
    int nodeIndex = -1;
    juce::String nodeName;

    // Scene/Game VFS Rearchitecture plan: which of AssetResolver's three
    // modes (shared/AssetSystem/include/creation/assets/AssetTypes.h) this
    // instance wants -- exact (default, pinned to versionId forever,
    // today's actual always-pinned behavior exactly), latest (always
    // tracks the newest version), or compatibleLatest (prefers versionId,
    // falls back if it's gone). AssetResolver::resolve already implements
    // all three correctly and is already tested (AssetSystemSmoke.cpp) --
    // this field only gives a scene instance somewhere to record which one
    // it wants; a confirmed, real gap (every actual resolution path
    // hardcoded `exact`, so `latest`/`compatibleLatest` were unreachable
    // from a placed instance despite being fully built). Storage only for
    // now -- ResolveProjectAssets (ViewportComponent.cpp) still always
    // resolves by the exact stored assetId/versionId; wiring it to
    // actually re-resolve via AssetResolver::resolve for latest/
    // compatibleLatest is separate, not-yet-scoped follow-up work, not
    // silently claimed done by this field's existence alone.
    creation::assets::AssetReferenceMode referenceMode = creation::assets::AssetReferenceMode::exact;

    // A named material (a material graph asset installed by name) this part draws with instead of its asset's own;
    // empty draws the asset's material. Saved with the scene, so the editor, the Player and every client agree.
    juce::String materialName;
    // Per-surface materials, which win over materialName for their surface. Saved with the scene and copied from the Object
    // Definition's mesh component when the object is placed.
    std::vector<SurfaceMaterial> surfaceMaterials;
};

// Identity and authored behavior remain on the entity rather than inside a
// FRust runtime, so projects can inspect and save them independently.
struct ObjectDefinitionRef {
    juce::String definitionId;
};

struct BehaviorAttachments {
    std::vector<juce::String> podIds;
};

// A Scene owns instances, never the character asset itself. The referenced
// Definition is a suite-wide VFS asset; the rest is durable state belonging
// to this particular placed or player-created character.
struct CharacterInstanceRef {
    juce::String instanceId;
    juce::String definitionAssetId;
    juce::String definitionVersionId;
    juce::String rosterAssetId;
    juce::NamedValueSet state;
};

// Engine-provided scene objects are authored entities, not project assets.
// Their visualization is editor-only, while their configuration remains
// available to the running scene.
enum class BuiltInKind : std::uint8_t {
    spawner,
    playerStart,
    cameraMarker,
    triggerVolume,
    waypoint,
    audioEmitter,
    pointLight,
    spotLight,
    particleEmitter,
    decal,
    impactResponse,
    audioZone
};

struct SceneBuiltIn {
    BuiltInKind kind = BuiltInKind::spawner;
};

// Player Start is one configured use of this durable generic spawner.
// NPC, loot, vehicle, and scripted encounter spawners will use the same
// contract without making Player Start a special asset type.
// A light placed in the scene: a point light shines every way from the entity; a spot light shines along the entity's
// forward axis (-Z of its world transform) in a cone. Colour is linear; intensity is in the same units as the editor's
// point lights; light fades smoothly to nothing at range metres.
struct LightSource {
    enum class Kind { point, spot };
    Kind kind = Kind::point;
    engine::Vec3 color{ 1.0f, 0.9f, 0.75f };
    float intensity = 8.0f;
    float range = 10.0f;
    float innerConeDegrees = 20.0f;   // spot: full brightness inside this half-angle
    float outerConeDegrees = 30.0f;   // spot: nothing outside this half-angle
    bool enabled = true;
    bool castsShadows = false;
};

// A particle emitter: spawns short-lived particles from a shape around the entity and moves them under gravity, a constant
// force and drag. Particles are drawn as camera-facing sprites (soft round by default, or a texture or flipbook), sprites
// stretched along their velocity, flat sprites lying horizontally, or instanced meshes. Particles are presentation only:
// they are simulated where they are drawn (the editor viewport, each game client), never on the server. Emission runs
// along the entity's local +Y.
struct ParticleEmitter {
    enum class Shape { point, sphere, box, cone };
    enum class RenderMode { billboard, stretched, horizontal, mesh };
    enum class Blend { additive, translucent };

    bool playing = true;
    bool looping = true;
    float duration = 2.0f;            // seconds per loop; a one-shot emitter stops emitting after it
    bool prewarm = false;             // a looping emitter starts as if it had already run one loop
    float rate = 30.0f;               // particles per second while emitting
    int burst = 0;                    // particles at the start of each loop
    int maxParticles = 500;
    float lifetimeMin = 1.0f, lifetimeMax = 1.5f;
    float speedMin = 1.0f, speedMax = 2.0f;
    Shape shape = Shape::cone;
    float radius = 0.1f;              // sphere and cone base radius
    engine::Vec3 boxSize{ 1.0f, 1.0f, 1.0f };
    float coneAngleDegrees = 20.0f;
    float gravityScale = 0.0f;        // times -9.81 m/s^2 along world Y
    engine::Vec3 force{ 0.0f, 0.0f, 0.0f };   // constant acceleration in world space (wind, buoyancy)
    float drag = 0.0f;                // fraction of velocity lost per second
    float sizeStart = 0.25f, sizeEnd = 0.05f;
    engine::Vec3 colorStart{ 1.0f, 0.75f, 0.35f }, colorEnd{ 1.0f, 0.2f, 0.05f };   // linear
    float alphaStart = 1.0f, alphaEnd = 0.0f;
    float brightness = 2.0f;          // colour multiplier: above 1 glows through bloom
    float spinMin = 0.0f, spinMax = 0.0f;   // degrees per second
    Blend blend = Blend::additive;
    RenderMode renderMode = RenderMode::billboard;
    float stretch = 0.05f;            // stretched sprites: extra length per metre per second of speed
    juce::String texture;             // image asset (asset:<id or version id>); empty draws a soft round sprite
    int flipbookColumns = 1, flipbookRows = 1;   // the texture as a sheet of frames played over each particle's life
    juce::String mesh;                // render asset id or version id for RenderMode::mesh (its own material, lit and shadowed)
    bool worldSpace = true;           // particles stay where they were emitted when the entity moves
    bool collide = false;             // world-space particles bounce off collision geometry and the plane at collisionHeight
    float collisionHeight = 0.0f;
    float bounce = 0.4f;
    int seed = 0;

    // Runtime requests (not saved): extra particles to emit now, a restart, and one-shot copies of this emitter at world
    // positions (x, y, z, particle count) for impacts. The viewport's snapshot takes them each update tick.
    int pendingBurst = 0;
    int restartSerial = 0;
    std::vector<std::array<float, 4>> pendingSpawns;
};

// A decal: an image projected onto whatever surfaces lie inside the entity's box, along its local -Y (so the entity's +Y
// is the surface's outward normal, as a stamp held above it). The box is `size` metres: X wide, Z long, Y deep. Lit decals
// are lit like a material (sun, lights, shadows, ambient); Multiply darkens what is under it (dirt, scorch, damage) and so
// keeps that surface's own lighting; Additive adds light (glows, markings). Surfaces turned away from the decal's +Y by more
// than angleFadeDegrees are left alone, so a floor decal does not smear down a wall beside it.
struct Decal {
    enum class Blend { lit, multiply, additive };
    juce::String texture;             // image asset (asset:<id or version id>); empty is the colour, square or round
    engine::Vec3 size{ 1.0f, 0.5f, 1.0f };
    engine::Vec3 color{ 1.0f, 1.0f, 1.0f };   // linear, multiplies the texture
    float opacity = 1.0f;
    float roughness = 0.7f;           // lit decals
    float brightness = 1.0f;          // additive decals: above 1 glows through bloom
    float angleFadeDegrees = 70.0f;
    float edgeFade = 0.2f;            // share of the depth (each end) over which the decal fades out
    bool round = false;               // without a texture: a soft disc rather than a square
    int flipbookColumns = 1, flipbookRows = 1, frame = 0;   // one frame of a sheet (FRust can step it)
    int sortOrder = 0;                // overlapping decals draw low to high
    Blend blend = Blend::lit;
    float lifetime = 0.0f;            // as an impact-mark template: seconds a mark stays (fading over its last second); 0 = until replaced
};

// What happens when something hits a surface of one physical material (the Collider's `material`): one entity per
// material, anywhere in the scene. The server picks the response for each new contact at or above minSpeed and sends it
// to the players near the point, who all play it the same way: particles (copies of the `effect` emitter at the point),
// an impact mark (a copy of the `decal` template decal, placed by the server, so players who join later see it too), a
// sound and a haptic pulse for a player whose own body or held object made the contact. Strength scales with speed.
struct ImpactResponse {
    juce::String material;            // physical material id; "default" answers colliders without one
    float minSpeed = 1.0f;            // m/s along the contact normal
    juce::String effect;              // particle emitter (name or instance id) copied at the point; empty = none
    int effectCount = 24;             // particles at twice minSpeed (scaled 0.25x to 2x with speed)
    juce::String decal;               // decal entity (name or instance id) used as the mark template; empty = none
    float decalSize = 1.0f;           // times the template's size
    juce::String sound;               // audio clip asset id; empty = none
    float volume = 1.0f;              // at four times minSpeed (scaled down with speed)
    float hapticAmplitude = 0.6f;     // 0..1 at four times minSpeed; 0 = no pulse
    float hapticSeconds = 0.06f;
};

// An audio emitter: plays a clip from the entity on every game client, from the start of the game (or once a plugin sets
// playing). Spatial emitters are heard from where the entity is (and move with it, with Doppler); a non-spatial one is heard
// the same everywhere, which is how background music plays. A clip longer than 20 seconds is streamed, not decoded whole.
// Emitters are presentation: the server never plays sound.
struct AudioEmitter {
    juce::String clip;                // audio asset id (asset:<id>) or a file name in the game's audio/ folder
    bool playing = true;
    bool loop = true;
    bool spatial = true;
    int bus = 2;                      // 0 sfx, 1 music, 2 ambient, 3 ui
    float volume = 1.0f;
    float pitch = 1.0f;
    float minDistance = 1.0f;         // full volume inside this distance
    float maxDistance = 40.0f;        // silent beyond it
    float lowpass = 20000.0f;         // Hz; 20000 is open
    float highpass = 10.0f;           // Hz; 10 is open
    float reverb = -1.0f;             // send to the listener's space 0..1; -1 = default (spatial sfx and ambient send fully)
    float doppler = 1.0f;             // 0 turns Doppler off
    float fadeIn = 0.0f;              // seconds
};

// An audio zone: one acoustic space, a box `size` metres across centred on the entity (axis-aligned; rotation is ignored).
// While the listener is inside, the space's reverb is heard; sounds on the other side of its walls (a listener inside and a
// sound outside, or the other way round) are turned down to exteriorVolume and muffled to exteriorLowpass. Overlapping
// zones: the higher priority wins, then the smaller. Outside every zone there is no reverb.
struct AudioZone {
    engine::Vec3 size{ 10.0f, 4.0f, 10.0f };
    float roomSize = 0.5f;            // 0..1
    float damping = 0.5f;             // 0..1: high frequencies die away faster
    float wet = 0.3f;                 // 0..1 reverb level
    float width = 1.0f;               // 0..1 stereo width of the reverb
    float exteriorVolume = 0.35f;     // 0..1
    float exteriorLowpass = 1000.0f;  // Hz
    int priority = 0;
};

// Vegetation and scatter: many copies of a template object (an entity, usually hidden, with its child meshes: trunk and
// leaves, a tuft of grass, a rock) spread over the area around this entity, drawn instanced, swaying in the wind, thinned and
// swapped for a simpler far model with distance. The copies stand on this entity's own plane (y = 0 of its space).
// Each copy has a stable identity (this entity's instance id and its index in the scatter) and the server holds its state
// (felled, harvested...), which persists and replicates; collision is optional (collisionRadius). Every client scatters the same
// copies from the seed and skips those the server has changed. See docs/VEGETATION.md.
struct Vegetation {
    juce::String model;               // template entity, by name or instance id
    juce::String farModel;            // drawn beyond lodDistance instead of model; empty = model all the way
    engine::Vec3 size{ 20.0f, 0.0f, 20.0f };   // area (x, z) centred on the entity, in its space
    int count = 200;                  // copies (up to 20000)
    int seed = 1;
    float minScale = 0.8f, maxScale = 1.2f;
    bool randomYaw = true;
    float lodDistance = 30.0f;        // full density, near model, within this distance of the camera
    float maxDistance = 80.0f;        // thinned evenly to none between lodDistance and here
    float windStrength = 0.15f;       // metres of sway at the top of the model
    float windSpeed = 1.5f;           // radians per second
    float windDirection = 0.0f;       // degrees about up, 0 = +x
    bool castShadows = true;
    // Collision (server): each intact copy blocks players as an upright cylinder of this radius and height (metres, before the
    // copy's own scale). 0 = no collision. Only copies near a player have a body (a bounded pool); see docs/VEGETATION.md.
    float collisionRadius = 0.0f;
    float collisionHeight = 2.0f;
};

// A body of water (docs/WATER.md): an ocean (a level surface at the entity's height, everywhere) or a still lake (a box basin
// whose rim is at the entity and whose level comes from its volume). Bodies float and drag in it on the server; clients draw
// its surface with waves, from above and below. The space under the surface is an environmental volume (below) with the
// water's medium: a preset ("clear", "muddy", "deepOcean") or, with no preset, the medium fields here. Rotation is ignored.
struct WaterBody {
    enum class Kind { lake, ocean };
    Kind kind = Kind::lake;
    engine::Vec3 size{ 20.0f, 4.0f, 20.0f };   // x, z: extent (an ocean's drawn extent); y: a lake basin's depth
    float volume = 1200.0f;           // a lake's water, m^3 (authoritative; the level follows from it)
    float buoyancy = 1.0f;            // times each body's own (its physical material's)
    float drag = 0.5f;                // linear drag in the water; angular is half
    engine::Vec3 colour{ 0.05f, 0.25f, 0.3f };   // surface (a preset sets its own)
    float opacity = 0.75f;            // surface, 0..1
    float waveHeight = 0.08f, waveLength = 6.0f, waveSpeed = 1.2f;   // metres, metres, m/s
    juce::String preset = "clear";    // "clear", "muddy", "deepOcean"; empty = the fields below
    engine::Vec3 extinction{ 0.45f, 0.09f, 0.06f };   // 1/m per colour channel
    engine::Vec3 scatter{ 0.05f, 0.35f, 0.45f };
    float shafts = 0.8f, caustics = 0.8f;
    float lowpass = 900.0f;           // Hz, what the listener hears under the surface
    float transition = 0.25f;         // seconds to cross into or out of the water's look and sound
};

// An environmental volume (docs/ENVIRONMENT_VOLUMES.md): a box around the entity (or everywhere, when global) filled with a
// medium that changes what the camera sees (absorption per colour, scattering, fog that thins with height or drifts as smoke
// or dust, light shafts, extra ambient light) and what the listener hears (muffling, quieter, reverb). Overlaps blend by
// priority; edges fade over `blend` metres; the change eases in over `transition` seconds. Ground fog, smoke, sandstorms,
// magical air. Presentation only: the server ignores it.
struct EnvironmentVolume {
    bool global = false;
    engine::Vec3 size{ 10.0f, 4.0f, 10.0f };   // box centred on the entity (axis-aligned; rotation is ignored)
    int priority = 0;
    float blend = 1.0f;               // metres
    float transition = 0.5f;          // seconds
    engine::Vec3 extinction{ 0.05f, 0.05f, 0.05f };   // 1/m per colour channel
    engine::Vec3 scatter{ 0.6f, 0.62f, 0.65f };
    float anisotropy = 0.3f;
    float heightFalloff = 0.0f;       // 1/m; 0 = even density
    float heightOffset = 0.0f;        // where full density starts, above the box's floor
    float noise = 0.0f, noiseScale = 4.0f;
    engine::Vec3 wind{ 0.0f, 0.0f, 0.0f };   // m/s, drifts the noise
    float ambient = 0.0f;
    float shafts = 0.0f;
    float lowpass = 20000.0f, gain = 1.0f, reverbWet = 0.0f, reverbRoom = 0.5f;
    float precipitation = -1.0f;      // weather (docs/WEATHER.md): rain or snow falling around the camera, 0..1;
    float snow = -1.0f;               // 0 rain .. 1 snow;   below 0, each of these three is left to the volumes
    float clouds = -1.0f;             // sky cover 0..1;     beneath (a fog bank does not clear the sky)
};

struct Spawner {
    juce::String spawnId;
    bool enabled = true;
    int maximumActive = 1;
    float respawnDelaySeconds = 0.0f;
};

// A named place where a Game's PlayerSlot may create or restore its selected
// CharacterInstance. The slot name, rather than an EnTT handle, is the stable
// connection between a Game asset and a Scene asset.
struct PossessionSpawn {
    juce::String playerSlotId = "player-1";
    // Authored character asset to instantiate when this Player Start is used.
    // The spawned entity is runtime-only; the marker remains the sole scene
    // object that records the player's initial character choice.
    juce::String characterAssetId;
    // The arrival area, in metres, centred on the marker and turned with its yaw: width across the facing, depth along
    // it. 0 x 0 is the marker's point. Characters spawned here take free spots inside it (Character/CharacterSpawn.h).
    float areaWidth = 0.0f;
    float areaDepth = 0.0f;
};

// Runtime-only identity for a character created by a PossessionSpawn. It is
// deliberately not serialized: Stop restores the authored scene snapshot. A
// world checkpoint keeps the character's root (its place and its appearance,
// CharacterInstanceRef.state "runtimeSpawned") and never its body parts; the
// restored root gets this back and a fresh body (Character/CharacterSpawn.h).
struct RuntimeSpawnedCharacter {
    juce::String playerSlotId;
};

// Runtime-only: one drawn part of a spawned character's body, a child of the
// character root. `node` is the source model node's name (what appearance
// part patterns match); `basis` is its imported model basis at body scale 1.
// Never written to a persistent document: the body is rebuilt from its asset.
struct CharacterBodyPart {
    juce::String node;
    juce::Matrix3D<float> basis;   // the imported model basis as built; body scale is folded into ImportedModelSpace
};

// Runtime-only, on a spawned character root: the appearance serial last applied
// to its body (CharacterInstanceRef.state "appearanceSerial").
struct CharacterBodyApplied {
    std::int64_t serial = -1;
    juce::String bodyAssetId;
    juce::String garments;   // the "garments" state the garment parts were built from
    juce::String garmentProblem;   // why the last fitting left a garment out (shown by game.client.inspect)
    juce::String morphProfile;     // the "morphProfile" state the body parts were morphed with (Character/MorphCatalogueBody.h)
};

// Runtime-only, on a body part built from a worn garment (docs/EQUIPMENT.md, "Worn garments"): the item definition it
// draws. Rebuilt whenever the character's "garments" state changes.
struct CharacterGarmentPart {
    juce::String item;
    entt::entity source = entt::null;   // the body part it was cut from
};

// Runtime-only, on a character root, written every frame by the client that
// looks out of this character's eyes (docs/PLAYER_BODY.md). After the
// character's animation, its body is posed so the head reaches `head`: the
// pelvis drops and the legs bend over planted feet to crouch, the spine bends
// to lean, the neck and head turn to `look`, and the torso turns to `facing`.
// `hideHead` collapses the head for this viewer only (first person, VR).
// One hand of a BodyPose (docs/PLAYER_BODY.md §5): where the wrist goes and which way the hand points, in the world.
// The arm reaches with a two-bone solve (elbow down and out), the clavicle lifts for far reaches, a forearm twist joint
// takes half the wrist roll, and the fingers curl: index from `trigger`, the others from `grip`, the thumb from both.
struct BodyHand {
    bool active = false;
    engine::Vec3 wrist{};                    // world point the hand joint should reach
    engine::Vec3 along{ 0.0f, 0.0f, -1.0f }; // world direction from the wrist to the knuckles
    engine::Vec3 palm{ 0.0f, -1.0f, 0.0f };  // world normal out of the palm
    float trigger = 0.0f, grip = 0.0f;       // finger curl, 0 open .. 1 closed
    // Results of the last evaluation, for inspection: how far the wrist ended from `wrist` (-1 when not solved).
    float reachError = -1.0f;
};

struct BodyPose {
    bool active = false;
    engine::Vec3 head{};                 // world point the head joint should reach
    engine::Vec3 look{ 0.0f, 0.0f, -1.0f };
    engine::Vec3 facing{ 0.0f, 0.0f, -1.0f };
    bool hideHead = false;
    float maxCrouch = 0.6f;              // metres the pelvis may drop
    float maxLean = 0.35f;               // metres the head may move sideways or forward from the body
    std::array<BodyHand, 2> hands{};     // left, right: tracked controllers reach with the body's own arms
    // Results of the last evaluation, for inspection. armsSolved: hands the last evaluation reached with (0..2); a
    // viewer shows its own stand-in hands only while this is 0.
    float crouch = 0.0f, lean = 0.0f, headError = -1.0f;
    int armsSolved = 0;
    juce::String problem;
};

// Compatibility reader for scenes saved before PossessionSpawn existed.
// New authoring must use CharacterInstanceRef + PossessionSpawn; the old
// marker remains only so existing project scenes keep opening correctly.
struct PlayerSpawn {
    float capsuleRadiusMeters = 0.3f;
    float capsuleHalfHeightMeters = 0.9f;
};

// Animation Control plan Phase 3: freezes this entity's own attached
// Pods -- EngineFrustHost::tick skips on_tick for an entity carrying this
// (lifecycle hooks on_spawn/on_begin_play/on_end_play still fire once as
// normal, so pausing/resuming never re-runs or skips one-time setup) --
// while the rest of the world keeps simulating normally. Answers "hard to
// work on an NPC that's trying to kill things": freeze just its decision-
// making, not its rendering or its already-commanded animation (which
// keeps sampling in ViewportComponent regardless, per Animator's own
// playbackSpeed/blend fields further below). Same bool-equivalent marker shape as
// SceneFlags::editorOnly below -- not a data-carrying struct because
// there's nothing to carry, just presence/absence.
struct BehaviorPaused {};

struct ObjectState {
    juce::NamedValueSet values;
};

// Hierarchy grouping (spec section 3.2: "organize placed objects into a
// scene hierarchy/grouping structure"). entt::null means "at the root."
// Any entity can have a Parent — folders (below) are the common case,
// but nothing stops a future feature from nesting an entity under
// another entity directly.
struct Parent {
    entt::entity value = entt::null;
};

// Marks an entity as a pure organizational folder: it has a Name and
// optionally a Parent, but no Transform/MeshRenderer — it's never drawn,
// only used to group other entities in the hierarchy panel.
struct Folder {};

// Marks the one entity that IS the currently-loaded Scene itself -- a real
// Thing with its own metric (Transform), not a privileged engine concept
// (see docs/OBJECT_MODEL.md's "Entity, Thing, Object" section). Every
// entity with no Parent of its own is positioned relative to this one's
// Transform, exactly the same "houses" composition any other parent
// entity provides -- a Scene is not a special case of the hierarchy, it's
// just the one entity everything else in it, directly or indirectly,
// traces its Parent chain back to.
//
// Synthesized fresh by EngineGameDocumentStore::loadScene on every load,
// never persisted (EngineSceneSerializer::serializeScene skips entities
// carrying this) -- there is exactly one per loaded World, always
// reconstructible from the SceneDocumentInfo already being loaded, so
// there's nothing here worth the round-trip complexity of persisting and
// re-detecting it.
struct SceneRoot {
    juce::String sceneId;
};

// Per-entity editor flags, attached to every entity/folder at creation
// time (so nothing has to special-case "missing SceneFlags = default").
// Flat, not cascading — locking or hiding a folder doesn't currently
// affect its children; that's a reasonable follow-up, not implemented
// here since it wasn't asked for.
struct SceneFlags {
    bool visible = true; // false: ViewportComponent skips drawing this entity.
    bool locked = false; // true: this entity can't be reparented (or, once SC4 exists, transform-edited) in the editor.
    // true: this entity exists only for the privileged editor experience
    // (e.g. the VR edit-mode cart) and must not render or be pickable
    // while Play is active -- hidden, not despawned, so re-entering the
    // editor brings it straight back with no respawn logic needed.
    // VR Editor Cart plan Phase 2.
    bool editorOnly = false;
};

// AI4: a skinned mesh's bind-pose skeleton, flattened into a
// cache-friendly array rather than the node-graph shape glTF (or any
// other format) represents it as -- deliberately its own type, not a
// reuse of Render/Import/GltfLoader.h's LoadedSkin/LoadedJoint, so this
// component doesn't depend on which importer happened to produce it.
// Attached alongside MeshRenderer on entities placed from a skinned
// catalog asset (see AssetCatalog::AddFromModel); simply absent on
// non-skinned entities, same "missing component = doesn't apply"
// convention the rest of this file already uses.
//
// AI4 only ever displays the bind pose (localBindTransform as-is, no
// animation). AI5's animation playback will walk the same parentIndex
// hierarchy but compose ANIMATED local transforms instead of these bind
// ones -- inverseBindMatrix is what makes either pose actually skin the
// mesh correctly (mesh-space -> joint-space at bind time, composed with
// the joint's current -- bind or animated -- world matrix).
struct Skeleton {
    struct Joint {
        juce::String name;
        int parentIndex = -1; // index into Skeleton::joints, or -1 for a root joint.
        juce::Matrix3D<float> inverseBindMatrix;
        juce::Matrix3D<float> localBindTransform;
        juce::Matrix3D<float> rootParentBindTransform;

        // AI5: bind pose decomposed into TRS (see LoadedJoint's matching
        // fields in Render/Import/GltfLoader.h for why) -- the fallback
        // an animation channel that doesn't touch this joint, or a joint
        // path a clip never animates, keeps instead of snapping to
        // identity translation/rotation/scale.
        juce::Vector3D<float> bindTranslation;
        float bindRotation[4] = { 0.0f, 0.0f, 0.0f, 1.0f }; // x, y, z, w.
        juce::Vector3D<float> bindScale{ 1.0f, 1.0f, 1.0f };
        // Added to every sampled translation key of this joint: the change in rest
        // offset when the skeleton is adapted to a reshaped body (character
        // morphs), so clips authored on the original anatomy keep their motion
        // while bone lengths follow the new proportions. Zero for imported rigs.
        juce::Vector3D<float> animatedTranslationOffset{};
    };
    std::vector<Joint> joints;
};

// AI5: per-instance animation playback state for an entity that also has
// a Skeleton. `clips` is shared (shared_ptr, not copied) across every
// placed instance of the same source asset -- the clip DATA never
// differs per instance, same reasoning as MeshRenderer's shared Mesh/
// Material, only where playback currently is does.
struct Animator {
    std::shared_ptr<std::vector<AnimationClip>> clips;
    int activeClip = -1; // index into *clips, or -1 for "no clip / bind pose."
    float time = 0.0f;   // seconds into the active clip.
    bool playing = false;
    bool loop = true;
    float playbackSpeed = 1.0f; // multiplies deltaSeconds before advancing `time`.

    // AI7 animation-control crossfade: when blendFromClip >= 0, the render
    // path samples BOTH blendFromClip (at its own advancing `time` from
    // the crossfade started) and activeClip (the blend target), blending
    // toward activeClip as blendTime advances toward blendDuration. Once
    // blendTime >= blendDuration the blend is done and blendFromClip resets
    // to -1 -- ordinary single-clip sampling resumes. Set by a Pod's
    // animCrossfadeTo host node (Source/Frust/EngineFrustHost), not by
    // anything in the render path itself.
    int blendFromClip = -1;
    float blendFromTime = 0.0f; // seconds into blendFromClip; advances while the crossfade is active.
    float blendTime = 0.0f;
    float blendDuration = 0.0f;
};

struct AnimationRigState;

// An animation rig (docs/ANIMATION_RIG.md) on a skinned entity: what is played on top of the Animator's base clip and how
// the pose is corrected afterwards. Layers (a clip or a 1D blend tree, a bone mask, override or additive, a weight that can
// fade), animation events (named moments in clips), IK chains and look-at, and hit boxes that follow the bones. Decisions
// (which state the character is in, when to fade a layer) belong to FRust: a state machine is a Pod or client plugin that
// calls engine_anim_*. Presentation: evaluated where the entity is drawn.
struct AnimationRig {
    struct Layer {
        juce::String name;
        juce::String clip;      // one clip, or empty when `blend` is set
        juce::String blend;     // 1D blend tree: "Idle@0 Walk@1.4 Run@4", clips at parameter values, phase-synchronised
        float parameter = 0.0f; // the blend tree's input
        juce::String mask;      // joint names whose subtrees the layer affects ("spine,neck"); empty = every joint
        float weight = 1.0f;
        bool additive = false;  // adds the clip's motion relative to its first frame, instead of replacing the pose
        float speed = 1.0f;
        bool loop = true;
    };
    struct Event {
        juce::String clip;
        float at = 0.0f;        // seconds into the clip
        juce::String name;      // e.g. footstep_l, hit
    };
    struct Ik {
        juce::String name;
        bool lookAt = false;    // false: a chain from `root` to `tip` reaches the target; true: `root`..`tip` turn to face it
        juce::String root, tip; // joint names (tip only = a single joint)
        juce::String target;    // an entity name or instance id; its position plus `offset`. Empty: `offset` in this entity's space
        engine::Vec3 offset{};
        engine::Vec3 pole{ 0.0f, 0.0f, 1.0f };     // chain: the direction the middle joint bends toward (entity space)
        engine::Vec3 forward{ 0.0f, 0.0f, 1.0f };  // look-at: the direction the tip faces in the bind pose (entity space)
        float maxAngle = 75.0f; // look-at limit, degrees
        float weight = 1.0f;
        int iterations = 10;
    };
    struct HitBox {
        juce::String name;
        juce::String joint;     // a capsule from this joint toward `to` (or a sphere at the joint when `to` is empty)
        juce::String to;
        float radius = 0.1f;
    };
    bool playing = true;
    juce::String baseClip;      // the Animator's clip when the rig starts
    std::vector<Layer> layers;
    std::vector<Event> events;
    std::vector<Ik> iks;
    std::vector<HitBox> hitBoxes;
    std::shared_ptr<AnimationRigState> state; // runtime only (Animation/AnimationRig.h), made on first evaluation
};

} // namespace ce::scene
