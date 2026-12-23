#include <atomic>
#include "Material/MaterialAssets.h"
#include "Material/GpuTexture.h"

#include <algorithm>
#include <cctype>
#include <set>

namespace ce::material
{
namespace
{
constexpr const char* documentFormat = "creation-engine-material-graph";
constexpr int documentVersion = 1;
constexpr std::size_t maximumTextureBytes = 256u * 1024u * 1024u;

using Exists = std::function<bool(const juce::String&)>;

ResolvedReference Resolve(const creation::assets::AssetCatalog* catalog, const Exists& exists, const std::string& reference)
{
    ResolvedReference result;
    result.reference = reference;
    if (reference.empty()) {
        result.problem = "A texture slot is empty. Choose a texture asset from the project.";
        return result;
    }
    if (reference.rfind(runtimeTexturePrefix, 0) == 0) {
        result.runtime = RuntimeTextureName(reference);
        if (result.runtime.empty())
            result.problem = "\"" + reference + "\" is not a valid runtime texture name. Use runtime:<name> with 1 to 64 letters, digits, '-', '_' or '.'.";
        return result;
    }
    if (!IsAssetReference(reference)) {
        result.problem = "\"" + reference + "\" is a file path, not a project asset. Import the image into the project and reference it as asset:<id>.";
        return result;
    }
    const auto id = juce::String(reference.substr(std::string(assetReferencePrefix).size()));
    if (!assets::IsAssetReferenceText(juce::String(reference))) {
        result.problem = "\"" + reference + "\" names no asset. Use asset:<id> with the id of a texture asset.";
        return result;
    }
    if (assets::IsDoublePrefixedAssetReference(juce::String(reference))) {
        result.problem = "\"" + reference + "\" repeats the asset: prefix. Catalog ids already start with asset:, so reference them as the id itself ("
            + reference.substr(std::string(assetReferencePrefix).size()) + ").";
        return result;
    }
    if (catalog == nullptr) {
        result.problem = "\"" + reference + "\" cannot be resolved because the project has no asset catalog.";
        return result;
    }
    const auto* descriptor = assets::FindReferencedAsset(catalog, juce::String(reference));
    if (descriptor == nullptr) {
        result.problem = "No asset \"" + id.toStdString() + "\" in this project's catalog (referenced as \"" + reference + "\"). It may have been deleted or belong to another project.";
        return result;
    }
    if (descriptor->kind != creation::assets::AssetKind::texture) {
        result.problem = "Asset \"" + descriptor->displayName.toStdString() + "\" (" + reference + ") is a " + creation::assets::toDisplayName(descriptor->kind).toStdString()
            + " asset, not a texture.";
        return result;
    }
    if (!IsImageTextureAsset(*descriptor)) {
        result.problem = "Asset \"" + descriptor->displayName.toStdString() + "\" (" + reference + ") is a texture set, not an image. Reference one of "
            "its images (base colour, normal, roughness ...) instead.";
        return result;
    }
    if (!exists(descriptor->logicalPath)) {
        result.problem = "The texture asset \"" + descriptor->displayName.toStdString() + "\" is listed in the catalog but its image (" + descriptor->logicalPath.toStdString()
            + ") is missing from the project.";
        return result;
    }
    result.asset = *descriptor;
    return result;
}

Exists ExistsIn(const assets::GameResources& resources)
{
    if (resources.entries) {
        auto paths = std::make_shared<std::set<juce::String>>();
        for (const auto& path : resources.entries()) paths->insert(path);
        return [paths](const juce::String& path) { return paths->contains(path); };
    }
    return [&resources](const juce::String& path) {
        juce::MemoryBlock bytes;
        return resources.read && resources.read(path, bytes);
    };
}

juce::String ProblemPrefix(const juce::String& name) { return "Material \"" + name + "\": "; }
} // namespace

bool IsMaterialGraphAsset(const creation::assets::AssetDescriptor& descriptor)
{
    return descriptor.kind == creation::assets::AssetKind::material
        && (descriptor.mediaType == mediaType || descriptor.mediaType == nodeGraphMediaType);
}

bool IsImageTextureAsset(const creation::assets::AssetDescriptor& descriptor)
{
    return descriptor.kind == creation::assets::AssetKind::texture && descriptor.mediaType != textureSetMediaType
        && descriptor.mediaType != gpuTextureMediaType;
}

bool IsAssetReference(const std::string& text) { return text.rfind(assetReferencePrefix, 0) == 0; }
std::string MakeAssetReference(const std::string& assetIdOrVersionId)
{
    return assets::AssetReferenceFor(juce::String(assetIdOrVersionId)).toStdString();
}

bool IsValidRuntimeTextureName(const std::string& name)
{
    if (name.empty() || name.size() > 64) return false;
    for (const auto c : name)
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.')) return false;
    return true;
}

std::string RuntimeTextureName(const std::string& text)
{
    if (text.rfind(runtimeTexturePrefix, 0) != 0) return {};
    auto name = text.substr(std::string(runtimeTexturePrefix).size());
    return IsValidRuntimeTextureName(name) ? name : std::string{};
}

bool IsValidMaterialName(const juce::String& name)
{
    if (name.isEmpty() || name.length() > 64 || name != name.trim() || name.startsWithChar('.') || name.endsWithChar('.')) return false;
    for (const auto character : name)
        if (!(juce::CharacterFunctions::isLetterOrDigit(character) || character == ' ' || character == '-' || character == '_' || character == '.')) return false;
    return true;
}

juce::String MaterialLogicalPath(const juce::String& gameAssetRoot, const juce::String& name)
{
    return gameAssetRoot + "materials/" + name + ".material";
}

juce::MemoryBlock EncodeMaterialDocument(const juce::String& name, const node_system::Graph& graph)
{
    auto* object = new juce::DynamicObject();
    object->setProperty("format", documentFormat);
    object->setProperty("version", documentVersion);
    object->setProperty("name", name);
    object->setProperty("graph", juce::String(node_system::SerializeGraph(graph)));
    const auto text = juce::JSON::toString(juce::var(object), false);
    return juce::MemoryBlock(text.toRawUTF8(), text.getNumBytesAsUTF8());
}

bool DecodeMaterialDocument(const juce::MemoryBlock& bytes, juce::String& name, std::string& graphText,
                            std::unique_ptr<node_system::Graph>& graph, std::string& error)
{
    const auto parsed = juce::JSON::parse(bytes.toString());
    const auto* object = parsed.getDynamicObject();
    if (object == nullptr) { error = "The document is not a material graph (it is not a JSON object)."; return false; }
    if (object->getProperty("format").toString() != documentFormat) { error = "The document is not a material graph (unknown format)."; return false; }
    if (static_cast<int>(object->getProperty("version")) != documentVersion) {
        error = "The material graph document is version " + object->getProperty("version").toString().toStdString() + "; this build reads version " + std::to_string(documentVersion) + ".";
        return false;
    }
    name = object->getProperty("name").toString();
    if (!IsValidMaterialName(name)) { error = "The material graph document has no valid name."; return false; }
    const auto text = object->getProperty("graph").toString();
    if (text.isEmpty()) { error = "The material graph document holds no graph."; return false; }
    graphText = text.toStdString();
    std::string graphError;
    graph = node_system::DeserializeGraph(graphText, graphError);
    if (graph == nullptr) { error = "The material graph could not be read: " + graphError; return false; }
    return true;
}

bool DecodeMaterialAsset(const creation::assets::AssetDescriptor& descriptor, const juce::MemoryBlock& bytes, juce::String& name,
                         std::string& graphText, std::unique_ptr<node_system::Graph>& graph, std::string& error)
{
    if (descriptor.kind != creation::assets::AssetKind::material) { error = "The asset is not a material."; return false; }
    if (descriptor.mediaType == mediaType) {
        if (!DecodeMaterialDocument(bytes, name, graphText, graph, error)) return false;
    } else if (descriptor.mediaType == nodeGraphMediaType) {
        graphText = bytes.toString().toStdString();
        if (graphText.empty()) { error = "The material asset holds no graph."; return false; }
        std::string graphError;
        graph = node_system::DeserializeGraph(graphText, graphError);
        if (graph == nullptr) { error = "The material graph could not be read: " + graphError; return false; }
        name = descriptor.displayName;
    } else {
        error = "The material asset has an unknown media type (" + descriptor.mediaType.toStdString() + ").";
        return false;
    }
    graph->SetTarget(node_system::GraphTarget::Material);
    return true;
}

ResolvedReference ResolveTextureReference(const assets::GameResources& resources, const std::string& reference)
{
    return Resolve(resources.catalog.get(), ExistsIn(resources), reference);
}

MaterialCompileOptions CompileOptionsFor(const creation::assets::AssetCatalog* catalog)
{
    MaterialCompileOptions options;
    if (catalog == nullptr) return options;
    options.normalMapConvention = [catalog](const std::string& reference) -> std::string {
        const auto* found = assets::FindReferencedAsset(catalog, juce::String(reference));
        if (found == nullptr) return {};
        std::vector<std::string> tags;
        for (const auto& tag : found->tags) tags.push_back(tag.toStdString());
        return NormalConventionFromTags(tags);
    };
    return options;
}

std::string NormalConventionSignature(const creation::assets::AssetCatalog* catalog)
{
    std::string signature;
    if (catalog == nullptr) return signature;
    for (const auto& descriptor : catalog->assets) {
        std::vector<std::string> tags;
        for (const auto& tag : descriptor.tags) tags.push_back(tag.toStdString());
        const auto convention = NormalConventionFromTags(tags);
        if (!convention.empty()) signature += descriptor.id.toStdString() + "=" + convention + ";";
    }
    return signature;
}

std::vector<std::string> TextureReferencesOf(const MaterialCompileResult& compiled)
{
    std::vector<std::string> references;
    for (const auto& slot : compiled.source.textures) references.push_back(slot.path);
    for (const auto& set : compiled.source.layerSets) references.insert(references.end(), set.paths.begin(), set.paths.end());
    return references;
}

bool SaveMaterialAsset(creation::assets::ProjectSession& session, const juce::String& gameAssetRoot, const juce::String& name,
                       const node_system::Graph& graph, const node_system::NodeTypeRegistry& registry,
                       creation::assets::AssetDescriptor& saved, juce::String& error)
{
    if (!IsValidMaterialName(name)) {
        error = "\"" + name + "\" is not a valid material name. Use 1 to 64 letters, digits, spaces, '-', '_' or '.'.";
        return false;
    }
    if (!session.isValid()) { error = "There is no open project to save the material into."; return false; }
    const auto compileOptions = CompileOptionsFor(&session.getManifest().assetCatalog);
    const auto compiled = CompileMaterialGraph(graph, registry, &compileOptions);
    if (!compiled.ok) {
        error = "The graph does not compile, so it was not saved:";
        for (const auto& message : compiled.errors) error += "\n" + juce::String(message);
        return false;
    }
    const auto* catalog = &session.getManifest().assetCatalog;
    const Exists exists = [&session](const juce::String& path) { return session.containsEntry(path); };
    juce::Array<creation::assets::AssetDependency> dependencies;
    juce::StringArray problems;
    for (const auto& reference : TextureReferencesOf(compiled)) {
        const auto resolved = Resolve(catalog, exists, reference);
        if (!resolved.ok()) { problems.addIfNotAlreadyThere(resolved.problem); continue; }
        if (!resolved.asset) continue;   // a runtime texture depends on no asset
        const creation::assets::AssetDependency dependency{resolved.asset->id, resolved.asset->versionId};
        if (!dependencies.contains(dependency)) dependencies.add(dependency);
    }
    if (!problems.isEmpty()) {
        error = "The material references textures that cannot be resolved, so it was not saved:\n" + problems.joinIntoString("\n");
        return false;
    }

    const auto data = EncodeMaterialDocument(name, graph);
    creation::assets::ProjectAssetService::ImportOptions options;
    options.kind = creation::assets::AssetKind::material;
    options.displayName = name;
    options.logicalPath = MaterialLogicalPath(gameAssetRoot, name);
    options.mediaType = mediaType;
    options.sourceApp = "Djehuti Engine";
    options.sourceTool = "Material Graph Editor";
    options.description = "Djehuti Suite material graph";
    options.dependencies = dependencies;
    options.derivationKind = dependencies.isEmpty() ? creation::assets::AssetDerivationKind::root : creation::assets::AssetDerivationKind::referential;
    if (!creation::assets::ProjectAssetService::saveGeneratedAsset(session, data, options, saved, error)) return false;
    return session.commit(error);
}

const LoadedMaterial* MaterialLibrary::find(const juce::String& name) const noexcept
{
    for (const auto& material : materials) if (material.name == name) return &material;
    return nullptr;
}

std::size_t MaterialLibrary::usableCount() const noexcept
{
    return static_cast<std::size_t>(std::count_if(materials.begin(), materials.end(), [](const LoadedMaterial& m) { return m.usable(); }));
}

std::size_t MaterialLibrary::problemCount() const noexcept
{
    std::size_t count = problems.size();
    for (const auto& material : materials) count += material.problems.size();
    return count;
}

juce::var MaterialLibrary::Describe() const
{
    auto* object = new juce::DynamicObject();
    object->setProperty("materials", static_cast<int>(materials.size()));
    object->setProperty("usable", static_cast<int>(usableCount()));
    object->setProperty("failed", static_cast<int>(materials.size() - usableCount()));
    juce::Array<juce::var> messages;
    for (const auto& problem : problems) messages.add(juce::String(problem));
    for (const auto& material : materials)
        for (const auto& problem : material.problems) messages.add(ProblemPrefix(material.name) + juce::String(problem));
    object->setProperty("problems", messages);
    return juce::var(object);
}

namespace {
std::atomic<std::size_t> gGraphCompiles{ 0 };
// 128-bit content key (two seeded 64-bit FNV-1a passes) plus the size: identifies a document's exact bytes.
juce::String ContentHash(const juce::MemoryBlock& bytes)
{
    const auto* data = static_cast<const unsigned char*>(bytes.getData());
    std::uint64_t a = 1469598103934665603ull, b = 0x9e3779b97f4a7c15ull;
    for (std::size_t i = 0; i < bytes.getSize(); ++i) { a = (a ^ data[i]) * 1099511628211ull; b = (b ^ data[i]) * 0x100000001b3ull ^ (b >> 31); }
    return juce::String::toHexString(static_cast<juce::int64>(a)) + juce::String::toHexString(static_cast<juce::int64>(b)) + "-" + juce::String(static_cast<juce::int64>(bytes.getSize()));
}
}
std::size_t MaterialGraphCompileCount() noexcept { return gGraphCompiles.load(); }

MaterialLibrary LoadMaterialLibrary(const assets::GameResources& resources, MaterialLoadCache* cache)
{
    MaterialLibrary library;
    if (!resources || !resources.catalog) return library;
    node_system::NodeTypeRegistry registry;
    RegisterMaterialNodes(registry);
    const auto exists = ExistsIn(resources);
    const auto compileOptions = CompileOptionsFor(resources.catalog.get());
    const auto conventionSignature = NormalConventionSignature(resources.catalog.get());
    std::set<juce::String> seenPaths;
    for (const auto& descriptor : resources.catalog->query({creation::assets::AssetKind::material})) {
        if (!IsMaterialGraphAsset(descriptor) || !seenPaths.insert(descriptor.logicalPath).second) continue;
        LoadedMaterial material;
        material.asset = descriptor;
        material.name = descriptor.displayName;
        const std::string revisionKey = (descriptor.id + "|" + descriptor.versionId + "|" + juce::String(descriptor.revision) + "|" + descriptor.logicalPath).toStdString() + "|" + conventionSignature;
        std::shared_ptr<const MaterialLoadCache::Decoded> decoded;
        if (cache != nullptr) {
            if (const auto it = cache->byRevision.find(revisionKey); it != cache->byRevision.end()) { decoded = it->second; ++cache->revisionHits; }
        }
        if (decoded == nullptr) {
            juce::MemoryBlock bytes;
            if (!resources.read(descriptor.logicalPath, bytes)) {
                material.problems.push_back("Its document (" + descriptor.logicalPath.toStdString() + ") could not be read from the project.");
                library.materials.push_back(std::move(material));
                continue;
            }
            const auto contentKey = juce::String(descriptor.mediaType) + "|" + ContentHash(bytes) + "|" + conventionSignature;
            if (cache != nullptr) {
                if (const auto it = cache->byContent.find(contentKey.toStdString()); it != cache->byContent.end()) { decoded = it->second; ++cache->contentHits; }
            }
            if (decoded == nullptr) {
                auto fresh = std::make_shared<MaterialLoadCache::Decoded>();
                std::unique_ptr<node_system::Graph> graph;
                std::string error;
                if (!DecodeMaterialAsset(descriptor, bytes, fresh->storedName, fresh->graphText, graph, error)) fresh->decodeProblem = error;
                else {
                    fresh->graph = std::move(graph);
                    fresh->compiled = CompileMaterialGraph(*fresh->graph, registry, &compileOptions);
                    ++gGraphCompiles;
                    if (cache != nullptr) ++cache->compiles;
                }
                decoded = fresh;
                if (cache != nullptr) cache->byContent[contentKey.toStdString()] = decoded;
            }
            if (cache != nullptr) cache->byRevision[revisionKey] = decoded;
        }
        if (!decoded->decodeProblem.empty()) {
            material.problems.push_back(decoded->decodeProblem);
            library.materials.push_back(std::move(material));
            continue;
        }
        material.graphText = decoded->graphText;
        material.graph = decoded->graph;
        const auto& storedName = decoded->storedName;
        if (storedName != material.name)
            material.problems.push_back("The document is named \"" + storedName.toStdString() + "\" but its asset is named \"" + material.name.toStdString() + "\".");
        material.compiled = decoded->compiled;
        if (!material.compiled.ok) {
            for (const auto& message : material.compiled.errors) material.problems.push_back("The graph does not compile: " + message);
        } else {
            for (const auto& reference : TextureReferencesOf(material.compiled)) {
                auto resolved = Resolve(resources.catalog.get(), exists, reference);
                if (!resolved.ok()) material.problems.push_back(resolved.problem);
                material.references.push_back(std::move(resolved));
            }
        }
        library.materials.push_back(std::move(material));
    }
    return library;
}

bool ReadTexture(const assets::GameResources& resources, const ResolvedReference& reference, juce::MemoryBlock& bytes, std::string& error)
{
    if (!reference.ok()) { error = reference.problem; return false; }
    if (!reference.asset) { error = "\"" + reference.reference + "\" is a runtime texture: the game generates it, there is no image to read."; return false; }
    if (!resources.read || !resources.read(reference.asset->logicalPath, bytes)) {
        error = "The image of texture asset \"" + reference.asset->displayName.toStdString() + "\" (" + reference.asset->logicalPath.toStdString() + ") could not be read.";
        return false;
    }
    if (bytes.getSize() == 0 || bytes.getSize() > maximumTextureBytes) {
        error = "The image of texture asset \"" + reference.asset->displayName.toStdString() + "\" is empty or larger than " + std::to_string(maximumTextureBytes / (1024 * 1024)) + " MB.";
        return false;
    }
    return true;
}

bool ReadTextureForGpu(const assets::GameResources& resources, const ResolvedReference& reference, juce::MemoryBlock& bytes, std::string& error,
                       std::optional<creation::assets::AssetDescriptor>* compressed)
{
    if (compressed) compressed->reset();
    if (reference.ok() && reference.asset && resources.catalog && resources.read)
        if (const auto* derived = FindGpuTexture(*resources.catalog, *reference.asset)) {
            juce::MemoryBlock candidate;
            if (resources.read(derived->logicalPath, candidate)) {
                const auto header = ParseGpuTexture(candidate.getData(), candidate.getSize());
                if (header && header->sourceRevision == static_cast<std::uint32_t>(std::max(0, reference.asset->revision))) {
                    bytes = std::move(candidate);
                    if (compressed) *compressed = *derived;
                    return true;
                }
            }
        }
    return ReadTexture(resources, reference, bytes, error);
}
} // namespace ce::material
