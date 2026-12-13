#include "Views/DatabasePanel.h"

namespace ce::views
{
using gamedata::QueryResult;
using gamedata::QuerySpec;
using gamedata::Status;
using gamedata::WriteMode;

namespace
{
juce::String Pretty(const juce::var& value) { return juce::JSON::toString(value, false); }

juce::String Summary(const juce::var& record)
{
    juce::StringArray parts;
    if (const auto* fields = record.getProperty("fields", {}).getDynamicObject()) {
        for (const auto& field : fields->getProperties()) {
            if (parts.size() >= 4) break;
            parts.add(field.name.toString() + "=" + field.value.toString());
        }
    }
    return record.getProperty("id", {}).toString() + "   " + parts.joinIntoString("  ");
}
} // namespace

DatabasePanel::DatabasePanel(HostProvider provider) : provider_(std::move(provider))
{
    for (auto* button : {&searchButton_, &nextButton_, &newButton_, &saveButton_, &deleteButton_, &schemaButton_,
                         &relatedButton_, &importButton_, &exportButton_, &refreshButton_})
        addAndMakeVisible(*button);
    addAndMakeVisible(collectionBox_);
    addAndMakeVisible(search_);
    addAndMakeVisible(idField_);
    addAndMakeVisible(editor_);
    addAndMakeVisible(list_);
    addAndMakeVisible(status_);
    search_.setTextToShowWhenEmpty("Filter: JSON predicate, e.g. {\"op\":\"eq\",\"field\":\"class\",\"value\":\"mineral\"} (empty = all)",
                                   juce::Colours::grey);
    search_.setReturnKeyStartsNewLine(false);
    search_.onReturnKey = [this] { RunSearch(false); };
    idField_.setTextToShowWhenEmpty("Record ID", juce::Colours::grey);
    editor_.setMultiLine(true, false);
    editor_.setReturnKeyStartsNewLine(true);
    editor_.setFont(juce::FontOptions(juce::Font::getDefaultMonospacedFontName(), 13.0f, juce::Font::plain));
    status_.setJustificationType(juce::Justification::centredLeft);
    collectionBox_.onChange = [this] { RunSearch(false); };
    searchButton_.onClick = [this] { RunSearch(false); };
    nextButton_.onClick = [this] { RunSearch(true); };
    newButton_.onClick = [this] { NewRecord(); };
    saveButton_.onClick = [this] { SaveRecord(); };
    deleteButton_.onClick = [this] { DeleteRecord(); };
    schemaButton_.onClick = [this] { ShowSchema(); };
    relatedButton_.onClick = [this] { ShowRelated(); };
    importButton_.onClick = [this] { ImportDataset(); };
    exportButton_.onClick = [this] { ExportDataset(); };
    refreshButton_.onClick = [this] { Refresh(); };
    Refresh();
}

DatabasePanel::~DatabasePanel() = default;

void DatabasePanel::Refresh()
{
    collectionBox_.clear(juce::dontSendNotification);
    entries_.clear();
    records_.clear();
    list_.updateContent();
    const auto host = provider_ ? provider_() : nullptr;
    if (!host) {
        status_.setText("No game is open.", juce::dontSendNotification);
        return;
    }
    int id = 1;
    juce::StringArray problems;
    for (const auto& info : host->Databases()) {
        if (!info.open) {
            problems.add(juce::String(info.name) + ": " + info.error);
            continue;
        }
        const auto store = host->Store(info.name);
        if (!store) continue;
        for (const auto& collection : store->Schema().collections) {
            entries_.push_back({store, info.name, collection.name});
            collectionBox_.addItem(juce::String(info.name) + " / " + juce::String(collection.name) +
                                       (info.scope == gamedata::Scope::runtime ? "  (runtime)" : info.scope == gamedata::Scope::application ? "  (application)" : ""), id++);
        }
    }
    status_.setText(entries_.empty() ? (problems.isEmpty() ? juce::String("This game declares no databases.")
                                                           : problems.joinIntoString("; "))
                                     : juce::String(static_cast<int>(entries_.size())) + " collections" +
                                           (problems.isEmpty() ? juce::String() : "   Unavailable: " + problems.joinIntoString("; ")),
                    juce::dontSendNotification);
    if (!entries_.empty()) collectionBox_.setSelectedId(1, juce::sendNotificationSync);
}

bool DatabasePanel::Resolve(Target& target)
{
    const auto index = collectionBox_.getSelectedId() - 1;
    if (index < 0 || index >= static_cast<int>(entries_.size())) {
        status_.setText("Choose a collection.", juce::dontSendNotification);
        return false;
    }
    target = entries_[static_cast<std::size_t>(index)];
    return true;
}

void DatabasePanel::Report(const Status& status, const juce::String& success)
{
    status_.setText(status ? success : juce::String(status.code) + ": " + juce::String(status.message), juce::dontSendNotification);
    status_.setColour(juce::Label::textColourId, status ? juce::Colours::lightgreen : juce::Colours::salmon);
}

void DatabasePanel::RunSearch(bool nextPage)
{
    Target target;
    if (!Resolve(target)) return;
    QuerySpec spec;
    spec.collection = target.collection;
    spec.limit = 200;
    if (nextPage) {
        if (cursor_.empty()) { status_.setText("No more records.", juce::dontSendNotification); return; }
        spec.cursor = cursor_;
    } else if (search_.getText().trim().isNotEmpty()) {
        const auto parsed = juce::JSON::parse(search_.getText());
        if (!parsed.isObject()) { Report(gamedata::Failure("invalid_input", "The filter is not a JSON object."), {}); return; }
        spec.where = parsed;
    } else {
        spec.allowScan = true;
    }
    QueryResult result;
    const auto queried = target.store->Query(spec, result);
    if (!queried) {
        Report(queried, {});
        return;
    }
    if (!nextPage) records_.clear();
    if (const auto* array = result.records.getArray()) records_.addArray(*array);
    cursor_ = result.cursor;
    nextButton_.setEnabled(!cursor_.empty());
    list_.updateContent();
    list_.repaint();
    Report(queried, juce::String(records_.size()) + " records" + (cursor_.empty() ? "" : " (more available)") + "   plan: " +
                        juce::JSON::toString(result.plan, true).substring(0, 160));
}

void DatabasePanel::paintListBoxItem(int row, juce::Graphics& g, int width, int height, bool selected)
{
    if (selected) g.fillAll(juce::Colours::darkblue.withAlpha(0.5f));
    g.setColour(juce::Colours::white);
    g.setFont(13.0f);
    if (row >= 0 && row < records_.size())
        g.drawText(Summary(records_.getReference(row)), 6, 0, width - 8, height, juce::Justification::centredLeft, true);
}

void DatabasePanel::selectedRowsChanged(int row) { ShowRecord(row); }

void DatabasePanel::ShowRecord(int row)
{
    if (row < 0 || row >= records_.size()) return;
    const auto& record = records_.getReference(row);
    idField_.setText(record.getProperty("id", {}).toString(), juce::dontSendNotification);
    editor_.setText(Pretty(record), juce::dontSendNotification);
}

void DatabasePanel::NewRecord()
{
    Target target;
    if (!Resolve(target)) return;
    const auto* collection = target.store->Schema().Collection(target.collection);
    auto* fields = new juce::DynamicObject();
    if (collection)
        for (const auto& field : collection->fields)
            fields->setProperty(juce::Identifier(juce::String(field.name)), field.defaultValue);
    auto* record = new juce::DynamicObject();
    record->setProperty("fields", juce::var(fields));
    idField_.clear();
    editor_.setText(Pretty(juce::var(record)), juce::dontSendNotification);
    list_.deselectAllRows();
    status_.setText("Enter an ID and the fields, then Save.", juce::dontSendNotification);
}

void DatabasePanel::SaveRecord()
{
    Target target;
    if (!Resolve(target)) return;
    const auto parsed = juce::JSON::parse(editor_.getText());
    if (!parsed.isObject()) { Report(gamedata::Failure("invalid_input", "The record is not a JSON object."), {}); return; }
    const auto id = idField_.getText().trim().toStdString();
    if (id.empty()) { Report(gamedata::Failure("invalid_input", "The record needs an ID."), {}); return; }
    const auto version = static_cast<juce::int64>(parsed.getProperty("version", 0));
    const auto status = target.store->Put(target.collection, id, parsed.getProperty("fields", {}), WriteMode::upsert,
                                          parsed.getProperty("binary", {}), static_cast<std::uint64_t>(version));
    Report(status, "Saved " + juce::String(id) + ".");
    if (status) RunSearch(false);
}

void DatabasePanel::DeleteRecord()
{
    Target target;
    if (!Resolve(target)) return;
    const auto id = idField_.getText().trim().toStdString();
    if (id.empty()) return;
    juce::AlertWindow::showOkCancelBox(juce::MessageBoxIconType::WarningIcon, "Delete record",
        "Delete \"" + juce::String(id) + "\" from " + juce::String(target.collection) + "? This cannot be undone.", "Delete", "Cancel",
        this, juce::ModalCallbackFunction::create([safe = juce::Component::SafePointer<DatabasePanel>(this), target, id](int result) {
            if (result == 0 || safe == nullptr) return;
            const auto status = target.store->Erase(target.collection, id);
            safe->Report(status, "Deleted " + juce::String(id) + ".");
            if (status) safe->RunSearch(false);
        }));
}

void DatabasePanel::ShowSchema()
{
    Target target;
    if (!Resolve(target)) return;
    juce::var indexes;
    (void) target.store->Indexes(target.collection, indexes);
    auto* both = new juce::DynamicObject();
    both->setProperty("schema", gamedata::SchemaToJson(target.store->Schema()));
    both->setProperty("indexes", indexes);
    editor_.setText(Pretty(juce::var(both)), juce::dontSendNotification);
    status_.setText("Schema and native indexes of " + juce::String(target.database) + " (read-only here; edit it with gamedata.schema.update).",
                    juce::dontSendNotification);
}

void DatabasePanel::ShowRelated()
{
    Target target;
    if (!Resolve(target)) return;
    const auto id = idField_.getText().trim().toStdString();
    if (id.empty()) return;
    juce::var referrers;
    const auto status = target.store->Referrers(target.collection, id, referrers);
    if (status) editor_.setText(Pretty(referrers), juce::dontSendNotification);
    Report(status, "Records that reference " + juce::String(id) + ".");
}

void DatabasePanel::ExportDataset()
{
    Target target;
    if (!Resolve(target)) return;
    chooser_ = std::make_unique<juce::FileChooser>("Export " + juce::String(target.database), juce::File{}, "*.json");
    chooser_->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
        [this, target](const juce::FileChooser& chooser) {
            const auto file = chooser.getResult();
            if (file == juce::File{}) return;
            juce::var dataset;
            const auto exported = target.store->ExportDataset(dataset);
            if (exported && !file.replaceWithText(juce::JSON::toString(dataset, true)))
                Report(gamedata::Failure("storage", "Could not write " + file.getFullPathName().toStdString()), {});
            else
                Report(exported, "Exported " + juce::String(target.database) + " to " + file.getFileName());
        });
}

