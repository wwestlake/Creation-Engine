// Game-defined persistence: schema validation, records, constraints, references, transactions, queries, import/export,
// migration and reopen. Uses two unrelated databases ("materials" and "inventory") to show the layer is generic.
#include "GameData/FrustDataBridge.h"
#include "GameData/GameDataHost.h"
#include "GameData/GameDataStore.h"

#include <filesystem>
#include <iostream>
#include <stdexcept>

namespace {
using namespace ce::gamedata;

void Require(bool condition, const std::string& message)
{
    if (!condition) throw std::runtime_error(message);
}
void RequireOk(const Status& status, const char* what)
{
    if (!status) throw std::runtime_error(std::string(what) + ": " + status.code + ": " + status.message);
}
void RequireFail(const Status& status, const char* code, const char* what)
{
    if (status) throw std::runtime_error(std::string(what) + ": expected failure");
    if (status.code != code) throw std::runtime_error(std::string(what) + ": expected " + code + " but got " + status.code + ": " + status.message);
}
juce::var Json(const char* text)
{
    juce::var value;
    if (juce::JSON::parse(text, value).failed()) throw std::runtime_error(std::string("bad test JSON: ") + text);
    return value;
}

const char* kMaterials = R"({
  "format": 1, "name": "materials", "scope": "authored", "version": 1,
  "collections": {
    "classes": {"fields": {"label": {"type": "string", "required": true}}},
    "subjects": {
      "fields": {
        "label": {"type": "string", "required": true, "maxLength": 40},
        "code": {"type": "int", "required": true, "min": 1, "max": 65535},
        "hardness": {"type": "real", "min": 0, "max": 10, "default": 0},
        "kind": {"type": "string", "enum": ["mineral", "rock"], "default": "mineral"},
        "class": {"type": "string", "nullable": true, "references": "classes"}
      },
      "indexes": {
        "by_code": {"fields": ["code"], "unique": true},
        "by_kind": {"fields": ["kind", "hardness"]}
      }
    }
  }})";

const char* kInventory = R"({
  "format": 1, "name": "inventory", "scope": "runtime", "version": 1,
  "collections": {"items": {"fields": {"owner": {"type": "string", "required": true}, "count": {"type": "int", "default": 1}},
                            "indexes": {"by_owner": {"fields": ["owner"]}}}}})";

DatabaseSchema Parse(const char* text)
{
    DatabaseSchema schema;
    std::string error;
    Require(ParseSchemaText(text, schema, error), "schema parse: " + error);
    return schema;
}

std::shared_ptr<GameDataStore> Open(const std::string& kind, const std::string& dir, const std::string& session, const DatabaseSchema& schema)
{
    std::shared_ptr<ce::persistence::StorageProvider> provider;
    RequireOk(OpenProvider(kind, dir, provider), "provider");
    std::shared_ptr<GameDataStore> store;
    RequireOk(OpenStore(provider, session, schema, kind != "memory", store), "store");
    return store;
}

juce::var Fields(const char* text) { return Json(text); }
int Size(const juce::var& records) { return records.getArray() ? records.getArray()->size() : -1; }

void SchemaRules()
{
    DatabaseSchema schema;
    std::string error;
    Require(!ParseSchemaText(R"({"format":1,"name":"Bad Name","collections":{"a":{}}})", schema, error), "bad database name accepted");
    Require(!ParseSchemaText(R"({"format":1,"name":"x","collections":{"a":{"fields":{"f":{"type":"string","references":"missing"}}}}})", schema, error),
            "dangling reference accepted");
    Require(!ParseSchemaText(R"({"format":1,"name":"x","collections":{"a":{"fields":{"f":{"type":"int","default":"no"}}}}})", schema, error),
            "default of the wrong type accepted");
    Require(!ParseSchemaText(R"({"format":1,"name":"x","collections":{"a":{"fields":{"f":{"type":"string"}},"indexes":{"i":{"fields":["nope"]}}}}})", schema, error),
            "index on an unknown field accepted");
    const auto good = Parse(kMaterials);
    // The schema round-trips through its JSON document.
    DatabaseSchema again;
    Require(ParseSchema(SchemaToJson(good), again, error) && again == good, "schema JSON round trip");
}

