# Order 003 status: shared runtime and editor infrastructure

Status as of 2026-12-02: all 13 steps done. The consolidated report is [ORDER_003_COMPLETION_REPORT.md](ORDER_003_COMPLETION_REPORT.md). Each capability is generic; game-specific geology stays in the game.

## Done and merged

| # | Capability | Where |
|---|---|---|
| 1 | Bulk geometry submission | `SPATIAL_WORLD.md` |
| 2 | Per-vertex material attributes, texture blending, triplanar mapping | `MATERIAL_LAYERS.md` |
| 3 | Scalar-field meshing | `SCALAR_FIELD_TERRAIN.md` |
| 4 | Background job scheduling | `RUNTIME_JOBS.md` |
| 5 | Large generated terrain collision | `SCALAR_FIELD_TERRAIN.md` |
| 6 | Keyed persistence and synchronization (typed arrays) | `AUTHORITATIVE_GAMEPLAY.md` |
| 7 | Server-authoritative modification: typed, variable-length request arguments; edit, re-mesh, collision, replication, persistence | `AUTHORITATIVE_GAMEPLAY.md` |
| 8 | FRust deterministic numerics (`engine_math_*`) | `DETERMINISTIC_NUMERICS.md` |
| 9 | Large-world spatial architecture (zones, bodies and gravity, persistence, per-client frames, rendering view) | this document, below |
| 10 | Instancing and level of detail: instanced draws, terrain chunk LOD with seam flanges, planner, FRust LOD functions | `INSTANCING_AND_LOD.md` |
| 11 | Material graph persistence: named VFS material assets, texture asset references, one loader for Editor, Player and Server, export with dependencies | `MATERIAL_GRAPH_ASSETS.md` |
| 12 | Editor terrain debugger and authoring: terrain volume model, Terrain panel, debug views, brushes, FRust terrain functions, verified in the running editor | `TERRAIN_AUTHORING.md` |
| 13 | Integrated terrain demonstration: authored terrain baked into a scene, loaded by Editor, Player, Server and VR, edited authoritatively by a running FRust script, with persistence | `TERRAIN_RUNTIME.md`, `ORDER_003_COMPLETION_REPORT.md` |

## Step 9 detail: large-world precision and chunk residency (merged)

Chunk residency exists (regions, streaming, eviction, checkpoints). Local simulation stays single precision; absolute precision now comes from frames and zones.

Done and tested (`EngineCore/include/engine/large_world.h`, `zones.h`, `Source/Physics`):
- Double-precision frames, spatial bodies and surface frames with parallel transport (a 1257-rebase circumnavigation of a 20 km body returns unchanged).
- Zone-aware Jolt: per-zone object layers, same-zone collision, zone-scoped queries and characters, per-zone gravity, rebase with rotation.
- `ZoneManager` with `WorldPosition` and `ZoneAnchor`: zones created where entities are placed, one per separated player; an anchor that strays rebases its zone through the physics shift hook; entities left behind move to the nearest zone; static ground in a zone nobody is in is adopted by a zone that a player nears; empty zones are released; limits (`ZoneLimits`) shrink to a fraction of a body's radius near a body. `tests/ZoneManagerSmoke.cpp` walks a player 3.6 km across rebases at 4e9 m from the origin with absolute movement continuous to 0.02 m per tick while a second player 7e10 m away is untouched.

