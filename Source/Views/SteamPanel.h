#pragma once

#include <memory>

#include <JuceHeader.h>

#include "Steam/SteamService.h"

namespace ce::views
{
// The Steam integration page: enable the plugin for the open game, choose development or production, set the SDK, SteamCMD and
// depots, see the Steam client and signed-in user, and Launch, Prepare Build or Build and Upload. It drives the same
// steam::Service as the steam.* Developer API commands. Credentials are entered here but stored outside the project.
class SteamPanel final : public juce::Component, private juce::Timer
{
public:
    using ServiceProvider = std::function<std::shared_ptr<steam::Service>()>;
    explicit SteamPanel(ServiceProvider provider);
    ~SteamPanel() override;

    void Refresh();   // reload everything from the project (call when the game changes)
    void resized() override;
    void paint(juce::Graphics&) override;

private:
    void timerCallback() override;
    void Load(const juce::var& status);
    void Save();
    void Run(const juce::String& kind);
    void ShowOperation(const juce::var& operation);
    juce::var Collect() const;
    void Row(juce::Label&, const char* text);

    ServiceProvider provider_;
    juce::ToggleButton enabled_{"Enable Steam for this game"};
    juce::ComboBox mode_;
    juce::TextEditor appId_, serverAppId_, gamePort_, queryPort_, sdkPath_, steamCmd_, steamUser_, description_, exportProfile_, depots_,
        webApiKey_, issues_, detection_, log_;
    juce::Label labels_[13];
    juce::TextButton save_{"Save"}, refresh_{"Refresh"}, storeKey_{"Store key"}, clearKey_{"Clear key"}, launch_{"Launch"},
        prepare_{"Prepare build"}, upload_{"Build and upload"}, cancel_{"Cancel"};
    juce::Label keyStatus_;
    juce::String operation_;
    juce::Viewport viewport_;
    juce::Component content_;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SteamPanel)
};
} // namespace ce::views
