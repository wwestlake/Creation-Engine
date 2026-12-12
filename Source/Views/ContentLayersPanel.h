#pragma once

#include <functional>

#include <JuceHeader.h>

namespace ce::views
{
// Content Layers (docs/CONTENT_LAYERS.md): every layer of the open game, which are enabled and in what order (lowest priority
// first, so a later layer wins a path both provide), and what the composed stack reports: conflicts with their winners, base
// resources replaced, resources added and problems. Toggle a layer, move it, then Save: the next play or client start uses the
// new combination; nothing is rebuilt. It drives the same composition as the content.layers Developer API commands.
class ContentLayersPanel final : public juce::Component, private juce::ListBoxModel
{
public:
    struct Access {
        std::function<juce::var()> report;                                            // the composed report of the saved order
        std::function<juce::var(const juce::StringArray&)> preview;                    // the report an order would give
        std::function<juce::String(const juce::StringArray&)> save;                    // empty, or why the order was refused
    };
    explicit ContentLayersPanel(Access access);

    void Refresh();   // reload from the project (call when the game or its layers change)
    void resized() override;
    void paint(juce::Graphics&) override;

private:
    struct Row { juce::String id, label; juce::StringArray problems; };
    int getNumRows() override;
    void paintListBoxItem(int row, juce::Graphics&, int width, int height, bool selected) override;
    void listBoxItemClicked(int row, const juce::MouseEvent&) override;
    void Show(const juce::var& report);
    void Move(int delta);

    Access access_;
    std::vector<Row> rows_;
    juce::StringArray order_;   // the order being edited
    juce::ListBox list_{"Content layers", this};
    juce::TextButton up_{"Move up"}, down_{"Move down"}, save_{"Save load order"}, reload_{"Reload"};
    juce::Label summary_;
    juce::TextEditor details_;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ContentLayersPanel)
};
} // namespace ce::views