void Records(GameDataStore& store)
{
    RequireOk(store.Put("classes", "mineral", Fields(R"({"label":"Mineral"})"), WriteMode::create), "class");
    RequireOk(store.Put("subjects", "quartz", Fields(R"({"label":"Quartz","code":57,"hardness":7,"class":"mineral"})"), WriteMode::create), "quartz");
    RequireOk(store.Put("subjects", "talc", Fields(R"({"label":"Talc","code":2,"hardness":1})"), WriteMode::create), "talc defaults");
    juce::var record;
    RequireOk(store.Get("subjects", "talc", record), "get talc");
    Require(record.getProperty("fields", {}).getProperty("kind", {}).toString() == "mineral", "default kind not applied");
    Require(record.getProperty("fields", {}).getProperty("class", juce::var()).isVoid(), "an unset nullable field reads as null or absent");
    RequireFail(store.Put("subjects", "x1", Fields(R"({"label":"A","code":0})"), WriteMode::create), "invalid_input", "code below minimum");
    RequireFail(store.Put("subjects", "x2", Fields(R"({"label":"A","code":9,"kind":"liquid"})"), WriteMode::create), "invalid_input", "enum");
    RequireFail(store.Put("subjects", "x3", Fields(R"({"label":"A","code":9,"extra":1})"), WriteMode::create), "invalid_input", "unknown field");
    RequireFail(store.Put("subjects", "x4", Fields(R"({"code":9})"), WriteMode::create), "invalid_input", "missing required");
    RequireFail(store.Put("subjects", "dup", Fields(R"({"label":"Dup","code":57})"), WriteMode::create), "constraint", "unique code");
    RequireFail(store.Put("subjects", "x5", Fields(R"({"label":"A","code":9,"class":"nothing"})"), WriteMode::create), "constraint", "dangling reference");
    RequireFail(store.Put("subjects", "quartz", Fields(R"({"label":"Q","code":58})"), WriteMode::create), "conflict", "create over existing");
    RequireFail(store.Erase("classes", "mineral"), "constraint", "erase of a referenced record");
    const auto version = static_cast<std::uint64_t>(static_cast<juce::int64>(record.getProperty("version", 0)));
    RequireOk(store.Put("subjects", "talc", Fields(R"({"label":"Talc","code":2,"hardness":1.5})"), WriteMode::replace, {}, version), "replace talc");
    RequireFail(store.Put("subjects", "talc", Fields(R"({"label":"Talc","code":2})"), WriteMode::replace, {}, version), "conflict", "stale version");
    juce::var referrers;
    RequireOk(store.Referrers("classes", "mineral", referrers), "referrers");
    Require(Size(referrers) == 1, "relationship lookup finds quartz");
}

void Transactions(GameDataStore& store)
{
    std::string tx;
    RequireOk(store.Begin(tx), "begin");
    RequireOk(store.Put("subjects", "pyrite", Fields(R"({"label":"Pyrite","code":3,"hardness":6.5})"), WriteMode::create, {}, 0, tx), "stage pyrite");
    juce::var seen;
    RequireOk(store.Get("subjects", "pyrite", seen, tx), "read own write");
    Require(!seen.isVoid(), "a transaction sees its own writes");
    juce::var outside;
    RequireOk(store.Get("subjects", "pyrite", outside), "read outside");
    Require(outside.isVoid(), "uncommitted write must be invisible outside the transaction");
    RequireOk(store.Rollback(tx), "rollback");
    RequireOk(store.Get("subjects", "pyrite", outside), "read after rollback");
    Require(outside.isVoid(), "rollback discards the write");

    RequireOk(store.Begin(tx), "begin 2");
    RequireOk(store.Put("subjects", "pyrite", Fields(R"({"label":"Pyrite","code":3,"hardness":6.5})"), WriteMode::create, {}, 0, tx), "stage pyrite 2");
    RequireOk(store.Put("subjects", "calcite", Fields(R"({"label":"Calcite","code":4,"hardness":3,"kind":"mineral"})"), WriteMode::create, {}, 0, tx), "stage calcite");
    std::uint64_t revision = 0;
    RequireOk(store.Commit(tx, revision), "commit");
    RequireOk(store.Get("subjects", "pyrite", outside), "read after commit");
    Require(!outside.isVoid(), "commit publishes the writes");

    // One bad write fails the whole transaction and leaves nothing behind.
    RequireOk(store.Begin(tx), "begin 3");
    RequireOk(store.Put("subjects", "ok1", Fields(R"({"label":"Fine","code":90})"), WriteMode::create, {}, 0, tx), "stage ok1");
    RequireOk(store.Put("subjects", "clash", Fields(R"({"label":"Clash","code":3})"), WriteMode::create, {}, 0, tx), "stage clash");
    std::uint64_t failedRevision = 0;
    RequireFail(store.Commit(tx, failedRevision), "constraint", "transaction with a unique violation");
    RequireOk(store.Get("subjects", "ok1", outside), "read ok1");
    Require(outside.isVoid(), "failed commit is atomic");
}

