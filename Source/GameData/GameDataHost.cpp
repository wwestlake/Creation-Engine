#include "GameDataHost.h"

#include "engine/in_memory_persistence.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>

namespace ce::gamedata
{
using namespace persistence;
namespace fs = std::filesystem;

// ------------------------------------------------------------------------------------------------------------------
// MemoryGameDataVfs
bool MemoryGameDataVfs::Read(const std::string& path, std::string& text)
{
    std::lock_guard lock(mutex);
    const auto found = files.find(path);
    if (found == files.end()) return false;
    text = found->second;
    return true;
}
bool MemoryGameDataVfs::Write(const std::string& path, const std::string& text, std::string&)
{
    std::lock_guard lock(mutex);
    files[path] = text;
    return true;
}
std::vector<std::string> MemoryGameDataVfs::List(const std::string& prefix)
{
    std::lock_guard lock(mutex);
    std::vector<std::string> out;
    for (const auto& [path, text] : files)
        if (path.rfind(prefix, 0) == 0) out.push_back(path);
    return out;
}

namespace
{
std::string HashText(const std::string& text)
{
    const auto hash = juce::String::fromUTF8(text.data(), static_cast<int>(text.size())).hashCode64();
    return juce::String::toHexString(hash).toStdString() + ":" + std::to_string(text.size());
}

bool ReadFile(const fs::path& path, std::string& text)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::ostringstream buffer;
    buffer << in.rdbuf();
    text = buffer.str();
    return true;
}

bool WriteFile(const fs::path& path, const std::string& text)
{
    std::error_code ignored;
    fs::create_directories(path.parent_path(), ignored);
    const auto temporary = fs::path(path).concat(".tmp");
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out << text;
        if (!out) return false;
    }
    fs::rename(temporary, path, ignored);
    return !ignored;
}

std::string Compact(const juce::var& value) { return juce::JSON::toString(value, true).toStdString(); }
std::string Pretty(const juce::var& value) { return juce::JSON::toString(value, false).toStdString(); }

juce::var ParseJson(const std::string& text)
{
    juce::var value;
    if (juce::JSON::parse(juce::String::fromUTF8(text.data(), static_cast<int>(text.size())), value).failed()) return {};
    return value;
}

// data/<db>/schema.json -> <db>
std::set<std::string> DatabaseNames(GameDataVfs& vfs, const std::string& root)
{
    std::set<std::string> names;
    const auto prefix = root + "data/";
    for (const auto& path : vfs.List(prefix)) {
        const auto rest = path.substr(prefix.size());
        const auto slash = rest.find('/');
        if (slash == std::string::npos) continue;
        if (rest.substr(slash + 1) == "schema.json") names.insert(rest.substr(0, slash));
    }
    return names;
}
} // namespace

// ------------------------------------------------------------------------------------------------------------------
// RuntimeGameData
RuntimeGameData::RuntimeGameData(std::vector<DatabaseSchema> schemas) : schemas_(std::move(schemas)) {}

SessionSchema RuntimeGameData::NativeSchema() const { return ToSessionSchema(schemas_); }

