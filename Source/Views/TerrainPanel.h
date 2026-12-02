#pragma once

#include <JuceHeader.h>

#include <creation/assets/ProjectSession.h>

#include "Terrain/TerrainEditor.h"

namespace ce { class ViewportComponent; }

namespace ce::views
{
// The "Terrain" dock panel: author a terrain (generation settings, brushes with an interactive preview in the viewport), inspect
// it (debug views, chunk bounds, collision geometry, level of detail, performance) and keep it (save and load as a project
// asset). It drives ce::terrain::TerrainEditor, which owns the terrain; this panel owns no terrain state of its own.
//
// Saved terrains are project assets (AssetKind::binary, media type application/x-creation-engine-terrain-volume, under the
// active game's `terrain/` folder), so they live in the project's VFS like everything else; the panel opens no file dialogs. The
// surface material is chosen from the project's material graph assets (Step 11) by name.
class TerrainPanel final : public juce::Component, private juce::Timer
{
public:
    struct Host
    {
        std::function<creation::assets::ProjectSession*()> session;
        std::function<juce::String()> assetRoot;
    };

    TerrainPanel(terrain::TerrainEditor& editor, ViewportComponent& viewport, Host host);
    ~TerrainPanel() override;

    void resized() override;
    void paint(juce::Graphics& g) override;
    void visibilityChanged() override;

    // What the buttons do, callable without a click (automation and tests): the same code paths.
    bool Generate(juce::String& error);
    bool SaveTerrain(const juce::String& name, juce::String& error);
    bool LoadTerrain(const juce::String& name, juce::String& error);
    void SetDebugView(render::TerrainDebugMode mode, bool chunkBounds, bool collision);
    void SetBrushTool(bool active, engine::TerrainBrushOp op, double radius, double strengthPerSecond, int material);
    void RefreshLists();
    [[nodiscard]] juce::String StatsText() const;
    // Sets the Generation fields as typing them in would (automation and the demonstration build).
    struct Generation { int seed = 1, chunksX = 6, chunksY = 2, chunksZ = 6, chunkCells = 16; double spacing = 1.0, baseHeight = 24.0, amplitude = 14.0, frequency = 0.02; int octaves = 4; bool caves = false; };
    void SetGeneration(const Generation& generation);
    engine::TerrainGenerator CurrentGenerator() const;
    terrain::Config CurrentConfig() const;

private:
    struct Row { juce::Label label; juce::Slider slider; };
    void timerCallback() override;
    void Layout();
    void AddSlider(Row& row, const juce::String& name, double minimum, double maximum, double step, double value, const juce::String& suffix = {});
    void ApplyDebug();
    void ApplyBrush();
    void ApplyLod();
    void Report(const juce::String& text, bool error);

    terrain::TerrainEditor& editor_;
    ViewportComponent& viewport_;
    Host host_;

    juce::Viewport scroller_;
    juce::Component content_;
    juce::Label title_ { {}, "Terrain" };
    juce::Label status_;
    juce::TextEditor stats_;

    juce::Label generationHeader_ { {}, "Generation" };
    Row seed_, chunksX_, chunksY_, chunksZ_, spacing_, baseHeight_, amplitude_, frequency_, octaves_;
    juce::Label chunkCellsLabel_ { {}, "Chunk cells" };
    juce::ComboBox chunkCells_;
    juce::ToggleButton caves_ { "Caves" };
    juce::TextButton generate_ { "Generate" };
    juce::TextButton clear_ { "Clear" };

    juce::Label materialHeader_ { {}, "Surface material" };
    juce::ComboBox materials_;
    juce::TextButton applyMaterial_ { "Use material" };

    juce::Label brushHeader_ { {}, "Brush" };
    juce::ToggleButton brushActive_ { "Brush tool (left-drag on the terrain)" };
    juce::ComboBox brushOp_;
    Row brushRadius_, brushStrength_, brushMaterial_;

    juce::Label lodHeader_ { {}, "Level of detail" };
    Row lodDistance_, lodLevels_;
    juce::ToggleButton lodFrozen_ { "Freeze levels" };

    juce::Label debugHeader_ { {}, "Debug view" };
    juce::ComboBox debugView_;
    juce::ToggleButton chunkBounds_ { "Chunk bounds" };
    juce::ToggleButton collisionOverlay_ { "Collision geometry" };

    juce::Label saveHeader_ { {}, "Save and load" };
    juce::TextEditor terrainName_;
    juce::TextButton save_ { "Save" };
    juce::ComboBox savedTerrains_;
    juce::TextButton load_ { "Load" };
    std::vector<juce::String> savedPaths_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TerrainPanel)
};
} // namespace ce::views
