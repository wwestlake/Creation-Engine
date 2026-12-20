#include <cstring>
#include <cstdio>
#include "Scene/AssetCatalog.h"
#include "Diagnostics/RenderDiagnostics.h"

#include <algorithm>
#include <set>
#include <iostream>

#include <creation/material/material_compiler.h>
#include <creation/material/material_nodes.h>
#include <node_system/frgraph_serialization.h>
#include <node_system/graph.h>
#include <node_system/type_registry.h>

#include "Assets/AssetPackStore.h"
#include "Assets/GameResources.h"
#include "Render/Import/GltfLoader.h"
#include "Render/Scene/ProceduralMesh.h"

namespace ce::scene {

namespace {

std::shared_ptr<Skeleton> MakeSkeleton(const LoadedModel& model) {
    auto skeleton = std::make_shared<Skeleton>();
    if (!model.skin.has_value()) return skeleton;
    skeleton->joints.reserve(model.skin->joints.size());
    for (const auto& loadedJoint : model.skin->joints) {
        Skeleton::Joint joint;
        joint.name = loadedJoint.name;
        joint.parentIndex = loadedJoint.parentIndex;
        joint.inverseBindMatrix = loadedJoint.inverseBindMatrix;
        joint.localBindTransform = loadedJoint.localBindTransform;
        joint.rootParentBindTransform = loadedJoint.rootParentBindTransform;
        joint.bindTranslation = loadedJoint.bindTranslation;
        joint.bindRotation[0] = loadedJoint.bindRotation[0];
        joint.bindRotation[1] = loadedJoint.bindRotation[1];
        joint.bindRotation[2] = loadedJoint.bindRotation[2];
        joint.bindRotation[3] = loadedJoint.bindRotation[3];
        joint.bindScale = loadedJoint.bindScale;
        skeleton->joints.push_back(std::move(joint));
    }
    return skeleton;
}

node_system::Pin* FindInputPin(node_system::Node& node, const char* name) {
    const auto it = std::find_if(node.Inputs().begin(), node.Inputs().end(),
                                  [&](const node_system::Pin& pin) { return pin.name == name; });
    return it == node.Inputs().end() ? nullptr : node.FindPin(it->id);
}

// One Texture Sample node, its "texture" input set to the given absolute
// disk path -- the same convention MaterialGraphPanel's hand-authored
// graphs already use (material_nodes.cpp's own doc: "texture is an
// absolute file path, resolved into a real GPU texture when the graph
// compiles").
node_system::Node* AddTextureSampleNode(node_system::Graph& graph, const node_system::NodeTypeRegistry& registry,
                                         const juce::String& texturePath) {
    auto* node = node_system::AddRegisteredNode(graph, registry, "material.texture.sample2d");
    if (node == nullptr) return nullptr;
    if (auto* texturePin = FindInputPin(*node, "texture")) texturePin->defaultValue = texturePath.toStdString();
    return node;
}

// glTF import's answer to "the importer can just build the material
// itself" -- a real Material Graph (the same data model
// MaterialGraphPanel's hand-authored graphs use), generated directly from
// whatever texture maps the source file actually has, then compiled and
// bound exactly the way MaterialGraphPanel::compileAndSave already does.
// No human has to open the graph editor for the common "here's a base
// color texture, maybe a metallic-roughness texture" case -- this IS that
// graph, authored programmatically instead of by hand.
//
// Normal maps are intentionally NOT wired to Material Output's normal
// input here (see LoadedMaterial::normalTexturePath's own comment,
// GltfLoader.h) -- the compiled-graph pipeline has no tangent basis to
// decode a tangent-space sample into a valid world-space normal yet, so a
// Texture Sample node is still generated (present and ready once that
// support exists) but left unconnected rather than wired to something
// that would render visibly wrong.
void ApplyGeneratedMaterialGraph(Material& material, const LoadedMaterial& srcMaterial, AssetCatalog& catalog) {
    node_system::NodeTypeRegistry registry;
    material::RegisterMaterialNodes(registry);
    node_system::Graph graph("Imported Material", node_system::GraphTarget::Material);

    auto* outputNode = node_system::AddRegisteredNode(graph, registry, "material.surface.output");
    if (outputNode == nullptr) return;

    if (srcMaterial.baseColorTexturePath.existsAsFile()) {
        if (auto* sampleNode = AddTextureSampleNode(graph, registry, srcMaterial.baseColorTexturePath.getFullPathName())) {
            if (auto* baseColorInput = FindInputPin(*outputNode, "baseColor"))
                graph.Connect(sampleNode->Id(), sampleNode->Outputs().front().id, outputNode->Id(), baseColorInput->id);
        }
    }

    if (srcMaterial.metallicRoughnessTexturePath.existsAsFile()) {
        // glTF spec, "Metal-Roughness Material": G channel = roughness,
        // B channel = metallic -- the same texture packed both ways every
        // common export pipeline (Blender, Substance) already uses.
        if (auto* sampleNode =
                AddTextureSampleNode(graph, registry, srcMaterial.metallicRoughnessTexturePath.getFullPathName())) {
            auto addMask = [&](const char* channel, const char* outputInputName) {
                auto* maskNode = node_system::AddRegisteredNode(graph, registry, "material.componentmask");
                if (maskNode == nullptr) return;
                if (auto* channelPin = FindInputPin(*maskNode, "channel")) channelPin->defaultValue = std::string(channel);
                if (auto* valuePin = FindInputPin(*maskNode, "value"))
                    graph.Connect(sampleNode->Id(), sampleNode->Outputs().front().id, maskNode->Id(), valuePin->id);
                if (auto* outputInput = FindInputPin(*outputNode, outputInputName))
                    graph.Connect(maskNode->Id(), maskNode->Outputs().front().id, outputNode->Id(), outputInput->id);
            };
            addMask("g", "roughness");
            addMask("b", "metallic");
        }
    }

    if (srcMaterial.normalTexturePath.existsAsFile()) {
        AddTextureSampleNode(graph, registry, srcMaterial.normalTexturePath.getFullPathName());
    }

    const auto compileResult = material::CompileMaterialGraph(graph, registry);
    if (!compileResult.ok) {
        // A generated graph failing to compile is a real bug in this
        // function, not a user-facing condition -- fall back to the
        // factor-only flat material (already set by the caller) rather
        // than leaving the entity with no material at all.
        std::cout << "[catalog] generated material graph failed to compile; using flat material instead." << std::endl;
        for (const auto& err : compileResult.errors) std::cout << "  " << err << std::endl;
        return;
    }

    material.compiledMaterialSource = juce::String(compileResult.source.declarations) + "\n" +
                                       juce::String(compileResult.source.evaluateFunction) + "\n" +
                                       juce::String(compileResult.source.vertexFunction);
    material.savedGraphSource = node_system::SerializeGraph(graph);
    material.textureBindings.clear();
    for (const auto& tex : compileResult.source.textures) {
        if (auto texture = catalog.GetOrLoadTexture(juce::File(tex.path))) {
            material.textureBindings[tex.uniformName] = texture;
        }
    }
}

} // namespace

juce::String AssetCatalog::PackAssetKey(const juce::String& packId, const juce::String& version,
                                        const juce::String& assetId)
{
    return packId + "@" + version + ":" + assetId;
}

void AssetCatalog::AddProcedural(const juce::String& name, const std::vector<Vertex>& vertices,
                                  const std::vector<GLuint>& indices, juce::Vector3D<float> albedo) {
    auto mesh = std::make_shared<Mesh>();
    mesh->Upload(vertices, indices);

    auto material = std::make_shared<Material>();
    material->albedo = albedo;
    material->metallic = 0.1f;
    material->roughness = 0.6f;

    const std::lock_guard<std::mutex> lock(mutex_);
    if (assets_.find(name.toStdString()) == assets_.end()) {
        names_.push_back(name);
    }
    assets_[name.toStdString()] = Asset{ name, {}, {}, {}, mesh, material };
}

bool AssetCatalog::LoadAssetPack(const juce::String& packId, const juce::String& version, juce::String& errorMessage) {
    const auto key = (packId + "@" + version).toStdString();
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (loadedPacks_.contains(key)) return true;
    }

