#include "Views/TerrainPanel.h"

#include "Terrain/TerrainAsset.h"

#include "Material/MaterialAssets.h"
#include "Render/ViewportComponent.h"

#include <creation/assets/ProjectAssetService.h>

namespace ce::views
{
namespace
{
constexpr int rowHeight = 26;
constexpr int labelWidth = 120;
const juce::Colour headerColour(0xff8ea0b7);

void StyleHeader(juce::Label& label)
{
    label.setFont(juce::Font(juce::FontOptions(15.0f)).boldened());
    label.setColour(juce::Label::textColourId, juce::Colours::white);
}
}

void TerrainPanel::AddSlider(Row& row, const juce::String& name, double minimum, double maximum, double step, double value, const juce::String& suffix)
{
    row.label.setText(name, juce::dontSendNotification);
    row.label.setColour(juce::Label::textColourId, headerColour);
    row.slider.setSliderStyle(juce::Slider::LinearHorizontal);
    row.slider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 64, 20);
    row.slider.setRange(minimum, maximum, step);
    row.slider.setValue(value, juce::dontSendNotification);
    row.slider.setTextValueSuffix(suffix);
    content_.addAndMakeVisible(row.label);
    content_.addAndMakeVisible(row.slider);
}

TerrainPanel::TerrainPanel(terrain::TerrainEditor& editor, ViewportComponent& viewport, Host host)
    : editor_(editor), viewport_(viewport), host_(std::move(host))
{
    title_.setFont(juce::Font(juce::FontOptions(18.0f)).boldened());
    title_.setColour(juce::Label::textColourId, juce::Colours::white);
    addAndMakeVisible(title_);
    status_.setColour(juce::Label::textColourId, headerColour);
    addAndMakeVisible(status_);
    addAndMakeVisible(scroller_);
    scroller_.setViewedComponent(&content_, false);
    scroller_.setScrollBarsShown(true, false);

    for (auto* header : {&generationHeader_, &materialHeader_, &brushHeader_, &lodHeader_, &debugHeader_, &saveHeader_}) {
        StyleHeader(*header);
        content_.addAndMakeVisible(*header);
    }

    AddSlider(seed_, "Seed", 1, 9999, 1, 7);
    AddSlider(chunksX_, "Chunks X", 1, 16, 1, 6);
    AddSlider(chunksY_, "Chunks Y", 1, 4, 1, 2);
    AddSlider(chunksZ_, "Chunks Z", 1, 16, 1, 6);
    AddSlider(spacing_, "Sample spacing", 0.5, 4.0, 0.25, 1.0, " m");
    AddSlider(baseHeight_, "Base height", 4, 100, 1, 22, " m");
    AddSlider(amplitude_, "Amplitude", 0, 60, 1, 14, " m");
    AddSlider(frequency_, "Frequency", 0.005, 0.2, 0.005, 0.02);
    AddSlider(octaves_, "Octaves", 1, 8, 1, 4);
    chunkCellsLabel_.setColour(juce::Label::textColourId, headerColour);
    content_.addAndMakeVisible(chunkCellsLabel_);
    chunkCells_.addItem("16", 1);
    chunkCells_.addItem("32", 2);
    chunkCells_.addItem("64", 3);
    chunkCells_.setSelectedId(2, juce::dontSendNotification);
    content_.addAndMakeVisible(chunkCells_);
    content_.addAndMakeVisible(caves_);
    generate_.onClick = [this] { juce::String error; Generate(error); };
    clear_.onClick = [this] { editor_.Clear(); Report("Terrain cleared", false); };
    content_.addAndMakeVisible(generate_);
    content_.addAndMakeVisible(clear_);

    materials_.setTextWhenNothingSelected("(default material)");
    content_.addAndMakeVisible(materials_);
    applyMaterial_.setTooltip("Use the chosen material graph asset for the terrain surface.");
    applyMaterial_.onClick = [this] {
        const auto index = materials_.getSelectedItemIndex();
        editor_.SetMaterial(index <= 0 ? juce::String() : materials_.getText());
        Report(index <= 0 ? "Using the default material" : "Using material \"" + materials_.getText() + "\"", false);
    };
    content_.addAndMakeVisible(applyMaterial_);

    brushActive_.onClick = [this] { ApplyBrush(); };
    content_.addAndMakeVisible(brushActive_);
    brushOp_.addItem("Raise", 1);
    brushOp_.addItem("Lower", 2);
    brushOp_.addItem("Smooth", 3);
    brushOp_.addItem("Flatten", 4);
    brushOp_.addItem("Paint material", 5);
    brushOp_.setSelectedId(1, juce::dontSendNotification);
    brushOp_.onChange = [this] { ApplyBrush(); };
    content_.addAndMakeVisible(brushOp_);
    AddSlider(brushRadius_, "Radius", 1, 40, 0.5, 6, " m");
    AddSlider(brushStrength_, "Strength", 0.25, 16, 0.25, 6, " /s");
    AddSlider(brushMaterial_, "Paint layer", 0, 7, 1, 1);
    for (auto* row : {&brushRadius_, &brushStrength_, &brushMaterial_}) row->slider.onValueChange = [this] { ApplyBrush(); };

    AddSlider(lodDistance_, "Level 0 reaches", 8, 512, 8, 64, " m");
    AddSlider(lodLevels_, "Levels", 1, 5, 1, 4);
    lodFrozen_.setTooltip("Keep the levels chosen now, so a camera move changes nothing: inspect a boundary.");
    for (auto* row : {&lodDistance_, &lodLevels_}) row->slider.onValueChange = [this] { ApplyLod(); };
    lodFrozen_.onClick = [this] { ApplyLod(); };
    content_.addAndMakeVisible(lodFrozen_);

    debugView_.addItem("Shaded (project material)", 1);
    debugView_.addItem("Wireframe", 2);
    debugView_.addItem("Normals", 3);
    debugView_.addItem("Geological materials", 4);
    debugView_.addItem("Chunks", 5);
    debugView_.addItem("Level of detail", 6);
    debugView_.addItem("Collision", 7);
    debugView_.setSelectedId(1, juce::dontSendNotification);
    debugView_.onChange = [this] { ApplyDebug(); };
    content_.addAndMakeVisible(debugView_);
    chunkBounds_.onClick = [this] { ApplyDebug(); };
    collisionOverlay_.onClick = [this] { ApplyDebug(); };
    content_.addAndMakeVisible(chunkBounds_);
    content_.addAndMakeVisible(collisionOverlay_);

    terrainName_.setText("Terrain", juce::dontSendNotification);
    content_.addAndMakeVisible(terrainName_);
    save_.onClick = [this] {
        juce::String error;
        if (SaveTerrain(terrainName_.getText().trim(), error)) Report("Saved \"" + terrainName_.getText().trim() + "\" to the project", false);
        else Report(error, true);
    };
    load_.onClick = [this] {
        const auto index = savedTerrains_.getSelectedItemIndex();
        juce::String error;
        if (index < 0) { Report("Choose a saved terrain to load", true); return; }
        if (LoadTerrain(savedTerrains_.getText(), error)) Report("Loaded \"" + savedTerrains_.getText() + "\"", false);
        else Report(error, true);
    };
    savedTerrains_.setTextWhenNothingSelected("Saved terrains");
    content_.addAndMakeVisible(save_);
    content_.addAndMakeVisible(savedTerrains_);
    content_.addAndMakeVisible(load_);

    stats_.setMultiLine(true);
    stats_.setReadOnly(true);
    stats_.setFont(juce::Font(juce::FontOptions(juce::Font::getDefaultMonospacedFontName(), 12.0f, juce::Font::plain)));
    stats_.setColour(juce::TextEditor::backgroundColourId, juce::Colour(0xff0e1218));
    stats_.setColour(juce::TextEditor::textColourId, juce::Colour(0xffd7e3f0));
    content_.addAndMakeVisible(stats_);

    editor_.SetViewer([this] {
        const auto p = viewport_.CameraPosition();
        return engine::DVec3{p.x, p.y, p.z};
    });
    viewport_.onToolPointer = [this](const juce::Vector3D<float>& o, const juce::Vector3D<float>& d, bool down) {
        return editor_.Pointer({o.x, o.y, o.z}, {d.x, d.y, d.z}, down);
    };
    viewport_.onToolHover = [this](const juce::Vector3D<float>& o, const juce::Vector3D<float>& d) {
        editor_.Hover({o.x, o.y, o.z}, {d.x, d.y, d.z});
    };
    RefreshLists();
    Report("No terrain yet: press Generate", false);
    startTimerHz(4);
}

