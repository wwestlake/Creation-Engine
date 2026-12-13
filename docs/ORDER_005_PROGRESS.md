# Order 005 — Engine Development Completion Program: progress

Order issued 2026-12-02. Working branch `feat/order-005-engine-completion` (cut from master `ea46edb`).
This file is the durable record: a context transition is not grounds for redesign; resume from "Immediate next action".

## Current phase

Phase 9 (acceptance) done on a bounded basis; branch ready for review. Phases 1-3 complete; 4, 5, 6, 7, 8 are first slices (see each section and "Not done").

## Completed capabilities

### Phase 1 (verified)

- **Physics queries** (`Source/Physics/PhysicsWorld.{h,cpp}`): `Overlap` (sphere, box, capsule; sensors optional; per-zone),
  `Contents` (what is inside a volume), `Contains`.
- **Attachments**: `AttachedComponent`; the child follows its parent's pose every step, a body it has becomes kinematic and is
  restored on `Detach`; cycles are refused.
- **Joints**: `JointComponent`/`JointSpec` (fixed, hinge, slider, distance, point), limits, velocity/position motors. Specs are
  pure data with local anchors; the constraint is rebuilt whenever both bodies exist, so joints persist, survive streaming and
  die with their bodies.
- **Entity identity for the physics layer**: `PhysicsWorld::SetEntityIdentity` (the physics layer knows no scene types);
  `RuntimeWorldRunner` installs the instance-id resolver.
- **Persistence**: `Attached` and `Joints` in `EngineSceneSerializer`; `Joints` is stripped from client snapshots.
- **Runtime objects from definitions**: `ObjectDefinition` carries physics (body + collider, incl. sensors);
  `ObjectDefinitionCatalog::LoadAll(GameResources)` / `LoadFrom`; `RuntimeGameSource::readObjectDefinitions`
  (wired in `FromResources`); `WorldSession` holds the catalog; `SpatialWorld::Spawn` instantiates a definition with all its
  parts as runtime-created entities, `QueueDestroy` removes the object and every part parented under it.
- **FRust bindings**: `engine_object_spawn`, `engine_entity_instance_id`, `engine_physics_overlap`, `engine_physics_contents`,
  `engine_physics_contains`, `engine_entity_attach`, `engine_entity_detach`, `engine_joint_create`/`destroy`/`motor`/`position`/`live`
  (plus the existing `engine_runtime_entity_destroy`, which now takes parts with it).

### Phase 2 (verified)

- Private per-player state: `my_*` keyed arrays replicate to their owner only (`WithPrivateState`), persist per player, survive
  restart; server-only keys never leave the server. Server scripts act on another player via `engine_gameplay_scope_player`.
- Enumeration: players (count/id/entity/online), entities (`engine_entity_list`), object definitions.
- General transform get/set (`engine_entity_set_transform`, `engine_entity_transform`).
- UI: arrays readable as `published.<key>.<i>`; drag-and-drop via `dragPayload`/`dropTarget` and a `drop` event.
- Docs: `docs/AUTHORITATIVE_GAMEPLAY.md` section added. Typed requests already existed (arguments).

### Phase 3 (server + headless client verified; Editor window wiring built separately)

- **Plugin model** (`Source/Plugins/GamePlugins.{h,cpp}`): a plugin is `<code root>plugins/<name>.plugin.json` (`name`, `version`,
  `side` server|client|shared, `module`, `requires`, `capabilities`) plus its `.frust` module. Discovery validates unique names,
  module path confinement, that every `extern fn` is a declared capability, that every capability is one the side may use
  (client plugins cannot reach authoritative functions), dependency existence/side compatibility, and cycles. `LoadOrder` gives
  dependencies first. Plugins under the code root are packaged by the existing exporter automatically.
