# Terrain authoring and debugging in the editor

Order 003, Step 12 of 13. The editor's Terrain panel (View menu, Terrain) authors a terrain, shows it in the scene viewport, edits it with brushes, and inspects what was built. It is built from existing engine pieces and adds two: a terrain model (`engine::TerrainVolume`) and the tool that shows it (`ce::terrain::TerrainEditor`).

## What it uses

| Existing piece | How the terrain tool uses it |
|---|---|
| `MeshScalarField` (Surface Nets) | Meshes each chunk, through `scene::BuildFieldGeometry`, the same function the authoritative field path (`engine_field_mesh`) now uses, so both build identical geometry from identical chunks |
| `TerrainLodPlanner`, seam flanges (`INSTANCING_AND_LOD.md`) | Chooses each chunk's level of detail from the camera, rebuilds neighbours when a level changes |
| `JobScheduler` | Meshing and collision cooking run on workers; results install in submission order |
| Generated surfaces and colliders | A chunk is an entity with `GeneratedSurface` and `GeneratedCollider` (plus `scene::TerrainChunk` for the debug views); physics builds its body when the scene plays |
| Material graph assets (`MATERIAL_GRAPH_ASSETS.md`) | The surface material is chosen from the project's material assets by name; geological layers reach the shader as the per-vertex blend |
| Project VFS | A terrain is saved as a project asset (`AssetKind::binary`, media type `application/x-creation-engine-terrain-volume`, zlib) under the game's `terrain/` folder; no file dialogs |
| FRust host functions | `engine_terrain_edit`, `engine_terrain_raycast`, `engine_terrain_height` (below) |

## The terrain model

`engine::TerrainVolume` (`EngineCore/include/engine/terrain_volume.h`, no GL, no JUCE): a bounded dense volume of field samples (negative inside the ground) with a material id (0 to 7) per sample, in cubic chunks. Positions in its API are absolute doubles.

- **Generation** is deterministic from `TerrainGenerator` (seed, base height, amplitude, frequency, octaves, optional caves, material rules by height and slope): integer hashing and double arithmetic only, relative to the volume's own origin, so the same settings give the same terrain anywhere in the world and in the editor, Player and Server.
- **Brushes** are typed edits: raise, lower, smooth, flatten, paint. `Apply` validates every argument (radius 0 to 64 m, strength 0 to 16, material 0 to 7, finite position) and refuses with a reason; a refused edit changes and dirties nothing.
- **Dirty tracking is exact**: an edit reports the chunks whose mesh changes. The smoke test checks, at levels of detail 0 and 2, that every chunk that actually changed was reported (0 missed).
- **Levels of detail** are strides through the same lattice (`ExtractChunk(chunk, level)`); a chunk is meshed from `cells + 4` samples per axis with the two-sample apron.
- **Persistence**: `Serialize` / `Deserialize` store the layout and origin, the field quantized to 1/64 m, and the materials.

## One edit path

Every change to the terrain, from the brush, from a FRust script, or from automation, goes through `TerrainEditor::Edit`: validate, apply, mark the chunks it touched, and rebuild exactly those (surface, material blend and collision together), nearest first, a few per tick. The brush applies every tick while the button is held, in metres per second.

FRust (editor, in Play):

```
extern fn engine_terrain_edit(op: i64, x: f64, y: f64, z: f64, radius: f64, strength: f64, material: i64) -> bool;
extern fn engine_terrain_raycast(ox: f64, oy: f64, oz: f64, dx: f64, dy: f64, dz: f64, max_distance: f64) -> f64;
extern fn engine_terrain_height(x: f64, z: f64) -> f64;
```

`op` is 0 raise, 1 lower, 2 smooth, 3 flatten, 4 paint. `engine_terrain_raycast` returns the distance to the ground or -1; `engine_terrain_height` returns the surface height or -1e30. Hosts without a terrain tool (the Server, the Player) leave them unbound and they refuse.

## The Terrain panel

