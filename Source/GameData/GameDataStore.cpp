#include "GameDataStore.h"

#include "engine/in_memory_persistence.h"
#include "engine/rocksdb_persistence.h"
#include "engine/sqlite_persistence.h"

#include <algorithm>
#include <filesystem>
#include <set>

namespace ce::gamedata
{
using namespace persistence;

Status Ok() { return {}; }
Status Failure(std::string code, std::string message) { return {false, std::move(code), std::move(message)}; }

namespace
{
Status FromError(const OperationError& error)
{
    const char* code = "storage";
    switch (error.code) {
        case ErrorCode::InvalidArgument: code = "invalid_input"; break;
        case ErrorCode::RecordNotFound: case ErrorCode::UnknownCollection: case ErrorCode::UnknownIndex: code = "not_found"; break;
        case ErrorCode::RecordAlreadyExists: case ErrorCode::VersionConflict: code = "conflict"; break;
        case ErrorCode::UniqueConstraint: case ErrorCode::SchemaMismatch: code = "constraint"; break;
        case ErrorCode::ResourceLimit: case ErrorCode::RevisionExhausted: code = "limit"; break;
        case ErrorCode::ScanRequired: code = "scan_required"; break;
        case ErrorCode::Cancelled: case ErrorCode::ExecutionTimeout: code = "timeout"; break;
        case ErrorCode::SessionClosed: code = "closed"; break;
        default: break;
    }
    return Failure(code, error.message);
}

std::string NewToken(std::uint64_t counter)
{
    juce::ignoreUnused(counter);
    return juce::Uuid().toDashedString().removeCharacters("-").toStdString();
}

constexpr std::size_t kMaximumCursors = 64;
constexpr auto kCursorLifetime = std::chrono::seconds(60);
constexpr int kMaximumPredicateDepth = 10;
constexpr int kMaximumLimit = 1000;
} // namespace

PersistencePolicy GameDataPolicy()
{
    PersistencePolicy policy;
    policy.journalRevisions = 65536;
    policy.recordsPerTransaction = 65536;
    policy.openSnapshots = 64;
    policy.snapshotLifetime = std::chrono::minutes(2);
    return policy;
}

Status OpenProvider(const std::string& kind, const std::string& directory, std::shared_ptr<StorageProvider>& provider)
{
    if (kind == "memory") {
        provider = CreateInMemoryProvider();
        return Ok();
    }
    if (directory.empty()) return Failure("invalid_input", "A durable provider needs a storage directory.");
    std::error_code ignored;
    std::filesystem::create_directories(std::filesystem::u8path(directory), ignored);
    if (kind == "sqlite") {
        auto store = CreateSQLiteProvider({std::filesystem::u8path(directory)});
        if (!store) return FromError(store.Error());
        provider = std::move(store).Value();
        return Ok();
    }
    if (kind == "rocksdb") {
        auto store = CreateRocksDBProvider({std::filesystem::u8path(directory)});
        if (!store) return FromError(store.Error());
        provider = std::move(store).Value();
        return Ok();
    }
    return Failure("invalid_input", "Unknown persistence provider \"" + kind + "\".");
}

Status OpenStore(const std::shared_ptr<StorageProvider>& provider, const std::string& sessionId,
                 const DatabaseSchema& schema, bool durable, std::shared_ptr<GameDataStore>& store)
{
    OpenSessionRequest request{{sessionId}, ToSessionSchema(schema), {Capability::AtomicTransactions, Capability::PortableQueries,
                                                                       Capability::SecondaryIndexes}, GameDataPolicy()};
    if (durable) request.requiredCapabilities.insert(Capability::DurablePersistence);
    auto session = provider->OpenSession(request);
    if (!session) return FromError(session.Error());
    store = std::make_shared<GameDataStore>(schema, std::shared_ptr<Session>(std::move(session).Value()), provider);
    return Ok();
}

GameDataStore::GameDataStore(DatabaseSchema schema, std::shared_ptr<Session> session, std::shared_ptr<StorageProvider> owner)
    : schema_(std::move(schema)), owner_(std::move(owner)), session_(std::move(session)) {}

GameDataStore::~GameDataStore() { Close(); }

Status GameDataStore::Close()
{
    std::lock_guard lock(mutex_);
    cursors_.clear();
    transactions_.clear();
    if (session_) {
        const auto closed = session_->Close();
        session_.reset();
        if (!closed) return FromError(closed.Error());
    }
    return Ok();
}

CollectionKey GameDataStore::Key(const CollectionSpec& collection) const
{
    return {NamespaceOf(schema_), {collection.name}};
}

std::uint64_t GameDataStore::Revision() const
{
    std::lock_guard lock(mutex_);
    if (!session_) return 0;
    auto snapshot = session_->OpenSnapshot();
    return snapshot ? snapshot.Value()->Revision().value : 0;
}

Status GameDataStore::ReadCommitted(const RecordKey& key, std::optional<Record>& record)
{
    auto found = session_->Get(key);
    if (!found) return FromError(found.Error());
    record = std::move(found).Value();
    return Ok();
}

Status GameDataStore::Get(const std::string& collection, const std::string& id, juce::var& record, const std::string& tx)
{
    std::lock_guard lock(mutex_);
    if (!session_) return Failure("closed", "The database is closed.");
    const auto* spec = schema_.Collection(collection);
    if (!spec) return Failure("not_found", "Unknown collection \"" + collection + "\".");
    const RecordKey key{Key(*spec), {id}};
    if (!tx.empty()) {
        const auto found = transactions_.find(tx);
        if (found == transactions_.end()) return Failure("not_found", "Unknown or finished transaction.");
        if (const auto staged = found->second.staged.find(key); staged != found->second.staged.end()) {
            if (staged->second.erase) { record = juce::var(); return Ok(); }
            Record view;
            view.id = key.id;
            view.version = staged->second.baseVersion;
            view.data = staged->second.data;
            record = RecordToJson(*spec, view);
            return Ok();
        }
    }
    std::optional<Record> committed;
    if (const auto read = ReadCommitted(key, committed); !read) return read;
    record = committed ? RecordToJson(*spec, *committed) : juce::var();
    return Ok();
}

Status GameDataStore::Stage(Transaction& tx, const std::string& collection, const std::string& id, const juce::var* fields,
                            const juce::var& binary, WriteMode mode, std::uint64_t expectedVersion, bool erase)
{
    const auto* spec = schema_.Collection(collection);
    if (!spec) return Failure("not_found", "Unknown collection \"" + collection + "\".");
    if (id.empty() || id.size() > 256) return Failure("invalid_input", "A record ID must be 1 to 256 bytes.");
    const RecordKey key{Key(*spec), {id}};
    Staged staged;
    staged.key = key;
    staged.erase = erase;
    staged.mode = mode;
    staged.expectedVersion = expectedVersion;
    if (!erase) {
        std::string error;
        if (!NormalizeRecord(*spec, *fields, staged.data, error)) return Failure("invalid_input", error);
        staged.data.schemaVersion = {schema_.version};
        if (!binary.isVoid()) {
            if (!spec->allowBinary) return Failure("invalid_input", "Collection \"" + collection + "\" does not carry binary payloads.");
            juce::MemoryOutputStream bytes;
            if (!binary.isString() || !juce::Base64::convertFromBase64(bytes, binary.toString()))
                return Failure("invalid_input", "The binary payload must be base64 text.");
            const auto* begin = static_cast<const std::uint8_t*>(bytes.getData());
            staged.data.binary = Binary(begin, begin + bytes.getDataSize());
        }
    }
    const auto previous = tx.staged.find(key);
    if (previous != tx.staged.end()) {
        // Keep the original committed baseline across repeated writes of one record in a transaction.
        staged.baseExists = previous->second.baseExists;
        staged.baseVersion = previous->second.baseVersion;
        if (staged.expectedVersion == 0) staged.expectedVersion = previous->second.expectedVersion;
        if (mode == WriteMode::create && !previous->second.erase)
            return Failure("conflict", "Record \"" + id + "\" already exists in this transaction.");
        if (mode == WriteMode::replace && previous->second.erase)
            return Failure("not_found", "Record \"" + id + "\" was erased in this transaction.");
    } else {
        std::optional<Record> committed;
        if (const auto read = ReadCommitted(key, committed); !read) return read;
        staged.baseExists = committed.has_value();
        if (committed) staged.baseVersion = committed->version;
        if (mode == WriteMode::create && committed) return Failure("conflict", "Record \"" + id + "\" already exists.");
        if ((mode == WriteMode::replace || erase) && !committed) return Failure("not_found", "Record \"" + id + "\" does not exist.");
        if (expectedVersion != 0 && committed && committed->version.value != expectedVersion)
            return Failure("conflict", "Record \"" + id + "\" changed since version " + std::to_string(expectedVersion) + ".");
    }
    tx.staged[key] = std::move(staged);
    return Ok();
}

Status GameDataStore::Put(const std::string& collection, const std::string& id, const juce::var& fields, WriteMode mode,
                          const juce::var& binary, std::uint64_t expectedVersion, const std::string& txToken)
{
    std::lock_guard lock(mutex_);
    if (!session_) return Failure("closed", "The database is closed.");
    if (!txToken.empty()) {
        const auto found = transactions_.find(txToken);
        if (found == transactions_.end()) return Failure("not_found", "Unknown or finished transaction.");
        return Stage(found->second, collection, id, &fields, binary, mode, expectedVersion, false);
    }
    Transaction tx;
    if (const auto staged = Stage(tx, collection, id, &fields, binary, mode, expectedVersion, false); !staged) return staged;
    std::uint64_t revision = 0;
    return CommitLocked(tx, revision);
}

Status GameDataStore::Erase(const std::string& collection, const std::string& id, std::uint64_t expectedVersion, const std::string& txToken)
{
    std::lock_guard lock(mutex_);
    if (!session_) return Failure("closed", "The database is closed.");
    if (!txToken.empty()) {
        const auto found = transactions_.find(txToken);
        if (found == transactions_.end()) return Failure("not_found", "Unknown or finished transaction.");
        return Stage(found->second, collection, id, nullptr, {}, WriteMode::upsert, expectedVersion, true);
    }
    Transaction tx;
    if (const auto staged = Stage(tx, collection, id, nullptr, {}, WriteMode::upsert, expectedVersion, true); !staged) return staged;
    std::uint64_t revision = 0;
    return CommitLocked(tx, revision);
}

Status GameDataStore::CheckReferences(const Transaction& tx)
{
    // Writes: every non-null reference must name a record that exists after the transaction.
    const auto existsAfter = [&](const CollectionKey& collection, const std::string& id) -> Status {
        const RecordKey key{collection, {id}};
        if (const auto staged = tx.staged.find(key); staged != tx.staged.end())
            return staged->second.erase ? Failure("constraint", "references an erased record") : Ok();
        std::optional<Record> committed;
        if (const auto read = const_cast<GameDataStore*>(this)->ReadCommitted(key, committed); !read) return read;
        return committed ? Ok() : Failure("constraint", "references a missing record");
    };
    for (const auto& [key, staged] : tx.staged) {
        if (staged.erase) continue;
        const auto* spec = schema_.Collection(key.collection.collection.value);
        if (!spec) continue;
        for (const auto& field : spec->fields) {
            if (field.references.empty()) continue;
            const auto value = staged.data.fields.find(FieldId{field.name});
            if (value == staged.data.fields.end()) continue;
            const auto* text = std::get_if<std::string>(&value->second);
            if (!text) continue;
            const auto* target = schema_.Collection(field.references);
            if (const auto ok = existsAfter(Key(*target), *text); !ok)
                return Failure("constraint", "Record \"" + key.id.value + "\" field \"" + field.name + "\" " + ok.message + " \"" +
                                                  *text + "\" in \"" + field.references + "\".");
        }
    }
    // Erasures: restrict while a surviving committed record still references the target.
    for (const auto& [key, staged] : tx.staged) {
        if (!staged.erase) continue;
        const auto& targetName = key.collection.collection.value;
        for (const auto& collection : schema_.collections) {
            for (const auto& field : collection.fields) {
                if (field.references != targetName) continue;
                QueryDescription query;
                query.collection = Key(collection);
                query.limit = 4096;
                auto snapshot = session_->OpenSnapshot();
                if (!snapshot) return FromError(snapshot.Error());
                for (;;) {
                    auto page = snapshot.Value()->Query(query);
                    if (!page) return FromError(page.Error());
                    for (const auto& record : page.Value().records) {
                        const auto value = record.data.fields.find(FieldId{field.name});
                        if (value == record.data.fields.end()) continue;
                        const auto* text = std::get_if<std::string>(&value->second);
                        if (!text || *text != key.id.value) continue;
                        const RecordKey holder{query.collection, record.id};
                        if (const auto change = tx.staged.find(holder); change != tx.staged.end()) {
                            if (change->second.erase) continue;
                            const auto now = change->second.data.fields.find(FieldId{field.name});
                            const auto* next = now == change->second.data.fields.end() ? nullptr : std::get_if<std::string>(&now->second);
                            if (!next || *next != key.id.value) continue;
                        }
                        return Failure("constraint", "Cannot erase \"" + key.id.value + "\" from \"" + targetName + "\": record \"" +
                                                          record.id.value + "\" in \"" + collection.name + "\" references it through \"" + field.name + "\".");
                    }
                    if (!page.Value().next) break;
                    query.after = std::move(page.Value().next);
                }
            }
        }
    }
    return Ok();
}

Status GameDataStore::CommitLocked(Transaction& tx, std::uint64_t& revision)
{
    if (tx.staged.empty()) {
        auto snapshot = session_->OpenSnapshot();
        revision = snapshot ? snapshot.Value()->Revision().value : 0;
        return Ok();
    }
    if (const auto checked = CheckReferences(tx); !checked) return checked;
    persistence::Transaction native;
    for (const auto& [key, staged] : tx.staged) {
        Mutation mutation;
        mutation.key = key;
        if (staged.erase) {
            if (!staged.baseExists) continue; // created and erased inside the transaction
            mutation.kind = MutationKind::Erase;
            mutation.expectedVersion = staged.baseVersion;
        } else {
            mutation.data = staged.data;
            mutation.kind = staged.baseExists ? MutationKind::Replace : MutationKind::Create;
            if (staged.baseExists) mutation.expectedVersion = staged.baseVersion;
        }
        native.mutations.push_back(std::move(mutation));
    }
    if (native.mutations.empty()) return Ok();
    auto committed = session_->Commit(native);
    if (!committed) return FromError(committed.Error());
    revision = committed.Value().value;
    return Ok();
}

Status GameDataStore::Begin(std::string& tx)
{
    std::lock_guard lock(mutex_);
    if (!session_) return Failure("closed", "The database is closed.");
    const auto now = std::chrono::steady_clock::now();
    for (auto it = transactions_.begin(); it != transactions_.end();)
        it = now - it->second.created > std::chrono::minutes(10) ? transactions_.erase(it) : std::next(it);
    if (transactions_.size() >= 16) return Failure("limit", "Too many open transactions.");
    tx = NewToken(++counter_);
    transactions_[tx].created = now;
    return Ok();
}

Status GameDataStore::Commit(const std::string& tx, std::uint64_t& revision)
{
    std::lock_guard lock(mutex_);
    const auto found = transactions_.find(tx);
    if (found == transactions_.end()) return Failure("not_found", "Unknown or finished transaction.");
    auto owned = std::move(found->second);
    transactions_.erase(found);
    return CommitLocked(owned, revision);
}

Status GameDataStore::Rollback(const std::string& tx)
{
    std::lock_guard lock(mutex_);
    return transactions_.erase(tx) ? Ok() : Failure("not_found", "Unknown or finished transaction.");
}

Status GameDataStore::Count(const std::string& collection, std::uint64_t& count)
{
    std::lock_guard lock(mutex_);
    const auto* spec = schema_.Collection(collection);
    if (!spec) return Failure("not_found", "Unknown collection \"" + collection + "\".");
    auto snapshot = session_->OpenSnapshot();
    if (!snapshot) return FromError(snapshot.Error());
    QueryDescription query;
    query.collection = Key(*spec);
    query.limit = 4096;
    count = 0;
    for (;;) {
        auto page = snapshot.Value()->Query(query);
        if (!page) return FromError(page.Error());
        count += page.Value().records.size();
        if (!page.Value().next) return Ok();
        query.after = std::move(page.Value().next);
    }
}

Status GameDataStore::BuildPredicate(const CollectionSpec& collection, const juce::var& node, Predicate& out, int depth)
{
    if (depth > kMaximumPredicateDepth) return Failure("invalid_input", "The predicate is nested too deeply.");
    if (!node.isObject()) return Failure("invalid_input", "A predicate must be an object with an \"op\".");
    const auto op = node.getProperty("op", {}).toString();
    if (op == "and" || op == "or" || op == "not") {
        out.op = op == "and" ? PredicateOp::And : op == "or" ? PredicateOp::Or : PredicateOp::Not;
        const auto* children = node.getProperty("children", {}).getArray();
        if (!children || children->isEmpty() || children->size() > 32 || (op == "not" && children->size() != 1))
            return Failure("invalid_input", "\"" + op.toStdString() + "\" needs 1 to 32 children (exactly 1 for not).");
        for (const auto& child : *children) {
            Predicate converted;
            if (const auto built = BuildPredicate(collection, child, converted, depth + 1); !built) return built;
            out.children.push_back(std::move(converted));
        }
        return Ok();
    }
    static const std::map<juce::String, PredicateOp> leaves = {
        {"eq", PredicateOp::Equal}, {"ne", PredicateOp::NotEqual}, {"lt", PredicateOp::Less}, {"le", PredicateOp::LessEqual},
        {"gt", PredicateOp::Greater}, {"ge", PredicateOp::GreaterEqual}, {"isNull", PredicateOp::IsNull},
        {"isMissing", PredicateOp::IsMissing}, {"isPresent", PredicateOp::IsPresent}};
    const auto found = leaves.find(op);
    if (found == leaves.end()) return Failure("invalid_input", "Unknown predicate operator \"" + op.toStdString() + "\".");
    out.op = found->second;
    const auto field = node.getProperty("field", {}).toString().toStdString();
    const bool needsValue = found->second <= PredicateOp::GreaterEqual && found->second >= PredicateOp::Equal;
    if (field == "$id" || field.empty()) {
        if (field.empty()) return Failure("invalid_input", "A predicate leaf needs a \"field\" (or \"$id\").");
        if (needsValue) {
            const auto value = node.getProperty("value", {});
            if (!value.isString()) return Failure("invalid_input", "\"$id\" compares with text.");
            const auto text = value.toString().toStdString();
            out.value = Binary(text.begin(), text.end());
        }
        return Ok();
    }
    const auto* spec = collection.Field(field);
    if (!spec) return Failure("invalid_input", "Unknown field \"" + field + "\" in collection \"" + collection.name + "\".");
    out.field = FieldId{field};
    if (needsValue) {
        FieldValue converted;
        std::string error;
        FieldSpec unconstrained = *spec;
        unconstrained.allowed.clear(); unconstrained.maxLength.reset(); unconstrained.minimum.reset(); unconstrained.maximum.reset();
        if (!ToFieldValue(unconstrained, node.getProperty("value", {}), converted, error)) return Failure("invalid_input", error);
        out.value = std::move(converted);
    }
    return Ok();
}

void GameDataStore::ExpireCursors()
{
    const auto now = std::chrono::steady_clock::now();
    for (auto it = cursors_.begin(); it != cursors_.end();)
        it = it->second.expires <= now ? cursors_.erase(it) : std::next(it);
}

Status GameDataStore::Query(const QuerySpec& spec, QueryResult& result)
{
    std::lock_guard lock(mutex_);
    if (!session_) return Failure("closed", "The database is closed.");
    ExpireCursors();
    const auto* collection = schema_.Collection(spec.collection);
    if (!spec.cursor.empty()) {
        const auto found = cursors_.find(spec.cursor);
        if (found == cursors_.end()) return Failure("not_found", "The cursor expired or does not exist.");
        collection = schema_.Collection(found->second.collection);
    }
    if (!collection) return Failure("not_found", "Unknown collection \"" + spec.collection + "\".");
    QueryLimits limits;
    limits.pageEntries = 256;
    limits.candidates = 100000;
    limits.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);

