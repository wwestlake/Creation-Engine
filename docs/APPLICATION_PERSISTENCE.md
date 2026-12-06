# Application persistence and session parameters

Chief Engineer decision GDO1-M3 (5 December 2026): cross-save player persistence is required. The Engine provides application-level persistence independent of worlds, saves and servers, and a generic way to start a session with game-defined parameters. The game defines its own profiles, character schemas, relationships and parameters. Status: implemented; application scope is covered by `CreationEngineGameDataSmoke`.

## Application-scope game data

Application data is a third scope of game-defined data (`docs/GAME_DATA.md`), `"scope": "application"`, next to authored (project) and runtime (per world). There is one declaration mechanism and one FRust API for all three; the earlier separate document store (`ApplicationStore`, `engine_app_*`) was folded into it during integration on 5 December 2026, so the game has a single player-data store.

- **Declare** an application database like any other: `data/<database>/schema.json` with `"scope": "application"`, typed collections, indexes, references, versions (`gamedata.schema.create` or the Game Databases panel).
- **Records** live outside the project and outside every world, in a durable native session under `<game data store root>/application/<database>/`. They survive starting, leaving and deleting worlds and switching between local play and servers. They are never rebuilt or discarded (there is no other copy); a higher schema version migrates them into a new session and keeps the previous one.
- **FRust** uses the normal `engine_data_*` functions with the database's name.

| Host | Store root | Who uses it |
|---|---|---|
| Player | `<data directory>/gamedata`, opened once before any world and shared by every world of the run | Gameplay FRust (`engine_data_*`) and the menu UI (`app.data.*`) |
| Dedicated server | its game data store root (`<store>/gamedata` for a package; the Suite cache for a project) | Server FRust (`engine_data_*`) |
| Editor (Play in Editor) | the editor's game data working storage (Suite cache `EngineData/<project>/<game>`) | Editor tools, `gamedata.*` Developer API, Play-in-Editor FRust |

### From the startup UI

Records are `{id, version, fields}`.

- `engine_ui_call("app.data.get", {database, collection, id})` returns `{ok, exists, record}`.
- `app.data.put {database, collection, id, fields, version?}` returns `{ok, version}`. When `version` is given, the write is refused unless it matches.
- `app.data.erase {database, collection, id, version?}` returns `{ok}`.
- `app.data.list {database, collection, limit?, cursor?}` returns `{ok, records, cursor}`.

## Session parameters

Whoever starts a session may hand it game-defined starting parameters, a JSON object of at most 64 KiB. The Engine passes them through untouched.

- Local play: `engine_ui_call("app.start-local", {world, vr, parameters: {...}})`.
- Dedicated server: `--session-params <file.json>`. A hosted server (`app.server.launch {..., parameters}` or `LocalServerConfig::sessionParameters`) gets them written to its run directory and passed this way.

```
extern fn engine_session_parameters() -> String;               // the whole object as JSON, "{}" when none
extern fn engine_session_parameter(key: String) -> String;     // scalars as text, objects and arrays as JSON, "" when absent
extern fn engine_session_has_parameter(key: String) -> bool;
```

Not yet provided: per-player parameters carried in a remote join request (a protocol change). A presentation client joined to a remote server has no data bridge, so application data on that client is reachable only from the menu UI.
