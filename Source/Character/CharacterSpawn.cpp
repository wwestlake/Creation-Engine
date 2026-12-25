#include "Character/HumanMorph.h"
#include "Character/HumanMorphSkeleton.h"
#include "Character/MorphCatalogueBody.h"
#include "Character/ProxyGarment.h"
#include "Character/CharacterSpawn.h"

#include "Animation/AnimationRig.h"
#include "Character/CharacterClips.h"
#include "Character/Garments.h"
#include "Render/Scene/Mesh.h"
#include "Scene/ObjectDefinitions.h"
#include "engine/world.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <optional>
#include <unordered_map>
#include <vector>

namespace ce::character
{
namespace
{
using appearance_detail::BodyParts;
using appearance_detail::Entries;

juce::Vector3D<float> TransformPoint(const juce::Matrix3D<float>& matrix, const juce::Vector3D<float>& point)
{
    return { matrix.mat[0] * point.x + matrix.mat[4] * point.y + matrix.mat[8] * point.z + matrix.mat[12],
             matrix.mat[1] * point.x + matrix.mat[5] * point.y + matrix.mat[9] * point.z + matrix.mat[13],
             matrix.mat[2] * point.x + matrix.mat[6] * point.y + matrix.mat[10] * point.z + matrix.mat[14] };
}

// Inverse of an affine matrix (rotation, scale, translation).
juce::Matrix3D<float> AffineInverse(const juce::Matrix3D<float>& m)
{
    const float a = m.mat[0], b = m.mat[4], c = m.mat[8];
    const float d = m.mat[1], e = m.mat[5], f = m.mat[9];
    const float g = m.mat[2], h = m.mat[6], i = m.mat[10];
    const float A = e * i - f * h, B = -(d * i - f * g), C = d * h - e * g;
    const float det = a * A + b * B + c * C;
    if (std::abs(det) < 1e-12f) return {};
    const float s = 1.0f / det;
    const float r00 = A * s, r01 = -(b * i - c * h) * s, r02 = (b * f - c * e) * s;
    const float r10 = B * s, r11 = (a * i - c * g) * s, r12 = -(a * f - c * d) * s;
    const float r20 = C * s, r21 = -(a * h - b * g) * s, r22 = (a * e - b * d) * s;
    const float tx = m.mat[12], ty = m.mat[13], tz = m.mat[14];
    float out[16] = { r00, r10, r20, 0.0f, r01, r11, r21, 0.0f, r02, r12, r22, 0.0f,
                      -(r00 * tx + r01 * ty + r02 * tz), -(r10 * tx + r11 * ty + r12 * tz), -(r20 * tx + r21 * ty + r22 * tz), 1.0f };
    return juce::Matrix3D<float>(out);
}

// A restored root's leftover body: children drawn from the character's own asset (checkpoints written before body parts
// were left out of world saves carried them).
std::vector<entt::entity> RestoredBodyParts(const entt::registry& registry, entt::entity root, const juce::String& assetId)
{
    std::vector<entt::entity> parts;
    for (const auto entity : registry.view<const scene::MeshAssetReference, const scene::Parent>())
        if (registry.get<const scene::Parent>(entity).value == root
            && registry.get<const scene::MeshAssetReference>(entity).assetId == assetId)
            parts.push_back(entity);
    return parts;
}

void DestroySubtree(entt::registry& registry, entt::entity root)
{
    std::vector<entt::entity> doomed{ root };
    for (std::size_t i = 0; i < doomed.size(); ++i)
        for (const auto entity : registry.view<const scene::Parent>())
            if (registry.get<const scene::Parent>(entity).value == doomed[i]) doomed.push_back(entity);
    for (auto it = doomed.rbegin(); it != doomed.rend(); ++it)
        if (registry.valid(*it)) registry.destroy(*it);
}

// Every character SpawnCharacter ever made, including roots saved by checkpoints from before "runtimeSpawned" existed:
// those are recognised by the body facts only SpawnCharacter writes.
bool MadeBySpawn(const scene::CharacterInstanceRef& instance)
{
    return static_cast<bool>(instance.state.getWithDefault(kRuntimeSpawned, false))
        || instance.state.contains("visualGroundOffsetMeters");
}

std::uint32_t Mix(std::uint32_t value)
{
    value ^= value >> 16; value *= 0x7feb352dU; value ^= value >> 15; value *= 0x846ca68bU; value ^= value >> 16;
    return value;
}
// Rebuilds the character's garment parts from its "garments" state (docs/EQUIPMENT.md, "Worn garments"): an array of
// {item, layers}. Each layer becomes one more body part, cut from the source part it names and drawn with that part's
// skeleton, animation and morph, so the refresh below shapes it with the body. False while a source part's mesh is not
// yet loaded (its vertices are kept once it is uploaded): the caller tries again.
bool BuildGarmentParts(engine::World& world, const scene::AssetCatalog& catalog, entt::entity root, const juce::String& text,
                       const std::function<void(const juce::String&)>& log)
{
    auto& registry = world.Registry();
    for (const auto part : BodyParts(registry, root))
        if (registry.all_of<scene::CharacterGarmentPart>(part)) DestroySubtree(registry, part);
    if (text.isEmpty()) return true;
    const auto garments = juce::JSON::parse(text);
    if (!garments.isArray()) { log("Character garments: not an array"); return true; }
    std::vector<entt::entity> sources;
    for (const auto part : BodyParts(registry, root))
        if (!registry.all_of<scene::CharacterGarmentPart>(part)) sources.push_back(part);
    const auto* rootName = registry.try_get<const scene::Name>(root);
    const juce::String owner = rootName != nullptr ? rootName->value : juce::String("Character");
    bool ready = true;
    int built = 0;
    for (const auto& garment : *garments.getArray()) {
        const auto item = garment.getProperty("item", "").toString();
        std::vector<GarmentLayer> layers;
        juce::String error;
        if (!ParseGarment(juce::var(garment), layers, error)) { log("Garment " + item + ": " + error); continue; }
        for (std::size_t n = 0; n < layers.size(); ++n) {
            const auto& layer = layers[n];
            entt::entity source = entt::null;
            for (const auto part : sources)
                if (registry.get<const scene::CharacterBodyPart>(part).node.containsIgnoreCase(layer.source)
                    && registry.all_of<scene::MeshRenderer, scene::Skeleton>(part)) { source = part; break; }
            if (source == entt::null) { log("Garment " + item + ": no part \"" + layer.source + "\""); continue; }
            const auto& renderer = registry.get<const scene::MeshRenderer>(source);
            const auto cpu = renderer.mesh != nullptr ? renderer.mesh->Cpu() : nullptr;
            if (cpu == nullptr) { ready = false; continue; }
            const auto* rest = registry.try_get<const HumanMorphRestSkeleton>(source);
            const auto& skeleton = rest != nullptr ? rest->original : registry.get<const scene::Skeleton>(source);
            juce::StringArray joints;
            for (const auto& joint : skeleton.joints) joints.add(joint.name);
            // The part's bind units per metre: its model basis maps bind space into metres.
            const auto basis = registry.get<const scene::CharacterBodyPart>(source).basis;
            const float metresPerUnit = std::sqrt(basis.mat[0] * basis.mat[0] + basis.mat[1] * basis.mat[1] + basis.mat[2] * basis.mat[2]);
            std::vector<Vertex> vertices;
            std::vector<unsigned int> indices;
            const auto proxyDocument = layer.proxy.isString() ? FindProxyGarment(registry, layer.proxy.toString().toStdString()) : layer.proxy;
            if (layer.proxy.isString() && !proxyDocument.isObject()) {
                log("Garment " + item + ": proxy \"" + layer.proxy.toString() + "\" is not loaded");
                continue;
            }
            if (proxyDocument.isObject()) {
                // A clothing proxy: bound to the body vertices, fitted to the body as drawn (morphed on the CPU or not).
                ProxyGarmentDocument document;
                juce::String problem;
                const auto* morphedBody = registry.try_get<const MorphCatalogueBody>(source);
                const auto restCpu = morphedBody != nullptr && morphedBody->original != nullptr ? morphedBody->original->Cpu() : cpu;
                if (restCpu == nullptr) { ready = false; continue; }
                if (!ParseProxyGarment(proxyDocument, document, problem)
                    || !BuildProxyGarmentSurface(document, restCpu->vertices, cpu->vertices, layer.uvScale, vertices, indices, problem)) {
                    log("Garment " + item + ": " + problem);
                    continue;
                }
            } else if (!BuildGarmentSurface(cpu->vertices, cpu->indices, joints, layer, metresPerUnit > 1e-6f ? 1.0f / metresPerUnit : 1.0f,
                                     vertices, indices)) {
                log("Garment " + item + ": layer " + juce::String(static_cast<int>(n)) + " covers nothing of " + layer.source);
                continue;
            }
            auto mesh = std::make_shared<Mesh>();
            mesh->Stage(std::move(vertices), std::move(indices));
            auto material = layer.material.isNotEmpty() ? catalog.FindMaterial(layer.material) : nullptr;
            if (material == nullptr) {
                if (layer.material.isNotEmpty()) log("Garment " + item + ": no material " + layer.material + ", drawn with the source's");
                material = renderer.material;
            }
            const auto node = item + "#" + juce::String(static_cast<int>(n)) + " " + layer.source;
            // Copies, taken before the new part is made: adding a component can move every component of that type, so
            // nothing of the source may be read by reference while the part is built.
            const auto transform = registry.get<const scene::Transform>(source);
            const auto modelSpace = registry.get<const scene::ImportedModelSpace>(source);
            const auto posedSkeleton = registry.get<const scene::Skeleton>(source);
            const std::optional<HumanMorphRestSkeleton> restCopy = rest != nullptr ? std::optional<HumanMorphRestSkeleton>(*rest) : std::nullopt;
            const auto* animatorPtr = registry.try_get<const scene::Animator>(source);
            const std::optional<scene::Animator> animator = animatorPtr != nullptr ? std::optional<scene::Animator>(*animatorPtr) : std::nullopt;
            const auto* morphPtr = registry.try_get<const HumanMorphBasis>(source);
            const std::optional<HumanMorphBasis> morphBasis = morphPtr != nullptr ? std::optional<HumanMorphBasis>(*morphPtr) : std::nullopt;
            const auto part = world.CreateEntity();
            registry.emplace<scene::Name>(part, owner + " / " + node);
            registry.emplace<scene::Parent>(part, scene::Parent{ root });
            registry.emplace<scene::Transform>(part, transform);
            registry.emplace<scene::ImportedModelSpace>(part, modelSpace);
            registry.emplace<scene::CharacterBodyPart>(part, scene::CharacterBodyPart{ node, basis });
            registry.emplace<scene::CharacterGarmentPart>(part, scene::CharacterGarmentPart{ item, source });
            registry.emplace<scene::MeshRenderer>(part, scene::MeshRenderer{ mesh, material });
            registry.emplace<scene::Skeleton>(part, posedSkeleton);
            if (restCopy) registry.emplace<HumanMorphRestSkeleton>(part, *restCopy);
            if (animator) registry.emplace<scene::Animator>(part, *animator);
            if (morphBasis) registry.emplace<HumanMorphBasis>(part, *morphBasis);
            ++built;
        }
    }
    if (built > 0) log("Character garments: " + juce::String(built) + " part(s) fitted");
    return ready;
}
} // namespace

entt::entity FindSpawnedCharacter(const entt::registry& registry, const juce::String& slotId)
{
    const auto characters = registry.view<const scene::RuntimeSpawnedCharacter, const scene::CharacterInstanceRef>();
    for (const auto entity : characters)
        if (characters.get<const scene::RuntimeSpawnedCharacter>(entity).playerSlotId == slotId) return entity;
    return entt::null;
}

engine::Vec3 ChooseArrivalSpot(const entt::registry& registry, const scene::Transform& marker, float areaWidth,
                               float areaDepth, const juce::String& slotId, float clearance)
{
    const engine::Vec3 centre = marker.position;
    if (areaWidth <= 0.0f && areaDepth <= 0.0f) return centre;
    std::vector<engine::Vec3> others;
    for (const auto entity : registry.view<const scene::CharacterInstanceRef, const engine::Transform>())
        if (!registry.all_of<scene::CharacterBodyPart>(entity)) others.push_back(registry.get<const engine::Transform>(entity).position);
    // The area's axes: across (marker +X) and along (marker -Z, its facing), turned by the marker's yaw.
    const float yaw = marker.eulerRotationRadians.y;
    const float c = std::cos(yaw), s = std::sin(yaw);
    const auto place = [&](float u, float v) {   // u across, v along, each -0.5..0.5 of the area
        const float x = u * areaWidth, z = -v * areaDepth;
        return engine::Vec3{ centre.x + c * x + s * z, centre.y, centre.z - s * x + c * z };
    };
    std::uint32_t seed = static_cast<std::uint32_t>(slotId.hashCode());
    engine::Vec3 best = centre;
    float bestGap = -1.0f;
    for (int attempt = 0; attempt < 24; ++attempt) {
        seed = Mix(seed + 0x9e3779b9U);
        const float u = static_cast<float>(seed & 0xffffU) / 65535.0f - 0.5f;
        const float v = static_cast<float>(seed >> 16) / 65535.0f - 0.5f;
        const auto spot = place(u, v);
        float gap = std::numeric_limits<float>::max();
        for (const auto& other : others) gap = std::min(gap, std::hypot(spot.x - other.x, spot.z - other.z));
        if (gap >= clearance) return spot;
        if (gap > bestGap) { bestGap = gap; best = spot; }
    }
    return best;
}

bool BuildCharacterBody(engine::World& world, const scene::AssetCatalog& catalog, entt::entity character,
                        const juce::String& characterAssetId, const juce::String& displayName, juce::String& error)
{
    auto& registry = world.Registry();
    auto* instance = registry.valid(character) ? registry.try_get<scene::CharacterInstanceRef>(character) : nullptr;
    if (instance == nullptr) { error = "Not a character root."; return false; }
    const auto asset = catalog.Find(characterAssetId);
    if (asset.mesh == nullptr || asset.material == nullptr) {
        error = "Character Asset \"" + characterAssetId + "\" is not loaded or is not renderable.";
        return false;
    }

    const auto cacheKey = scene::AssetCatalog::PackAssetKey(asset.packId, asset.packVersion, asset.assetId);
    const auto hierarchy = catalog.FindModelHierarchy(cacheKey);
    if (!hierarchy.has_value()) {
        error = "Character Asset \"" + characterAssetId + "\" has no imported model hierarchy.";
        return false;
    }

    // A character export can contain loose authoring helpers (for
    // example Blender's default Cube) beside the armature hierarchy.
    // Use the connected source hierarchy with the most mesh parts;
    // that is the authored character, not a separate scene object.
    const auto rootFor = [&hierarchy](int nodeIndex) {
        int current = nodeIndex;
        for (std::size_t depth = 0; depth < hierarchy->nodes.size(); ++depth) {
            const auto parent = hierarchy->nodes[static_cast<std::size_t>(current)].parentIndex;
            if (parent < 0 || parent >= static_cast<int>(hierarchy->nodes.size())) break;
            current = parent;
        }
        return current;
    };
    std::unordered_map<int, int> meshCountByRoot;
    for (const auto& node : hierarchy->nodes)
        if (node.hasMesh) ++meshCountByRoot[rootFor(node.sourceNodeIndex)];
    if (meshCountByRoot.empty()) {
        error = "Character Asset \"" + characterAssetId + "\" has no renderable mesh nodes.";
        return false;
    }
    const auto selectedGroup = std::max_element(meshCountByRoot.begin(), meshCountByRoot.end(),
                                                [](const auto& left, const auto& right) {
                                                    return left.second < right.second;
                                                })->first;

    // Resolve every required GPU asset before mutating the World, so
    // a damaged import cannot strand a partial runtime character.
    for (const auto& node : hierarchy->nodes) {
        if (!node.hasMesh || rootFor(node.sourceNodeIndex) != selectedGroup) continue;
        const auto nodeKey = scene::AssetCatalog::NodeAssetKey(cacheKey, {}, node.sourceNodeIndex);
        const auto nodeAsset = catalog.Find(nodeKey);
        if (nodeAsset.mesh == nullptr || nodeAsset.material == nullptr) {
            error = "Character Asset \"" + characterAssetId + "\" is missing mesh node " +
                    juce::String(node.sourceNodeIndex) + ".";
            return false;
        }
    }

    for (const auto part : BodyParts(registry, character)) DestroySubtree(registry, part);

    std::vector<entt::entity> visualParts;
    float visualMinimumY = std::numeric_limits<float>::max();
    float sourceMinZ = std::numeric_limits<float>::max();
    float sourceMaxZ = std::numeric_limits<float>::lowest();
    bool haveHead = false;
    juce::Vector3D<float> head{};

    // Recreate every mesh-bearing source node beneath the character
    // root. The root is the physics/possession subject; its children
    // preserve the authored model hierarchy and draw all clothing and
    // accessory meshes with their own materials.
    for (const auto& node : hierarchy->nodes) {
        if (!node.hasMesh || rootFor(node.sourceNodeIndex) != selectedGroup) continue;
        const auto nodeKey = scene::AssetCatalog::NodeAssetKey(cacheKey, {}, node.sourceNodeIndex);
        const auto nodeAsset = catalog.Find(nodeKey);

        engine::Transform localTransform;
        std::vector<int> chain;
        for (int index = node.sourceNodeIndex; index >= 0; index = hierarchy->nodes[static_cast<std::size_t>(index)].parentIndex) {
            chain.push_back(index);
            if (index == selectedGroup) break;
        }
        std::reverse(chain.begin(), chain.end());
        for (const int index : chain)
            localTransform = scene::composeTransform(localTransform, hierarchy->nodes[static_cast<std::size_t>(index)].localTransform);

        // A character's physical Transform is a feet-on-floor
        // anchor. Source art is not guaranteed to use that origin:
        // the MakeHuman exports, for example, place their root at
        // the top of the body. Measure the transformed mesh bounds
        // rather than guessing a per-tool offset.
        const auto localMatrix = scene::ToModelMatrix(localTransform) * hierarchy->modelSpaceBasis;
        const auto& bounds = nodeAsset.mesh->bounds();
        sourceMinZ = std::min(sourceMinZ, bounds.minimum.z);
        sourceMaxZ = std::max(sourceMaxZ, bounds.maximum.z);
        for (const float x : { bounds.minimum.x, bounds.maximum.x })
            for (const float y : { bounds.minimum.y, bounds.maximum.y })
                for (const float z : { bounds.minimum.z, bounds.maximum.z })
                    visualMinimumY = juce::jmin(visualMinimumY, TransformPoint(localMatrix, { x, y, z }).y);

        const auto nodeName = node.name.isNotEmpty() ? node.name : "mesh " + juce::String(node.sourceNodeIndex);
        const auto part = world.CreateEntity();
        registry.emplace<scene::Name>(part, displayName + " Character / " + nodeName);
        registry.emplace<scene::Parent>(part, scene::Parent{ character });
        registry.emplace<scene::Transform>(part, localTransform);
        registry.emplace<scene::ImportedModelSpace>(part, scene::ImportedModelSpace{ hierarchy->modelSpaceBasis });
        registry.emplace<scene::CharacterBodyPart>(part, scene::CharacterBodyPart{ nodeName, hierarchy->modelSpaceBasis });
        registry.emplace<scene::MeshRenderer>(part, scene::MeshRenderer{ nodeAsset.mesh, nodeAsset.material });
        registry.emplace<scene::MeshAssetReference>(part, scene::MeshAssetReference{
            asset.assetId, asset.versionId, asset.packId, asset.packVersion, node.sourceNodeIndex });
        if (nodeAsset.skeleton != nullptr)
        {
            registry.emplace<scene::Skeleton>(part, *nodeAsset.skeleton);
            registry.emplace<HumanMorphRestSkeleton>(part, HumanMorphRestSkeleton{ *nodeAsset.skeleton });
            if (!haveHead)
                if (const int joint = animation::FindJoint(*nodeAsset.skeleton, "head"); joint >= 0) {
                    const auto model = animation::JointModelMatrices(*nodeAsset.skeleton, animation::BindPose(*nodeAsset.skeleton));
                    const auto& m = model[static_cast<std::size_t>(joint)];
                    head = TransformPoint(localMatrix, { m.mat[12], m.mat[13], m.mat[14] });
                    haveHead = true;
                }
            // Characters animate through the same Idle/Walk/Run/Jump/Fall clip
            // names PresentCharacter crossfades between. Use the asset's own
            // clips when it ships them; otherwise the retargeted animation
            // library or generated clips (cached per asset so every part
            // shares one set).
            const auto clips = ResolveLocomotionClips(catalog, cacheKey, *nodeAsset.skeleton, hierarchy->modelSpaceBasis,
                                                      nodeAsset.animationClips);
            if (clips != nullptr && !clips->empty())
            {
                // Start on Idle and playing: a spawned character is never left in
                // its bind (T) pose, and movement then crossfades from Idle.
                scene::Animator animator{ clips, 0, 0.0f, true, true };
                for (std::size_t clipIndex = 0; clipIndex < clips->size(); ++clipIndex)
                    if ((*clips)[clipIndex].name == "Idle") animator.activeClip = static_cast<int>(clipIndex);
                registry.emplace<scene::Animator>(part, std::move(animator));
            }
        }
        visualParts.push_back(part);
    }
    instance = &registry.get<scene::CharacterInstanceRef>(character);
    instance->state.remove("headHeightMeters");
    instance->state.remove("headForwardMeters");
    if ((characterAssetId == "EditorMainMale" || characterAssetId == "EditorMainFemale") && sourceMaxZ > sourceMinZ)
        for (const auto part : visualParts)
            registry.emplace<HumanMorphBasis>(part, HumanMorphBasis{ sourceMaxZ - sourceMinZ, sourceMinZ });
    if (visualMinimumY != std::numeric_limits<float>::max()) {
        const float visualGroundOffset = -visualMinimumY;
        for (const auto part : visualParts)
            registry.get<scene::Transform>(part).position.y += visualGroundOffset;
        instance->state.set("visualGroundOffsetMeters", visualGroundOffset);
        head.y += visualGroundOffset;
    }
    if (haveHead) {
        // Root space: the character faces -Z (Transform yaw 0), so "ahead" is -z.
        instance->state.set("headHeightMeters", head.y);
        instance->state.set("headForwardMeters", -head.z);
    }
    auto& applied = registry.get_or_emplace<scene::CharacterBodyApplied>(character);
    applied.serial = -1;   // appearance is applied to the new body on the next refresh
    applied.bodyAssetId = characterAssetId;
    applied.garments.clear();   // its garment parts went with the old body
    return true;
}

entt::entity SpawnCharacter(engine::World& world, const scene::AssetCatalog& catalog, const SpawnRequest& request,
                            juce::String& error)
{
    auto& registry = world.Registry();
    const auto asset = catalog.Find(request.characterAssetId);
    if (asset.mesh == nullptr || asset.material == nullptr) {
        error = "Character Asset \"" + request.characterAssetId + "\" is not loaded or is not renderable.";
        return entt::null;
    }
    const auto character = world.CreateEntity();
    registry.emplace<scene::InstanceId>(character, scene::InstanceId{ juce::Uuid().toString() });
    registry.emplace<scene::Name>(character, scene::Name{ request.displayName + " Character" });
    registry.emplace<scene::Parent>(character, scene::Parent{});
    // A Player Start is a marker: it supplies a position and a facing
    // (yaw) only. Its scale (markers are scaled for visibility in the
    // editor) and any pitch/roll must never reach the character.
    {
        engine::Transform characterRoot = request.marker;
        characterRoot.scale = { 1.0f, 1.0f, 1.0f };
        characterRoot.eulerRotationRadians.x = 0.0f;
        characterRoot.eulerRotationRadians.z = 0.0f;
        characterRoot.position = ChooseArrivalSpot(registry, request.marker, request.areaWidth, request.areaDepth, request.slotId);
        registry.emplace<scene::Transform>(character, characterRoot);
    }
    scene::CharacterInstanceRef instance;
    instance.instanceId = juce::Uuid().toString();
    instance.definitionAssetId = asset.assetId;
    instance.definitionVersionId = asset.versionId;
    instance.state.set("capsuleRadiusMeters", 0.3);
    instance.state.set("capsuleHalfHeightMeters", 0.9);
    instance.state.set("playerSlotId", request.slotId);
    instance.state.set(kRuntimeSpawned, true);
    registry.emplace<scene::CharacterInstanceRef>(character, std::move(instance));
    registry.emplace<scene::RuntimeSpawnedCharacter>(character, scene::RuntimeSpawnedCharacter{ request.slotId });
    if (!BuildCharacterBody(world, catalog, character, request.characterAssetId, request.displayName, error)) {
        DestroySubtree(registry, character);
        return entt::null;
    }
    return character;
}

void SpawnPlayerCharacters(engine::World& world, const scene::AssetCatalog& catalog,
                           const std::function<void(const juce::String&)>& log)
{
    std::lock_guard<std::mutex> lock(world.RegistryMutex());
    auto& registry = world.Registry();

    // Restored roots: adopt the first per slot, remove the rest with everything under them.
    std::map<juce::String, entt::entity> adopted;
    std::vector<entt::entity> extra;
    for (const auto entity : registry.view<const scene::CharacterInstanceRef>()) {
        if (registry.all_of<scene::RuntimeSpawnedCharacter>(entity)) {
            adopted.try_emplace(registry.get<const scene::RuntimeSpawnedCharacter>(entity).playerSlotId, entity);
            continue;
        }
        const auto& instance = registry.get<const scene::CharacterInstanceRef>(entity);
        if (!MadeBySpawn(instance)) continue;
        const auto slot = instance.state.getWithDefault("playerSlotId", "").toString();
        if (slot.isEmpty() || !adopted.try_emplace(slot, entity).second) extra.push_back(entity);
    }
    for (const auto entity : extra) DestroySubtree(registry, entity);
    if (!extra.empty()) log("Removed " + juce::String(static_cast<int>(extra.size())) + " restored duplicate player character(s).");

    for (const auto& [slot, root] : adopted) {
        if (registry.all_of<scene::RuntimeSpawnedCharacter>(root) && !BodyParts(registry, root).empty()) continue;
        auto& instance = registry.get<scene::CharacterInstanceRef>(root);
        instance.state.set(kRuntimeSpawned, true);
        registry.emplace_or_replace<scene::RuntimeSpawnedCharacter>(root, scene::RuntimeSpawnedCharacter{ slot });
        for (const auto part : RestoredBodyParts(registry, root, instance.definitionAssetId)) DestroySubtree(registry, part);
        const auto body = instance.state.getWithDefault("bodyAssetId", "").toString();
        juce::String error;
        if (!BuildCharacterBody(world, catalog, root, body.isNotEmpty() ? body : instance.definitionAssetId, slot, error)
            && (body.isEmpty() || !BuildCharacterBody(world, catalog, root, instance.definitionAssetId, slot, error)))
            log("Player character for " + slot + ": " + error);
    }

    // A Player Start records which character its player uses; the character itself exists only at runtime.
    const auto spawns = registry.view<scene::PossessionSpawn, engine::Transform>();
    for (const auto marker : spawns) {
        const auto& config = spawns.get<scene::PossessionSpawn>(marker);
        if (config.characterAssetId.isEmpty() || config.playerSlotId.isEmpty()
            || FindSpawnedCharacter(registry, config.playerSlotId) != entt::null)
            continue;
        SpawnRequest request;
        request.characterAssetId = config.characterAssetId;
        request.slotId = config.playerSlotId;
        request.displayName = config.playerSlotId;
        request.marker = spawns.get<engine::Transform>(marker);
        request.areaWidth = config.areaWidth;
        request.areaDepth = config.areaDepth;
        juce::String error;
        if (SpawnCharacter(world, catalog, request, error) == entt::null)
            log("Player character for " + config.playerSlotId + ": " + error);
    }
}

void RefreshCharacterBodies(engine::World& world, const scene::AssetCatalog& catalog,
                            const std::function<void(const juce::String&)>& log)
{
    std::lock_guard<std::mutex> lock(world.RegistryMutex());
    auto& registry = world.Registry();
    std::vector<entt::entity> roots;
    for (const auto entity : registry.view<const scene::RuntimeSpawnedCharacter, const scene::CharacterInstanceRef>()) roots.push_back(entity);
    for (const auto root : roots) {
        const auto& state = registry.get<const scene::CharacterInstanceRef>(root).state;
        const auto serial = static_cast<std::int64_t>(static_cast<juce::int64>(state.getWithDefault("appearanceSerial", 0)));
        auto& applied = registry.get_or_emplace<scene::CharacterBodyApplied>(root);
        if (applied.serial == serial) continue;
        const auto& instance = registry.get<const scene::CharacterInstanceRef>(root);
        auto body = instance.state.getWithDefault("bodyAssetId", "").toString();
        if (body.isEmpty()) body = instance.definitionAssetId;
        if (body != applied.bodyAssetId || BodyParts(registry, root).empty()) {
            const auto slot = registry.get<const scene::RuntimeSpawnedCharacter>(root).playerSlotId;
            juce::String error;
            if (!BuildCharacterBody(world, catalog, root, body, slot, error)) {
                log("Character body " + body + " for " + slot + ": " + error);
                if (BodyParts(registry, root).empty()) continue;
            }
        }
        // A morph catalogue profile reshapes each body part's mesh (Character/MorphCatalogueBody.h) before any garment is cut from it.
        const auto profileText = registry.get<const scene::CharacterInstanceRef>(root).state.getWithDefault("morphProfile", "").toString();
        MorphProfile morphProfile;
        bool catalogueActive = !profileText.isEmpty() && registry.ctx().contains<MorphCatalogueContext>()
                               && ParseProfileText(profileText.toStdString(), morphProfile);
        std::map<std::string, juce::Vector3D<float>> landmarkDelta;
        bool morphReady = true;
        bool anyMorphed = false;
        for (const auto part : BodyParts(registry, root)) {
            if (registry.all_of<scene::CharacterGarmentPart>(part)) continue;
            if (!catalogueActive) { RestorePartMesh(registry, part); continue; }
            const auto node = registry.get<const scene::CharacterBodyPart>(part).node;
            switch (MorphPart(registry, part, node, morphProfile, landmarkDelta)) {
                case MorphPartResult::applied: anyMorphed = true; break;
                case MorphPartResult::notReady: morphReady = false; break;
                case MorphPartResult::notApplicable: RestorePartMesh(registry, part); break;
            }
        }
        catalogueActive = catalogueActive && anyMorphed;
        bool garmentsReady = morphReady;
        if (const auto garments = registry.get<const scene::CharacterInstanceRef>(root).state.getWithDefault("garments", "").toString();
            morphReady && (garments != applied.garments || (applied.morphProfile != profileText && garments.isNotEmpty()))) {
            applied.garmentProblem.clear();
            garmentsReady = BuildGarmentParts(world, catalog, root, garments, [&](const juce::String& problem) {
                log(problem);
                if (!problem.contains("fitted")) applied.garmentProblem = problem;
            });
            if (garmentsReady) applied.garments = garments;
        }
        if (morphReady) applied.morphProfile = profileText;
        const auto& current = registry.get<const scene::CharacterInstanceRef>(root);
        const float height = juce::jlimit(ce::character::kMinimumBodyHeightScale, 1.25f, static_cast<float>(current.state.getWithDefault("bodyHeightScale", 1.0)));
        const float width = juce::jlimit(0.8f, 1.25f, static_cast<float>(current.state.getWithDefault("bodyWidthScale", 1.0)));
        juce::StringArray morphValues;
        morphValues.addTokens(current.state.getWithDefault("humanMorphs", "").toString(), ",", "");
        const auto hidden = Entries(current.state.getWithDefault("partHide", "").toString());
        const auto tints = Entries(current.state.getWithDefault("partTint", "").toString());
        // Body scale about the root's origin, in root space: height on every axis, width across and front to back.
        const juce::Matrix3D<float> scale(height * width, 0.0f, 0.0f, 0.0f, 0.0f, height, 0.0f, 0.0f,
                                          0.0f, 0.0f, height * width, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f);
        int adaptedJoints = 0;
        bool haveHead = false;
        juce::Vector3D<float> head{};
        for (const auto part : BodyParts(registry, root)) {
            const auto& info = registry.get<const scene::CharacterBodyPart>(part);
            const auto local = scene::ToModelMatrix(registry.get<const scene::Transform>(part));
            // The part draws as root * local * basis; scaling in root space is root * scale * local * basis.
            registry.get<scene::ImportedModelSpace>(part).basis = AffineInverse(local) * scale * local * info.basis;
            if (catalogueActive) {
                // The mesh is already reshaped (and garments are cut from it): the joints follow the landmarks, never the shader.
                registry.remove<HumanMorph>(part);
                if (const auto* rest = registry.try_get<const HumanMorphRestSkeleton>(part); rest && registry.all_of<scene::Skeleton>(part))
                    adaptedJoints += AdaptSkeletonToMeshDeltas(rest->original, JointDeltasFromLandmarks(rest->original, landmarkDelta),
                                                               registry.get<scene::Skeleton>(part));
            } else if (const auto* rest = registry.try_get<const HumanMorphBasis>(part); rest && morphValues.size() == 9) {
                const auto value = [&](int index) { return morphValues[index].getFloatValue(); };
                const auto centred = [&](int index) { return juce::jlimit(-1.0f, 1.0f, (value(index) - 50.0f) / 50.0f); };
                HumanMorph morph;
                morph.basis = { rest->span, rest->bottom, info.node.containsIgnoreCase("short03") ? 1.0f : 0.0f,
                                juce::jlimit(0.0f, 16.0f, value(8)) };
                morph.body = { centred(0), juce::jlimit(0.0f, 1.0f, value(1) / 100.0f), centred(2),
                               value(6) == 2.0f ? 0.12f : 0.0f };
                morph.face = { centred(3), centred(4), centred(5), juce::jlimit(0.0f, 16.0f, value(7)) * 0.025f };
                registry.emplace_or_replace<HumanMorph>(part, morph);
                // The joints follow the reshaped body: animation, IK, the eye point and joint anchors use it.
                if (const auto* rest = registry.try_get<const HumanMorphRestSkeleton>(part); rest && registry.all_of<scene::Skeleton>(part))
                    adaptedJoints += AdaptSkeletonToHumanMorph(rest->original, morph, registry.get<scene::Skeleton>(part));
            } else {
                registry.remove<HumanMorph>(part);
                if (const auto* rest = registry.try_get<const HumanMorphRestSkeleton>(part); rest && registry.all_of<scene::Skeleton>(part))
                    registry.get<scene::Skeleton>(part) = rest->original;
            }
            if (!haveHead)
                if (const auto* skeleton = registry.try_get<const scene::Skeleton>(part))
                    if (const int joint = animation::FindJoint(*skeleton, "head"); joint >= 0) {
                        const auto model = animation::JointModelMatrices(*skeleton, animation::BindPose(*skeleton));
                        const auto& m = model[static_cast<std::size_t>(joint)];
                        head = TransformPoint(local * info.basis, { m.mat[12], m.mat[13], m.mat[14] });
                        haveHead = true;
                    }
            const bool hide = std::any_of(hidden.begin(), hidden.end(), [&](const auto& p) { return info.node.containsIgnoreCase(p); });
            registry.get_or_emplace<scene::SceneFlags>(part).visible = !hide;
            std::optional<engine::Vec3> colour;
            for (const auto& entry : tints) {
                const auto pattern = entry.upToFirstOccurrenceOf("=", false, false).trim();
                if (!info.node.containsIgnoreCase(pattern)) continue;
                juce::StringArray rgb;
                rgb.addTokens(entry.fromFirstOccurrenceOf("=", false, false), ",", "");
                if (rgb.size() == 3) colour = engine::Vec3{ rgb[0].getFloatValue(), rgb[1].getFloatValue(), rgb[2].getFloatValue() };
            }
            if (colour) registry.emplace_or_replace<engine::Tint>(part, engine::Tint{ *colour, 1.0f });
            else registry.remove<engine::Tint>(part);
        }
        if (haveHead) {
            // Unscaled root space, like BuildCharacterBody: CharacterEye applies the height scale.
            auto& appearance = registry.get<scene::CharacterInstanceRef>(root).state;
            appearance.set("headHeightMeters", head.y);
            appearance.set("headForwardMeters", -head.z);
        }
        if (adaptedJoints > 0 && garmentsReady) log("Character " + body + ": " + juce::String(adaptedJoints) + " joints follow the body shape");
        // A garment whose source mesh was not yet loaded is fitted on a later refresh.
        applied.serial = garmentsReady ? serial : -1;
    }
}

bool CharacterEye(const entt::registry& registry, entt::entity root, float eyeUp, float eyeAhead, EyePoint& eye)
{
    if (!registry.valid(root)) return false;
    const auto* instance = registry.try_get<const scene::CharacterInstanceRef>(root);
    if (instance == nullptr || !instance->state.contains("headHeightMeters")) return false;
    const float height = juce::jlimit(ce::character::kMinimumBodyHeightScale, 1.25f, static_cast<float>(instance->state.getWithDefault("bodyHeightScale", 1.0)));
    eye.height = (static_cast<float>(instance->state.getWithDefault("headHeightMeters", 1.5)) + eyeUp) * height;
    eye.ahead = (static_cast<float>(instance->state.getWithDefault("headForwardMeters", 0.0)) + eyeAhead) * height;
    return true;
}
} // namespace ce::character
