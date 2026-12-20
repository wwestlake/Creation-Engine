#pragma once
#include <atomic>

#include <map>

#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <JuceHeader.h>

#include "Render/GL/Texture2D.h"
#include "Render/Scene/Material.h"
#include "Render/Scene/Mesh.h"
#include "Render/Scene/Vertex.h"
#include "Scene/Components.h"
#include "Assets/AssetPackStore.h"
#include "Assets/GameResources.h"
#include "Material/MaterialAssets.h"
#include "Render/TextureStreamer.h"

namespace creation::assets { class VirtualFileSystem; }
namespace ce {
struct LoadedModel; // Render/Import/GltfLoader.h
}

namespace ce::scene {

// Owns GPU-resident mesh/material/texture assets behind shared_ptr, so
// multiple placed entities can reference the same asset without
// duplicating GPU resources. Lifetime is tied to the GL context — build
// it in newOpenGLContextCreated, drop it in openGLContextClosing, same
// rule every other GL-resource owner in this render layer follows.
//
// Building a Mesh needs a live GL context (vertex/index buffer upload);
// building a Material does not (it only becomes a real shader program
// lazily, the first time something calls Material::Resolve() at draw
// time) — but both happen here together for one asset at a time, so
// callers never have to know which part needs the context and which
// doesn't.
//
// Was safe to read unlocked back when LoadBuiltins() was the only thing
// that ever wrote to it, all before the app did anything else with the
// catalog. AddFromModel() (Source/Import's importers) can now add a new
// asset from the render thread at essentially any time while the message
// thread is concurrently reading Find()/Names() (the "+ Add" menu) — a
// real, exercised race on assets_/names_ without mutex_, not a
// hypothetical. Names() returns by value rather than by reference for
// the same reason ViewportComponent's light getters do: a reference
// handed across the lock boundary could be invalidated the moment a
// concurrent AddFromModel() reallocates names_'s buffer.
class AssetCatalog final {
public:
    // CPU-only description of an imported model's authored hierarchy. The
    // GPU cache keeps one mesh/material entry per mesh-bearing node; this
    // description lets a runtime instance recreate the complete object
    // instead of silently drawing primitive zero only.
    struct ModelHierarchyNode {
        int sourceNodeIndex = -1;
        int parentIndex = -1;
        engine::Transform localTransform;
        bool hasMesh = false;
        juce::String name;   // the source node's authored name
    };

    struct ModelHierarchy {
        std::vector<ModelHierarchyNode> nodes;
        juce::Matrix3D<float> modelSpaceBasis;
    };

    // The mesh of one surface (glTF primitive), made on first use. Surfaces drawn through a joined section never need one unless a
    // part overrides them; it shares the vertex buffer of the section that drew them and is created without any GL call.
    struct LazySurfaceMesh {
        std::shared_ptr<gl::Buffer> vertices;
        std::size_t vertexCount = 0;
        Mesh::VertexInfo info;
        std::vector<GLuint> indices;
        std::shared_ptr<Mesh> Realize();
    private:
        std::mutex mutex;
        std::shared_ptr<Mesh> mesh;
    };

    struct Asset {
        // Durable source identity. GPU data is a cache; scenes store these
        // values, so a placed item can be resolved after reopening.
        juce::String assetId;
        juce::String versionId;
        juce::String packId;
        juce::String packVersion;
        std::shared_ptr<Mesh> mesh;
        std::shared_ptr<Material> material;
        // AI4: null unless the source model was skinned. Shared (not
        // copied) across every placed instance of this asset the same
        // way mesh/material already are -- the bind pose itself never
        // differs per instance, only future per-instance animation
        // playback state (AI5) would.
        std::shared_ptr<Skeleton> skeleton;

        // AI5: null unless the source model carried at least one
        // animation clip targeting `skeleton`'s joints. Shared across
        // instances for the same reason skeleton is -- clip DATA is
        // asset-level, only a placed entity's scene::Animator (playback
        // position/state) is per-instance.
        std::shared_ptr<std::vector<AnimationClip>> animationClips;

