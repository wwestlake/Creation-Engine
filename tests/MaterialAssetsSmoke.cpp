// Named material graph assets, without a GL context or the VFS service: the stored document, the loader every runtime shares,
// reference resolution and the diagnostics for what can be wrong. The project round trip (save, close, reopen) is verified by
// the editor command `--verify-material-assets`, which uses a real project.
#include "Material/MaterialAssets.h"

#include <iostream>
#include <map>
#include <memory>

namespace
{
using namespace ce::material;
namespace ns = ce::node_system;
using creation::assets::AssetDescriptor;
using creation::assets::AssetKind;

int failures = 0;
void expect(bool ok, const char* what) { if (!ok) { std::cerr << "FAIL: " << what << '\n'; ++failures; } }
bool Contains(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }
bool AnyProblem(const LoadedMaterial& m, const char* part) { for (const auto& p : m.problems) if (Contains(p, part)) return true; return false; }

// A project in memory: a catalog and the bytes behind each logical path.
struct Project
{
    std::shared_ptr<creation::assets::AssetCatalog> catalog = std::make_shared<creation::assets::AssetCatalog>();
    std::shared_ptr<std::map<juce::String, juce::MemoryBlock>> files = std::make_shared<std::map<juce::String, juce::MemoryBlock>>();

    AssetDescriptor& AddAsset(const char* id, AssetKind kind, const juce::String& path, const juce::MemoryBlock& bytes, bool present = true)
    {
        AssetDescriptor asset;
        asset.id = id;
        asset.versionId = juce::String(id) + "-v1";
        asset.displayName = id;
        asset.kind = kind;
        asset.logicalPath = path;
        catalog->assets.add(asset);
        if (present) (*files)[path] = bytes;
        return catalog->assets.getReference(catalog->assets.size() - 1);
    }
    void AddMaterial(const juce::String& name, const std::string& layers, const juce::Array<creation::assets::AssetDependency>& dependencies = {})
    {
        ns::NodeTypeRegistry registry;
        RegisterMaterialNodes(registry);
        ns::Graph graph("Material", ns::GraphTarget::Material);
        auto* triplanar = ns::AddRegisteredNode(graph, registry, "material.texture.triplanar");
        auto* surface = ns::AddRegisteredNode(graph, registry, "material.surface.output");
        for (const auto& pin : triplanar->Inputs()) if (pin.name == "layers") triplanar->FindPin(pin.id)->defaultValue = layers;
        for (const auto& pin : surface->Inputs())
            if (pin.name == "baseColor") graph.Connect(triplanar->Id(), triplanar->Outputs().front().id, surface->Id(), pin.id);
        AddMaterialDocument(name, EncodeMaterialDocument(name, graph), dependencies);
    }
    void AddMaterialDocument(const juce::String& name, const juce::MemoryBlock& document, const juce::Array<creation::assets::AssetDependency>& dependencies = {})
    {
        AssetDescriptor asset;
        asset.id = "material-" + name;
        asset.versionId = asset.id + "-v1";
        asset.displayName = name;
        asset.kind = AssetKind::material;
        asset.mediaType = mediaType;
        asset.logicalPath = MaterialLogicalPath("Games/lab/", name);
        asset.dependencies = dependencies;
        catalog->assets.add(asset);
        (*files)[asset.logicalPath] = document;
    }
    // The same project seen the way a given host reads it. `entries` is absent for a host that cannot list.
    ce::assets::GameResources View(bool listEntries = true) const
    {
        auto copy = files;
        ce::assets::GameResources resources;
        resources.catalog = catalog;
        resources.read = [copy](const juce::String& key, juce::MemoryBlock& data) {
            const auto found = copy->find(key);
            if (found == copy->end()) return false;
            data = found->second;
            return true;
        };
        if (listEntries)
            resources.entries = [copy] {
                juce::StringArray names;
                for (const auto& [key, value] : *copy) { (void)value; names.add(key); }
                return names;
            };
        return resources;
    }
};

juce::MemoryBlock Bytes(const char* text) { return juce::MemoryBlock(text, std::strlen(text)); }
} // namespace

