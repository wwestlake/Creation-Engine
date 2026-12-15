#include "GameplayStore.h"

#include "engine/in_memory_persistence.h"
#include "engine/rocksdb_persistence.h"
#include "engine/sqlite_persistence.h"

#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>

namespace ce::gameplay
{
namespace
{
using namespace persistence;
const CollectionKey worlds{{"gameplay"}, {"worlds"}};
const CollectionKey scenes{{"gameplay"}, {"scenes"}};
const CollectionKey players{{"gameplay"}, {"players"}};
const CollectionKey application{{"gameplay"}, {"application"}};
const CollectionKey keyedValues{{"gameplay"}, {"keyed"}};

juce::String RegionRecordId(const juce::String& scene, Region region)
{
    return "region:" + juce::String(scene.getNumBytesAsUTF8()) + ":" + scene + ":" + RegionName(region);
}

RecordKey Key(const CollectionKey& collection, const juce::String& id)
{
    return {collection, {id.toStdString()}};
}

SessionSchema Schema()
{
    return {
        {worlds, {{1}, {{{"game"}, {FieldType::String}}, {{"scene"}, {FieldType::String}}, {{"tick"}, {FieldType::Integer}}}, {}}},
        {scenes, {{1}, {}, {}}},
        {players, {{1}, {{{"entity"}, {FieldType::String}}, {{"slot"}, {FieldType::String}}}, {}}},
        {application, {{1}, {{{"value"}, {FieldType::Integer}}}, {}}},
        {keyedValues, {{1}, {{{"kind"}, {FieldType::Integer}}}, {}}}
    };
}

template <typename T>
const T* Field(const Record& record, const char* name)
{
    const auto found = record.data.fields.find(FieldId{name});
    return found == record.data.fields.end() ? nullptr : std::get_if<T>(&found->second);
}

bool Error(juce::String& error, const OperationError& result)
{
    error = juce::String(result.message);
    return false;
}

bool InspectCollection(Session& session, const CollectionKey& collection, juce::String& error,
                       const std::function<bool(const Record&)>& read, std::size_t maximumRecords = maximumPlayers)
{
    auto snapshot = session.OpenSnapshot();
    if (!snapshot) return Error(error, snapshot.Error());
    QueryDescription query;
    query.collection = collection;
    std::size_t count = 0;
    do {
        auto page = snapshot.Value()->Query(query);
        if (!page) return Error(error, page.Error());
        for (const auto& record : page.Value().records) {
            if (++count > maximumRecords || !read(record)) {
                error = "Invalid or oversized gameplay persistence records.";
                return false;
            }
        }
        query.after = std::move(page.Value().next);
    } while (query.after);
    return true;
}

SessionSchema GameplaySchema(const std::shared_ptr<gamedata::RuntimeGameData>& gameData)
{
    auto schema = Schema();
    if (gameData)
        for (auto& [key, value] : gameData->NativeSchema()) schema.emplace(key, std::move(value));
    return schema;
}

bool ReadText(const std::filesystem::path& path, std::string& text)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::ostringstream buffer;
    buffer << in.rdbuf();
    text = buffer.str();
    return true;
}

bool WriteText(const std::filesystem::path& path, const std::string& text)
{
    std::error_code ignored;
    const auto temporary = std::filesystem::path(path).concat(".tmp");
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out << text;
        if (!out) return false;
    }
    std::filesystem::rename(temporary, path, ignored);
    return !ignored;
}

bool CopyCollection(Session& from, Session& to, const CollectionKey& collection, juce::String& error)
{
    auto snapshot = from.OpenSnapshot();
    if (!snapshot) return Error(error, snapshot.Error());
    QueryDescription query;
    query.collection = collection;
    query.limit = 256;
    Transaction batch;
    const auto flush = [&] {
        if (batch.mutations.empty()) return true;
        auto done = to.Commit(batch);
        batch = {};
        return done ? true : Error(error, done.Error());
    };
    for (;;) {
        auto page = snapshot.Value()->Query(query);
        if (!page) return Error(error, page.Error());
        for (const auto& record : page.Value().records) {
            batch.mutations.push_back({MutationKind::Create, {collection, record.id}, record.data, std::nullopt});
            if (batch.mutations.size() >= 64 && !flush()) return false;
        }
        if (!page.Value().next) break;
        query.after = std::move(page.Value().next);
    }
    return flush();
}