void DatabasePanel::ImportDataset()
{
    Target target;
    if (!Resolve(target)) return;
    chooser_ = std::make_unique<juce::FileChooser>("Import into " + juce::String(target.database), juce::File{}, "*.json");
    chooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [this, target](const juce::FileChooser& chooser) {
            const auto file = chooser.getResult();
            if (file == juce::File{}) return;
            const auto dataset = juce::JSON::parse(file);
            if (!dataset.isObject()) { Report(gamedata::Failure("invalid_input", file.getFileName().toStdString() + " is not a dataset."), {}); return; }
            std::uint64_t revision = 0;
            int count = 0;
            const auto imported = target.store->ImportDataset(dataset, false, revision, count);
            Report(imported, "Imported " + juce::String(count) + " records into " + juce::String(target.database) + ".");
            if (imported) RunSearch(false);
        });
}

void DatabasePanel::resized()
{
    auto area = getLocalBounds().reduced(6);
    status_.setBounds(area.removeFromBottom(24));
    auto top = area.removeFromTop(26);
    collectionBox_.setBounds(top.removeFromLeft(260));
    top.removeFromLeft(6);
    for (auto* button : {&refreshButton_, &exportButton_, &importButton_}) button->setBounds(top.removeFromRight(88).reduced(2, 0));
    search_.setBounds(top);
    area.removeFromTop(6);
    auto bar = area.removeFromTop(26);
    for (auto* button : {&searchButton_, &nextButton_, &newButton_, &saveButton_, &deleteButton_, &schemaButton_, &relatedButton_})
        button->setBounds(bar.removeFromLeft(button == &relatedButton_ ? 120 : 90).reduced(2, 0));
    area.removeFromTop(6);
    if (area.getWidth() < 640) {
        // Narrow dock: records above, the selected record below.
        list_.setBounds(area.removeFromTop(area.getHeight() / 2));
        area.removeFromTop(6);
    } else {
        list_.setBounds(area.removeFromLeft(juce::jmax(220, area.getWidth() / 3)));
        area.removeFromLeft(6);
    }
    idField_.setBounds(area.removeFromTop(24));
    area.removeFromTop(4);
    editor_.setBounds(area);
}

void DatabasePanel::paint(juce::Graphics& g) { g.fillAll(juce::Colour(0xff1d1f24)); }
} // namespace ce::views