- **Generation**: seed, chunk counts, chunk cells, sample spacing, base height, amplitude, frequency, octaves, caves. Generate meshes in the background; the viewport shows chunks as they arrive.
- **Surface material**: a project material asset by name.
- **Brush**: toggle the tool, operation, radius, strength, paint layer; left-drag on the terrain. The cursor ring follows the ground.
- **Level of detail**: how far level 0 reaches, the number of levels, and **Freeze levels** to keep the current levels while the camera moves, to inspect a boundary.
- **Debug view**: Shaded (the project material), Wireframe (coloured by level), Normals, Geological materials (one palette colour per layer id), Chunks (one colour per chunk), Level of detail (green finest, then yellow, orange, red, purple), Collision (the surface dimmed with the collision geometry drawn over it). **Chunk bounds** and **Collision geometry** can be added to any view.
- **Save and load**: name, Save, saved terrains list, Load.
- **Statistics**: chunk counts and per-level counts, triangles (surface, flanges, collision), vertices, last, mean and maximum mesh time, last cook time, queue, edits applied and refused, and the viewport's draw calls and CPU mesh-pass time.

The viewport's far clip plane defaults to 100 m, too short for a terrain; the tool sets it to fit the volume while a terrain exists and restores 100 m when cleared.

## Not part of the scene

Chunk entities carry `scene::TerrainChunk` and are editor tooling state: scene saves skip them, and a Play start or stop that rebuilds the world does not lose them, because the tool re-installs what it holds. A terrain therefore lives in its own project asset, not in a scene, until it is baked: `terrain::BakeTerrain` turns it into scene entities that the Player and the Server load, and the Server's scripts edit the volume by name (`TERRAIN_RUNTIME.md`).

## Verified

- `creation_engine_terrain_volume_smoke` (no GL): determinism (including a volume 4e9 m from the origin), the surface where the settings put it, brush effects, refusals, exact dirty tracking at two levels, paint reaching the vertex blends, level extraction, serialization round trip and its refusals, and **every chunk of an editor-sized terrain meshing to valid geometry at every level with flanges, from fresh, edited and reloaded volumes** (1,728 meshes, 0 invalid).
- `creation_engine_terrain_editor_desktop`: starts the real editor (`--verify-terrain`, fixture-gated) and drives the tool through the real GL viewport: generates a 6 x 2 x 6 chunk terrain from the panel, captures the viewport in the shaded view and in each debug view, sculpts through the viewport's pointer path (a held brush raised the ground 3.08 m, 4 chunks rebuilt, the 40 chunks far from the brush kept their meshes), paints and smooths, and then checks against independent counts: one entity with a surface per meshed chunk counted from the world; the triangle totals the panel reports equal the world's, surface and collision separately; collision equals the surface alone; every face bordering another level carries a flange; every vertex blend is a valid weighting of layers 0 to 7; physics rays meet the ground where the field puts it (6 of 6 within a level's tolerance); a saved terrain loads back with the same ground. The captures are written to `build/developer-api-tests/terrain-editor-verification/` with `report.json`.

## Limitations

- Authored terrain reaches the Player and the Server by baking (`TERRAIN_RUNTIME.md`); the Terrain panel has no Bake button yet, the bake is driven by `--build-terrain-demo`. Baked chunks are all one level of detail.
- The FRust terrain functions run in the authoritative runtime (Server, local authority) against a loaded volume, verified by a running Pod (`TERRAIN_RUNTIME.md`). In the editor's own Play they are bound to the tool's volume and were checked by compilation and by the shared edit path only.
- Where a strong edit crosses a level-of-detail boundary, the finer chunk's flange (the surface continued 1.5 coarse cells along its tangent) can rise above the coarser neighbour and show as a stepped band (visible in the capture after a raise). Freezing levels or moving the boundary away avoids it; it is the cost of flanges against a watertight join.
- Collision is cooked from each chunk's current level, so far chunks collide with their coarser mesh.
- One terrain per editor session; a terrain is one volume of up to 40 million samples.
- The debug views cover terrain chunks only. Per-vertex material blends beyond four layers per vertex are the mesher's limit.
