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

namespace
{
struct ProxyLibraryContext { std::map<std::string, juce::var> documents; };
constexpr std::size_t maxProxyDocuments = 64;
}

bool InstallProxyGarment(entt::registry& registry, const std::string& name, const juce::var& document)
{
    if (name.empty() || name.size() > 128 || !document.isObject()) return false;
    auto& library = registry.ctx().contains<ProxyLibraryContext>() ? registry.ctx().get<ProxyLibraryContext>() : registry.ctx().emplace<ProxyLibraryContext>();
    if (library.documents.size() >= maxProxyDocuments && library.documents.find(name) == library.documents.end()) return false;
    library.documents[name] = document;
    return true;
}

juce::var FindProxyGarment(const entt::registry& registry, const std::string& name)
{
    if (!registry.ctx().contains<ProxyLibraryContext>()) return {};
    const auto& documents = registry.ctx().get<ProxyLibraryContext>().documents;
    const auto found = documents.find(name);
    return found != documents.end() ? found->second : juce::var();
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
    std::vector<scene::MeshRenderer::Section> sections;
    if (const auto* body = registry.try_get<MorphCatalogueBody>(part)) { original = body->original; sections = body->originalSections; }
    else { original = registry.get<scene::MeshRenderer>(part).mesh; sections = registry.get<scene::MeshRenderer>(part).sections; }
    // The surfaces in catalogue order: the first, then each section.
    std::vector<std::shared_ptr<const Mesh::CpuData>> surfaces;
    surfaces.push_back(original != nullptr ? original->Cpu() : nullptr);
    for (const auto& section : sections) surfaces.push_back(section.mesh != nullptr ? section.mesh->Cpu() : nullptr);
    std::size_t total = 0;
    for (const auto& surface : surfaces) {
        if (surface == nullptr) return MorphPartResult::notReady;
        total += surface->vertices.size();
    }
    if (total == 0) return MorphPartResult::notReady;

    const auto key = PartKey(catalogue->ProfileKey(profile), node);
    std::vector<float> rest(total * 3);
    std::size_t at = 0;
    for (const auto& surface : surfaces)
        for (const auto& vertex : surface->vertices) {
            for (int k = 0; k < 3; ++k) rest[at * 3 + k] = vertex.position[k];
            ++at;
        }
    const std::vector<float>* morphed = context.cache.Find(key);
    std::vector<float> computed;
    if (morphed == nullptr) {
        catalogue->Apply(profile, rest.data(), total, computed);
        context.cache.Store(key, computed);
        morphed = &computed;
    }
    for (const auto& landmark : catalogue->Landmarks()) {
        float before[3], after[3];
        if (MorphCatalogue::LandmarkPosition(landmark, rest.data(), total, before)
            && MorphCatalogue::LandmarkPosition(landmark, morphed->data(), total, after))
            landmarkDelta[landmark.joint] = { after[0] - before[0], after[1] - before[1], after[2] - before[2] };
    }

    const auto* applied = registry.try_get<MorphCatalogueBody>(part);
    if (applied != nullptr && applied->key == key) return MorphPartResult::applied;
    std::vector<std::shared_ptr<Mesh>> meshes;
    std::size_t base = 0;
    for (const auto& surface : surfaces) {
        auto vertices = surface->vertices;
        for (std::size_t i = 0; i < vertices.size(); ++i)
            for (int k = 0; k < 3; ++k) vertices[i].position[k] = (*morphed)[(base + i) * 3 + k];
        RecomputeNormalsWelded(vertices, surface->indices);
        auto mesh = std::make_shared<Mesh>();
        mesh->Stage(std::move(vertices), surface->indices);
        meshes.push_back(std::move(mesh));
        base += surface->vertices.size();
    }
    auto& renderer = registry.get<scene::MeshRenderer>(part);
    renderer.mesh = meshes[0];
    for (std::size_t i = 0; i < sections.size() && i < renderer.sections.size(); ++i) renderer.sections[i].mesh = meshes[i + 1];
    registry.emplace_or_replace<MorphCatalogueBody>(part, MorphCatalogueBody{ original, sections, key });
    return MorphPartResult::applied;
}

bool RestorePartMesh(entt::registry& registry, entt::entity part)
{
    const auto* body = registry.try_get<MorphCatalogueBody>(part);
    if (body == nullptr) return false;
    if (registry.all_of<scene::MeshRenderer>(part)) {
        auto& renderer = registry.get<scene::MeshRenderer>(part);
        renderer.mesh = body->original;
        for (std::size_t i = 0; i < body->originalSections.size() && i < renderer.sections.size(); ++i)
            renderer.sections[i].mesh = body->originalSections[i].mesh;
    }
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
