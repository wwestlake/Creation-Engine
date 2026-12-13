# Game-defined data

A game declares its own persistent data — collections ("tables") of typed records with primary IDs, secondary and
composite indexes, references between collections, defaults and constraints — and the Engine stores, queries, edits and
recovers it. The Engine knows nothing about what the data means; the same machinery serves a material catalog, an
item table, a quest log or a leaderboard.

## Where data lives

| Kind | Scope | Belongs to | Stored |
|---|---|---|---|
| Authored data (catalogs, definitions, tuning) | `"authored"` | the game project | **VFS**: `engine/games/<gameId>/data/<database>/schema.json`, `schema-v<N>.json`, `data.json` |
| Runtime data (inventories, ownership, per-world tables) | `"runtime"` | one world instance | the world's own persistence session, committed in the **same native transaction as the world checkpoint** |
| Application data (player profiles, cross-save rosters, settings, unlocks) | `"application"` | the player's installation or server data directory | a durable native session under `<store root>/application/<database>/`, outside every world; migrated in place, never rebuilt (`docs/APPLICATION_PERSISTENCE.md`) |

* The project (VFS) is authoritative for authored schemas and datasets. The Engine keeps a *managed working copy* (a
  native SQLite session under the Suite cache `EngineData/<projectId>/<gameId>/`) so queries, indexes and transactions
  run natively. Edits go to the working copy and are written back to the project (debounced ~1.5 s, on `gamedata.save`,
  and on close). If the working copy is lost or the project's dataset changed elsewhere it is rebuilt from the project.
  Nothing authored lives only outside the project.
* Many worlds share one authored project; each world has its own runtime records. Recovery restores the world and its
  runtime data from one checkpoint, so they cannot disagree. The existing checkpoint (worlds, scenes, players, keyed
  arrays) is unchanged.
* The server is authoritative for runtime data. A presentation client has no data bridge.

## Declaring a database

```json
{
  "format": 1, "name": "items", "scope": "authored", "version": 1,
  "collections": {
    "weapons": {
      "fields": {
        "label":  {"type": "string", "required": true, "maxLength": 80},
        "damage": {"type": "real", "min": 0, "max": 1000, "default": 1},
        "class":  {"type": "string", "enum": ["blade", "bow"]},
        "maker":  {"type": "string", "nullable": true, "references": "makers"}
      },
      "indexes": {
        "by_class": {"fields": ["class", "label"]},
        "by_label": {"fields": ["label"], "unique": true}
      }
    },
    "makers": {"fields": {"label": {"type": "string", "required": true}}}
  }
}
```

Field types: `bool`, `int`, `real`, `string`, `binary`. Options: `required`, `nullable`, `default`, `min`/`max`
(`int`, `real`), `maxLength` (`string`, `binary`), `enum`, `references` (a string field naming a record of another
collection; writes must reference an existing record and a referenced record cannot be erased). A collection with
`"binary": true` may carry an opaque payload per record. Names are lowercase `[a-z][a-z0-9_]*`. Indexes may be
composite (`fields`), descending (`descending`), unique.

Create it with `gamedata.schema.create`, or write `data/<db>/schema.json` into the project.

## Versioning and migration

`gamedata.schema.update` with a higher `version` installs the new schema: records are copied into a new native
session (old session kept until the copy succeeds), fields the new schema no longer declares are dropped and
reported, `schema-v<N>.json` keeps the history. Changing a schema without raising `version` is refused. Runtime
databases migrate the same way when the world opens (the world's session moves to a new revision; the previous
one is retained).

## Editor

*View → Game Databases*: pick a database/collection, filter with a JSON predicate (or list all), page through
records, edit a record as JSON (`id`, `fields`, `binary`; saves are schema-validated and version-checked), create,
delete (with confirmation), *Schema* (schema plus native indexes), *Referenced by* (records that reference the
selected one), *Import…/Export…* (dataset JSON; the only OS file dialogs, for external data). Errors show the store's
code and message.

## Developer API

All commands are in the agent discovery listing with their parameter schemas. Reads need the read token, writes the
control token. Records are `{"id", "version", "fields", "binary"?}`.

| Command | Purpose |
|---|---|
| `gamedata.databases` | named databases (authored and runtime), version, open state, revision, saved-to-project |
| `gamedata.schema.get` / `.create` / `.update` | inspect, create, migrate a schema |
| `gamedata.indexes`, `gamedata.count` | native index inspection, record counts |
| `gamedata.record.get` / `.put` / `.erase` | CRUD (`mode`: create, replace, upsert; `expectedVersion` for optimistic checks) |
| `gamedata.query` | predicate query: `where`, `index`, `primaryOnly`, `descending`, `allowScan`, `limit`, `cursor` |
| `gamedata.referrers` | records that reference a record |
| `gamedata.transaction.begin` / `.commit` / `.rollback` | explicit transactions (`transaction` token on get/put/erase) |
| `gamedata.import` / `gamedata.export` | bulk dataset; import is one transaction, `replace` removes records not in the dataset |
| `gamedata.changes` | change journal since a revision (snapshot/recovery inspection) |
| `gamedata.save` | write authored data to the project now |

