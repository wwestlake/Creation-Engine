#include "FrustDataBridge.h"

namespace ce::gamedata
{
namespace
{
constexpr std::size_t kMaximumHandles = 512;
constexpr std::size_t kMaximumOpenTransactions = 8;

std::string Join(const Status& status) { return status.code + ": " + status.message; }
} // namespace

FrustDataBridge::FrustDataBridge(std::function<std::shared_ptr<GameDataHost>()> host, bool allowSchemaChanges)
    : host_(std::move(host)), allowSchemaChanges_(allowSchemaChanges) {}

bool FrustDataBridge::Fail(const gamedata::Status& status)
{
    status_ = Join(status);
    return false;
}

bool FrustDataBridge::Reject(const char* code, const std::string& message)
{
    status_ = std::string(code) + ": " + message;
    return false;
}

std::shared_ptr<GameDataStore> FrustDataBridge::Open(const std::string& database)
{
    const auto host = host_ ? host_() : nullptr;
    if (!host) { Reject("unsupported", "No game data is open."); return nullptr; }
    const auto store = host->Store(database);
    if (!store) Reject("not_found", "No open database \"" + database + "\".");
    return store;
}

std::int64_t FrustDataBridge::Add(Handle handle)
{
    if (handles_.size() >= kMaximumHandles) { Reject("limit", "Too many open data handles in one callback."); return 0; }
    const auto id = next_++;
    handles_.emplace(id, std::move(handle));
    return id;
}

FrustDataBridge::Handle* FrustDataBridge::Find(std::int64_t handle, Handle::Kind kind)
{
    const auto found = handles_.find(handle);
    if (found == handles_.end() || found->second.kind != kind) { Reject("invalid_input", "Unknown data handle."); return nullptr; }
    return &found->second;
}

std::string FrustDataBridge::Databases()
{
    std::lock_guard lock(mutex_);
    status_.clear();
    const auto host = host_ ? host_() : nullptr;
    juce::Array<juce::var> names;
    if (host)
        for (const auto& info : host->Databases())
            if (info.open) names.add(juce::String(info.name));
    return juce::JSON::toString(juce::var(names), true).toStdString();
}

std::string FrustDataBridge::Schema(const std::string& database)
{
    std::lock_guard lock(mutex_);
    status_.clear();
    const auto store = Open(database);
    return store ? juce::JSON::toString(SchemaToJson(store->Schema()), true).toStdString() : std::string();
}

bool FrustDataBridge::Define(const std::string& schemaJson)
{
    std::lock_guard lock(mutex_);
    status_.clear();
    if (!allowSchemaChanges_) return Reject("forbidden", "Schema changes are not authorized for scripts in this host.");
    const auto host = host_ ? host_() : nullptr;
    if (!host) return Reject("unsupported", "No game data is open.");
    DatabaseSchema schema;
    std::string error;
    if (!ParseSchemaText(juce::String::fromUTF8(schemaJson.data(), static_cast<int>(schemaJson.size())), schema, error))
        return Reject("invalid_input", error);
    DatabaseSchema existing;
    if (host->ReadSchema(schema.name, existing)) {
        std::string report;
        if (const auto updated = host->UpdateSchema(schema, report); !updated) return Fail(updated);
        return true;
    }
    if (const auto created = host->CreateDatabase(schema); !created) return Fail(created);
    return true;
}

std::int64_t FrustDataBridge::Begin(const std::string& database)
{
    std::lock_guard lock(mutex_);
    status_.clear();
    const auto store = Open(database);
    if (!store) return 0;
    if (transactions_.size() >= kMaximumOpenTransactions) { Reject("limit", "Too many open transactions."); return 0; }
    std::string token;
    if (const auto begun = store->Begin(token); !begun) { Fail(begun); return 0; }
    const auto id = next_++;
    transactions_[id] = {store, token};
    return id;
}

std::string FrustDataBridge::TransactionToken(const std::shared_ptr<GameDataStore>& store, std::int64_t transaction, bool& ok)
{
    ok = true;
    if (transaction == 0) return {};
    const auto found = transactions_.find(transaction);
    if (found == transactions_.end() || found->second.store != store) { ok = false; Reject("not_found", "Unknown transaction for this database."); return {}; }
    return found->second.token;
}

bool FrustDataBridge::Commit(const std::string& database, std::int64_t transaction)
{
    std::lock_guard lock(mutex_);
    status_.clear();
    const auto store = Open(database);
    if (!store) return false;
    bool ok = true;
    const auto token = TransactionToken(store, transaction, ok);
    if (!ok || token.empty()) return ok ? Reject("invalid_input", "A transaction id is required.") : false;
    transactions_.erase(transaction);
    std::uint64_t revision = 0;
    if (const auto committed = store->Commit(token, revision); !committed) return Fail(committed);
    return true;
}

bool FrustDataBridge::Rollback(const std::string& database, std::int64_t transaction)
{
    std::lock_guard lock(mutex_);
    status_.clear();
    const auto store = Open(database);
    if (!store) return false;
    bool ok = true;
    const auto token = TransactionToken(store, transaction, ok);
    if (!ok || token.empty()) return ok ? Reject("invalid_input", "A transaction id is required.") : false;
    transactions_.erase(transaction);
    if (const auto rolled = store->Rollback(token); !rolled) return Fail(rolled);
    return true;
}

std::int64_t FrustDataBridge::NewRecord()
{
    std::lock_guard lock(mutex_);
    status_.clear();
    Handle handle;
    handle.kind = Handle::Kind::builder;
    handle.data = juce::var(new juce::DynamicObject());
    return Add(std::move(handle));
}

bool FrustDataBridge::Set(std::int64_t record, const std::string& field, juce::var value)
{
    std::lock_guard lock(mutex_);
    status_.clear();
    auto* handle = Find(record, Handle::Kind::builder);
    if (!handle) return false;
    handle->data.getDynamicObject()->setProperty(juce::Identifier(juce::String(field)), std::move(value));
    return true;
}

bool FrustDataBridge::SetInt(std::int64_t record, const std::string& field, std::int64_t value) { return Set(record, field, juce::var(static_cast<juce::int64>(value))); }
bool FrustDataBridge::SetReal(std::int64_t record, const std::string& field, double value) { return Set(record, field, juce::var(value)); }
bool FrustDataBridge::SetBool(std::int64_t record, const std::string& field, bool value) { return Set(record, field, juce::var(value)); }
bool FrustDataBridge::SetText(std::int64_t record, const std::string& field, const std::string& value)
{
    return Set(record, field, juce::var(juce::String::fromUTF8(value.data(), static_cast<int>(value.size()))));
}
bool FrustDataBridge::SetNull(std::int64_t record, const std::string& field) { return Set(record, field, juce::var()); }

bool FrustDataBridge::Put(const std::string& database, const std::string& collection, const std::string& id, std::int64_t record,
                          std::int64_t mode, std::int64_t transaction)
{
    std::lock_guard lock(mutex_);
    status_.clear();
    const auto store = Open(database);
    if (!store) return false;
    auto* handle = Find(record, Handle::Kind::builder);
    if (!handle) return false;
    if (mode < 0 || mode > 2) return Reject("invalid_input", "Put mode is 0 (create), 1 (replace) or 2 (upsert).");
    bool ok = true;
    const auto token = TransactionToken(store, transaction, ok);
    if (!ok) return false;
    const auto writeMode = mode == 0 ? WriteMode::create : mode == 1 ? WriteMode::replace : WriteMode::upsert;
    if (const auto put = store->Put(collection, id, handle->data, writeMode, {}, 0, token); !put) return Fail(put);
    return true;
}

std::int64_t FrustDataBridge::Get(const std::string& database, const std::string& collection, const std::string& id, std::int64_t transaction)
{
    std::lock_guard lock(mutex_);
    status_.clear();
    const auto store = Open(database);
    if (!store) return 0;
    bool ok = true;
    const auto token = TransactionToken(store, transaction, ok);
    if (!ok) return 0;
    juce::var record;
    if (const auto got = store->Get(collection, id, record, token); !got) {
        if (got.code != "not_found") Fail(got);   // absent is not an error
        return 0;
    }
    if (record.isVoid()) return 0;   // absent
    Handle handle;
    handle.kind = Handle::Kind::reader;
    handle.data = record;
    return Add(std::move(handle));
}

bool FrustDataBridge::Erase(const std::string& database, const std::string& collection, const std::string& id, std::int64_t transaction)
{
    std::lock_guard lock(mutex_);
    status_.clear();
    const auto store = Open(database);
    if (!store) return false;
    bool ok = true;
    const auto token = TransactionToken(store, transaction, ok);
    if (!ok) return false;
    if (const auto erased = store->Erase(collection, id, 0, token); !erased) return Fail(erased);
    return true;
}

juce::var FrustDataBridge::Field(std::int64_t record, const std::string& field, bool& present)
{
    present = false;
    const auto found = handles_.find(record);
    if (found == handles_.end() || found->second.kind != Handle::Kind::reader) { Reject("invalid_input", "Unknown record handle."); return {}; }
    const auto* fields = found->second.data.getProperty("fields", {}).getDynamicObject();
    if (!fields || !fields->hasProperty(juce::Identifier(juce::String(field)))) return {};
    present = true;
    return fields->getProperty(juce::Identifier(juce::String(field)));
}

bool FrustDataBridge::Has(std::int64_t record, const std::string& field)
{
    std::lock_guard lock(mutex_);
    status_.clear();
    bool present = false;
    Field(record, field, present);
    return present;
}
bool FrustDataBridge::IsNull(std::int64_t record, const std::string& field)
{
    std::lock_guard lock(mutex_);
    status_.clear();
    bool present = false;
    const auto value = Field(record, field, present);
    return present && value.isVoid();
}
std::int64_t FrustDataBridge::Int(std::int64_t record, const std::string& field)
{
    std::lock_guard lock(mutex_);
    status_.clear();
    bool present = false;
    const auto value = Field(record, field, present);
    return present ? static_cast<std::int64_t>(static_cast<juce::int64>(value)) : 0;
}
double FrustDataBridge::Real(std::int64_t record, const std::string& field)
{
    std::lock_guard lock(mutex_);
    status_.clear();
    bool present = false;
    const auto value = Field(record, field, present);
    return present ? static_cast<double>(value) : 0.0;
}
bool FrustDataBridge::Bool(std::int64_t record, const std::string& field)
{
    std::lock_guard lock(mutex_);
    status_.clear();
    bool present = false;
    const auto value = Field(record, field, present);
    return present && static_cast<bool>(value);
}
std::string FrustDataBridge::Text(std::int64_t record, const std::string& field)
{
    std::lock_guard lock(mutex_);
    status_.clear();
    bool present = false;
    const auto value = Field(record, field, present);
    return present ? value.toString().toStdString() : std::string();
}
std::string FrustDataBridge::Id(std::int64_t record)
{
    std::lock_guard lock(mutex_);
    status_.clear();
    const auto* handle = Find(record, Handle::Kind::reader);
    return handle ? handle->data.getProperty("id", {}).toString().toStdString() : std::string();
}
std::int64_t FrustDataBridge::Version(std::int64_t record)
{
    std::lock_guard lock(mutex_);
    status_.clear();
    const auto* handle = Find(record, Handle::Kind::reader);
    return handle ? static_cast<std::int64_t>(static_cast<juce::int64>(handle->data.getProperty("version", 0))) : 0;
}

std::int64_t FrustDataBridge::Query(const std::string& database, const std::string& collection, const std::string& whereJson,
                                    const std::string& index, std::int64_t limit)
{
    std::lock_guard lock(mutex_);
    status_.clear();
    const auto store = Open(database);
    if (!store) return 0;
    Handle handle;
    handle.kind = Handle::Kind::cursor;
    handle.store = store;
    handle.spec.collection = collection;
    handle.spec.index = index;
    handle.spec.limit = static_cast<int>(std::clamp<std::int64_t>(limit <= 0 ? 100 : limit, 1, 1000));
    handle.spec.allowScan = whereJson.empty();   // listing a whole collection is allowed; a filter must use an index
    if (!whereJson.empty()) {
        if (juce::JSON::parse(juce::String::fromUTF8(whereJson.data(), static_cast<int>(whereJson.size())), handle.spec.where).failed()) {
            Reject("invalid_input", "The predicate is not valid JSON.");
            return 0;
        }
    }
    QueryResult result;
    if (const auto queried = store->Query(handle.spec, result); !queried) { Fail(queried); return 0; }
    handle.data = result.records;
    handle.cursor = result.cursor;
    return Add(std::move(handle));
}

std::int64_t FrustDataBridge::Count(std::int64_t cursor)
{
    std::lock_guard lock(mutex_);
    status_.clear();
    const auto* handle = Find(cursor, Handle::Kind::cursor);
    return handle && handle->data.getArray() ? handle->data.getArray()->size() : 0;
}

std::int64_t FrustDataBridge::Item(std::int64_t cursor, std::int64_t index)
{
    std::lock_guard lock(mutex_);
    status_.clear();
    auto* handle = Find(cursor, Handle::Kind::cursor);
    if (!handle) return 0;
    const auto* items = handle->data.getArray();
    if (!items || index < 0 || index >= items->size()) { Reject("invalid_input", "Item index out of range."); return 0; }
    Handle record;
    record.kind = Handle::Kind::reader;
    record.data = items->getReference(static_cast<int>(index));
    return Add(std::move(record));
}

bool FrustDataBridge::More(std::int64_t cursor)
{
    std::lock_guard lock(mutex_);
    status_.clear();
    const auto* handle = Find(cursor, Handle::Kind::cursor);
    return handle && !handle->cursor.empty();
}

bool FrustDataBridge::Advance(std::int64_t cursor)
{
    std::lock_guard lock(mutex_);
    status_.clear();
    auto* handle = Find(cursor, Handle::Kind::cursor);
    if (!handle) return false;
    if (handle->cursor.empty()) return false;
    QuerySpec next;
    next.collection = handle->spec.collection;
    next.cursor = handle->cursor;
    next.limit = handle->spec.limit;
    QueryResult result;
    if (const auto queried = handle->store->Query(next, result); !queried) return Fail(queried);
    handle->data = result.records;
    handle->cursor = result.cursor;
    return true;
}

void FrustDataBridge::Close(std::int64_t handle)
{
    std::lock_guard lock(mutex_);
    status_.clear();
    if (const auto found = handles_.find(handle); found != handles_.end()) {
        if (found->second.kind == Handle::Kind::cursor && found->second.store && !found->second.cursor.empty())
            found->second.store->ReleaseCursor(found->second.cursor);
        handles_.erase(found);
    }
}

std::string FrustDataBridge::Status()
{
    std::lock_guard lock(mutex_);
    return status_;
}

void FrustDataBridge::EndScope()
{
    std::lock_guard lock(mutex_);
    // A transaction left open by a callback is rolled back: persistent state changes only through an explicit commit.
    for (auto& [id, transaction] : transactions_) transaction.store->Rollback(transaction.token);
    transactions_.clear();
    for (auto& [id, handle] : handles_)
        if (handle.kind == Handle::Kind::cursor && handle.store && !handle.cursor.empty()) handle.store->ReleaseCursor(handle.cursor);
    handles_.clear();
}
} // namespace ce::gamedata
