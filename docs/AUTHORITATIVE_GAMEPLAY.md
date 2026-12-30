# Authoritative gameplay sessions

See [spatial worlds and generated geometry](SPATIAL_WORLD.md) for streamed sessions, region persistence and geometry submission.

`WorldSession` owns admission, validated input, player bindings, Jolt-backed movement, replication and checkpoints. It drives the common `RuntimeWorldRunner`. Run Client in the editor starts a local authority with direct input calls and no gameplay socket. A remote game window presents the dedicated server's state and submits input to it. Play in Editor retains its editor transport and runtime inspection.

## Starting a world

The dedicated server accepts `--project PROJECT --game GAME --world WORLD --provider sqlite --store DIRECTORY`. The optional `--scene` selects an initial scene for a new world. A checkpoint chooses the scene on restore. `WORLD` is a stable operator-selected identifier. It uses letters, numbers, hyphens, underscores or dots.

Add `--gameplay-port PORT --credentials FILE` to accept remote clients. The default bind is loopback. `--bind ADDRESS` selects an interface, and `--max-players N` sets the concurrent player limit. Credentials are a JSON object keyed by a stable development account ID. Each entry has a `secret` containing at least 24 bytes of independently generated secret material, and Boolean `move` and `request` permissions. The server authenticates a challenge response before assigning that player a connection and an authored slot. Duplicate active claims are rejected. A player's slot remains reserved when disconnected and is restored from the checkpoint on restart. Games can author a visible possession-slot entity or associate a Character Instance with the slot. A world without slots admits spectators.

Launch the editor executable with `--join HOST --gameplay-port PORT --world WORLD --player PLAYER` to open a remote game window. Supply the gameplay credential with `DJEHUTI_GAMEPLAY_SECRET`. The optional `--project` and `--game` select the Suite asset context and authored input mappings. Reopening the client after disconnection performs a new handshake and a full state synchronization. The dedicated-server executable accepts the same join arguments for the independent console test client.

A normal local Run Client session defaults to memory. Set `DJEHUTI_LOCAL_PROVIDER` to `sqlite` or `rocksdb` and set `DJEHUTI_LOCAL_STORE` to a storage directory to reopen that world on the next launch. The default world ID is derived from the project and game IDs. `DJEHUTI_LOCAL_WORLD` overrides it. `DJEHUTI_LOCAL_SESSION_PARAMS` names a JSON object file (at most 64 KiB) that the local world uses as its session parameters, as a dedicated server uses `--session-params`.

## Gameplay protocol

