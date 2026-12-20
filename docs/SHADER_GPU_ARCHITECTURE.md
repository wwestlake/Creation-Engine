# Shader and GPU resource architecture (CE order 2026-12-20)

Living record of the corrective work and its measurements. Baseline: Engine PR 223 diagnostics; capture data lives beside `FINDINGS.md` in `D:\0000-VRGame\tech-research\gpu-timeout-2026-12-20\` (captures `capture2` to `capture7`, one folder each, never overwritten).

## PR-A: instance ring buffer and shared vertex buffers

### Measured cause of the warehouse VRAM exhaustion (desktop, RX 480 8 GB, Debug editor, `DJEHUTI_RENDER_DIAG`)
The Material Warehouse's 63 CAD-exported GLB models contain 18,568 glTF primitives. Primitives of one model often reference one shared vertex array and differ only by index list, and the loader hands every primitive its own copy of that array. `AssetCatalog` uploaded each copy to its own vertex buffer: ~500 copies of a 1.1 MB array for one model, 5 to 7 GB in total, which is the whole card.

| Measure, warehouse load (model 27 of 62 / end of load) | Before (capture 2) | After (capture 7) |
| --- | --- | --- |
| Static vertex/index buffer bytes (tracked) | 7.28 GB at model 33 | 31 MB at model 27, 62 MB at end |
| Buffer allocations | 17,629 at model 33 | 19,060 at end (index buffers and VAOs, each small) |
| `GL_ATI_meminfo` free texture memory | 1.0 GB and falling (negative in PR 223's capture) | 8.07 GB, flat |
| Driver reset | none (editor closed before it) | none |

The negative free-memory values in the PR 223 capture were the driver reporting an over-committed pool, not a sampling bug (signed 32-bit KB cannot overflow at 8 GB); they recovered to a flat 8.07 GB once buffer residency dropped.

### Changes
- `gl::InstanceRing` (one shared stream buffer per GL context, orphaned only when it wraps) replaces a `glBufferData` orphan per instanced draw call (per mesh, per shadow pass). `InstanceRingCursor` is the pure sub-allocation logic, unit tested (`creation_engine_instance_ring`). Capture 2 and later show one ring allocation (8 MiB) for the whole session.
- `Mesh::Upload` accepts a shared `gl::Buffer`; `AssetCatalog::GetOrUploadMesh` shares vertex buffers by content hash (128-bit, exact bytes) and whole meshes by vertex plus index content. Generated geometry (`ViewportComponent::generatedMeshes_`) goes through the same function. Counters: `MeshUploadCount`, `MeshShareCount`, and `mesh-upload`/`mesh-share`/`resolve-groups` diagnostic events (diagnostics stay disabled by default).
- `tests/InstancedRenderSmoke.cpp` (was stale against `Material::Resolve`) is fixed, still passes (instanced output equals one-by-one draws) and checks that shared vertex buffers share one GL buffer.

### Still open after PR-A (next PRs)
- The warehouse now loads and holds VRAM, but renders 18,379 draws (560k triangles) in the main pass and ~36k in shadows: median GPU 607 ms for sky and meshes, 182 ms shadows per frame in the Debug editor. Primitives that share a material must be merged or batched per model (static batching); this is the next corrective work.
- Everything in order sections 3 to 8 other than instance streaming and mesh sharing (shader caches, incremental asset resolution, scheduling, lifecycle, material fallback, normal space).

## PR-A2: merged surface sections (draw reduction)
CAD-exported models give every face its own glTF primitive and material (unique surface id, identical content). `AssetCatalog::BuildMergedSections` groups the surfaces after the first by (shared vertex buffer, opaque untextured material values) and joins their index lists into one mesh over the shared vertex buffer (`Asset::merged`). `ViewportComponent`'s asset resolver draws the merged mesh for a group unless the part assigns a material to any surface in it, in which case that group's surfaces draw one by one, so per-surface identity and overrides are kept. Skinned, textured, graph-material and translucent surfaces are never merged.

Warehouse (desktop RX 480, Debug editor, capture 9 vs capture 7), steady frame:

| | Before | After |
| --- | --- | --- |
| Main pass draws | 18,379 | 394 |
| Shadow pass draws | ~36,000 | 1,182 |
| Main pass (sky and meshes) GPU median / max | 607 / 783 ms | 1.7 / 114 ms |
| Shadows GPU median / max | 182 / 260 ms | 115 / 160 ms |
| Free VRAM | 8.07 GB | 8.09 GB |
| Load of the 63 models (Debug) | ~13 min | ~11 min |

Shadows are now triangle-bound (1.68 M triangles over the cascades), not draw-bound; that, and the load time (message-thread asset resolution), are for later PRs. No driver reset occurred.

## PR-D: incremental material loading
`material::LoadMaterialLibrary` takes a `MaterialLoadCache`. Level 1 is keyed by asset id, version id, revision and path; level 2 by media type plus a 128-bit content hash. A material whose revision or content is unchanged is not decoded or compiled again (texture references are re-resolved every time). `ViewportComponent` owns the cache and logs each material problem once instead of on every resolve (no "Scratch" flooding).

## PR-B: shader program cache
`ShaderComposer` memoizes programs by entries, defines and a 128-bit hash of the material source. A failed compile is remembered and logged once. Per-call console output is gone. Material-graph programs are evictable (`TrimUnused`, 600 frames unused, called every 300 frames, limit 512); built-in programs never are. `Material::Resolve` re-validates its cached program through a generation counter. `shader-cache` diagnostics events report hits, misses, compiles, failures, evictions, compile ms, program count, graph compiles and mesh uploads.

Warehouse results (capture 10, Debug editor, RX 480):

| Action | Graph compiles | Shader compiles | Notes |
| --- | --- | --- | --- |
| Cold load (46 materials) | 46 | 29 (787 ms total) | LoadMaterialLibrary 644 ms |
| Unchanged `scene.save` | 0 | 0 | save 4.7 s (serialise + manifest) |
| Entity move (`scene.entity.set`) | 0 | 0 | |

Free VRAM stays flat; tracked buffers 66 MB. Still open: the cold load is ~10 min in Debug, dominated by per-primitive mesh creation (18,448 uploads) rather than materials; persistent program-binary cache (PR-C), off-thread compile (PR-E), normal-map fix (PR-F), lifetime (PR-G), game-build preparation (PR-H) and shadow triangle budget remain.