void Queries(GameDataStore& store)
{
    QuerySpec spec;
    spec.collection = "subjects";
    spec.where = Json(R"({"op":"eq","field":"kind","value":"mineral"})");
    QueryResult result;
    RequireOk(store.Query(spec, result), "query by kind");
    Require(Size(result.records) == 4, "four minerals expected, got " + std::to_string(Size(result.records)));
    Require(result.plan.getProperty("index", {}).toString() == "by_kind", "the kind index should serve the query");
    // Range over the composite index: kind == mineral and 3 <= hardness < 7.
    spec.where = Json(R"({"op":"and","children":[{"op":"eq","field":"kind","value":"mineral"},
        {"op":"ge","field":"hardness","value":3},{"op":"lt","field":"hardness","value":7}]})");
    RequireOk(store.Query(spec, result), "range query");
    Require(Size(result.records) == 2, "pyrite and calcite expected");
    // Paging with a cursor.
    spec.where = Json(R"({"op":"eq","field":"kind","value":"mineral"})");
    spec.limit = 3;
    RequireOk(store.Query(spec, result), "page 1");
    Require(Size(result.records) == 3 && !result.cursor.empty(), "first page of three with a cursor");
    QuerySpec next;
    next.cursor = result.cursor;
    next.limit = 3;
    RequireOk(store.Query(next, result), "page 2");
    Require(Size(result.records) == 1 && result.cursor.empty(), "the last page ends the cursor");
    // A predicate no index serves needs permission to scan.
    QuerySpec scan;
    scan.collection = "subjects";
    scan.where = Json(R"({"op":"eq","field":"label","value":"Talc"})");
    RequireFail(store.Query(scan, result), "scan_required", "scan without permission");
    scan.allowScan = true;
    RequireOk(store.Query(scan, result), "scan with permission");
    Require(Size(result.records) == 1, "scan finds talc");
    std::uint64_t count = 0;
    RequireOk(store.Count("subjects", count), "count");
    Require(count == 4, "four subjects (the failed transaction left nothing)");
}

