#pragma once

#include "Assets/GameResources.h"
#include "Project/EngineGameDocument.h"
#include <map>
#include <memory>
#include <vector>

// Layered content (docs/CONTENT_LAYERS.md): a base game plus any number of override and patch layers (DLC, mods, patches, local
// tweaks) that combine at load time without changing a base file. A layer is a folder holding `layer.json` and `files/<logical
// path>`; each file replaces or adds the base resource at that logical path. The load order names the enabled layers, lowest
// priority first, so the last layer that provides a path wins. Every path two or more enabled layers provide is reported as a
// conflict, with its winner, and nothing is chosen silently: a load order that names an unknown layer, a layer whose
// requirement is not loaded before it, or an invalid layer refuses the whole stack.
namespace ce::content
{
inline constexpr const char* layerManifestName="layer.json";
inline constexpr const char* loadOrderName="load-order.json";
inline constexpr int layerFormat=1;

// Where one layer's bytes come from: a folder in the project (the editor) or on disk (an installed game).
struct LayerReader {
    juce::String origin;                                                       // "project" or a folder path, for the report
    std::function<bool(juce::MemoryBlock&)> manifest;                          // layer.json
    std::function<juce::StringArray()> files;                                  // logical paths under files/
    std::function<bool(const juce::String& logicalPath,juce::MemoryBlock&)> read;
};

struct LayerInfo {
    juce::String id, name, version, kind, description, origin;
    juce::StringArray requirements;                                            // layer ids that must load before this one
    juce::String digest;                                                       // SHA-256 over the manifest and every file
    std::map<juce::String,juce::String> files;                                 // logical path -> SHA-256
    juce::Array<creation::assets::AssetDescriptor> assets;                     // catalog entries the layer adds or replaces
    juce::StringArray problems;
    std::shared_ptr<const LayerReader> reader;
    juce::String Identity() const { return id+"@"+version+"#"+digest; }
};

struct Conflict { juce::String path, winner; juce::StringArray overridden; };

// One composed stack: the resources the game runs on, and what the author or player is shown about it.
struct Stack {
    assets::GameResources resources;
    std::vector<LayerInfo> available;                                          // every layer found, enabled or not
    juce::StringArray enabled;                                                 // the load order, lowest priority first
    juce::StringArray identities;                                              // id@version#digest of each enabled layer, in order
    std::vector<Conflict> conflicts;
    juce::StringArray overridden;                                              // base paths an enabled layer replaces
    juce::StringArray added;                                                   // paths no base resource has
    juce::StringArray problems;                                                // any problem refuses the stack
    juce::String baseContent, content;                                         // content identity before and after the layers
    juce::String orderSource;                                                  // where the load order came from
    bool ok() const { return problems.isEmpty(); }
    juce::String Error() const { return problems.isEmpty() ? juce::String{} : "Content layers: "+problems.joinIntoString(" "); }
    juce::var Report() const;
    juce::String Summary() const;                                              // one line for logs and the HUD
};

// Reads one layer; problems are recorded on the result, never thrown away.
LayerInfo ReadLayer(const juce::String& folderId,std::shared_ptr<const LayerReader> reader);

// The layers of an authored game: engine/games/<game>/layers/<id>/ in the project, read through the base resources.
juce::String ProjectLayerRoot(const project::GameDocumentInfo& game);
std::vector<LayerInfo> ProjectLayers(const assets::GameResources& base,const project::GameDocumentInfo& game);
// The load order saved in the project (engine/games/<game>/layers/load-order.json). Empty when the game has none.
bool ProjectLoadOrder(const assets::GameResources& base,const project::GameDocumentInfo& game,juce::StringArray& order,
                      juce::String& error);
juce::MemoryBlock EncodeLoadOrder(const juce::StringArray& order);
bool DecodeLoadOrder(const juce::MemoryBlock& bytes,juce::StringArray& order,juce::String& error);

// The layers installed beside a game or in its data directory: every <root>/<id>/layer.json.
std::vector<LayerInfo> FolderLayers(const juce::Array<juce::File>& roots);

// Combines base with the enabled layers in order. `baseContent` is the base content identity (the package content id, or empty).
Stack Compose(const assets::GameResources& base,std::vector<LayerInfo> available,const juce::StringArray& enabled,
              const juce::String& baseContent,const juce::String& orderSource);

// An authored game as the editor, Play in Editor, the editor-launched client and a --project server run it: the project's
// layers in the project's saved load order.
// `layersOption` ("a,b" or "none") replaces the saved order for one run.
Stack ProjectStack(const assets::GameResources& base,const project::GameDocumentInfo& game,const juce::String& layersOption={});
// "a,b" -> {a,b}; "none" -> {}.
juce::StringArray ParseLayersOption(const juce::String& option);

// An installed game: layers from the given folders; the order is `--layers a,b` (or `none`) when given, else the first
// load-order.json found in the folders, else none.
Stack InstalledStack(const assets::GameResources& base,const juce::String& baseContent,const juce::Array<juce::File>& roots,
                     const juce::String& layersOption);
}
