# Scalar-field meshing and generated terrain

The shared runtime (editor, Player and Server) turns a sampled scalar field into a rendered, collidable surface. It is generic: it does not know what the field represents, and a game supplies the field and the materials. Geology and world generation stay in the game.

## Meshing

`engine::MeshScalarField` (`EngineCore/include/engine/scalar_field_mesher.h`) builds a smooth triangle surface with Surface Nets: one vertex per cell the surface crosses, placed from the edge crossings, with normals from the field gradient.

- A sample below `isoValue` is inside (solid); above it is outside. Normals point out of the solid.
- A chunk meshes up to 128 cells per axis and needs `cells + 4` samples per axis: two before its origin and two after its far corner. The outer samples let neighbouring chunks agree exactly on the vertices and normals along shared faces, so chunks join without cracks or shading seams. Evaluate the field on one global lattice for every chunk.
- Positions are floats relative to the chunk origin, and the origin is carried in double precision, so a chunk far from the world origin keeps full precision.
- An optional per-sample material id is blended into up to four ids with weights summing to one per vertex, chosen deterministically. A vertex blends the materials of the solid corners of its cell.
- Output is deterministic. `creation_engine_scalar_field_mesher_smoke` checks a closed watertight surface, outward normals and winding, chunk seams, a chunk 20 million units from the origin, material blending and determinism.

Chunks at different sample spacing (level of detail) meet watertight, with seam spacings from `FieldChunk::faceCoarsening` and `lineCoarsening`; see [INSTANCING_AND_LOD.md](INSTANCING_AND_LOD.md).

## From FRust

```
extern fn engine_field_mesh(id: String, material: String, field: Vector<f32>, materials: Vector<i64>,
                            cx: i64, cy: i64, cz: i64, spacing: f64, ox: f64, oy: f64, oz: f64,
                            seams: i64) -> bool;
```

`id` names a runtime entity created with `engine_runtime_entity_create`. `field` is the `(cells + 4)^3` samples, x fastest; `materials` is empty or the same length. The host copies both during the call. The call returns at once: a worker thread (`engine::JobScheduler`, see `RUNTIME_JOBS.md`) meshes the chunk and cooks its Jolt triangle mesh, and the surface and static collision install on the simulation thread, in submission order, when they finish. An empty field removes the entity's surface and collision. Chunks are limited to 64 cells per axis and 65,536 vertices.

Job statistics (workers, submitted, delivered, failed, queue depth, run times) appear under `jobs` in the gameplay diagnostics, with the last field-mesh error.

Samples that land exactly on the iso value (an integer lattice, a clamped distance, a brush edit in squared-distance form) can place neighbouring cell vertices on one point. The mesher drops the zero-area triangles that would result, because geometry validation and the collision cook both reject them and a single one would otherwise fail the chunk.

A client can edit a stored field through an authoritative request with typed arguments; see "An authoritative terrain edit" in [AUTHORITATIVE_GAMEPLAY.md](AUTHORITATIVE_GAMEPLAY.md).

## Collision

`PhysicsWorld::CookGeneratedCollision` is pure and thread-safe, so cooking happens on a worker while the simulation keeps stepping. `ReplaceGeneratedCollision` accepts the cooked result and only installs it. `creation_engine_terrain_collision_smoke` cooks a 6,500-triangle terrain on a worker and walks a character over its hills.

## Behavior compilation

A streamed world adds entities as regions load, so a behavior could first be needed mid-tick, and compiling one takes long enough in a Debug build to stall a tick and drop the connected clients. A world with streaming enabled now loads every Behavior Pod the game defines when it starts, and the plugin host compiles a module when it loads, not at its first call.