int main()
{
    // Names and paths.
    expect(IsValidMaterialName("M_Terrain 2") && IsValidMaterialName("a.b-c_d"), "ordinary names are valid");
    expect(!IsValidMaterialName("") && !IsValidMaterialName(" lead") && !IsValidMaterialName("trail ") && !IsValidMaterialName(".hidden")
               && !IsValidMaterialName("a/b") && !IsValidMaterialName("a\\b") && !IsValidMaterialName(juce::String::repeatedString("x", 65)),
           "empty, padded, dotted, path-like and overlong names are not");
    expect(MaterialLogicalPath("Games/lab/", "M_Rock") == "Games/lab/materials/M_Rock.material", "a material lives under its game's asset root");
    expect(IsAssetReference("asset:abc") && !IsAssetReference("C:/rock.png") && MakeAssetReference("abc") == "asset:abc", "asset references");

    // The stored document round-trips the graph exactly.
    {
        Project p;
        p.AddAsset("rock", AssetKind::texture, "Games/lab/textures/rock.png", Bytes("png-rock"));
        p.AddMaterial("M_Round", "asset:rock-v1");
        ns::NodeTypeRegistry registry;
        RegisterMaterialNodes(registry);
        const auto library = LoadMaterialLibrary(p.View());
        expect(library.materials.size() == 1 && library.materials[0].usable(), "a stored material loads and is usable");
        const auto& loaded = library.materials[0];
        juce::String name;
        std::string text, error;
        std::unique_ptr<ns::Graph> again;
        const auto bytes = EncodeMaterialDocument(loaded.name, *loaded.graph);
        expect(DecodeMaterialDocument(bytes, name, text, again, error) && name == "M_Round", "the document decodes");
        expect(ns::SerializeGraph(*again) == ns::SerializeGraph(*loaded.graph) && text == loaded.graphText, "the graph survives encode and decode exactly");
        expect(loaded.compiled.ok && loaded.compiled.source.layerSets.size() == 1 && loaded.compiled.source.layerSets[0].paths == std::vector<std::string>{"asset:rock-v1"},
               "the layer reference is the asset reference as authored");
        expect(loaded.references.size() == 1 && loaded.references[0].ok() && loaded.references[0].asset->id == "rock", "the reference resolves to the texture asset");
        juce::MemoryBlock image;
        std::string readError;
        expect(ReadTexture(p.View(), loaded.references[0], image, readError) && image.toString() == "png-rock", "the texture asset's bytes are readable");
    }

    // The same project resolves the same way in every environment: the editor lists entries, a package may not.
    {
        Project p;
        p.AddAsset("rock", AssetKind::texture, "Games/lab/textures/rock.png", Bytes("r"));
        p.AddAsset("grass", AssetKind::texture, "Games/lab/textures/grass.png", Bytes("g"));
        juce::Array<creation::assets::AssetDependency> dependencies;
        dependencies.add({"rock", "rock-v1"});
        dependencies.add({"grass", "grass-v1"});
        p.AddMaterial("M_Terrain", "asset:rock-v1;asset:grass-v1;asset:rock", dependencies);
        const auto editor = LoadMaterialLibrary(p.View(true));
        const auto player = LoadMaterialLibrary(p.View(false));
        const auto server = LoadMaterialLibrary(p.View(true));
        expect(editor.materials.size() == 1 && editor.materials[0].usable(), "the editor view loads the material");
        expect(juce::JSON::toString(editor.Describe()) == juce::JSON::toString(player.Describe()) && juce::JSON::toString(editor.Describe()) == juce::JSON::toString(server.Describe()),
               "editor, player and server views report the same");
        const auto sameText = editor.materials[0].graphText == player.materials[0].graphText && editor.materials[0].graphText == server.materials[0].graphText;
        const auto sameGlsl = editor.materials[0].compiled.source.evaluateFunction == player.materials[0].compiled.source.evaluateFunction;
        expect(sameText && sameGlsl, "the same graph and the same compiled shader in each");
        bool sameAssets = editor.materials[0].references.size() == 3 && player.materials[0].references.size() == 3;
        for (std::size_t i = 0; sameAssets && i < 3; ++i) sameAssets = editor.materials[0].references[i].asset->id == player.materials[0].references[i].asset->id;
        expect(sameAssets, "the same texture assets in each, by id or by version id");
        expect(editor.materials[0].asset.dependencies.size() == 2, "the material asset lists its textures as dependencies");
    }

    // Diagnostics: each way a reference or a document can be wrong says what and where.
    {
        Project p;
        p.AddAsset("rock", AssetKind::texture, "Games/lab/textures/rock.png", Bytes("r"));
        p.AddAsset("music", AssetKind::audio, "Games/lab/audio/music.wav", Bytes("w"));
        p.AddAsset("ghost", AssetKind::texture, "Games/lab/textures/ghost.png", Bytes(""), /*present*/ false);
        p.AddMaterial("M_FilePath", "C:/Users/dev/rock.png");
        p.AddMaterial("M_Missing", "asset:nothing");
        p.AddMaterial("M_WrongKind", "asset:music");
        p.AddMaterial("M_NoPayload", "asset:ghost");
        p.AddMaterial("M_Mixed", "asset:rock;D:\\textures\\grass.png");
        p.AddMaterialDocument("M_Corrupt", Bytes("{ not json"));
        p.AddMaterialDocument("M_Foreign", Bytes("{\"format\":\"something-else\"}"));
        p.AddMaterialDocument("M_Future", Bytes("{\"format\":\"creation-engine-material-graph\",\"version\":99,\"name\":\"M_Future\",\"graph\":\"frgraph 1\"}"));
        p.AddMaterialDocument("M_BadGraph", Bytes("{\"format\":\"creation-engine-material-graph\",\"version\":1,\"name\":\"M_BadGraph\",\"graph\":\"this is not a graph\"}"));
        AssetDescriptor other;
        other.id = "other-app-material"; other.displayName = "Other"; other.kind = AssetKind::material; other.mediaType = "application/x-other"; other.logicalPath = "Other/m.bin";
        p.catalog->assets.add(other);
        (*p.files)[other.logicalPath] = Bytes("x");
        p.AddMaterial("M_Good", "asset:rock");

        const auto library = LoadMaterialLibrary(p.View());
        expect(library.materials.size() == 10, "only this engine's material graph assets are read (another app's material asset is left alone)");
        const auto find = [&](const char* name) -> const LoadedMaterial& { return *library.find(name); };
        expect(find("M_Good").usable(), "a good material is usable beside broken ones");
        expect(!find("M_FilePath").usable() && AnyProblem(find("M_FilePath"), "file path") && AnyProblem(find("M_FilePath"), "C:/Users/dev/rock.png"),
               "a file path is refused and quoted");
        expect(AnyProblem(find("M_Missing"), "No asset \"nothing\""), "a missing asset is named");
        expect(AnyProblem(find("M_WrongKind"), "not a texture") && AnyProblem(find("M_WrongKind"), "Audio"), "an asset of another kind says which");
        expect(AnyProblem(find("M_NoPayload"), "missing from the project") && AnyProblem(find("M_NoPayload"), "ghost.png"), "a listed asset with no image says where it should be");
        expect(find("M_Mixed").problems.size() == 1 && find("M_Mixed").references.size() == 2 && find("M_Mixed").references[0].ok(), "one bad layer does not hide the good one");
        expect(!find("M_Corrupt").usable() && AnyProblem(find("M_Corrupt"), "not a material graph"), "a corrupt document is reported");
        expect(AnyProblem(find("M_Foreign"), "unknown format"), "a foreign document is reported");
        expect(AnyProblem(find("M_Future"), "version 99"), "a newer document version is reported");
        expect(AnyProblem(find("M_BadGraph"), "could not be read"), "an unreadable graph is reported");
        expect(library.usableCount() == 1 && library.problemCount() >= 8, "counts");
        const auto description = juce::JSON::toString(library.Describe());
        expect(description.contains("\"usable\": 1") && description.contains("Material \\\"M_Missing\\\": No asset"), "the description names the material and the problem");
        expect(!ResolveTextureReference(p.View(), "").ok() && ResolveTextureReference(p.View(), "").problem.find("empty") != std::string::npos, "an empty slot is reported");
        expect(!ResolveTextureReference(p.View(), "asset:").ok(), "an empty id is reported");

        juce::MemoryBlock image;
        std::string error;
        expect(!ReadTexture(p.View(), find("M_Missing").references[0], image, error) && !error.empty(), "reading an unresolved texture fails with the reason");
    }

    // Suite catalog ids already carry "asset:": such an id is its own reference, never prefixed twice (Step 9).
    {
        Project p;
        p.AddAsset("asset:9f3c", AssetKind::texture, "Games/lab/textures/wall.png", Bytes("w"));
        p.catalog->assets.getReference(0).versionId = "asset:9f3c@1";
        p.AddAsset("bare", AssetKind::texture, "Games/lab/textures/bare.png", Bytes("b"));
        expect(MakeAssetReference("asset:9f3c") == "asset:9f3c" && MakeAssetReference("asset:9f3c@1") == "asset:9f3c@1"
                   && MakeAssetReference("bare") == "asset:bare", "a prefixed id is not prefixed again");
        const auto byId = ResolveTextureReference(p.View(), "asset:9f3c");
        const auto byVersion = ResolveTextureReference(p.View(), "asset:9f3c@1");
        const auto bare = ResolveTextureReference(p.View(), "asset:bare");
        expect(byId.ok() && byId.asset && byId.asset->id == "asset:9f3c", "a prefixed id resolves as its own reference");
        expect(byVersion.ok() && byVersion.asset && byVersion.asset->versionId == "asset:9f3c@1", "a prefixed version id resolves");
        expect(bare.ok() && bare.asset && bare.asset->id == "bare", "an unprefixed id still resolves after one prefix");
        const auto doubled = ResolveTextureReference(p.View(), "asset:asset:9f3c");
        expect(!doubled.ok() && doubled.problem.find("repeats the asset: prefix") != std::string::npos
                   && doubled.problem.find("(asset:9f3c)") != std::string::npos, "a doubled prefix is refused and the fix is named");
        expect(ce::assets::FindReferencedAsset(p.catalog.get(), "asset:asset:9f3c") == nullptr
                   && ce::assets::FindReferencedAsset(p.catalog.get(), "asset:9f3c") != nullptr, "one lookup rule for every asset kind");
    }

    // Incremental loading: an unchanged project compiles nothing again; a new material compiles only itself.
    {
        Project p;
        p.AddAsset("rock", AssetKind::texture, "Games/lab/textures/rock.png", Bytes("r"));
        p.AddMaterial("M_A", "asset:rock");
        p.AddMaterial("M_B", "asset:rock;asset:rock");
        MaterialLoadCache cache;
        const auto before = MaterialGraphCompileCount();
        const auto first = LoadMaterialLibrary(p.View(), &cache);
        expect(first.materials.size() == 2 && MaterialGraphCompileCount() - before == 2 && cache.compiles == 2, "the first load compiles both graphs");
        const auto second = LoadMaterialLibrary(p.View(), &cache);
        expect(MaterialGraphCompileCount() - before == 2 && cache.revisionHits == 2, "an unchanged project compiles no graph again and reads no document");
        expect(second.materials.size() == 2 && second.materials[0].usable() && second.materials[0].compiled.source.evaluateFunction == first.materials[0].compiled.source.evaluateFunction,
               "the cached result is the same compiled shader");
        p.AddMaterial("M_C", "asset:rock");
        const auto third = LoadMaterialLibrary(p.View(), &cache);
        expect(third.materials.size() == 3 && MaterialGraphCompileCount() - before == 3, "adding one material compiles only that material");
    }

    // Normal-map convention: the texture asset's tag decides the correction, it survives the shared loader, and a retag recompiles
    // the material even though the graph document did not change.
    {
        Project p;
        auto& normal = p.AddAsset("nrm", AssetKind::texture, "Games/lab/nrm.png", Bytes("png"));
        normal.tags.add("normal:directx");
        ns::NodeTypeRegistry registry;
        RegisterMaterialNodes(registry);
        ns::Graph graph("Material", ns::GraphTarget::Material);
        auto* sample = ns::AddRegisteredNode(graph, registry, "material.texture.sample2d");
        auto* mapNode = ns::AddRegisteredNode(graph, registry, "material.normalmap");
        auto* surface = ns::AddRegisteredNode(graph, registry, "material.surface.output");
        for (const auto& pin : sample->Inputs()) if (pin.name == "texture") sample->FindPin(pin.id)->defaultValue = std::string("asset:nrm");
        for (const auto& pin : mapNode->Inputs()) if (pin.name == "value") graph.Connect(sample->Id(), sample->Outputs().front().id, mapNode->Id(), pin.id);
        for (const auto& pin : surface->Inputs()) if (pin.name == "normal") graph.Connect(mapNode->Id(), mapNode->Outputs().front().id, surface->Id(), pin.id);
        p.AddMaterialDocument("M_Normal", EncodeMaterialDocument("M_Normal", graph));
        MaterialLoadCache cache;
        const auto directx = LoadMaterialLibrary(p.View(), &cache);
        expect(directx.materials.size() == 1 && directx.materials[0].usable()
                   && Contains(directx.materials[0].compiled.source.evaluateFunction + directx.materials[0].compiled.source.declarations, "vUV, 1.0f, -1.0f)"),
               "a normal:directx texture is corrected automatically by the shared loader");
        p.catalog->assets.getReference(0).tags.clear();
        p.catalog->assets.getReference(0).tags.add("normal:opengl");
        const auto opengl = LoadMaterialLibrary(p.View(), &cache);
        expect(opengl.materials.size() == 1 && Contains(opengl.materials[0].compiled.source.evaluateFunction + opengl.materials[0].compiled.source.declarations, "vUV, 1.0f, 1.0f)"),
               "retagging the texture recompiles the material without editing its document");
    }

    // An empty project and an absent view are fine.
    expect(LoadMaterialLibrary({}).materials.empty() && LoadMaterialLibrary(Project{}.View()).materials.empty(), "no materials is not an error");

    if (failures == 0) std::cout << "Material graph assets: documents, shared loader, references and diagnostics verified.\n";
    return failures == 0 ? 0 : 1;
}