    assets::AssetPackStore::Manifest manifest;
    if (! assets::AssetPackStore::readManifest(packId, version, manifest, errorMessage)) return false;
    juce::File cacheDirectory;
    if (! assets::AssetPackStore::materializePack(packId, version, cacheDirectory, errorMessage)) return false;
    return LoadAssetPackFiles(manifest,cacheDirectory,errorMessage);
}
bool AssetCatalog::LoadAssetPackFiles(const assets::AssetPackStore::Manifest& manifest,const juce::File& cacheDirectory,
                                      juce::String& errorMessage)
{
    const auto& packId=manifest.id;
    const auto& version=manifest.version;
    const auto key=(packId+"@"+version).toStdString();
    {
        const std::lock_guard lock(mutex_);
        if (loadedPacks_.contains(key)) return true;
    }
    for (const auto& declared : manifest.assets)
    {
        const auto cacheKey = PackAssetKey(packId, version, declared.id);
        if (declared.kind == "procedural-mesh")
        {
            std::vector<Vertex> vertices;
            std::vector<GLuint> indices;
            if (declared.generator == "cube") GenerateCube(vertices, indices);
            else if (declared.generator == "uv-sphere") GenerateUVSphere(24, 48, vertices, indices);
            else
            {
                errorMessage = "Unsupported procedural mesh generator: " + declared.generator;
                return false;
            }
            AddProcedural(cacheKey, vertices, indices,
                          declared.generator == "cube" ? juce::Vector3D<float>{ 0.6f, 0.3f, 0.7f }
                                                        : juce::Vector3D<float>{ 0.2f, 0.5f, 0.8f });
            SetSourceIdentity(cacheKey, declared.id, {}, packId, version);
            // The exact pack-qualified key is the authoritative identity.  The
            // first pack loaded also establishes the conventional engine asset
            // name (for example, "Cube") used by scene content authored before
            // pack identity was recorded on the object.
            if (Find(declared.id).mesh == nullptr)
                AddAlias(declared.id, cacheKey);
        }
        else if (declared.kind == "animation-library")
        {
            LoadedModel model;
            const auto payloadFile = cacheDirectory.getChildFile(declared.payload);
            if (declared.payload.isEmpty() || ! LoadGltf(payloadFile, model) || ! model.skin.has_value() || model.animations.empty())
            {
                std::cout << "[catalog] could not decode animation library " << declared.id << " from Asset Pack " << packId
                          << "; continuing without it." << std::endl;
                continue;
            }
            AnimationLibrary library;
            library.skeleton = MakeSkeleton(model);
            library.clips = std::make_shared<std::vector<AnimationClip>>(model.animations);
            library.modelSpaceBasis = model.modelSpaceBasis;
            library.retargetConfigJson = payloadFile.withFileExtension(".retarget.json").loadFileAsString();
            const std::lock_guard<std::mutex> lock(mutex_);
            animationLibraries_[declared.id.toStdString()] = std::move(library);
        }
        else if (declared.kind == "model" || declared.kind == "character")
        {
            LoadedModel model;
            if (declared.payload.isEmpty() || ! LoadGltf(cacheDirectory.getChildFile(declared.payload), model) ||
                model.primitives.empty() || ! AddFromModel(cacheKey, model))
            {
                // One broken optional model must not take down the whole pack --
                // scenes that never reference this asset (e.g. the default
                // starter scene, which only uses the procedural Cube/Sphere)
                // would otherwise fail to render anything at all over an asset
                // they never asked for. Log it and keep going; assets already
                // registered above (procedural meshes processed earlier in this
                // loop) remain usable either way.
                std::cout << "[catalog] could not decode model " << declared.id << " from Asset Pack " << packId
                          << "; continuing without it." << std::endl;
                continue;
            }
            SetSourceIdentity(cacheKey, declared.id, {}, packId, version);
            // Register each mesh-bearing source node as its own GPU entry and
            // retain the source hierarchy. A packed character is a complete
            // authored object, not an implicit alias for primitive zero.
            ModelHierarchy hierarchy;
            hierarchy.nodes.reserve(model.nodes.size());
            hierarchy.modelSpaceBasis = model.modelSpaceBasis;
            for (std::size_t nodeIndex = 0; nodeIndex < model.nodes.size(); ++nodeIndex) {
                const auto& sourceNode = model.nodes[nodeIndex];
                ModelHierarchyNode node;
                node.sourceNodeIndex = static_cast<int>(nodeIndex);
                node.parentIndex = sourceNode.parentIndex;
                node.localTransform.position = { sourceNode.localTranslation.x, sourceNode.localTranslation.y,
                                                 sourceNode.localTranslation.z };
                node.localTransform.eulerRotationRadians = { sourceNode.localEulerRotationRadians.x,
                                                              sourceNode.localEulerRotationRadians.y,
                                                              sourceNode.localEulerRotationRadians.z };
                node.localTransform.scale = { sourceNode.localScale.x, sourceNode.localScale.y, sourceNode.localScale.z };
                node.hasMesh = sourceNode.meshIndex >= 0;
                node.name = sourceNode.name;
                hierarchy.nodes.push_back(node);
                if (!node.hasMesh) continue;

                const auto nodeKey = NodeAssetKey(cacheKey, {}, static_cast<int>(nodeIndex));
                if (!AddNodeFromModel(nodeKey, model, static_cast<int>(nodeIndex))) {
                    errorMessage = "Could not build mesh node " + juce::String(static_cast<int>(nodeIndex)) +
                                   " for " + declared.id + ".";
                    return false;
                }
                SetSourceIdentity(nodeKey, declared.id, {}, packId, version);
            }
            {
                const std::lock_guard<std::mutex> lock(mutex_);
                modelHierarchies_[cacheKey.toStdString()] = std::move(hierarchy);
            }
            if (Find(declared.id).mesh == nullptr)
                AddAlias(declared.id, cacheKey);
        }
    }
    const std::lock_guard<std::mutex> lock(mutex_);
    loadedPacks_.insert(key);
    std::cout << "[catalog] loaded Asset Pack " << packId << " " << version << std::endl;
    return true;
}