    std::unique_ptr<ReadSnapshot> snapshot;
    PortableQuery query;
    const PortableCursor* after = nullptr;
    std::string token = spec.cursor;
    std::optional<PortableCursor> held;
    if (!spec.cursor.empty()) {
        auto& entry = cursors_.at(spec.cursor);
        snapshot = std::move(entry.snapshot);
        query = entry.query;
        held = entry.cursor;
        after = held ? &*held : nullptr;
        cursors_.erase(spec.cursor);
        if (spec.limit > 0) query.limit = static_cast<std::size_t>(std::min(spec.limit, kMaximumLimit));
    } else {
        query.collection = Key(*collection);
        if (!spec.where.isVoid()) {
            Predicate predicate;
            if (const auto built = BuildPredicate(*collection, spec.where, predicate, 0); !built) return built;
            query.where = std::move(predicate);
        }
        if (!spec.index.empty()) query.index = IndexId{spec.index};
        query.primaryOnly = spec.primaryOnly;
        query.direction = spec.descending ? SortDirection::Descending : SortDirection::Ascending;
        query.allowScan = spec.allowScan;
        query.limit = static_cast<std::size_t>(std::clamp(spec.limit, 1, kMaximumLimit));
        auto opened = session_->OpenSnapshot();
        if (!opened) return FromError(opened.Error());
        snapshot = std::move(opened).Value();
    }
    auto page = ExecuteQuery(*snapshot, query, limits, after);
    if (!page) return FromError(page.Error());
    auto& value = page.Value();
    juce::Array<juce::var> records;
    for (const auto& record : value.records) records.add(RecordToJson(*collection, record));
    result.records = records;
    result.candidates = static_cast<int>(value.statistics.candidates);
    static const char* access[] = {"empty", "primary_seek", "index_seek", "primary_scan", "index_scan"};
    auto* plan = new juce::DynamicObject();
    plan->setProperty("access", access[static_cast<int>(value.plan.access)]);
    plan->setProperty("index", value.plan.index ? juce::var(juce::String(value.plan.index->value)) : juce::var());
    plan->setProperty("residualFilter", value.plan.residualFilter);
    result.plan = juce::var(plan);
    result.cursor.clear();
    if (value.next) {
        if (cursors_.size() >= kMaximumCursors) cursors_.erase(cursors_.begin());
        if (token.empty()) token = NewToken(++counter_);
        cursors_[token] = {std::move(snapshot), query, std::move(value.next), collection->name,
                           std::chrono::steady_clock::now() + kCursorLifetime};
        result.cursor = token;
    }
    return Ok();
}

