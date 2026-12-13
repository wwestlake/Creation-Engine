#pragma once

#include <JuceHeader.h>
#include <creation/material/material_compiler.h>
#include <creation/material/material_nodes.h>
#include <creation/node_editor_ui/NodeGraphComponent.h>
#include <creation/node_editor_ui/NodeInspector.h>
#include <creation/node_editor_ui/NodePalette.h>

#include <creation/assets/ProjectSession.h>

#include "node_system/graph.h"
#include "node_system/type_registry.h"

#include "Interaction/GraphHistory.h"

namespace ce { class ViewportComponent; }

namespace ce::views
{

// The real "Materials" dock panel (replacing MainComponent's old
// PlaceholderPanel stand-in): a node graph editor over ce::material's real
// compiler, reusing the same shared canvas/palette/inspector triplet
// PodEditorPanel already proved out for FRust behavior graphs. See
// docs/MATERIAL_SYSTEM_PLAN.md and apps/CreationEngine/AGENTS.md's Do It
// Right Rule -- this is the actual editor, not a text-dump compiler demo.
//
// A material is a named, independent asset (AssetCatalog::GetOrCreate
// Material) -- it has no idea what mesh, if any, uses it, the same way
// opening a Material in a content browser never requires an object to be
// selected first. Compile saves onto the NAMED material you're editing;
// assigning that material to a mesh's slot is a deliberately separate
// action (Assign), matching how a real engine keeps "author a material"
// and "put it on this object" as two different operations rather than
// one panel baking a graph's output directly onto whatever asset name
// happens to be typed in. This was a real design mistake in an earlier
// pass (a "Target asset" field that compiled straight onto an embedded
// Material) -- fixed once it was pointed out, not layered around.
//
// A new graph is never blank -- it starts pre-wired with a medium-gray
// Constant Color feeding Material Output's baseColor, the same
// convention Unreal/Blender use (there's always something to look at and
// edit from, never an empty canvas).
//
// Persistence. "Compile and Save" stores the graph as a named material asset in the open project's VFS (ce::material::
// SaveMaterialAsset: node layout, wiring and values in the shared .frgraph form, with the textures it references listed as
// the asset's dependencies), then reads it back through the same loader the Player and the Server use and installs it into
// the viewport's catalog as the named material. "Open" reloads any saved material graph, so a graph survives closing the
// editor. Textures are chosen from the project's own texture assets and referenced as `asset:<id>`; the panel never opens a
// file dialog and a file path in a texture slot is reported, not loaded. See docs/MATERIAL_GRAPH_ASSETS.md.
class MaterialGraphPanel final : public juce::Component, public juce::DragAndDropContainer, public interaction::GraphUndoTarget
{
public:
    // What the panel needs from the editor: the open project (null or invalid when none) and the active game's asset root,
    // under which materials are stored (empty when no game is active).
    struct Host
    {
        std::function<creation::assets::ProjectSession*()> session;
        std::function<juce::String()> assetRoot;
    };

    MaterialGraphPanel(ViewportComponent& viewport, Host host);

    // Re-reads the project's saved materials and texture assets into the pickers.
    void refreshLists();
    void visibilityChanged() override;

    void resized() override;
    void paint(juce::Graphics& g) override;
    void mouseUp(const juce::MouseEvent& event) override;

    // Undo/redo of graph edits (Interaction/GraphHistory): wiring, nodes added, removed or moved, inspector values.
    bool UndoGraphEdit() override;
    bool RedoGraphEdit() override;
    juce::var DescribeGraph() const override;
    bool ReplaceGraph(const std::string& frgraph, juce::String& error) override;

private:
    void graphEdited();
    void graphRestored(const juce::String& what);
    void buildDefaultGraph();
    void compileAndSave();
    void assignToMesh();
    void openSelected();
    void newGraph();
    void insertTextureReference();
    void Report(const juce::String& text, juce::uint32 colour);

    ViewportComponent& viewport_;
    Host host_;
    node_system::NodeId selectedNode_ = 0;
    std::vector<juce::String> savedMaterialPaths_;
    std::vector<creation::assets::AssetDescriptor> savedMaterialAssets_;
    std::vector<juce::String> textureAssetReferences_;
    juce::ComboBox savedMaterials_;
    juce::TextButton openButton_ { "Open" };
    juce::TextButton newButton_ { "New" };
    juce::ComboBox textureAssets_;
    juce::TextButton useTextureButton_ { "Use texture" };
    node_system::NodeTypeRegistry registry_;
    node_system::Graph graph_ { "Material", node_system::GraphTarget::Material };
    interaction::GraphHistory history_;

    juce::Label title_ { {}, "Materials" };
    juce::Label hint_ { {}, "Drag nodes from the palette, wire them to Material Output, then compile." };
    juce::Label materialNameLabel_ { {}, "Material name" };
    juce::TextEditor materialName_;
    juce::TextButton compileButton_ { "Compile" };
    juce::Label assignLabel_ { {}, "Assign to mesh" };
    juce::TextEditor assignMeshName_;
    juce::TextButton assignButton_ { "Assign" };
    juce::Label status_;
    juce::TextEditor sourceView_;
    creation::node_editor_ui::NodePalette palette_;
    creation::node_editor_ui::NodeGraphComponent graphView_;
    creation::node_editor_ui::NodeInspector inspector_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MaterialGraphPanel)
};

} // namespace ce::views