        // Every surface of the part (one per glTF primitive of its mesh), in source order, the first being mesh/material
        // above. id is the primitive's material name: the stable surface id production materials are assigned by.
        // Empty for a single-primitive asset.
        struct Surface {
            juce::String id;
            std::shared_ptr<Mesh> mesh;
            std::shared_ptr<Material> material;
            std::shared_ptr<LazySurfaceMesh> lazy;   // set when `mesh` is empty
            [[nodiscard]] std::shared_ptr<Mesh> GetMesh() const { return mesh != nullptr ? mesh : lazy != nullptr ? lazy->Realize() : nullptr; }
        };
        std::vector<Surface> surfaces;

        // The surfaces after 0 regrouped for drawing: surfaces with the same opaque, untextured material that are cut from
        // one vertex array are drawn as ONE mesh (their index lists joined). Each entry names the surfaces it covers, so a
        // part that overrides any of them draws those surfaces one by one instead. Empty when nothing could be merged.
        struct MergedSection {
            std::vector<std::size_t> surfaceIndices;   // into `surfaces`, all >= 1
            std::shared_ptr<Mesh> mesh;
            std::shared_ptr<Material> material;
        };
        std::vector<MergedSection> merged;
    };

    // A reusable animation library: a source skeleton and its clips, independent of any character mesh. Bound to a
    // character's skeleton by Animation/AnimationRetarget (a pack asset of kind "animation-library"; its retarget
    // configuration is the sidecar "<payload stem>.retarget.json").
    struct AnimationLibrary {
        std::shared_ptr<Skeleton> skeleton;
        std::shared_ptr<std::vector<AnimationClip>> clips;
        juce::Matrix3D<float> modelSpaceBasis;
        juce::String retargetConfigJson;
    };
    [[nodiscard]] std::optional<AnimationLibrary> FindAnimationLibrary(const juce::String& assetId) const;

    // Loads the built-in primitives (always available) and optional bundled
    // demo content from the project VFS when present.
    void LoadBuiltins(creation::assets::VirtualFileSystem& vfs);

    // Resolves declared pack assets into the GL cache. The exact VFS pack
    // version is runtime authority; a local decoder cache is temporary only.
    bool LoadAssetPack(const juce::String& packId, const juce::String& version, juce::String& errorMessage);
    bool LoadAssetPackFiles(const assets::AssetPackStore::Manifest&,const juce::File&,juce::String&);
    [[nodiscard]] static juce::String PackAssetKey(const juce::String& packId,
                                                    const juce::String& version,
                                                    const juce::String& assetId);
    // The key a placed part's mesh is registered under (as ViewportComponent resolves it): pack-qualified for a pack asset,
    // NodeAssetKey for one node of a multi-part model.
    [[nodiscard]] static juce::String PartAssetKey(const juce::String& assetId, const juce::String& versionId,
                                                   const juce::String& packId, const juce::String& packVersion, int nodeIndex);

    // Builds a Mesh/Material (and texture/Skeleton, if the model has
    // them) from already-parsed glTF data and registers it under `name`,
    // overwriting any existing asset with that name. Only the first
    // primitive is used, same limitation LoadBuiltins()' BoxTextured
    // loading already has. Pass `vfs` when model's textures were
    // resolved through it
    // (LoadGltfFromVfs populated LoadedMaterial::baseColorTextureVirtualPath);
    // leave it null for disk-resolved models (LoadGltf populated
    // baseColorTexturePath instead) -- mirrors LoadGltf/LoadGltfFromVfs's
    // own disk-vs-VFS duality. Must be called with a current GL context
    // (Mesh::Upload/Texture2D need one) -- callers off the render thread
    // need to hop via OpenGLContext::executeOnGLThread first.
    bool AddFromModel(const juce::String& name, const LoadedModel& model, creation::assets::VirtualFileSystem* vfs = nullptr);