Status RuntimeGameData::Attach(Session& durable)
{
    std::lock_guard lock(mutex_);
    live_.clear();
    auto snapshot = durable.OpenSnapshot();
    if (!snapshot) return Failure("storage", snapshot.Error().message);
    for (const auto& schema : schemas_) {
        std::shared_ptr<StorageProvider> memory = CreateInMemoryProvider();
        Live live;
        live.schema = schema;
        if (const auto opened = OpenStore(memory, "live." + schema.name, schema, false, live.store); !opened) return opened;
        auto* collections = new juce::DynamicObject();
        for (const auto& collection : schema.collections) {
            juce::Array<juce::var> records;
            QueryDescription query;
            query.collection = {NamespaceOf(schema), {collection.name}};
            query.limit = 4096;
            for (;;) {
                auto page = snapshot.Value()->Query(query);
                if (!page) return Failure("storage", page.Error().message);
                for (const auto& record : page.Value().records) {
                    auto json = RecordToJson(collection, record);
                    json.getDynamicObject()->removeProperty("version");
                    records.add(json);
                }
                if (!page.Value().next) break;
                query.after = std::move(page.Value().next);
            }
            collections->setProperty(juce::Identifier(juce::String(collection.name)), records);
        }
        auto* dataset = new juce::DynamicObject();
        dataset->setProperty("format", 1);
        dataset->setProperty("collections", juce::var(collections));
        std::uint64_t revision = 0;
        int count = 0;
        if (const auto imported = live.store->ImportDataset(juce::var(dataset), false, revision, count); !imported)
            return Failure(imported.code, "Recovering runtime database \"" + schema.name + "\": " + imported.message);
        live.flushed = live.collected = live.store->Revision();
        live_.emplace(schema.name, std::move(live));
    }
    return Ok();
}

Status RuntimeGameData::CollectChanges(Transaction& transaction)
{
    std::lock_guard lock(mutex_);
    for (auto& [name, live] : live_) {
        const auto revision = live.store->Revision();
        if (revision <= live.flushed) continue;
        struct Net { bool existed = false; bool erased = false; std::optional<RecordData> data; };
        std::map<RecordKey, Net> net;
        std::uint64_t after = live.flushed;
        while (after < revision) {
            auto page = live.store->NativeSession().ReadChanges({after}, 256);
            if (!page) return Failure("storage", "Runtime database \"" + name + "\" change history is unavailable: " + page.Error().message);
            if (page.Value().batches.empty()) break;
            for (const auto& batch : page.Value().batches) {
                for (const auto& change : batch.changes) {
                    auto [slot, inserted] = net.try_emplace(change.key);
                    if (inserted) slot->second.existed = change.kind != MutationKind::Create;
                    slot->second.erased = change.kind == MutationKind::Erase;
                    slot->second.data = change.record ? std::optional<RecordData>(change.record->data) : std::nullopt;
                }
                after = batch.revision.value;
            }
        }
        for (auto& [key, change] : net) {
            Mutation mutation;
            mutation.key = key;
            if (change.erased) {
                if (!change.existed) continue;
                mutation.kind = MutationKind::Erase;
            } else {
                mutation.kind = change.existed ? MutationKind::Replace : MutationKind::Create;
                mutation.data = std::move(change.data);
            }
            transaction.mutations.push_back(std::move(mutation));
        }
        live.collected = after;
    }
    return Ok();
}

void RuntimeGameData::Committed()
{
    std::lock_guard lock(mutex_);
    for (auto& [name, live] : live_) live.flushed = live.collected;
}

bool RuntimeGameData::HasPendingChanges() const
{
    std::lock_guard lock(mutex_);
    return std::any_of(live_.begin(), live_.end(), [](const auto& item) { return item.second.store->Revision() > item.second.flushed; });
}

std::shared_ptr<GameDataStore> RuntimeGameData::Store(const std::string& database) const
{
    std::lock_guard lock(mutex_);
    const auto found = live_.find(database);
    return found == live_.end() ? nullptr : found->second.store;
}

std::vector<std::string> RuntimeGameData::Names() const
{
    std::lock_guard lock(mutex_);
    std::vector<std::string> out;
    for (const auto& item : live_) out.push_back(item.first);
    return out;
}

// ------------------------------------------------------------------------------------------------------------------
// GameDataHost
GameDataHost::GameDataHost(GameDataLocation location, std::shared_ptr<GameDataVfs> vfs)
    : location_(std::move(location)), vfs_(std::move(vfs)) {}

GameDataHost::~GameDataHost() { Close(); }

std::string GameDataHost::DataPath(const std::string& database, const char* leaf) const
{
    return location_.assetRoot + "data/" + database + "/" + leaf;
}