bool AssetCatalog::AddFromModel(const juce::String& name, const LoadedModel& model, creation::assets::VirtualFileSystem* vfs) {
    if (model.primitives.empty()) {
        return false;
    }
    if (!BuildAssetFromPrimitive(name, model, 0, vfs)) return false;
    const auto count = model.meshPrimitiveRanges.empty() ? std::size_t{ 1 } : model.meshPrimitiveRanges.front().count;
    return BuildSurfaces(name, model, 0, count, vfs);
}

std::shared_ptr<Mesh> AssetCatalog::LazySurfaceMesh::Realize() {
    const std::lock_guard<std::mutex> lock(mutex);
    if (mesh == nullptr) {
        mesh = std::make_shared<Mesh>();
        mesh->StageShared(vertices, vertexCount, info, indices);
    }
    return mesh;
}

bool AssetCatalog::BuildSurfaces(const juce::String& name, const LoadedModel& model, std::size_t first, std::size_t count,
                                 creation::assets::VirtualFileSystem* vfs) {
    if (count <= 1) return true;
    const auto surfaceIdOf = [&](std::size_t primitive) {
        const int index = model.primitives[primitive].materialIndex;
        const auto named = index >= 0 && index < static_cast<int>(model.materials.size())
            ? model.materials[static_cast<std::size_t>(index)].name : juce::String();
        return named.isNotEmpty() ? named : "surface:" + juce::String(static_cast<int>(primitive - first));
    };
    // A surface that is opaque, untextured and unskinned needs no mesh or material object of its own: it is drawn through the
    // joined mesh of its group, and only builds its own mesh (from the shared vertex buffer, on first use) if a part overrides it.
    std::vector<signed char> hasDiskTexture(model.materials.size(), -1);   // existsAsFile() once per material, not per primitive
    const auto isPlain = [&](std::size_t primitive) {
        if (model.skin.has_value()) return false;
        const int index = model.primitives[primitive].materialIndex;
        if (index < 0 || index >= static_cast<int>(model.materials.size())) return true;
        const auto& src = model.materials[static_cast<std::size_t>(index)];
        if (src.alphaMode == "MASK" || src.alphaMode == "BLEND") return false;
        if (src.baseColorTextureBytes.getSize() > 0) return false;
        if (vfs != nullptr) return src.baseColorTextureVirtualPath.isEmpty();
        auto& cached = hasDiskTexture[static_cast<std::size_t>(index)];
        if (cached < 0)
            cached = (src.baseColorTexturePath.existsAsFile() || src.metallicRoughnessTexturePath.existsAsFile() || src.normalTexturePath.existsAsFile()) ? 1 : 0;
        return cached == 0;
    };

    struct Plain { std::size_t surface; std::size_t primitive; std::string groupKey; };
    std::vector<Plain> plain;
    std::vector<Asset::Surface> surfaces(count);
    std::map<std::string, std::shared_ptr<Material>> materialsBySignature;
    std::map<std::string, std::pair<VertexSet, std::shared_ptr<gl::Buffer>>> vertexSets;
    for (std::size_t k = 1; k < count; ++k) {
        const auto primitive = first + k;
        if (isPlain(primitive)) {
            const auto& vertices = model.primitives[primitive].vertices;
            const auto set = VertexSetFor(vertices);
            if (!set.info.needsPalette && !set.info.skinned) {
                const int index = model.primitives[primitive].materialIndex;
                const bool valid = index >= 0 && index < static_cast<int>(model.materials.size());
                const auto* src = valid ? &model.materials[static_cast<std::size_t>(index)] : nullptr;
                char sig[160];
                if (src != nullptr)
                    std::snprintf(sig, sizeof(sig), "%.6f,%.6f,%.6f|%.6f|%.6f|%.6f|%.6f", src->baseColorFactor.x, src->baseColorFactor.y, src->baseColorFactor.z,
                                  src->metallicFactor, src->roughnessFactor, src->baseColorAlpha, src->alphaCutoff);
                else std::snprintf(sig, sizeof(sig), "default");
                auto& material = materialsBySignature[sig];
                if (material == nullptr) {
                    material = std::make_shared<Material>();
                    if (src != nullptr) {
                        material->albedo = src->baseColorFactor;
                        material->metallic = src->metallicFactor;
                        material->roughness = src->roughnessFactor;
                        material->blendMode = BlendMode::opaque;
                        material->opacity = src->baseColorAlpha;
                        material->alphaCutoff = src->alphaCutoff;
                    }
                }
                auto& entry = vertexSets[set.key];
                if (entry.second == nullptr) { entry.first = set; entry.second = SharedVertexBuffer(set); }
                auto lazy = std::make_shared<LazySurfaceMesh>();
                lazy->vertices = entry.second;
                lazy->vertexCount = vertices.size();
                lazy->info = set.info;
                lazy->indices = model.primitives[primitive].indices;
                surfaces[k] = { surfaceIdOf(primitive), nullptr, material, std::move(lazy) };
                plain.push_back({ k, primitive, set.key + "|" + sig });
                continue;
            }
        }
        // Textured, translucent, masked or skinned: a full asset of its own, as before.
        if (!BuildAssetFromPrimitive(name + "#surface" + juce::String(static_cast<int>(k)), model, primitive, vfs)) return false;
    }
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        auto& asset = assets_[name.toStdString()];
        surfaces[0] = { surfaceIdOf(first), asset.mesh, asset.material };
        for (std::size_t k = 1; k < count; ++k) {
            if (surfaces[k].lazy != nullptr) continue;
            const auto key = name + "#surface" + juce::String(static_cast<int>(k));
            const auto& part = assets_[key.toStdString()];
            surfaces[k] = { surfaceIdOf(first + k), part.mesh, part.material };
            names_.erase(std::remove(names_.begin(), names_.end(), key), names_.end());
        }
        asset.surfaces = surfaces;
    }

    // Draw sections: plain surfaces of one vertex array and one material become one mesh (their index lists joined); every other
    // surface stays a section of its own.
    std::map<std::string, std::vector<std::size_t>> groups;   // group key -> positions in `plain`
    for (std::size_t p = 0; p < plain.size(); ++p) groups[plain[p].groupKey].push_back(p);
    std::vector<Asset::MergedSection> merged;
    std::vector<bool> covered(count, false);
    for (const auto& [groupKey, members] : groups) {
        const auto& primitives = model.primitives;
        std::vector<GLuint> joined;
        std::vector<std::size_t> indices;
        for (const auto p : members) {
            const auto& list = primitives[plain[p].primitive].indices;
            joined.insert(joined.end(), list.begin(), list.end());
            indices.push_back(plain[p].surface);
            covered[plain[p].surface] = true;
        }
        const auto& vertices = primitives[plain[members.front()].primitive].vertices;
        Asset::MergedSection section;
        section.surfaceIndices = std::move(indices);
        section.mesh = GetOrUploadMesh(vertices, VertexSetFor(vertices), joined);
        section.material = surfaces[section.surfaceIndices.front()].material;
        merged.push_back(std::move(section));
    }
    for (std::size_t s = 1; s < count; ++s)
        if (!covered[s]) merged.push_back({ { s }, surfaces[s].mesh, surfaces[s].material });
    if (diagnostics::RenderDiagnostics::Enabled())
        diagnostics::RenderDiagnostics::Instance().Event("merged-sections", { { "asset", name }, { "surfaces", static_cast<juce::int64>(count) },
                                                                             { "draws", static_cast<juce::int64>(merged.size() + 1) } });
    const std::lock_guard<std::mutex> lock(mutex_);
    if (const auto found = assets_.find(name.toStdString()); found != assets_.end()) found->second.merged = std::move(merged);
    return true;
}