    // Same as AddFromModel, but builds from ONE mesh-bearing node of a
    // multi-part model instead of always the file's first primitive --
    // see docs/OBJECT_MODEL.md's "Multi-part import decomposes into
    // components". nodeIndex indexes LoadedModel::nodes; the node's own
    // meshIndex resolves which primitive range (LoadedModel::
    // meshPrimitiveRanges) to build from. Returns false if nodeIndex is
    // out of range or that node has no mesh.
    bool AddNodeFromModel(const juce::String& name, const LoadedModel& model, int nodeIndex,
                          creation::assets::VirtualFileSystem* vfs = nullptr);

    // Runtime cache key for one part of a multi-part durable asset --
    // AddNodeFromModel/Find callers use this instead of the bare assetId
    // whenever nodeIndex >= 0 (see MeshAssetReference::nodeIndex).
    [[nodiscard]] static juce::String NodeAssetKey(const juce::String& assetId, const juce::String& versionId,
                                                    int nodeIndex);

    // Returns the complete source hierarchy for an already-loaded model.
    // The returned value contains no GPU state and is safe to consume while
    // the renderer uses the associated mesh cache.
    [[nodiscard]] std::optional<ModelHierarchy> FindModelHierarchy(const juce::String& name) const;

    // Registers an already-built mesh/material pair under `name`,
    // overwriting any existing asset with that name -- the generic
    // primitive AddProcedural/AddFromModel are themselves effectively
    // built on top of. For an importer that just needs "here's a Mesh
    // and Material, please track them" (e.g. TextureAssetImporter, which
    // reuses a stock cube mesh rather than parsing one), this skips the
    // model-parsing-specific machinery those two carry. Pass
    // ownedTexture when the caller built a new Texture2D for this asset
    // -- ownership transfers to the catalog (same as AddFromModel's own
    // textures), and material->albedoTexture should already point at it.
    bool Add(const juce::String& name, std::shared_ptr<Mesh> mesh, std::shared_ptr<Material> material,
             std::unique_ptr<gl::Texture2D> ownedTexture = nullptr);

    // Maps a durable VFS asset ID to an already-loaded catalog entry without
    // adding a second row to the authoring UI. The live catalog remains a GPU
    // cache; scene serialization uses the durable ID.
    bool AddAlias(const juce::String& durableAssetId, const juce::String& loadedAssetName);

    // Assigns the durable source identity after a loader has populated the
    // GPU cache entry. Used by VFS packs and project-content importers.
    bool SetSourceIdentity(const juce::String& cacheKey, const juce::String& assetId,
                           const juce::String& versionId = {}, const juce::String& packId = {},
                           const juce::String& packVersion = {});

    // Returns a copy (two shared_ptr refcount bumps, cheap) rather than a
    // pointer/reference into assets_ -- a concurrent AddFromModel() call
    // re-importing the same name would otherwise be free to overwrite the
    // very Asset a caller on another thread is still reading through a
    // pointer to. Asset{} (mesh == nullptr) means "not found".
    Asset Find(const juce::String& name) const;
    std::vector<juce::String> Names() const;

    // Evicts a mesh asset from the runtime GPU cache -- frees this
    // catalog's own mesh/material/skeleton/texture references. An entity
    // already placed from this asset (Find() returns a copy of the
    // shared_ptrs, not a reference into assets_) keeps its own copies
    // alive regardless; this only stops the asset from being findable/
    // placeable/browsable going forward. Callers are responsible for any
    // dependency check before calling this -- Remove() itself is
    // unconditional, same as Add()/AddFromModel() do no such check either.
    // Returns false if name isn't a registered asset.
    bool Remove(const juce::String& name);