- **Server**: `RuntimeGameSource::readPlugins`; `RuntimeWorldRunner::LoadPlugins` loads server+shared plugins before play; a
  plugin that fails to compile stops the world with a sentence. `EngineFrustHost::loadGamePlugin` (a manifest is synthesized from
  the descriptor), `callPluginHook`: plugins receive `on_tick` and every gameplay event (`on_world_started`,
  `on_gameplay_request`, ...) beside the authored behaviors; faults disable only that plugin.
- **Client** (`Source/Plugins/ClientPresentation.{h,cpp}`): runs client+shared plugins against replicated state with
  `engine_client_app_length/value`, `engine_client_decor_spawn/move/destroy/count`, `engine_client_player_position`; hooks
  `on_client_frame`, `on_client_baseline`. Decor is instantiated from object definitions into the client world only, without an
  instance id (not selectable, never replicated); a baseline resync drops it and the plugin rebuilds it. Wired into the console
  client probe (`--client-fixture`) and `RemoteGameWindow`.

### Phase 4 (partly done)

- Compact generated-geometry replication (4.1x smaller on a smooth surface; exact positions/uvs; persistence stays exact).
- View limits raised (4 MiB -> 64 MiB, 360 -> 5,600 pieces, 512 -> 8,192 entities; deadline scales with size).
- Terrain edit log stored in 4,096-edit segments (cap 100,000 -> 1,000,000; an edit no longer rewrites the whole log).
- NOT done: client-side regeneration from the volume (geometry still replicates), the editor-only finer-chunk flange step at a
  level-of-detail boundary (runtime meshes at one level, so it does not occur in play), caves / geology authoring / chunk
  streaming LOD tools beyond what Order 003 delivered.

### Phase 5 (first slice only)

- **Environment** (`Source/Render/Scene/Environment.h`): a time of day drives the sun (direction, colour, strength), the sky
  gradient with sun disc (`programs/sky.{vert,frag}`, drawn first from each pixel's view ray, VR frusta included), exponential-
  squared distance fog (`library/environment.glsl`, in `pbr_lit` and `material_host`) and the ambient term. Disabled by default
  (renderer unchanged). `ViewportComponent::SetEnvironment/GetEnvironment`.
- **Control**: client plugins call `engine_client_env_set(key, value)` (`enabled`, `time_of_day`, `fog_density`, `overcast`);
  a server script can publish the time of day (`engine_gameplay_publish_int`) for a client plugin to read. Nothing is an entity or
  replicated. The terrain demo game ships a client plugin (`evening`) that sets 17:12 and light fog.
- NOT done: shadows, vegetation instancing / procedural scatter, water, weather, particles, post-processing, clouds.

### Phase 6 (first slice: runtime mixer + FRust control)

- **Mixer** (`Source/Audio/RuntimeMixer.{h,cpp}`, device-free; separate from the editor's `AudioPreviewPlayer`): voices positioned in the
  world, heard from a listener (camera, per frame); inverse-distance falloff to silence at max distance, equal-power pan, pitch,
  loop, stereo/mono clips at any rate, buses (sfx/music/ambient/ui) plus master, 64-voice cap with quietest-voice stealing.
  `RuntimeAudioOutput` plays it through the default device, opened lazily once a voice exists (no device = silent, still runs).
- **Control**: client plugins call `engine_client_audio_play/stop/move/set/bus/voices` (a voice is held until the frame's plugin
  hooks end, so it can be configured first). Clips are read from the game's `audio/` folder under the code root (packaged
  automatically by the exporter) and decoded on first use. `RemoteGameWindow` feeds the listener and opens the device.
- Tests: `CreationEngineRuntimeAudioSmoke` (decode, pan, distance, buses, loop/one-shot, pitch, cap); `ObjectIntegration.py`
  (client plugin starts a looping positioned voice; probe renders it, peak > 0; verified with the sqlite provider).
- NOT done: real-device listening check, Doppler/occlusion/reverb, streaming of long music, event-driven sound cues beyond
  plugins reacting to replicated state, import of Creation Station audio assets by id (clips are looked up by file name).
- Since added (Strataforge capability gaps, Dec 2026): a clip named `asset:<id or version id>` is read from the registered
  audio asset (`AssetKind::audio`) with that identity through the game's catalog, wherever its publisher (Djehuti Station or
  an import) stored it (`assets::FindAudioAsset/ReadAudioAsset`, `Source/Assets/GameResources.h`). Bare names still read
  `audio/<name>` under the code root. Export carries every registered audio asset of the project. Compile-unverified.

