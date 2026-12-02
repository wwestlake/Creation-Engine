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
- `LodSkirtFaces` and `LodSkirtDepth` give, from the six neighbours' levels, which faces of a chunk border a different level and how far the flange must reach (1.5 times the coarsest differing neighbour's spacing).
- `TerrainLodPlanner` keeps the level of every resident chunk of a grid for a moving viewer and returns the chunks to mesh again: those whose level changed and those whose neighbours' levels changed (their flanges depend on it). Forgetting the second half is how seams come back, so the planner does it.

FRust: `engine_lod_level`, `engine_lod_skirt_faces`, `engine_lod_skirt_depth` (see `FRUST_PLUGIN_CAPABILITIES.md`), and `engine_field_mesh` takes `skirt_faces` and `skirt_depth` (0 and 0.0 for none).

## Seams

Surface Nets chunks at different spacing do not meet exactly. Whether a gap opens depends on which side is coarser: with the coarse chunk on the high-coordinate side the overlap happens to cover it, with the coarse chunk on the low side the coarse surface can stop short of the fine one's start and a hole opens (in the ball test, 302 of 5,172 view rays at 1:2 and 1,195 of 5,172 at 1:4 pass through the seam; with flanges none do).

`FieldChunk::skirtFaces` (bits -x +x -y +y -z +z) and `skirtDepth` make the mesher carry the surface on past its open edge on those faces, in the surface's own tangent plane and toward the neighbour: a flange. The two chunks then always overlap and nothing shows through, in either orientation and at ratios of 2 and 4. Both chunks of a mixed face take the flange. A face against a chunk of the same spacing takes none and keeps the exact shared vertices.

Flange triangles come after the surface triangles in the index list (`FieldMesh::surfaceIndexCount`) and their vertices after the surface vertices (`surfaceVertexCount`). Collision is cooked from the surface alone, so flanges are never ground.

## Corrections made in Step 12

- **Flange normals.** The first flange code kept a pointer into the mesher's normal array while appending to it, so a reallocation left garbage normals on flange vertices (wrong shading, and in some chunks geometry the engine rejected as non-finite). Fixed by copying the normal; `creation_engine_terrain_volume_smoke` now meshes every chunk of an editor-size terrain at every level with flanges (1,728 meshes) and requires finite, in-range geometry.
- **Flange depth.** A flange now sits 2% of its reach below the surface it continues, so where the neighbouring chunk's own surface overlaps it, the neighbour wins the depth test instead of the two fighting in stripes.

## Verified

- `creation_engine_instancing_smoke`: grouping (order, separation by material, tint and eligibility, every object drawn once).
- `creation_engine_terrain_lod_smoke`: level selection and hysteresis; flange seams on a bumpy height field and on a closed ball across the shared face, both orientations and ratios of 2 and 4, against a same-level control; the planner against a viewer 4e9 m from the origin matching one at the origin level for level, and every chunk's flanges agreeing with its neighbours' levels after each update; mesh cost per level.
- `CreationEngineInstancedRenderSmoke` (needs a window and a GL context, not in the default run): pixels of an instanced draw against one draw per object through the real material host shader, and timing.

## Representative measurements (Debug build)

Debug build, this machine; a Debug build exaggerates CPU cost and shows ratios better than absolute times.

| Measurement | Result |
|---|---|
| Draw calls for a scene of 25,500 objects (20,000 trees of 4 kinds, 5,000 rocks of 3, 500 one-offs) | 507 instead of 25,500 (7 instanced draws stand for 25,000 objects) |
| Grouping that scene each frame | 12.7 ms in Debug, done once per frame for both VR eyes |
| 4,000 copies of one mesh through the real material host shader | 4.06 ms with a draw each, 0.45 ms instanced (9.0x), submit and finish |
| Pixels | an instanced draw matches one draw per object within 1 of 255, 0 of 65,536 pixels differ by more than 2 |
| Mesh cost per chunk of 32 m x 32 m x 32 m, level 0 / 1 / 2 / 3 | 5,936 / 1,464 / 344 / 70 triangles; 25.7 / 5.7 / 1.2 / 0.5 ms to sample and mesh |
| 625 resident chunks (25 x 25, 800 m across) around a viewer, levels from a 64 m base | 187,280 triangles and about 0.8 s to mesh, against 3,710,000 triangles and about 16 s all at level 0 (19.8x and 19.6x less) |
| Walking viewer: chunks to mesh again per update | 11.5% of the resident chunks (3,943 of 34,375 over 55 steps of 7.3 m) |
| Seams, ball across a 1:2 and a 1:4 border, coarse chunk on the low side | 302 and 1,195 of 5,172 view rays pass through without flanges; none with |

The mesh-time figures are Debug and include sampling the test field; a game's own field cost is separate.

## Limitations

- Flanges close seams for the eye; they are not a topologically watertight join. A flange extrapolates the surface along its tangent, so on a strongly curved surface it departs from the true surface by about the curvature times the flange width squared, hidden by the neighbouring chunk's own surface.
- A surface lying flat against a chunk face has no direction to carry on in; it gets no flange at that vertex.
- Instancing groups exact matches of mesh, material and tint. Objects with per-object material parameter overrides, skinned objects and generated surfaces draw singly.
- Distant-object level of detail (swapping an object's mesh by distance) is not part of this step; only terrain chunks have levels.
- GPU frame time is not measured headless; the measurements below are CPU submission and mesh-time figures.