Status GameDataHost::Open()
{
    std::lock_guard lock(mutex_);
    authored_.clear();
    application_.clear();
    failed_.clear();
    for (const auto& name : DatabaseNames(*vfs_, location_.assetRoot)) {
        std::string text;
        if (!vfs_->Read(DataPath(name, "schema.json"), text)) { failed_[name] = "The schema could not be read."; continue; }
        DatabaseSchema schema;
        std::string error;
        if (!ParseSchemaText(juce::String::fromUTF8(text.data(), static_cast<int>(text.size())), schema, error)) { failed_[name] = error; continue; }
        if (schema.name != name) { failed_[name] = "The schema names database \"" + schema.name + "\" but lives under \"" + name + "\"."; continue; }
        if (schema.scope == Scope::runtime) continue;
        Authored one;
        if (schema.scope == Scope::application) {
            if (const auto opened = OpenApplicationOne(schema, one); !opened) { failed_[name] = opened.message; continue; }
            application_.emplace(name, std::move(one));
            continue;
        }
        if (const auto opened = OpenOne(schema, one); !opened) { failed_[name] = opened.message; continue; }
        authored_.emplace(name, std::move(one));
    }
    if (vfs_->Writable() && !saver_.joinable()) {
        stopping_ = false;
        saver_ = std::thread([this] { Saver(); });
    }
    return Ok();
}

void GameDataHost::Close()
{
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    if (saver_.joinable()) saver_.join();
    std::lock_guard lock(mutex_);
    if (vfs_ && vfs_->Writable())
        for (auto& [name, database] : authored_)
            if (database.store && database.store->Revision() != database.savedRevision) SaveLocked(database);
    for (auto& [name, database] : authored_)
        if (database.store) database.store->Close();
    for (auto& [name, database] : application_)
        if (database.store) database.store->Close();
    authored_.clear();
    application_.clear();
    runtime_.reset();
}

