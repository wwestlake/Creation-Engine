#include "GameDataCommands.h"

#include "Json.h"

namespace ce::developer
{
using namespace gamedata;

namespace
{
Value Type(const char* type) { return Object({{"type", type}}); }
Value Any() { return Object({{"type", "any"}}); }
Value Name() { return Object({{"type", "string"}, {"pattern", "^[a-z][a-z0-9_]{0,63}$"}}); }
Value Text(int maxLength) { return Object({{"type", "string"}, {"minLength", 1}, {"maxLength", maxLength}}); }
Value Decimal() { return Object({{"type", "string"}, {"pattern", "^(0|[1-9][0-9]{0,19})$"}}); }
Value Token() { return Object({{"type", "string"}, {"pattern", "^[a-fA-F0-9]{32}$"}}); }
Value Struct(std::initializer_list<std::pair<const char*, Value>> fields, std::initializer_list<Value> required)
{
    return Object({{"type", "object"}, {"properties", Object(fields)}, {"required", Array(required)},
                   {"additionalProperties", false}});
}

[[noreturn]] void Throw(const Status& status)
{
    const char* code = "internal";
    int http = 500;
    if (status.code == "invalid_input") { code = "invalid_input"; http = 400; }
    else if (status.code == "not_found") { code = "not_found"; http = 404; }
    else if (status.code == "conflict") { code = "conflict"; http = 409; }
    else if (status.code == "constraint") { code = "constraint_violation"; http = 409; }
    else if (status.code == "limit") { code = "resource_limit"; http = 429; }
    else if (status.code == "forbidden") { code = "forbidden"; http = 403; }
    else if (status.code == "scan_required") { code = "scan_required"; http = 400; }
    else if (status.code == "timeout") { code = "timeout"; http = 408; }
    else if (status.code == "closed") { code = "conflict"; http = 409; }
    else if (status.code == "storage") { code = "storage_failure"; http = 500; }
    throw Failure{code, status.message, http, {}};
}
void Check(const Status& status) { if (!status) Throw(status); }

std::string Str(const Value& arguments, const char* name) { return Get(arguments, name).toString().toStdString(); }

std::uint64_t Version(const Value& arguments, const char* name)
{
    const auto value = Get(arguments, name);
    return value.isVoid() ? 0 : ParseDecimal<std::uint64_t>(value);
}

const char* ScopeName(Scope scope) { return scope == Scope::authored ? "authored" : scope == Scope::runtime ? "runtime" : "application"; }

} // namespace

void GameDataCommands::SetProvider(GameDataProvider provider)
{
    std::lock_guard lock(mutex_);
    provider_ = std::move(provider);
}

bool GameDataCommands::Available() const
{
    std::lock_guard lock(mutex_);
    return provider_ && provider_() != nullptr;
}

const char* GameDataCommands::Describe(GameDataAction action)
{
    switch (action) {
        case GameDataAction::sessions: return "Lists the named persistence sessions available: every game-defined database (authored and runtime) with its scope, version and revision.";
        case GameDataAction::databases: return "Lists the game's databases, their scope (authored or runtime), schema version, open state and revision.";
        case GameDataAction::schemaGet: return "Returns a database's schema: collections, typed fields with defaults and constraints, indexes and references.";
        case GameDataAction::schemaCreate: return "Creates a database from a schema document and stores the schema in the game project.";
        case GameDataAction::schemaUpdate: return "Installs a higher schema version for a database; its records are migrated (new fields take defaults).";
        case GameDataAction::recordGet: return "Reads one record. With a transaction, sees that transaction's staged writes.";
        case GameDataAction::recordPut: return "Creates, replaces or upserts one record, validated against the schema. Commits immediately unless a transaction is given.";
        case GameDataAction::recordErase: return "Erases one record; refused while another record still references it.";
        case GameDataAction::query: return "Queries a collection with a portable predicate, optional index, paging cursor and scan permission. Reports the plan.";
        case GameDataAction::referrers: return "Lists records in other collections whose reference fields name a record.";
        case GameDataAction::txBegin: return "Starts a transaction on a database; returns its token.";
        case GameDataAction::txCommit: return "Commits a transaction atomically (all staged writes or none).";
        case GameDataAction::txRollback: return "Discards a transaction.";
        case GameDataAction::importData: return "Imports a dataset ({collections:{name:[{id,fields,binary?}]}}) in one transaction; replace removes records the dataset lacks.";
        case GameDataAction::exportData: return "Exports every record of a database as a dataset.";
        case GameDataAction::save: return "Writes an authored database's dataset into the game project now (otherwise it is written shortly after each change).";
        case GameDataAction::indexes: return "Lists a collection's secondary indexes.";
        case GameDataAction::changes: return "Reads the database's committed change journal after a revision.";
        case GameDataAction::count: return "Counts a collection's records.";
    }
    return "";
}

Value GameDataCommands::Parameters(GameDataAction action)
{
    const auto database = Name();
    const auto collection = Name();
    const auto id = Text(256);
    switch (action) {
        case GameDataAction::sessions:
        case GameDataAction::databases: return Struct({}, {});
        case GameDataAction::schemaGet: return Struct({{"database", database}}, {"database"});
        case GameDataAction::schemaCreate:
        case GameDataAction::schemaUpdate: return Struct({{"schema", Any()}}, {"schema"});
        case GameDataAction::recordGet:
            return Struct({{"database", database}, {"collection", collection}, {"id", id}, {"transaction", Token()}},
                          {"database", "collection", "id"});
        case GameDataAction::recordPut:
            return Struct({{"database", database}, {"collection", collection}, {"id", id}, {"fields", Any()},
                           {"mode", Object({{"enum", Array({"create", "replace", "upsert"})}})}, {"binary", Type("string")},
                           {"expectedVersion", Decimal()}, {"transaction", Token()}},
                          {"database", "collection", "id", "fields"});
        case GameDataAction::recordErase:
            return Struct({{"database", database}, {"collection", collection}, {"id", id}, {"expectedVersion", Decimal()},
                           {"transaction", Token()}}, {"database", "collection", "id"});
        case GameDataAction::query:
            return Struct({{"database", database}, {"collection", collection}, {"where", Any()}, {"index", Name()},
                           {"primaryOnly", Type("boolean")}, {"descending", Type("boolean")}, {"allowScan", Type("boolean")},
                           {"limit", Object({{"type", "integer"}, {"minimum", 1}, {"maximum", 1000}})}, {"cursor", Token()}},
                          {"database"});
        case GameDataAction::referrers:
            return Struct({{"database", database}, {"collection", collection}, {"id", id},
                           {"limit", Object({{"type", "integer"}, {"minimum", 1}, {"maximum", 1000}})}},
                          {"database", "collection", "id"});
        case GameDataAction::txBegin: return Struct({{"database", database}}, {"database"});
        case GameDataAction::txCommit:
        case GameDataAction::txRollback: return Struct({{"database", database}, {"transaction", Token()}}, {"database", "transaction"});
        case GameDataAction::importData:
            return Struct({{"database", database}, {"dataset", Any()}, {"replace", Type("boolean")}}, {"database", "dataset"});
        case GameDataAction::exportData: return Struct({{"database", database}}, {"database"});
        case GameDataAction::save: return Struct({{"database", database}}, {});
        case GameDataAction::indexes:
        case GameDataAction::count: return Struct({{"database", database}, {"collection", collection}}, {"database", "collection"});
        case GameDataAction::changes:
            return Struct({{"database", database}, {"after", Decimal()},
                           {"limit", Object({{"type", "integer"}, {"minimum", 1}, {"maximum", 256}})}},
                          {"database", "after", "limit"});
    }
    return Struct({}, {});
}

Value GameDataCommands::Execute(GameDataAction action, Access access, const Value& arguments)
{
    GameDataProvider provider;
    {
        std::lock_guard lock(mutex_);
        provider = provider_;
    }
    const auto host = provider ? provider() : nullptr;
    if (!host) Reject("unsupported", "No game project with game-defined databases is open.", 404);
    juce::ignoreUnused(access);

    if (action == GameDataAction::sessions || action == GameDataAction::databases) {
        juce::Array<Value> items;
        for (const auto& info : host->Databases()) {
            auto item = Object({{"name", Utf8(info.name)}, {"scope", ScopeName(info.scope)}, {"version", Decimal(info.version)},
                                {"open", info.open}, {"revision", Decimal(info.revision)}, {"savedToProject", info.saved}});
            if (!info.error.empty()) Put(item, "error", Utf8(info.error));
            items.add(item);
        }
        return Object({{"databases", Value(std::move(items))}});
    }
    if (action == GameDataAction::save) {
        Check(host->Save(Str(arguments, "database")));
        return Object({{"saved", true}});
    }
    if (action == GameDataAction::schemaCreate || action == GameDataAction::schemaUpdate) {
        DatabaseSchema schema;
        std::string error;
        if (!ParseSchema(Get(arguments, "schema"), schema, error)) Reject("invalid_input", error.c_str());
        if (action == GameDataAction::schemaCreate) {
            Check(host->CreateDatabase(schema));
            return Object({{"database", Utf8(schema.name)}, {"version", Decimal(schema.version)}});
        }
        std::string report;
        Check(host->UpdateSchema(schema, report));
        return Object({{"database", Utf8(schema.name)}, {"version", Decimal(schema.version)}, {"report", Utf8(report)}});
    }
    const auto name = Str(arguments, "database");
    if (action == GameDataAction::schemaGet) {
        const auto store = host->Store(name);
        if (store) return Object({{"schema", SchemaToJson(store->Schema())}});
        DatabaseSchema schema;
        Check(host->ReadSchema(name, schema));
        return Object({{"schema", SchemaToJson(schema)}});
    }
    const auto store = host->Store(name);
    if (!store) Reject("not_found", "Database is not open (or does not exist). List them with gamedata.databases.", 404);
    const auto collection = Str(arguments, "collection");
    switch (action) {
        case GameDataAction::recordGet: {
            Value record;
            Check(store->Get(collection, Str(arguments, "id"), record, Str(arguments, "transaction")));
            return Object({{"record", record}, {"revision", Decimal(store->Revision())}});
        }
        case GameDataAction::recordPut: {
            const auto modeText = Str(arguments, "mode");
            const auto mode = modeText == "create" ? WriteMode::create : modeText == "replace" ? WriteMode::replace : WriteMode::upsert;
            Check(store->Put(collection, Str(arguments, "id"), Get(arguments, "fields"), mode, Get(arguments, "binary"),
                             Version(arguments, "expectedVersion"), Str(arguments, "transaction")));
            Value record;
            if (Str(arguments, "transaction").empty()) Check(store->Get(collection, Str(arguments, "id"), record));
            return Object({{"record", record}, {"revision", Decimal(store->Revision())}});
        }
        case GameDataAction::recordErase:
            Check(store->Erase(collection, Str(arguments, "id"), Version(arguments, "expectedVersion"), Str(arguments, "transaction")));
            return Object({{"erased", true}, {"revision", Decimal(store->Revision())}});
        case GameDataAction::query: {
            QuerySpec spec;
            spec.collection = collection;
            spec.where = Get(arguments, "where");
            spec.index = Str(arguments, "index");
            spec.primaryOnly = static_cast<bool>(Get(arguments, "primaryOnly"));
            spec.descending = static_cast<bool>(Get(arguments, "descending"));
            spec.allowScan = static_cast<bool>(Get(arguments, "allowScan"));
            spec.limit = Get(arguments, "limit").isVoid() ? 100 : static_cast<int>(Get(arguments, "limit"));
            spec.cursor = Str(arguments, "cursor");
            if (spec.collection.empty() && spec.cursor.empty()) Reject("invalid_input", "A query needs a collection (or a cursor).");
            QueryResult result;
            Check(store->Query(spec, result));
            return Object({{"records", result.records}, {"plan", result.plan}, {"cursor", result.cursor.empty() ? Value() : Value(Utf8(result.cursor))},
                           {"candidates", result.candidates}, {"revision", Decimal(store->Revision())}});
        }
        case GameDataAction::referrers: {
            Value found;
            Check(store->Referrers(collection, Str(arguments, "id"), found, Get(arguments, "limit").isVoid() ? 100 : static_cast<int>(Get(arguments, "limit"))));
            return Object({{"referrers", found}});
        }
        case GameDataAction::txBegin: {
            std::string tx;
            Check(store->Begin(tx));
            return Object({{"transaction", Utf8(tx)}});
        }
        case GameDataAction::txCommit: {
            std::uint64_t revision = 0;
            Check(store->Commit(Str(arguments, "transaction"), revision));
            return Object({{"committed", true}, {"revision", Decimal(revision)}});
        }
        case GameDataAction::txRollback:
            Check(store->Rollback(Str(arguments, "transaction")));
            return Object({{"rolledBack", true}});
        case GameDataAction::importData: {
            std::uint64_t revision = 0;
            int records = 0;
            Check(store->ImportDataset(Get(arguments, "dataset"), static_cast<bool>(Get(arguments, "replace")), revision, records));
            return Object({{"imported", records}, {"revision", Decimal(revision)}});
        }
        case GameDataAction::exportData: {
            Value dataset;
            Check(store->ExportDataset(dataset));
            return Object({{"dataset", dataset}});
        }
        case GameDataAction::indexes: {
            Value indexes;
            Check(store->Indexes(collection, indexes));
            return Object({{"indexes", indexes}});
        }
        case GameDataAction::count: {
            std::uint64_t count = 0;
            Check(store->Count(collection, count));
            return Object({{"count", Decimal(count)}});
        }
        case GameDataAction::changes: {
            Value changes;
            Check(store->ChangesSince(Version(arguments, "after"), static_cast<int>(Get(arguments, "limit")), changes));
            return changes;
        }
        default: break;
    }
    Reject("unsupported", "Unknown game data command.", 404);
}
} // namespace ce::developer
