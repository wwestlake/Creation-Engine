#include "Character/MorphCatalogueBody.h"

#include "Render/Scene/Mesh.h"

#include <cmath>
#include <functional>

namespace ce::character
{
namespace
{
std::uint64_t PartKey(std::uint64_t profileKey, const juce::String& node)
{
    return profileKey ^ (static_cast<std::uint64_t>(std::hash<std::string>{}(node.toStdString())) * 1099511628211ull);
}
} // namespace

bool InstallMorphCatalogue(entt::registry& registry, std::shared_ptr<const MorphCatalogue> catalogue)
{
    if (catalogue == nullptr || catalogue->Part().empty()) return false;
    auto& context = registry.ctx().contains<MorphCatalogueContext>() ? registry.ctx().get<MorphCatalogueContext>() : registry.ctx().emplace<MorphCatalogueContext>();
    for (auto& existing : context.catalogues)
        if (existing->Part() == catalogue->Part()) { existing = std::move(catalogue); context.cache = MorphMeshCache(16); return true; }
    context.catalogues.push_back(std::move(catalogue));
    context.cache = MorphMeshCache(16);
    return true;
}

const MorphCatalogue* FindMorphCatalogue(const entt::registry& registry, const juce::String& partNode)
{
    if (!registry.ctx().contains<MorphCatalogueContext>()) return nullptr;
    for (const auto& catalogue : registry.ctx().get<MorphCatalogueContext>().catalogues)
        if (!catalogue->Part().empty() && partNode.containsIgnoreCase(catalogue->Part())) return catalogue.get();
    return nullptr;
}

MorphPartResult MorphPart(entt::registry& registry, entt::entity part, const juce::String& node, const MorphProfile& profile,
                          std::map<std::string, juce::Vector3D<float>>& landmarkDelta)
{
    const auto* catalogue = FindMorphCatalogue(registry, node);
    if (catalogue == nullptr || !registry.all_of<scene::MeshRenderer>(part)) return MorphPartResult::notApplicable;
    auto& context = registry.ctx().get<MorphCatalogueContext>();
    std::shared_ptr<Mesh> original;
    if (const auto* body = registry.try_get<MorphCatalogueBody>(part)) original = body->original;
    else original = registry.get<scene::MeshRenderer>(part).mesh;
    const auto cpu = original != nullptr ? original->Cpu() : nullptr;
    if (cpu == nullptr) return MorphPartResult::notReady;

    const auto key = PartKey(catalogue->ProfileKey(profile), node);
    std::vector<float> rest(cpu->vertices.size() * 3);
    for (std::size_t i = 0; i < cpu->vertices.size(); ++i)
        for (int k = 0; k < 3; ++k) rest[i * 3 + k] = cpu->vertices[i].position[k];
    const std::vector<float>* morphed = context.cache.Find(key);
    std::vector<float> computed;
    if (morphed == nullptr) {
        catalogue->Apply(profile, rest.data(), cpu->vertices.size(), computed);
        context.cache.Store(key, computed);
        morphed = &computed;
    }
    for (const auto& landmark : catalogue->Landmarks()) {
        float before[3], after[3];
        if (MorphCatalogue::LandmarkPosition(landmark, rest.data(), cpu->vertices.size(), before)
            && MorphCatalogue::LandmarkPosition(landmark, morphed->data(), cpu->vertices.size(), after))
            landmarkDelta[landmark.joint] = { after[0] - before[0], after[1] - before[1], after[2] - before[2] };
    }

    const auto* applied = registry.try_get<MorphCatalogueBody>(part);
    if (applied != nullptr && applied->key == key) return MorphPartResult::applied;
    auto vertices = cpu->vertices;
    for (std::size_t i = 0; i < vertices.size(); ++i)
        for (int k = 0; k < 3; ++k) vertices[i].position[k] = (*morphed)[i * 3 + k];
    RecomputeNormals(vertices, cpu->indices);
    auto mesh = std::make_shared<Mesh>();
    mesh->Stage(std::move(vertices), cpu->indices);
    registry.get<scene::MeshRenderer>(part).mesh = mesh;
    registry.emplace_or_replace<MorphCatalogueBody>(part, MorphCatalogueBody{ original, key });
    return MorphPartResult::applied;
}

bool RestorePartMesh(entt::registry& registry, entt::entity part)
{
    const auto* body = registry.try_get<MorphCatalogueBody>(part);
    if (body == nullptr) return false;
    if (registry.all_of<scene::MeshRenderer>(part)) registry.get<scene::MeshRenderer>(part).mesh = body->original;
    registry.remove<MorphCatalogueBody>(part);
    return true;
}

std::vector<juce::Vector3D<float>> JointDeltasFromLandmarks(const scene::Skeleton& skeleton,
                                                            const std::map<std::string, juce::Vector3D<float>>& landmarkDelta)
{
    const auto count = skeleton.joints.size();
    std::vector<juce::Vector3D<float>> out(count);
    std::vector<char> done(count, 0);
    std::function<void(std::size_t, int)> resolve = [&](std::size_t j, int depth) {
        if (done[j] || depth > 256) return;
        const auto& joint = skeleton.joints[j];
        if (const auto found = landmarkDelta.find(joint.name.toStdString()); found != landmarkDelta.end()) out[j] = found->second;
        else if (joint.parentIndex >= 0 && static_cast<std::size_t>(joint.parentIndex) < count && static_cast<std::size_t>(joint.parentIndex) != j) {
            resolve(static_cast<std::size_t>(joint.parentIndex), depth + 1);
            out[j] = out[static_cast<std::size_t>(joint.parentIndex)];
        }
        done[j] = 1;
    };
    for (std::size_t j = 0; j < count; ++j) resolve(j, 0);
    return out;
}
} // namespace ce::character
