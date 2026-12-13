# Instancing and level of detail

Order 003, Step 10 of 13. Two rendering capabilities for large worlds, both generic: a game supplies the objects and the terrain, the engine decides how to draw them cheaply.

## Instanced drawing

Objects that share a mesh, a material and a tint are drawn once with a list of transforms instead of once each.

- `engine::BuildInstanceBatches` (`EngineCore/include/engine/instancing.h`) is the pure grouping step. It groups equal candidates in first-appearance order and leaves anything that needs per-object draw state (skinning, per-object material parameter overrides, generated surfaces) as an ordinary single draw. Tints are compared at 8 bits per channel.
- `Mesh::DrawInstanced` uploads the transforms (16 floats each) as a per-instance mat4 attribute at locations 7 to 10 and issues one `glDrawElementsInstanced`. The attributes are switched off again afterwards, so a plain draw of the same mesh reads no instance data.
- `material_host.vert` takes the model matrix from the attribute when `uInstanced` is set, and derives the normal matrix as the inverse transpose of its upper 3x3 (the plain path still uses `uNormalMatrix`).
- The viewport groups the frame's renderables once per frame (the grouping does not depend on the eye, so both VR eyes share it) and draws each group with the material and uniforms of its first member.
- Large-world integration: the transforms are the snapshot's world transforms, which already carry `RenderZoneView`, so an object is placed the same whether it is instanced or not and whichever zone it is in.

`ViewportComponent::LastDrawStats()` reports `drawCalls`, `instancedDraws`, `drawnObjects` and `meshPassMicros` (CPU time of the mesh pass) for the last frame. They appear in the game window diagnostics.

## Terrain level of detail

`engine/terrain_lod.h` (pure, double precision, so exact at any absolute distance):

- `SelectLodLevel(policy, distance, current)`: level 0 is finest; each doubling of distance is one level; `hysteresis` keeps a chunk at its level until the distance passes a boundary by that fraction.
- Every chunk covers the same span at any level: level L has spacing `base * 2^L` and `baseCells >> L` cells per axis, so a distant chunk is far cheaper to sample and mesh.
- `LodSeamsFor(level, faces, edges)` gives a chunk its seams from its 6 face neighbours' and 12 edge neighbours' levels (-1 where nothing is loaded): how many levels coarser each face (the coarser of the two chunks) and each chunk edge (the coarsest of the four chunks around it) is meshed. `LodSeams::Pack` / `Unpack` carry them as one integer.
- `TerrainLodPlanner` keeps the level of every resident chunk of a grid for a moving viewer and returns the chunks to mesh again: those whose level changed and those whose seams changed because a neighbour's level changed. Forgetting the second half is how cracks come back, so the planner does it. `SeamsOf(coord)` gives a resident chunk's current seams.