Status GameDataHost::OpenOne(const DatabaseSchema& schema, Authored& out)
{
    out.schema = schema;
    out.directory = location_.storeRoot + "/authored/" + schema.name;
    if (const auto provider = OpenProvider(location_.provider, out.directory, out.provider); !provider) return provider;
    const fs::path directory = fs::u8path(out.directory);
    const auto statePath = directory / "state.json";
    std::string stateText, dataText;
    const bool haveData = vfs_->Read(DataPath(schema.name, "data.json"), dataText);
    juce::var state;
    if (std::string text; ReadFile(statePath, text)) state = ParseJson(text);
    const auto sessionName = [&](std::uint64_t version) { return schema.name + ".v" + std::to_string(version); };
    const auto stateVersion = state.isObject() ? static_cast<std::uint64_t>(static_cast<juce::int64>(state.getProperty("version", 0))) : 0;
    const auto cacheSchema = [&] { WriteFile(directory / ("schema-v" + std::to_string(schema.version) + ".json"), Compact(SchemaToJson(schema))); };

    if (stateVersion == 0) {
        out.session = sessionName(schema.version);
        if (const auto opened = OpenStore(out.provider, out.session, schema, true, out.store); !opened) return opened;
        cacheSchema();
        if (haveData) {
            const auto dataset = ParseJson(dataText);
            std::uint64_t revision = 0;
            int count = 0;
            if (const auto imported = out.store->ImportDataset(dataset, true, revision, count); !imported)
                return Failure(imported.code, "The project's dataset for \"" + schema.name + "\" did not load: " + imported.message);
            out.savedRevision = out.store->Revision();
            WriteState(out, dataText);
        } else {
            out.savedRevision = out.store->Revision();
            WriteState(out, {});
        }
    } else if (stateVersion == schema.version) {
        out.session = state.getProperty("session", {}).toString().toStdString();
        if (const auto opened = OpenStore(out.provider, out.session, schema, true, out.store); !opened) {
            // The working copy cannot be opened (for example the Engine's native mapping of this schema changed). The project
            // is authoritative: discard the copy and rebuild it from the project's dataset.
            if (!haveData && state.getProperty("savedRevision", 0) != juce::var(0)) return opened;
            out.store.reset();
            out.provider.reset();
            std::error_code ignored;
            fs::remove_all(directory, ignored);
            if (fs::exists(directory)) return opened;
            return OpenOne(schema, out);
        }
        out.savedRevision = static_cast<std::uint64_t>(static_cast<juce::int64>(state.getProperty("savedRevision", 0)));
        const auto savedHash = state.getProperty("dataHash", {}).toString().toStdString();
        const bool clean = out.store->Revision() == out.savedRevision;
        if (haveData && HashText(dataText) != savedHash && clean) {
            // The project's dataset changed outside this working copy (and nothing is unsaved here): take the project's.
            const auto dataset = ParseJson(dataText);
            std::uint64_t revision = 0;
            int count = 0;
            if (const auto imported = out.store->ImportDataset(dataset, true, revision, count); !imported)
                return Failure(imported.code, "The project's dataset for \"" + schema.name + "\" did not load: " + imported.message);
            out.savedRevision = out.store->Revision();
            WriteState(out, dataText);
        } else if (!haveData && out.store->Revision() > 0) {
            out.savedRevision = 0; // the project lost its dataset: write it back
        }
    } else if (stateVersion < schema.version) {
        // The project's schema advanced: migrate the working copy's records into a new session.
        std::string oldText;
        const auto oldPath = directory / ("schema-v" + std::to_string(stateVersion) + ".json");
        if (!ReadFile(oldPath, oldText) && !vfs_->Read(DataPath(schema.name, ("schema-v" + std::to_string(stateVersion) + ".json").c_str()), oldText))
            return Failure("not_found", "The previous schema (version " + std::to_string(stateVersion) + ") is not available to migrate from.");
        DatabaseSchema old;
        std::string error;
        if (!ParseSchemaText(juce::String::fromUTF8(oldText.data(), static_cast<int>(oldText.size())), old, error))
            return Failure("invalid_input", "The previous schema is invalid: " + error);
        std::shared_ptr<GameDataStore> previous;
        if (const auto opened = OpenStore(out.provider, state.getProperty("session", {}).toString().toStdString(), old, true, previous); !opened) return opened;
        out.session = sessionName(schema.version);
        if (const auto opened = OpenStore(out.provider, out.session, schema, true, out.store); !opened) return opened;
        int copied = 0;
        std::string report;
        if (const auto migrated = MigrateRecords(*previous, *out.store, copied, report); !migrated) return migrated;
        previous->Close();
        cacheSchema();
        out.savedRevision = 0; // the project still holds the previous version's dataset
        WriteState(out, haveData ? dataText : std::string());
    } else {
        return Failure("conflict", "The working copy is at schema version " + std::to_string(stateVersion) +
                                       ", newer than the project's version " + std::to_string(schema.version) + ".");
    }
    out.seenRevision = out.store->Revision();
    out.seenAt = std::chrono::steady_clock::now();
    return Ok();
}