PersistencePolicy WorldPolicy(bool withGameData)
{
    PersistencePolicy policy;
    policy.journalRevisions = 64;
    policy.openSnapshots = 32;
    policy.snapshotLifetime = std::chrono::seconds(30);
    if (withGameData) policy.recordsPerTransaction = 65536;
    return policy;
}

juce::var RuntimeSchemasJson(const gamedata::RuntimeGameData& gameData)
{
    juce::Array<juce::var> schemas;
    for (const auto& schema : gameData.Schemas()) schemas.add(gamedata::SchemaToJson(schema));
    return schemas;
}
} // namespace

GameplayStore::GameplayStore(StoreSettings settings) : settings_(std::move(settings)) {}

bool GameplayStore::Open(juce::String& error)
{
    if (session_) return true;
    if (!Identifier(settings_.worldId) || settings_.checkpointTicks < 1 || settings_.checkpointTicks > 3600) {
        error = "Invalid gameplay world identity or checkpoint interval.";
        return false;
    }
    if (settings_.provider == "memory") {
        provider_ = CreateInMemoryProvider();
    } else {
        if (settings_.directory.isEmpty()) {
            error = "A durable gameplay provider requires a storage directory.";
            return false;
        }
        const auto path = std::filesystem::u8path(settings_.directory.toStdString());
        if (settings_.provider == "sqlite") {
            auto store = CreateSQLiteProvider({path});
            if (!store) return Error(error, store.Error());
            provider_ = std::move(store).Value();
        } else if (settings_.provider == "rocksdb") {
            auto store = CreateRocksDBProvider({path});
            if (!store) return Error(error, store.Error());
            provider_ = std::move(store).Value();
        } else {
            error = "Unknown gameplay persistence provider.";
            return false;
        }
    }
    const bool durable = settings_.provider != "memory";
    const auto gameData = settings_.gameData;
    sessionId_ = settings_.worldId.toStdString();
    if (gameData && durable && !PrepareGameDataSession(error)) return false;
    OpenSessionRequest request{{sessionId_}, GameplaySchema(gameData), {Capability::AtomicTransactions}, WorldPolicy(gameData != nullptr)};
    if (durable) request.requiredCapabilities.insert(Capability::DurablePersistence);
    auto session = provider_->OpenSession(request);
    if (!session) return Error(error, session.Error());
    session_ = std::move(session).Value();
    auto snapshot = session_->OpenSnapshot();
    if (!snapshot) return Error(error, snapshot.Error());
    revision_ = snapshot.Value()->Revision().value;
    if (gameData) {
        const auto attached = gameData->Attach(*session_);
        if (!attached) { error = juce::String(attached.message); return false; }
    }
    return true;
}