Wired into the session (stage 2): `WorldSession` owns the `ZoneManager` and runs it after every physics step; controlled characters are placed by absolute position and anchor their zone (zone 0 included, so a first player is not limited either); `SpatialWorld` assigns regions, creates and moves entities by absolute `DVec3` positions (the old +-16,000,000 limit is gone; only the region grid's address range limits); scene regions are saved with absolute double positions and placed into zones on load. Authoritative gameplay, spatial streaming (restart persistence included), VR, runtime parity and desktop client suites pass.

Completed in the spatial-architecture assignment (Step 9 of 13):
- Zones are transparent partitions: when anchored zones' anchors come within half a zone radius they merge into one zone (same body), so nearby players, entities and characters share one physics world; anchors that walk apart split again. Characters move between zones through their inner body's object layer.
- Bodies and gravity: `ZoneManager::AddBody` registers a planet (centre, radius, surface gravity); zones created on it take its gravity through the created hook (`PhysicsWorld::SetZoneGravity`). FRust: `engine_body_define`, `engine_body_at`, `engine_runtime_entity_position` (absolute, double). `tests/ZoneManagerSmoke.cpp` includes a walk around a 20 km body with gravity 3.0.
- Persistence: a restored scene keeps each root entity's absolute double position, and the session places it into its zone on start, so players and pinned objects saved far from the origin return exactly where they were. Only entities a zone manager placed save the absolute value; bare loads and editors still save the local transform.
- Replication: each client has its own frame, a whole-metre origin near its player. Poses go out relative to it (single precision stays about a millimetre), the keyframe and the spatial begin message carry the origin, documents keep absolute doubles and the client subtracts the origin in double before narrowing. The frame moves (a resynchronization that drops interpolation history) when the player is 2 km from it. The frame is a translation; rotation of curved-body surface frames is not part of the client frame, so a client's axes are the world's. Document positions are text with 15 significant digits.
- Rendering: a host that draws the shared registry (the in-process local client) gets `RenderZoneView` from the session each tick; `WorldModelMatrix` maps each root entity from its zone into the viewer's zone, so what is drawn does not depend on which zone something is in.
- FRust `engine_set_position_x` is a zone-local single-precision write (documented); use `engine_runtime_entity_move` for absolute placement.

Not verified end to end: the full server and clients at 4e9 m (region crossing, restart, replication continuity). Verified at zone-manager and physics level, and by compilation of the server and editor.

## Step 13 (merged)

Integrated demonstration and verified-capabilities report: `TERRAIN_RUNTIME.md` (the bake and load path), `ORDER_003_COMPLETION_REPORT.md` (capabilities, support matrix, limitations, performance, readiness). Run by `creation_engine_terrain_demo`.

## Carried forward, not part of Order 003

- Extreme-coordinate end-to-end verification: the full server and clients at 4e9 m (region crossing, restart, replication continuity) is verified at zone-manager and physics level and by compilation only.
- Candidate for later engine development, recorded 2026-12-01 from the Chief Engineer's discussion paper: planetary hydrology and dynamic water as one conserved-volume system (hydrology graph, shallow-water and volumetric cell water, local particle windows, one `WaterSampler`). Assessment: `D:\0000-VRGame\notes\Planetary_Hydrology_Architecture_2026-12-01.md`. It depends on the scheduled region simulation framework and on a renderer transparency pass, neither of which exists. Not authorized; does not modify Order 003.
- Chief Engineer positions on that candidate (2026-12-01): scheduled simulation of evicted regions is a general engine capability that hydrology merely consumes; hydrology participates in world generation (shared representations with the interactive system); water levels are level surfaces of the body's potential and state is addressed by body and region, not zone; physical particles exchange mass with the authoritative volume and are never a source or sink; transparency, particles and atmosphere are reusable renderer capabilities; and the water-state and volume-exchange contracts come before any visual water. Directional lighting, shadows, sky and atmospheric illumination are to be verified before the integrated demonstration (checked 2026-12-01: directional and point lights with Reinhard tonemapping exist; no shadows, sky or atmosphere rendering found).
- Candidates for later engine development, recorded from the game-design discussion of 2026-12-01: simulation of evicted regions (scheduled and analytic catch-up so unattended processes still advance), and persistent physical objects with containment at scale (dormant objects, containment relationships, per-object identity beyond XML region documents).

## Known limitations to carry into the final document

- LOD seams are closed with flanges, not a watertight join, and only terrain chunks have levels (`INSTANCING_AND_LOD.md`).
- Instancing groups exact matches of mesh, material and tint; skinned objects, per-object material parameter overrides and generated surfaces draw singly.
- Per-vertex blending addresses 8 layers; field material ids of 8 or more fail validation; the mesher keeps at most four materials per vertex.
- The CreationTexture preview host does not bind layer sets.
- A request queued by `engine_gameplay_submit` carries no arguments.
- The FRust panic guard is Windows-only; FRust cannot index a `Vector` parameter in a function (index a local instead).
- Bit-identical numerics are verified on MSVC x64 only; the pinned values in `creation_engine_deterministic_math_smoke` are the check on another platform.
