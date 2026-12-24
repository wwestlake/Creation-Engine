# FRust Plugin Capabilities

Creation Engine hosts FRust as its gameplay and automation extension language.
Plugins use explicit `extern fn` declarations and the Engine only exposes
capabilities registered by `EngineFrustHost`.

## Current Capability Set

| FRust function | Signature | Purpose |
| --- | --- | --- |
| `engine_current_tick` | `() -> i64` | Reads the authoritative simulation tick. |
| `engine_first_transform_entity` | `() -> i64` | Returns the first entity with an Engine transform, or `-1`. |
| `engine_set_position_x` | `(entity: i64, position_x: i64) -> i64` | Sets an entity's X position **in its zone's local frame** (single precision, whole metres) and returns `1` on success. The authoritative absolute position follows on the next tick. Use `engine_runtime_entity_move` for absolute placement. |
| `engine_runtime_entity_position` | `(id: String, axis: i64) -> f64` | Reads a player's authoritative absolute position (axis 0, 1, 2 for X, Y, Z) in double precision, or `0.0` when unknown. |
| `engine_terrain_edit` | `(op: i64, x: f64, y: f64, z: f64, radius: f64, strength: f64, material: i64) -> bool` | Edits the editor's authored terrain (op 0 raise, 1 lower, 2 smooth, 3 flatten, 4 paint) through the same validated path as the brush; false when refused or when the host has no terrain tool. See [TERRAIN_AUTHORING.md](TERRAIN_AUTHORING.md). |
| `engine_terrain_load` | `(name: String, material: String) -> bool` | Authoritative hosts (Server, Player, local authority): makes the terrain asset `name` (from the game's assets or package) the terrain the other three functions work on, replays the edits this world has already made (its persisted log), and sets the material graph asset that rebuilt chunks wear. True when loaded; calling it again for the loaded terrain is cheap. See [TERRAIN_RUNTIME.md](TERRAIN_RUNTIME.md). |
| `engine_terrain_raycast` | `(ox: f64, oy: f64, oz: f64, dx: f64, dy: f64, dz: f64, max_distance: f64) -> f64` | Distance along the direction to the authored terrain, or -1. |
| `engine_terrain_height` | `(x: f64, z: f64) -> f64` | Surface height of the authored terrain above (x, z), or -1e30. |
| `engine_vegetation_count` | `(entity: String) -> i64` | Authoritative hosts: copies in the scatter of the Vegetation entity with this instance id, or -1 when the entity is unknown or the host is not authoritative. See [VEGETATION.md](VEGETATION.md). |
| `engine_vegetation_nearest` | `(entity: String, x: f64, y: f64, z: f64, radius: f64) -> i64` | Index of the nearest intact copy within `radius` of the point (simulation frame), or -1. |
| `engine_vegetation_position` | `(entity: String, index: i64, what: i64) -> f64` | A copy's `what`: 0 x, 1 y, 2 z (simulation frame), 3 yaw (radians), 4 scale; NaN for an unknown copy. |
| `engine_vegetation_state` | `(entity: String, index: i64) -> i64` | 0 intact, 1 to 255 the game's own state (felled, harvested ...), -1 unknown copy. |
| `engine_vegetation_set_state` | `(entity: String, index: i64, state: i64) -> i64` | Sets a copy's state. Returns 1 when it changed, 0 when it already had that state (idempotent: grant a yield only on 1), -1 when refused (unknown copy, state outside 0..255, a limit reached). Persists with the checkpoint and replicates; clients stop drawing a copy whose state is not 0. |
| `engine_vegetation_modified` | `(entity: String) -> i64` | Copies of the entity whose state is not 0, or -1. |
| `engine_lod_level` | `(distance: f64, base_distance: f64, levels: i64, hysteresis: f64, current: i64) -> i64` | The terrain level of detail (0 = finest) for a chunk `distance` metres from the viewer; `current` (or -1) is kept inside the hysteresis band. Pure, exact at any absolute distance. See [INSTANCING_AND_LOD.md](INSTANCING_AND_LOD.md). |
| `engine_lod_seams` | `(level: i64, neighbours: Vector<i64>) -> i64` | The packed `seams` for a chunk at `level`, from 18 neighbour levels (-1 where nothing is loaded): the six face neighbours (-x +x -y +y -z +z), then the twelve edge neighbours (edge e runs along axis e / 4, at the low or high side of the first other axis (bit 0) and of the second (bit 1)). -1 on bad input. Pass it to `engine_field_mesh` / `engine_job_field_mesh` so chunks of different levels meet watertight.
| `engine_body_define` | `(id: i64, x: f64, y: f64, z: f64, extent: f64, gravity: f64) -> bool` | Defines a spatial body (a planet or moon) by centre, radius and surface gravity in m/s². Zones on it take its gravity. Define bodies before content that stands on them. |
| `engine_body_at` | `(x: f64, y: f64, z: f64) -> i64` | Returns the id of the body whose influence contains the absolute position, or `-1`. |
| `engine_active_game_id` | `() -> String` | Returns the active Game ID. |
| `engine_active_scene_id` | `() -> String` | Returns the active Scene ID. |
| `engine_request_scene_transition` | `(scene_reference: String) -> i64` | Queues a transition to a Scene in the active Game. The reference can be the Scene ID or its authored name. |

| `engine_contact_*` | see IMPACT_FEEDBACK.md | Server: the contact an `on_impact(tick)` plugin hook or an `on_collision_enter` behaviour hook is answering (other entity, point, normal, speed, impulse, both materials). |
| `engine_gameplay_haptic` | `(player: String, hand: i64, amplitude: f64, seconds: f64) -> bool` | Server: a controller pulse for one player (hand 0, 1, or -1 for both). Client plugins use `engine_client_haptic(hand, amplitude, seconds)`. |
| `engine_client_texture_pixels` / `_param` / `_graph` / `_generated` | see docs/RUNTIME_TEXTURES.md | Client: runtime textures sampled as `runtime:<name>`, from pixels the plugin computed or an Image Graph asset with params. |
| `engine_gameplay_decal_spawn` | `(decal: String, x, y, z, nx, ny, nz, size: f64) -> i64` | Server: an impact mark from a scene decal, seen by every player and by later joiners (DECALS.md). `engine_gameplay_decal_clear()` removes them all. |

Scene references are direct FRust strings. There are no hashes, numeric tokens,
or encoded identifiers in this API.

Entity values are opaque Engine entity identifiers. Plugins must treat them as
handles and pass them back to Engine capabilities rather than deriving their
own meaning from the numeric value.

The bundled `EngineLifecycle.frust` plugin demonstrates the contract by
finding a transform-bearing entity and moving it as simulation events arrive.

## Safety Rules

- Every capability validates entity handles before accessing the registry.
- Every registry operation takes `World::RegistryMutex()`.
- Capabilities are narrow functions, not raw pointers or C++ object access.
- Plugins declare every required host function in their manifest, so an
  incompatible plugin fails to load with a clear reason.

## Next Capability Groups

1. Entity lifecycle: create, destroy, name, and component-presence queries.
2. Transform and gameplay state: full position/rotation/scale, tint, and
   event-driven component changes.
3. Engine events: typed spawn, collision, input, and project events exposed
   through the FRust host lifecycle.
4. Visual authoring: NodeSystem graphs generate readable FRust source for
   gameplay automation; material graphs remain shader-generation graphs and
   generate GLSL through `ShaderComposer`.

The capability layer is intentionally incremental. A plugin gains only the
Engine functions it names in its manifest and the host has elected to supply.

## Game plugins: one host for local and remote play

A game's plugins are `<code root>plugins/<name>.plugin.json` plus a `.frust` module (see `Source/Plugins/GamePlugins.{h,cpp}`).
They are project files: editing, adding or deleting them changes the game without rebuilding the Engine.

| Concern | Where | Notes |
| --- | --- | --- |
| Discovery, manifest, capability validation | `plugins::Catalog::Discover` | Every `extern fn` must be a declared capability, and each capability must be allowed on the plugin's side (server, client or shared). Loading refuses a plugin that breaks this, naming it. |
| Server and shared plugins | `RuntimeWorldRunner::LoadPlugins` on the authority's `EngineFrustHost` | Hooks: `on_tick` and the gameplay events (`on_world_started`, `on_player_joined`, ...). |
| Client and shared plugins | `gameplay::ClientPresentation` | Hooks: `on_client_baseline`, `on_client_frame`. |
| Unload | `ClientPresentation::Stop`, `EngineFrustHost::unloadObjectBehaviors` | Unloads each module through the FRust runtime (its `on_unload` runs), destroys decor, stops audio and sequences. |

A client plugin may call `engine_client_leave_game() -> bool` to take its player out of the game, for an exit a game builds into its world (a portal, a door) instead of a menu. The host does it after the plugin call returns: Run Client in the editor closes the game window, the Player closes its game window as its close button would, and a remote game window quits. It returns false where the host offers no way out. The server cannot call it: an authoritative plugin publishes a value, and the client plugin that reads it decides.

`ClientPresentation` is the only client plugin host. A remote client (`RemoteGameWindow`) and local play (`GameClientContent`, which
the Player and Play in Editor use) both own one and drive it the same way: `Start` with the game's content, `Baseline` when the
world is (re)established, `Frame` every presented frame, `Stop` when the session ends. Local play also calls `Baseline` after a
scene transition, as a remote client does after a resynchronisation. Its state appears in `runtime.inspect` under `presentation`
(remote: the client snapshot; local: `local.presentation`): `active`, `plugins`, `decor`, `faults`, `voices`, `sequence`, `environment`.

Local play previously ran no client plugins; that was an Engine deficiency, not something a game could work around.

Known limitations: local play's client decor lives in the same world as the local authority (no instance id, so it is not selectable
or persisted); the fixture-only local mode (no authority) does not run client plugins; the plugin discovery smoke test
(`CreationEngineGamePluginsSmoke`) currently fails to link (zlib symbols missing from its link line), independent of this change.

