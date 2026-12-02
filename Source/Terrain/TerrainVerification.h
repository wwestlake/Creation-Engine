#pragma once

#include <JuceHeader.h>

#include "Physics/PhysicsWorld.h"
#include "Terrain/TerrainEditor.h"
#include "Views/TerrainPanel.h"
#include "engine/world.h"

#include <atomic>
#include <functional>
#include <map>
#include <set>
#include <vector>

namespace ce { class ViewportComponent; }

namespace ce::terrain
{
// Drives the running editor through the terrain tool and checks what it does, in the real window with the real GL viewport:
// generates terrain, steps through every debug view and captures the viewport after each, sculpts through the viewport's pointer
// path, and checks the results against independent counts of the world's entities, the field, and the physics world. Started
// by the editor command `--verify-terrain <output folder>` (with DJEHUTI_DEV_TERRAIN_FIXTURE=1); it writes numbered PNG captures
// and report.json to the folder and ends the application with 0 when every check passed.
class TerrainVerification final : private juce::Timer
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
    explicit TerrainVerification(Context context);
    ~TerrainVerification() override;

private:
    using Step = std::function<bool()>;   // true when the step is finished; false to be called again on the next tick
    void timerCallback() override;
    void Check(bool ok, const juce::String& what, const juce::String& detail = {});
    bool WaitFrames(int frames);
    bool Capture(const juce::String& name);
    void Finish();
    void BuildSteps();
    juce::var Recount() const;
    std::size_t Level0Triangles() const;

    Context c_;
    std::vector<std::pair<juce::String, Step>> steps_;
    std::size_t step_ = 0;
    int waited_ = 0;
    double stepStarted_ = 0.0;
    bool capturePending_ = false, captured_ = false;
    std::atomic<bool> captureDone_{false};
    juce::Array<juce::var> checks_;
    juce::StringArray captures_;
    juce::DynamicObject::Ptr facts_ = new juce::DynamicObject();
    bool allOk_ = true, finishedCalled_ = false;
    // State carried between steps.
    double heightBefore_ = 0.0;
    engine::DVec3 aim_{};
    std::map<engine::TerrainChunkCoord, const void*> surfaceBefore_;
    std::map<engine::TerrainChunkCoord, std::size_t> trianglesBefore_;
    std::vector<std::uint8_t> savedBytes_;
};
} // namespace ce::terrain