bool AssetCatalog::AddNodeFromModel(const juce::String& name, const LoadedModel& model, int nodeIndex,
                                    creation::assets::VirtualFileSystem* vfs) {
    if (nodeIndex < 0 || static_cast<std::size_t>(nodeIndex) >= model.nodes.size()) {
        return false;
    }
    const auto& node = model.nodes[static_cast<std::size_t>(nodeIndex)];
    if (node.meshIndex < 0 || static_cast<std::size_t>(node.meshIndex) >= model.meshPrimitiveRanges.size()) {
        return false;
    }
    const auto& range = model.meshPrimitiveRanges[static_cast<std::size_t>(node.meshIndex)];
    if (range.count == 0) {
        return false;
    }
    return BuildAssetFromPrimitive(name, model, range.first, vfs) && BuildSurfaces(name, model, range.first, range.count, vfs);
}

juce::String AssetCatalog::PartAssetKey(const juce::String& assetId, const juce::String& versionId, const juce::String& packId,
                                        const juce::String& packVersion, int nodeIndex) {
    const auto base = packId.isNotEmpty() ? PackAssetKey(packId, packVersion, assetId) : assetId;
    return nodeIndex >= 0 ? NodeAssetKey(base, packId.isNotEmpty() ? juce::String() : versionId, nodeIndex) : base;
}