## Gameplay text

| FRust function | Signature | Purpose |
| --- | --- | --- |
| `engine_gameplay_write_text` | `(key: String, value: String) -> bool` | Stores up to 4,096 UTF-8 bytes in the current gameplay key scope. An empty value erases the stored key. Durable sessions include this value in their normal checkpoint. |
| `engine_gameplay_read_text` | `(key: String) -> String` | Reads persistent text in the current gameplay key scope. An absent key returns an empty string. |
| `engine_gameplay_publish_text` | `(key: String, value: String) -> bool` | Publishes up to 512 UTF-8 bytes in the application snapshot. Game UI can bind the value with type `text` to `published.<key>`. |
| `engine_client_app_text` | `(key: String) -> String` | Reads a published text value from a client plugin. |
| `engine_text_byte` | `(value: String, index: i64) -> i64` | Reads a zero-based UTF-8 byte or returns `-1` when the index is outside the string. |


Use an application-specific length bound for display names. Owner-visible stored values use the same per-player publication limits as other keyed data.

## JSON

Read-only queries on JSON text, for game configuration such as session parameters (`docs/APPLICATION_PERSISTENCE.md`;
`engine_session_*` is a server capability). Any plugin side may use them. `path` is dot-separated, a numeric segment
indexes an array, and an empty path is the whole value. The last document parsed is kept, so reading many fields of one
text parses it once.

| FRust function | Signature | Purpose |
| --- | --- | --- |
| `engine_json_has` | `(json: String, path: String) -> bool` | Whether the path exists. |
| `engine_json_text` | `(json: String, path: String) -> String` | Scalars as text (`true`/`false` for booleans), objects and arrays as JSON, `""` when absent. |
| `engine_json_number` | `(json: String, path: String) -> f64` | Numbers, numeric strings and booleans (1/0); 0 when absent. |
| `engine_json_count` | `(json: String, path: String) -> i64` | Elements of an array or properties of an object; -1 otherwise. |
| `engine_json_key` | `(json: String, path: String, index: i64) -> String` | The name of an object's property `index`, `""` when out of range. |

## Managing a game's plugin files from the Developer API

`project.code.list`, `project.code.read`, `project.code.write` and `project.code.remove` (editor, with a game open) work on the open game's code files (`plugins/`, `audio/`, `cinematics/`), with paths relative to the code root. Writes and removals go to the project in the VFS and take effect the next time the game starts, so a plugin can be added, changed or removed with no Engine rebuild.
