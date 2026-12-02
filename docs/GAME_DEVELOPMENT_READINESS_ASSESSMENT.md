# Game development readiness assessment

Order 004, 2026-12-02. Assessment only: no engine feature was built and no test was added. Sources: the Engine docs and source tree at Engine `master` (after Order 003, commit 09625d0), the Suite apps beside it, and the game repository's design documents (`D:\0000-VRGame`, `Game_Concept_Overview.tex`, `NOTEBOOK.md`). Claims come from reading the documents and code and from the Order 003 verification runs. Nothing was re-run for this document, and where a claim rests only on a document it says so. All measurements anywhere in the Engine docs are Windows 10, i5-6500, Radeon RX 480, **Debug** builds.

The target game: a persistent multiplayer survival game in a geologically generated world. The player starts in a secluded mountain valley with a shelter, agricultural equipment and provisions. The design documents describe a VR-first voxel open world with a CGEF (chronological geological event fields) generator, server-only secrets, lazy-time simulation and one authoritative edit function. This assessment measures the engine against that.

## 1. Summary

**The engine can begin game development now.** The hard, risky infrastructure exists and was verified end to end: authoritative multiplayer with durable worlds, streamed spatial regions, a modifiable volumetric terrain with collision, a character with locomotion animation, FRust gameplay scripting with persistence and typed client requests, game UI, VR input, standalone packaging.

**What is missing is the gameplay-facing layer.** The engine has no notion of an item, an inventory, a container, a placeable structure or a crop, by design: those are game logic in FRust. But FRust cannot yet *create* most of what that logic needs, because the host surface lacks runtime spawning of authored objects, a terrain material query, audio, lighting control and any client-side scatter or particle facility. Rendering has no shadows, sky or vegetation.

| Rating | Capabilities |
|---|---|
| **Usable now** | Persistent multiplayer, FRust scripting (server side), game UI, terrain authoring / baking / authoritative digging, character locomotion |
| **Usable with workarounds** | Large terrain (limited by replication), physical objects (Jolt bodies through FRust, VR grab), asset import (Blender through the Bridge), client extensions (UI scripts only) |
| **Missing, blocks a named gameplay feature** | Runtime spawn of authored objects, terrain material query and extraction yield, containment volumes, vegetation, shadows and sky, runtime audio, per-player inventory replication |

**Immediate production blockers** (stop the first playable slice if the slice includes the named feature): section 3, items B1, B2, B4 and B5. **Everything else** can be developed as the game requires it (section 4).

**Recommended first milestone:** "The Valley Homestead": walk out of a shelter in an authored valley, dig and fill ground, take resources into an inventory, plant and harvest a crop, place one building piece, shared by two players on a dedicated server with a restart that keeps all of it. Minimum engine work: the items in section 6.

## 2. Capability assessment

Legend for item 4: **Blocks start** = game development cannot sensibly begin without it. **Blocks slice** = needed by the first milestone. **Later** = can be developed as the game requires it.

### 2.1 Large, explorable geological environments