### Phase 7 (first slice: joint servos)

- Audit: joints (fixed/hinge/slider/distance/point, velocity and position motors, persisted) came from Phase 1; animation is clip/crossfade/
  procedural locomotion (`Source/Animation`).
- **Servo** (`JointSpec::servo*`, `PhysicsWorld::SetJointServo/JointAtGoal`, FRust `engine_joint_servo(a,id,goal,speed,force)` and
  `engine_joint_at_goal`): a position motor whose command travels toward the goal at a limited rate, stiff (20 Hz spring) so it holds
  under load; starts from the joint's current position (no snap); state persists with the joint (scene serializer).
- Test: `ObjectIntegration.py` (sqlite) swings the sagging door hinge to +0.4 rad, asserts it reaches the goal and passes through
  intermediate angles. 
- NOT done: IK (two-bone/chain), animation layering/blend masks, authored multi-joint mechanism assets, vehicle/wheel articulation.

### Phase 8 (CIN-00 audit + CIN-01 foundation + client playback)

See `docs/CINEMATICS.md` (traceability matrix, what exists, what does not). Built: sequence asset/evaluator/player
(`Source/Cinematics`), client-plugin control (`engine_client_sequence_*`), camera takeover in `RemoteGameWindow`. Verified by
`CreationEngineSequenceSmoke` and `ObjectIntegration.py`. NOT built: timeline UI, optics, track adapters, take recorder,
multi-camera render targets / video export, geology production demo (CIN-02..CIN-08).

## Verification

| Item | Result |
| --- | --- |
| `CreationEnginePhysicsInteractionSmoke` (native: overlap, containment, attach/detach, hinge motor, pendulum, joint death) | PASSED (Debug) |
| `CreationEngineServer` build with the Phase 1 changes | PASSED (Debug) |
| `tests/ObjectIntegration.py` (spawn from definitions, overlap/contents/contains, attach, hinge, destroy with parts, restart recovery) | PASSED (Debug, sqlite) |
| `ObjectIntegration.py` extended: two players, private inventory/stats, scoped grant, enumeration, transforms, private state after restart | PASSED (Debug, sqlite) |
| `CreationEngineGameUiSmoke` incl. array binding and drag/drop | PASSED (Debug) |
| `CreationEngineGamePluginsSmoke` (catalog validation, side rules, dependencies, cycles, load order) | PASSED (Debug) |
| `ObjectIntegration.py` + plugins: server plugin lifecycle/tick/request hooks; client plugin made 3 local decor from the replicated inventory, rebuilt after resync, server entity count unchanged | PASSED (Debug, sqlite) |
| `CreationEngineGeometryCodecSmoke` (compact round trip, exact positions/uvs, normals, weight sums, truncation refused) | PASSED (Debug) |
| `tests/TerrainDemo.py` with rebuilt templates (new Server and Player): authoring, export, server run 1, restart survival of edits (segmented log), local Player, desktop client (>= 8 meshes installed from compact geometry, material, capture), VR client joined (frames, >= 8 meshes) | PASSED up to the VR walk |
| `TerrainDemo.py` VR-client walk (simulated thumbstick moves the capsule 6 m within 40 s) | FAILS identically on the pre-Order-005 packaged binaries (run before any Phase 3/4 template rebuild), so it is not caused by this order; recorded as a known failure |
| `CreationEngineEnvironmentSmoke` (sun, sky and fog maths through the day: noon/midnight/sunrise/sunset, continuity, wrap, overcast) | PASSED (Debug) |
| `ObjectIntegration.py`: client plugin sets enabled/time_of_day/fog from a server-published time of day | PASSED (Debug) |
| `TerrainDemo.py`: the packaged Player loaded the exported `evening` client plugin and applied the environment (`player-desktop-joined`, `docs/images/order005-phase5-player-environment.png`: the shaders compile and the ground renders; the camera looks down, so the sky is not visible in it) | PASSED up to the VR walk (known failure) |
| Not yet re-run: full regression (reserved for final acceptance) | - |