Status GameDataHost::OpenApplicationOne(const DatabaseSchema& schema, Authored& out)
{
    out.schema = schema;
    out.directory = location_.storeRoot + "/application/" + schema.name;
    if (const auto provider = OpenProvider(location_.provider, out.directory, out.provider); !provider) return provider;
    const fs::path directory = fs::u8path(out.directory);
    juce::var state;
    if (std::string text; ReadFile(directory / "state.json", text)) state = ParseJson(text);
    const auto stateVersion = state.isObject() ? static_cast<std::uint64_t>(static_cast<juce::int64>(state.getProperty("version", 0))) : 0;
    const auto sessionName = [&](std::uint64_t version) { return schema.name + ".v" + std::to_string(version); };
    const auto cacheSchema = [&] { WriteFile(directory / ("schema-v" + std::to_string(schema.version) + ".json"), Compact(SchemaToJson(schema))); };

    if (stateVersion == 0 || stateVersion == schema.version) {
        out.session = stateVersion == 0 ? sessionName(schema.version) : state.getProperty("session", {}).toString().toStdString();
        // Never discard on failure: these records exist nowhere else.
        if (const auto opened = OpenStore(out.provider, out.session, schema, true, out.store); !opened) return opened;
        cacheSchema();
    } else if (stateVersion < schema.version) {
        std::string oldText;
        if (!ReadFile(directory / ("schema-v" + std::to_string(stateVersion) + ".json"), oldText) &&
            !vfs_->Read(DataPath(schema.name, ("schema-v" + std::to_string(stateVersion) + ".json").c_str()), oldText))
            return Failure("not_found", "The previous schema (version " + std::to_string(stateVersion) + ") is not available to migrate from.");
        DatabaseSchema old;
        std::string error;
        if (!ParseSchemaText(juce::String::fromUTF8(oldText.data(), static_cast<int>(oldText.size())), old, error))
            return Failure("invalid_input", "The previous schema is invalid: " + error);
        std::shared_ptr<GameDataStore> previous;
        if (const auto opened = OpenStore(out.provider, state.getProperty("session", {}).toString().toStdString(), old, true, previous); !opened) return opened;
        out.session = sessionName(schema.version);
        if (const auto opened = OpenStore(out.provider, out.session, schema, true, out.store); !opened) return opened;
        int copied = 0;
        std::string report;
        if (const auto migrated = MigrateRecords(*previous, *out.store, copied, report); !migrated) return migrated;
        previous->Close();   // the previous session stays on disk
        cacheSchema();
    } else {
        return Failure("conflict", "The stored application data is at schema version " + std::to_string(stateVersion) +
                                       ", newer than this game's version " + std::to_string(schema.version) + ".");
    }
    WriteState(out, {});
    return Ok();
}

void GameDataHost::WriteState(const Authored& database, const std::string& dataText) const
{
    auto* state = new juce::DynamicObject();
    state->setProperty("session", juce::String(database.session));
    state->setProperty("version", static_cast<juce::int64>(database.schema.version));
    state->setProperty("savedRevision", static_cast<juce::int64>(database.savedRevision));
    state->setProperty("dataHash", juce::String(HashText(dataText)));
    WriteFile(fs::u8path(database.directory) / "state.json", Compact(juce::var(state)));
}

Status GameDataHost::SaveLocked(Authored& database)
{
    if (!vfs_->Writable()) return Failure("forbidden", "The project is read-only here.");
    juce::var dataset;
    if (const auto exported = database.store->ExportDataset(dataset); !exported) return exported;
    const auto revision = static_cast<std::uint64_t>(static_cast<juce::int64>(dataset.getProperty("revision", 0)));
    const auto text = Pretty(dataset);
    std::string error;
    if (!vfs_->Write(DataPath(database.schema.name, "data.json"), text, error))
        return Failure("storage", "Writing the dataset to the project failed: " + error);
    database.savedRevision = revision;
    WriteState(database, text);
    return Ok();
}

Status GameDataHost::Save(const std::string& name)
{
    std::lock_guard lock(mutex_);
    if (!name.empty()) {
        const auto found = authored_.find(name);
        if (found == authored_.end()) return Failure("not_found", "No open authored database \"" + name + "\".");
        return SaveLocked(found->second);
    }
    for (auto& [key, database] : authored_)
        if (database.store && database.store->Revision() != database.savedRevision)
            if (const auto saved = SaveLocked(database); !saved) return saved;
    return Ok();
}

void GameDataHost::Saver()
{
    std::unique_lock lock(mutex_);
    while (!stopping_) {
        wake_.wait_for(lock, std::chrono::milliseconds(500));
        if (stopping_) break;
        const auto now = std::chrono::steady_clock::now();
        for (auto& [name, database] : authored_) {
            if (!database.store) continue;
            const auto revision = database.store->Revision();
            if (revision != database.seenRevision) {
                database.seenRevision = revision;
                database.seenAt = now;
            }
            if (revision != database.savedRevision && std::chrono::duration<double>(now - database.seenAt).count() >= saveDelay_) {
                if (const auto saved = SaveLocked(database); !saved) database.error = saved.message;
                else database.error.clear();
            }
        }
    }
}