FRust: `engine_lod_level`, `engine_lod_seams` (see `FRUST_PLUGIN_CAPABILITIES.md`), and `engine_field_mesh` / `engine_job_field_mesh` take the packed `seams` (0 where every neighbour shares the chunk's level).

## Seams: watertight joins

Surface Nets chunks at different spacing do not meet exactly: each side's outermost vertices sit at its own spacing, so a gap or overlap opens along the shared face. The joins are closed in the mesh itself (P3, 2026-12-07; this replaces the earlier flanges, which hid seams for the eye but left collision open).

Every chunk closes its surface onto its six face planes. Where the surface crosses a face, the chunk's mesh ends on vertices that lie in that plane: one per face square, computed from the four samples at the square's corners, and one per segment of a chunk edge, computed from that segment's two end samples. The chunk on the other side of the face computes exactly the same vertices from exactly the same samples, and closes its own surface onto them. So the two meshes share their boundary, and the union is a closed surface. A chunk's mesh still depends on its own samples alone; nothing is exchanged between chunks.

Where the two chunks have different spacings, the face is meshed at the coarser spacing (`FieldChunk::faceCoarsening`), and a chunk edge at the coarsest of its four chunks (`lineCoarsening`). The finer chunk constrains its samples in that plane to the coarse samples (linear along coarse lines, bilinear inside coarse squares), so both chunks see the same surface crossing the plane: a sign change the fine chunk sees there is always one the coarse chunk sees too. This holds for any ratio of levels and for every combination around a chunk edge or corner.

The mesh is the collider: there is no separate seam geometry and nothing to exclude, so a character cannot fall through a level seam (`FieldGeometry` cooks collision from the same mesh it draws).

## Verified

- `creation_engine_instancing_smoke`: grouping (order, separation by material, tint and eligibility, every object drawn once).
- `creation_engine_terrain_lod_smoke`: level selection and hysteresis; seam spacings from neighbour levels; closure (every edge of the welded union shared by exactly two triangles) of a ball across the corner of eight chunks for six mixes of levels 0 to 3, of terrain across four chunks of levels 0, 1, 2 and 0, and of a 1:4 pair; view rays through a 1:2 seam on a bumpy height field and on a ball; a control showing that without seam spacings the same ball has open edges; the planner against a viewer 4e9 m from the origin matching one at the origin level for level, and every chunk's seams agreeing with its neighbours' levels after each update; mesh cost per level.
- `creation_engine_terrain_volume_smoke`: every chunk of an editor-size terrain at every level, with and without coarser seams (1,728 meshes), gives finite, in-range geometry.
- `CreationEngineInstancedRenderSmoke` (needs a window and a GL context, not in the default run): pixels of an instanced draw against one draw per object through the real material host shader, and timing.

## Representative measurements (Debug build)

Debug build, this machine; a Debug build exaggerates CPU cost and shows ratios better than absolute times.

| Measurement | Result |
|---|---|
| Draw calls for a scene of 25,500 objects (20,000 trees of 4 kinds, 5,000 rocks of 3, 500 one-offs) | 507 instead of 25,500 (7 instanced draws stand for 25,000 objects) |
| Grouping that scene each frame | 12.7 ms in Debug, done once per frame for both VR eyes |
| 4,000 copies of one mesh through the real material host shader | 4.06 ms with a draw each, 0.45 ms instanced (9.0x), submit and finish |
| Pixels | an instanced draw matches one draw per object within 1 of 255, 0 of 65,536 pixels differ by more than 2 |
| Mesh cost per chunk of 32 m x 32 m x 32 m, level 0 / 1 / 2 / 3 | 6,182 / 1,582 / 404 / 102 triangles; 42.4 / 7.2 / 1.6 / 0.5 ms to sample and mesh |
| 625 resident chunks (25 x 25, 800 m across) around a viewer, levels from a 64 m base | 216,446 triangles and about 1.1 s to mesh, against 3,863,750 triangles and about 26 s all at level 0 (17.9x and 24.1x less) |
| Walking viewer: chunks to mesh again per update | 9.2% of the resident chunks (3,173 of 34,375 over 55 steps of 7.3 m) |
| Seams, ball across the corner of eight chunks, six mixes of levels 0 to 3 | 0 open and 0 over-shared edges of 4,248 to 23,832 |
| Seams, ball across a 1:2 border | 0 of 5,172 view rays pass through; without seam spacings 136 open edges |

The mesh-time figures are Debug and include sampling the test field; a game's own field cost is separate.

## Limitations

- Normals at seam vertices are computed by each chunk from its own samples, so the two sides of a seam can differ slightly in shading; positions agree.
- Both chunks of a seam must sample the field identically at shared lattice points (the same global lattice, the same field function). A game that evaluates its field differently per chunk can still open hairline cracks.
- Instancing groups exact matches of mesh, material and tint. Objects with per-object material parameter overrides, skinned objects and generated surfaces draw singly.
- Distant-object level of detail (swapping an object's mesh by distance) is not part of this step; only terrain chunks have levels.
- GPU frame time is not measured headless; the measurements below are CPU submission and mesh-time figures.