void BulkAndMigration(const std::string& root, GameDataStore& store)
{
    juce::var dataset;
    RequireOk(store.ExportDataset(dataset), "export");
    auto memory = Open("memory", "", "copy", Parse(kMaterials));
    std::uint64_t revision = 0;
    int records = 0;
    RequireOk(memory->ImportDataset(dataset, false, revision, records), "import");
    Require(records == 5, "import count (one class, four subjects)");
    std::uint64_t count = 0;
    RequireOk(memory->Count("subjects", count), "count copy");
    Require(count == 4, "round trip of records");
    // "replace" removes what the dataset lacks.
    const auto trimmed = Json(R"({"format":1,"database":"materials","collections":{"classes":[{"id":"mineral","fields":{"label":"Mineral"}}],
        "subjects":[{"id":"quartz","fields":{"label":"Quartz","code":57,"class":"mineral"}}]}})");
    RequireOk(memory->ImportDataset(trimmed, true, revision, records), "replace import");
    RequireOk(memory->Count("subjects", count), "count trimmed");
    Require(count == 1, "replace import leaves only the dataset");
    RequireFail(memory->ImportDataset(Json(R"({"format":1,"collections":{"subjects":[{"id":"bad","fields":{"label":"B","code":99999}}]}})"),
                                      false, revision, records), "invalid_input", "invalid record in an import");

    // Migration to version 2: add a field with a default, drop one, add a collection.
    auto next = Parse(kMaterials);
    next.version = 2;
    std::string error;
    juce::var spec = SchemaToJson(next);
    auto* subjects = spec.getProperty("collections", {}).getProperty("subjects", {}).getDynamicObject();
    auto* fields = subjects->getProperty("fields").getDynamicObject();
    fields->removeProperty("hardness");
    fields->setProperty("density", Json(R"({"type":"real","default":1000})"));
    spec.getProperty("collections", {}).getDynamicObject()->setProperty("tags", Json(R"({"fields":{"tag":{"type":"string"}}})"));
    auto* indexes = subjects->getProperty("indexes").getDynamicObject();
    indexes->removeProperty("by_kind");
    DatabaseSchema migrated;
    Require(ParseSchema(spec, migrated, error), "migrated schema: " + error);
    std::shared_ptr<ce::persistence::StorageProvider> provider;
    RequireOk(OpenProvider("sqlite", root + "/migrate", provider), "migration provider");
    std::shared_ptr<GameDataStore> v1, v2;
    RequireOk(OpenStore(provider, "m.v1", Parse(kMaterials), true, v1), "v1");
    RequireOk(v1->ImportDataset(dataset, false, revision, records), "seed v1");
    RequireOk(OpenStore(provider, "m.v2", migrated, true, v2), "v2");
    int copied = 0;
    std::string report;
    RequireOk(MigrateRecords(*v1, *v2, copied, report), "migrate");
    Require(copied == 5, "migration copies every record");
    juce::var record;
    RequireOk(v2->Get("subjects", "quartz", record), "get migrated");
    Require(static_cast<double>(record.getProperty("fields", {}).getProperty("density", 0)) == 1000.0, "new field takes its default");
    Require(!record.getProperty("fields", {}).getDynamicObject()->hasProperty("hardness"), "removed field is gone");
    // A migration that cannot satisfy a new required field fails without touching the target.
    auto strict = migrated;
    strict.version = 3;
    for (auto& collection : strict.collections)
        if (collection.name == "subjects") collection.fields.push_back([] { FieldSpec f; f.name = "origin"; f.required = true; return f; }());
    std::shared_ptr<GameDataStore> v3;
    RequireOk(OpenStore(provider, "m.v3", strict, true, v3), "v3");
    RequireFail(MigrateRecords(*v2, *v3, copied, report), "invalid_input", "migration with an unsatisfiable required field");
    std::uint64_t none = 0;
    RequireOk(v3->Count("subjects", none), "count v3");
    Require(none == 0, "failed migration changes nothing");
}

void Reopen(const std::string& root)
{
    const auto dir = root + "/durable";
    {
        auto store = Open("sqlite", dir, "materials", Parse(kMaterials));
        RequireOk(store->Put("classes", "rock", Fields(R"({"label":"Rock"})"), WriteMode::create), "durable put");
        RequireOk(store->Close(), "close");
    }
    auto store = Open("sqlite", dir, "materials", Parse(kMaterials));
    juce::var record;
    RequireOk(store->Get("classes", "rock", record), "reopened get");
    Require(!record.isVoid(), "the record survived a close and reopen");
}

void UnrelatedCollection(const std::string& root)
{
    auto items = Open("sqlite", root + "/inventory", "inv", Parse(kInventory));
    RequireOk(items->Put("items", "a", Fields(R"({"owner":"ana"})"), WriteMode::create), "item a");
    RequireOk(items->Put("items", "b", Fields(R"({"owner":"ana","count":5})"), WriteMode::create), "item b");
    RequireOk(items->Put("items", "c", Fields(R"({"owner":"bo"})"), WriteMode::create), "item c");
    QuerySpec spec;
    spec.collection = "items";
    spec.where = Json(R"({"op":"eq","field":"owner","value":"ana"})");
    QueryResult result;
    RequireOk(items->Query(spec, result), "inventory query");
    Require(Size(result.records) == 2, "inventory is just as queryable as materials");
}

// The project (VFS) is authoritative: a lost working copy is rebuilt from it; schemas are discovered from it.
std::shared_ptr<GameDataHost> OpenHost(const std::shared_ptr<MemoryGameDataVfs>& vfs, const std::string& store)
{
    GameDataLocation location;
    location.projectId = "project";
    location.gameId = "game";
    location.assetRoot = "engine/games/game/";
    location.storeRoot = store;
    auto host = std::make_shared<GameDataHost>(location, vfs);
    host->SetSaveDelay(0.05);
    RequireOk(host->Open(), "host open");
    return host;
}

