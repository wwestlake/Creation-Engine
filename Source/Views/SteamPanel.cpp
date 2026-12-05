#include "SteamPanel.h"

namespace ce::views
{
namespace
{
juce::var Prop(const juce::var& object, const char* key) { return object.isObject() ? object.getProperty(key, juce::var()) : juce::var(); }
}

SteamPanel::SteamPanel(ServiceProvider provider) : provider_(std::move(provider))
{
    addAndMakeVisible(viewport_);
    viewport_.setViewedComponent(&content_, false);
    viewport_.setScrollBarsShown(true, false);
    const char* names[] = {"Mode", "AppID (production)", "Server AppID (0 = same)", "Game port", "Query port", "Steamworks SDK location",
                           "SteamCMD", "Steam account (upload)", "Build description", "Export profile (blank = default)",
                           "Depots (id,name,client|server per line)", "Web API key", "Steam on this machine"};
    for (int i = 0; i < 13; ++i) Row(labels_[i], names[i]);
    for (auto* component : std::initializer_list<juce::Component*>{&enabled_, &mode_, &appId_, &serverAppId_, &gamePort_, &queryPort_, &sdkPath_,
                                                                  &steamCmd_, &steamUser_, &description_, &exportProfile_, &depots_, &webApiKey_,
                                                                  &issues_, &detection_, &log_, &save_, &refresh_, &storeKey_, &clearKey_, &launch_,
                                                                  &prepare_, &upload_, &cancel_, &keyStatus_})
        content_.addAndMakeVisible(*component);
    mode_.addItem("development", 1);
    mode_.addItem("production", 2);
    for (auto* editor : {&issues_, &detection_, &log_}) { editor->setMultiLine(true); editor->setReadOnly(true); editor->setScrollbarsShown(true); }
    depots_.setMultiLine(true, false);
    depots_.setReturnKeyStartsNewLine(true);
    webApiKey_.setPasswordCharacter(0x2022);
    webApiKey_.setTextToShowWhenEmpty("paste key, then Store key", juce::Colours::grey);
    log_.setFont(juce::FontOptions(juce::Font::getDefaultMonospacedFontName(), 12.0f, juce::Font::plain));
    save_.onClick = [this] { Save(); };
    refresh_.onClick = [this] { Refresh(); };
    storeKey_.onClick = [this] {
        if (auto service = provider_()) {
            std::string error;
            if (service->SetSecret("webApiKey", webApiKey_.getText().toStdString(), error)) webApiKey_.clear();
            else log_.setText(juce::String(error));
            Refresh();
        }
    };
    clearKey_.onClick = [this] { if (auto service = provider_()) { std::string error; service->ClearSecret("webApiKey", error); Refresh(); } };
    launch_.onClick = [this] { Run("launch"); };
    prepare_.onClick = [this] { Run("prepare"); };
    upload_.onClick = [this] {
        juce::AlertWindow::showOkCancelBox(juce::MessageBoxIconType::QuestionIcon, "Upload to Steam",
            "Build the production package and upload it with SteamCMD? The build is uploaded only; it is not set live.", "Upload", "Cancel", this,
            juce::ModalCallbackFunction::create([this](int result) { if (result == 1) Run("upload"); }));
    };
    cancel_.onClick = [this] {
        if (auto service = provider_(); service && operation_.isNotEmpty()) { std::string error; service->Cancel(operation_.toStdString(), error); }
    };
    Refresh();
    startTimer(700);
}

SteamPanel::~SteamPanel() { stopTimer(); }

void SteamPanel::Row(juce::Label& label, const char* text)
{
    label.setText(text, juce::dontSendNotification);
    label.setJustificationType(juce::Justification::centredLeft);
    content_.addAndMakeVisible(label);
}

void SteamPanel::Refresh()
{
    const auto service = provider_();
    if (!service) {
        log_.setText("Open a game in the editor to configure Steam for it.");
        return;
    }
    Load(service->Status());
}

void SteamPanel::Load(const juce::var& status)
{
    const auto config = Prop(status, "config");
    enabled_.setToggleState(static_cast<bool>(Prop(Prop(status, "plugin"), "enabled")), juce::dontSendNotification);
    mode_.setSelectedId(Prop(config, "mode").toString() == "production" ? 2 : 1, juce::dontSendNotification);
    appId_.setText(Prop(config, "appId").toString(), false);
    serverAppId_.setText(Prop(config, "serverAppId").toString(), false);
    gamePort_.setText(Prop(config, "gamePort").toString(), false);
    queryPort_.setText(Prop(config, "queryPort").toString(), false);
    sdkPath_.setText(Prop(config, "sdkPath").toString(), false);
    steamCmd_.setText(Prop(config, "steamCmdPath").toString(), false);
    steamUser_.setText(Prop(config, "steamUser").toString(), false);
    description_.setText(Prop(config, "buildDescription").toString(), false);
    exportProfile_.setText(Prop(config, "exportProfile").toString(), false);
    juce::String depots;
    if (const auto* list = Prop(config, "depots").getArray())
        for (const auto& depot : *list)
            depots << Prop(depot, "id").toString() << "," << Prop(depot, "name").toString() << "," << Prop(depot, "target").toString() << "\n";
    depots_.setText(depots, false);
    keyStatus_.setText(static_cast<bool>(Prop(Prop(status, "secrets"), "webApiKey")) ? "Web API key stored (outside the project)" : "No Web API key stored (not needed in development)",
                       juce::dontSendNotification);
    const auto detection = Prop(status, "detection");
    juce::String text;
    text << "Steam client: " << (static_cast<bool>(Prop(detection, "clientInstalled")) ? "installed" : "NOT installed")
         << ", " << (static_cast<bool>(Prop(detection, "clientRunning")) ? "running" : "not running")
         << ", " << (static_cast<bool>(Prop(detection, "userSignedIn")) ? "user signed in" : "no user signed in") << "\n";
    text << "SDK library: " << (Prop(detection, "sdkDll").toString().isNotEmpty() ? Prop(detection, "sdkDll").toString() : Prop(detection, "sdkProblem").toString()) << "\n";
    text << "Identity: " << (static_cast<bool>(Prop(config, "enabled")) ? "reported when you Launch" : "plugin not enabled");
    detection_.setText(text, false);
    juce::String issues;
    for (const char* action : {"launch", "build", "upload"}) {
        issues << action << ":\n";
        const auto list = Prop(Prop(status, "issues"), action);
        if (const auto* items = list.getArray())
            for (const auto& issue : *items)
                issues << "  [" << Prop(issue, "severity").toString() << "] " << Prop(issue, "message").toString() << "\n";
    }
    issues_.setText(issues, false);
    if (Prop(status, "error").toString().isNotEmpty()) log_.setText(Prop(status, "error").toString());
}

juce::var SteamPanel::Collect() const
{
    auto object = new juce::DynamicObject();
    object->setProperty("mode", mode_.getSelectedId() == 2 ? "production" : "development");
    object->setProperty("appId", appId_.getText().getIntValue());
    object->setProperty("serverAppId", serverAppId_.getText().getIntValue());
    object->setProperty("gamePort", gamePort_.getText().getIntValue());
    object->setProperty("queryPort", queryPort_.getText().getIntValue());
    object->setProperty("sdkPath", sdkPath_.getText());
    object->setProperty("steamCmdPath", steamCmd_.getText());
    object->setProperty("steamUser", steamUser_.getText());
    object->setProperty("buildDescription", description_.getText());
    object->setProperty("exportProfile", exportProfile_.getText());
    juce::Array<juce::var> depots;
    for (const auto& line : juce::StringArray::fromLines(depots_.getText())) {
        if (line.trim().isEmpty()) continue;
        const auto parts = juce::StringArray::fromTokens(line, ",", "");
        auto depot = new juce::DynamicObject();
        depot->setProperty("id", parts[0].trim());
        depot->setProperty("name", parts[1].trim());
        depot->setProperty("target", parts[2].trim().isEmpty() ? "client" : parts[2].trim());
        depots.add(juce::var(depot));
    }
    object->setProperty("depots", depots);
    return juce::var(object);
}

void SteamPanel::Save()
{
    const auto service = provider_();
    if (!service) return;
    std::string error;
    juce::var result;
    // The toggle installs or removes nothing by itself; Enable writes the plugin files and the flag together.
    if (!service->EnablePlugin(enabled_.getToggleState(), mode_.getSelectedId() == 2 ? "production" : "development", result, error)
        || !service->SetConfig(Collect(), result, error)) {
        log_.setText("Could not save: " + juce::String(error));
        return;
    }
    log_.setText("Saved.");
    Refresh();
}

void SteamPanel::Run(const juce::String& kind)
{
    const auto service = provider_();
    if (!service) return;
    Save();
    auto arguments = new juce::DynamicObject();
    juce::var operation;
    std::string error;
    if (!service->Start(kind.toStdString(), juce::var(arguments), operation, error)) {
        log_.setText(juce::String(error));
        return;
    }
    operation_ = Prop(operation, "id").toString();
    log_.setText("Started " + kind + "...");
}

void SteamPanel::ShowOperation(const juce::var& operation)
{
    juce::String text;
    text << Prop(operation, "kind").toString() << " " << Prop(operation, "state").toString() << "\n";
    if (const auto* lines = Prop(operation, "log").getArray())
        for (const auto& line : *lines) text << line.toString() << "\n";
    if (Prop(operation, "error").toString().isNotEmpty()) text << "\nERROR: " << Prop(operation, "error").toString() << "\n";
    const auto result = Prop(operation, "result");
    if (result.isObject()) text << "\n" << juce::JSON::toString(result, false) << "\n";
    log_.setText(text, false);
}

void SteamPanel::timerCallback()
{
    if (operation_.isEmpty()) return;
    const auto service = provider_();
    if (!service) return;
    const auto operation = service->Operation(operation_.toStdString());
    ShowOperation(operation);
    const auto state = Prop(operation, "state").toString();
    if (state != "running" && state != "queued") {
        operation_.clear();
        Refresh();
        ShowOperation(operation);
    }
}

void SteamPanel::paint(juce::Graphics& g) { g.fillAll(getLookAndFeel().findColour(juce::ResizableWindow::backgroundColourId)); }

void SteamPanel::resized()
{
    viewport_.setBounds(getLocalBounds());
    const int width = std::max(320, getWidth() - viewport_.getScrollBarThickness() - 4);
    auto area = juce::Rectangle<int>(0, 0, width, 1400).reduced(8, 6);
    const int row = 24, gap = 4;
    const auto line = [&](juce::Label* label, juce::Component& field, int height = 24) {
        if (label != nullptr) { label->setBounds(area.removeFromTop(row)); }
        field.setBounds(area.removeFromTop(height));
        area.removeFromTop(gap);
    };
    enabled_.setBounds(area.removeFromTop(row)); area.removeFromTop(gap);
    line(&labels_[0], mode_);
    line(&labels_[1], appId_);
    line(&labels_[2], serverAppId_);
    {
        auto split = area.removeFromTop(row);
        labels_[3].setBounds(split.removeFromLeft(split.getWidth() / 2));
        labels_[4].setBounds(split);
        auto fields = area.removeFromTop(24);
        gamePort_.setBounds(fields.removeFromLeft(fields.getWidth() / 2 - 2));
        queryPort_.setBounds(fields);
        area.removeFromTop(gap);
    }
    line(&labels_[5], sdkPath_);
    line(&labels_[6], steamCmd_);
    line(&labels_[7], steamUser_);
    line(&labels_[8], description_);
    line(&labels_[9], exportProfile_);
    line(&labels_[10], depots_, 70);
    line(&labels_[11], webApiKey_);
    {
        auto buttons = area.removeFromTop(26);
        storeKey_.setBounds(buttons.removeFromLeft(100));
        buttons.removeFromLeft(6);
        clearKey_.setBounds(buttons.removeFromLeft(100));
        keyStatus_.setBounds(buttons);
        area.removeFromTop(gap + 4);
    }
    line(&labels_[12], detection_, 64);
    issues_.setBounds(area.removeFromTop(120)); area.removeFromTop(gap + 4);
    {
        auto buttons = area.removeFromTop(28);
        const int each = buttons.getWidth() / 5;
        save_.setBounds(buttons.removeFromLeft(each).reduced(2));
        refresh_.setBounds(buttons.removeFromLeft(each).reduced(2));
        launch_.setBounds(buttons.removeFromLeft(each).reduced(2));
        prepare_.setBounds(buttons.removeFromLeft(each).reduced(2));
        upload_.setBounds(buttons.reduced(2));
        area.removeFromTop(gap);
        cancel_.setBounds(area.removeFromTop(24).removeFromLeft(100));
        area.removeFromTop(gap);
    }
    log_.setBounds(area.removeFromTop(220));
    content_.setSize(width, area.getY() + 240);
}
} // namespace ce::views