| | |
|---|---|
| **Implemented** | `TerrainVolume`: a chunked scalar field with four-material blending, edit log, packing (`EngineCore/include/engine/terrain_volume.h`). Surface Nets meshing with a four-layer blend (`scalar_field_mesher.h`, `Source/Scene/FieldGeometry.cpp`). Terrain level of detail with seam flanges (`terrain_lod.h`). Spatial regions: `RegionGrid` addressing, streaming residency, eviction to cold cache, per-player interest (`spatial_address.h`, `Source/Gameplay/SpatialBindings.cpp`). Large-world arithmetic: double precision positions, zones, bodies, per-zone physics (`large_world.h`, `zones.h`). Deterministic numerics including counter-based random (`deterministic_math.h`). Layered triplanar terrain material, eight layers and four per vertex (`MATERIAL_LAYERS.md`). Editor Terrain panel: generate (seeded fractal noise with height and slope layering), sculpt, paint, debug views, save as a terrain asset (`Source/Views/TerrainPanel.*`, `Source/Terrain/`). Bake into scene entities (`Source/Terrain/TerrainBake.*`). |
| **Usable now** | Authoring a terrain in the editor, baking it, exporting it, and walking it in the Player and Server. The 128 m demonstration (16 chunks at 2 m cells, 10,674 triangles) was verified (`TERRAIN_RUNTIME.md`, `ORDER_003_COMPLETION_REPORT.md`). FRust can also mesh any sampled field chunk on a worker (`engine_field_mesh`) and submit raw geometry, which is the path a seed-based generator would use (`SPATIAL_WORLD.md`). |
| **Partial or missing** | (a) **The CGEF geology generator does not exist.** It is a design (`CGEF_Software_Design.tex`). The editor generator is fractal noise with height and slope rules, with no geological history, strata, faults or ore. (b) **Replication cap:** a whole-view synchronization is capped at 4 MiB and baked geometry travels as document text, about 70 KB per 16-cell chunk. A 128-chunk terrain at 1 m cells failed; a Debug client stalled assembling it. The demonstration runs at 1.4 MB. Per-player interest (region size, stream radius) bounds a view, but a large streamed terrain on this path is unmeasured. (c) **One loaded terrain volume per world,** loaded whole by name (`engine_terrain_load`); the volume is not streamed or generated on demand. (d) **Baking is not a button;** it runs from `--build-terrain-demo`. Baked chunks are a single level of detail, so the LOD system is not used by baked terrain. (e) Region churn: at 32 m regions the Debug server thrashed (ticks up to 2 s); 64 m regions with radius 1 worked. (f) The spatial directory is capped at 3,582 cells; a view at 512 entities; a cell at 1,024 entities. (g) 4e9 m end to end operation is unverified. Water, caves-as-features, and rivers do not exist. |
| **Blocks start?** | **No.** A valley of a few hundred metres can be authored and baked today and the replication cap forces an early, deliberate decision rather than a fix before starting. It **blocks slice** only if the slice needs more than about 250 m square of replicated ground (section 6, E1). |
| **Where** | `docs/SCALAR_FIELD_TERRAIN.md`, `TERRAIN_AUTHORING.md`, `TERRAIN_RUNTIME.md`, `SPATIAL_WORLD.md`, `INSTANCING_AND_LOD.md`, `ORDER_003_COMPLETION_REPORT.md`; `Source/Terrain/`, `Source/Scene/FieldGeometry.*`, `Source/Gameplay/SpatialBindings.cpp`, `EngineCore/include/engine/` |

### 2.2 Terrain excavation, modification and resource extraction