## Commits and PRs

- Branch `feat/order-005-engine-completion`, 12 commits on master `ea46edb`; one PR (see PR link in the final report). `ea656cf` P1, `9c08de0` P2, `8c13335`/`394f68d`/`1764091` P3, `b835270` P4, `3d52b7b` P5, `a34f5b9` P6, `55ab145` P7, `aeaa6e0` P8, `ee9e987`+`136535c` build optimization.
- `9c08de0` Phase 2; `8c13335` + following Phase 3 (server, client presentation).

## Known failures

- `TerrainDemo.py` VR walk timeout (see Verification); reproduces on pre-Order-005 Player/Server templates. Unrelated to Order 005; not yet diagnosed.

## Backlog (unrelated deficiencies found; not in scope)

- TerrainDemo `KeyError: 'edits'` seen once (flaky, undiagnosed). VFS service lock can fail Editor post-build staging (stop the service, rebuild). Joint liveness across restart only covered by counts.
- Engine is build-optimized (docs/BUILD.md, docs/BUILD_OPTIMIZATION_METHOD.md); outstanding build opportunities listed there. Other apps not reviewed.

## Remaining work

- Phase 1 note: desktop request (reach-checked) and VR select/grab/release already exist (`VrAuthority.cpp`); the new overlap/attach/joint bindings are what FRust handlers use for use/hold logic. A joint's body state persistence across restart is covered only for object counts, not joint liveness.
- Phases 2–9 as in the order.

## Immediate next action

Review the PR. Then continue the Engine plan with the "Not done" items per phase (Phase 8: CIN-02..08 per docs/CINEMATICS.md).

## Phase 6 verification notes (2026-12-02)

- RuntimeAudioSmoke passes; ObjectIntegration (sqlite) passes with the audio asserts; Editor and Player (Templates) compile and link.
- TerrainDemo: second run reaches the known VR-walk timeout (pre-existing); one run failed earlier with `KeyError: 'edits'` in the authoritative phase (flaky, not diagnosed; recorded in backlog).

## Phase 9 acceptance (2026-12-03, bounded; Debug)

| Check | Result |
| --- | --- |
| Editor, Player, Server, Templates build | PASSED (built one target at a time) |
| Editor starts and stays up 15 s; Player starts and stays up 6 s | PASSED (no further UI checks) |
| `SequenceSmoke`, `RuntimeAudioSmoke` | PASSED |
| `ObjectIntegration.py --provider sqlite` (objects, joints, servo, audio, sequence, recovery) | PASSED |
| `GameplayIntegration.py` (sqlite and rocksdb gameplay + recovery) | PASSED |
| `TerrainDemo.py` with the packaged Player after the shared-library change | Player joined and ran; fails at the known VR-walk timeout (pre-existing) |
| Full ctest regression, clean build | NOT RUN (by instruction; build-all is not used) |

## Honest status

Phases 1-3 are complete. Phases 4-8 are first slices: what is missing in each is stated in its section above and in `docs/CINEMATICS.md`
(not built: timeline editor UI, camera optics, take recording, movie/image-sequence export, multi-camera). Known failure: TerrainDemo VR walk.

## Release engineering addendum (Order 006, 2026-12-03)

Order 005 left only Debug builds verified. Release/cloud findings (project-wide `JUCE_INCLUDE_ZLIB_CODE=0`, zlib include path, `JuceHeader.h` ordering, cloud checkout layout, S3 LLVM, rehearsal method) are in `docs/BUILD.md` ("Release (cloud) build requirements"); progress and results are in `docs/ORDER_006_PROGRESS.md`.