std::vector<DatabaseInfo> GameDataHost::Databases() const
{
    std::lock_guard lock(mutex_);
    std::vector<DatabaseInfo> out;
    std::set<std::string> seen;
    for (const auto& [name, database] : authored_) {
        DatabaseInfo info;
        info.name = name;
        info.scope = Scope::authored;
        info.version = database.schema.version;
        info.open = database.store != nullptr;
        info.revision = database.store ? database.store->Revision() : 0;
        info.saved = info.revision == database.savedRevision;
        info.error = database.error;
        out.push_back(info);
        seen.insert(name);
    }
    for (const auto& [name, database] : application_) {
        DatabaseInfo info;
        info.name = name;
        info.scope = Scope::application;
        info.version = database.schema.version;
        info.open = database.store != nullptr;
        info.revision = database.store ? database.store->Revision() : 0;
        info.error = database.error;
        out.push_back(info);
        seen.insert(name);
    }
    if (runtime_) {
        for (const auto& schema : runtime_->Schemas()) {
            DatabaseInfo info;
            info.name = schema.name;
            info.scope = Scope::runtime;
            info.version = schema.version;
            const auto store = runtime_->Store(schema.name);
            info.open = store != nullptr;
            info.revision = store ? store->Revision() : 0;
            out.push_back(info);
            seen.insert(schema.name);
        }
    }
    for (const auto& name : DatabaseNames(*vfs_, location_.assetRoot)) {
        if (seen.count(name)) continue;
        DatabaseInfo info;
        info.name = name;
        if (const auto failure = failed_.find(name); failure != failed_.end()) info.error = failure->second;
        std::string text, error;
        DatabaseSchema schema;
        if (vfs_->Read(DataPath(name, "schema.json"), text) &&
            ParseSchemaText(juce::String::fromUTF8(text.data(), static_cast<int>(text.size())), schema, error)) {
            info.scope = schema.scope;
            info.version = schema.version;
        }
        out.push_back(info);
    }
    return out;
}

std::shared_ptr<GameDataStore> GameDataHost::Store(const std::string& database) const
{
    std::lock_guard lock(mutex_);
    if (const auto found = authored_.find(database); found != authored_.end()) return found->second.store;
    if (const auto found = application_.find(database); found != application_.end()) return found->second.store;
    return runtime_ ? runtime_->Store(database) : nullptr;
}

Status GameDataHost::ReadSchema(const std::string& database, DatabaseSchema& schema) const
{
    std::string text, error;
    if (!vfs_->Read(DataPath(database, "schema.json"), text)) return Failure("not_found", "No database \"" + database + "\" in the project.");
    if (!ParseSchemaText(juce::String::fromUTF8(text.data(), static_cast<int>(text.size())), schema, error)) return Failure("invalid_input", error);
    return Ok();
}

std::vector<DatabaseSchema> GameDataHost::Schemas(Scope scope) const
{
    std::vector<DatabaseSchema> out;
    for (const auto& name : DatabaseNames(*vfs_, location_.assetRoot)) {
        DatabaseSchema schema;
        if (ReadSchema(name, schema) && schema.scope == scope) out.push_back(std::move(schema));
    }
    return out;
}