| | |
|---|---|
| **Implemented** | `TerrainVolume::Apply` (raise, lower, smooth, flatten, paint) with validated radius, strength and material. FRust `engine_terrain_edit`, `engine_terrain_raycast`, `engine_terrain_height`, `engine_terrain_load` on the Server, Player local authority and local Run Client. Accepted edits append to a persisted log (`terrain_edits`, 8 words per edit, at most 100,000 edits), rebuild exactly the touched chunks on `JobScheduler` workers, and install surface and collision with `SubmitSurface` / `SubmitCollider`, which replicate. Restart replays the log. (`Source/Gameplay/TerrainBindings.cpp`, `WorldSession`.) |
| **Usable now** | Server-authoritative dig and raise driven by a typed client request, handled by a running Pod, with refusal of invalid requests. Verified: dig lowered ground 12.55 to 10.78 m and the character fell onto the rebuilt collision; raise 12.57 to 14.84 m; 57 rebuild jobs, none failed, mean 10.8 ms (Debug); restart persistence. |
| **Partial or missing** | (a) **No query for what material was removed or how much.** `engine_terrain_edit` returns a bool. There is no `engine_terrain_material_at` and no removed-volume report, so resource yield, ore and "this is granite" cannot be computed by FRust from the engine's own volume. A game could keep its own deposit map in keyed arrays, but the visual material and the volume would drift. (b) **The edit log is capped at 100,000** edits per world; a busy persistent world would reach it, and replay cost grows with it. No compaction. (c) No bedrock floor, build limit or claim check: the game's FRust must gate every edit (the design's "one authoritative edit function" is a game rule, buildable in the Pod). (d) Ground that rises under a standing character leaves the capsule embedded. (e) The edit-near-unloaded-region path (`terrainStale_`, rebuilt on region load) is implemented but untested. (f) Only brush ops exist: no tunnels, no stamp or prefab shapes, no fluid. (g) Excavated material has no physical presence; dropped debris requires runtime spawn (B1). |
| **Blocks start?** | No. **Blocks slice** for extraction: item B2 (material query and yield). Digging itself works today. |
| **Where** | `docs/TERRAIN_RUNTIME.md`, `AUTHORITATIVE_GAMEPLAY.md`, `FRUST_PLUGIN_CAPABILITIES.md`; `Source/Gameplay/TerrainBindings.cpp`, `Source/Frust/EngineFrustHost.cpp` (`terrainEdit` and neighbours), `EngineCore/include/engine/terrain_volume.h`, `tests/TerrainDemo.py` |

### 2.3 Animated player characters and movement

| | |
|---|---|
| **Implemented** | Jolt `CharacterVirtual` capsule with authoritative movement and jump on the server (needs a `CharacterInstance` on the scene entity). One implementation of speeds, turning and clip choice for the editor and the client (`Source/Character/CharacterMotion`, `CharacterSpawn`, `PossessedCharacter`, `SessionPolicy::presentCharacter`). Skeletal animation with crossfade, retargeting from the CC0 Quaternius library (Idle, Walk, Run, Sprint, Jump, Fall, Land), generated procedural clips as a fallback, playback rate matched to speed (`Source/Animation/`, `Character/CharacterClips`). Character asset definitions and instances (`CharacterDefinition`), possession slots and camera director. FRust animation host functions. (`PLAYER_CHARACTER_FOUNDATION.md`, `ANIMATION_MODEL.md`, `PROCEDURAL_LOCOMOTION_MODEL.md`.) VR head and hand poses replicate (`VR_GAMEPLAY.md`). |
| **Usable now** | A skinned humanoid walks, runs, jumps and lands on authoritative physics, in the editor's Run Client and the Play path. The Order 003 demonstration walked a capsule over terrain on the dedicated server. |
| **Partial or missing** | (a) **The terrain demonstration's characters are invisible capsules**; the visible-character path was verified in the editor's Run Client, not in a packaged Player over a joined server in Order 003. The Order 002 note that the packaged Player was not run against a package has not been closed explicitly. (b) The dedicated server has no asset catalog and does not present characters. (c) Spawned characters are not checkpointed as spawned entities (a restore brings back the entity without its animators), per `PLAYER_CHARACTER_FOUNDATION.md`; verify before relying on it. (d) Crouch is read but not applied; no climbing, swimming, ladders, vehicles, mounts or ragdoll. (e) No VR avatar body: head and hand poses replicate, "avatar presentation can be authored independently" and is not built; the concept calls for a visible VR body. (f) Character creator: specified in detail (`CHARACTER_CREATOR_IMPLEMENTATION_PLAN.md`, `CHARACTER_MANUFACTURING_SYSTEM_SPEC.md`); the recipe and definition types exist, but morphs, wardrobe and the designer tool are plan phases, status not confirmed here. (g) No animation events (footstep frames), IK, or layered or additive animation. Walk-to-idle flicker and unmeasured foot sliding. |
| **Blocks start?** | No. Locomotion is sufficient for a slice. VR avatar and wardrobe **later**. |
| **Where** | `Source/Character/`, `Source/Animation/`, `Source/Runtime/PossessionService.*`, `Source/Gameplay/WorldSession.*`, `docs/PLAYER_CHARACTER_FOUNDATION.md`, `ANIMATION_MODEL.md`, `CHARACTER_AND_CAMERA_SYSTEM_PLAN.md` |

### 2.4 Environmental rendering and vegetation

| | |
|---|---|
| **Implemented** | OpenGL forward PBR renderer (`Source/Render/`), directional and point lights with tonemapping, material graphs compiled to GLSL, skinned meshes, layered triplanar terrain, automatic instanced drawing of equal mesh, material and tint (`INSTANCING_AND_LOD.md`), stereo VR rendering, world-space UI planes. |
| **Usable now** | Lit, textured terrain and props, characters, UI. Instancing helps repeated scene objects. |
| **Partial or missing** | (a) **No shadows** (`lighting.glsl` states it is future work). (b) **No sky, atmosphere, fog or day-night.** There is no FRust function to drive lights or the environment (only material color and scalar parameters). (c) **No vegetation system:** no foliage, grass, wind, billboards or impostors, and no scatter. Trees would be ordinary entities, which hits the 512 entities per view and 1,024 per cell limits and the replication cost, and instancing is exact-match only. The design's habit of deriving appearance locally from records has no client-side facility yet. (d) No water, particles, weather, decals or post-processing. (e) Terrain draws at one LOD when baked. (f) Release-build frame times are unmeasured. |
| **Blocks start?** | No. **Blocks the slice's look** only if "outdoors" must read. Section 6 treats shadows and sky as slice-adjacent (E2), not blockers; vegetation is **later** but is the largest single rendering gap. |
| **Where** | `Source/Render/` (`ViewportComponent.cpp`, `Shaders/`), `docs/MATERIAL_LAYERS.md`, `MATERIAL_SYSTEM_PLAN.md`, `INSTANCING_AND_LOD.md` |

### 2.5 Physical objects, interaction and containment

| | |
|---|---|
| **Implemented** | Jolt physics: static, dynamic and kinematic bodies, convex hull and triangle mesh cooking from authored or generated geometry, checkpointed body velocities (`Source/Physics/PhysicsWorld.*`). FRust: rigid body and collider shape setup, forces, impulses, velocity, raycast with hit entity and normal (`engine_physics_*`). VR interaction on the authority: select, grab (close and distance), hold with capped velocity, release, teleport, haptics (`VR_GAMEPLAY.md`). Typed client requests with a target entity, permission and distance checks. Scene hierarchy and object definitions for authored placement. |
| **Usable now** | Authored physical objects in a scene, picked up and thrown in VR, falling and colliding on the server, persisted across restarts. |
| **Partial or missing** | (a) **No runtime spawn of an authored object.** `engine_runtime_entity_create(name, x, y, z, behavior)` takes no model, material or definition; visuals come only from procedural geometry submission. So thrown items, drops, placed props and projectiles cannot be created from an authored asset by script (B1). (b) **No containment:** no overlap or trigger volumes, no sensors, no joints or constraints exposed, no attach or parent at runtime, no container concept. A chest or bag is a game record (keyed arrays) with no physical volume test. (c) No desktop (non-VR) world interaction path is documented: VR has `vr.select` / `vr.grab` / `vr.release`; desktop has UI-button requests and input actions, and no look-at "use" request was found. (d) Dynamic convex cooking uses at most 256 points; no compound shapes documented. (e) Sleeping and island behaviour at survival scale is unmeasured. |
| **Blocks start?** | No. **Blocks slice**: B1 (runtime spawn) and B4 (overlap query or trigger) if the slice includes containers or placed objects. |
| **Where** | `Source/Physics/`, `Source/Frust/EngineFrustHost.cpp` (`engine_physics_*`, `createRuntimeEntity`), `Source/Gameplay/SpatialBindings.cpp`, `docs/VR_GAMEPLAY.md`, `AUTHORITATIVE_GAMEPLAY.md`, `OBJECT_MODEL.md` |

### 2.6 Inventory, crafting, construction and agriculture

| | |
|---|---|
| **Implemented** | No game systems, by design ("the engine core stays generic and game systems live in FRust"). The primitives exist: per-player and per-world keyed integer and array state, persisted with the checkpoint (4,096 arrays and 256 MB per world); typed requests with up to 32 arguments; request handlers in Pods; `engine_current_tick` for lazy-time; deterministic random; UI lists, bindings and dialogs; the authoritative edit path. |
| **Usable now** | Server-side record keeping and validation in FRust. An inventory *as data*, crafting *as validated requests*, and crop growth *as timestamps* can be written today, and persist and replicate through the existing paths. |
| **Partial or missing** | (a) **Clients cannot see their own private state richly.** Stored arrays are server-only; what a client sees is published values (documented limit: 64 keys and values per world) and `engine_gameplay_publish_floats` (256 floats, per client state message). A slot-based inventory UI for several players needs a per-player private replication channel (B5). (b) **Construction and planting need runtime spawn** (B1) and snapping, or procedural geometry. (c) No drag-and-drop in the UI control set (not in the documented controls); an inventory grid needs it or a click-to-move alternative. (d) No item definition asset type, recipe asset type or data tables beyond what the game stores in arrays or VFS documents. (e) No timers or scheduling beyond ticks; `engine_current_tick` is the clock. (f) The scene entity cap per cell and view (section 2.4) limits placed pieces and crops. (g) Spoilage, wear and offline progress would use lazy time, which is simple here but unproven at scale. |
| **Blocks start?** | No. **Blocks slice** through B1 and B5. |
| **Where** | `docs/AUTHORITATIVE_GAMEPLAY.md` (Keyed arrays, Request arguments), `FRUST_PLUGIN_CAPABILITIES.md`, `GAME_UI.md`; `Source/Gameplay/`, `Source/Frust/EngineFrustHost.cpp` |

### 2.7 Gameplay scripting through FRust

| | |
|---|---|
| **Implemented** | Pods attached to entities with a defined lifecycle (`on_init`, `on_spawn`, `on_begin_play`, `on_tick`, `on_end_play`, `on_destroy`), authoritative hooks (`on_world_started`, `on_player_joined`, `on_gameplay_request` and others), roughly ninety `engine_*` host functions covering input, physics, animation, materials, spatial, geometry, terrain, persistence and requests, typed arguments, panic recovery per invocation, node graphs compiled to FRust, exportable packages. Deterministic numerics (f64 FFI, counter-based random). The terrain demonstration's Pod exercised load, raycast, edit and height under a real server. |
| **Usable now** | Server-side game rules as Pods, loaded from the game's VFS project or package. |
| **Partial or missing** | (a) **Host surface gaps:** no audio, no lights or environment, no terrain material query, no runtime spawn of authored objects, no overlap queries, no entity enumeration beyond find-by-name and Instance ID, `engine_set_position_x` is the only generic transform setter (absolute placement uses `engine_runtime_entity_move`), no player list query (use join and leave hooks). (b) FRust float FFI is limited to i64, f64, bool and String at the boundary. (c) Pod compile and load time is significant in Debug (26 s Player start, with terrain; JIT through LLVM). (d) Packaged FRust source is readable in the archive. (e) Language maturity beyond the host surface (generics, collections, error handling) is outside this review: see the FRust V2 spec issues #49 to #59. (f) A panic unloads the whole module for the rest of the session, which for a central game Pod is serious but contained. (g) No debugger or profiler for scripts beyond logs and the Developer API. |
| **Blocks start?** | **No.** This is the primary reason game development can begin. |
| **Where** | `docs/FRUST_BEHAVIOR_LIFECYCLE.md`, `FRUST_PLUGIN_CAPABILITIES.md`, `FRUST_NODE_LIBRARIES.md`, `ANIMATION_MODEL.md`, `BEHAVIOR_COMPONENT_MODEL.md`; `Source/Frust/`, `shared/FrustPluginRuntime`, `third_party/FrustLang` |

### 2.8 In-game user interfaces

| | |
|---|---|
| **Implemented** | Interface Designer in the editor with palette, hierarchy, inspector, styles, state variants, bindings, composites, undo; a layout engine (anchors, groups, grids, scrolling, clipping); controls (panels, labels, images, buttons, text entry, checkboxes, toggles, radio groups, sliders, progress bars, lists, scroll containers, dropdowns, tabs, dialogs, tooltips); screen, HUD and world-space canvases; VR pointer and floating panels; FRust UI scripts with events; read-only binding to synchronized server values; local requests through the authenticated path; `ui.inspect` and `ui.input` in the Developer API (`GAME_UI.md`). |
| **Usable now** | HUD, menus, settings, lists, world-space panels, VR panels. Measured fixture costs are small (sub-millisecond layout and input, Debug). |
| **Partial or missing** | (a) No drag-and-drop, no rich text or fonts beyond the style set, no input composition or accessibility. (b) Limits: 32 interface definitions per package, 512 expanded components per canvas, 32 instances, 16 world surfaces at up to 1,024 pixels. (c) UI scripts cannot write server state; they request. Rich inventory display depends on B5. (d) The built-in VR keyboard is letters, numbers, space and backspace. (e) No minimap or map surface. |
| **Blocks start?** | No. Inventory UI is blocked only through B5, drag-and-drop is a small later addition. |
| **Where** | `docs/GAME_UI.md`, `Source/GameUi/`, `tests/GameUiIntegration.py`, `tests/GameUiFixture/` |

### 2.9 Persistent multiplayer world state

| | |
|---|---|
| **Implemented** | Dedicated server with ENet transport (reliable and unreliable sequenced channels), challenge-response admission, player slots reserved across disconnects, reconnect with full resynchronization, interest-managed replication (per-player relevance, delta frames, segmented spatial views), durable worlds on SQLite or RocksDB with atomic checkpoints (world head, scene, players, application values, keyed arrays, spatial directory, region records), crash recovery to the last checkpoint, spatial streaming with eviction and restore, server Developer API diagnostics, standalone packaging with game identity checks (`AUTHORITATIVE_GAMEPLAY.md`, `SPATIAL_WORLD.md`, `SQLITE_PERSISTENCE.md`, `ROCKSDB_PERSISTENCE.md`, `STANDALONE_DEPLOYMENT.md`). |
| **Usable now** | A dedicated server with two or more independent clients, persistence across restarts and reconnection, and authoritative requests. Verified repeatedly (spatial streaming, authoritative gameplay, terrain demonstration, VR mixed sessions). |
| **Partial or missing** | (a) **Plaintext datagrams and development identity** (shared-secret challenge): needs a trusted network or an encrypted tunnel, and has no production accounts, matchmaking or entitlement. (b) **Single authoritative process per world;** no sharding or handoff. Scale in player count and Release-build tick cost are unmeasured. (c) Replication size caps (section 2.1). (d) Checkpoint budgets (1,024 rows or 32 MB per checkpoint, remainder drains later); a crash loses uncheckpointed work. (e) Persistent objects at scale and simulation of regions nobody is in (growth, water, machines) are not built; lazy time is the design answer and is untested. (f) The installed Suite VFS service on the development machine was 0.9.1 and lacked manifest compare-and-swap when the handoff was written, which blocked live saved-project authoring and export-profile reuse there; the standalone package and isolated fixtures are not affected. I read the installed service's version (0.9.1) and did not re-test the manifest operation. (g) One known flaky timing check in the streaming suite. |
| **Blocks start?** | **No.** Strongest area. Internet transport security and VFS service update **later**, except that the VFS service must be updated before live authoring (E4). |
| **Where** | `docs/AUTHORITATIVE_GAMEPLAY.md`, `SPATIAL_WORLD.md`, `SQLITE_PERSISTENCE.md`, `ROCKSDB_PERSISTENCE.md`, `STANDALONE_DEPLOYMENT.md`, `ENGINE_READINESS.md`; `Source/Gameplay/`, `Server/`, `EngineCore/include/engine/persistence.h` |

### 2.10 Client-side and server-side game extensions

| | |
|---|---|
| **Implemented** | Server extensions: Pods and packaged FRust modules run in the authoritative world with the full hook set. UI scripts: isolated per-window FRust contexts using `engine_ui_call`, with `on_vr_frame` and `on_vr_interaction` callbacks and `engine_vr_call`. Content packs pinned by version. Game identity (application, version, content id) checked at admission. Same runtime parity across editor, local authority, server and Player (`RUNTIME_PARITY.md`). Hosts can register explicit native capabilities (`EngineFrustHost`, `registerHostFunction`). |
| **Usable now** | Server game rules and client UI logic. Native engine extensions by adding host functions (the route every missing capability in this document would take). |
| **Partial or missing** | (a) **No client-side world presentation scripting:** remote clients "run presentation against server snapshots"; client scripts are UI scripts only, so effects, foliage scatter, audio cues and client prediction cannot be scripted. (b) No third-party mod or add-on loading, signing or sandbox policy; packaged source is readable. (c) Hot patch of a running server is not documented; the documented route is restart with a new build. (d) Pods attach to entities one behavior at a time; cross-pod calls and shared libraries across game modules are not documented. |
| **Blocks start?** | No. Client presentation scripting is **later**, and is the home for vegetation, ambience and effects. |
| **Where** | `docs/FRUST_BEHAVIOR_LIFECYCLE.md`, `RUNTIME_PARITY.md`, `GAME_UI.md`, `VR_GAMEPLAY.md`, `STANDALONE_DEPLOYMENT.md`; `Source/Frust/`, `Source/Gameplay/GameplayClient.*` |

### 2.11 Asset production and integration through the Djehuti Suite

| | |
|---|---|
| **Implemented** | One VFS container per project shared by all apps (`services/VfsService`, `shared/AssetSystem`). Engine importers: glTF models (with a single coordinate contract), textures; the Djehuti Bridge protocol lets Blender or any tool send files into a project (`DJEHUTI_BRIDGE_PROTOCOL.md`, `MODEL_IMPORT_CONTRACT.md`, `Source/Import/`). Content browser, asset catalog, engine asset pack (models, animations, input mappings, scenes). Material graph editor with VFS-persisted graph assets loaded by Editor, Player and Server (`MATERIAL_GRAPH_ASSETS.md`). Object definition editor, mesh component model, character creator model, terrain asset. Standalone export of a game. Creation Station (audio) exists as an app; Movie and Live exist. |
| **Usable now** | Bringing Blender-made meshes, textures and animations into a project, authoring materials, placing assets, authoring terrain and UI, exporting. |
| **Partial or missing** | (a) **Creation Modeler and Creation Texture are shell scaffolds only** (their READMEs say so). Modeling and texturing happen outside the Suite. (b) **Runtime audio is absent in the Engine:** only an editor preview player and a UI-level single-clip `app.audio.play`. Station's audio is not connected to the Engine. The ENG-012 audio design was still a notebook discussion. (c) Round-trip editing from external tools is out of scope in the Bridge protocol. (d) The Stage 3 gap in `MATERIAL_SYSTEM_PLAN.md` (named material graph reload) was addressed for graph persistence by Order 003 step 11, but copy-on-write for materials (stage 4) is not built. (e) Character wardrobe and morph pipeline (section 2.3). (f) Source or provenance of generated geology and ore is a game design matter with no asset type. (g) VFS service version issue (section 2.9). |
| **Blocks start?** | No for meshes, textures, materials, UI and terrain. **Blocks slice** only for audio (E3, optional). |
| **Where** | `docs/DJEHUTI_BRIDGE_PROTOCOL.md`, `MODEL_IMPORT_CONTRACT.md`, `MATERIAL_GRAPH_ASSETS.md`, `OBJECT_MODEL.md`, `ENGINE_ASSET_MANAGEMENT_PLAN.md`; `Source/Import/`, `Source/Assets/`, `Source/Project/`, `apps/CreationModeler`, `apps/CreationTexture`, `shared/AssetSystem` |

## 3. Immediate production blockers

Each blocks a named gameplay feature of the first milestone, none blocks beginning game development (design, valley authoring, Pods for requests, persistence of state, UI, characters).

| ID | Gap | Blocks | Size (engineer's estimate) |
|---|---|---|---|
| **B1** | **Runtime spawn of an authored object.** FRust must create an entity from an object definition or asset reference (mesh, material, collider, behavior) and destroy it, authoritatively, with persistence and replication through the existing spatial paths. Today `engine_runtime_entity_create` takes no model. | Dropped and harvested items, placed buildings, crops, thrown objects, tools | Moderate. The spatial service, object definitions and asset catalog exist; the work is the host function, resolving the definition on server and client, and tests. |
| **B2** | **Terrain material query and extraction report.** A host function giving the material (and layer weights) of the ground at a point, and an edit result that reports material removed. | Resource extraction, prospecting by reading ground | Small. The volume stores material; `Apply` has the information. |
| **B4** | **Overlap or trigger query.** Sphere, box and shape overlap against Jolt returning entities, usable from FRust; ideally trigger volumes. | Containers, harvest and pickup ranges, building validity, crop planting checks | Small to moderate. Jolt provides the queries; the work is the host function and a bounded result path. |
| **B5** | **Private per-player state replication to the owning client** at inventory scale, or a documented raise of the 64 published values limit. | Inventory and crafting UI, hotbar, stats | Moderate. Fits the existing keyed-state and sync paths. |

## 4. Capabilities that can be developed as the game requires them

Vegetation and scatter, shadows, sky, water, particles and weather (rendering); client presentation scripting; runtime audio; the CGEF geology generator (game or FRust work on top of the field mesher, not engine work, except its determinism and replication needs); VR avatar body; character creator phases; drag and drop in UI; edit log compaction; encrypted transport and production accounts; sharding and player-count scaling; release-build tuning and measurement; a Bake button and editor Play over baked terrain; the Modeler and Texture apps; a physical VR headset acceptance pass; extreme-coordinate end-to-end verification; simulation of unattended regions.

## 5. Risks to monitor, not blockers

1. **Replication shape.** Terrain and any generated geometry replicate as document text. Everything that scales the world (terrain size, entity count) runs into the 4 MiB view cap, the 512 entities per view and the 70 KB per chunk. Decide the plan (smaller interest, compact chunk format, or client-side regeneration from a seed) before building content at scale. The game concept lists the same question ("whether the server sends terrain or clients regenerate it").
2. **Debug-only numbers.** Every figure is Debug; Release behaviour is unmeasured, including server tick at player counts.
3. **Pod compile time and size.** Load cost grows with script size under the LLVM JIT.
4. **VR-first intent versus verification.** All VR evidence is simulated. The concept is VR-first; no physical headset has run the game, and desktop interaction is less specified than VR interaction.
5. **Edit log cap and checkpoint budgets** under many players.
6. **Known issues carried by order:** asset system smoke failure, spatial streaming timing flake, LOD flange band.

## 6. Recommended first milestone: "The Valley Homestead"

**Goal.** Two players on a dedicated server start in an authored mountain valley beside a shelter, can dig and fill ground, collect what they dig, plant and harvest a crop, and place a building piece. The server restarts and everything is still there. It proves the survival loop end to end on the real stack and finds the next engine gaps with real content.

**Scope.**
- Valley: authored in the Terrain panel (about 200 m square, one height band), shelter and props placed from Blender-imported assets, spawn pad, baked and exported (existing path).
- Player: the existing animated character, third person on desktop (VR later).
- Systems, all in FRust Pods: an item and inventory record model per player, a dig request that removes ground and grants a resource, a pickup request, a plant-and-grow crop with lazy-time growth and harvest, one placeable building piece, restart persistence, a basic HUD with the inventory list and a toast of results.
- Acceptance: scripted two-client run on the dedicated server (existing test pattern) covering the loop plus a restart; screenshots of the valley and HUD.

**Minimum engineering work (engine, before or at the start of the milestone).**

| ID | Work | Needed for |
|---|---|---|
| **E1** | World-size decision and measurement: set region size and stream radius for a 200 m valley, measure per-view bytes and tick (Debug and Release); no new format unless the measurement says so. | Everything in the valley |
| **E2** | Bake from the editor: a Bake button on the Terrain panel and the project material applied in the editor's baked view; optional minimum shadows and a sky color so the valley reads outdoors. | Authoring the valley without a command line |
| **B1** | Runtime spawn of an authored object (section 3). | Items, crops, building piece |
| **B2** | Terrain material query and edit report. | Dig yields a resource |
| **B4** | Overlap query. | Pickup, planting and placement checks |
| **B5** | Private per-player state to the owning client. | Inventory HUD |

Optional: E3 runtime audio (one or two sounds); E4 a compatible Suite VFS service update on the development machine so that the valley can be authored in a live project instead of the isolated fixture.

Engineer's estimate, to be confirmed by the director: B1 to B5 and E2 are a short series of focused engine orders; the milestone's game content is the larger share of work. Game design remains the game repository's concern; the first slice should be agreed with the Executive Director before engine orders are issued.

## 7. Sources reviewed

Engine docs: `CAPABILITIES`, `ENGINE_READINESS`, `GAME_DEVELOPMENT_HANDOFF`, `AUTHORITATIVE_GAMEPLAY`, `SPATIAL_WORLD`, `TERRAIN_AUTHORING`, `TERRAIN_RUNTIME`, `SCALAR_FIELD_TERRAIN`, `INSTANCING_AND_LOD`, `MATERIAL_LAYERS`, `MATERIAL_SYSTEM_PLAN`, `MATERIAL_GRAPH_ASSETS`, `PLAYER_CHARACTER_FOUNDATION`, `ANIMATION_MODEL`, `GAME_UI`, `VR_GAMEPLAY`, `FRUST_BEHAVIOR_LIFECYCLE`, `FRUST_PLUGIN_CAPABILITIES`, `OBJECT_MODEL`, `MODEL_IMPORT_CONTRACT`, `DJEHUTI_BRIDGE_PROTOCOL`, `STANDALONE_DEPLOYMENT`, `ORDER_003_COMPLETION_REPORT`, `ORDER_003_STATUS`, `CHARACTER_CREATOR_IMPLEMENTATION_PLAN`, `CHARACTER_MANUFACTURING_SYSTEM_SPEC`. Code spot checks: the registered FRust host function list in `Source/Frust/EngineFrustHost.cpp`, `createRuntimeEntity` and its spatial binding, the shader library, `Source/` and `EngineCore/include/engine/` layout, the Modeler and Texture READMEs, the installed VFS service version. Game repository: `Game_Concept_Overview.tex`, `NOTEBOOK.md` listing. **Not reviewed in depth:** the FRust language and compiler, the Suite shared libraries, the Station, Movie and Live apps, `CGEF_Software_Design.tex` in full, and any claim marked above as resting on a document alone.