juce::String AssetCatalog::NodeAssetKey(const juce::String& assetId, const juce::String& versionId, int nodeIndex) {
    return assetId + "@" + versionId + "#node" + juce::String(nodeIndex);
}

std::optional<AssetCatalog::AnimationLibrary> AssetCatalog::FindAnimationLibrary(const juce::String& assetId) const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto found = animationLibraries_.find(assetId.toStdString());
    if (found == animationLibraries_.end()) return std::nullopt;
    return found->second;
}

std::optional<AssetCatalog::ModelHierarchy> AssetCatalog::FindModelHierarchy(const juce::String& name) const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto found = modelHierarchies_.find(name.toStdString());
    if (found == modelHierarchies_.end()) return std::nullopt;
    return found->second;
}

namespace {
// 64-bit FNV-1a over 8-byte words, seeded; two seeds give a 128-bit content key.
std::uint64_t HashBytes(const void* data, std::size_t size, std::uint64_t seed) {
    std::uint64_t h = 1469598103934665603ull ^ seed;
    const auto* bytes = static_cast<const unsigned char*>(data);
    std::size_t i = 0;
    for (; i + 8 <= size; i += 8) {
        std::uint64_t word;
        std::memcpy(&word, bytes + i, 8);
        h = (h ^ word) * 1099511628211ull;
        h ^= h >> 29;
    }
    for (; i < size; ++i) h = (h ^ bytes[i]) * 1099511628211ull;
    return h;
}
} // namespace

AssetCatalog::VertexSet AssetCatalog::VertexSetFor(const std::vector<Vertex>& vertices) {
    const auto vBytes = vertices.size() * sizeof(Vertex);
    // Primitives cut from one vertex array arrive as separate copies of it. Match a copy against the few arrays seen last by a
    // memcmp (fast even in a Debug build) so its hash and its bounds/palette/skin scan are paid once per array, not per primitive.
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& memo : recentVertexSets_)
            if (memo.bytes.size() == vertices.size() && std::memcmp(memo.bytes.data(), vertices.data(), vBytes) == 0) {
                ++vertexSetMemoHits_;
                return { memo.key, memo.info };
            }
    }
    char vk[64];
    std::snprintf(vk, sizeof(vk), "%zu:%016llx%016llx", vertices.size(),
                  static_cast<unsigned long long>(HashBytes(vertices.data(), vBytes, 0x9e3779b97f4a7c15ull)),
                  static_cast<unsigned long long>(HashBytes(vertices.data(), vBytes, 0xc2b2ae3d27d4eb4full)));
    VertexSet set{ vk, Mesh::Analyze(vertices) };
    const std::lock_guard<std::mutex> lock(mutex_);
    recentVertexSets_.push_back({ vertices, set.key, set.info });
    if (recentVertexSets_.size() > 4) recentVertexSets_.erase(recentVertexSets_.begin());
    return set;
}

std::shared_ptr<gl::Buffer> AssetCatalog::SharedVertexBuffer(const VertexSet& set) {
    const std::lock_guard<std::mutex> lock(mutex_);
    auto& slot = vertexBuffersByContent_[set.key];
    auto buffer = slot.lock();
    if (buffer == nullptr) { buffer = std::make_shared<gl::Buffer>(); slot = buffer; }
    else ++vertexBufferShares_;
    return buffer;
}

std::shared_ptr<Mesh> AssetCatalog::GetOrUploadMesh(const std::vector<Vertex>& vertices, const std::vector<GLuint>& indices) {
    return GetOrUploadMesh(vertices, VertexSetFor(vertices), indices);
}

std::shared_ptr<Mesh> AssetCatalog::GetOrUploadMesh(const std::vector<Vertex>& vertices, const VertexSet& set, const std::vector<GLuint>& indices) {
    const auto iBytes = indices.size() * sizeof(GLuint);
    char key[200];
    std::snprintf(key, sizeof(key), "%s:%zu:%016llx", set.key.c_str(), indices.size(),
                  static_cast<unsigned long long>(HashBytes(indices.data(), iBytes, 0x165667b19e3779f9ull)));
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (const auto found = meshesByContent_.find(key); found != meshesByContent_.end())
            if (auto existing = found->second.lock()) {
                const auto shares = ++meshShares_;
                if (diagnostics::RenderDiagnostics::Enabled() && shares % 50 == 0)
                    diagnostics::RenderDiagnostics::Instance().Event("mesh-share", { { "uploads", static_cast<juce::int64>(meshUploads_.load()) }, { "shares", static_cast<juce::int64>(shares) } });
                return existing;
            }
    }
    auto vertexBuffer = SharedVertexBuffer(set);
    auto mesh = std::make_shared<Mesh>();
    mesh->Upload(vertices, indices, vertexBuffer, &set.info);
    const auto uploads = ++meshUploads_;
    if (diagnostics::RenderDiagnostics::Enabled() && (uploads <= 20 || uploads % 50 == 0))
        diagnostics::RenderDiagnostics::Instance().Event("mesh-upload", { { "key", juce::String(key) }, { "vertices", static_cast<juce::int64>(vertices.size()) },
                                                                          { "uploads", static_cast<juce::int64>(uploads) }, { "shares", static_cast<juce::int64>(meshShares_.load()) }, { "vertexBufferShares", static_cast<juce::int64>(vertexBufferShares_.load()) } });
    const std::lock_guard<std::mutex> lock(mutex_);
    meshesByContent_[key] = mesh;
    if (meshesByContent_.size() % 512 == 0) {
        for (auto it = vertexBuffersByContent_.begin(); it != vertexBuffersByContent_.end();) it = it->second.expired() ? vertexBuffersByContent_.erase(it) : std::next(it);
        for (auto it = meshesByContent_.begin(); it != meshesByContent_.end();) it = it->second.expired() ? meshesByContent_.erase(it) : std::next(it);
    }
    return mesh;
}

