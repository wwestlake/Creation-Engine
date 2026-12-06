# Application persistence and session parameters

Chief Engineer decision GDO1-M3 (5 December 2026): cross-save player persistence is required. The Engine provides application-level persistence independent of worlds, saves and servers, and a generic way to start a session with game-defined parameters. The game defines its own profiles, character schemas, relationships and parameters. Status: implemented, compile-unverified in the Engine build (the store itself passes `CreationEngineApplicationStoreSmoke` on the in-memory provider).

## The application store

`ce::persistence::ApplicationStore` (`EngineCore/include/engine/application_store.h`) is a persistence session of its own, `application:<application id>`, separate from every world session (`GameplayStore`). Starting, leaving or deleting a world, or switching between local play and a server, does not touch it.

- **Documents**: named collections of records, each an id (1 to 128 bytes) and a text payload (up to 4 MiB, usually JSON), with a record version for optimistic concurrency. `Get`, `Put` (optionally with the expected version; 0 means "must not exist"), `Erase`, `List` (ids in order, paged).
- **Typed collections**: the game may pass its own `SessionSchema` and use the full persistence API (transactions, indexed queries, change journal) through `TypedSession()`. The namespace `engine.application` is reserved.
- Providers: memory, SQLite or RocksDB, as for worlds.

| Host | Where the store lives | Who uses it |
|---|---|---|
| Player | `<data directory>/application`, opened on first use, the package profile's provider (SQLite unless RocksDB is named; `memory` keeps nothing) | Gameplay FRust (`engine_app_*`) and the menu UI (`app.data.*`) |
| Dedicated server | `<data directory>/application` for a package, or `--app-store <dir>` for a development server; the world store's provider | Server FRust (`engine_app_*`) |
| Editor (Play in Editor) | none yet: `engine_app_*` returns false / "" | |

### From FRust

```
extern fn engine_app_get(collection: String, id: String) -> String;      // "" when missing
extern fn engine_app_exists(collection: String, id: String) -> bool;
extern fn engine_app_put(collection: String, id: String, text: String) -> bool;
extern fn engine_app_erase(collection: String, id: String) -> bool;
extern fn engine_app_list(collection: String, after: String, limit: i64) -> String;  // JSON array of ids
```

### From the startup UI

`engine_ui_call("app.data.get", {collection, id})` returns `{ok, exists, text, version}`; `app.data.put {collection, id, text, version?}` returns `{ok, version}`; `app.data.erase {collection, id}`; `app.data.list {collection, after?, limit?}` returns `{ok, ids}`.

## Session parameters

Whoever starts a session may hand it game-defined starting parameters, a JSON object of at most 64 KiB. The Engine passes them through untouched.

- Local play: `engine_ui_call("app.start-local", {world, vr, parameters: {...}})`.
- Dedicated server: `--session-params <file.json>`. A hosted server (`app.server.launch {..., parameters}` or `LocalServerConfig::sessionParameters`) gets them written to its run directory and passed this way.

```
extern fn engine_session_parameters() -> String;               // the whole object as JSON, "{}" when none
extern fn engine_session_parameter(key: String) -> String;     // scalars as text, objects and arrays as JSON, "" when absent
extern fn engine_session_has_parameter(key: String) -> bool;
```

Not yet provided: per-player parameters carried in a remote join request (a protocol change), and an application store for Play in Editor.
