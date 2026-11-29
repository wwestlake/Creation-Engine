#include "Character/CharacterSpawn.h"

#include "Character/CharacterClips.h"
#include "Scene/ObjectDefinitions.h"
#include "engine/world.h"

#include <algorithm>
#include <limits>
#include <unordered_map>
#include <vector>

namespace ce::character
{
entt::entity FindSpawnedCharacter(const entt::registry& registry, const juce::String& slotId)
{
    const auto characters = registry.view<const scene::RuntimeSpawnedCharacter, const scene::CharacterInstanceRef>();
    for (const auto entity : characters)
        if (characters.get<const scene::RuntimeSpawnedCharacter>(entity).playerSlotId == slotId) return entity;
    return entt::null;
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

    const auto cacheKey = scene::AssetCatalog::PackAssetKey(asset.packId, asset.packVersion, asset.assetId);
    const auto hierarchy = catalog.FindModelHierarchy(cacheKey);
    if (!hierarchy.has_value()) {
        error = "Character Asset \"" + request.characterAssetId + "\" has no imported model hierarchy.";
        return entt::null;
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
        error = "Character Asset \"" + request.characterAssetId + "\" has no renderable mesh nodes.";
        return entt::null;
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
            error = "Character Asset \"" + request.characterAssetId + "\" is missing mesh node " +
                    juce::String(node.sourceNodeIndex) + ".";
            return entt::null;
        }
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
        registry.emplace<scene::Transform>(character, characterRoot);
    }

    std::vector<entt::entity> visualParts;
    float visualMinimumY = std::numeric_limits<float>::max();
    const auto transformPoint = [](const juce::Matrix3D<float>& matrix, const juce::Vector3D<float>& point) {
        return juce::Vector3D<float>{
            matrix.mat[0] * point.x + matrix.mat[4] * point.y + matrix.mat[8] * point.z + matrix.mat[12],
            matrix.mat[1] * point.x + matrix.mat[5] * point.y + matrix.mat[9] * point.z + matrix.mat[13],
            matrix.mat[2] * point.x + matrix.mat[6] * point.y + matrix.mat[10] * point.z + matrix.mat[14]
        };
    };

    // Recreate every mesh-bearing source node beneath one runtime
    // character root. The root is the physics/possession subject;
    // its children preserve the authored model hierarchy and draw all
    // clothing/accessory meshes with their own materials.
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
        for (const float x : { bounds.minimum.x, bounds.maximum.x })
            for (const float y : { bounds.minimum.y, bounds.maximum.y })
                for (const float z : { bounds.minimum.z, bounds.maximum.z })
                    visualMinimumY = juce::jmin(visualMinimumY, transformPoint(localMatrix, { x, y, z }).y);

        const auto part = world.CreateEntity();
        registry.emplace<scene::Name>(part, request.displayName + " Character / mesh " + juce::String(node.sourceNodeIndex));
        registry.emplace<scene::Parent>(part, scene::Parent{ character });
        registry.emplace<scene::Transform>(part, localTransform);
        registry.emplace<scene::ImportedModelSpace>(part, scene::ImportedModelSpace{ hierarchy->modelSpaceBasis });
        registry.emplace<scene::MeshRenderer>(part, scene::MeshRenderer{ nodeAsset.mesh, nodeAsset.material });
        registry.emplace<scene::MeshAssetReference>(part, scene::MeshAssetReference{
            asset.assetId, asset.versionId, asset.packId, asset.packVersion, node.sourceNodeIndex });
        if (nodeAsset.skeleton != nullptr)
        {
            registry.emplace<scene::Skeleton>(part, *nodeAsset.skeleton);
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
    scene::CharacterInstanceRef instance;
    instance.instanceId = juce::Uuid().toString();
    instance.definitionAssetId = asset.assetId;
    instance.definitionVersionId = asset.versionId;
    instance.state.set("capsuleRadiusMeters", 0.3);
    instance.state.set("capsuleHalfHeightMeters", 0.9);
    instance.state.set("playerSlotId", request.slotId);
    if (visualMinimumY != std::numeric_limits<float>::max()) {
        const float visualGroundOffset = -visualMinimumY;
        for (const auto part : visualParts)
            registry.get<scene::Transform>(part).position.y += visualGroundOffset;
        instance.state.set("visualGroundOffsetMeters", visualGroundOffset);
    }
    registry.emplace<scene::CharacterInstanceRef>(character, std::move(instance));
    registry.emplace<scene::RuntimeSpawnedCharacter>(character, scene::RuntimeSpawnedCharacter{ request.slotId });
    return character;
}
} // namespace ce::character