TerrainPanel::~TerrainPanel()
{
    stopTimer();
    viewport_.onToolPointer = nullptr;
    viewport_.onToolHover = nullptr;
}

void TerrainPanel::Report(const juce::String& text, bool error)
{
    status_.setText(text, juce::dontSendNotification);
    status_.setColour(juce::Label::textColourId, error ? juce::Colour(0xffff6b6b) : juce::Colour(0xff67e8a5));
}

void TerrainPanel::visibilityChanged()
{
    if (isShowing()) RefreshLists();
}

void TerrainPanel::RefreshLists()
{
    materials_.clear(juce::dontSendNotification);
    savedTerrains_.clear(juce::dontSendNotification);
    savedPaths_.clear();
    materials_.addItem("(default material)", 1);
    auto* session = host_.session ? host_.session() : nullptr;
    if (session == nullptr || !session->isValid()) { materials_.setSelectedId(1, juce::dontSendNotification); return; }
    int id = 2;
    for (const auto& descriptor : session->getManifest().assetCatalog.query({creation::assets::AssetKind::material}))
        if (descriptor.mediaType == material::mediaType) {
            materials_.addItem(descriptor.displayName, id++);
            if (descriptor.displayName == editor_.Material()) materials_.setSelectedId(id - 1, juce::dontSendNotification);
        }
    if (materials_.getSelectedId() == 0) materials_.setSelectedId(1, juce::dontSendNotification);
    id = 1;
    for (const auto& descriptor : session->getManifest().assetCatalog.query({creation::assets::AssetKind::binary}))
        if (descriptor.mediaType == terrain::mediaType) {
            savedTerrains_.addItem(descriptor.displayName, id++);
            savedPaths_.push_back(descriptor.logicalPath);
        }
}

