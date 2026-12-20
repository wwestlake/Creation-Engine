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
