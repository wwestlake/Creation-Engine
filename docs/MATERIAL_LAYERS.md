# Material layers: per-vertex blend, layer textures, triplanar

General-purpose material graph capabilities in the shared MaterialSystem (`shared/MaterialSystem`). They are not terrain-specific: any generated or imported geometry that carries per-vertex material data can use them, and any graph can use the nodes.

## Nodes

| Node | What it does |
|---|---|
| **Vertex Material Blend** (`material.vertexblend`) | Outputs `layer0`..`layer7`: how much of each layer the surface has at this point, interpolated across the triangle. Geometry with no blend data reads `layer0` = 1 where a layer sample falls back. |
| **Layer Texture Sample** (`material.texture.layersample`) | Samples a texture array. `layers` is a `;`-separated list of image paths, one per layer (up to 64). `layer` >= 0 picks that layer; below 0 (the default) blends layers by the vertex weights. |
| **Triplanar Sample** (`material.texture.triplanar`) | Projects a layer set along the three world axes and blends by the surface normal, so the surface needs no UVs. Unconnected `position` and `normal` use the surface's world position and normal. `scale` is repeats per world unit, `sharpness` narrows the blend between projections, `layer` works as above. |

World position and normal were already available as **World Position** and **Pixel Normal WS**.

Images in a layer set may differ in size; later layers are resampled to the first one's size. Each layer is stored as RGBA8 with mipmaps. As with Texture Sample, `layers` takes absolute file paths (no asset picker yet).

## Geometry

`ce::Vertex` gained `materialIds[4]` and `materialWeights[4]` (attribute locations 5 and 6). A vertex blends up to four layers; weights sum to 1 and ids are 0..7. All-zero weights mean "no blend data". `ValidateGeometry` rejects other values.

Ids cannot be interpolated across a triangle, so the vertex stage turns each vertex's (id, weight) pairs into one weight per layer (two `vec4`s, layers 0-3 and 4-7), which interpolate correctly. Per-vertex blending therefore addresses the first 8 layers of a set; a fixed `layer` index can address all 64.

Generated geometry's serialized format is now version 2 (64 bytes per vertex). Version 1 payloads are rejected: the suite is pre-release and generated geometry is regenerated, not stored long-term.

## FRust

- `engine_geometry_submit_blended(id, kind, material, vertices, indices, blends) -> bool` is `engine_geometry_submit` plus `blends`, a `Vector<f32>` of 8 floats per vertex: four ids, then four weights.
- `engine_field_mesh` already takes a material id per sample; the mesher's per-vertex blend now reaches the vertices, so a meshed volume shows its materials with no extra call.

## Compatibility

- A graph that uses none of the new nodes compiles to exactly the GLSL it did before; `CE_USES_VERTEX_LAYERS` and the vertex attributes appear only when a layer node or Vertex Material Blend is present.
- The vertex stage defines `CE_VERTEX_STAGE`: derivatives do not exist there, so layer samples read mip 0 in that stage.
- Meshes without blend data (glTF, OBJ, procedural shapes) have zeroed attributes 5 and 6, unread by every existing shader.

## Verified

- `creation_suite_material_system_smoke`: compiler output for the new nodes, slots and uniforms, and that existing graphs are unchanged.
- `CreationEngineLayeredMaterialRenderSmoke` (opens a small window and an OpenGL context; not in the default test run): renders through the real host shaders and reads pixels back. A quad blends red / even mix / green across its width from per-vertex weights, with a layer set loaded from image files of different sizes; triplanar shows a checker on a surface whose UVs are constant (pixel range 111..188) where the same texture sampled by those UVs is flat (187..188); a compiled constant-colour graph and the fixed PBR path still render.
- Spatial streaming, streamed geometry on a desktop client, runtime parity and the developer API tests pass with the version 2 geometry format.

## Limitations

- **Outstanding engineering requirement:** durable material graph persistence and runtime availability. Authored material graphs are not yet persisted (MATERIAL_SYSTEM_PLAN, Stage 3): a graph lives in the editor's Material panel session, so a Player or Server does not load one yet, and a layered terrain material cannot ship in a standalone build until it does. A graph must save as a named VFS asset, load in the editor, Player and Server, and compile on load. Recorded as required by the Executive Director, 2026-11-30.
- Layer paths are absolute file paths, as Texture Sample's are.
- Per-vertex blending addresses 8 layers; no height-based blending or normal-map layers yet.
- The CreationTexture app shares the compiler but its preview host does not bind layer sets or define the vertex-layer globals; a texture graph using these nodes will not preview there.
- A field whose material ids reach 8 or more fails geometry validation and the chunk is reported as failed (`jobs` diagnostics) rather than clamped.
- The Surface Nets mesher emits at most four materials per vertex; a field with more distinct materials around one vertex keeps the four strongest.
