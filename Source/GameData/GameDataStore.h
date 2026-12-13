#pragma once

#include "GameDataSchema.h"

#include "engine/persistence.h"
#include "engine/persistence_query.h"

#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace ce::gamedata
{
// Every operation reports a stable code ("invalid_input", "not_found", "conflict", "constraint", "limit", "storage", ...)
// and a message suitable for a developer or an agent.
struct Status {
    bool ok = true;
    std::string code;
    std::string message;
    explicit operator bool() const noexcept { return ok; }
};
[[nodiscard]] Status Ok();
[[nodiscard]] Status Failure(std::string code, std::string message);

enum class WriteMode { create, replace, upsert };

struct QuerySpec {
    std::string collection;
    // Portable predicate: {"op":"and","children":[...]} or {"op":"eq","field":"class","value":"mineral"}.
    // Operators: and, or, not, eq, ne, lt, le, gt, ge, isNull, isMissing, isPresent. Field "$id" is the record ID.
    juce::var where;
    std::string index;           // force a secondary index
    bool primaryOnly = false;    // force record-ID order
    bool descending = false;
    bool allowScan = false;      // permit a scan when no index serves the predicate
    int limit = 100;
    std::string cursor;          // continue a previous result
};

struct QueryResult {
    juce::var records;           // array of {id, version, fields, binary?}
    juce::var plan;              // {access, index, residualFilter, ...}
    std::string cursor;          // empty when there is no more
    int candidates = 0;
};

// One game-defined database: a schema plus a native persistence session. It is general purpose; nothing in it knows
// about any particular game's data.
class GameDataStore final
{
public:
    GameDataStore(DatabaseSchema schema, std::shared_ptr<persistence::Session> session,
                  std::shared_ptr<persistence::StorageProvider> owner);
    ~GameDataStore();

    [[nodiscard]] const DatabaseSchema& Schema() const noexcept { return schema_; }
    [[nodiscard]] persistence::Session& NativeSession() const noexcept { return *session_; }
    [[nodiscard]] std::uint64_t Revision() const;

    // Single operations commit immediately unless a transaction token is supplied.
    Status Get(const std::string& collection, const std::string& id, juce::var& record, const std::string& tx = {});
    Status Put(const std::string& collection, const std::string& id, const juce::var& fields, WriteMode mode,
               const juce::var& binary = {}, std::uint64_t expectedVersion = 0, const std::string& tx = {});
    Status Erase(const std::string& collection, const std::string& id, std::uint64_t expectedVersion = 0,
                 const std::string& tx = {});
    Status Query(const QuerySpec& spec, QueryResult& result);
    Status ReleaseCursor(const std::string& cursor);
    Status Count(const std::string& collection, std::uint64_t& count);

    // Records in other collections whose reference fields name this record.
    Status Referrers(const std::string& collection, const std::string& id, juce::var& out, int limit = 100);

    // Transactions stage validated writes and commit them as one native transaction (or discard them).
    Status Begin(std::string& tx);
    Status Commit(const std::string& tx, std::uint64_t& revision);
    Status Rollback(const std::string& tx);

    // Bulk: {"format":1,"database":..,"collections":{"c":[{"id":..,"fields":{..},"binary":..}]}}. Import is one
    // transaction. "replace" removes records of the named collections that the dataset does not contain.
    Status ExportDataset(juce::var& dataset);
    Status ImportDataset(const juce::var& dataset, bool replace, std::uint64_t& revision, int& records);

    // Native index inspection (for tools).
    Status Indexes(const std::string& collection, juce::var& out);
    Status ChangesSince(std::uint64_t after, int limit, juce::var& out);

    Status Close();

private:
    struct Staged {
        persistence::RecordKey key;
        bool erase = false;
        persistence::RecordData data;
        bool baseExists = false;
        persistence::RecordVersion baseVersion;
        std::uint64_t expectedVersion = 0;
        WriteMode mode = WriteMode::upsert;
    };
    struct Transaction {
        std::map<persistence::RecordKey, Staged> staged;
        std::chrono::steady_clock::time_point created;
    };
    struct CursorEntry {
        std::unique_ptr<persistence::ReadSnapshot> snapshot;
        persistence::PortableQuery query;
        std::optional<persistence::PortableCursor> cursor;
        std::string collection;
        std::chrono::steady_clock::time_point expires;
    };

    persistence::CollectionKey Key(const CollectionSpec& collection) const;
    Status Stage(Transaction& tx, const std::string& collection, const std::string& id, const juce::var* fields,
                 const juce::var& binary, WriteMode mode, std::uint64_t expectedVersion, bool erase);
    Status CommitLocked(Transaction& tx, std::uint64_t& revision);
    Status CheckReferences(const Transaction& tx);
    Status ReadCommitted(const persistence::RecordKey& key, std::optional<persistence::Record>& record);
    Status BuildPredicate(const CollectionSpec& collection, const juce::var& node, persistence::Predicate& out, int depth);
    void ExpireCursors();

    DatabaseSchema schema_;
    std::shared_ptr<persistence::StorageProvider> owner_;
    std::shared_ptr<persistence::Session> session_;
    mutable std::mutex mutex_;
    std::map<std::string, Transaction> transactions_;
    std::map<std::string, CursorEntry> cursors_;
    std::uint64_t counter_ = 0;
};

// Open a provider ("memory", "sqlite" or "rocksdb"; durable kinds need a directory).
Status OpenProvider(const std::string& kind, const std::string& directory,
                    std::shared_ptr<persistence::StorageProvider>& provider);

// The policy used for game-defined sessions (large transactions for bulk import, a long change journal).
[[nodiscard]] persistence::PersistencePolicy GameDataPolicy();

// Open (or create) the session for `schema` under `sessionId`.
Status OpenStore(const std::shared_ptr<persistence::StorageProvider>& provider, const std::string& sessionId,
                 const DatabaseSchema& schema, bool durable, std::shared_ptr<GameDataStore>& store);

// Copy every record of `from` (old schema) into `to` (new schema): fields no longer declared are dropped, new fields
// take their defaults, removed collections are not copied. Fails, changing nothing, if a record no longer validates.
Status MigrateRecords(GameDataStore& from, GameDataStore& to, int& copied, std::string& report);
} // namespace ce::gamedata