Predicate: `{"op":"and","children":[...]}`, `{"op":"eq","field":"class","value":"mineral"}`; operators `and or not eq ne
lt le gt ge isNull isMissing isPresent`; field `$id` is the record ID. A query that no index can serve needs
`"allowScan": true` or fails with `scan_required`.

```
python scripts/developer_api.py call gamedata.query --args '{"database":"materials","collection":"subjects","where":{"op":"eq","field":"class","value":"mineral"},"limit":20}'
```

Error codes: `invalid_input`, `not_found`, `conflict`, `constraint`, `limit`, `scan_required`, `timeout`, `closed`,
`storage`, `forbidden`. Large imports need `DJEHUTI_DEV_LIMITS` raised (request bytes up to 1 MiB per call; import in
slices with `replace:false`).

## FRust

Authority-side scripts (server, local authority, Play in Editor) get `engine_data_*`; client scripts get none
(`engine_data_status` returns `unsupported`). Handles are valid until the script callback returns; an uncommitted
transaction is rolled back at that point. Limit: 512 handles and 8 open transactions per callback. After any
failing call, `engine_data_status()` is `"code: message"`; it is empty after a success.

```
extern fn engine_data_get(db: String, collection: String, id: String, tx: i64) -> i64
extern fn engine_data_text(record: i64, field: String) -> String
extern fn engine_data_real(record: i64, field: String) -> f64
extern fn engine_data_new() -> i64
extern fn engine_data_set_real(record: i64, field: String, value: f64) -> bool
extern fn engine_data_set_text(record: i64, field: String, value: String) -> bool
extern fn engine_data_put(db: String, collection: String, id: String, record: i64, mode: i64, tx: i64) -> bool
extern fn engine_data_tx_begin(db: String) -> i64
extern fn engine_data_tx_commit(db: String, tx: i64) -> bool
extern fn engine_data_tx_rollback(db: String, tx: i64) -> bool
extern fn engine_data_query(db: String, collection: String, where_json: String, index: String, limit: i64) -> i64
extern fn engine_data_count(cursor: i64) -> i64
extern fn engine_data_item(cursor: i64, index: i64) -> i64
extern fn engine_data_more(cursor: i64) -> bool
extern fn engine_data_advance(cursor: i64) -> bool
```

Also: `engine_data_databases`, `_schema`, `_define` (refused unless the host authorizes schema changes; gameplay
scripts normally cannot), `_set_int/_set_bool/_set_null`, `_erase`, `_has/_is_null/_int/_bool/_id/_version`, `_close`.
`engine_data_get` returns 0 for an absent record (not an error). Put modes: 0 create, 1 replace, 2 upsert.
The keyed `engine_gameplay_*` arrays are unchanged.

```
let tx = engine_data_tx_begin("items")
let rec = engine_data_get("items", "weapons", "sword", tx)
let r = engine_data_new()
engine_data_set_text(r, "label", "Sword"); engine_data_set_real(r, "damage", engine_data_real(rec, "damage") + 1.0)
engine_data_put("items", "weapons", "sword", r, 2, tx)
engine_data_tx_commit("items", tx)
```

## Import and export

`gamedata.export` writes `{"format":1,"database","collections":{name:[{id,fields,binary?}]}}`; `gamedata.import` reads
the same. Binary payloads are base64. The Editor's Import…/Export… buttons use the same dataset format.

## Save and recovery

Authored: the project holds the dataset; a lost or stale working copy is rebuilt from it (`state.json` records which
dataset revision the copy matches). Runtime: committed with the world checkpoint (every `checkpointTicks`, default
30); after a restart the world and its runtime records come back from the same checkpoint. Records written between
checkpoints are lost with the world state they belong to, never half-applied.

## Limitations

* Clients cannot read or change game data; replicate values through the existing replication path.
* Opened sessions require an exact schema match; migration is by copy into a new session, not in place.
* The change journal is bounded (65536 entries); a consumer further behind must re-export.
* Authored data is saved to the project on a delay; a crash can lose up to that delay of editor edits.
* A query on a filter that no index serves is refused rather than scanned unless the caller asks.
* Indexes serve a query only when every indexed field is required, nullable (stored as null) or defaulted; optional fields with none of these are not covered and force a scan.
* A nullable field in a unique index is left absent when unset (not stored as null), so several unset values do not collide; such a field is not index-covered.
* Bulk import/export may need `DJEHUTI_DEV_LIMITS` raised for the Developer API.
