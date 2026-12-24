#include "Scene/EngineSceneSerializer.h"
#include "Scene/GeometryDocument.h"
#include "Assets/EngineAssetPack.h"

#include "Physics/PhysicsComponents.h"
#include "Render/Scene/Material.h"

#include <mutex>
#include <optional>
#include <unordered_map>

namespace ce::scene
{
namespace
{
// The ParticleEmitter node: one table of fields serves saving and loading, so the two cannot drift apart.
template <typename Visitor>
void VisitParticleEmitterFields(ParticleEmitter& e, Visitor&& visit)
{
    visit.flag("playing", e.playing);
    visit.flag("looping", e.looping);
    visit.number("duration", e.duration);
    visit.flag("prewarm", e.prewarm);
    visit.number("rate", e.rate);
    visit.integer("burst", e.burst);
    visit.integer("maxParticles", e.maxParticles);
    visit.number("lifetimeMin", e.lifetimeMin);
    visit.number("lifetimeMax", e.lifetimeMax);
    visit.number("speedMin", e.speedMin);
    visit.number("speedMax", e.speedMax);
    visit.choice("shape", e.shape, 4);
    visit.number("radius", e.radius);
    visit.vector("boxSize", e.boxSize);
    visit.number("coneAngleDegrees", e.coneAngleDegrees);
    visit.number("gravityScale", e.gravityScale);
    visit.vector("force", e.force);
    visit.number("drag", e.drag);
    visit.number("sizeStart", e.sizeStart);
    visit.number("sizeEnd", e.sizeEnd);
    visit.vector("colorStart", e.colorStart);
    visit.vector("colorEnd", e.colorEnd);
    visit.number("alphaStart", e.alphaStart);
    visit.number("alphaEnd", e.alphaEnd);
    visit.number("brightness", e.brightness);
    visit.number("spinMin", e.spinMin);
    visit.number("spinMax", e.spinMax);
    visit.choice("blend", e.blend, 2);
    visit.choice("renderMode", e.renderMode, 4);
    visit.number("stretch", e.stretch);
    visit.text("texture", e.texture);
    visit.integer("flipbookColumns", e.flipbookColumns);
    visit.integer("flipbookRows", e.flipbookRows);
    visit.text("mesh", e.mesh);
    visit.flag("worldSpace", e.worldSpace);
    visit.flag("collide", e.collide);
    visit.number("collisionHeight", e.collisionHeight);
    visit.number("bounce", e.bounce);
    visit.integer("seed", e.seed);
}

// The Decal node, the same way.
template <typename Visitor>
void VisitDecalFields(Decal& d, Visitor&& visit)
{
    visit.text("texture", d.texture);
    visit.vector("size", d.size);
    visit.vector("color", d.color);
    visit.number("opacity", d.opacity);
    visit.number("roughness", d.roughness);
    visit.number("brightness", d.brightness);
    visit.number("angleFadeDegrees", d.angleFadeDegrees);
    visit.number("edgeFade", d.edgeFade);
    visit.flag("round", d.round);
    visit.integer("flipbookColumns", d.flipbookColumns);
    visit.integer("flipbookRows", d.flipbookRows);
    visit.integer("frame", d.frame);
    visit.integer("sortOrder", d.sortOrder);
    visit.choice("blend", d.blend, 3);
    visit.number("lifetime", d.lifetime);
}

template <typename Visitor>
void VisitImpactResponseFields(ImpactResponse& r, Visitor&& visit)
{
    visit.text("material", r.material);
    visit.number("minSpeed", r.minSpeed);
    visit.text("effect", r.effect);
    visit.integer("effectCount", r.effectCount);
    visit.text("decal", r.decal);
    visit.number("decalSize", r.decalSize);
    visit.text("sound", r.sound);
    visit.number("volume", r.volume);
    visit.number("hapticAmplitude", r.hapticAmplitude);
    visit.number("hapticSeconds", r.hapticSeconds);
}

template <typename Visitor>
void VisitAudioEmitterFields(AudioEmitter& e, Visitor&& visit)
{
    visit.text("clip", e.clip);
    visit.flag("playing", e.playing);
    visit.flag("loop", e.loop);
    visit.flag("spatial", e.spatial);
    visit.integer("bus", e.bus);
    visit.number("volume", e.volume);
    visit.number("pitch", e.pitch);
    visit.number("minDistance", e.minDistance);
    visit.number("maxDistance", e.maxDistance);
    visit.number("lowpass", e.lowpass);
    visit.number("highpass", e.highpass);
    visit.number("reverb", e.reverb);
    visit.number("doppler", e.doppler);
    visit.number("fadeIn", e.fadeIn);
}

template <typename Visitor>
void VisitAudioZoneFields(AudioZone& z, Visitor&& visit)
{
    visit.vector("size", z.size);
    visit.number("roomSize", z.roomSize);
    visit.number("damping", z.damping);
    visit.number("wet", z.wet);
    visit.number("width", z.width);
    visit.number("exteriorVolume", z.exteriorVolume);
    visit.number("exteriorLowpass", z.exteriorLowpass);
    visit.integer("priority", z.priority);
}

template <typename Visitor>
void VisitWaterBodyFields(WaterBody& w, Visitor&& visit)
{
    visit.choice("kind", w.kind, 2);
    visit.vector("size", w.size);
    visit.number("volume", w.volume);
    visit.number("buoyancy", w.buoyancy);
    visit.number("drag", w.drag);
    visit.vector("colour", w.colour);
    visit.number("opacity", w.opacity);
    visit.number("waveHeight", w.waveHeight);
    visit.number("waveLength", w.waveLength);
    visit.number("waveSpeed", w.waveSpeed);
    visit.text("preset", w.preset);
    visit.vector("extinction", w.extinction);
    visit.vector("scatter", w.scatter);
    visit.number("shafts", w.shafts);
    visit.number("caustics", w.caustics);
    visit.number("lowpass", w.lowpass);
    visit.number("transition", w.transition);
}

template <typename Visitor>
void VisitEnvironmentVolumeFields(EnvironmentVolume& v, Visitor&& visit)
{
    visit.flag("global", v.global);
    visit.vector("size", v.size);
    visit.integer("priority", v.priority);
    visit.number("blend", v.blend);
    visit.number("transition", v.transition);
    visit.vector("extinction", v.extinction);
    visit.vector("scatter", v.scatter);
    visit.number("anisotropy", v.anisotropy);
    visit.number("heightFalloff", v.heightFalloff);
    visit.number("heightOffset", v.heightOffset);
    visit.number("noise", v.noise);
    visit.number("noiseScale", v.noiseScale);
    visit.vector("wind", v.wind);
    visit.number("ambient", v.ambient);
    visit.number("shafts", v.shafts);
    visit.number("lowpass", v.lowpass);
    visit.number("gain", v.gain);
    visit.number("reverbWet", v.reverbWet);
    visit.number("reverbRoom", v.reverbRoom);
    visit.number("precipitation", v.precipitation);
    visit.number("snow", v.snow);
    visit.number("clouds", v.clouds);
}

template <typename Visitor>
void VisitAnimationRigFields(AnimationRig& r, Visitor&& visit)
{
    visit.flag("playing", r.playing);
    visit.text("baseClip", r.baseClip);
}

template <typename Visitor>
void VisitAnimationLayerFields(AnimationRig::Layer& l, Visitor&& visit)
{
    visit.text("name", l.name);
    visit.text("clip", l.clip);
    visit.text("blend", l.blend);
    visit.number("parameter", l.parameter);
    visit.text("mask", l.mask);
    visit.number("weight", l.weight);
    visit.flag("additive", l.additive);
    visit.number("speed", l.speed);
    visit.flag("loop", l.loop);
}

template <typename Visitor>
void VisitAnimationEventFields(AnimationRig::Event& e, Visitor&& visit)
{
    visit.text("clip", e.clip);
    visit.number("at", e.at);
    visit.text("name", e.name);
}

template <typename Visitor>
void VisitAnimationIkFields(AnimationRig::Ik& k, Visitor&& visit)
{
    visit.text("name", k.name);
    visit.flag("lookAt", k.lookAt);
    visit.text("root", k.root);
    visit.text("tip", k.tip);
    visit.text("target", k.target);
    visit.vector("offset", k.offset);
    visit.vector("pole", k.pole);
    visit.vector("forward", k.forward);
    visit.number("maxAngle", k.maxAngle);
    visit.number("weight", k.weight);
    visit.integer("iterations", k.iterations);
}

template <typename Visitor>
void VisitAnimationHitBoxFields(AnimationRig::HitBox& h, Visitor&& visit)
{
    visit.text("name", h.name);
    visit.text("joint", h.joint);
    visit.text("to", h.to);
    visit.number("radius", h.radius);
}

template <typename Visitor>
void VisitVegetationFields(Vegetation& v, Visitor&& visit)
{
    visit.text("model", v.model);
    visit.text("farModel", v.farModel);
    visit.vector("size", v.size);
    visit.integer("count", v.count);
    visit.integer("seed", v.seed);
    visit.number("minScale", v.minScale);
    visit.number("maxScale", v.maxScale);
    visit.flag("randomYaw", v.randomYaw);
    visit.number("lodDistance", v.lodDistance);
    visit.number("maxDistance", v.maxDistance);
    visit.number("windStrength", v.windStrength);
    visit.number("windSpeed", v.windSpeed);
    visit.number("windDirection", v.windDirection);
    visit.flag("castShadows", v.castShadows);
    visit.number("collisionRadius", v.collisionRadius);
    visit.number("collisionHeight", v.collisionHeight);
}

struct ParticleFieldWriter {
    juce::ValueTree& node;
    void flag(const char* n, bool v) { node.setProperty(n, v, nullptr); }
    void number(const char* n, float v) { node.setProperty(n, v, nullptr); }
    void integer(const char* n, int v) { node.setProperty(n, v, nullptr); }
    void text(const char* n, const juce::String& v) { node.setProperty(n, v, nullptr); }
    template <typename E> void choice(const char* n, E v, int) { node.setProperty(n, static_cast<int>(v), nullptr); }
    void vector(const char* n, const engine::Vec3& v)
    {
        node.setProperty(juce::String(n) + "X", v.x, nullptr);
        node.setProperty(juce::String(n) + "Y", v.y, nullptr);
        node.setProperty(juce::String(n) + "Z", v.z, nullptr);
    }
};

struct ParticleFieldReader {
    const juce::ValueTree& node;
    void flag(const char* n, bool& v) { v = node.getProperty(n, v); }
    void number(const juce::String& n, float& v)
    {
        const auto value = static_cast<double>(node.getProperty(n, v));
        if (std::isfinite(value)) v = static_cast<float>(value);
    }
    void integer(const char* n, int& v) { v = static_cast<int>(node.getProperty(n, v)); }
    void text(const char* n, juce::String& v) { v = node.getProperty(n, v).toString(); }
    template <typename E> void choice(const char* n, E& v, int count)
    {
        v = static_cast<E>(juce::jlimit(0, count - 1, static_cast<int>(node.getProperty(n, static_cast<int>(v)))));
    }
    void vector(const char* n, engine::Vec3& v)
    {
        number(juce::String(n) + "X", v.x);
        number(juce::String(n) + "Y", v.y);
        number(juce::String(n) + "Z", v.z);
    }
};
// Compact surface encodings for replication, by mesh. A mesh is immutable once installed, so its encoding is made once and
// reused for every snapshot while the mesh is alive; entries for meshes that are gone are pruned as the cache grows.
struct CompactEntry { std::weak_ptr<const GeometryData> mesh; juce::ValueTree encoded; };
std::mutex compactMutex;
std::unordered_map<const GeometryData*, CompactEntry> compactCache;

juce::ValueTree CompactSurface(const Geometry& geometry)
{
    auto& cache = compactCache;
    std::lock_guard lock(compactMutex);
    const auto found = cache.find(geometry.get());
    if (found != cache.end() && !found->second.mesh.expired()) return found->second.encoded.createCopy();
    auto encoded = WriteGeometry("GeneratedSurface", *geometry, GeometryEncoding::compact);
    // A serial that is never reused names this encoding, so replication can recognise it without reading its bytes.
    static juce::int64 serial = 0;
    encoded.setProperty("encoding", ++serial, nullptr);
    if (cache.size() >= 4096)
        for (auto it = cache.begin(); it != cache.end();) it = it->second.mesh.expired() ? cache.erase(it) : std::next(it);
    cache.insert_or_assign(geometry.get(), CompactEntry{geometry, encoded});
    return encoded.createCopy();
}

struct PreparedGeometry { Geometry surface, collider; GeneratedCollisionKind kind{}; };

// Geometry is decoded before the registry is locked: it is the slow part of reading an entity.
bool PrepareGeometry(const juce::ValueTree& entityNode, PreparedGeometry& prepared, juce::String& error)
{
    const auto surface = entityNode.getChildWithName("GeneratedSurface");
    const auto collision = entityNode.getChildWithName("GeneratedCollider");
    if (surface.isValid() && !(prepared.surface = ReadGeometry(surface, error))) return false;
    if (collision.isValid()) {
        const auto kind = static_cast<int>(collision.getProperty("kind", -1));
        if (kind < 0 || kind > 1 || !(prepared.collider = ReadGeometry(collision, error))) { if (error.isEmpty()) error = "Unknown generated collider kind."; return false; }
        prepared.kind = static_cast<GeneratedCollisionKind>(kind);
    }
    return true;
}

// Emplaces every component entityNode describes except Parent (ids are resolved by the caller). Returns the saved position.
std::optional<ce::engine::DVec3> ApplyContent(entt::registry& reg, entt::entity entity, const juce::ValueTree& entityNode, PreparedGeometry& prepared)
{
    std::optional<ce::engine::DVec3> absolute;
    if (prepared.surface) reg.emplace<GeneratedSurface>(entity, std::move(prepared.surface));
    if (prepared.collider) reg.emplace<GeneratedCollider>(entity, std::move(prepared.collider), prepared.kind);
    if (static_cast<bool>(entityNode.getProperty("runtimeCreated", false))) reg.emplace<RuntimeCreated>(entity);
    if (static_cast<bool>(entityNode.getProperty("reconstructible", false)))
        reg.emplace_or_replace<ReconstructibleGeometry>(entity, ReconstructibleGeometry{reg.all_of<GeneratedSurface>(entity) || reg.all_of<GeneratedCollider>(entity)});

    auto nameText = entityNode.getProperty("name").toString();
    if (nameText.isNotEmpty())
        reg.emplace<Name>(entity, nameText);

    const auto instanceIdText = entityNode.getProperty("instanceId").toString();
    if (instanceIdText.isNotEmpty())
        reg.emplace<InstanceId>(entity, InstanceId{ instanceIdText });

    if (entityNode.getProperty("isFolder", false))
        reg.emplace<Folder>(entity);

    SceneFlags flags;
    flags.visible = entityNode.getProperty("visible", true);
    flags.locked = entityNode.getProperty("locked", false);
    flags.editorOnly = entityNode.getProperty("editorOnly", false);
    reg.emplace<SceneFlags>(entity, flags);

    auto tNode = entityNode.getChildWithName("Transform");
    if (tNode.isValid())
    {
        Transform t;
        t.position.x = static_cast<float>(tNode.getProperty("posX", 0.0));
        t.position.y = static_cast<float>(tNode.getProperty("posY", 0.0));
        t.position.z = static_cast<float>(tNode.getProperty("posZ", 0.0));
        t.eulerRotationRadians.x = static_cast<float>(tNode.getProperty("rotX", 0.0));
        t.eulerRotationRadians.y = static_cast<float>(tNode.getProperty("rotY", 0.0));
        t.eulerRotationRadians.z = static_cast<float>(tNode.getProperty("rotZ", 0.0));
        t.scale.x = static_cast<float>(tNode.getProperty("scaleX", 1.0));
        t.scale.y = static_cast<float>(tNode.getProperty("scaleY", 1.0));
        t.scale.z = static_cast<float>(tNode.getProperty("scaleZ", 1.0));
        reg.emplace<Transform>(entity, t);
        absolute = ce::engine::DVec3{static_cast<double>(tNode.getProperty("posX", 0.0)),
                                     static_cast<double>(tNode.getProperty("posY", 0.0)),
                                     static_cast<double>(tNode.getProperty("posZ", 0.0))};
    }

    const auto meshAssetId = entityNode.getProperty("meshAssetId").toString();
    if (meshAssetId.isNotEmpty())
    {
        // The Engine's own built-in pack is application content, not project content: a scene saved against an older
        // version of it refers to a version that is no longer installed, so it always reads the installed one.
        const auto meshPackId = entityNode.getProperty("meshPackId").toString();
        const auto meshPackVersion = meshPackId == ce::assets::EngineAssetPack::packId
            ? juce::String(ce::assets::EngineAssetPack::version)
            : entityNode.getProperty("meshPackVersion").toString();
        reg.emplace<MeshAssetReference>(entity, MeshAssetReference{
            meshAssetId,
            entityNode.getProperty("meshAssetVersionId").toString(),
            meshPackId,
            meshPackVersion,
            static_cast<int>(entityNode.getProperty("meshNodeIndex", -1)),
            entityNode.getProperty("meshNodeName").toString() });
        reg.get<MeshAssetReference>(entity).materialName = entityNode.getProperty("materialName").toString();
        reg.get<MeshAssetReference>(entity).surfaceMaterials =
            SurfaceMaterialsFromVar(juce::JSON::parse(entityNode.getProperty("surfaceMaterials").toString()));
    }

    if (const auto tintNode = entityNode.getChildWithName("Tint"); tintNode.isValid())
    {
        engine::Tint tint;
        tint.color.x = static_cast<float>(tintNode.getProperty("r", 1.0));
        tint.color.y = static_cast<float>(tintNode.getProperty("g", 1.0));
        tint.color.z = static_cast<float>(tintNode.getProperty("b", 1.0));
        tint.opacity = static_cast<float>(tintNode.getProperty("opacity", 1.0));
        reg.emplace<engine::Tint>(entity, tint);
    }

    const auto objectDefinitionId = entityNode.getProperty("objectDefinitionId").toString();
    if (objectDefinitionId.isNotEmpty())
        reg.emplace<ObjectDefinitionRef>(entity, ObjectDefinitionRef{ objectDefinitionId });

    if (const auto characterNode = entityNode.getChildWithName("CharacterInstance"); characterNode.isValid())
    {
        CharacterInstanceRef character;
        character.instanceId = characterNode.getProperty("instanceId").toString();
        character.definitionAssetId = characterNode.getProperty("definitionAssetId").toString();
        character.definitionVersionId = characterNode.getProperty("definitionVersionId").toString();
        character.rosterAssetId = characterNode.getProperty("rosterAssetId").toString();
        for (int index = 0; index < characterNode.getNumProperties(); ++index)
        {
            const auto property = characterNode.getPropertyName(index);
            if (property != juce::Identifier("instanceId") && property != juce::Identifier("definitionAssetId") &&
                property != juce::Identifier("definitionVersionId") && property != juce::Identifier("rosterAssetId"))
                character.state.set(property, characterNode.getProperty(property));
        }
        reg.emplace<CharacterInstanceRef>(entity, std::move(character));
    }

    const auto possessionSlotId = entityNode.getProperty("possessionPlayerSlotId").toString();
    if (possessionSlotId.isNotEmpty())
        reg.emplace<PossessionSpawn>(entity, PossessionSpawn{
            possessionSlotId, entityNode.getProperty("possessionCharacterAssetId").toString(),
            juce::jlimit(0.0f, 100.0f, static_cast<float>(entityNode.getProperty("possessionAreaWidth", 0.0))),
            juce::jlimit(0.0f, 100.0f, static_cast<float>(entityNode.getProperty("possessionAreaDepth", 0.0))) });

    if (entityNode.hasProperty("builtInKind"))
        reg.emplace<SceneBuiltIn>(entity, SceneBuiltIn{
            static_cast<BuiltInKind>(static_cast<int>(entityNode.getProperty("builtInKind"))) });

    if (const auto lightNode = entityNode.getChildWithName("Light"); lightNode.isValid())
    {
        LightSource light;
        light.kind = static_cast<int>(lightNode.getProperty("kind", 0)) == 1 ? LightSource::Kind::spot : LightSource::Kind::point;
        light.color = { static_cast<float>(lightNode.getProperty("r", 1.0)), static_cast<float>(lightNode.getProperty("g", 0.9)),
                        static_cast<float>(lightNode.getProperty("b", 0.75)) };
        light.intensity = static_cast<float>(lightNode.getProperty("intensity", 8.0));
        light.range = static_cast<float>(lightNode.getProperty("range", 10.0));
        light.innerConeDegrees = static_cast<float>(lightNode.getProperty("innerConeDegrees", 20.0));
        light.outerConeDegrees = static_cast<float>(lightNode.getProperty("outerConeDegrees", 30.0));
        light.enabled = lightNode.getProperty("enabled", true);
        light.castsShadows = lightNode.getProperty("castsShadows", false);
        reg.emplace<LightSource>(entity, light);
    }

    if (const auto emitterNode = entityNode.getChildWithName("ParticleEmitter"); emitterNode.isValid())
    {
        ParticleEmitter emitter;
        VisitParticleEmitterFields(emitter, ParticleFieldReader{ emitterNode });
        reg.emplace<ParticleEmitter>(entity, std::move(emitter));
    }
    if (const auto decalNode = entityNode.getChildWithName("Decal"); decalNode.isValid())
    {
        Decal decal;
        VisitDecalFields(decal, ParticleFieldReader{ decalNode });
        reg.emplace<Decal>(entity, std::move(decal));
    }
    if (const auto responseNode = entityNode.getChildWithName("ImpactResponse"); responseNode.isValid())
    {
        ImpactResponse response;
        VisitImpactResponseFields(response, ParticleFieldReader{ responseNode });
        reg.emplace<ImpactResponse>(entity, std::move(response));
    }
    if (const auto emitterNode = entityNode.getChildWithName("AudioEmitter"); emitterNode.isValid())
    {
        AudioEmitter emitter;
        VisitAudioEmitterFields(emitter, ParticleFieldReader{ emitterNode });
        reg.emplace<AudioEmitter>(entity, std::move(emitter));
    }
    if (const auto zoneNode = entityNode.getChildWithName("AudioZone"); zoneNode.isValid())
    {
        AudioZone zone;
        VisitAudioZoneFields(zone, ParticleFieldReader{ zoneNode });
        reg.emplace<AudioZone>(entity, std::move(zone));
    }
    if (const auto vegetationNode = entityNode.getChildWithName("Vegetation"); vegetationNode.isValid())
    {
        Vegetation vegetation;
        VisitVegetationFields(vegetation, ParticleFieldReader{ vegetationNode });
        reg.emplace<Vegetation>(entity, std::move(vegetation));
    }
    if (const auto waterNode = entityNode.getChildWithName("WaterBody"); waterNode.isValid())
    {
        WaterBody water;
        VisitWaterBodyFields(water, ParticleFieldReader{ waterNode });
        reg.emplace<WaterBody>(entity, std::move(water));
    }
    if (const auto rigNode = entityNode.getChildWithName("AnimationRig"); rigNode.isValid())
    {
        AnimationRig rig;
        VisitAnimationRigFields(rig, ParticleFieldReader{ rigNode });
        for (const auto item : rigNode)
        {
            if (item.hasType("Layer") && rig.layers.size() < 16) { AnimationRig::Layer l; VisitAnimationLayerFields(l, ParticleFieldReader{ item }); rig.layers.push_back(std::move(l)); }
            else if (item.hasType("Event") && rig.events.size() < 128) { AnimationRig::Event e; VisitAnimationEventFields(e, ParticleFieldReader{ item }); rig.events.push_back(std::move(e)); }
            else if (item.hasType("Ik") && rig.iks.size() < 16) { AnimationRig::Ik k; VisitAnimationIkFields(k, ParticleFieldReader{ item }); rig.iks.push_back(std::move(k)); }
            else if (item.hasType("HitBox") && rig.hitBoxes.size() < 64) { AnimationRig::HitBox h; VisitAnimationHitBoxFields(h, ParticleFieldReader{ item }); rig.hitBoxes.push_back(std::move(h)); }
        }
        reg.emplace<AnimationRig>(entity, std::move(rig));
    }
    if (const auto volumeNode = entityNode.getChildWithName("EnvironmentVolume"); volumeNode.isValid())
    {
        EnvironmentVolume volume;
        VisitEnvironmentVolumeFields(volume, ParticleFieldReader{ volumeNode });
        reg.emplace<EnvironmentVolume>(entity, std::move(volume));
    }

    if (const auto spawnerNode = entityNode.getChildWithName("Spawner"); spawnerNode.isValid())
    {
        Spawner spawner;
        spawner.spawnId = spawnerNode.getProperty("spawnId").toString();
        spawner.enabled = spawnerNode.getProperty("enabled", true);
        spawner.maximumActive = static_cast<int>(spawnerNode.getProperty("maximumActive", 1));
        spawner.respawnDelaySeconds = static_cast<float>(spawnerNode.getProperty("respawnDelaySeconds", 0.0));
        reg.emplace<Spawner>(entity, std::move(spawner));
    }

    if (entityNode.getProperty("isPlayerSpawn", false))
    {
        PlayerSpawn playerSpawn;
        playerSpawn.capsuleRadiusMeters = static_cast<float>(entityNode.getProperty("playerCapsuleRadiusMeters", 0.3));
        playerSpawn.capsuleHalfHeightMeters = static_cast<float>(entityNode.getProperty("playerCapsuleHalfHeightMeters", 0.9));
        reg.emplace<PlayerSpawn>(entity, playerSpawn);
        // One-way migration at load time: legacy scenes become usable by
        // the slot/spawn runtime without rewriting their original data.
        if (!reg.all_of<PossessionSpawn>(entity))
            reg.emplace<PossessionSpawn>(entity, PossessionSpawn{});
    }

    if (const auto rigidBodyNode = entityNode.getChildWithName("RigidBody"); rigidBodyNode.isValid())
    {
        physics::RigidBodyComponent rigidBody;
        rigidBody.motionType = static_cast<physics::MotionType>(static_cast<int>(rigidBodyNode.getProperty("motionType", 2)));
        rigidBody.mass = static_cast<float>(rigidBodyNode.getProperty("mass", 1.0));
        rigidBody.friction = static_cast<float>(rigidBodyNode.getProperty("friction", 0.5));
        rigidBody.restitution = static_cast<float>(rigidBodyNode.getProperty("restitution", 0.0));
        rigidBody.linearDamping = static_cast<float>(rigidBodyNode.getProperty("linearDamping", 0.05));
        rigidBody.angularDamping = static_cast<float>(rigidBodyNode.getProperty("angularDamping", 0.05));
        reg.emplace<physics::RigidBodyComponent>(entity, rigidBody);
    }

    if (const auto colliderNode = entityNode.getChildWithName("Collider"); colliderNode.isValid())
    {
        physics::ColliderComponent collider;
        collider.shape = static_cast<physics::ColliderShapeKind>(static_cast<int>(colliderNode.getProperty("shape", 0)));
        collider.halfExtentX = static_cast<float>(colliderNode.getProperty("halfExtentX", 0.5));
        collider.halfExtentY = static_cast<float>(colliderNode.getProperty("halfExtentY", 0.5));
        collider.halfExtentZ = static_cast<float>(colliderNode.getProperty("halfExtentZ", 0.5));
        collider.radius = static_cast<float>(colliderNode.getProperty("radius", 0.5));
        collider.halfHeight = static_cast<float>(colliderNode.getProperty("halfHeight", 0.5));
        collider.collisionLayer = static_cast<std::uint16_t>(static_cast<int>(colliderNode.getProperty("collisionLayer", 0)));
        collider.isSensor = static_cast<bool>(colliderNode.getProperty("isSensor", false));
        collider.vrOccluder = static_cast<bool>(colliderNode.getProperty("vrOccluder", false));
        collider.material = colliderNode.getProperty("material", "").toString().toStdString();
        reg.emplace<physics::ColliderComponent>(entity, collider);
    }

    if (const auto node = entityNode.getChildWithName("Attached"); node.isValid())
    {
        physics::AttachedComponent attached;
        attached.parentInstanceId = node.getProperty("parent").toString().toStdString();
        attached.localX = static_cast<float>(node.getProperty("x", 0.0));
        attached.localY = static_cast<float>(node.getProperty("y", 0.0));
        attached.localZ = static_cast<float>(node.getProperty("z", 0.0));
        attached.localRotX = static_cast<float>(node.getProperty("rx", 0.0));
        attached.localRotY = static_cast<float>(node.getProperty("ry", 0.0));
        attached.localRotZ = static_cast<float>(node.getProperty("rz", 0.0));
        attached.restoreMotion = static_cast<physics::MotionType>(static_cast<int>(node.getProperty("restore", 2)));
        attached.hadBody = static_cast<bool>(node.getProperty("hadBody", false));
        attached.item = static_cast<std::int64_t>(static_cast<juce::int64>(node.getProperty("item", 0)));
        attached.socket = node.getProperty("socket", "").toString().toStdString();
        attached.itemX = static_cast<float>(node.getProperty("ix", 0.0));
        attached.itemY = static_cast<float>(node.getProperty("iy", 0.0));
        attached.itemZ = static_cast<float>(node.getProperty("iz", 0.0));
        attached.itemRotX = static_cast<float>(node.getProperty("irx", 0.0));
        attached.itemRotY = static_cast<float>(node.getProperty("iry", 0.0));
        attached.itemRotZ = static_cast<float>(node.getProperty("irz", 0.0));
        reg.emplace<physics::AttachedComponent>(entity, attached);
    }

    if (const auto node = entityNode.getChildWithName("Joints"); node.isValid())
    {
        physics::JointComponent joints;
        joints.nextId = static_cast<int>(node.getProperty("next", 1));
        for (const auto joint : node)
        {
            if (!joint.hasType("Joint") || joints.joints.size() >= 32) continue;
            physics::JointSpec spec;
            spec.id = static_cast<int>(joint.getProperty("id", 0));
            spec.kind = static_cast<physics::JointKind>(static_cast<int>(joint.getProperty("kind", 1)));
            spec.other = joint.getProperty("other").toString().toStdString();
            spec.anchorAX = static_cast<float>(joint.getProperty("ax", 0.0)); spec.anchorAY = static_cast<float>(joint.getProperty("ay", 0.0)); spec.anchorAZ = static_cast<float>(joint.getProperty("az", 0.0));
            spec.anchorBX = static_cast<float>(joint.getProperty("bx", 0.0)); spec.anchorBY = static_cast<float>(joint.getProperty("by", 0.0)); spec.anchorBZ = static_cast<float>(joint.getProperty("bz", 0.0));
            spec.axisX = static_cast<float>(joint.getProperty("dx", 0.0)); spec.axisY = static_cast<float>(joint.getProperty("dy", 1.0)); spec.axisZ = static_cast<float>(joint.getProperty("dz", 0.0));
            spec.limitMin = static_cast<float>(joint.getProperty("min", 1.0));
            spec.limitMax = static_cast<float>(joint.getProperty("max", -1.0));
            spec.motor = static_cast<physics::JointMotorMode>(static_cast<int>(joint.getProperty("motor", 0)));
            spec.motorTarget = static_cast<float>(joint.getProperty("target", 0.0));
            spec.motorForce = static_cast<float>(joint.getProperty("force", 100.0));
            spec.servoGoal = static_cast<float>(joint.getProperty("servoGoal", 0.0));
            spec.servoSpeed = static_cast<float>(joint.getProperty("servoSpeed", 0.0));
            spec.servoCommand = static_cast<float>(joint.getProperty("servoCommand", 0.0));
            joints.nextId = std::max(joints.nextId, spec.id + 1);
            joints.joints.push_back(spec);
        }
        if (!joints.joints.empty()) reg.emplace<physics::JointComponent>(entity, std::move(joints));
    }

    if (const auto behaviorsNode = entityNode.getChildWithName("Behaviors"); behaviorsNode.isValid())
    {
        BehaviorAttachments behaviors;
        for (const auto behaviorNode : behaviorsNode)
            if (behaviorNode.hasType("Behavior"))
                behaviors.podIds.push_back(behaviorNode.getProperty("podId").toString());
        reg.emplace<BehaviorAttachments>(entity, std::move(behaviors));
    }

    if (const auto objectStateNode = entityNode.getChildWithName("ObjectState"); objectStateNode.isValid())
    {
        ObjectState objectState;
        for (int index = 0; index < objectStateNode.getNumProperties(); ++index)
        {
            const auto propertyName = objectStateNode.getPropertyName(index);
            objectState.values.set(propertyName, objectStateNode.getProperty(propertyName));
        }
        reg.emplace<ObjectState>(entity, std::move(objectState));
    }

    // Only reconstruct a private Material here when there's no catalog
    // asset to resolve one from (meshAssetId empty -- a procedural/
    // authored-in-place entity, the same case AssetPlacement.cpp never
    // handles). When meshAssetId IS present, ViewportComponent's
    // renderOpenGL() resolve loop creates this entity's MeshRenderer
    // from AssetCatalog::Find() instead, sharing the SAME Material
    // instance every other entity using that asset shares -- matching
    // MaterialsPanel's own documented design (editing a shared
    // Material is expected to affect every entity sharing it, exactly
    // like Mesh already does). Building a private clone here for
    // EVERY entity regardless of asset identity was the actual bug:
    // it silently detached every reloaded entity from the catalog's
    // live Material, so neither PBR edits nor a compiled node-graph
    // material (MaterialGraphPanel) ever showed up again after a
    // save/reload round trip.
    auto mNode = entityNode.getChildWithName("Material");
    if (mNode.isValid() && meshAssetId.isEmpty())
    {
        // An entity that already draws something (re-applied in the editor) keeps its mesh and has its own material edited.
        auto* existing = reg.try_get<MeshRenderer>(entity);
        auto mat = existing != nullptr && existing->material != nullptr ? existing->material : std::make_shared<Material>();
        mat->albedo.x = static_cast<float>(mNode.getProperty("albedoR", 0.7));
        mat->albedo.y = static_cast<float>(mNode.getProperty("albedoG", 0.15));
        mat->albedo.z = static_cast<float>(mNode.getProperty("albedoB", 0.15));
        mat->metallic = static_cast<float>(mNode.getProperty("metallic", 0.2));
        mat->roughness = static_cast<float>(mNode.getProperty("roughness", 0.4));
        mat->blendMode = BlendModeFromName(mNode.getProperty("blendMode", "opaque").toString());
        mat->opacity = static_cast<float>(mNode.getProperty("opacity", 1.0));
        mat->alphaCutoff = static_cast<float>(mNode.getProperty("alphaCutoff", 0.5));

        if (existing != nullptr) existing->material = mat;
        else reg.emplace<MeshRenderer>(entity, MeshRenderer{ nullptr, mat });
    }
    return absolute;
}
} // namespace

juce::ValueTree EngineSceneSerializer::writeEntity(entt::registry& reg, entt::entity entity, SceneWriteMode mode)
{
    juce::ValueTree entityNode("Entity");
    entityNode.setProperty("id", static_cast<int64_t>(entity), nullptr);

    if (reg.all_of<RuntimeCreated>(entity))
        entityNode.setProperty("runtimeCreated", true, nullptr);
    const bool reconstructible = reg.all_of<ReconstructibleGeometry>(entity);
    const bool clientReconstructed = reg.all_of<ClientReconstructedGeometry>(entity);
    if (reconstructible) entityNode.setProperty("reconstructible", true, nullptr);
    const bool withGeometry = !(mode == SceneWriteMode::persistent && reconstructible)
                              && !(mode == SceneWriteMode::replication && clientReconstructed);
    if (auto* surface = reg.try_get<GeneratedSurface>(entity); withGeometry && surface && surface->data)
        entityNode.addChild(mode == SceneWriteMode::replication ? CompactSurface(surface->data)
                                                                 : WriteGeometry("GeneratedSurface", *surface->data), -1, nullptr);
    if (auto* collider = reg.try_get<GeneratedCollider>(entity); withGeometry && mode != SceneWriteMode::replication && collider && collider->data) {
        auto geometry = WriteGeometry("GeneratedCollider", *collider->data);
        geometry.setProperty("kind", static_cast<int>(collider->kind), nullptr);
        entityNode.addChild(geometry, -1, nullptr);
    }

    if (auto* name = reg.try_get<Name>(entity))
        entityNode.setProperty("name", name->value, nullptr);

    // Scene/Game VFS Rearchitecture plan, Phase 1: InstanceId is minted
    // once at placement (AssetPlacement.cpp/ObjectDefinitions.cpp) but
    // was never actually persisted here despite that -- silently
    // dangling every reference keyed by it (Pod-to-scene-instance
    // references) the moment a project was saved and reopened. The
    // synthetic SceneRoot/purely-transient entities that never get one
    // in the first place naturally skip this the same way they always
    // have (try_get returns nullptr).
    if (auto* instanceId = reg.try_get<InstanceId>(entity))
        entityNode.setProperty("instanceId", instanceId->value, nullptr);

    if (auto* parent = reg.try_get<Parent>(entity))
    {
        // A Parent pointing at the synthetic SceneRoot isn't real
        // information to persist -- that entity doesn't survive this
        // save, and being unparented is exactly what re-attaches an
        // entity to the (freshly synthesized) root on next load
        // anyway. Only a genuine, persisted parent is worth writing.
        if (parent->value != entt::null && !reg.all_of<SceneRoot>(parent->value))
            entityNode.setProperty("parentId", static_cast<int64_t>(parent->value), nullptr);
    }

    if (reg.all_of<Folder>(entity))
        entityNode.setProperty("isFolder", true, nullptr);

    if (auto* flags = reg.try_get<SceneFlags>(entity))
    {
        entityNode.setProperty("visible", flags->visible, nullptr);
        entityNode.setProperty("locked", flags->locked, nullptr);
        entityNode.setProperty("editorOnly", flags->editorOnly, nullptr);
    }

    if (auto* transform = reg.try_get<Transform>(entity))
    {
        juce::ValueTree tNode("Transform");
        // An entity with an absolute position saves that (double) position, not its zone-local one.
        // (Only an entity a zone manager has placed: a bare WorldPosition from a load is not kept current by editors.)
        const auto* absolute = reg.all_of<ce::engine::ZoneMember>(entity) ? reg.try_get<ce::engine::WorldPosition>(entity) : nullptr;
        if (absolute != nullptr) {
            tNode.setProperty("posX", absolute->position.x, nullptr);
            tNode.setProperty("posY", absolute->position.y, nullptr);
            tNode.setProperty("posZ", absolute->position.z, nullptr);
        } else {
            tNode.setProperty("posX", transform->position.x, nullptr);
            tNode.setProperty("posY", transform->position.y, nullptr);
            tNode.setProperty("posZ", transform->position.z, nullptr);
        }
        // Likewise its absolute orientation: local Euler angles are relative to a zone frame that may be rotated.
        const auto* orientation = absolute != nullptr ? reg.try_get<ce::engine::WorldRotation>(entity) : nullptr;
        const auto euler = orientation != nullptr ? ce::engine::EulerFromQuat(orientation->rotation) : transform->eulerRotationRadians;
        tNode.setProperty("rotX", euler.x, nullptr);
        tNode.setProperty("rotY", euler.y, nullptr);
        tNode.setProperty("rotZ", euler.z, nullptr);
        tNode.setProperty("scaleX", transform->scale.x, nullptr);
        tNode.setProperty("scaleY", transform->scale.y, nullptr);
        tNode.setProperty("scaleZ", transform->scale.z, nullptr);
        entityNode.addChild(tNode, -1, nullptr);
    }

    if (auto* meshRenderer = reg.try_get<MeshRenderer>(entity))
    {
        if (meshRenderer->material != nullptr)
        {
            juce::ValueTree mNode("Material");
            mNode.setProperty("albedoR", meshRenderer->material->albedo.x, nullptr);
            mNode.setProperty("albedoG", meshRenderer->material->albedo.y, nullptr);
            mNode.setProperty("albedoB", meshRenderer->material->albedo.z, nullptr);
            mNode.setProperty("metallic", meshRenderer->material->metallic, nullptr);
            mNode.setProperty("roughness", meshRenderer->material->roughness, nullptr);
            mNode.setProperty("blendMode", BlendModeName(meshRenderer->material->blendMode), nullptr);
            mNode.setProperty("opacity", meshRenderer->material->opacity, nullptr);
            mNode.setProperty("alphaCutoff", meshRenderer->material->alphaCutoff, nullptr);
            entityNode.addChild(mNode, -1, nullptr);
        }
    }

    if (auto* meshAsset = reg.try_get<MeshAssetReference>(entity))
    {
        entityNode.setProperty("meshAssetId", meshAsset->assetId, nullptr);
        entityNode.setProperty("meshAssetVersionId", meshAsset->versionId, nullptr);
        entityNode.setProperty("meshPackId", meshAsset->packId, nullptr);
        entityNode.setProperty("meshPackVersion", meshAsset->packVersion, nullptr);
        entityNode.setProperty("meshNodeIndex", meshAsset->nodeIndex, nullptr);
        entityNode.setProperty("meshNodeName", meshAsset->nodeName, nullptr);
        if (meshAsset->materialName.isNotEmpty()) entityNode.setProperty("materialName", meshAsset->materialName, nullptr);
        if (!meshAsset->surfaceMaterials.empty())
            entityNode.setProperty("surfaceMaterials", juce::JSON::toString(SurfaceMaterialsToVar(meshAsset->surfaceMaterials), true), nullptr);
    }

    if (auto* tint = reg.try_get<engine::Tint>(entity))
    {
        juce::ValueTree tintNode("Tint");
        tintNode.setProperty("r", tint->color.x, nullptr);
        tintNode.setProperty("g", tint->color.y, nullptr);
        tintNode.setProperty("b", tint->color.z, nullptr);
        tintNode.setProperty("opacity", tint->opacity, nullptr);
        entityNode.addChild(tintNode, -1, nullptr);
    }

    if (auto* objectDefinition = reg.try_get<ObjectDefinitionRef>(entity))
        entityNode.setProperty("objectDefinitionId", objectDefinition->definitionId, nullptr);

    if (auto* character = reg.try_get<CharacterInstanceRef>(entity))
    {
        juce::ValueTree characterNode("CharacterInstance");
        characterNode.setProperty("instanceId", character->instanceId, nullptr);
        characterNode.setProperty("definitionAssetId", character->definitionAssetId, nullptr);
        characterNode.setProperty("definitionVersionId", character->definitionVersionId, nullptr);
        characterNode.setProperty("rosterAssetId", character->rosterAssetId, nullptr);
        for (int index = 0; index < character->state.size(); ++index)
            characterNode.setProperty(character->state.getName(index), character->state.getValueAt(index), nullptr);
        entityNode.addChild(characterNode, -1, nullptr);
    }

    if (auto* possessionSpawn = reg.try_get<PossessionSpawn>(entity)) {
        entityNode.setProperty("possessionPlayerSlotId", possessionSpawn->playerSlotId, nullptr);
        entityNode.setProperty("possessionCharacterAssetId", possessionSpawn->characterAssetId, nullptr);
        if (possessionSpawn->areaWidth > 0.0f) entityNode.setProperty("possessionAreaWidth", possessionSpawn->areaWidth, nullptr);
        if (possessionSpawn->areaDepth > 0.0f) entityNode.setProperty("possessionAreaDepth", possessionSpawn->areaDepth, nullptr);
    }

    if (auto* builtIn = reg.try_get<SceneBuiltIn>(entity))
        entityNode.setProperty("builtInKind", static_cast<int>(builtIn->kind), nullptr);

    if (auto* light = reg.try_get<LightSource>(entity))
    {
        juce::ValueTree lightNode("Light");
        lightNode.setProperty("kind", light->kind == LightSource::Kind::spot ? 1 : 0, nullptr);
        lightNode.setProperty("r", light->color.x, nullptr);
        lightNode.setProperty("g", light->color.y, nullptr);
        lightNode.setProperty("b", light->color.z, nullptr);
        lightNode.setProperty("intensity", light->intensity, nullptr);
        lightNode.setProperty("range", light->range, nullptr);
        lightNode.setProperty("innerConeDegrees", light->innerConeDegrees, nullptr);
        lightNode.setProperty("outerConeDegrees", light->outerConeDegrees, nullptr);
        lightNode.setProperty("enabled", light->enabled, nullptr);
        lightNode.setProperty("castsShadows", light->castsShadows, nullptr);
        entityNode.addChild(lightNode, -1, nullptr);
    }

    if (auto* emitter = reg.try_get<ParticleEmitter>(entity))
    {
        juce::ValueTree emitterNode("ParticleEmitter");
        VisitParticleEmitterFields(*emitter, ParticleFieldWriter{ emitterNode });
        entityNode.addChild(emitterNode, -1, nullptr);
    }

    if (auto* decal = reg.try_get<Decal>(entity))
    {
        juce::ValueTree decalNode("Decal");
        VisitDecalFields(*decal, ParticleFieldWriter{ decalNode });
        entityNode.addChild(decalNode, -1, nullptr);
    }

    if (auto* response = reg.try_get<ImpactResponse>(entity))
    {
        juce::ValueTree responseNode("ImpactResponse");
        VisitImpactResponseFields(*response, ParticleFieldWriter{ responseNode });
        entityNode.addChild(responseNode, -1, nullptr);
    }

    if (auto* emitter = reg.try_get<AudioEmitter>(entity))
    {
        juce::ValueTree emitterNode("AudioEmitter");
        VisitAudioEmitterFields(*emitter, ParticleFieldWriter{ emitterNode });
        entityNode.addChild(emitterNode, -1, nullptr);
    }

    if (auto* zone = reg.try_get<AudioZone>(entity))
    {
        juce::ValueTree zoneNode("AudioZone");
        VisitAudioZoneFields(*zone, ParticleFieldWriter{ zoneNode });
        entityNode.addChild(zoneNode, -1, nullptr);
    }

    if (auto* vegetation = reg.try_get<Vegetation>(entity))
    {
        juce::ValueTree vegetationNode("Vegetation");
        VisitVegetationFields(*vegetation, ParticleFieldWriter{ vegetationNode });
        entityNode.addChild(vegetationNode, -1, nullptr);
    }

    if (auto* water = reg.try_get<WaterBody>(entity))
    {
        juce::ValueTree waterNode("WaterBody");
        VisitWaterBodyFields(*water, ParticleFieldWriter{ waterNode });
        entityNode.addChild(waterNode, -1, nullptr);
    }

    if (auto* rig = reg.try_get<AnimationRig>(entity))
    {
        juce::ValueTree rigNode("AnimationRig");
        VisitAnimationRigFields(*rig, ParticleFieldWriter{ rigNode });
        const auto add = [&rigNode](const char* type, auto& item, auto visit) {
            juce::ValueTree node(type);
            visit(item, ParticleFieldWriter{ node });
            rigNode.addChild(node, -1, nullptr);
        };
        for (auto& l : rig->layers) add("Layer", l, [](auto& v, auto&& w) { VisitAnimationLayerFields(v, w); });
        for (auto& e : rig->events) add("Event", e, [](auto& v, auto&& w) { VisitAnimationEventFields(v, w); });
        for (auto& k : rig->iks) add("Ik", k, [](auto& v, auto&& w) { VisitAnimationIkFields(v, w); });
        for (auto& h : rig->hitBoxes) add("HitBox", h, [](auto& v, auto&& w) { VisitAnimationHitBoxFields(v, w); });
        entityNode.addChild(rigNode, -1, nullptr);
    }

    if (auto* volume = reg.try_get<EnvironmentVolume>(entity))
    {
        juce::ValueTree volumeNode("EnvironmentVolume");
        VisitEnvironmentVolumeFields(*volume, ParticleFieldWriter{ volumeNode });
        entityNode.addChild(volumeNode, -1, nullptr);
    }

    if (auto* spawner = reg.try_get<Spawner>(entity))
    {
        juce::ValueTree spawnerNode("Spawner");
        spawnerNode.setProperty("spawnId", spawner->spawnId, nullptr);
        spawnerNode.setProperty("enabled", spawner->enabled, nullptr);
        spawnerNode.setProperty("maximumActive", spawner->maximumActive, nullptr);
        spawnerNode.setProperty("respawnDelaySeconds", spawner->respawnDelaySeconds, nullptr);
        entityNode.addChild(spawnerNode, -1, nullptr);
    }

    if (auto* playerSpawn = reg.try_get<PlayerSpawn>(entity))
    {
        entityNode.setProperty("isPlayerSpawn", true, nullptr);
        entityNode.setProperty("playerCapsuleRadiusMeters", playerSpawn->capsuleRadiusMeters, nullptr);
        entityNode.setProperty("playerCapsuleHalfHeightMeters", playerSpawn->capsuleHalfHeightMeters, nullptr);
    }

    if (auto* rigidBody = reg.try_get<physics::RigidBodyComponent>(entity))
    {
        juce::ValueTree rigidBodyNode("RigidBody");
        rigidBodyNode.setProperty("motionType", static_cast<int>(rigidBody->motionType), nullptr);
        rigidBodyNode.setProperty("mass", rigidBody->mass, nullptr);
        rigidBodyNode.setProperty("friction", rigidBody->friction, nullptr);
        rigidBodyNode.setProperty("restitution", rigidBody->restitution, nullptr);
        rigidBodyNode.setProperty("linearDamping", rigidBody->linearDamping, nullptr);
        rigidBodyNode.setProperty("angularDamping", rigidBody->angularDamping, nullptr);
        entityNode.addChild(rigidBodyNode, -1, nullptr);
    }

    if (auto* collider = reg.try_get<physics::ColliderComponent>(entity))
    {
        juce::ValueTree colliderNode("Collider");
        colliderNode.setProperty("shape", static_cast<int>(collider->shape), nullptr);
        colliderNode.setProperty("halfExtentX", collider->halfExtentX, nullptr);
        colliderNode.setProperty("halfExtentY", collider->halfExtentY, nullptr);
        colliderNode.setProperty("halfExtentZ", collider->halfExtentZ, nullptr);
        colliderNode.setProperty("radius", collider->radius, nullptr);
        colliderNode.setProperty("halfHeight", collider->halfHeight, nullptr);
        colliderNode.setProperty("collisionLayer", static_cast<int>(collider->collisionLayer), nullptr);
        colliderNode.setProperty("isSensor", collider->isSensor, nullptr);
        if (collider->vrOccluder) colliderNode.setProperty("vrOccluder",true,nullptr);
        colliderNode.setProperty("material", juce::String(collider->material), nullptr);
        entityNode.addChild(colliderNode, -1, nullptr);
    }

    if (auto* attached = reg.try_get<physics::AttachedComponent>(entity))
    {
        juce::ValueTree node("Attached");
        node.setProperty("parent", juce::String(attached->parentInstanceId), nullptr);
        node.setProperty("x", attached->localX, nullptr);
        node.setProperty("y", attached->localY, nullptr);
        node.setProperty("z", attached->localZ, nullptr);
        node.setProperty("rx", attached->localRotX, nullptr);
        node.setProperty("ry", attached->localRotY, nullptr);
        node.setProperty("rz", attached->localRotZ, nullptr);
        node.setProperty("restore", static_cast<int>(attached->restoreMotion), nullptr);
        node.setProperty("hadBody", attached->hadBody, nullptr);
        if (attached->item != 0) {
            node.setProperty("item", static_cast<juce::int64>(attached->item), nullptr);
            node.setProperty("socket", juce::String(attached->socket), nullptr);
            node.setProperty("ix", attached->itemX, nullptr);
            node.setProperty("iy", attached->itemY, nullptr);
            node.setProperty("iz", attached->itemZ, nullptr);
            node.setProperty("irx", attached->itemRotX, nullptr);
            node.setProperty("iry", attached->itemRotY, nullptr);
            node.setProperty("irz", attached->itemRotZ, nullptr);
        }
        entityNode.addChild(node, -1, nullptr);
    }

    if (auto* joints = reg.try_get<physics::JointComponent>(entity); joints != nullptr && !joints->joints.empty())
    {
        juce::ValueTree node("Joints");
        node.setProperty("next", joints->nextId, nullptr);
        for (const auto& spec : joints->joints)
        {
            juce::ValueTree joint("Joint");
            joint.setProperty("id", spec.id, nullptr);
            joint.setProperty("kind", static_cast<int>(spec.kind), nullptr);
            joint.setProperty("other", juce::String(spec.other), nullptr);
            joint.setProperty("ax", spec.anchorAX, nullptr); joint.setProperty("ay", spec.anchorAY, nullptr); joint.setProperty("az", spec.anchorAZ, nullptr);
            joint.setProperty("bx", spec.anchorBX, nullptr); joint.setProperty("by", spec.anchorBY, nullptr); joint.setProperty("bz", spec.anchorBZ, nullptr);
            joint.setProperty("dx", spec.axisX, nullptr); joint.setProperty("dy", spec.axisY, nullptr); joint.setProperty("dz", spec.axisZ, nullptr);
            joint.setProperty("min", spec.limitMin, nullptr);
            joint.setProperty("max", spec.limitMax, nullptr);
            joint.setProperty("motor", static_cast<int>(spec.motor), nullptr);
            joint.setProperty("target", spec.motorTarget, nullptr);
            joint.setProperty("force", spec.motorForce, nullptr);
            joint.setProperty("servoGoal", spec.servoGoal, nullptr);
            joint.setProperty("servoSpeed", spec.servoSpeed, nullptr);
            joint.setProperty("servoCommand", spec.servoCommand, nullptr);
            node.addChild(joint, -1, nullptr);
        }
        entityNode.addChild(node, -1, nullptr);
    }

    if (auto* behaviors = reg.try_get<BehaviorAttachments>(entity))
    {
        juce::ValueTree behaviorNode("Behaviors");
        for (const auto& podId : behaviors->podIds)
        {
            juce::ValueTree podNode("Behavior");
            podNode.setProperty("podId", podId, nullptr);
            behaviorNode.addChild(podNode, -1, nullptr);
        }
        entityNode.addChild(behaviorNode, -1, nullptr);
    }

    if (auto* objectState = reg.try_get<ObjectState>(entity))
    {
        juce::ValueTree stateNode("ObjectState");
        for (int index = 0; index < objectState->values.size(); ++index)
            stateNode.setProperty(objectState->values.getName(index), objectState->values.getValueAt(index), nullptr);
        entityNode.addChild(stateNode, -1, nullptr);
    }
    return entityNode;
}
void EngineSceneSerializer::releaseReplicationEncodings()
{
    std::lock_guard lock(compactMutex);
    compactCache.clear();
}

juce::ValueTree EngineSceneSerializer::serializeScene(ce::engine::World& world, SceneWriteMode mode)
{
    std::lock_guard<std::mutex> lock(world.RegistryMutex());
    auto& reg = world.Registry();

    juce::ValueTree root("CreationEngineScene");
    juce::ValueTree entitiesNode("Entities");

    for (auto entity : reg.storage<entt::entity>())
    {
        // The Scene's own root entity is synthesized fresh on every load,
        // never persisted -- see SceneRoot's own header comment.
        if (!reg.valid(entity) || reg.all_of<SceneRoot>(entity)) continue;
        // Terrain chunks belong to the editor's terrain tool, which rebuilds them from its volume; they are not scene content.
        if (reg.all_of<TerrainChunk>(entity)) continue;
        // A spawned character's body is rebuilt from its asset; a world save keeps only the character root.
        if (mode == SceneWriteMode::persistent && reg.all_of<CharacterBodyPart>(entity)) continue;
        entitiesNode.addChild(writeEntity(reg, entity, mode), -1, nullptr);
    }

    root.addChild(entitiesNode, -1, nullptr);
    return root;
}

bool EngineSceneSerializer::applyEntity(entt::registry& reg, entt::entity entity, const juce::ValueTree& entityNode, juce::String& error)
{
    if (!entityNode.hasType("Entity")) { error = "Not an Entity node."; return false; }
    if (!reg.valid(entity) || reg.all_of<SceneRoot>(entity)) { error = "No such scene entity."; return false; }
    if (reg.all_of<ce::engine::ZoneMember>(entity)) { error = "The entity is placed by a zone manager; author it in an unzoned scene."; return false; }
    entt::entity parent = entt::null;
    if (const auto parentId = static_cast<int64_t>(entityNode.getProperty("parentId", -1)); parentId >= 0) {
        parent = static_cast<entt::entity>(static_cast<std::uint32_t>(parentId));
        if (!reg.valid(parent) || parent == entity) { error = "The parent is not an entity of this scene."; return false; }
        for (auto up = parent; up != entt::null; ) {
            if (up == entity) { error = "An entity cannot be parented under its own descendant."; return false; }
            const auto* next = reg.try_get<Parent>(up);
            up = next != nullptr && reg.valid(next->value) ? next->value : entt::null;
        }
    } else if (const auto* old = reg.try_get<Parent>(entity); old != nullptr && old->value != entt::null && reg.valid(old->value) &&
               reg.all_of<SceneRoot>(old->value)) {
        parent = old->value; // the synthetic root is never written, so keep it
    }
    PreparedGeometry prepared;
    if (!PrepareGeometry(entityNode, prepared, error)) return false;

    // A changed mesh reference drops the resolved renderer: the viewport resolves the new asset on its next pass.
    const auto meshAssetId = entityNode.getProperty("meshAssetId").toString();
    if (const auto* old = reg.try_get<MeshAssetReference>(entity);
        old != nullptr && (old->assetId != meshAssetId || old->versionId != entityNode.getProperty("meshAssetVersionId").toString()))
        reg.remove<MeshRenderer>(entity);
    reg.remove<GeneratedSurface, GeneratedCollider, RuntimeCreated, ReconstructibleGeometry, Name, InstanceId, Folder, SceneFlags, Transform, MeshAssetReference,
               engine::Tint, LightSource, ParticleEmitter, Decal, ImpactResponse, AudioEmitter, AudioZone, Vegetation, WaterBody, EnvironmentVolume, AnimationRig, ObjectDefinitionRef, CharacterInstanceRef, PossessionSpawn, SceneBuiltIn, Spawner, PlayerSpawn>(entity);
    reg.remove<physics::RigidBodyComponent, physics::ColliderComponent, physics::AttachedComponent, physics::JointComponent,
               BehaviorAttachments, ObjectState, Parent>(entity);
    ApplyContent(reg, entity, entityNode, prepared);
    reg.emplace<Parent>(entity, Parent{ parent });
    return true;
}

bool EngineSceneSerializer::restoreScene(ce::engine::World& world, const juce::ValueTree& state)
{
    return applyScene(world, state, true);
}

bool EngineSceneSerializer::appendScene(ce::engine::World& world, const juce::ValueTree& state, ce::engine::ZoneManager* zones)
{
    return applyScene(world, state, false, zones);
}

bool EngineSceneSerializer::applyScene(ce::engine::World& world, const juce::ValueTree& state, bool replace, ce::engine::ZoneManager* zones)
{
    if (!state.hasType("CreationEngineScene")) return false;
    const auto entitiesNode = state.getChildWithName("Entities");
    std::vector<PreparedGeometry> generated(static_cast<std::size_t>(entitiesNode.getNumChildren()));
    for (int i = 0; i < entitiesNode.getNumChildren(); ++i) {
        juce::String error;
        if (!PrepareGeometry(entitiesNode.getChild(i), generated[static_cast<std::size_t>(i)], error)) return false;
    }
    std::lock_guard<std::mutex> lock(world.RegistryMutex());
    auto& reg = world.Registry();
    if (replace) reg.clear();
    if (!entitiesNode.isValid()) return true;

    std::map<int64_t, entt::entity> idMap;
    std::vector<std::pair<entt::entity, ce::engine::DVec3>> absolutePlacements;

    for (int i = 0; i < entitiesNode.getNumChildren(); ++i)
    {
        const auto entityNode = entitiesNode.getChild(i);
        if (!entityNode.hasType("Entity")) continue;

        int64_t savedId = entityNode.getProperty("id", -1);
        auto entity = reg.create();
        if (savedId >= 0)
            idMap[savedId] = entity;
        if (const auto absolute = ApplyContent(reg, entity, entityNode, generated[static_cast<std::size_t>(i)]))
            absolutePlacements.emplace_back(entity, *absolute);
    }

    for (const auto entityNode : entitiesNode)
    {
        if (! entityNode.hasType("Entity"))
            continue;

        int64_t savedId = entityNode.getProperty("id", -1);
        int64_t savedParentId = entityNode.getProperty("parentId", -1);

        if (savedId >= 0 && savedParentId >= 0 && idMap.count(savedId) > 0 && idMap.count(savedParentId) > 0)
        {
            auto entity = idMap[savedId];
            auto parentEntity = idMap[savedParentId];
            reg.emplace<Parent>(entity, parentEntity);
        }
    }

    // Root entities take their place in the world by absolute position; children stay local to their parent.
    // Without a zone manager the absolute position is kept as WorldPosition; the owner places it into a zone (the session does).
    for (const auto& [entity, absolute] : absolutePlacements)
        if (!reg.all_of<Parent>(entity) || reg.all_of<SceneRoot>(reg.get<Parent>(entity).value)) {
            if (zones != nullptr) { if (!zones->PlaceLocked(reg, entity, absolute)) return false; }
            else reg.emplace_or_replace<ce::engine::WorldPosition>(entity, ce::engine::WorldPosition{absolute});
        }
    return true;
}
}