Status GameDataHost::CreateDatabase(const DatabaseSchema& schema)
{
    if (!vfs_->Writable()) return Failure("forbidden", "The project is read-only here.");
    std::lock_guard lock(mutex_);
    std::string existing;
    if (vfs_->Read(DataPath(schema.name, "schema.json"), existing)) return Failure("conflict", "Database \"" + schema.name + "\" already exists.");
    const auto text = Pretty(SchemaToJson(schema));
    std::string error;
    if (!vfs_->Write(DataPath(schema.name, "schema.json"), text, error) ||
        !vfs_->Write(DataPath(schema.name, ("schema-v" + std::to_string(schema.version) + ".json").c_str()), text, error))
        return Failure("storage", "Writing the schema to the project failed: " + error);
    failed_.erase(schema.name);
    if (schema.scope == Scope::authored) {
        Authored one;
        if (const auto opened = OpenOne(schema, one); !opened) return opened;
        authored_.emplace(schema.name, std::move(one));
        wake_.notify_all();
        if (!saver_.joinable()) { stopping_ = false; saver_ = std::thread([this] { Saver(); }); }
    } else if (schema.scope == Scope::application) {
        Authored one;
        if (const auto opened = OpenApplicationOne(schema, one); !opened) return opened;
        application_.emplace(schema.name, std::move(one));
    }
    return Ok();
}

Status GameDataHost::UpdateSchema(const DatabaseSchema& next, std::string& report)
{
    if (!vfs_->Writable()) return Failure("forbidden", "The project is read-only here.");
    std::lock_guard lock(mutex_);
    DatabaseSchema current;
    if (const auto read = ReadSchema(next.name, current); !read) return read;
    if (next.scope != current.scope) return Failure("invalid_input", "A database's scope cannot change.");
    if (next.version <= current.version)
        return Failure("invalid_input", "A new schema needs a higher version than the current " + std::to_string(current.version) + ".");
    const auto text = Pretty(SchemaToJson(next));
    if (const auto found = authored_.find(next.name); found != authored_.end()) {
        if (const auto saved = SaveLocked(found->second); !saved) return saved;
        // Migrate first; the project's schema changes only if the records fit.
        Authored& database = found->second;
        std::shared_ptr<GameDataStore> migrated;
        const auto session = next.name + ".v" + std::to_string(next.version);
        if (const auto opened = OpenStore(database.provider, session, next, true, migrated); !opened) return opened;
        int copied = 0;
        if (const auto result = MigrateRecords(*database.store, *migrated, copied, report); !result) return result;
        std::string error;
        if (!vfs_->Write(DataPath(next.name, ("schema-v" + std::to_string(next.version) + ".json").c_str()), text, error) ||
            !vfs_->Write(DataPath(next.name, "schema.json"), text, error))
            return Failure("storage", "Writing the schema to the project failed: " + error);
        WriteFile(fs::u8path(database.directory) / ("schema-v" + std::to_string(next.version) + ".json"), Compact(SchemaToJson(next)));
        database.store->Close();
        database.store = std::move(migrated);
        database.schema = next;
        database.session = session;
        database.savedRevision = 0;
        report += "migrated " + std::to_string(copied) + " records";
        const auto saved = SaveLocked(database);
        return saved;
    }
    std::string error;
    if (!vfs_->Write(DataPath(next.name, ("schema-v" + std::to_string(next.version) + ".json").c_str()), text, error) ||
        !vfs_->Write(DataPath(next.name, "schema.json"), text, error))
        return Failure("storage", "Writing the schema to the project failed: " + error);
    if (const auto found = application_.find(next.name); found != application_.end()) {
        // Application records migrate in place into a new session; the previous one stays on disk.
        found->second.store->Close();
        Authored reopened;
        if (const auto opened = OpenApplicationOne(next, reopened); !opened) {
            found->second.store.reset();
            found->second.error = opened.message;
            return opened;
        }
        found->second = std::move(reopened);
        report += "application schema updated and its records migrated";
        return Ok();
    }
    report += "runtime schema updated; worlds migrate when next opened";
    return Ok();
}

void GameDataHost::AttachRuntime(std::shared_ptr<RuntimeGameData> runtime)
{
    std::lock_guard lock(mutex_);
    runtime_ = std::move(runtime);
}

std::shared_ptr<RuntimeGameData> GameDataHost::Runtime() const
{
    std::lock_guard lock(mutex_);
    return runtime_;
}
} // namespace ce::gamedata