void TerrainPanel::SetGeneration(const Generation& g)
{
    const auto set = [](Row& row, double value) { row.slider.setValue(value, juce::dontSendNotification); };
    set(seed_, g.seed); set(chunksX_, g.chunksX); set(chunksY_, g.chunksY); set(chunksZ_, g.chunksZ); set(spacing_, g.spacing);
    set(baseHeight_, g.baseHeight); set(amplitude_, g.amplitude); set(frequency_, g.frequency); set(octaves_, g.octaves);
    caves_.setToggleState(g.caves, juce::dontSendNotification);
    for (int i = 1; i <= chunkCells_.getNumItems(); ++i)
        if (chunkCells_.getItemText(i - 1).getIntValue() == g.chunkCells) chunkCells_.setSelectedId(chunkCells_.getItemId(i - 1), juce::dontSendNotification);
}

engine::TerrainGenerator TerrainPanel::CurrentGenerator() const
{
    engine::TerrainGenerator g;
    g.seed = static_cast<std::uint32_t>(seed_.slider.getValue());
    g.baseHeight = baseHeight_.slider.getValue();
    g.amplitude = amplitude_.slider.getValue();
    g.frequency = frequency_.slider.getValue();
    g.octaves = static_cast<int>(octaves_.slider.getValue());
    g.caves = caves_.getToggleState();
    // Geological layers by height and slope: rock on steep ground, sand low, snow high, grass elsewhere; soil beneath.
    g.rules = {{0, -1e9, 1e9, 38.0, 90.0}, {2, -1e9, g.baseHeight - g.amplitude * 0.35, 0.0, 38.0}, {3, g.baseHeight + g.amplitude * 0.55, 1e9, 0.0, 38.0}, {1, -1e9, 1e9, 0.0, 38.0}};
    g.deepMaterial = 4;
    return g;
}