void HostRuntimeAndBridge(const std::string& root)
{
    using namespace ce::persistence;
    auto vfs = std::make_shared<MemoryGameDataVfs>();
    vfs->files["engine/games/game/data/materials/schema.json"] = kMaterials;
    vfs->files["engine/games/game/data/inventory/schema.json"] = kInventory;
    const auto store = root + "/host";
    {
        auto host = OpenHost(vfs, store);
        const auto databases = host->Databases();
        Require(databases.size() == 2, "both databases are discovered from the project");
        const auto materials = host->Store("materials");
        Require(materials != nullptr, "authored database is open");
        Require(host->Store("inventory") == nullptr, "a runtime database is not open without a world");
        RequireOk(materials->Put("subjects", "quartz", Fields(R"({"label":"Quartz","code":7,"hardness":7})"), WriteMode::create), "put");
        RequireOk(host->Save(), "save to project");
        Require(vfs->files.count("engine/games/game/data/materials/data.json") == 1, "the dataset is written into the project");
        host->Close();
    }
    std::error_code ignored;
    std::filesystem::remove_all(std::filesystem::u8path(store), ignored);   // lose the working copy
    auto host = OpenHost(vfs, store);
    juce::var record;
    RequireOk(host->Store("materials")->Get("subjects", "quartz", record), "rebuilt get");
    Require(!record.isVoid(), "the working copy is rebuilt from the project");

    // Runtime databases ride in the world's session and come back after a restart.
    const auto runtimeSchemas = host->Schemas(Scope::runtime);
    Require(runtimeSchemas.size() == 1, "one runtime schema");
    std::shared_ptr<StorageProvider> provider;
    RequireOk(OpenProvider("sqlite", root + "/world", provider), "world provider");
    const auto openWorld = [&](RuntimeGameData& data) {
        OpenSessionRequest request{{"world"}, data.NativeSchema(), {Capability::AtomicTransactions, Capability::DurablePersistence}};
        auto session = provider->OpenSession(request);
        Require(static_cast<bool>(session), "world session opens");
        auto opened = std::move(session).Value();
        RequireOk(data.Attach(*opened), "attach runtime");
        return opened;
    };
    {
        auto data = std::make_shared<RuntimeGameData>(runtimeSchemas);
        auto session = openWorld(*data);
        host->AttachRuntime(data);
        RequireOk(host->Store("inventory")->Put("items", "sword", Fields(R"({"owner":"ana","count":2})"), WriteMode::create), "runtime put");
        Transaction checkpoint;
        RequireOk(data->CollectChanges(checkpoint), "collect");
        Require(!checkpoint.mutations.empty(), "the change joins the world checkpoint");
        Require(static_cast<bool>(session->Commit(checkpoint)), "checkpoint commits");
        data->Committed();
        (void) session->Close();
    }
    {
        auto data = std::make_shared<RuntimeGameData>(runtimeSchemas);
        auto session = openWorld(*data);
        juce::var sword;
        RequireOk(data->Store("inventory")->Get("items", "sword", sword), "recovered get");
        Require(!sword.isVoid(), "runtime data recovers with the world");
        host->AttachRuntime(data);

        // FRust bridge over both.
        std::weak_ptr<GameDataHost> weak = host;
        FrustDataBridge bridge([weak] { return weak.lock(); }, false);
        Require(bridge.Databases().find("materials") != std::string::npos, "bridge lists databases");
        const auto tx = bridge.Begin("inventory");
        Require(tx != 0, "bridge transaction");
        const auto rec = bridge.NewRecord();
        Require(bridge.SetText(rec, "owner", "bo") && bridge.SetInt(rec, "count", 9), "bridge builds a record");
        Require(bridge.Put("inventory", "items", "shield", rec, 0, tx), "bridge put in transaction");
        Require(bridge.Rollback("inventory", tx), "bridge rollback");
        { const auto absent = bridge.Get("inventory", "items", "shield", 0); Require(absent == 0 && bridge.Status().empty(), "rollback leaves no record; absent is not an error: " + bridge.Status()); }
        const auto tx2 = bridge.Begin("inventory");
        const auto rec2 = bridge.NewRecord();
        bridge.SetText(rec2, "owner", "bo");
        bridge.SetInt(rec2, "count", 9);
        Require(bridge.Put("inventory", "items", "shield", rec2, 0, tx2) && bridge.Commit("inventory", tx2), "bridge commit");
        const auto got = bridge.Get("inventory", "items", "shield", 0);
        Require(got != 0 && bridge.Int(got, "count") == 9 && bridge.Text(got, "owner") == "bo", "bridge reads what it wrote");
        const auto cursor = bridge.Query("inventory", "items", R"({"op":"eq","field":"owner","value":"bo"})", "by_owner", 10);
        Require(cursor != 0 && bridge.Count(cursor) == 1 && bridge.Id(bridge.Item(cursor, 0)) == "shield", "bridge indexed query");
        Require(!bridge.Define("{}") && bridge.Status().rfind("forbidden", 0) == 0, "scripts cannot change schemas unless authorized");
        const auto open = bridge.Begin("inventory");
        Require(open != 0, "dangling transaction");
        bridge.EndScope();
        Require(bridge.Get("inventory", "items", "shield", open) == 0 && !bridge.Status().empty(), "end of callback drops handles and transactions");
        (void) session->Close();
    }
    host->Close();
}
} // namespace

