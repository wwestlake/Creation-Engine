#include "ContentLayersPanel.h"

#include <map>

namespace ce::views
{
namespace
{
juce::StringArray Strings(const juce::var& list)
{
    juce::StringArray out;
    if (const auto* items = list.getArray())
        for (const auto& item : *items) out.add(item.toString());
    return out;
}
} // namespace

ContentLayersPanel::ContentLayersPanel(Access access) : access_(std::move(access))
{
    list_.setRowHeight(24);
    addAndMakeVisible(list_);
    for (auto* button : {&up_, &down_, &save_, &reload_}) addAndMakeVisible(*button);
    up_.onClick = [this] { Move(-1); };
    down_.onClick = [this] { Move(1); };
    reload_.onClick = [this] { Refresh(); };
    save_.onClick = [this] {
        if (!access_.save) return;
        const auto why = access_.save(order_);
        if (why.isNotEmpty()) summary_.setText("Not saved. " + why, juce::dontSendNotification);
        else Refresh();
    };
    summary_.setJustificationType(juce::Justification::topLeft);
    addAndMakeVisible(summary_);
    details_.setMultiLine(true);
    details_.setReadOnly(true);
    details_.setScrollbarsShown(true);
    addAndMakeVisible(details_);
    Refresh();
}

void ContentLayersPanel::Refresh()
{
    const auto report = access_.report ? access_.report() : juce::var();
    order_ = Strings(report.getProperty("enabled", {}));
    Show(report);
}

void ContentLayersPanel::Show(const juce::var& report)
{
    rows_.clear();
    std::vector<Row> disabled;
    if (const auto* layers = report.getProperty("layers", {}).getArray()) {
        std::map<juce::String, Row> byId;
        for (const auto& layer : *layers) {
            Row row;
            row.id = layer.getProperty("id", {}).toString();
            row.problems = Strings(layer.getProperty("problems", {}));
            row.label = row.id + "  " + layer.getProperty("version", {}).toString() + "  (" + layer.getProperty("kind", {}).toString() + ", " +
                        layer.getProperty("files", {}).toString() + " files)";
            byId[row.id] = row;
        }
        // Enabled layers first, in load order (lowest priority at the top), then the others.
        for (const auto& id : order_)
            if (const auto found = byId.find(id); found != byId.end()) { rows_.push_back(found->second); byId.erase(found); }
        for (auto& [id, row] : byId) disabled.push_back(row);
    }
    for (auto& row : disabled) rows_.push_back(row);
    list_.updateContent();
    list_.repaint();

    juce::StringArray lines;
    const auto problems = Strings(report.getProperty("problems", {}));
    for (const auto& problem : problems) lines.add("Problem: " + problem);
    if (const auto* conflicts = report.getProperty("conflicts", {}).getArray())
        for (const auto& conflict : *conflicts)
            lines.add("Conflict: " + conflict.getProperty("path", {}).toString() + " -> " + conflict.getProperty("winner", {}).toString() +
                      " wins over " + Strings(conflict.getProperty("overridden", {})).joinIntoString(", "));
    for (const auto& path : Strings(report.getProperty("overridden", {}))) lines.add("Replaces: " + path);
    for (const auto& path : Strings(report.getProperty("added", {}))) lines.add("Adds: " + path);
    details_.setText(lines.joinIntoString("\n"), false);
    auto summary = report.getProperty("summary", {}).toString();
    if (summary.isEmpty())
        summary = problems.isEmpty() ? juce::String(order_.size()) + " layer(s) enabled." : "This combination is refused.";
    summary_.setText(summary, juce::dontSendNotification);
}

int ContentLayersPanel::getNumRows() { return static_cast<int>(rows_.size()); }

void ContentLayersPanel::paintListBoxItem(int row, juce::Graphics& g, int width, int height, bool selected)
{
    if (row < 0 || row >= getNumRows()) return;
    const auto& item = rows_[static_cast<std::size_t>(row)];
    if (selected) g.fillAll(juce::Colour(0xff2d4a66));
    const bool enabled = order_.contains(item.id);
    g.setColour(juce::Colours::white.withAlpha(enabled ? 1.0f : 0.55f));
    g.drawRect(6, 5, height - 10, height - 10);
    if (enabled) g.fillRect(9, 8, height - 16, height - 16);
    const auto prefix = enabled ? juce::String(order_.indexOf(item.id) + 1) + ". " : juce::String("   ");
    g.setColour(item.problems.isEmpty() ? juce::Colours::white : juce::Colours::orange);
    g.drawText(prefix + item.label + (item.problems.isEmpty() ? juce::String{} : "  - " + item.problems[0]), height + 4, 0,
               width - height - 8, height, juce::Justification::centredLeft, true);
}

void ContentLayersPanel::listBoxItemClicked(int row, const juce::MouseEvent& event)
{
    if (row < 0 || row >= getNumRows() || event.x > list_.getRowHeight()) return;
    // The check box toggles the layer: enabling appends it (highest priority); disabling removes it from the order.
    const auto id = rows_[static_cast<std::size_t>(row)].id;
    if (order_.contains(id)) order_.removeString(id);
    else order_.add(id);
    Show(access_.preview ? access_.preview(order_) : juce::var());
}

void ContentLayersPanel::Move(int delta)
{
    const auto row = list_.getSelectedRow();
    if (row < 0 || row >= getNumRows()) return;
    const auto id = rows_[static_cast<std::size_t>(row)].id;
    const auto index = order_.indexOf(id);
    if (index < 0 || index + delta < 0 || index + delta >= order_.size()) return;
    order_.move(index, index + delta);
    Show(access_.preview ? access_.preview(order_) : juce::var());
    list_.selectRow(index + delta);
}

void ContentLayersPanel::paint(juce::Graphics& g) { g.fillAll(juce::Colour(0xff1c232c)); }

void ContentLayersPanel::resized()
{
    auto area = getLocalBounds().reduced(8);
    auto buttons = area.removeFromTop(28);
    for (auto* button : {&up_, &down_, &save_, &reload_}) {
        button->setBounds(buttons.removeFromLeft(118));
        buttons.removeFromLeft(6);
    }
    area.removeFromTop(6);
    summary_.setBounds(area.removeFromTop(44));
    list_.setBounds(area.removeFromTop(juce::jmax(80, area.getHeight() / 2)));
    area.removeFromTop(6);
    details_.setBounds(area);
}
} // namespace ce::views