terrain::Config TerrainPanel::CurrentConfig() const
{
    terrain::Config config;
    config.layout.chunks = {static_cast<int>(chunksX_.slider.getValue()), static_cast<int>(chunksY_.slider.getValue()), static_cast<int>(chunksZ_.slider.getValue())};
    config.layout.chunkCells = chunkCells_.getText().getIntValue();
    config.layout.spacing = static_cast<float>(spacing_.slider.getValue());
    config.generator = CurrentGenerator();
    config.lod = {lodDistance_.slider.getValue(), static_cast<int>(lodLevels_.slider.getValue()), 0.15};
    const auto index = materials_.getSelectedItemIndex();
    config.material = index <= 0 ? juce::String() : materials_.getText();
    return config;
}

bool TerrainPanel::Generate(juce::String& error)
{
    if (!editor_.Create(CurrentConfig(), error)) { Report(error, true); return false; }
    ApplyDebug();
    ApplyBrush();
    ApplyLod();
    Report("Generated: meshing in the background", false);
    return true;
}

void TerrainPanel::ApplyDebug()
{
    static const render::TerrainDebugMode modes[] = {render::TerrainDebugMode::shaded, render::TerrainDebugMode::wireframe, render::TerrainDebugMode::normals,
                                                     render::TerrainDebugMode::materials, render::TerrainDebugMode::chunks, render::TerrainDebugMode::levelOfDetail,
                                                     render::TerrainDebugMode::collision};
    editor_.SetDebug(modes[std::clamp(debugView_.getSelectedId() - 1, 0, 6)], collisionOverlay_.getToggleState(), chunkBounds_.getToggleState());
}

void TerrainPanel::SetDebugView(render::TerrainDebugMode mode, bool chunkBounds, bool collision)
{
    debugView_.setSelectedId(static_cast<int>(mode) + 1, juce::dontSendNotification);
    chunkBounds_.setToggleState(chunkBounds, juce::dontSendNotification);
    collisionOverlay_.setToggleState(collision, juce::dontSendNotification);
    ApplyDebug();
}

void TerrainPanel::ApplyBrush()
{
    static const engine::TerrainBrushOp ops[] = {engine::TerrainBrushOp::raise, engine::TerrainBrushOp::lower, engine::TerrainBrushOp::smooth,
                                                 engine::TerrainBrushOp::flatten, engine::TerrainBrushOp::paint};
    terrain::Brush brush;
    brush.op = ops[std::clamp(brushOp_.getSelectedId() - 1, 0, 4)];
    brush.radius = brushRadius_.slider.getValue();
    brush.strengthPerSecond = brushStrength_.slider.getValue();
    brush.material = static_cast<std::uint16_t>(brushMaterial_.slider.getValue());
    editor_.SetBrush(brush);
    editor_.SetBrushActive(brushActive_.getToggleState());
}

void TerrainPanel::SetBrushTool(bool active, engine::TerrainBrushOp op, double radius, double strengthPerSecond, int material)
{
    brushActive_.setToggleState(active, juce::dontSendNotification);
    brushOp_.setSelectedId(static_cast<int>(op) + 1, juce::dontSendNotification);
    brushRadius_.slider.setValue(radius, juce::dontSendNotification);
    brushStrength_.slider.setValue(strengthPerSecond, juce::dontSendNotification);
    brushMaterial_.slider.setValue(material, juce::dontSendNotification);
    ApplyBrush();
}

void TerrainPanel::ApplyLod()
{
    editor_.SetLod({lodDistance_.slider.getValue(), static_cast<int>(lodLevels_.slider.getValue()), 0.15}, lodFrozen_.getToggleState());
}