    // Materials are their own named, independent registry -- NOT a value
    // owned by whichever mesh asset happens to reference one. A Material
    // can be edited (MaterialGraphPanel) with no mesh asset in the
    // picture at all, the same way opening a Material asset in a content
    // browser never requires selecting an object first. A mesh asset's
    // own Asset::material field is a SLOT: a shared_ptr reference into
    // this registry, not an embedded, privately-owned instance -- see
    // AssignMaterial below for repointing a slot to a different named
    // material.
    //
    // Returns the SAME shared_ptr on every call for a given name (never
    // rebuilds it) -- MaterialGraphPanel calls this once per compile and
    // mutates the returned object's fields in place, so every mesh slot
    // already pointing at this name sees the update through the shared
    // instance without needing to re-resolve anything.
    std::shared_ptr<Material> GetOrCreateMaterial(const juce::String& name);
    [[nodiscard]] std::shared_ptr<Material> FindMaterial(const juce::String& name) const;
    [[nodiscard]] std::vector<juce::String> MaterialNames() const;

    // Evicts a material from the registry. Same "runtime cache only, no
    // dependency check" contract as Remove() above -- a mesh asset slot
    // still pointing at this name (AssignMaterial) keeps its own
    // shared_ptr alive; it just stops being resolvable by name for any
    // *new* AssignMaterial/GetOrCreateMaterial call. Returns false if
    // name isn't a registered material.
    bool RemoveMaterial(const juce::String& name);

    // Repoints a mesh asset's material SLOT to reference a different
    // named material (creating that material, empty, if it doesn't exist
    // yet) -- the actual "assign this material to this object" action,
    // kept deliberately separate from editing/compiling a material
    // itself. Returns false if meshAssetName isn't a registered mesh
    // asset.
    bool AssignMaterial(const juce::String& meshAssetName, const juce::String& materialName);

    // A bare texture, independent of any mesh/material -- for a Texture
    // Sample node's own reference (ce::material::CompileMaterialGraph's
    // texture slots). Keyed by absolute file path since there's no
    // asset-picker/import step yet (see material_nodes.cpp's Texture
    // Sample description): loading the same path twice returns the same
    // cached instance rather than re-uploading it. Must be called with a
    // current GL context, same as Add()/AddFromModel() above -- callers
    // off the render thread need to hop via
    // OpenGLContext::executeOnGLThread first. Returns nullptr if the file
    // doesn't decode as an image.
    std::shared_ptr<gl::Texture2D> GetOrLoadTexture(const juce::File& file);

    // Makes a material graph asset (material::LoadedMaterial) the named material of this catalog: its compiled source,
    // parameters and graph go onto the shared Material object, and its texture references are resolved through `resources`
    // (the project, or the package), decoded and uploaded. Textures are cached by asset version, so two materials that share
    // an image share its texture. Needs a current GL context (call it through RunOnGLThread). A reference that cannot be
    // resolved or decoded leaves that slot unbound, adds a sentence to `problems` and makes the result false; the rest of the
    // material is still installed. A material that did not compile is not installed.
    bool InstallMaterial(const material::LoadedMaterial& loaded, const assets::GameResources& resources, std::vector<std::string>& problems);

    // Runtime textures (docs/RUNTIME_TEXTURES.md): `runtime:<name>` slots and references share one texture per name. Getting
    // one that was never made creates it as plain white; SetRuntimeTexture replaces its image from any thread (uploaded when
    // it is next bound, so every material, decal and particle sampling it changes at once).
    std::shared_ptr<gl::Texture2D> RuntimeTexture(const std::string& name);
    bool SetRuntimeTexture(const std::string& name, int width, int height, std::vector<std::uint8_t> rgba);
    struct RuntimeTextureInfo { std::string name; int width = 0; int height = 0; std::uint64_t revision = 0; };
    std::vector<RuntimeTextureInfo> RuntimeTextures() const;

    // Compressed textures stream by need (Render/TextureStreamer.h). Update once a frame on the GL thread.
    [[nodiscard]] render::TextureStreamer& Streamer() noexcept { return streamer_; }
    [[nodiscard]] const render::TextureStreamer& Streamer() const noexcept { return streamer_; }
    // What the catalog holds in video memory: meshes (vertex and index bytes) and textures, each by asset, with totals.
    [[nodiscard]] juce::var DescribeMemory() const;

private:
    void AddProcedural(const juce::String& name, const std::vector<Vertex>& vertices,
                        const std::vector<GLuint>& indices, juce::Vector3D<float> albedo);