bool AssetCatalog::BuildAssetFromPrimitive(const juce::String& name, const LoadedModel& model, std::size_t primitiveIndex,
                                           creation::assets::VirtualFileSystem* vfs) {
    if (primitiveIndex >= model.primitives.size()) {
        return false;
    }

    auto mesh = GetOrUploadMesh(model.primitives[primitiveIndex].vertices, model.primitives[primitiveIndex].indices);

    auto material = std::make_shared<Material>();
    std::unique_ptr<gl::Texture2D> texture;
    const int materialIndex = model.primitives[primitiveIndex].materialIndex;
    if (materialIndex >= 0 && materialIndex < static_cast<int>(model.materials.size())) {
        const auto& srcMaterial = model.materials[static_cast<std::size_t>(materialIndex)];
        material->albedo = srcMaterial.baseColorFactor;
        material->metallic = srcMaterial.metallicFactor;
        material->roughness = srcMaterial.roughnessFactor;
        material->blendMode = srcMaterial.alphaMode == "MASK" ? BlendMode::masked
            : srcMaterial.alphaMode == "BLEND" ? BlendMode::translucent : BlendMode::opaque;
        material->opacity = srcMaterial.baseColorAlpha;
        material->alphaCutoff = srcMaterial.alphaCutoff;

        const bool hasAnyDiskTexture = vfs == nullptr &&
            (srcMaterial.baseColorTexturePath.existsAsFile() || srcMaterial.metallicRoughnessTexturePath.existsAsFile() ||
             srcMaterial.normalTexturePath.existsAsFile());

        if (srcMaterial.baseColorTextureBytes.getSize() > 0) {
            texture = std::make_unique<gl::Texture2D>();
            if (texture->LoadFromMemory(srcMaterial.baseColorTextureBytes.getData(), srcMaterial.baseColorTextureBytes.getSize(),
                                        srcMaterial.baseColorTextureDebugName)) {
                material->albedoTexture = texture.get();
            }
        } else if (hasAnyDiskTexture) {
            // A real Material Graph, generated on the spot from whichever
            // texture maps this material actually has -- see
            // ApplyGeneratedMaterialGraph's own comment above. Replaces
            // (rather than supplements) the fixed albedo/albedoTexture
            // path below: Material::Resolve() picks one or the other
            // based on compiledMaterialSource being set, never both.
            ApplyGeneratedMaterialGraph(*material, srcMaterial, *this);
        } else if (vfs != nullptr && srcMaterial.baseColorTextureVirtualPath.isNotEmpty()) {
            juce::MemoryBlock textureBytes;
            if (vfs->readFile(srcMaterial.baseColorTextureVirtualPath, textureBytes)) {
                texture = std::make_unique<gl::Texture2D>();
                if (texture->LoadFromMemory(textureBytes.getData(), textureBytes.getSize(),
                                             srcMaterial.baseColorTextureVirtualPath)) {
                    material->albedoTexture = texture.get();
                }
            }
        }
    }

    std::shared_ptr<Skeleton> skeleton;
    if (model.skin.has_value()) {
        skeleton = MakeSkeleton(model);
    }

    std::shared_ptr<std::vector<AnimationClip>> animationClips;
    if (!model.animations.empty()) {
        animationClips = std::make_shared<std::vector<AnimationClip>>(model.animations);
    }

    const std::lock_guard<std::mutex> lock(mutex_);
    if (texture != nullptr) {
        ownedTextures_[name.toStdString()] = std::move(texture);
    }
    if (assets_.find(name.toStdString()) == assets_.end()) {
        names_.push_back(name);
    }
    assets_[name.toStdString()] = Asset{ name, {}, {}, {}, mesh, material, skeleton, animationClips };
    return true;
}

bool AssetCatalog::Add(const juce::String& name, std::shared_ptr<Mesh> mesh, std::shared_ptr<Material> material,
                        std::unique_ptr<gl::Texture2D> ownedTexture) {
    if (mesh == nullptr || material == nullptr) {
        return false;
    }

    const std::lock_guard<std::mutex> lock(mutex_);
    if (ownedTexture != nullptr) {
        ownedTextures_[name.toStdString()] = std::move(ownedTexture);
    }
    if (assets_.find(name.toStdString()) == assets_.end()) {
        names_.push_back(name);
    }
    assets_[name.toStdString()] = Asset{ name, {}, {}, {}, std::move(mesh), std::move(material) };
    return true;
}

bool AssetCatalog::AddAlias(const juce::String& durableAssetId, const juce::String& loadedAssetName)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto source = assets_.find(loadedAssetName.toStdString());
    if (durableAssetId.isEmpty() || source == assets_.end()) return false;
    assets_[durableAssetId.toStdString()] = source->second;
    return true;
}

bool AssetCatalog::SetSourceIdentity(const juce::String& cacheKey, const juce::String& assetId,
                                     const juce::String& versionId, const juce::String& packId,
                                     const juce::String& packVersion)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto entry = assets_.find(cacheKey.toStdString());
    if (entry == assets_.end() || assetId.isEmpty()) return false;
    entry->second.assetId = assetId;
    entry->second.versionId = versionId;
    entry->second.packId = packId;
    entry->second.packVersion = packVersion;
    return true;
}

AssetCatalog::Asset AssetCatalog::Find(const juce::String& name) const {
    const std::lock_guard<std::mutex> lock(mutex_);
    auto it = assets_.find(name.toStdString());
    return it == assets_.end() ? Asset{} : it->second;
}

std::vector<juce::String> AssetCatalog::Names() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return names_;
}

bool AssetCatalog::Remove(const juce::String& name) {
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto key = name.toStdString();
    if (assets_.erase(key) == 0) return false;
    ownedTextures_.erase(key); // no-op if this asset never owned a texture of its own.
    for (int k = 1;; ++k) {   // its extra surfaces (BuildSurfaces)
        const auto surfaceKey = key + "#surface" + std::to_string(k);
        if (assets_.erase(surfaceKey) == 0) break;
        ownedTextures_.erase(surfaceKey);
    }
    names_.erase(std::remove(names_.begin(), names_.end(), name), names_.end());
    return true;
}