// A world that carries game-defined runtime databases records which native session holds it and the schemas that
// session was created with. When the game's runtime schemas change, the records move to a new session and the world
// continues from there (the old session is left untouched).
bool GameplayStore::PrepareGameDataSession(juce::String& error)
{
    const auto gameData = settings_.gameData;
    const auto directory = std::filesystem::u8path(settings_.directory.toStdString());
    const auto statePath = directory / (settings_.worldId.toStdString() + ".gamedata.json");
    std::string text;
    juce::var state;
    if (ReadText(statePath, text)) juce::JSON::parse(juce::String::fromUTF8(text.data(), static_cast<int>(text.size())), state);
    const auto currentJson = juce::JSON::toString(RuntimeSchemasJson(*gameData), true);
    const auto base = settings_.worldId.toStdString();

    std::string previousId;
    SessionSchema previousSchema;
    std::vector<gamedata::DatabaseSchema> previousGame;
    int serial = 0;
    if (state.isObject()) {
        previousId = state.getProperty("session", {}).toString().toStdString();
        serial = static_cast<int>(state.getProperty("serial", 0));
        const auto* schemas = state.getProperty("schemas", {}).getArray();
        if (previousId.empty() || !schemas) { error = "The world's game data state file is invalid."; return false; }
        for (const auto& item : *schemas) {
            gamedata::DatabaseSchema schema;
            std::string parseError;
            if (!gamedata::ParseSchema(item, schema, parseError)) { error = "The world's stored game data schema is invalid: " + juce::String(parseError); return false; }
            previousGame.push_back(std::move(schema));
        }
        if (juce::JSON::toString(state.getProperty("schemas", {}), true) == currentJson) {
            sessionId_ = previousId;
            return true;
        }
        previousSchema = Schema();
        for (auto& [key, value] : gamedata::ToSessionSchema(previousGame)) previousSchema.emplace(key, std::move(value));
    } else {
        // No record yet: either a new world or one that predates game data (its session holds the gameplay schema only).
        OpenSessionRequest probe{{base}, GameplaySchema(gameData), {Capability::AtomicTransactions, Capability::DurablePersistence}, WorldPolicy(true)};
        auto opened = provider_->OpenSession(probe);
        if (opened) {
            const auto closed = opened.Value()->Close();
            juce::ignoreUnused(closed);
            auto* record = new juce::DynamicObject();
            record->setProperty("session", juce::String(base));
            record->setProperty("serial", 0);
            record->setProperty("schemas", RuntimeSchemasJson(*gameData));
            WriteText(statePath, juce::JSON::toString(juce::var(record), true).toStdString());
            sessionId_ = base;
            return true;
        }
        if (opened.Error().code != ErrorCode::SchemaMismatch) return Error(error, opened.Error());
        previousId = base;
        previousSchema = Schema();
    }

    // Migrate into a new session.
    const auto nextId = base + ".r" + std::to_string(serial + 1);
    OpenSessionRequest oldRequest{{previousId}, previousSchema, {Capability::AtomicTransactions, Capability::DurablePersistence}, WorldPolicy(true)};
    auto oldSession = provider_->OpenSession(oldRequest);
    if (!oldSession) return Error(error, oldSession.Error());
    OpenSessionRequest newRequest{{nextId}, GameplaySchema(gameData), {Capability::AtomicTransactions, Capability::DurablePersistence}, WorldPolicy(true)};
    auto newSession = provider_->OpenSession(newRequest);
    if (!newSession) return Error(error, newSession.Error());
    for (const auto& collection : {worlds, scenes, players, application, keyedValues})
        if (!CopyCollection(*oldSession.Value(), *newSession.Value(), collection, error)) return false;
    // Game-defined records: load the old ones, migrate them to the new schemas, write them to the new session.
    gamedata::RuntimeGameData oldData(previousGame);
    if (const auto attached = oldData.Attach(*oldSession.Value()); !attached) { error = juce::String(attached.message); return false; }
    gamedata::RuntimeGameData newData(gameData->Schemas());
    if (const auto attached = newData.Attach(*newSession.Value()); !attached) { error = juce::String(attached.message); return false; }
    for (const auto& name : newData.Names()) {
        const auto from = oldData.Store(name);
        if (!from) continue;
        int copied = 0;
        std::string report;
        if (const auto migrated = gamedata::MigrateRecords(*from, *newData.Store(name), copied, report); !migrated) {
            error = "Migrating game data \"" + juce::String(name) + "\" for world " + settings_.worldId + ": " + juce::String(migrated.message);
            return false;
        }
    }
    Transaction batch;
    if (const auto collected = newData.CollectChanges(batch); !collected) { error = juce::String(collected.message); return false; }
    if (!batch.mutations.empty()) {
        auto done = newSession.Value()->Commit(batch);
        if (!done) return Error(error, done.Error());
    }
    const auto closedNew = newSession.Value()->Close();
    const auto closedOld = oldSession.Value()->Close();
    juce::ignoreUnused(closedNew, closedOld);
    auto* record = new juce::DynamicObject();
    record->setProperty("session", juce::String(nextId));
    record->setProperty("serial", serial + 1);
    record->setProperty("schemas", RuntimeSchemasJson(*gameData));
    if (!WriteText(statePath, juce::JSON::toString(juce::var(record), true).toStdString())) {
        error = "Could not record the migrated world session.";
        return false;
    }
    sessionId_ = nextId;
    return true;
}

