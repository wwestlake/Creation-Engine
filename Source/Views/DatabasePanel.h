#pragma once

#include <functional>
#include <memory>

#include <JuceHeader.h>

#include "GameData/GameDataHost.h"

namespace ce::views
{
// The editor's view of the active game's databases: browse databases and collections, inspect schemas and indexes,
// search and page through records, create/edit/delete records, follow references, import and export datasets.
// Every operation goes through the same GameDataStore calls the Developer API's gamedata.* commands use, so the panel,
// an external agent and the game's scripts see and change the same data. Edits are validated by the schema; errors
// are shown as the stable code plus message the store returns.
class DatabasePanel final : public juce::Component, private juce::ListBoxModel
{
public:
    using HostProvider = std::function<std::shared_ptr<gamedata::GameDataHost>()>;
    explicit DatabasePanel(HostProvider provider);
    ~DatabasePanel() override;

    // Rebuild the database/collection list (call when the active game changes).
    void Refresh();

    void resized() override;
    void paint(juce::Graphics& g) override;

private:
    int getNumRows() override { return records_.size(); }
    void paintListBoxItem(int row, juce::Graphics& g, int width, int height, bool selected) override;
    void selectedRowsChanged(int row) override;

    struct Target {
        std::shared_ptr<gamedata::GameDataStore> store;
        std::string database, collection;
    };
    [[nodiscard]] bool Resolve(Target& target);
    void Report(const gamedata::Status& status, const juce::String& success);
    void RunSearch(bool nextPage);
    void ShowRecord(int row);
    void SaveRecord();
    void NewRecord();
    void DeleteRecord();
    void ShowSchema();
    void ShowRelated();
    void ImportDataset();
    void ExportDataset();

    HostProvider provider_;
    juce::ComboBox collectionBox_;
    juce::TextEditor search_, idField_, editor_;
    juce::TextButton searchButton_{"Search"}, nextButton_{"Next page"}, newButton_{"New"}, saveButton_{"Save"},
        deleteButton_{"Delete"}, schemaButton_{"Schema"}, relatedButton_{"Referenced by"}, importButton_{"Import..."},
        exportButton_{"Export..."}, refreshButton_{"Refresh"};
    juce::ListBox list_{{}, this};
    juce::Label status_;
    juce::Array<juce::var> records_;
    std::string cursor_;
    std::vector<Target> entries_;
    std::unique_ptr<juce::FileChooser> chooser_;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(DatabasePanel)
};
} // namespace ce::views
