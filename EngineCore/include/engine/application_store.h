#pragma once

// Application-level persistence (Chief Engineer decision GDO1-M3, 5 Dec 2026).
//
// A game keeps data that belongs to the player's installation rather than to any world, save or server: player profiles, a
// cross-save character roster, settings, unlocks. The ApplicationStore is that store. It opens its own persistence session,
// separate from every world session (GameplayStore), on whatever provider the host chooses (memory, SQLite, RocksDB), so it
// survives starting, leaving and deleting worlds and switching between local play and servers.
//
// The Engine defines no game data. The game owns its schema in two ways, which can be mixed:
//   - Documents: named collections of records, each an id and a text payload (typically JSON) with a record version for
//     optimistic concurrency. This is what FRust uses (engine_app_* host functions).
//   - Typed collections: the game passes its own persistence::SessionSchema (namespaces, fields, indexes) and uses the full
//     persistence API (transactions, indexed queries, change journal) through Session().
// The namespace "engine.application" is reserved for the document store.
#include "engine/persistence.h"

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ce::persistence
{
struct ApplicationDocument {
    std::string collection;
    std::string id;
    std::string text;
    RecordVersion version;
};

struct ApplicationStoreOptions {
    std::string applicationId;  // the game's application id; names the session
    SessionSchema gameSchema;   // optional typed collections owned by the game
    bool durable = true;        // require a durable provider (false only for tests and the memory provider)
};

class ApplicationStore final
{
public:
    // Limits for documents.
    static constexpr std::size_t maximumNameBytes = 128;          // collection and id
    static constexpr std::size_t maximumTextBytes = 4u << 20;     // one document's payload
    static constexpr std::size_t maximumListPage = 1000;

    static Result<std::unique_ptr<ApplicationStore>> Open(std::shared_ptr<StorageProvider> provider, ApplicationStoreOptions options);
    ~ApplicationStore();
    ApplicationStore(const ApplicationStore&) = delete;
    ApplicationStore& operator=(const ApplicationStore&) = delete;

    // Documents.
    Result<std::optional<ApplicationDocument>> Get(const std::string& collection, const std::string& id) const;
    // Creates or replaces. With `expected`, the write is refused (VersionConflict) unless the stored version matches; an
    // expected version of 0 means "must not exist yet".
    Result<RecordVersion> Put(const std::string& collection, const std::string& id, const std::string& text,
                              std::optional<RecordVersion> expected = std::nullopt);
    // Erasing a missing document succeeds.
    Status Erase(const std::string& collection, const std::string& id);
    // Ids in a collection, ascending, strictly after `after`, at most `limit`.
    Result<std::vector<std::string>> List(const std::string& collection, const std::string& after = {}, std::size_t limit = 100) const;

    // The session for the game's typed collections (and, read-only by convention, the document collection).
    Session& TypedSession() noexcept { return *session_; }
    const std::string& ApplicationId() const noexcept { return applicationId_; }

    Status Close();

    static const CollectionKey& DocumentCollection();
    static bool ValidName(const std::string& name);

private:
    ApplicationStore(std::shared_ptr<StorageProvider> provider, std::unique_ptr<Session> session, std::string applicationId);
    std::shared_ptr<StorageProvider> provider_;
    std::unique_ptr<Session> session_;
    std::string applicationId_;
};
} // namespace ce::persistence