bool TerrainPanel::SaveTerrain(const juce::String& name, juce::String& error)
{
    if (!editor_.HasTerrain()) { error = "There is no terrain to save."; return false; }
    if (!material::IsValidMaterialName(name)) { error = "\"" + name + "\" is not a valid name. Use 1 to 64 letters, digits, spaces, '-', '_' or '.'."; return false; }
    auto* session = host_.session ? host_.session() : nullptr;
    const auto root = host_.assetRoot ? host_.assetRoot() : juce::String();
    if (session == nullptr || !session->isValid() || root.isEmpty()) { error = "Open a project and a game first: terrain is saved into the project."; return false; }
    const auto packed = terrain::Pack(editor_.Serialize());
    creation::assets::ProjectAssetService::ImportOptions options;
    options.kind = creation::assets::AssetKind::binary;
    options.displayName = name;
    options.logicalPath = root + "terrain/" + name + ".terrain";
    options.mediaType = terrain::mediaType;
    options.sourceApp = "Djehuti Engine";
    options.sourceTool = "Terrain Tool";
    options.description = "Djehuti Suite authored terrain volume";
    creation::assets::AssetDescriptor saved;
    if (!creation::assets::ProjectAssetService::saveGeneratedAsset(*session, packed, options, saved, error)) return false;
    if (!session->commit(error)) return false;
    RefreshLists();
    return true;
}

bool TerrainPanel::LoadTerrain(const juce::String& name, juce::String& error)
{
    auto* session = host_.session ? host_.session() : nullptr;
    if (session == nullptr || !session->isValid()) { error = "There is no open project."; return false; }
    juce::String path;
    for (const auto& descriptor : session->getManifest().assetCatalog.query({creation::assets::AssetKind::binary}))
        if (descriptor.mediaType == terrain::mediaType && descriptor.displayName == name) { path = descriptor.logicalPath; break; }
    if (path.isEmpty()) { error = "No saved terrain named \"" + name + "\" in this project."; return false; }
    juce::MemoryBlock packed;
    if (!session->readEntry(path, packed)) { error = "Could not read " + path + " from the project."; return false; }
    std::vector<std::uint8_t> raw;
    std::string message;
    if (!terrain::Unpack(packed, raw, message)) { error = juce::String(message); return false; }
    if (!editor_.Load(raw.data(), raw.size(), error)) return false;
    ApplyDebug();
    ApplyBrush();
    ApplyLod();
    return true;
}

juce::String TerrainPanel::StatsText() const
{
    const auto info = editor_.Inspect();
    const auto number = [](const juce::var& v) { return juce::String::formatted("%lld", static_cast<long long>(static_cast<juce::int64>(v))); };
    if (!static_cast<bool>(info.getProperty("hasTerrain", false))) return "No terrain.";
    const auto layout = info.getProperty("layout", {});
    const auto counts = info.getProperty("counts", {});
    const auto timing = info.getProperty("timing", {});
    juce::String text;
    text << "Terrain " << number(layout["chunksX"]) << " x " << number(layout["chunksY"]) << " x " << number(layout["chunksZ"]) << " chunks of "
         << number(layout["chunkCells"]) << " cells at " << juce::String(static_cast<double>(layout["spacing"]), 2) << " m\n";
    text << "Field: " << number(layout["samples"]) << " samples, " << juce::String(static_cast<double>(static_cast<juce::int64>(layout["fieldBytes"])) / (1024.0 * 1024.0), 1) << " MB\n";
    text << "Chunks: " << number(counts["meshed"]) << " meshed of " << number(counts["chunks"]) << " (" << number(counts["empty"]) << " empty)   per level:";
    if (const auto* levels = counts["chunksPerLevel"].getArray()) for (int i = 0; i < levels->size(); ++i) text << " L" << i << "=" << number((*levels)[i]);
    text << "\n";
    text << "Triangles: surface " << number(counts["surfaceTriangles"]) << "  flanges " << number(counts["flangeTriangles"]) << "  collision "
         << number(counts["collisionTriangles"]) << "  vertices " << number(counts["vertices"]) << "\n";
    text << "Build: last mesh " << juce::String(static_cast<double>(timing["lastMeshMicros"]) / 1000.0, 1) << " ms, mean " << juce::String(static_cast<double>(timing["meanMeshMicros"]) / 1000.0, 1)
         << " ms, max " << juce::String(static_cast<double>(timing["maxMeshMicros"]) / 1000.0, 1) << " ms, last cook " << juce::String(static_cast<double>(timing["lastCookMicros"]) / 1000.0, 1) << " ms\n";
    text << "Queue: " << number(info.getProperty("queuedChunks", 0)) << " waiting, " << number(info.getProperty("pendingBuilds", 0)) << " building, " << number(info.getProperty("builds", 0)) << " built, "
         << number(info.getProperty("failures", 0)) << " failed\n";
    text << "Edits: " << number(info.getProperty("edits", 0)) << " applied, " << number(info.getProperty("rejectedEdits", 0)) << " refused, last edit "
         << juce::String(static_cast<double>(timing["lastEditMicros"]) / 1000.0, 2) << " ms\n";
    const auto draw = viewport_.LastDrawStats();
    text << "Viewport: " << draw.drawCalls << " draw calls (" << draw.instancedDraws << " instanced) for " << draw.objects << " objects, mesh pass " << juce::String(draw.meshPassMicros / 1000.0, 2) << " ms (CPU)\n";
    const auto error = info.getProperty("lastError", {}).toString();
    if (error.isNotEmpty()) text << "Last problem: " << error << "\n";
    return text;
}