bool GameplayStore::ReadScene(const juce::String& scene, juce::ValueTree& state, juce::String& error) const
{
    return ReadSceneRecord(scene.isEmpty() ? "untitled" : scene, state, error);
}

bool GameplayStore::ReadRegion(const juce::String& scene, Region region, juce::ValueTree& state, juce::String& error) const
{
    if (!ReadSceneRecord(RegionRecordId(scene, region), state, error)) return false;
    if (state.isValid()) return true;
    error = "The committed region record is missing.";
    return false;
}

bool GameplayStore::ReadSceneRecord(const juce::String& id, juce::ValueTree& state, juce::String& error) const
{
    state = {};
    auto record = session_->Get(Key(scenes, id));
    if (!record) return Error(error, record.Error());
    if (!record.Value()) return true;
    const auto& payload = record.Value()->data.binary;
    if (payload && !payload->empty() && payload->size() <= 4 * 1024 * 1024) {
        const auto xml = juce::String::fromUTF8(reinterpret_cast<const char*>(payload->data()),
                                               static_cast<int>(payload->size()));
        state = juce::ValueTree::fromXml(xml);
    }
    if (state.hasType("CreationEngineScene")) return true;
    error = "The persisted gameplay scene is invalid.";
    return false;
}

bool GameplayStore::Restore(Checkpoint& checkpoint, juce::String& error)
{
    checkpoint = {};
    auto record = session_->Get(Key(worlds, settings_.worldId));
    if (!record) return Error(error, record.Error());
    if (!record.Value()) return true;
    const auto& head = *record.Value();
    const auto* game = Field<std::string>(head, "game");
    const auto* scene = Field<std::string>(head, "scene");
    const auto* tick = Field<std::int64_t>(head, "tick");
    if (game == nullptr || scene == nullptr || tick == nullptr || *tick < 0) {
        error = "The persisted world identity is invalid.";
        return false;
    }
    checkpoint.game = *game;
    checkpoint.scene = *scene;
    checkpoint.tick = static_cast<std::uint64_t>(*tick);
    if (!ReadScene(checkpoint.scene, checkpoint.state, error) || !checkpoint.state.isValid()) {
        if (error.isEmpty()) error = "The checkpoint's scene record is missing.";
        return false;
    }
    return InspectCollection(*session_, players, error, [&](const auto& player) {
        const auto* entity = Field<std::string>(player, "entity");
        const auto* slot = Field<std::string>(player, "slot");
        const juce::String id(player.id.value);
        if (entity == nullptr || slot == nullptr || !Identifier(id)) return false;
        return checkpoint.players.try_emplace(id, PlayerState{*entity, *slot}).second;
    }) && InspectCollection(*session_, application, error, [&](const auto& entry) {
        const auto* value = Field<std::int64_t>(entry, "value");
        const juce::String key(entry.id.value);
        if (value == nullptr || !Identifier(key, 160)) return false;
        return checkpoint.application.try_emplace(key, *value).second;
    }) && InspectCollection(*session_, keyedValues, error, [&](const auto& entry) {
        const auto* kind = Field<std::int64_t>(entry, "kind");
        const juce::String key(entry.id.value);
        if (kind == nullptr || (*kind != StoredArray::floats && *kind != StoredArray::ints && *kind != StoredArray::text) || !entry.data.binary
            || !Identifier(key, 160)) return false;
        StoredArray array{*kind, *entry.data.binary};
        if (array.bytes.empty() || array.bytes.size() % array.ElementSize() != 0 || array.Count() > maximumKeyedElements) return false;
        return checkpoint.keyed.try_emplace(key, std::move(array)).second;
    }, maximumKeyedArrays);
}

