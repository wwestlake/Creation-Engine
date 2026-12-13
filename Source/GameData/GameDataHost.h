#pragma once

#include "GameDataStore.h"

#include <atomic>
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

// How game-defined data is organised
//
//  * AUTHORED data (scope "authored": catalogs, definitions, tuning tables) belongs to the game project. Its schema and
//    its dataset are project assets in the VFS under  <game asset root>/data/<database>/  :
//        schema.json          the current schema           schema-v<N>.json   every schema version
//        data.json            the authoritative dataset (snapshot of every record)
//    The Engine keeps a managed WORKING COPY (a native persistence session on the SQLite provider) so queries, indexes
//    and transactions run natively. Edits go to the working copy and are written back to the project (debounced, and
//    on Save/close). If the working copy is lost or the project's dataset changed elsewhere, it is rebuilt from the project.
//  * RUNTIME data (scope "runtime": inventories, ownership, world-specific tables) belongs to a game WORLD INSTANCE. The same
//    schema serves any number of independent worlds. Records live in the world's own persistence session, committed in the
//    same native transaction as the world checkpoint, so recovery restores one consistent world.
//  * APPLICATION data (scope "application": player profiles, a cross-save character roster, settings, unlocks) belongs to the
//    player's installation (or a server's data directory), not to any world, save or server session. Only the schema is in
//    the project; the records live in a durable native session under  <store root>/application/<database>/  and survive
//    starting, leaving and deleting worlds and switching between local play and servers. A newer schema version migrates
//    the records in place (the previous session is kept); nothing is ever rebuilt or discarded, because there is no other
//    copy. This replaced the separate document-style ApplicationStore (Chief Engineer decision GDO1-M3): one declaration
//    mechanism and one FRust API (engine_data_*) for every kind of game data.
namespace ce::gamedata
{
// The project's logical file space, as seen by game data. Implemented over the Suite VFS project session (editor), a
// read-only game package or resources view (runtime), or memory (tests).
class GameDataVfs
{
public:
    virtual ~GameDataVfs() = default;
    virtual bool Read(const std::string& path, std::string& text) = 0;
    virtual bool Write(const std::string& path, const std::string& text, std::string& error) = 0;
    virtual std::vector<std::string> List(const std::string& prefix) = 0;
    [[nodiscard]] virtual bool Writable() const = 0;
};

class MemoryGameDataVfs final : public GameDataVfs
{
public:
    bool Read(const std::string& path, std::string& text) override;
    bool Write(const std::string& path, const std::string& text, std::string&) override;
    std::vector<std::string> List(const std::string& prefix) override;
    bool Writable() const override { return true; }
    std::map<std::string, std::string> files;
    std::mutex mutex;
};

struct GameDataLocation {
    std::string projectId;
    std::string gameId;
    std::string assetRoot;      // VFS logical root of the game, "engine/games/<id>/"
    std::string storeRoot;      // managed working storage for this project and game (a directory)
    std::string provider = "sqlite";
};

struct DatabaseInfo {
    std::string name;
    Scope scope = Scope::authored;
    std::uint64_t version = 0;
    bool open = false;
    std::uint64_t revision = 0;
    bool saved = true;          // authored: the project holds the latest records
    std::string error;
};

// Runtime databases for one world instance. Opened by the world's persistence store.
class RuntimeGameData final
{
public:
    // `schemas` are the runtime-scope schemas of the game.
    explicit RuntimeGameData(std::vector<DatabaseSchema> schemas);

    [[nodiscard]] const std::vector<DatabaseSchema>& Schemas() const noexcept { return schemas_; }
    // The collections to add to the world's native session schema.
    [[nodiscard]] persistence::SessionSchema NativeSchema() const;
    // After the world session opens, load the committed records into live in-memory stores.
    Status Attach(persistence::Session& durable);
    // Add changes made since the last durable commit to the world checkpoint transaction.
    Status CollectChanges(persistence::Transaction& transaction);
    // Call after that transaction committed.
    void Committed();
    [[nodiscard]] std::shared_ptr<GameDataStore> Store(const std::string& database) const;
    [[nodiscard]] std::vector<std::string> Names() const;
    [[nodiscard]] bool HasPendingChanges() const;

private:
    struct Live {
        DatabaseSchema schema;
        std::shared_ptr<GameDataStore> store;
        std::uint64_t flushed = 0;
        std::uint64_t collected = 0;
    };
    std::vector<DatabaseSchema> schemas_;
    std::map<std::string, Live> live_;
    mutable std::mutex mutex_;
};

class GameDataHost final
{
public:
    GameDataHost(GameDataLocation location, std::shared_ptr<GameDataVfs> vfs);
    ~GameDataHost();

    // Discover the project's databases and open the authored ones (building or migrating working copies as needed).
    // A database that cannot open is reported in Databases() and does not stop the others.
    Status Open();
    void Close();

    [[nodiscard]] std::vector<DatabaseInfo> Databases() const;
    [[nodiscard]] std::shared_ptr<GameDataStore> Store(const std::string& database) const;
    [[nodiscard]] const GameDataLocation& Location() const noexcept { return location_; }

    // Schema management. Both write to the project, so the project must be writable.
    Status CreateDatabase(const DatabaseSchema& schema);
    // Install a new version of an existing database's schema: records are migrated into a new session.
    Status UpdateSchema(const DatabaseSchema& next, std::string& report);
    [[nodiscard]] Status ReadSchema(const std::string& database, DatabaseSchema& schema) const;
    // All schemas found in the project, of one scope.
    [[nodiscard]] std::vector<DatabaseSchema> Schemas(Scope scope) const;

    // Write the authoritative dataset of an authored database (or all of them) to the project now.
    Status Save(const std::string& database = {});

    // Runtime databases of a running world, made discoverable alongside the authored ones.
    void AttachRuntime(std::shared_ptr<RuntimeGameData> runtime);
    [[nodiscard]] std::shared_ptr<RuntimeGameData> Runtime() const;

    // Seconds the project's dataset lags behind an edit (default 1.5).
    void SetSaveDelay(double seconds) { saveDelay_ = seconds; }

private:
    struct Authored {
        DatabaseSchema schema;
        std::shared_ptr<persistence::StorageProvider> provider;
        std::shared_ptr<GameDataStore> store;
        std::string directory;
        std::string session;
        std::uint64_t savedRevision = 0;
        std::uint64_t seenRevision = 0;
        std::chrono::steady_clock::time_point seenAt;
        std::string error;
    };

    [[nodiscard]] std::string DataPath(const std::string& database, const char* leaf) const;
    Status OpenOne(const DatabaseSchema& schema, Authored& out);
    Status OpenApplicationOne(const DatabaseSchema& schema, Authored& out);
    Status SaveLocked(Authored& database);
    void WriteState(const Authored& database, const std::string& dataText) const;
    void Saver();

    GameDataLocation location_;
    std::shared_ptr<GameDataVfs> vfs_;
    mutable std::mutex mutex_;
    std::map<std::string, Authored> authored_;
    std::map<std::string, Authored> application_;   // scope "application"; savedRevision is unused
    std::map<std::string, std::string> failed_;
    std::shared_ptr<RuntimeGameData> runtime_;
    std::thread saver_;
    std::condition_variable wake_;
    std::atomic<bool> stopping_{false};
    double saveDelay_ = 1.5;
};
} // namespace ce::gamedata