    // Shared body of AddFromModel/AddNodeFromModel -- builds mesh/
    // material/texture/skeleton/animations from ONE primitive of an
    // already-parsed model and registers the result under `name`.
public:
    // How many distinct GPU meshes were uploaded and how many requests reused one already uploaded.
    [[nodiscard]] std::uint64_t MeshUploadCount() const noexcept { return meshUploads_.load(); }
    [[nodiscard]] std::uint64_t MeshShareCount() const noexcept { return meshShares_.load(); }
    // GL thread. Returns the shared GPU mesh for these exact bytes, uploading it only the first time.
    std::shared_ptr<Mesh> GetOrUploadMesh(const std::vector<Vertex>& vertices, const std::vector<GLuint>& indices);
private:
    struct VertexSet { std::string key; Mesh::VertexInfo info; };
    VertexSet VertexSetFor(const std::vector<Vertex>& vertices);
    std::shared_ptr<gl::Buffer> SharedVertexBuffer(const VertexSet& set);
    std::shared_ptr<Mesh> GetOrUploadMesh(const std::vector<Vertex>& vertices, const VertexSet& set, const std::vector<GLuint>& indices);
    bool BuildAssetFromPrimitive(const juce::String& name, const LoadedModel& model, std::size_t primitiveIndex,
                                 creation::assets::VirtualFileSystem* vfs);
    // Builds every primitive of [first, first + count) and records them as `name`'s surfaces (after name itself was built
    // from `first`). Each extra surface is kept under "<name>#surface<k>" (it owns its texture there) but is not listed.
    bool BuildSurfaces(const juce::String& name, const LoadedModel& model, std::size_t first, std::size_t count,
                       creation::assets::VirtualFileSystem* vfs);

    std::unordered_set<std::string> loadedPacks_;
    mutable std::mutex mutex_;
    // Keyed by the owning asset's name so Remove() can free exactly this
    // asset's texture -- was an unkeyed vector before Remove() existed,
    // since nothing needed to find one again by name until now.
    std::unordered_map<std::string, std::unique_ptr<gl::Texture2D>> ownedTextures_;
    std::unordered_map<std::string, Asset> assets_;
    std::unordered_map<std::string, ModelHierarchy> modelHierarchies_;
    std::unordered_map<std::string, AnimationLibrary> animationLibraries_;
    std::vector<juce::String> names_;
    std::unordered_map<std::string, std::shared_ptr<Material>> materials_;
    std::unordered_map<std::string, std::shared_ptr<gl::Texture2D>> loadedTextures_;
    std::unordered_map<std::string, std::shared_ptr<gl::Texture2DArray>> loadedLayerSets_;
    // Identical static geometry (same vertex and index bytes) shares one GPU mesh across nodes, models and instances.
    std::unordered_map<std::string, std::weak_ptr<Mesh>> meshesByContent_;
    // Meshes cut from one vertex array (glTF primitives sharing an accessor) share its GPU buffer.
    std::unordered_map<std::string, std::weak_ptr<gl::Buffer>> vertexBuffersByContent_;
    std::atomic<std::uint64_t> meshUploads_{ 0 }, meshShares_{ 0 }, vertexBufferShares_{ 0 }, vertexSetMemoHits_{ 0 };
    struct VertexSetMemo { std::vector<Vertex> bytes; std::string key; Mesh::VertexInfo info; };
    std::vector<VertexSetMemo> recentVertexSets_;   // the last few distinct vertex arrays handed to GetOrUploadMesh (guarded by mutex_)
    struct RuntimeEntry { std::shared_ptr<gl::Texture2D> texture; int width = 1; int height = 1; };
    std::map<std::string, RuntimeEntry> runtimeTextures_;
    render::TextureStreamer streamer_;
};

} // namespace ce::scene
