#pragma once

#include <JuceHeader.h>

#include "Physics/PhysicsWorld.h"
#include "Terrain/TerrainEditor.h"
#include "Views/TerrainPanel.h"
#include "engine/world.h"

#include <atomic>
#include <functional>
#include <vector>

namespace ce { class ViewportComponent; }

namespace ce::terrain
{
// Authors the integrated demonstration terrain in the running editor, with the same tool a designer uses (Order 003, Step 13):
// generates a geological terrain from the Terrain panel, sculpts it through the viewport's pointer path (a hill, a valley, a
// flattened spawn pad, painted sand), captures the viewport, saves the terrain asset, bakes it into the editor's scene as one
// entity per chunk, checks the baked scene against independent counts, and writes the scene. Started by the editor command
// `--build-terrain-demo <output folder>` (with DJEHUTI_DEV_TERRAIN_FIXTURE=1). It writes to the folder:
//   Cinder Ridge.terrain          the packed terrain volume (what the project stores as the terrain asset)
//   baked-terrain-scene.xml       the baked chunk entities as a scene fragment
//   demo.json                     where things are (spawn points, hill, valley), bake statistics and the checks
//   NN_*.png                      viewport captures
// and ends the application with 0 when every check passed. The standalone export fixture (`--terrain-demo <folder>`) turns these
// into the game that the Player and the Server run.
inline constexpr const char* demoTerrainName = "Cinder Ridge";
inline constexpr const char* demoMaterialName = "M_DemoTerrain";

class TerrainDemo final : private juce::Timer
{
public:
    struct Context
    {
        TerrainEditor& editor;
        views::TerrainPanel& panel;
        ViewportComponent& viewport;
        physics::PhysicsWorld& physics;
        engine::World& world;
        juce::File output;
        std::function<void(bool ok)> finished;
    };
    explicit TerrainDemo(Context context);
    ~TerrainDemo() override;

private:
    using Step = std::function<bool()>;
    void timerCallback() override;
    void Check(bool ok, const juce::String& what, const juce::String& detail = {});
    bool WaitFrames(int frames);
    bool Capture(const juce::String& name);
    Step Sculpt(const juce::String& label, double x, double z, engine::TerrainBrushOp op, double radius, double strength, int material, int frames);
    void BuildSteps();
    void Finish();

    Context c_;
    std::vector<std::pair<juce::String, Step>> steps_;
    std::size_t step_ = 0;
    int waited_ = 0;
    double stepStarted_ = 0.0;
    bool capturePending_ = false;
    std::atomic<bool> captureDone_{false};
    juce::Array<juce::var> checks_;
    juce::StringArray captures_;
    juce::DynamicObject::Ptr facts_ = new juce::DynamicObject();
    bool allOk_ = true, finishedCalled_ = false;
};
} // namespace ce::terrain
