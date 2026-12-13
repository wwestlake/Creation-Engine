#pragma once

#include <functional>

#include <JuceHeader.h>

namespace ce::views {

// The Profiler window (O-8-b, O-8-c; docs/PROFILER.md): frame time, the cost of each pass of a drawn frame and of each
// stretch of a simulation tick (with every script module's own cost), and the most recent world-changing calls scripts
// made with where they came from (module, hook, entity, node). Refreshed four times a second from `source`, which
// returns { frame: {fps, frameMsAverage, frameMsP99}, render: Profiler::Describe(), tick: ..., trace: ... }.
class ProfilerPanel final : public juce::Component, private juce::Timer {
public:
    explicit ProfilerPanel(std::function<juce::var()> source);
    ~ProfilerPanel() override;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void visibilityChanged() override;

private:
    void timerCallback() override;
    int paintSections(juce::Graphics& g, const juce::var& profile, const juce::String& title, juce::Rectangle<int> area) const;

    std::function<juce::var()> source_;
    juce::var latest_;
    juce::ToggleButton pauseToggle_{ "Pause" };
};

} // namespace ce::views
