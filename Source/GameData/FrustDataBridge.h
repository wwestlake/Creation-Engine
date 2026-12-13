#pragma once

#include "Frust/DataBridge.h"
#include "GameDataHost.h"

#include <functional>
#include <map>
#include <memory>
#include <mutex>

namespace ce::gamedata
{
// The FRust-facing view of the game's databases. Authority-side only: a server or local authority installs it; a
// presentation client gets none, so client scripts cannot read or change persistent state (they read replicated values).
class FrustDataBridge final : public frust::DataBridge
{
public:
    // `allowSchemaChanges` authorizes Define(); gameplay scripts normally cannot change schemas.
    FrustDataBridge(std::function<std::shared_ptr<GameDataHost>()> host, bool allowSchemaChanges);

    std::string Databases() override;
    std::string Schema(const std::string& database) override;
    bool Define(const std::string& schemaJson) override;
    std::int64_t Begin(const std::string& database) override;
    bool Commit(const std::string& database, std::int64_t transaction) override;
    bool Rollback(const std::string& database, std::int64_t transaction) override;
    std::int64_t NewRecord() override;
    bool SetInt(std::int64_t record, const std::string& field, std::int64_t value) override;
    bool SetReal(std::int64_t record, const std::string& field, double value) override;
    bool SetBool(std::int64_t record, const std::string& field, bool value) override;
    bool SetText(std::int64_t record, const std::string& field, const std::string& value) override;
    bool SetNull(std::int64_t record, const std::string& field) override;
    bool Put(const std::string& database, const std::string& collection, const std::string& id, std::int64_t record,
             std::int64_t mode, std::int64_t transaction) override;
    std::int64_t Get(const std::string& database, const std::string& collection, const std::string& id, std::int64_t transaction) override;
    bool Erase(const std::string& database, const std::string& collection, const std::string& id, std::int64_t transaction) override;
    bool Has(std::int64_t record, const std::string& field) override;
    bool IsNull(std::int64_t record, const std::string& field) override;
    std::int64_t Int(std::int64_t record, const std::string& field) override;
    double Real(std::int64_t record, const std::string& field) override;
    bool Bool(std::int64_t record, const std::string& field) override;
    std::string Text(std::int64_t record, const std::string& field) override;
    std::string Id(std::int64_t record) override;
    std::int64_t Version(std::int64_t record) override;
    std::int64_t Query(const std::string& database, const std::string& collection, const std::string& whereJson,
                       const std::string& index, std::int64_t limit) override;
    std::int64_t Count(std::int64_t cursor) override;
    std::int64_t Item(std::int64_t cursor, std::int64_t index) override;
    bool More(std::int64_t cursor) override;
    bool Advance(std::int64_t cursor) override;
    void Close(std::int64_t handle) override;
    std::string Status() override;
    void EndScope() override;

private:
    struct Handle {
        enum class Kind { builder, reader, cursor } kind = Kind::builder;
        juce::var data;                    // builder: the fields object; reader: the record; cursor: the page's records
        std::shared_ptr<GameDataStore> store;
        QuerySpec spec;
        std::string cursor;
    };
    struct Transaction {
        std::shared_ptr<GameDataStore> store;
        std::string token;
    };
    std::shared_ptr<GameDataStore> Open(const std::string& database);
    std::int64_t Add(Handle handle);
    Handle* Find(std::int64_t handle, Handle::Kind kind);
    bool Fail(const gamedata::Status& status);
    bool Reject(const char* code, const std::string& message);
    juce::var Field(std::int64_t record, const std::string& field, bool& present);
    bool Set(std::int64_t record, const std::string& field, juce::var value);
    std::string TransactionToken(const std::shared_ptr<GameDataStore>& store, std::int64_t transaction, bool& ok);

    std::function<std::shared_ptr<GameDataHost>()> host_;
    bool allowSchemaChanges_;
    std::map<std::int64_t, Handle> handles_;
    std::map<std::int64_t, Transaction> transactions_;
    std::int64_t next_ = 1;
    std::string status_;
    std::mutex mutex_;
};
} // namespace ce::gamedata
