#include "MaterialGraphPanel.h"

#include <algorithm>

#include "node_system/frgraph_serialization.h"

#include "Material/MaterialAssets.h"
#include "Render/ViewportComponent.h"

namespace ce::views
{

namespace
{
node_system::NodeTypeRegistry BuildMaterialRegistry()
{
    node_system::NodeTypeRegistry result;
    material::RegisterMaterialNodes(result);
    return result;
}
}

MaterialGraphPanel::MaterialGraphPanel(ViewportComponent& viewport, Host host)
    : viewport_(viewport),
      host_(std::move(host)),
      registry_(BuildMaterialRegistry()),
      palette_(registry_),
      graphView_(graph_, registry_),
      inspector_(graph_)
{
    title_.setFont(juce::Font(juce::FontOptions(18.0f)).boldened());
    title_.setColour(juce::Label::textColourId, juce::Colours::white);
    addAndMakeVisible(title_);

    hint_.setColour(juce::Label::textColourId, juce::Colour(0xff8ea0b7));
    addAndMakeVisible(hint_);

    materialNameLabel_.setColour(juce::Label::textColourId, juce::Colour(0xff8ea0b7));
    addAndMakeVisible(materialNameLabel_);

    materialName_.setText("M_New", juce::dontSendNotification);
    materialName_.setFont(juce::Font(juce::FontOptions(14.0f)));
    materialName_.setTooltip("Name of the material asset you're editing -- independent of any mesh. "
                              "Compile creates it if it doesn't exist yet, or updates it if it does.");
    addAndMakeVisible(materialName_);

    compileButton_.setButtonText("Compile and Save");
    compileButton_.onClick = [this] { compileAndSave(); };
    compileButton_.setTooltip("Validate the graph and save it as the named material asset in the open project. Its textures must be "
                              "project texture assets.");
    addAndMakeVisible(compileButton_);

    savedMaterials_.setTextWhenNothingSelected("Saved materials");
    savedMaterials_.setTooltip("The material graphs saved in this project.");
    addAndMakeVisible(savedMaterials_);
    openButton_.onClick = [this] { openSelected(); };
    openButton_.setTooltip("Load the selected saved material graph for editing.");
    addAndMakeVisible(openButton_);
    newButton_.onClick = [this] { newGraph(); };
    newButton_.setTooltip("Start a new graph.");
    addAndMakeVisible(newButton_);
    textureAssets_.setTextWhenNothingSelected("Project textures");
    textureAssets_.setTooltip("The texture assets in this project. Pick one, select a texture node, then press Use texture.");
    addAndMakeVisible(textureAssets_);
    useTextureButton_.onClick = [this] { insertTextureReference(); };
    useTextureButton_.setTooltip("Add the chosen texture asset to the selected node: it replaces the texture of a Texture Sample node and "
                                 "is appended as the next layer of a Layer Texture Sample or Triplanar Sample node.");
    addAndMakeVisible(useTextureButton_);

    assignLabel_.setColour(juce::Label::textColourId, juce::Colour(0xff8ea0b7));
    addAndMakeVisible(assignLabel_);

    assignMeshName_.setText("Cube", juce::dontSendNotification);
    assignMeshName_.setFont(juce::Font(juce::FontOptions(14.0f)));
    assignMeshName_.setTooltip("Name of a catalog mesh asset whose material slot should point at the "
                                "material above -- a separate action from compiling it.");
    addAndMakeVisible(assignMeshName_);

    assignButton_.onClick = [this] { assignToMesh(); };
    assignButton_.setTooltip("Repoint this mesh asset's material slot to reference the named material above.");
    addAndMakeVisible(assignButton_);

    status_.setColour(juce::Label::textColourId, juce::Colour(0xff8ea0b7));
    addAndMakeVisible(status_);

    sourceView_.setMultiLine(true);
    sourceView_.setReadOnly(true);
    sourceView_.setFont(juce::Font(juce::FontOptions(juce::Font::getDefaultMonospacedFontName(), 13.0f, juce::Font::plain)));
    sourceView_.setColour(juce::TextEditor::backgroundColourId, juce::Colour(0xff0e1218));
    sourceView_.setColour(juce::TextEditor::textColourId, juce::Colour(0xffd7e3f0));
    sourceView_.setText("Compile to see the generated GLSL and any validation errors here.", juce::dontSendNotification);
    addAndMakeVisible(sourceView_);

    buildDefaultGraph();
    graphView_.GraphReplaced();

    graphView_.onSelectionChanged = [this](node_system::NodeId id) { selectedNode_ = id; inspector_.SetSelectedNode(id); };
    graphView_.onGraphChanged = [this] {
        status_.setText("Graph edited", juce::dontSendNotification);
        graphEdited();
    };
    inspector_.onValueChanged = [this] { graphEdited(); };
    // A node moved by dragging changes no wiring, so the drag's end is checked too.
    graphView_.addMouseListener(this, true);
    history_.Reset(graph_);
    addAndMakeVisible(palette_);
    addAndMakeVisible(graphView_);
    addAndMakeVisible(inspector_);

    status_.setText(juce::String(static_cast<int>(registry_.Types().size())) + " material nodes available", juce::dontSendNotification);
}

void MaterialGraphPanel::graphEdited() { (void)history_.Checkpoint(graph_); }

void MaterialGraphPanel::mouseUp(const juce::MouseEvent&) { graphEdited(); }

void MaterialGraphPanel::graphRestored(const juce::String& what)
{
    graphView_.GraphReplaced();
    selectedNode_ = 0;
    inspector_.SetSelectedNode(0);
    Report(what, 0xff8ea0b7);
}

bool MaterialGraphPanel::UndoGraphEdit()
{
    if (!history_.Undo(graph_)) return false;
    graphRestored("Undo");
    return true;
}

bool MaterialGraphPanel::RedoGraphEdit()
{
    if (!history_.Redo(graph_)) return false;
    graphRestored("Redo");
    return true;
}

juce::var MaterialGraphPanel::DescribeGraph() const
{
    auto* object = new juce::DynamicObject();
    object->setProperty("panel", "material");
    object->setProperty("name", materialName_.getText());
    object->setProperty("graph", juce::String(node_system::SerializeGraph(graph_)));
    object->setProperty("history", history_.Describe());
    return juce::var(object);
}

bool MaterialGraphPanel::ReplaceGraph(const std::string& frgraph, juce::String& error)
{
    std::string message;
    auto replaced = node_system::DeserializeGraph(frgraph, message);
    if (!replaced) { error = juce::String(message); return false; }
    graph_ = std::move(*replaced);
    graph_.SetTarget(node_system::GraphTarget::Material);
    graphRestored("Graph replaced");
    graphEdited();
    return true;
}

void MaterialGraphPanel::Report(const juce::String& text, juce::uint32 colour)
{
    status_.setText(text, juce::dontSendNotification);
    status_.setColour(juce::Label::textColourId, juce::Colour(colour));
}

void MaterialGraphPanel::visibilityChanged()
{
    if (isShowing()) refreshLists();
}

void MaterialGraphPanel::refreshLists()
{
    savedMaterials_.clear(juce::dontSendNotification);
    textureAssets_.clear(juce::dontSendNotification);
    savedMaterialPaths_.clear();
    savedMaterialAssets_.clear();
    textureAssetReferences_.clear();
    auto* session = host_.session ? host_.session() : nullptr;
    if (session == nullptr || !session->isValid()) return;
    int id = 1;
    for (const auto& descriptor : session->getManifest().assetCatalog.query({creation::assets::AssetKind::material})) {
        if (!material::IsMaterialGraphAsset(descriptor)) continue;
        savedMaterials_.addItem(descriptor.displayName, id++);
        savedMaterialPaths_.push_back(descriptor.logicalPath);
        savedMaterialAssets_.push_back(descriptor);
    }
    id = 1;
    for (const auto& descriptor : session->getManifest().assetCatalog.query({creation::assets::AssetKind::texture})) {
        if (!material::IsImageTextureAsset(descriptor)) continue; // a texture set is not an image a slot can sample
        textureAssets_.addItem(descriptor.displayName, id++);
        textureAssetReferences_.push_back(material::MakeAssetReference((descriptor.versionId.isEmpty() ? descriptor.id : descriptor.versionId).toStdString()));
    }
}

void MaterialGraphPanel::newGraph()
{
    graph_ = node_system::Graph("Material", node_system::GraphTarget::Material);
    buildDefaultGraph();
    graphView_.GraphReplaced();
    history_.Reset(graph_);
    selectedNode_ = 0;
    inspector_.SetSelectedNode(0);
    materialName_.setText("M_New", juce::dontSendNotification);
    Report("New graph", 0xff8ea0b7);
}

void MaterialGraphPanel::openSelected()
{
    auto* session = host_.session ? host_.session() : nullptr;
    const int index = savedMaterials_.getSelectedItemIndex();
    if (session == nullptr || !session->isValid() || index < 0 || index >= static_cast<int>(savedMaterialPaths_.size())) {
        Report("Choose a saved material to open", 0xffffb454);
        return;
    }
    juce::MemoryBlock bytes;
    if (!session->readEntry(savedMaterialPaths_[static_cast<std::size_t>(index)], bytes)) {
        Report("Could not read " + savedMaterialPaths_[static_cast<std::size_t>(index)] + " from the project", 0xffff6b6b);
        return;
    }
    juce::String name;
    std::string graphText, error;
    std::unique_ptr<node_system::Graph> loaded;
    if (!material::DecodeMaterialAsset(savedMaterialAssets_[static_cast<std::size_t>(index)], bytes, name, graphText, loaded, error)) {
        Report(juce::String(error), 0xffff6b6b);
        return;
    }
    graph_ = std::move(*loaded);
    graph_.SetTarget(node_system::GraphTarget::Material);
    graphView_.GraphReplaced();
    history_.Reset(graph_);
    selectedNode_ = 0;
    inspector_.SetSelectedNode(0);
    materialName_.setText(name, juce::dontSendNotification);
    Report("Opened \"" + name + "\"", 0xff67e8a5);
}

void MaterialGraphPanel::insertTextureReference()
{
    const int index = textureAssets_.getSelectedItemIndex();
    if (index < 0 || index >= static_cast<int>(textureAssetReferences_.size())) {
        Report("Choose a project texture first", 0xffffb454);
        return;
    }
    auto* node = selectedNode_ != 0 ? graph_.FindNode(selectedNode_) : nullptr;
    if (node == nullptr) {
        Report("Select a texture node in the graph first", 0xffffb454);
        return;
    }
    const auto reference = textureAssetReferences_[static_cast<std::size_t>(index)].toStdString();
    for (const auto& pin : node->Inputs()) {
        if (pin.name != "texture" && pin.name != "layers") continue;
        auto* editable = node->FindPin(pin.id);
        if (editable == nullptr) continue;
        auto* current = std::get_if<std::string>(&editable->defaultValue);
        if (pin.name == "texture" || current == nullptr || current->empty()) editable->defaultValue = reference;
        else editable->defaultValue = *current + ";" + reference;
        inspector_.SetSelectedNode(selectedNode_);
        graphView_.repaint();
        Report("Added " + textureAssets_.getText() + " to the selected node", 0xff67e8a5);
        return;
    }
    Report("The selected node has no texture or layers slot", 0xffffb454);
}

void MaterialGraphPanel::buildDefaultGraph()
{
    auto* colorNode = node_system::AddRegisteredNode(graph_, registry_, "material.constant.color");
    auto* outputNode = node_system::AddRegisteredNode(graph_, registry_, "material.surface.output");
    if (colorNode == nullptr || outputNode == nullptr) return;

    colorNode->SetEditorPosition(20.0f, 100.0f);
    outputNode->SetEditorPosition(240.0f, 100.0f);

    // Matches Surface Output's own unconnected-baseColor fallback (see
    // material_nodes.cpp) -- a plain medium gray, not an arbitrary choice.
    // Set on the INPUT pin (the editable literal NodeInspector shows) --
    // the output pin is structural only, see material_nodes.cpp.
    const auto valueInput = std::find_if(colorNode->Inputs().begin(), colorNode->Inputs().end(),
        [](const node_system::Pin& pin) { return pin.name == "value"; });
    if (valueInput != colorNode->Inputs().end())
        if (auto* colorValuePin = colorNode->FindPin(valueInput->id))
            colorValuePin->defaultValue = node_system::Vec3Default{ 0.8f, 0.8f, 0.8f };

    const auto baseColorInput = std::find_if(outputNode->Inputs().begin(), outputNode->Inputs().end(),
        [](const node_system::Pin& pin) { return pin.name == "baseColor"; });
    if (baseColorInput != outputNode->Inputs().end())
        graph_.Connect(colorNode->Id(), colorNode->Outputs().front().id, outputNode->Id(), baseColorInput->id);
}

void MaterialGraphPanel::compileAndSave()
{
    const auto materialNameText = materialName_.getText().trim();
    if (materialNameText.isEmpty()) {
        Report("Name the material before compiling", 0xffffb454);
        return;
    }

    const auto result = material::CompileMaterialGraph(graph_, registry_);
    if (!result.ok) {
        juce::String errorText;
        for (const auto& err : result.errors) errorText += juce::String(err) + "\n";
        sourceView_.setText(errorText.isNotEmpty() ? errorText : juce::String("Compile failed."), juce::dontSendNotification);
        Report("Compile failed", 0xffff6b6b);
        return;
    }

    // Both functions always ship together -- material_host.frag calls
    // EvaluateMaterial and ignores EvaluateWorldPositionOffset sitting
    // unused in its own compiled unit, material_host.vert does the
    // reverse. See MaterialShaderSource's own comments (material_compiler.h).
    const auto generatedSource = juce::String(result.source.declarations) + "\n" + juce::String(result.source.evaluateFunction)
                                + "\n" + juce::String(result.source.vertexFunction);
    sourceView_.setText(generatedSource, juce::dontSendNotification);

    // The graph is saved as a named material asset in the open project and then read back and installed through the loader the
    // Player and the Server use, so what the editor shows is what a packaged game will load.
    auto* session = host_.session ? host_.session() : nullptr;
    const auto assetRoot = host_.assetRoot ? host_.assetRoot() : juce::String();
    if (session == nullptr || !session->isValid() || assetRoot.isEmpty()) {
        Report("Open a project and a game first: materials are saved into the project", 0xffffb454);
        return;
    }
    creation::assets::AssetDescriptor saved;
    juce::String error;
    if (!material::SaveMaterialAsset(*session, assetRoot, materialNameText, graph_, registry_, saved, error)) {
        sourceView_.setText(error, juce::dontSendNotification);
        Report("Not saved: " + error.upToFirstOccurrenceOf("\n", false, false), 0xffff6b6b);
        return;
    }
    viewport_.ResolveMaterialAssets(assets::ProjectResources(*session));
    refreshLists();
    for (int i = 0; i < savedMaterials_.getNumItems(); ++i)
        if (savedMaterials_.getItemText(i) == materialNameText) savedMaterials_.setSelectedItemIndex(i, juce::dontSendNotification);

    juce::String problems;
    if (const auto* diagnostics = viewport_.MaterialDiagnostics().getDynamicObject())
        if (const auto* list = diagnostics->getProperty("problems").getArray())
            for (const auto& problem : *list)
                if (problem.toString().contains("\"" + materialNameText + "\"")) problems += problem.toString() + "\n";
    if (problems.isNotEmpty()) {
        sourceView_.setText(problems, juce::dontSendNotification);
        Report("Saved \"" + materialNameText + "\", but it has problems (see below)", 0xffffb454);
        return;
    }
    Report("Compiled and saved \"" + materialNameText + "\" to the project", 0xff67e8a5);
}

void MaterialGraphPanel::assignToMesh()
{
    const auto materialNameText = materialName_.getText().trim();
    const auto meshNameText = assignMeshName_.getText().trim();
    if (materialNameText.isEmpty() || meshNameText.isEmpty()) {
        status_.setText("Need both a material name and a mesh asset name to assign", juce::dontSendNotification);
        status_.setColour(juce::Label::textColourId, juce::Colour(0xffffb454));
        return;
    }

    if (!viewport_.Catalog().AssignMaterial(meshNameText, materialNameText)) {
        status_.setText("\"" + meshNameText + "\" isn't a known mesh asset", juce::dontSendNotification);
        status_.setColour(juce::Label::textColourId, juce::Colour(0xffff6b6b));
        return;
    }

    status_.setText("\"" + meshNameText + "\" now uses material \"" + materialNameText + "\"", juce::dontSendNotification);
    status_.setColour(juce::Label::textColourId, juce::Colour(0xff67e8a5));
}

void MaterialGraphPanel::resized()
{
    auto area = getLocalBounds().reduced(16, 12);
    auto header = area.removeFromTop(48);
    title_.setBounds(header.removeFromTop(24));
    hint_.setBounds(header.removeFromTop(24));

    auto footer = area.removeFromBottom(180);
    auto footerHeader = footer.removeFromTop(26);
    materialNameLabel_.setBounds(footerHeader.removeFromLeft(90));
    materialName_.setBounds(footerHeader.removeFromLeft(120));
    footerHeader.removeFromLeft(8);
    compileButton_.setBounds(footerHeader.removeFromLeft(120));
    footerHeader.removeFromLeft(16);
    assignLabel_.setBounds(footerHeader.removeFromLeft(90));
    assignMeshName_.setBounds(footerHeader.removeFromLeft(120));
    footerHeader.removeFromLeft(8);
    assignButton_.setBounds(footerHeader.removeFromLeft(80));
    footerHeader.removeFromLeft(8);
    status_.setBounds(footerHeader);
    footer.removeFromTop(4);
    auto footerRow = footer.removeFromTop(26);
    savedMaterials_.setBounds(footerRow.removeFromLeft(190));
    footerRow.removeFromLeft(6);
    openButton_.setBounds(footerRow.removeFromLeft(60));
    footerRow.removeFromLeft(6);
    newButton_.setBounds(footerRow.removeFromLeft(60));
    footerRow.removeFromLeft(24);
    textureAssets_.setBounds(footerRow.removeFromLeft(220));
    footerRow.removeFromLeft(6);
    useTextureButton_.setBounds(footerRow.removeFromLeft(110));
    sourceView_.setBounds(footer.reduced(0, 4));
    area.removeFromBottom(8);

    auto left = area.removeFromLeft(190);
    palette_.setBounds(left);
    area.removeFromLeft(8);
    auto right = area.removeFromRight(220);
    inspector_.setBounds(right);
    area.removeFromRight(8);
    graphView_.setBounds(area);
}

void MaterialGraphPanel::paint(juce::Graphics& g)
{
    g.fillAll(juce::Colour(0xff10141a));
}

} // namespace ce::views