Status GameDataStore::ReleaseCursor(const std::string& cursor)
{
    std::lock_guard lock(mutex_);
    cursors_.erase(cursor);
    return Ok();
}

Status GameDataStore::Referrers(const std::string& collection, const std::string& id, juce::var& out, int limit)
{
    juce::Array<juce::var> found;
    if (!schema_.Collection(collection)) return Failure("not_found", "Unknown collection \"" + collection + "\".");
    for (const auto& holder : schema_.collections) {
        for (const auto& field : holder.fields) {
            if (field.references != collection) continue;
            QuerySpec spec;
            spec.collection = holder.name;
            auto* where = new juce::DynamicObject();
            where->setProperty("op", "eq");
            where->setProperty("field", juce::String(field.name));
            where->setProperty("value", juce::String(id));
            spec.where = juce::var(where);
            spec.allowScan = true;
            spec.limit = limit;
            QueryResult result;
            if (const auto queried = Query(spec, result); !queried) return queried;
            if (!result.cursor.empty()) ReleaseCursor(result.cursor);
            for (const auto& record : *result.records.getArray()) {
                auto* item = new juce::DynamicObject();
                item->setProperty("collection", juce::String(holder.name));
                item->setProperty("field", juce::String(field.name));
                item->setProperty("id", record.getProperty("id", {}));
                found.add(juce::var(item));
            }
        }
    }
    out = found;
    return Ok();
}