// Application scope: player data outside every world. Only the schema is in the project; the records survive host restarts
// and are never rebuilt from the project, and a newer schema version migrates them.
const char* kProfiles = R"({
  "format": 1, "name": "profiles", "scope": "application", "version": 1,
  "collections": {"players": {"fields": {"name": {"type": "string", "required": true}, "level": {"type": "int", "default": 1}}}}})";
const char* kProfilesV2 = R"({
  "format": 1, "name": "profiles", "scope": "application", "version": 2,
  "collections": {"players": {"fields": {"name": {"type": "string", "required": true}, "level": {"type": "int", "default": 1},
                                         "title": {"type": "string", "default": "novice"}}}}})";

void ApplicationScope(const std::string& root)
{
    auto vfs = std::make_shared<MemoryGameDataVfs>();
    vfs->files["engine/games/game/data/profiles/schema.json"] = kProfiles;
    const auto store = root + "/application-host";
    {
        auto host = OpenHost(vfs, store);
        const auto databases = host->Databases();
        Require(databases.size() == 1 && databases[0].scope == Scope::application && databases[0].open, "application database opens without a world");
        RequireOk(host->Store("profiles")->Put("players", "p1", Fields(R"({"name":"Ada","level":3})"), WriteMode::create), "put profile");
        host->Close();
    }
    Require(vfs->files.count("engine/games/game/data/profiles/data.json") == 0, "application records are never written into the project");
    {
        auto host = OpenHost(vfs, store);
        juce::var record;
        RequireOk(host->Store("profiles")->Get("players", "p1", record), "profile survives a restart");
        Require(static_cast<int>(record.getProperty("fields", {}).getProperty("level", 0)) == 3, "profile fields survive");
        std::string report;
        RequireOk(host->UpdateSchema(Parse(kProfilesV2), report), "application schema update");
        RequireOk(host->Store("profiles")->Get("players", "p1", record), "profile survives migration");
        Require(record.getProperty("fields", {}).getProperty("title", {}).toString() == "novice", "new field takes its default");
        host->Close();
    }
    auto host = OpenHost(vfs, store);
    juce::var record;
    RequireOk(host->Store("profiles")->Get("players", "p1", record), "migrated profile survives a restart");
    host->Close();
}

int main(int argc, char** argv)
{
    try {
        const std::string root = argc > 1 ? argv[1] : "game-data-smoke";
        std::error_code ignored;
        std::filesystem::remove_all(std::filesystem::u8path(root), ignored);
        std::filesystem::create_directories(std::filesystem::u8path(root));
        SchemaRules();
        auto store = Open("sqlite", root + "/authored", "materials", Parse(kMaterials));
        Records(*store);
        Transactions(*store);
        Queries(*store);
        BulkAndMigration(root, *store);
        store->Close();
        Reopen(root);
        UnrelatedCollection(root);
        HostRuntimeAndBridge(root);
        ApplicationScope(root);
        std::cout << "game data smoke passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "game data smoke failed: " << error.what() << "\n";
        return 1;
    }
}
