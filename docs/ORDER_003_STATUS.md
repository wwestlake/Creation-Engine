# Order 003 status: shared runtime and editor infrastructure

Status as of 2026-11-30. Each capability is generic; game-specific geology stays in the game.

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

## Left to finish, in order

### 10. Large-world precision and chunk residency

Chunk residency exists (regions, streaming, eviction, checkpoints). Local simulation stays single precision; absolute precision now comes from frames and zones.

Done and tested (`EngineCore/include/engine/large_world.h`, `zones.h`, `Source/Physics`):
- Double-precision frames, spatial bodies and surface frames with parallel transport (a 1257-rebase circumnavigation of a 20 km body returns unchanged).
- Zone-aware Jolt: per-zone object layers, same-zone collision, zone-scoped queries and characters, per-zone gravity, rebase with rotation.
- `ZoneManager` with `WorldPosition` and `ZoneAnchor`: zones created where entities are placed, one per separated player; an anchor that strays rebases its zone through the physics shift hook; entities left behind move to the nearest zone; static ground in a zone nobody is in is adopted by a zone that a player nears; empty zones are released; limits (`ZoneLimits`) shrink to a fraction of a body's radius near a body. `tests/ZoneManagerSmoke.cpp` walks a player 3.6 km across rebases at 4e9 m from the origin with absolute movement continuous to 0.02 m per tick while a second player 7e10 m away is untouched.

Wired into the session (stage 2): `WorldSession` owns the `ZoneManager` and runs it after every physics step; controlled characters are placed by absolute position and anchor their zone (zone 0 included, so a first player is not limited either); `SpatialWorld` assigns regions, creates and moves entities by absolute `DVec3` positions (the old +-16,000,000 limit is gone; only the region grid's address range limits); scene regions are saved with absolute double positions and placed into zones on load. Authoritative gameplay, spatial streaming (restart persistence included), VR, runtime parity and desktop client suites pass.

Still to do: poses still replicate as absolute floats, so a client far from the origin loses precision; the next step is a per-client frame (origin and rotation carried in the snapshot) for poses and region documents. FRust reads of entity position are local floats; absolute reads are needed. An end-to-end test with a region and players far from the origin (4e9 m and beyond) is not yet written, so far-world behaviour through the full server is untested; it is verified only at the zone-manager and physics level.

### 11. Instancing and LOD

Instanced draw for repeated objects and level-of-detail for terrain chunks. Known limit to remove: chunks of different sample spacing are not stitched, so LOD seams show cracks.

### Material graph persistence and standalone availability

Authored material graphs live only in the editor's Material panel session. Required: save as a named VFS asset, load in the editor, Player and Server, compile on load, and ship in a standalone build. Layer-texture paths are absolute file paths today and must become VFS asset references. A layered terrain material cannot ship standalone until this is done.

### Editor terrain debugger and authoring

Debug views for generated geometry, materials, chunk boundaries, collision and performance; authoring and configuration with preview. The Developer API has no viewport capture yet; the debugger can add one.

### Integrated terrain demonstration scene and verified-capabilities document

Accessible through the editor, the standalone Player and VR: textured terrain, elevation changes, character traversal, collision, authoritative terrain modification. Then a document of what is verified and what is not.

## Known limitations to carry into the final document

- LOD seams (above).
- Per-vertex blending addresses 8 layers; field material ids of 8 or more fail validation; the mesher keeps at most four materials per vertex.
- The CreationTexture preview host does not bind layer sets.
- A request queued by `engine_gameplay_submit` carries no arguments.
- The FRust panic guard is Windows-only; FRust cannot index a `Vector` parameter in a function (index a local instead).
- Bit-identical numerics are verified on MSVC x64 only; the pinned values in `creation_engine_deterministic_math_smoke` are the check on another platform.
- Authored material graphs are not persisted (above).