bool GameplayStore::Commit(const Checkpoint& checkpoint, juce::String& error)
{
    const auto xml = checkpoint.state.toXmlString().toStdString();
    if (xml.empty() || xml.size() > 4 * 1024 * 1024 || checkpoint.players.size() > maximumPlayers
        || checkpoint.application.size() > maximumPlayers
        || checkpoint.tick > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
        error = "The gameplay checkpoint exceeds its storage bounds.";
        return false;
    }

    std::vector<RecordKey> keys;
    std::vector<RecordData> data;
    auto add = [&](RecordKey key, RecordData value) {
        keys.push_back(std::move(key));
        data.push_back(std::move(value));
    };
    add(Key(worlds, settings_.worldId), {{1}, {
        {{"game"}, checkpoint.game.toStdString()}, {{"scene"}, checkpoint.scene.toStdString()},
        {{"tick"}, static_cast<std::int64_t>(checkpoint.tick)}}, {}});
    add(Key(scenes, checkpoint.scene.isEmpty() ? "untitled" : checkpoint.scene),
        {{1}, {}, Binary(xml.begin(), xml.end())});
    std::size_t regionBytes = 0;
    for (const auto& [region, state] : checkpoint.regions) {
        const auto bytes = state.toXmlString().toStdString();
        regionBytes += bytes.size();
        if (bytes.empty() || bytes.size() > 4 * 1024 * 1024 || regionBytes > 64 * 1024 * 1024) {
            error = "The spatial checkpoint exceeds its transaction bounds.";
            return false;
        }
        add(Key(scenes, RegionRecordId(checkpoint.scene, region)), {{1}, {}, Binary(bytes.begin(), bytes.end())});
    }
    for (const auto& [id, player] : checkpoint.players)
        add(Key(players, id), {{1}, {{{"entity"}, player.entityId.toStdString()}, {{"slot"}, player.slotId.toStdString()}}, {}});
    for (const auto& [key, value] : checkpoint.application)
        add(Key(application, key), {{1}, {{{"value"}, value}}, {}});
    std::size_t keyedBytes = 0;
    for (const auto& [key, array] : checkpoint.keyed) {
        keyedBytes += array.bytes.size();
        if (array.bytes.empty() || array.bytes.size() % array.ElementSize() != 0 || array.Count() > maximumKeyedElements
            || checkpoint.keyed.size() + checkpoint.erased.size() > keyedRowsPerCheckpoint || keyedBytes > keyedBytesPerCheckpoint) {
            error = "The keyed arrays exceed their checkpoint bounds.";
            return false;
        }
        add(Key(keyedValues, key), {{1}, {{{"kind"}, array.kind}}, Binary(array.bytes)});
    }

    auto current = session_->GetMany(keys);
    if (!current) return Error(error, current.Error());
    Transaction transaction;
    transaction.expectedRevision = CommitRevision{revision_};
    for (std::size_t i = 0; i < keys.size(); ++i) {
        const auto& prior = current.Value()[i];
        if (prior && prior->data == data[i]) continue;
        transaction.mutations.push_back({prior ? MutationKind::Replace : MutationKind::Create,
            std::move(keys[i]), std::move(data[i]), prior ? std::optional(prior->version) : std::nullopt});
    }
    if (!checkpoint.erased.empty()) {
        std::vector<RecordKey> erasedKeys;
        for (const auto& key : checkpoint.erased) erasedKeys.push_back(Key(keyedValues, key));
        auto priors = session_->GetMany(erasedKeys);
        if (!priors) return Error(error, priors.Error());
        for (std::size_t i = 0; i < erasedKeys.size(); ++i)
            if (priors.Value()[i])
                transaction.mutations.push_back({MutationKind::Erase, std::move(erasedKeys[i]), std::nullopt, priors.Value()[i]->version});
    }
    if (settings_.gameData) {
        const auto collected = settings_.gameData->CollectChanges(transaction);
        if (!collected) { error = juce::String(collected.message); return false; }
    }
    if (transaction.mutations.empty()) return true;
    auto committed = session_->Commit(transaction);
    if (!committed) return Error(error, committed.Error());
    revision_ = committed.Value().value;
    if (settings_.gameData) settings_.gameData->Committed();
    return true;
}

developer::PersistenceMount GameplayStore::InspectableMount() const
{
    return {settings_.provider, {sessionId_.empty() ? settings_.worldId.toStdString() : sessionId_}, provider_, session_};
}
} // namespace ce::gameplay
