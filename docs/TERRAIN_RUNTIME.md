# Authored terrain in the running game

Order 003, Step 13 of 13. A terrain authored in the editor (`TERRAIN_AUTHORING.md`) reaches the Player, the Server and VR through two things: the terrain is **baked into the scene**, and its **volume stays a project asset** that a game script loads to edit what was baked.

```
Terrain panel ──save──▶ terrain asset (the volume)  ──────────────┐
      │                                                            │ engine_terrain_load("name", "material")
      └──bake──▶ scene: one entity per chunk with its surface      ▼
                 and static collision (GeneratedSurface,        Server / local authority
                 GeneratedCollider, static RigidBody + Collider)   edit ▶ rebuild chunk ▶ replace surface + collision
                       │                                              │
                       └── Editor, Player, Server, VR load it ◀───────┘ (region persistence and replication as for any entity)
```

## Baking

`terrain::BakeTerrain` (`Source/Terrain/TerrainBake.h`) meshes every chunk of a `TerrainVolume` at the finest level and creates, in a scene's world:

- one entity per chunk (16 for the demonstration terrain), named `Terrain chunk x y z`, instance id `terrain-x-y-z`, placed at the chunk's origin;
- on a chunk with ground: `GeneratedSurface` (with the per-vertex geological blend and the material graph asset's name), `GeneratedCollider` (the surface, no flanges: every baked chunk is the same level), and a static `RigidBodyComponent` plus `ColliderComponent`, which is what makes the physics world create a body from the generated shape;
- on every chunk, the `RuntimeCreated` mark: the spatial service replaces geometry only on runtime-managed entities, and an authoritative edit has to replace it. A chunk with no ground yet still gets its entity, so an edit that raises ground into it has something to fill.

The result is ordinary scene content. The Editor, the Player and the Server load it with the scene loader; the spatial world partitions it into regions, persists it in checkpoints and replicates it to clients with no terrain-specific code. The Terrain panel's tool entities are not scene content (`TERRAIN_AUTHORING.md`); the bake is what makes a terrain part of a scene.

## The volume at runtime

`engine_terrain_load(name, material)` (authoritative hosts: the Server, the Player's local authority, a local Run Client) reads the terrain asset `name` from the game's assets or package (`RuntimeGameSource::loadTerrain`, one reader for project and package: `terrain::ReadTerrainAsset`), makes it the world's terrain, and sets the material graph asset that rebuilt chunks wear. Then `engine_terrain_edit`, `engine_terrain_raycast` and `engine_terrain_height` work on it (`FRUST_PLUGIN_CAPABILITIES.md`).

An edit is `TerrainVolume::Apply`, the same validated path as the editor's brush: a refused edit (radius, strength or material out of range) changes nothing. An accepted one:

1. is appended to the world's edit log, a keyed `i64` array (8 words per edit, doubles as bits) that persists with the checkpoint, stored in segments of 4,096 edits (`terrain_edits_<n>`, one keyed array each, so an edit rewrites only the newest segment), at most 1,000,000 edits;
2. queues a rebuild of exactly the chunks it touched on the job workers (`scene::BuildFieldGeometry`, the function the editor and `engine_field_mesh` use);
3. installs each result with `SubmitSurface` / `SubmitCollider`, which replaces the entity's surface and its collision body and replicates the new surface to clients.

A chunk whose region is not resident cannot take its new geometry; the server remembers it and rebuilds it when the region loads. On restart the geometry comes back from the region checkpoint and the log is replayed on the freshly loaded volume, so the volume the script edits agrees with the geometry that was restored.

## The demonstration game

`--build-terrain-demo <folder>` (editor, `DJEHUTI_DEV_TERRAIN_FIXTURE=1`) drives the Terrain tool in the real window: it generates a 128 m geological terrain (4 x 1 x 4 chunks of 16 cells at 2 m, seed 7, rock, grass, sand, snow and soil layers by height and slope), sculpts a hill, a valley and a flattened spawn pad through the viewport's pointer path, paints sand into the valley, saves the terrain asset, bakes it, checks the baked scene against an independent meshing of the volume, and writes the scene fragment and captures. `--verify-standalone-export --isolated-fixture --terrain-demo <folder>` packages that with a five-texture triplanar material graph asset (`M_DemoTerrain`), two player slots (a Jolt capsule character each) and the Pod `terrain-demo` (`Source/Deployment/TerrainDemoGame.cpp`), and exports a Server and a Player distribution. `tests/TerrainDemo.py` runs the whole chain (`creation_engine_terrain_demo`).

The Pod loads the terrain, publishes where each player stands and what the volume's ground is there, and serves a request with four typed arguments (x, z, radius as numbers, mode as an integer: 0 raise, 1 dig): it finds the ground itself with `engine_terrain_raycast` (it never trusts a client's height), validates the arguments, and calls `engine_terrain_edit`. A request is honoured only from a player within 8 m of the entity it targets (the session's request distance); a request the Pod dislikes is refused and counted.

## Limits found while building it

- **View synchronization** (Order 005, Phase 4). A client's view used to be capped at 4 MiB and 512 entities because baked geometry replicated as exact floats in the document text (about 70 KB per chunk of 16 cells). A chunk's surface now reaches a client in a compact form (`GeometryEncoding::compact`: exact positions and uvs, octahedral 16-bit normals, byte material ids and weights summing to 255, 16-bit indices, deflated; about a quarter of the size on a smooth surface, 4.1x measured by `creation_engine_geometry_codec`), persistence keeps the exact form, and the view limits are 64 MiB, 5,600 pieces and 8,192 entities, with a synchronization deadline that grows with its size (`spatialSyncSeconds`). A very large terrain still replicates its geometry; replicating only the volume's edits and regenerating geometry on each client is the remaining engine work (backlog).
- **Region churn costs.** At 32 m regions with a radius of 1 the server loaded and unloaded regions continuously as a player walked, one tick took up to 2 s (Debug) and clients fell behind. At 64 m regions the whole demonstration terrain is always in view and crossing a boundary loads nothing.
- A client now **drops a late piece of a superseded synchronization** instead of treating it as malformed (`SpatialClientSync.cpp`); with large views the world keeps loading regions while one is being sent.
- A character's collision follows the rebuilt mesh, but ground that rises through a character standing on it leaves the capsule embedded; build up the ground beside a character, not under it.
- Players' characters need a `CharacterInstance` on the scene entity for the server to give them a capsule; an entity with only a possession slot moves kinematically and ignores terrain.