std::shared_ptr<Material> AssetCatalog::GetOrCreateMaterial(const juce::String& name) {
    const std::lock_guard<std::mutex> lock(mutex_);
    auto& slot = materials_[name.toStdString()];
    if (slot == nullptr) slot = std::make_shared<Material>();
    return slot;
}

std::shared_ptr<Material> AssetCatalog::FindMaterial(const juce::String& name) const {
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto it = materials_.find(name.toStdString());
    return it == materials_.end() ? nullptr : it->second;
}

std::vector<juce::String> AssetCatalog::MaterialNames() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    std::vector<juce::String> result;
    result.reserve(materials_.size());
    for (const auto& [name, material] : materials_) result.push_back(name);
    return result;
}

bool AssetCatalog::RemoveMaterial(const juce::String& name) {
    const std::lock_guard<std::mutex> lock(mutex_);
    return materials_.erase(name.toStdString()) != 0;
}

std::shared_ptr<gl::Texture2D> AssetCatalog::GetOrLoadTexture(const juce::File& file) {
    const auto key = file.getFullPathName().toStdString();
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (const auto it = loadedTextures_.find(key); it != loadedTextures_.end()) return it->second;
    }

    auto texture = std::make_shared<gl::Texture2D>();
    if (!texture->LoadFromFile(file)) return nullptr;

    const std::lock_guard<std::mutex> lock(mutex_);
    // Another thread could have loaded the same path while this one was
    // decoding -- keep whichever landed first rather than uploading twice.
    auto& slot = loadedTextures_[key];
    if (slot == nullptr) slot = std::move(texture);
    return slot;
}

bool AssetCatalog::InstallMaterial(const material::LoadedMaterial& loaded, const assets::GameResources& resources, std::vector<std::string>& problems)
{
    const auto fail = [&](const std::string& what) { problems.push_back("Material \"" + loaded.name.toStdString() + "\": " + what); };
    if (!loaded.compiled.ok || loaded.graph == nullptr) {
        fail("it did not load or compile, so it was not installed.");
        for (const auto& problem : loaded.problems) fail(problem);
        return false;
    }
    bool complete = true;
    auto target = GetOrCreateMaterial(loaded.name);
    target->compiledMaterialSource = juce::String(loaded.compiled.source.declarations) + "\n" + juce::String(loaded.compiled.source.evaluateFunction)
                                   + "\n" + juce::String(loaded.compiled.source.vertexFunction);
    target->savedGraphSource = loaded.graphText;
    target->parameterFloatValues.clear();
    target->parameterColorValues.clear();
    for (const auto& param : loaded.compiled.source.parameters) {
        if (param.type == node_system::DataType::Color)
            target->parameterColorValues[param.name] = { param.defaultColor.x, param.defaultColor.y, param.defaultColor.z };
        else
            target->parameterFloatValues[param.name] = param.defaultFloat;
    }

    // Reference text -> resolution, as the library already worked it out.
    const auto resolutionOf = [&](const std::string& reference) -> const material::ResolvedReference* {
        for (const auto& resolved : loaded.references) if (resolved.reference == reference) return &resolved;
        return nullptr;
    };
    // `gpu`: read the compressed form when there is one (single textures); layer sets take the images themselves.
    std::optional<creation::assets::AssetDescriptor> compressed;
    const auto textureOf = [&](const std::string& reference, juce::MemoryBlock& bytes, juce::String& version, bool gpu) {
        const auto* resolved = resolutionOf(reference);
        std::string error;
        compressed.reset();
        const bool read = resolved != nullptr && (gpu ? material::ReadTextureForGpu(resources, *resolved, bytes, error, &compressed)
                                                      : material::ReadTexture(resources, *resolved, bytes, error));
        if (!read) {
            fail(resolved == nullptr ? "the texture reference \"" + reference + "\" was not resolved." : error);
            return false;
        }
        version = (resolved->asset->versionId.isEmpty() ? resolved->asset->id : resolved->asset->versionId) + "#" + juce::String(resolved->asset->revision); // a re-saved texture keeps its version id
        if (compressed) version += "+gpu";
        return true;
    };

    target->textureBindings.clear();
    target->layerBindings.clear();
    for (const auto& slot : loaded.compiled.source.textures) {
        if (const auto name = material::RuntimeTextureName(slot.path); !name.empty()) {
            target->textureBindings[slot.uniformName] = RuntimeTexture(name);
            continue;
        }
        juce::MemoryBlock bytes;
        juce::String version;
        if (!textureOf(slot.path, bytes, version, true)) { complete = false; continue; }
        const std::string key = ce::assets::AssetReferenceFor(version).toStdString();
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (const auto it = loadedTextures_.find(key); it != loadedTextures_.end()) { target->textureBindings[slot.uniformName] = it->second; continue; }
        }
        std::shared_ptr<gl::Texture2D> texture;
        if (compressed) {
            // Compressed: starts with its small levels and streams finer ones as objects using it come close.
            texture = streamer_.Create(key + " " + compressed->displayName.toStdString(), bytes,
                                       [resources, path = compressed->logicalPath](juce::MemoryBlock& out) { return resources.read && resources.read(path, out); });
        } else {
            texture = std::make_shared<gl::Texture2D>();
            if (!texture->LoadFromMemory(bytes.getData(), bytes.getSize(), juce::String(slot.path))) texture.reset();
        }
        if (texture == nullptr) {
            fail("the image of " + slot.path + " could not be decoded.");
            complete = false;
            continue;
        }
        const std::lock_guard<std::mutex> lock(mutex_);
        auto& cached = loadedTextures_[key];
        if (cached == nullptr) cached = std::move(texture);
        target->textureBindings[slot.uniformName] = cached;
    }
    for (const auto& set : loaded.compiled.source.layerSets) {
        std::vector<juce::MemoryBlock> images;
        std::vector<juce::String> names;
        std::string key = "layers:";
        bool ready = true;
        for (const auto& reference : set.paths) {
            if (!material::RuntimeTextureName(reference).empty()) {
                fail(reference + " is a runtime texture; layer sets take texture assets only.");
                ready = false;
                continue;
            }
            juce::MemoryBlock bytes;
            juce::String version;
            if (!textureOf(reference, bytes, version, false)) { ready = false; continue; }
            images.push_back(std::move(bytes));
            names.push_back(juce::String(reference));
            key += version.toStdString() + "\n";
        }
        if (!ready) { complete = false; continue; }
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (const auto it = loadedLayerSets_.find(key); it != loadedLayerSets_.end()) { target->layerBindings[set.uniformName] = it->second; continue; }
        }
        auto layerSet = std::make_shared<gl::Texture2DArray>();
        if (!layerSet->LoadFromMemory(images, names)) {
            fail("the layer set " + set.uniformName + " could not be built from its images.");
            complete = false;
            continue;
        }
        const std::lock_guard<std::mutex> lock(mutex_);
        auto& cached = loadedLayerSets_[key];
        if (cached == nullptr) cached = std::move(layerSet);
        target->layerBindings[set.uniformName] = cached;
    }
    return complete;
}

