#include "Views/ProfilerPanel.h"

namespace ce::views {

namespace {
const juce::Colour kText(0xffd8d8d8), kDim(0xff8a8a8a), kBar(0xff3d7bd9), kBarHot(0xffd9653d), kRule(0xff3a3a3a);
juce::String Ms(double value) { return juce::String(value, value < 10.0 ? 3 : 1) + " ms"; }
}

ProfilerPanel::ProfilerPanel(std::function<juce::var()> source) : source_(std::move(source))
{
    pauseToggle_.setColour(juce::ToggleButton::textColourId, kText);
    addAndMakeVisible(pauseToggle_);
}

ProfilerPanel::~ProfilerPanel() { stopTimer(); }

void ProfilerPanel::visibilityChanged()
{
    // Only sample while the panel is on screen: a hidden profiler costs nothing.
    if (isShowing()) { timerCallback(); startTimerHz(4); }
    else stopTimer();
}

void ProfilerPanel::timerCallback()
{
    if (!isShowing()) { stopTimer(); return; }
    if (pauseToggle_.getToggleState() || !source_) return;
    latest_ = source_();
    repaint();
}

void ProfilerPanel::resized()
{
    pauseToggle_.setBounds(getLocalBounds().removeFromTop(24).removeFromRight(90).reduced(2));
}

int ProfilerPanel::paintSections(juce::Graphics& g, const juce::var& profile, const juce::String& title, juce::Rectangle<int> area) const
{
    const int top = area.getY();
    g.setColour(kText);
    g.setFont(juce::FontOptions(14.0f, juce::Font::bold));
    const double unitAverage = static_cast<double>(profile.getProperty("unitMsAverage", 0.0));
    const double unitMax = static_cast<double>(profile.getProperty("unitMsMax", 0.0));
    g.drawText(title + "   " + Ms(unitAverage) + " average, " + Ms(unitMax) + " worst (last "
                   + profile.getProperty("window", 0).toString() + ")", area.removeFromTop(20), juce::Justification::centredLeft);
    g.setFont(juce::FontOptions(13.0f));
    const auto* sections = profile.getProperty("sections", {}).getArray();
    if (sections == nullptr || sections->isEmpty()) {
        g.setColour(kDim);
        g.drawText("Nothing measured yet.", area.removeFromTop(18), juce::Justification::centredLeft);
        return area.getY() - top;
    }
    for (const auto& section : *sections) {
        if (area.getHeight() < 18) break;
        auto row = area.removeFromTop(18);
        const double average = section.getProperty("msAverage", 0.0);
        const double worst = section.getProperty("msMax", 0.0);
        const double share = section.getProperty("share", 0.0);
        auto barArea = row.removeFromRight(juce::jmin(160, row.getWidth() / 3)).reduced(2, 4);
        g.setColour(kRule);
        g.fillRect(barArea);
        g.setColour(share > 0.5 ? kBarHot : kBar);
        g.fillRect(barArea.withWidth(static_cast<int>(barArea.getWidth() * juce::jlimit(0.0, 1.0, share))));
        g.setColour(kDim);
        g.drawText(Ms(average) + " / " + Ms(worst), row.removeFromRight(150), juce::Justification::centredRight);
        g.setColour(kText);
        g.drawText(section.getProperty("name", "").toString(), row.reduced(4, 0), juce::Justification::centredLeft, true);
    }
    return area.getY() - top;
}

void ProfilerPanel::paint(juce::Graphics& g)
{
    g.fillAll(juce::Colour(0xff1e1e1e));
    auto area = getLocalBounds().reduced(8, 4);
    auto header = area.removeFromTop(20);
    g.setColour(kText);
    g.setFont(juce::FontOptions(15.0f, juce::Font::bold));
    const auto frame = latest_.getProperty("frame", {});
    g.drawText("Profiler   " + juce::String(static_cast<double>(frame.getProperty("fps", 0.0)), 1) + " fps, frame "
                   + Ms(frame.getProperty("frameMsAverage", 0.0)) + " (99th percentile " + Ms(frame.getProperty("frameMsP99", 0.0)) + ")",
               header, juce::Justification::centredLeft);
    area.removeFromTop(4);
    const int third = area.getHeight() / 3;
    auto renderArea = area.removeFromTop(third);
    paintSections(g, latest_.getProperty("render", {}), "Drawn frame", renderArea);
    auto tickArea = area.removeFromTop(third);
    const auto tick = latest_.getProperty("tick", {});
    if (tick.isObject()) paintSections(g, tick, "Simulation tick", tickArea);
    else { g.setColour(kDim); g.drawText("Simulation tick: the game is not running.", tickArea.removeFromTop(20), juce::Justification::centredLeft); }

    g.setColour(kText);
    g.setFont(juce::FontOptions(14.0f, juce::Font::bold));
    g.drawText("Recent script effects (newest first)", area.removeFromTop(20), juce::Justification::centredLeft);
    g.setFont(juce::FontOptions(12.5f));
    const auto* effects = latest_.getProperty("trace", {}).getProperty("effects", {}).getArray();
    if (effects == nullptr || effects->isEmpty()) {
        g.setColour(kDim);
        g.drawText("None recorded.", area.removeFromTop(18), juce::Justification::centredLeft);
        return;
    }
    for (const auto& effect : *effects) {
        if (area.getHeight() < 17) break;
        juce::String where = effect.getProperty("module", "").toString() + " " + effect.getProperty("hook", "").toString();
        if (effect.hasProperty("entityName")) where << " on " << effect.getProperty("entityName", "").toString();
        if (const auto* nodes = effect.getProperty("nodes", {}).getArray(); nodes != nullptr && !nodes->isEmpty()) {
            juce::StringArray names;
            for (const auto& node : *nodes) names.add(node.getProperty("title", "").toString() + " #" + node.getProperty("node", 0).toString());
            where << ", node " << names.joinIntoString(" or ");
        }
        g.setColour(kDim);
        auto row = area.removeFromTop(17);
        g.drawText("tick " + effect.getProperty("tick", 0).toString(), row.removeFromLeft(80), juce::Justification::centredLeft);
        g.setColour(kText);
        g.drawText(effect.getProperty("function", "").toString() + "(" + effect.getProperty("arguments", "").toString() + ")   <- " + where,
                   row, juce::Justification::centredLeft, true);
    }
}

} // namespace ce::views
