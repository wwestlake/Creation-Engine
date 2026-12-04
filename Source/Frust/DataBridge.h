#pragma once

#include <cstdint>
#include <string>

namespace ce::frust
{
// What an FRust script can do with game-defined databases (engine_data_* host functions). Plain types only, so the FRust
// host needs no knowledge of the persistence layer; the implementation lives with the game data library
// (GameData/FrustDataBridge.h). Handles are small integers valid until the current script callback returns (or Close).
// Every call that can fail records its outcome; Status() is empty after a success and "code: message" after a failure.
class DataBridge
{
public:
    virtual ~DataBridge() = default;
    // Discovery. Both return JSON text.
    virtual std::string Databases() = 0;
    virtual std::string Schema(const std::string& database) = 0;
    // Define a database from a schema document (or install a higher version). Refused unless the host authorizes it.
    virtual bool Define(const std::string& schemaJson) = 0;

    virtual std::int64_t Begin(const std::string& database) = 0;                      // transaction id, 0 on failure
    virtual bool Commit(const std::string& database, std::int64_t transaction) = 0;
    virtual bool Rollback(const std::string& database, std::int64_t transaction) = 0;

    // Records. `transaction` 0 means commit immediately. Put modes: 0 create, 1 replace, 2 upsert.
    virtual std::int64_t NewRecord() = 0;
    virtual bool SetInt(std::int64_t record, const std::string& field, std::int64_t value) = 0;
    virtual bool SetReal(std::int64_t record, const std::string& field, double value) = 0;
    virtual bool SetBool(std::int64_t record, const std::string& field, bool value) = 0;
    virtual bool SetText(std::int64_t record, const std::string& field, const std::string& value) = 0;
    virtual bool SetNull(std::int64_t record, const std::string& field) = 0;
    virtual bool Put(const std::string& database, const std::string& collection, const std::string& id, std::int64_t record,
                     std::int64_t mode, std::int64_t transaction) = 0;
    virtual std::int64_t Get(const std::string& database, const std::string& collection, const std::string& id,
                             std::int64_t transaction) = 0;   // record handle, 0 when absent
    virtual bool Erase(const std::string& database, const std::string& collection, const std::string& id, std::int64_t transaction) = 0;

    virtual bool Has(std::int64_t record, const std::string& field) = 0;
    virtual bool IsNull(std::int64_t record, const std::string& field) = 0;
    virtual std::int64_t Int(std::int64_t record, const std::string& field) = 0;
    virtual double Real(std::int64_t record, const std::string& field) = 0;
    virtual bool Bool(std::int64_t record, const std::string& field) = 0;
    virtual std::string Text(std::int64_t record, const std::string& field) = 0;
    virtual std::string Id(std::int64_t record) = 0;
    virtual std::int64_t Version(std::int64_t record) = 0;

    // Queries return pages. `whereJson` is the portable predicate (empty = all). Item i of the current page is a record handle.
    virtual std::int64_t Query(const std::string& database, const std::string& collection, const std::string& whereJson,
                               const std::string& index, std::int64_t limit) = 0;
    virtual std::int64_t Count(std::int64_t cursor) = 0;
    virtual std::int64_t Item(std::int64_t cursor, std::int64_t index) = 0;
    virtual bool More(std::int64_t cursor) = 0;
    virtual bool Advance(std::int64_t cursor) = 0;

    virtual void Close(std::int64_t handle) = 0;
    virtual std::string Status() = 0;
    // Called when the outermost script callback returns: releases every handle and uncommitted transaction of the callback.
    virtual void EndScope() = 0;
};
} // namespace ce::frust
