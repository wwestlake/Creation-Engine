#pragma once

#include <functional>
#include <JuceHeader.h>

#include "Runtime/LoadingScreenSettings.h"

namespace ce::runtime
{
// The Engine's loading screen: full-window artwork drawn with its aspect ratio kept (never stretched), a logo or
// wordmark, a status line, and a progress bar with a percentage. Everything about it comes from LoadingScreenSettings
// (the game's configuration); the Engine supplies only the look. It is a plain component: put it over whatever is
// loading, drive it with setStatus / setProgress, and call present() before a long synchronous step so the new state
// is on screen even though the message loop is busy.
class LoadingScreen final : public juce::Component, private juce::Timer
{
public:
    // Reads an image reference (a game asset reference) into bytes; false when it cannot be read.
    using Resolver = std::function<bool(const juce::String& reference, juce::MemoryBlock& data)>;

    LoadingScreen();
    ~LoadingScreen() override;

    // Applies the configuration and loads its images through the resolver. Safe to call again.
    void configure(const LoadingScreenSettings& settings, const Resolver& resolver);
    const LoadingScreenSettings& settings() const noexcept { return settings_; }

    void setStatus(const juce::String& text);
    // 0..1 for measurable progress; a negative value shows an animated indeterminate bar with no percentage.
    void setProgress(float fraction);
    float progress() const noexcept { return target_; }
    juce::String status() const { return status_; }

    // Paints now, bypassing the message loop (for steps that block the message thread).
    void present();

    // For tests and diagnostics: what was drawn from the configuration.
    bool hasBackground() const noexcept { return background_.isValid(); }
    bool hasLogo() const noexcept { return logo_.isValid(); }
    // The on-screen rectangle the artwork occupies for a window of this size (the aspect ratio of the image is kept).
    static juce::Rectangle<float> FitRectangle(juce::Rectangle<float> window, int imageWidth, int imageHeight, bool cover);

    void paint(juce::Graphics&) override;

private:
    void timerCallback() override;
    static juce::Image Decode(const Resolver& resolver, const juce::String& reference, juce::String& problem);

    LoadingScreenSettings settings_;
    juce::Image background_, logo_;
    juce::String status_ = "Loading...";
    float target_ = 0.0f, shown_ = 0.0f;
    double phase_ = 0.0;
};
} // namespace ce::runtime