ENet v1.3.18 provides independent sequenced channels, connection liveness, fragmentation and bounded queue configuration. It is MIT licensed and checksum pinned. GameNetworkingSockets provides similar channel features and encryption with additional dependencies. IXWebSocket is already used by the asset watcher and provides reliable stream delivery. ENet supplies both required delivery types in one small dependency. [ENet design](https://raw.githubusercontent.com/lsalzman/enet/v1.3.18/docs/design.dox) · [GameNetworkingSockets](https://github.com/ValveSoftware/GameNetworkingSockets) · [IXWebSocket](https://github.com/machinezone/IXWebSocket)

Reliable messages carry admission, control requests, acknowledgments and keyframes. Frequent movement signals and absolute state differences from the latest reliable keyframe use the unreliable sequenced channel. A lost frame can be replaced by the next frame without replaying each omission. Periodic keyframes and explicit resynchronization repair a missing baseline. A change in the relevant entity set sends a new keyframe. Clients interpolate the presented poses and predict their own player (see Client prediction). Client packets carry neither a position to install nor a player identity after admission.

The engine caps connections, inbound packet and queue sizes, packets handled per pump, per-peer inbound rate, requests per tick and entities per synchronization. The default scope replicates visible transforms, rotations, velocities and supported scene presentation components. Private object state and behavior references are removed from wire keyframes. A relevance callback can narrow a specific player's entity set. The wire protocol reports an oversized keyframe as a synchronization failure. A conventional scene keyframe must fit in a 64 KiB message. Spatial sessions segment each player's interest view into bounded cell messages.

The development identity implementation uses keyed SHA-256 challenge proofs. Gameplay datagrams remain unencrypted. Remote development across untrusted networks requires an authenticated encrypted tunnel. The native identity callback is pluggable. Gameplay identity is separate from Developer API loopback credentials.

## Server access

`--access FILE` names a JSON file: `name`, `join` (`accounts`, `password` or `open`), `password` (4 to 128 characters), `announce` and `banned` (player names). Without it only the accounts in `--credentials` may join. With `password` or `open`, other names are admitted as plain players and the credentials file is optional. An account's name is reserved: it always needs that account's secret. An account may carry `role`: `player`, `admin` or `owner`.

A client without an account sets `DJEHUTI_JOIN_PASSWORD` (empty for an open server). Guests are identified only by the name they give: anyone who knows the password can use another guest's name and resume that character, so give people who matter an account.

## LAN discovery

With `announce`, the server answers a UDP query on one of ports 47777 to 47784 with its name, world, game port, player count and whether it needs a password. `CreationEngineServer --browse` prints the servers found.

## Server coordinator and worlds

`CreationEngineServer --coordinator <server directory> --gameplay-port N --project <id> [--game <id>]` (or `--package`) runs one server with many worlds. The coordinator is the lobby clients connect to; every running world is its own server process, so one world's failure leaves the others running.

The server directory holds `access.json` (who may join), `credentials.json` (named accounts, each with an optional `roles` list of `architect`, `admin`, `moderator` or `owner`), `server.json` (`maxActiveWorlds` 2, `idleStopMinutes` 10, `firstWorldPort`, `provider`), and `worlds/<id>/` (configuration, store, run files). Backups go to `backups/`; removed worlds are moved to `removed/`.

A signed-in client asks for operations: `worlds`, `enter` (starts the world if needed, then answers with its port and a ticket), `create` and `update` and `delete` (architect), `start`, `stop` and `restart` (admin or architect), `backup` and `server` (admin), `ban` and `unban` (moderator). A world admits only ticket holders. Players never type a world's port; a later single gateway changes only the `enter` answer.

`--lobby <host> --gameplay-port N --player <name>` is the console client: `--operation`, `--arguments-file`, `--world`, and `--join-world` to enter.

## Multiplayer operations for game UI

The Player answers these application calls (`app.<name>` from a game's UI script through `engine_ui_call`). The editor's game client does not. Each answer is published as UI state `app.<name>.<field>`, so a panel can bind to it.

| Call | Argument | Answer |
|---|---|---|
| `servers.list`, `servers.save`, `servers.forget` | `address`, `port`, `name`, `favorite`; no address saves the current server; forget by `index` | `servers` (each with `line`): favorites first, then most recent |
| `lan.browse`, then `lan.found` | | `searching`, `message`, `servers` |
| `lobby.connect` | `address` and `port`, or `from` (`lan`, `saved`) and `index`; `player`; `password` or `secret`; `enterLobby` | a successful sign-in is recorded as recent |
| `lobby.status` | | `state`, `signedIn`, `inLobby`, `inWorld`, `message`, `server`, `roles`, `architect`, `admin`, `moderator`, and the `worlds`, `players`, `incidents`, `audit`, `plans` lists, each row with a `line` |
| `lobby.join` | `world` (an id, or `lobby`) or `index` | waits while the world starts, showing its stage, then enters |
| `lobby.cancel`, `lobby.leave` | | |
| `lobby.act` | `operation`, its fields, and `worldIndex`, `playerIndex`, `incidentIndex` or `planIndex` to pick from the lists | the result appears in `message` and the lists |
| `lobby.request`, then `lobby.reply` | `operation`, `arguments`; `id` | `id`; `done`, `ok`, `data`, `error` |
| `server.host`, `server.unhost` | `name`, `player`, `password`, `port`, `lobbyScene` | hosts a coordinator from the game's server distribution; `secret` is the host's own account |

In a string argument, `$state.<key>` is replaced by that UI state value and the call is refused while it is empty; `$state?.<key>` allows an empty value. A UI script's `on_ui_tick` runs about four times a second, which is where panels refresh these lists.

## Administration, lobby world and startup

- `--lobby-scene ID` gives the coordinator a lobby world: it starts with the server, all signed-in players share it, and `enter` with world `lobby` joins it. It does not count against the active world limit.
- Roles belong to named accounts. The operation `account {player}` (admin) creates an account for a player, or a new key for one, and answers the key once; the player types it as the server password. `roles` then grants to that account.
- Coordinator operations `report`, `players`, `incidents`, `resolve`, `audit`, `roles`, `plans`, `plan` and `unplan` manage complaints, roles and planning records. `architect`, `admin` and `moderator` are granted separately and checked on every request. Records are kept in the server directory (`incidents.json`, `plans.json`, `audit.log`).
- Server scripts read a player's roles with `engine_player_permissions(player)`: 1 architect, 2 admin, 4 moderator.
- A starting world reports its stage and elapsed seconds in the `enter` reply and logs `[startup]` lines.
- Server and Player keep compiled FRust in a `script-cache` folder (beside a source project's executable, in the data directory for a package). Without it every start recompiles the game's scripts.

## Durable checkpoints

The engine opens the configured native provider and mounts the same session for read-only Developer API inspection. A single transaction commits the world head and tick, current scene payload, player-to-slot bindings, and application values. Scene payloads reuse the scene serializer and preserve dynamic rigid body linear and angular velocity. Each previously visited scene retains its last checkpoint. The runtime checkpoints before leaving a scene, periodically during play, after assigning a new persistent player, and during graceful shutdown. The interval defaults to 30 ticks and can be changed with `--checkpoint-ticks`. A process crash restores the last successful commit and can discard changes made after it. The SQLite provider uses FULL WAL synchronization and RocksDB uses synchronous WAL writes. The in-memory provider lasts for the lifetime of the local provider instance.

An authored world and its stable Instance IDs determine the relationships across restarts. The engine derives native records in the `gameplay` namespace. Games choose application keys and can validate them through the session policy. The FRust binding stores signed integer values and typed arrays (`f32` or `i64`), scoped to the world or the current player; see "Keyed arrays" below. Jolt restores body poses and velocities, while transient contacts and character-controller internals are rebuilt.

## Keyed arrays

A game stores bulk data under a key (a terrain chunk's sample field, an edit list, an inventory table) with the same scoping as integer values: a key is in the world's scope, or in the current player's scope while a player's request or event is running. An array is a `Vector<f32>` or `Vector<i64>` of 1 to 1,048,576 elements.

| Function | Use |
|---|---|
| `engine_gameplay_write_floats(key, Vector<f32>) -> bool`, `engine_gameplay_write_ints(key, Vector<i64>) -> bool` | Store (replace) an array. False when a limit or the key refuses it. Writing the identical array again changes nothing. |
| `engine_gameplay_length(key) -> i64` | Stored element count, or -1 when there is no such key. Use it to size the `Array` for a read. |
| `engine_gameplay_read_floats(key, Array<f32, N>, count) -> i64`, `engine_gameplay_read_ints(key, Array<i64, N>, count) -> i64` | Copy up to `count` elements into the caller's array; returns the stored element count, or -1 when absent or stored as the other type. |
| `engine_gameplay_erase(key) -> bool` | Remove a key. |
| `engine_gameplay_publish_floats(key, Vector<f32>) -> bool` | Replicate up to 256 finite floats to every client with each state message. Transient, never persisted, like `engine_gameplay_publish_int`; clients see the array in the published application values. |

Limits: 4,096 stored arrays and 256 MB per world. Stored arrays are written at checkpoints, only the ones that changed, within one checkpoint's budget of 1,024 rows and 32 MB. Anything beyond that drains over the following checkpoints and at graceful shutdown. They share the checkpoint's fate otherwise: a crash restores the last committed checkpoint and loses later writes. Stored arrays are server-side state. They are not sent to clients; publish what a client needs to see. Published values and keys share a limit of 64 per world.

## Request arguments

A client request is `{type: "request", seq, name, target}` and may carry one more field, `args`: a typed, variable-length list. A request without it is unchanged. The engine validates structure, types and size; what the values mean is the FRust handler's business, and a handler that dislikes them simply declines to act. The server stays authoritative: the client asks, the handler decides.

| JSON element | Kind (`engine_gameplay_arg_kind`) |
|---|---|
| integer | 0 |
| non-integer number | 1 |
| boolean | 2 |
| string | 3 |
| non-empty array of integers | 5 (`i64`) |
| non-empty array of numbers | 4 (`f32`) |

Nulls, objects, nested arrays, mixed arrays, non-finite numbers and strings containing a NUL are malformed. A malformed or over-limit request is refused before any handler runs: the client gets `ok = false` and the session counts a rejection.

Limits (`SessionPolicy::arguments`, `maximumRequestBytes`): 32 arguments per request, 1,024 UTF-8 bytes per string, 4,096 array elements and 32 KiB decoded across all arguments, and 48 KiB for the request message itself (never above the 64 KiB packet limit). Every other message type stays within 2 KiB. The client refuses what the default limits would refuse before sending.

| FRust function | Use |
|---|---|
| `engine_gameplay_arg_count() -> i64` | Number of arguments (0 outside a request). |
| `engine_gameplay_arg_kind(i) -> i64` | Kind in the table above, or -1 out of range. |
| `engine_gameplay_arg_int(i) -> i64`, `engine_gameplay_arg_float(i) -> f64`, `engine_gameplay_arg_bool(i) -> bool` | Scalar value. An integer reads as a float too; any other mismatch reads as 0 / false. |
| `engine_gameplay_arg_text(i) -> String`, `engine_gameplay_arg_length(i) -> i64` | String and its byte length; for an array the element count (-1 for a scalar). |
| `engine_gameplay_arg_read_floats(i, Array<f32, N>, count) -> i64`, `engine_gameplay_arg_read_ints(i, Array<i64, N>, count) -> i64` | Copy up to `count` elements of an array argument; returns its element count, or -1 for another kind. |

The client sends them with `GameplayClient::Request(name, target, arguments)`, and a local authority with `WorldSession::SubmitLocalRequest(name, entity, arguments)`; both build the list from `Argument::Integer / Number / Boolean / Text / Floats / Integers`. Arguments belong to the request being handled: a request an `engine_gameplay_submit` queues carries none.

## Transient events (server to client)

A transient event is a one-shot message from the server's game code to the clients that should react to it: an impact, a
sound cue, a UI flash, a "you won" moment. It carries a name and the same typed values a request carries (the kinds in the
table above). It is delivered once, reliably and in order, on the control lane. It changes no replicated state, is never
stored or persisted, and is not replayed after a resynchronisation; anything a late joiner must see belongs in published
values instead.

| FRust function (server) | Use |
|---|---|
| `engine_gameplay_event_begin(name) -> bool` | Starts an event. `name` is an identifier (letters, digits, `.`, `_`, `-`, at most 64). A second `begin` discards an unsent draft. |
| `engine_gameplay_event_int(i64)`, `_float(f64)`, `_bool(bool)`, `_text(String)`, `_floats(Vector<f32>)`, `_ints(Vector<i64>)` | Appends one value. False when there is no draft or the value is not finite. |
| `engine_gameplay_event_send(audience) -> bool` | Sends the draft to every player (`""`) or to one player id, and ends it. True when at least one client was addressed. |
| `engine_gameplay_event_send_near(x, y, z, radius) -> bool` | Sends the draft to the players whose character is within `radius` metres of the point (the simulation frame). |

An event meets the request-argument limits (32 values, 1,024 bytes per string, 4,096 array elements, 32 KiB); one that does not
is refused and counted (`eventsRefused`). A client receives at most 64 events per tick; more are dropped and counted
(`eventsDropped`). The session reports `eventsSent`, and a remote client `eventsReceived` and `eventsDropped` (the client keeps at
most 256 undelivered). Wire form: `{type: "event", seq, tick, name, args}`, `seq` strictly increasing per client.

On a client, each event runs every client and shared plugin's `on_client_event(sequence)` hook once, before that frame's
`on_client_frame`. The hook reads the event with:

| FRust function (client) | Use |
|---|---|
| `engine_client_event_name() -> String` | The event's name ("" outside the hook). |
| `engine_client_event_arg_count`, `_kind`, `_int`, `_float`, `_bool`, `_text`, `_length`, `_read_floats`, `_read_ints` | Exactly as `engine_gameplay_arg_*` above, over the event's values. |

The in-process player (editor Play, the Player's local world) gets its events the same way, without the network. A client's
presentation inspection (`game.client.inspect` → `presentation.events`) shows how many it handled and the last one's name,
sequence and values. `creation_engine_gameplay_integration` sends two events per request (one to every player, one by
distance) and checks that both remote clients received both.

### An authoritative terrain edit

The spatial fixture (`tests/SpatialFixture/gameplay-probe.frust`) edits a terrain chunk with eight typed arguments: brush position and radius (numbers), mode (integer), label (text), brush weights (an `f32` array) and a commit flag (boolean). The handler checks them, edits the sampled field it keeps with `engine_gameplay_write_floats`, and calls `engine_field_mesh`. A worker re-meshes the chunk and cooks its collision; both install on the simulation thread. The surface replicates to clients through the usual region synchronization, and the field and edit counter persist with the checkpoint. `creation_engine_spatial_streaming` runs it on every provider: it checks that the triangle count of the replicated surface and of the server's collision both change, that a validate-only request and five handler refusals change nothing, that ten malformed or oversized lists are refused by the engine, and (on the disk providers) that after a restart the edited surface and collision return and the next edit starts from the stored field.

## FRust and inspection

Authoritative Pods can read `engine_runtime_is_server` and access `engine_gameplay_world_id`, `engine_gameplay_player_id`, `engine_gameplay_request_name` and `engine_gameplay_target_id`. The local gameplay authority reports the authoritative environment as well. Optional hooks include `on_region_awake` and `on_region_asleep` (a spatial region became resident or stopped being resident; integer arguments 0..2 are its cell x, y, z, read with `engine_gameplay_arg_int`; they run once per region even when it holds no entity, unlike the per-entity `on_region_loaded`), `engine_text_lookup(key, language)` (shared; the text of a key in the game string table `localization/strings.json`, language "" = the table default, "" when the table or key is missing), the headless server option `--unattended` (marks fatal errors for automated runs; the server never opens dialogs), `on_world_started`, `on_world_stopping`, `on_player_joined`, `on_player_left` and `on_gameplay_request`. Player and request hooks run with the relevant context on the world owner thread. `engine_gameplay_submit` queues an authorized scoped request for a subsequent tick. `engine_gameplay_read_int` and `engine_gameplay_write_int` use persistent state. `engine_gameplay_publish_int` exposes an explicit transient value to clients. Remote game windows run presentation against server snapshots.

The existing `runtime.inspect` diagnostics include active connections, admission and replication counters, provider revision, checkpoint results and tick timing. Existing portable persistence queries can inspect the native gameplay session with developer credentials. The normal Developer API remains bound to its own loopback transport.

The automated test launches a real dedicated server and two independent client processes with authored player slots, an attached FRust Pod and a dynamic Jolt body. It covers local play, admission, duplicate and malformed messages, cross-client movement, physical interaction, reconnection, graceful restart and process termination before an uncommitted checkpoint. Movement observation timing includes the simulation and polling interval.

## Runtime objects, physical interaction and private player state (Order 005, Phases 1-2)

Runtime objects: `engine_object_spawn(definition, x, y, z) -> String` creates an authored object definition (parts, collider,
behaviors) and returns its instance id; `engine_runtime_entity_destroy(id)` removes it and its parts.
`engine_object_definition_count()` / `engine_object_definition_id(i)` list what can be spawned.

Physics: `engine_physics_overlap(shape, cx, cy, cz, a, b, c, yaw, zone, include_sensors, Array<i64, N>, capacity) -> i64`
(shape 0 sphere / 1 box / 2 capsule), `engine_physics_contents(volume, include_sensors, Array<i64, N>, capacity)`,
`engine_physics_contains(container, inner)`, `engine_entity_attach(child, parent, x, y, z, rx, ry, rz)` / `engine_entity_detach`,
`engine_joint_create(a, b, kind, ax, ay, az, dx, dy, dz, min, max) -> id` (0 fixed, 1 hinge, 2 slider, 3 distance, 4 point),
`engine_joint_destroy`, `engine_joint_motor(a, id, mode, target, force)`, `engine_joint_position`, `engine_joint_live`.
Attachments and joints persist and stream with their entities.

Enumeration and transforms: `engine_entity_list(offset, Array<i64, N>, capacity) -> total`, `engine_entity_instance_id(entity)`,
`engine_entity_set_transform(entity, p xyz, euler xyz, scale xyz)`, `engine_entity_transform(entity, 0..8)`,
`engine_player_count()`, `engine_player_id(i)`, `engine_player_entity(player)`, `engine_player_online(player)`,
`engine_player_place(player, x, y, z) -> bool` (stands the player's body with its feet at that point when the space is clear, the
same check a VR teleport uses; false when blocked or the player has no body).

Private player state: keyed arrays are stored per player (the requester's, or another player's after
`engine_gameplay_scope_player(player)`, which lasts for the rest of the request). A key beginning `my_` (at most 256 elements, 64
fields in all) is replicated to that player alone and never to anyone else; other keys stay on the server. The client UI reads
arrays as `published.<key>.<index>` and `published.<key>.length`. UI nodes with `dragPayload` can be dropped on nodes with
`dropTarget`; the target's `drop` handler receives `{source, payload}`.

## Implausible behaviour (anti-cheat hook)

The server already refuses what a client may not do: it moves players itself from direction inputs, checks request names,
arguments, reach and interest, limits message rates and sizes, and refuses VR tracking with hands beyond arm's length. The
integrity monitor (`Source/Gameplay/Integrity.h`) keeps a record of who keeps trying. Every refusal of an admitted player is an
incident with a weight, and the player's suspicion score is the sum of the weights, falling by `decayPerSecond` each second.

| Kind | Weight | When |
|---|---|---|
| `request_out_of_reach`, `request_out_of_interest`, `request_unknown_target`, `request_not_relevant` | 2 | a request the player sent was refused (not one a plugin submitted for them) |
| `request_flood`, `resync_flood`, `vr_request_flood` | 5 | more requests in a tick than allowed, resynchronization more than once a second |
| `input_invalid`, `input_not_permitted`, `request_invalid`, `request_not_permitted`, `vr_tracking_invalid`, `vr_request_invalid`, `vr_not_enabled` | 10 | a malformed or out-of-range input, request or tracking message |
| `message_flood`, `message_oversized`, `malformed`, `invalid_message` | 25 | the player is also disconnected at once (as before) |

The game decides what to do with them. A server plugin's `on_implausible(tick)` hook runs once per incident during the next tick:
`engine_gameplay_player_id()` is the player, `engine_gameplay_request_name()` the kind, `engine_gameplay_target_id()` the detail,
and `engine_gameplay_arg_int(0)` / `engine_gameplay_arg_int(1)` the weight and the player's score after it. Server plugins can also
raise incidents for their own rules, read a score and remove a player:

- `engine_player_flag(player, kind, weight, detail) -> bool` (kind is an identifier, weight 0..1000; false for an unknown player)
- `engine_player_suspicion(player) -> i64`
- `engine_player_remove(player, reason) -> bool` (a remote player only; the reason is sent to the client as its rejection reason)

A flag raised inside `on_implausible` is recorded and scored but does not start another `on_implausible`. When a remote player's
score reaches `limit` the session removes them with the reason `implausible_behaviour`; the host's own player (an editor or
Player run) is recorded but never removed. Defaults: limit 100, decay 5 per second (`SessionPolicy::integrity`; on the server
`--integrity-limit SCORE`, 0 never removes, and `--integrity-decay PER_SECOND`). The record is in the gameplay diagnostics under
`integrity` (Developer API `runtime.inspect` on a server, `game.client.inspect` in the editor): limit, decay, incident and removal
counts, and per player the score, peak, counts per kind, the last 8 incidents and any removal reason. It is bounded: 256 player
records (the quietest is forgotten first), 256 incidents waiting for the game, kinds at 48 and details at 160 characters.

## Client prediction

A remote client moves its own player at once instead of waiting a round trip. The server's welcome names the walking speed, and
every frame carries `ack`, the newest input sequence the tick applied. The client keeps the inputs it sent (at most 512) and shows
its own player at the authoritative position plus the inputs after `ack`, each held from when it was sent until the next, at the
server's speed and normalisation, scaled by the server's pace (simulation seconds per wall-clock second, measured from the
ticks frames carry, so a server running behind real time is not out-run; the welcome also names the step length). Only horizontal movement is predicted; falling, jumping and collisions stay the server's. When a
frame arrives, the difference between what was shown and the new prediction is the correction; it is blended away with a 0.1 s
time constant (most of it is gone within a quarter of a second), and an error over 3 m (a teleport or respawn) is cut to at once.
Other players and objects are interpolated between frames as before.

`GameplayClient::PredictedPoses()` is what the game window draws; `Inspect()` reports `prediction` (enabled, speed, corrections,
snaps, pace, last, mean and largest correction, largest per-frame step of the shown pose, acknowledged and unacknowledged inputs).
Developer options on the console client (`CreationEngineServer --join`) and the editor's `--join` window: `--simulate-latency MS`
(0..1000) holds every server message that long to show prediction under delay on one machine, `--no-prediction` shows the server's
poses only, and the window's `--commands FILE` drives movement from a file (`{"x": -1000..1000, "z": ..., "jump": false}`). The
console client's command file also takes `{"raw": n, "lane": "state"|"control", "message": {...}, "repeat": 1..400}`, which sends
any message as a misbehaving client would, for integrity tests.

## Game-defined data

Games declare authored and runtime databases in the project; runtime collections are committed inside the world checkpoint and recovered on restart. Scripts reach them through the `engine_data_*` FRust functions. A fixture server needs `--store` for its data directory. See [GAME_DATA.md](GAME_DATA.md).