std::shared_ptr<gl::Texture2D> AssetCatalog::RuntimeTexture(const std::string& name) {
    const std::lock_guard<std::mutex> lock(mutex_);
    auto& entry = runtimeTextures_[name];
    if (entry.texture == nullptr) {
        entry.texture = std::make_shared<gl::Texture2D>();
        entry.texture->SetPixelsDeferred(1, 1, 4, { 255, 255, 255, 255 }, false);
    }
    return entry.texture;
}

bool AssetCatalog::SetRuntimeTexture(const std::string& name, int width, int height, std::vector<std::uint8_t> rgba) {
    if (!material::IsValidRuntimeTextureName(name) || width <= 0 || height <= 0 || width > 4096 || height > 4096
        || rgba.size() != static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4)
        return false;
    auto texture = RuntimeTexture(name);
    texture->SetPixelsDeferred(width, height, 4, std::move(rgba), true);
    const std::lock_guard<std::mutex> lock(mutex_);
    runtimeTextures_[name].width = width;
    runtimeTextures_[name].height = height;
    return true;
}

std::vector<AssetCatalog::RuntimeTextureInfo> AssetCatalog::RuntimeTextures() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    std::vector<RuntimeTextureInfo> list;
    for (const auto& [name, entry] : runtimeTextures_)
        list.push_back({ name, entry.width, entry.height, entry.texture ? entry.texture->Revision() : 0 });
    return list;
}

bool AssetCatalog::AssignMaterial(const juce::String& meshAssetName, const juce::String& materialName) {
    std::shared_ptr<Material> material;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        auto assetIt = assets_.find(meshAssetName.toStdString());
        if (assetIt == assets_.end()) return false;

        auto& materialSlot = materials_[materialName.toStdString()];
        if (materialSlot == nullptr) materialSlot = std::make_shared<Material>();
        material = materialSlot;
        assetIt->second.material = material;
    }
    return true;
}

} // namespace ce::scene

namespace ce::scene {
juce::var AssetCatalog::DescribeMemory() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    juce::Array<juce::var> meshes, textures;
    std::size_t meshBytes = 0, textureBytes = 0;
    std::set<const Mesh*> countedMeshes;
    for (const auto& name : names_) {
        const auto it = assets_.find(name.toStdString());
        if (it == assets_.end() || it->second.mesh == nullptr) continue;
        const auto* mesh = it->second.mesh.get();
        if (!countedMeshes.insert(mesh).second) continue;   // two names for one mesh count once
        auto* row = new juce::DynamicObject();
        row->setProperty("name", name);
        row->setProperty("asset", it->second.assetId);
        row->setProperty("vertices", static_cast<juce::int64>(mesh->VertexCount()));
        row->setProperty("indices", static_cast<juce::int64>(mesh->IndexCount()));
        row->setProperty("bytes", static_cast<juce::int64>(mesh->GpuBytes()));
        meshes.add(juce::var(row));
        meshBytes += mesh->GpuBytes();
    }
    const auto addTexture = [&](const std::string& key, const gl::Texture2D& texture, const char* kind) {
        auto* row = new juce::DynamicObject();
        row->setProperty("key", juce::String(key));
        row->setProperty("kind", kind);
        row->setProperty("width", texture.Width());
        row->setProperty("height", texture.Height());
        row->setProperty("compressed", texture.CompressedFormat() != 0);
        row->setProperty("residentLevel", texture.ResidentLevel());
        row->setProperty("bytes", static_cast<juce::int64>(texture.GpuBytes()));
        textures.add(juce::var(row));
        textureBytes += texture.GpuBytes();
    };
    for (const auto& [key, texture] : loadedTextures_) if (texture) addTexture(key, *texture, "material");
    for (const auto& [key, texture] : ownedTextures_) if (texture) addTexture(key, *texture, "model");
    for (const auto& [key, entry] : runtimeTextures_) if (entry.texture) addTexture("runtime:" + key, *entry.texture, "runtime");
    auto* object = new juce::DynamicObject();
    object->setProperty("meshes", meshes);
    object->setProperty("textures", textures);
    object->setProperty("meshBytes", static_cast<juce::int64>(meshBytes));
    object->setProperty("textureBytes", static_cast<juce::int64>(textureBytes));
    object->setProperty("totalBytes", static_cast<juce::int64>(meshBytes + textureBytes));
    return juce::var(object);
}
} // namespace ce::scene