void TerrainPanel::timerCallback()
{
    if (!isShowing()) return;
    stats_.setText(StatsText(), juce::dontSendNotification);
}

void TerrainPanel::resized()
{
    auto area = getLocalBounds().reduced(12, 8);
    title_.setBounds(area.removeFromTop(26));
    status_.setBounds(area.removeFromTop(22));
    scroller_.setBounds(area);
    Layout();
}

void TerrainPanel::Layout()
{
    const int width = std::max(scroller_.getWidth() - scroller_.getScrollBarThickness(), 320);
    int y = 0;
    const auto next = [&](int height = rowHeight) { auto r = juce::Rectangle<int>(0, y, width, height); y += height + 4; return r; };
    const auto header = [&](juce::Label& l) { y += 6; l.setBounds(next(24)); };
    const auto slider = [&](Row& row) { auto r = next(); row.label.setBounds(r.removeFromLeft(labelWidth)); row.slider.setBounds(r); };

    header(generationHeader_);
    for (auto* row : {&seed_, &chunksX_, &chunksY_, &chunksZ_, &spacing_, &baseHeight_, &amplitude_, &frequency_, &octaves_}) slider(*row);
    { auto r = next(); chunkCellsLabel_.setBounds(r.removeFromLeft(labelWidth)); chunkCells_.setBounds(r.removeFromLeft(90)); r.removeFromLeft(12); caves_.setBounds(r); }
    { auto r = next(); generate_.setBounds(r.removeFromLeft(120)); r.removeFromLeft(8); clear_.setBounds(r.removeFromLeft(90)); }

    header(materialHeader_);
    { auto r = next(); materials_.setBounds(r.removeFromLeft(width - 130)); r.removeFromLeft(6); applyMaterial_.setBounds(r); }

    header(brushHeader_);
    brushActive_.setBounds(next());
    brushOp_.setBounds(next().removeFromLeft(220));
    for (auto* row : {&brushRadius_, &brushStrength_, &brushMaterial_}) slider(*row);

    header(lodHeader_);
    slider(lodDistance_);
    slider(lodLevels_);
    lodFrozen_.setBounds(next());

    header(debugHeader_);
    debugView_.setBounds(next().removeFromLeft(260));
    { auto r = next(); chunkBounds_.setBounds(r.removeFromLeft(140)); collisionOverlay_.setBounds(r); }

    header(saveHeader_);
    { auto r = next(); terrainName_.setBounds(r.removeFromLeft(width - 100)); r.removeFromLeft(6); save_.setBounds(r); }
    { auto r = next(); savedTerrains_.setBounds(r.removeFromLeft(width - 100)); r.removeFromLeft(6); load_.setBounds(r); }

    y += 8;
    stats_.setBounds(0, y, width, 170);
    y += 174;
    content_.setSize(width, y);
}

void TerrainPanel::paint(juce::Graphics& g) { g.fillAll(juce::Colour(0xff10141a)); }
} // namespace ce::views