Status GameDataStore::ExportDataset(juce::var& dataset)
{
    std::lock_guard lock(mutex_);
    if (!session_) return Failure("closed", "The database is closed.");
    auto snapshot = session_->OpenSnapshot();
    if (!snapshot) return FromError(snapshot.Error());
    auto* root = new juce::DynamicObject();
    root->setProperty("format", 1);
    root->setProperty("database", juce::String(schema_.name));
    root->setProperty("schemaVersion", static_cast<juce::int64>(schema_.version));
    root->setProperty("revision", static_cast<juce::int64>(snapshot.Value()->Revision().value));
    auto* collections = new juce::DynamicObject();
    for (const auto& collection : schema_.collections) {
        juce::Array<juce::var> records;
        QueryDescription query;
        query.collection = Key(collection);
        query.limit = 4096;
        for (;;) {
            auto page = snapshot.Value()->Query(query);
            if (!page) return FromError(page.Error());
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
    root->setProperty("collections", juce::var(collections));
    dataset = juce::var(root);
    return Ok();
}

Status GameDataStore::ImportDataset(const juce::var& dataset, bool replace, std::uint64_t& revision, int& count)
{
    std::lock_guard lock(mutex_);
    if (!session_) return Failure("closed", "The database is closed.");
    count = 0;
    const auto* collections = dataset.getProperty("collections", {}).getDynamicObject();
    if (!collections) return Failure("invalid_input", "A dataset needs a \"collections\" object.");
    if (const auto database = dataset.getProperty("database", {}).toString();
        database.isNotEmpty() && database.toStdString() != schema_.name)
        return Failure("invalid_input", "The dataset is for database \"" + database.toStdString() + "\", not \"" + schema_.name + "\".");
    Transaction tx;
    for (const auto& entry : collections->getProperties()) {
        const auto name = entry.name.toString().toStdString();
        const auto* spec = schema_.Collection(name);
        if (!spec) return Failure("not_found", "The dataset names unknown collection \"" + name + "\".");
        const auto* records = entry.value.getArray();
        if (!records) return Failure("invalid_input", "Collection \"" + name + "\" must be an array of records.");
        std::set<std::string> present;
        for (const auto& record : *records) {
            const auto id = record.getProperty("id", {}).toString().toStdString();
            const auto fields = record.getProperty("fields", {});
            if (!record.isObject() || !fields.isObject())
                return Failure("invalid_input", "Every record in \"" + name + "\" needs an id and a fields object.");
            if (!present.insert(id).second) return Failure("invalid_input", "Duplicate record \"" + id + "\" in \"" + name + "\".");
            if (const auto staged = Stage(tx, name, id, &fields, record.getProperty("binary", {}), WriteMode::upsert, 0, false); !staged)
                return Failure(staged.code, "Record \"" + id + "\" in \"" + name + "\": " + staged.message);
            ++count;
        }
        if (replace) {
            auto snapshot = session_->OpenSnapshot();
            if (!snapshot) return FromError(snapshot.Error());
            QueryDescription query;
            query.collection = Key(*spec);
            query.limit = 4096;
            for (;;) {
                auto page = snapshot.Value()->Query(query);
                if (!page) return FromError(page.Error());
                for (const auto& existing : page.Value().records)
                    if (!present.count(existing.id.value))
                        if (const auto staged = Stage(tx, name, existing.id.value, nullptr, {}, WriteMode::upsert, 0, true); !staged)
                            return staged;
                if (!page.Value().next) break;
                query.after = std::move(page.Value().next);
            }
        }
    }
    return CommitLocked(tx, revision);
}

Status GameDataStore::Indexes(const std::string& collection, juce::var& out)
{
    std::lock_guard lock(mutex_);
    const auto* spec = schema_.Collection(collection);
    if (!spec) return Failure("not_found", "Unknown collection \"" + collection + "\".");
    auto snapshot = session_->OpenSnapshot();
    if (!snapshot) return FromError(snapshot.Error());
    auto described = snapshot.Value()->Describe(Key(*spec));
    if (!described) return FromError(described.Error());
    juce::Array<juce::var> items;
    for (const auto& [id, definition] : described.Value().indexes) {
        auto* item = new juce::DynamicObject();
        item->setProperty("name", juce::String(id.value));
        juce::Array<juce::var> fields;
        for (const auto& field : definition.fields) fields.add(juce::String(field.value));
        item->setProperty("fields", fields);
        item->setProperty("unique", definition.unique);
        item->setProperty("version", static_cast<juce::int64>(definition.version.value));
        items.add(juce::var(item));
    }
    out = items;
    return Ok();
}

Status GameDataStore::ChangesSince(std::uint64_t after, int limit, juce::var& out)
{
    std::lock_guard lock(mutex_);
    auto page = session_->ReadChanges({after}, static_cast<std::size_t>(std::clamp(limit, 1, 256)));
    if (!page) return FromError(page.Error());
    juce::Array<juce::var> batches;
    for (const auto& batch : page.Value().batches) {
        auto* item = new juce::DynamicObject();
        item->setProperty("revision", static_cast<juce::int64>(batch.revision.value));
        juce::Array<juce::var> changes;
        for (const auto& change : batch.changes) {
            auto* entry = new juce::DynamicObject();
            entry->setProperty("kind", change.kind == MutationKind::Create ? "create" : change.kind == MutationKind::Replace ? "replace" : "erase");
            entry->setProperty("collection", juce::String(change.key.collection.collection.value));
            entry->setProperty("id", juce::String(change.key.id.value));
            changes.add(juce::var(entry));
        }
        item->setProperty("changes", changes);
        batches.add(juce::var(item));
    }
    auto* result = new juce::DynamicObject();
    result->setProperty("latestRevision", static_cast<juce::int64>(page.Value().latestRevision.value));
    result->setProperty("historyFloor", static_cast<juce::int64>(page.Value().historyFloor.value));
    result->setProperty("batches", batches);
    out = juce::var(result);
    return Ok();
}

Status MigrateRecords(GameDataStore& from, GameDataStore& to, int& copied, std::string& report)
{
    copied = 0;
    juce::var dataset;
    if (const auto exported = from.ExportDataset(dataset); !exported) return exported;
    auto* collections = dataset.getProperty("collections", {}).getDynamicObject();
    // Keep only collections and fields the new schema still declares.
    auto* kept = new juce::DynamicObject();
    for (const auto& entry : collections->getProperties()) {
        const auto* target = to.Schema().Collection(entry.name.toString().toStdString());
        if (!target) {
            report += "dropped collection " + entry.name.toString().toStdString() + "; ";
            continue;
        }
        juce::Array<juce::var> records;
        for (const auto& record : *entry.value.getArray()) {
            auto* fields = new juce::DynamicObject();
            const auto* old = record.getProperty("fields", {}).getDynamicObject();
            for (const auto& field : old->getProperties())
                if (target->Field(field.name.toString().toStdString())) fields->setProperty(field.name, field.value);
            auto* migrated = new juce::DynamicObject();
            migrated->setProperty("id", record.getProperty("id", {}));
            migrated->setProperty("fields", juce::var(fields));
            if (target->allowBinary && !record.getProperty("binary", {}).isVoid())
                migrated->setProperty("binary", record.getProperty("binary", {}));
            records.add(juce::var(migrated));
        }
        kept->setProperty(entry.name, records);
    }
    auto* converted = new juce::DynamicObject();
    converted->setProperty("format", 1);
    converted->setProperty("collections", juce::var(kept));
    std::uint64_t revision = 0;
    const auto imported = to.ImportDataset(juce::var(converted), false, revision, copied);
    if (!imported) return Failure(imported.code, "Migration to version " + std::to_string(to.Schema().version) + " failed: " + imported.message);
    return Ok();
}
} // namespace ce::gamedata
