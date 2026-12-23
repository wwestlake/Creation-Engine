#pragma once

#include "Assets/GameResources.h"

#include <creation/assets/ProjectAssetService.h>
#include <creation/material/material_compiler.h>
#include <creation/material/material_nodes.h>

#include "node_system/frgraph_serialization.h"
#include "node_system/graph.h"
#include "node_system/type_registry.h"

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ce::material
{
// Named material graphs as project assets.
//
// A material graph is saved as an `AssetKind::material` asset in the project's own VFS container, next to the other assets of
// the game it belongs to, and listed in the project's asset catalog like any other. Nothing about it touches the operating
// system's file system. The same document is read by the editor (from the project), by the Player (from its package) and by
// the Server (from its package or project): all three go through `LoadMaterialLibrary` over an `assets::GameResources` view,
// so one graph and its textures resolve identically everywhere.
//
// Textures are referenced by project asset, not by file path. A reference is the text `asset:<id or version id>` wherever a
// graph names an image: the `layers` property of Layer Texture Sample and Triplanar Sample (a `;`-separated list) and the
// `texture` property of Texture Sample. This is the same `asset:` form the game UI documents use. A material asset lists the
// textures it references as its dependencies, which is what lets an export include them without being told.

inline constexpr const char* mediaType = "application/x-creation-engine-material-graph";
// A material asset whose payload is the bare shared `.frgraph` text, with the asset's display name as its name. This is the form
// Djehuti Texture publishes (Material Graph -> Save as material). Both forms use the one shared MaterialSystem node set, so the
// Engine reads either as a material; it writes only its own form.
inline constexpr const char* nodeGraphMediaType = "application/x-creation-node-graph";
// A texture asset whose payload is a texture-set manifest (Djehuti Texture's Surface Map), not an image. It is registered as
// `AssetKind::texture`, so every image picker and resolver must exclude it explicitly.
inline constexpr const char* textureSetMediaType = "application/x-djehuti-texture-set+json";
using assets::assetReferencePrefix;
// `runtime:<name>`: a texture the running game generates (docs/RUNTIME_TEXTURES.md). It names no asset; until the game makes
// it, it samples as plain white.
inline constexpr const char* runtimeTexturePrefix = "runtime:";

// A material graph asset the Engine can read: `AssetKind::material` in either the Engine form or the shared `.frgraph` form.
[[nodiscard]] bool IsMaterialGraphAsset(const creation::assets::AssetDescriptor& descriptor);
// A texture asset whose payload is an image a texture slot can sample. Texture sets are texture assets but not images.
[[nodiscard]] bool IsImageTextureAsset(const creation::assets::AssetDescriptor& descriptor);

[[nodiscard]] bool IsAssetReference(const std::string& text);
// `asset:<id>`; an id that already starts with "asset:" (every Suite catalog id) is returned unchanged.
[[nodiscard]] std::string MakeAssetReference(const std::string& assetIdOrVersionId);
// 1 to 64 letters, digits, '-', '_' or '.'.
[[nodiscard]] bool IsValidRuntimeTextureName(const std::string& name);
// The name of a `runtime:<name>` reference, or empty when `text` is not one (or the name is not valid).
[[nodiscard]] std::string RuntimeTextureName(const std::string& text);

// 1 to 64 characters: letters, digits, space, '-', '_' and '.', not starting or ending with a space or a dot.
[[nodiscard]] bool IsValidMaterialName(const juce::String& name);
// Where a material's document lives: `<game asset root>materials/<name>.material`.
[[nodiscard]] juce::String MaterialLogicalPath(const juce::String& gameAssetRoot, const juce::String& name);

// The stored document: the name and the graph in the shared `.frgraph` text form.
[[nodiscard]] juce::MemoryBlock EncodeMaterialDocument(const juce::String& name, const node_system::Graph& graph);
[[nodiscard]] bool DecodeMaterialDocument(const juce::MemoryBlock& bytes, juce::String& name, std::string& graphText,
                                          std::unique_ptr<node_system::Graph>& graph, std::string& error);
// Decodes a material asset in either form (see IsMaterialGraphAsset). For the shared `.frgraph` form, `name` is the asset's
// display name. The graph's target is set to Material.
[[nodiscard]] bool DecodeMaterialAsset(const creation::assets::AssetDescriptor& descriptor, const juce::MemoryBlock& bytes, juce::String& name,
                                       std::string& graphText, std::unique_ptr<node_system::Graph>& graph, std::string& error);

// What a texture reference resolved to: the asset, or the reason it did not.
struct ResolvedReference
{
    std::string reference;
    // A copy, not a pointer into the catalog: a library outlives the view of the project it was read through.
    std::optional<creation::assets::AssetDescriptor> asset;
    std::string runtime;   // the name of a `runtime:<name>` texture; then there is no asset
    std::string problem;
    [[nodiscard]] bool ok() const noexcept { return (asset.has_value() || !runtime.empty()) && problem.empty(); }
};

// Resolves `asset:<id or version id>` against the project's catalog, or accepts a valid `runtime:<name>`. It must name an image asset (`AssetKind::texture`, not a
// texture set) whose payload exists. A bare file path, a missing asset, an asset of another kind or one whose payload is missing each yield a
// problem that says which and what to do.
[[nodiscard]] ResolvedReference ResolveTextureReference(const assets::GameResources& resources, const std::string& reference);

// Compile options that give a material graph the project's declared normal-map conventions: a Normal Map node whose Texture Sample
// reads an asset tagged `normal:directx` is corrected automatically (docs/NORMAL_MAP_CONVENTION.md). The tags travel with the asset
// through import, project save and export, so the editor, Player and Server compile the same way.
[[nodiscard]] MaterialCompileOptions CompileOptionsFor(const creation::assets::AssetCatalog* catalog);

// A string that changes whenever any texture's normal-map convention tag does, for cache keys that must not outlive a retag.
[[nodiscard]] std::string NormalConventionSignature(const creation::assets::AssetCatalog* catalog);

// Every texture reference of a compiled graph, in the order the compiler listed them: Texture Sample slots, then layer sets.
[[nodiscard]] std::vector<std::string> TextureReferencesOf(const MaterialCompileResult& compiled);

// Saves the graph as the named material asset and commits the project. The graph must compile and every texture it references
// must resolve; otherwise nothing is written and `error` says why. The asset's dependencies are the referenced textures.
[[nodiscard]] bool SaveMaterialAsset(creation::assets::ProjectSession& session, const juce::String& gameAssetRoot, const juce::String& name,
                                     const node_system::Graph& graph, const node_system::NodeTypeRegistry& registry,
                                     creation::assets::AssetDescriptor& saved, juce::String& error);

// One material read from the project.
struct LoadedMaterial
{
    juce::String name;
    creation::assets::AssetDescriptor asset;
    std::string graphText;
    std::shared_ptr<node_system::Graph> graph;   // shared: a MaterialLoadCache hands the same decoded graph to every library built from it
    MaterialCompileResult compiled;
    std::vector<ResolvedReference> references;
    std::vector<std::string> problems;     // everything wrong with this material, each a complete sentence
    [[nodiscard]] bool usable() const noexcept { return graph != nullptr && compiled.ok && problems.empty(); }
};

struct MaterialLibrary
{
    std::vector<LoadedMaterial> materials;
    std::vector<std::string> problems;     // problems with the library as a whole, e.g. an unreadable document
    [[nodiscard]] const LoadedMaterial* find(const juce::String& name) const noexcept;
    [[nodiscard]] std::size_t usableCount() const noexcept;
    [[nodiscard]] std::size_t problemCount() const noexcept;
    // {"materials", "usable", "failed", "problems": ["Material \"x\": ...", ...]} for diagnostics and logs.
    [[nodiscard]] juce::var Describe() const;
};

// Reads every material graph asset the resources list, compiles each and resolves its texture references. Nothing is
// uploaded and no GL context is needed, so a headless server runs the same code as the editor. A material with a problem is
// still returned, with the problems listed, so a host can report them and use the rest.
// Decoded and compiled materials kept between loads so an unchanged material is neither read, decoded nor compiled again.
// Level 1 is keyed by the asset's version and revision (no read at all); level 2 by a hash of the document, so a re-saved
// document with the same graph reuses its compile. Texture references are always resolved afresh (they depend on the catalog).
struct MaterialLoadCache
{
    struct Decoded
    {
        juce::String storedName;
        std::string graphText;
        std::shared_ptr<node_system::Graph> graph;
        MaterialCompileResult compiled;
        std::string decodeProblem;   // set when the document could not be decoded; graph is then null
    };
    std::map<std::string, std::shared_ptr<const Decoded>> byRevision;
    std::map<std::string, std::shared_ptr<const Decoded>> byContent;
    std::size_t revisionHits = 0, contentHits = 0, compiles = 0;
};
// Graphs compiled by LoadMaterialLibrary since the process started (for diagnostics and regression tests).
[[nodiscard]] std::size_t MaterialGraphCompileCount() noexcept;
// With a cache, only materials whose version, revision or document changed are decoded and compiled.
[[nodiscard]] MaterialLibrary LoadMaterialLibrary(const assets::GameResources& resources, MaterialLoadCache* cache = nullptr);

// The bytes of a resolved texture asset.
[[nodiscard]] bool ReadTexture(const assets::GameResources& resources, const ResolvedReference& reference, juce::MemoryBlock& bytes,
                               std::string& error);

// What to upload for a resolved texture asset: its compressed form (docs/ASSET_PIPELINE.md) when the project or package has one
// made from this revision of the image, else the image itself. `compressed` names the compressed asset that was read, or is
// empty. A compressed form that cannot be read or is stale falls back to the image, never to nothing.
[[nodiscard]] bool ReadTextureForGpu(const assets::GameResources& resources, const ResolvedReference& reference, juce::MemoryBlock& bytes,
                                     std::string& error, std::optional<creation::assets::AssetDescriptor>* compressed = nullptr);
} // namespace ce::material
