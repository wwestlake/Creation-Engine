# Djehuti Engine Developer API

See [common runtime inspection](RUNTIME_PARITY.md#inspection-and-verification) for execution context diagnostics. Dedicated gameplay hosts also expose [read-only world session diagnostics and persistence](AUTHORITATIVE_GAMEPLAY.md#frust-and-inspection).
ENG-004 adds a local development interface for the graphical editor and the dedicated server. A typed command dispatcher owns validation, permissions and job state. Runtime commands execute on the Engine owner thread and use the editor’s Play transport or the dedicated server’s simulation loop. Persistence inspection uses the native persistence contract on a separate serial worker. HTTP, the CLI and the MCP adapter use the same command identifiers and contracts. Commands execute directly without model invocation.

## Enable and connect

The listener is disabled by default. Set the following environment variables in the Engine process’s launch environment. Generate each credential independently with a cryptographic random generator. For example, Python’s secrets.token_hex(32) returns a suitable value. Keep the two values in your local secret store or process environment.

| Variable | Effect |
| --- | --- |
| DJEHUTI_DEV_ENABLE | Set to 1 to enable loopback access. |
| DJEHUTI_DEV_PORT | Set a fixed TCP port or use 0 for an OS-assigned port. Defaults to 0. |
| DJEHUTI_DEV_READ_TOKEN | 32–64 characters from the URL-safe ASCII credential alphabet. Grants inspection. |
| DJEHUTI_DEV_CONTROL_TOKEN | Separate credential using the same format. Grants inspection and runtime control. |
| DJEHUTI_DEV_FIXTURE | Set to 1 to enable synthetic runtime and mount synthetic persistence data. |
| DJEHUTI_DEV_FIXTURE_ONLY | In the editor, set to 1 with fixture mode to bypass project setup for automation. |
| DJEHUTI_DEV_PROVIDER | Synthetic persistence provider. Choose memory (default), sqlite or rocksdb. |
| DJEHUTI_DEV_STORE | Explicit data directory for a durable fixture. Use a dedicated fixture directory. |
| DJEHUTI_DEV_LIMITS | Optional JSON object overriding the limits reported by discovery. |

The server prints its endpoint to stdout. With the editor in project mode, the Engine publishes the URL, API version, process mode and instance ID through Suite VFS at agents/engine-developer.json. The editor also logs the URL. Fixture-only editor runs use a configured port. Discovery can survive an abnormal process exit, so contact the endpoint and verify its process mode before use.

HTTP binds to IPv4 loopback. Clients pass Authorization: Bearer TOKEN on each request. The permitted Host values are 127.0.0.1:PORT and localhost:PORT. Browser Origin and HTTP upgrade requests are rejected. The two credentials are distinct ownership scopes for jobs, snapshots and query tokens. Clients sharing a credential share that scope.

The existing Suite AgentApi associates its listener with Virtual Engineer and accepts a single bearer permission. ENG-004 uses the Suite VFS JSON discovery convention and bearer scheme. Virtual Engineer can consume the authenticated HTTP contract just as a conventional client can. Engine-side callers can also use DeveloperApi::Submit with an already established access scope. Shared Suite components require no changes.

## Operations by process

| Capability | Editor | Dedicated server |
| --- | --- | --- |
| Inspect, pause, step, resume and stop | Current play-in-viewport runtime | Dedicated runtime |
| Start an authored scene | Current scene with the normal Play prerequisites | Suite project passed via --project with optional --game and --scene |
| Start a synthetic session | Explicit fixture opt-in | Explicit fixture opt-in |
| Persistence inspection | Mounted native session | Mounted native session |
| HTTP, OpenAPI, jobs, CLI and MCP | Available when enabled | Available when enabled |

The headless process begins stopped when launched with the Developer API enabled. Its existing --ticks mode remains the finite server smoke path. The editor uses its active scene for an authored start. An editor synthetic start temporarily saves the current scene, runs an empty scene in the actual viewport runtime, then restores the saved scene when stopped. The synthetic store is the current host-provided persistence mount. A native host can pass its own provider and session to DeveloperApi.

| Command | Permission | Arguments and result |
| --- | --- | --- |
| runtime.inspect | Read | Empty arguments. Reports session, execution mode, source, phase, tick and diagnostics. |
| runtime.start | Control | source is authored or fixture, subject to discovery and launch configuration. |
| runtime.pause | Control | Empty arguments. Running to paused. |
| runtime.step | Control | ticks from 1 through 120. Advances the simulation while paused and returns advanced. |
| runtime.resume | Control | Empty arguments. Paused to running. |
| runtime.stop | Control | Empty arguments. Running or paused to stopped. |
| runtime.patch | Control | Empty arguments. Live patching (docs/LIVE_PATCHING.md): swaps every changed Behavior Pod and plugin into the running game. The editor answers `{editor, clients}` (its Play world, then each game client); a server answers one report: `running`, `patched`, `unchanged`, `failed`, `added`, `removed`, `modules` (one line per module that did something) and `milliseconds`. `runtime.inspect` keeps the last one under `diagnostics.livePatch`. |
| persistence.info | Read | Empty arguments. Provider, capabilities, mounted session, latest revision and history floor. |
| persistence.snapshot.open | Read | Empty arguments. Opens a pinned snapshot and returns its token and revision. |
| persistence.snapshot.inspect | Read | snapshot. Reports the pinned revision. |
| persistence.snapshot.release | Read | snapshot. Releases its pin and query tokens. |
| persistence.record.get | Read | snapshot, namespace, collection and id. Returns a nullable record. |
| persistence.query | Read | snapshot, namespace, collection, limit, and optional index, prefix, lower, upper and cursor. |
| persistence.changes | Read | after and limit. Returns subsequent journal batches in commit order. |
| persistence.indexes | Read | snapshot, namespace, collection, and optional index. Reports published definitions and status. |
| persistence.query.explain | Read | Portable query arguments. Reports the selected index, scan or seek, bounds and residual filtering. |
| persistence.query.execute | Read | Portable query arguments with optional cursor. Returns records, plan, statistics and a continuation. |

Runtime start requires a stopped host. Step requires a paused host and stays paused. It uses the host’s simulation code without firing session start and stop callbacks. Inspection does not advance the simulation. A running session can advance between requests. Session identity identifies the most recent run until the next successful start. Stop resets the simulation tick. The editor shares status and playback state updates between the toolbar and API.

## HTTP, discovery and jobs

Read GET /v1/discovery for version, process mode, command availability, permissions, result and parameter schemas, and configured limits. GET /v1/openapi serves the generated OpenAPI 3.1.1 document. The command schemas in its x-djehuti-commands extension come from the same definitions used by discovery and input validation.

POST /v1/commands/runtime.step accepts an application/json body such as

~~~json
{"requestId":"748ab91755a848e5a0fd41759c78527ba","arguments":{"ticks":8}}
~~~

A successful submission responds with HTTP 202 and a job representation. Read GET /v1/jobs/748ab91755a848e5a0fd41759c78527ba until the job reaches a terminal state. A completed step can look like this

~~~json
{
  "id": "748ab91755a848e5a0fd41759c78527ba",
  "command": "runtime.step",
  "state": "succeeded",
  "cancellable": false,
  "deadlineExceeded": false,
  "result": {
    "session": "d942e1ba853a483d9c88bbe3a8de461e",
    "state": "paused",
    "source": "fixture",
    "tick": "8",
    "executionMode": "server",
    "lastError": "",
    "diagnostics": {"tickRateHz": 30, "authoredConfigured": false},
    "advanced": 8
  }
}
~~~

A job starts queued, may become running, and settles as succeeded, failed, cancelled or timed_out. DELETE /v1/jobs/{id} cancels a queued job and is safe to repeat for a cancelled job. Discovery reports which commands can be cancelled once running. Portable query execution observes cancellation and deadlines at safe provider boundaries. Runtime operations that have started finish at their safe boundary and can report deadlineExceeded with the actual outcome.

After losing a response, read the original request ID using the same endpoint and credential. If the job does not yet exist, resubmit exactly the same command and arguments under that ID. Reusing the ID for different work produces conflict. Finished results expire by time or retained-byte budget. The Engine keeps the deduplication entry for its lifetime and returns result_expired on repeat access after eviction. When the configured identity capacity is exhausted, new requests receive resource_limit. IDs and outcomes are scoped to one Engine process lifetime.

Requests are bounded by bytes, concurrent work, queue depth, deadlines and identity history. Responses and completed results have separate byte budgets. An oversized result produces resource_limit. Reduce the page size for a smaller result. Transport errors have an error envelope with code and message. Execution errors appear on the job with the same envelope fields. They include invalid_transition, retention_gap, snapshot_expired, cursor_expired and operation_failed.

## Persistence wire format

Namespace, collection, index, field and record identifiers use canonical RFC 4648 base64. Binary payloads use the same encoding. An absent binary payload is null and an empty payload is an empty string. Revisions, record/schema versions, journal positions and simulation ticks are unsigned decimal strings. An i64 typed field uses a signed decimal string. A text field encodes the native string’s bytes in base64, preserving embedded NUL and non-UTF-8 values. A real field uses a decimal string that round-trips a finite binary64 value. A bool field uses a JSON boolean. A null typed field has no value property.

~~~json
{"snapshot":"a422ab79dae4475e9187129a3c2f9030","namespace":"YXV0b21hdGlvbg==","collection":"cmVjb3Jkcw==","index":"dmFsdWU=","limit":1}
~~~

Preserve the snapshot and original query arguments, including limit, when adding the returned cursor for the next page. The continuation is scoped to the caller credential, mounted session, pinned snapshot revision, original query and expiry. Release snapshots at the end of inspection. Snapshot and continuation expiration are independent, and a continuation never extends its originating lifetime. Journal pagination uses next as the next after revision. An after position below historyFloor produces retention_gap. The journal revision position is a public position within the permitted mounted session. Query continuation tokens are opaque.

### Portable index queries

Start with persistence.snapshot.open. The catalog and query commands view the exact same pinned catalog as the records on that snapshot. Send snapshot, namespace, collection and limit to explain or execute. Optional arguments include where, index, primaryOnly, direction, allowScan and candidates. Direction is asc or desc. The index and primaryOnly options are mutually exclusive when primaryOnly is true. Omit both to let the planner select a deterministic index or primary order.

~~~json
{
  "snapshot": "a422ab79dae4475e9187129a3c2f9030",
  "namespace": "YXV0b21hdGlvbg==",
  "collection": "cmVjb3Jkcw==",
  "where": {
    "op": "and",
    "children": [
      {"op": "ge", "field": "dmFsdWU=", "value": {"type": "i64", "value": "0"}},
      {"op": "isPresent", "field": "bWVhc3VyZW1lbnQ="}
    ]
  },
  "limit": 8,
  "candidates": 64
}
~~~

Field identifiers use base64. Substitute a declared field for every comparison or presence test. Omit field from a leaf to address the record ID with a text operand. An optional compound predicate uses eq, ne, lt, le, gt, ge, isNull, isMissing, isPresent, and, or, and not. Pass allowScan true to execute a plan that requires a scan. The scan_required job error indicates that explicit consent is needed.

Statistics report evaluated candidates, provider pages, returned records, elapsed nanoseconds and whether the candidate budget caused a yield. When the result has a cursor, send it with the original arguments even if records is empty. The configured queryCandidates, queryPredicateNodes and queryPredicateDepth limits appear in discovery. Executing a portable query can be cancelled while running. The job settles at the next safe provider boundary. Index maintenance is available through the native application interface. [Native portable query reference](PORTABLE_PERSISTENCE_QUERIES.md)

## Game data

A running host with a game exposes the game's own databases (see [GAME_DATA.md](GAME_DATA.md)). Reads need the read token; every mutation needs the control token. Servers started from a package or fixture treat authored data as read-only.

| Command | Permission | Purpose |
| --- | --- | --- |
| gamedata.databases | Read | Named databases, scope, version, revision and whether saved to the project. |
| gamedata.schema.get / create / update | Read / Control / Control | Inspect, install, or migrate a schema (update copies records into the new version). |
| gamedata.record.get / put / erase | Read / Control / Control | Record CRUD, validated against the schema. |
| gamedata.query / count / referrers / indexes / changes | Read | Indexed queries with cursors, counts, reverse references, index status, change journal. |
| gamedata.transaction.begin / commit / rollback | Control | Multi-write transactions; pass the token to record.put/erase. |
| gamedata.import / export / save | Control / Read / Control | Bulk dataset exchange; flush authored data to the project. |

Set `DJEHUTI_DEV_LIMITS` (JSON with `requestBytes` and `responseBytes`) to raise the payload caps for bulk import/export.

## Scene authoring

The editor exposes its own scene authoring (capability `scene_authoring`). The commands run on the editor's message thread through the code its menus, viewport drops, panels and Save use, and the entity layer shared with the panels (`Source/Scene/SceneAuthoring.h`). An entity is read and written in the form a scene save writes, so what can be authored is exactly what is saved and nothing else is a second construction path. Edits change the open scene as a hand edit does; `scene.save` writes it to the project (VFS). Mutations are refused while the runtime is running or paused, because stopping restores the scene from before Play.

An entity is named by its instance id, or `#<id>` for one without. Its JSON form is `{ entity, parent, attributes: { name, instanceId, visible, locked, editorOnly, builtInKind, meshAssetId, ... }, components: { Transform: { posX, ..., rotX (radians), ..., scaleX, ... }, Tint, Material, RigidBody, Collider, Spawner, CharacterInstance, Attached, Joints, Behaviors, ObjectState } }`. A component with child nodes lists them in `items`, each with its `type`. `scene.components` returns every attribute and component with defaults and enumerations.

| Command | Permission | Arguments and result |
| --- | --- | --- |
| scene.list | Read | The project's games and the open game's scenes; which is open. |
| scene.open | Control | sceneId, optional gameId. Saves the open scene, then opens the chosen one. |
| scene.create | Control | name, optional template (scene template id, default DefaultScene). Saves the open scene, creates and opens the new one. |
| scene.save | Control | Saves the open scene and commits the project. |
| scene.assets | Read | Optional kind (render, objectDefinition) and search. Placeable assets with ids and versions. |
| scene.entities | Read | Optional name (substring) and under (an entity: its subtree). Entity summaries. |
| scene.entity.get | Read | entity. The entity in full. |
| scene.entity.create | Control | kind (empty, folder, spawner, playerStart, cameraMarker, triggerVolume, waypoint, audioEmitter, pointLight, spotLight, particleEmitter, decal, impactResponse, audioZone), optional name, parent, position, rotationDegrees, scale. |
| scene.entity.instantiate | Control | asset (render asset id or object definition id), optional version and the placement fields. Places it through its object definition, as a viewport drop does. |
| scene.entity.duplicate | Control | entity. Copies it and its descendants with fresh instance and spawn ids; joints and attachments inside the copy follow it. |
| scene.entity.remove | Control | entity. Removes it and its descendants, as Delete does. |
| scene.entity.set | Control | entity and any of attributes (null removes one), components (an object merges, null removes), parent (a reference, or null for the root), position, rotationDegrees, scale. Transform changes go on the editor's undo stack. A locked entity must be unlocked in the same call. A field the entity's components do not have (a misspelling, a field of another component) fails the whole call with `invalid_input` naming each one, and nothing is changed; `scene.components` lists the fields. Fields of free-form components (ObjectState, CharacterInstance) are not checked. |
| scene.components | Read | The component and attribute catalog. |
| scene.materials | Read | Installed materials and the project's material library diagnostics. |
| scene.material.save | Control | name, and graph (the shared .frgraph text) or nodes `[{id, type, values: {pin: number, bool, string or [r, g, b]}}]` with links `[{from: "node.outputPin", to: "node.inputPin"}]`. Saves the named material asset in the open game (`materials/<name>.material`) and installs it, as Compile and Save in the Material Graph panel does: the graph must compile and every `asset:<id>` texture must resolve, else nothing is written. Returns the asset id, version, dependencies (the textures) and any problems. An entity uses it through its `materialName` attribute, which the scene saves. Example: `{"name": "Test", "nodes": [{"id": "t", "type": "material.texture.sample2d", "values": {"texture": "asset:<id>"}}, {"id": "out", "type": "material.surface.output"}], "links": [{"from": "t.color", "to": "out.baseColor"}]}`. |
| scene.material.assign | Control | meshAsset, material. Points the mesh asset's material slot at the material, as the Material Graph panel does. Returns persisted false: the editor keeps this assignment for the session only. |
| scene.presentation.get / set | Read / Control | sun (direction, color, intensity), pointLights (up to 4: position, color, intensity), environment (enabled, timeOfDay, fogDensity, overcast), shadows (enabled, sunDistance, sunResolution, spotResolution), post (enabled, exposure, tonemapper, bloomIntensity, bloomThreshold, contrast, saturation, tint, vignette, fxaa, ambientOcclusion, aoRadius, aoIntensity; see docs/RENDERING.md); get adds the editor camera. Presentation belongs to the viewport, not the scene: persisted false. |
| scene.select | Control | entity, or empty to clear. |
| scene.delete | Control | sceneId, optional gameId. Deletes a scene as the Content Browser does; a game keeps at least one scene, and an open scene closes to the entry scene. |
| scene.undo / scene.redo | Control | Undo or redo the last scene edit: any entity change (transform, attributes, components, parenting) and entities created or removed, whichever panel, gizmo or command made it (docs/EDITOR_UNDO.md). Returns `done` and the scene history. |
| editor.history | Read | The scene's undo history (`undo`, `redo`, labels, `bytes`, `baselineEntities`, `lastCaptureMs`, limits) and each open graph panel's. |
| editor.graph.inspect | Read | panel (`material` or `behavior`), optional pod. The panel's graph as .frgraph text with its undo history. |
| editor.graph.replace | Control | panel, optional pod, graph (.frgraph text). Replaces the panel's graph, recorded as one undoable graph edit. |
| editor.graph.undo / editor.graph.redo | Control | panel, optional pod. Undo or redo the panel's last graph edit, as Edit > Undo does while the panel has the focus. |
| editor.pod.open | Control | pod, optional create (`graph` or `source`). Opens a Behavior Pod in the Pod editor, making it first when create is given and the project has none. |
| editor.pod.source | Control | pod, source. Replaces an open Source Pod's FRust text in its editor, as typing does. |
| editor.pod.save | Control | pod. The Pod editor's Save: persists the Pod, and a running game takes it as a live patch. Returns the editor's status line. |
| editor.view | Read | The editor camera: mode (perspective, top, front, right), position, forward, up, halfHeight (parallel views), focusing, the snap settings and the last surface snap. See docs/EDITOR_VIEWS.md. |
| editor.view.set | Read | Optional mode, position {x,y,z}, target {x,y,z}, halfHeight. Switches the view (Alt+1..4) and/or places the camera. |
| editor.view.focus | Read | entity. Frames the entity's bounds (F, View > Frame Selected): a 0.3 s glide; parallel views also fit their height. |
| editor.snap.set | Read | Optional grid, gridMeters, surface, angle, angleDegrees. The Transform panel's snap settings. |
| editor.pointer | Control | x, y (viewport pixels) or world {x,y,z}; down true/false. Moves the mouse pointer over the viewport as the user would, so picking, gizmo drags and surface snap run on the real path. |
| editor.profile | Read | Optional traceLimit (1-512, default 40), function, entity, open. Frame times, the cost of each pass of a drawn frame and of each stretch of a simulation tick with every script module's own cost, and the graph trace. open true also opens View > Profiler. See docs/PROFILER.md. |
| editor.ui.document | Read | The open game's interface package (ui/interfaces.json), as the Interface Designer saves it. docs/GAME_UI.md. |
| editor.ui.document.set | Control | document (the package object). Validates and saves it, as the Interface Designer's Save does. |
| editor.localization | Read | The open game's string table (localization/strings.json) and its problems. docs/LOCALIZATION.md. |
| editor.localization.set | Control | table (the string table object). Validates and saves it; returns it as read back, with its problems. |
| scene.particles | Control | entity, action (play, stop, burst, restart, spawn, rate), optional count, position, value. Controls a particle emitter in the editor's live preview; see docs/PARTICLES.md. Play, stop and rate change the component (saved like an edit); burst, restart and spawn do not. |
| scene.capture | Control | Writes the editor viewport's next drawn frame to logs/captures/editor-*.png beside the executable and returns its path. |
| scene.textures | Read | The editor viewport's runtime textures (`runtime:<name>`): size, revision, source, state, count and timing. See docs/RUNTIME_TEXTURES.md. |
| scene.texture.set | Control | name, plus graph (Image Graph asset), optional output and params; or width, height, pixels (linear RGBA, up to 256 x 256) and optional data. Makes a runtime texture; allowed while the runtime plays. |
| assets.report | Read | Optional kind, search, limit. The project's size, memory and dependency report: every asset's stored bytes, versions, what it depends on and what uses it, compressed-texture state, unused assets, references that name nothing, totals by kind, the pack assets the open scene places, and what the editor view holds in video memory. See docs/ASSET_PIPELINE.md. |
| content.layers | Read | None. The open game's content layers (`engine/games/<game>/layers/<id>/`): every layer with version, kind, files, digest and problems; the saved load order (lowest priority first); conflicts (`path`, `winner`, `overridden`); base paths replaced and paths added; problems (any refuses the stack); the content identity the connect check uses; and a one-line summary. See docs/CONTENT_LAYERS.md. |
| content.layers.set | Control | enabled (layer ids, lowest priority first). Composes the order and saves it as the game's load order, or refuses it with its problems (unknown layer, requirement not loaded first, invalid layer). The next play or client start uses it. Returns the report. |
| content.layer.write | Control | layer, path (`layer.json` or `files/<logical path>`), text or base64. Writes one file of a layer in the open game. Returns the report. |
| content.layer.remove | Control | layer, optional path. Removes one file of a layer, or the whole layer. Returns the report. |
| assets.textures.compress | Control | Optional everything, wait. Builds the compressed form of texture assets that lack an up-to-date one (all with everything). With wait it builds on the editor thread and returns the results; otherwise it queues them for the background builder. |

## Game clients (editor)

The editor's game client windows (**Game > Run**, **Game > Run in VR**) can be opened, driven and observed without the
operator's mouse or keyboard, so a change can be checked in the running game while someone else uses the desktop.

| Command | Access | Arguments | Result |
| --- | --- | --- | --- |
| `game.client.open` | control | `vr` (boolean) | Opens a client for the editor's open game and scene, as the Game menu does. The game's catalog is read again from the project first. |
| `game.client.close` | control | | Closes every game client. |
| `game.client.inspect` | read | | The newest client's diagnostics plus `phase`, `camera` (`position`, `forward`, `mode`) and `player` (`handle`, `position`, `yaw`). `textureStreaming` and `assetMemory` give the client's streamed textures and video memory by asset (docs/ASSET_PIPELINE.md). `gameplay.integrity` is the implausible-behaviour record (docs/AUTHORITATIVE_GAMEPLAY.md). |
| `game.client.input` | control | `actions` (`{name: perMille}`), `lookX`, `lookY` | Holds the named input actions until the next call that sends `actions` (`{}` releases all); adds mouse-look counts. Works without the window having the keyboard. |
| `game.client.capture` | control | | Writes the next drawn frame of the newest client to `logs/captures/*.png` beside the executable and returns its `path` (the file appears when the frame is drawn). |
| `game.client.audio.capture` | control | `seconds` (0.1..30) | Records the next `seconds` of the newest client's sound mix to `logs/captures/client-N-audio-*.wav` and returns its `path` (the file appears when complete). Needs an open sound device. See [AUDIO.md](AUDIO.md). |

With `DJEHUTI_DEV_VR_FIXTURE=1`, **Run in VR** uses the simulated headset for the authored game too, and `vr.input` drives it.

## CLI and MCP

Both tools use Python 3.9 or later and the standard library. Set DJEHUTI_DEV_URL and inject one credential as DJEHUTI_DEV_TOKEN in the tool process. The client connects directly to literal IPv4 loopback.

~~~powershell
python -B scripts/developer_api.py discover
python -B scripts/developer_api.py openapi
python -B scripts/developer_api.py run runtime.inspect
python -B scripts/developer_api.py job 748ab91755a848e5a0fd41759c78527ba
~~~

To call from an MCP client, configure a stdio server command of python with arguments -B and the absolute path to scripts/developer_mcp.py. Supply DJEHUTI_DEV_URL and DJEHUTI_DEV_TOKEN through the client’s environment or secret injection. The adapter negotiates the protocol version, lists allowed and available commands with their schemas, and executes tools through the Engine HTTP endpoint. The optional tools/call metadata field org.djehuti/requestId preserves caller-generated retry identity. The developer.job tool retrieves the job after a disconnect. [MCP lifecycle specification](https://modelcontextprotocol.io/specification/2025-11-25/basic/lifecycle), [MCP tools specification](https://modelcontextprotocol.io/specification/2025-11-25/server/tools).

## Verification and dependency

The native Developer API conformance test exercises all three providers with a native write between API snapshots. The Python integration test launches real processes, covers HTTP, CLI and MCP, and exercises API permissions and lifecycle. Run it against the editor with the normal editor instance closed.

~~~powershell
ctest --test-dir build -C Debug -R developer_api --output-on-failure
python -B tests/DeveloperApiIntegration.py --editor build/CreationEngineEditor_artefacts/Debug/DjehutiEngineEditor.exe --work build/developer-api-tests
~~~

The HTTP transport uses cpp-httplib v0.67.0 under the MIT license. CMake pins the source archive checksum. The adapter and CLI have no Python package dependencies. [cpp-httplib source and license](https://github.com/yhirose/cpp-httplib/tree/v0.67.0).
