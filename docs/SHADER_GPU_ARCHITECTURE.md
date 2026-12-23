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

## PR-E1: joined surfaces without per-primitive meshes, and shadow caster culling and reuse
Measured cause of the ~10 minute cold load (debugger samples of the GL thread): per glTF primitive, `AssetCatalog` hashed and scanned the whole 12,050-vertex array again and created a Mesh, a Material and map entries for every one of 18,568 CAD faces, then threw most of them away in the merge step. Now:
- `AssetCatalog::VertexSetFor` matches a primitive's vertex array against the last four arrays by memcmp, so its hash, bounds, palette and skin scan run once per array (`Mesh::Analyze`, `Mesh::Upload(..., known)`).
- `BuildSurfaces` classifies primitives first. Opaque, untextured, unskinned ones get a shared Material (by colour signature) and a `LazySurfaceMesh`; no Mesh object is made. They are grouped by (vertex array, material) and each group is uploaded once as a joined mesh (`Asset::merged`). A part that overrides a surface realises that surface's mesh on demand (`Asset::Surface::GetMesh`, `Mesh::StageShared`: index data only, uploaded on first draw, sharing the group's vertex buffer).
- Textured, masked, translucent and skinned primitives keep the old per-primitive path.

Shadows: the depth fragment program contained a runtime-conditional `discard` for masked materials, which forced late depth tests for every opaque caster. Opaque casters now use a program compiled without it (`ALPHA_MASK`). Casters are culled against the light's frustum (lossless: they would be clipped anyway), and a shadow layer whose light matrix and caster signature (meshes, materials, transforms, particle meshes) are unchanged is reused (`ShadowRenderer::Render(..., casterSignature)`); skinned casters disable reuse.

Warehouse (desktop RX 480, Debug editor, capture 12 vs capture 10):

| | Before | After |
| --- | --- | --- |
| Cold load from editor start to ready | ~10 min | ~115 s |
| `ResolveProjectAssets` | 654.8 s | 83.7 s |
| Mesh uploads | 18,448 | 300 |
| Shadow pass GPU, layers redrawn | 130-220 ms | 1.6 ms (578 draws, 730 k triangles after culling, from 1.18 k draws, 1.68 M) |
| Shadow pass GPU, unchanged | 130-220 ms | 0.001 ms (3 of 3 layers reused) |
| Shadow laps over 8 ms in the session | every frame | 0 |
| Tracked buffers across 4 scene transitions | | flat at 66,018,896 bytes, 776 allocations |
| Free VRAM | 8.09 GB | 8.08 GB |

Still open: the remaining 84 s of load (glTF parse, material resolution 14 s, per-entity resolution), the periodic 100-250 ms main-pass timestamp gaps that appear when frames are otherwise idle (probably swap/compositor wait attributed to the next lap; not yet proven), Release-build timings.

## PR-C: persistent program-binary cache, and glTF vertex-array memo
`ShaderComposer::SetBinaryCacheDirectory` keeps each linked program's driver binary (`glGetProgramBinary`) in `shader-cache/` beside the editor executable (like `logs/` and `world-cache/`; `DJEHUTI_SHADER_CACHE=0` turns it off). The file name is a 128-bit hash of the composed vertex and fragment source plus GL vendor, renderer and version, so a driver update, another GPU or any shader edit selects a different file; an unreadable or rejected binary is deleted and the program is compiled normally. `shader-cache` diagnostics report `binaryLoads`, `binaryLoadFailures`, `binaryWrites`, `binaryLoadMs`. Tested in `InstancedRenderSmoke` (write, reload by a second composer with no compile and working uniforms, damaged file falls back to compile).

`GltfLoader` converts a vertex array once per distinct accessor set and copies it for the other primitives of the model (CAD exports read one array 295 times).

Warehouse (Debug editor):

| Run | Shader compiles | Binary loads | Compile / binary load time | `ResolveProjectAssets` |
| --- | --- | --- | --- | --- |
| Capture 12 (no cache, no glTF memo) | 29 | 0 | 919 ms | 83.7 s |
| Capture 13b, partly warm | 19 | 10 | 1,060 ms + 17 ms | 71.4 s |
| Capture 13c, warm | 0 | 29 | 433 ms | 66.5 s |

On this driver compiling is quick, so the saving is half a second per start; the cache matters more on drivers and graphs that link slowly, and for a packaged game it is what the build-time preparation stage (PR-H) pre-fills.

## PR-E2/F: last known good shader, flat fallback, Normal Map node
- `Material::Resolve`: when an edited material graph does not build, the material keeps drawing with its last source that did (`UsingLastGood()`); a material that never built draws flat magenta (`UsingFallback()`, `ApplyUniforms` sets the flat colour) instead of vanishing. The composer remembers the failure, so a broken graph is compiled and logged once, not every frame (`InstancedRenderSmoke`: 20 later frames add no compile or failure).
- Suite `material.normalmap` (Normal Map): tangent-space map to the world-space normal Material Output takes, with a derivative-based tangent frame (no stored tangents) and a flipGreen option. The warehouse production materials wire a decoded tangent-space vector straight into Normal, which is read as world space; `build_production_materials.py` should be changed to use this node on the raw sample (game repo, not part of this PR).
- The compiler assigns each Texture Sample to a local once (`ceSampleN`), so a sample read by three component masks is one fetch.
- Tests (`LayeredMaterialRenderSmoke`, real GL): a flat Normal Map renders identically to no map; with UVs a tilted map darkens the surface (78 vs 172 green); a sample read three times generates one `texture(` call. The test's stale `Material::Resolve` call was fixed.

## PR-E3: asset resolution off the message thread
`ViewportComponent::ResolveProjectAssets` now hands the work to a single worker thread (`AssetResolveLoop`; requests made while it runs are coalesced into one more pass). The worker decodes each model and material, and passes GPU creation to the GL thread one model at a time. Callers that read the Catalog straight afterwards (spawning, placing, undo) keep the old behaviour because `ResolveProjectAssets` waits for the worker; opening a scene, the deferred startup resolve and the retry callbacks use `ResolveProjectAssetsAsync` and return at once. `StartupStatus` activity shows "Loading model n of m" during the load and "Ready" at the end. The packaged player keeps the inline path. The destructor stops and joins the worker before the GL context detaches.

Message-thread responsiveness during the warehouse cold load (Debug editor, `/v1/health` polled every 2 s):

| Build | Cold load, polls with a stalled message thread | Longest stall |
| --- | --- | --- |
| Before (capture 12) | whole load | ~75 s |
| Startup path still synchronous (capture 14) | 21 of 150 | 37 s |
| This change (capture 14c) | 1 of 30 (before the first frame, scene deserialisation) | ~2 s |

Scene transitions (reception to warehouse and back, twice, warm): 8-15 s each; the message thread still stalls for the 4 s `SaveActiveScene` (serialise plus manifest commit) and the 2-3 s scene deserialise at the start of each open. GPU buffers stay at 66,018,896 bytes in 776 allocations across all four transitions.

## PR-H: build-time shader preparation
Developer API `assets.shaders.prepare` (control token) links, on the GL thread, every program the installed materials need (static and skinned variant of each) so `shader-cache/` holds their driver binaries, and writes `shader-cache/manifest.json` (GPU renderer, GL version, material count, per-file sizes, programs compiled versus loaded). It refuses while assets are still resolving. A game build runs it after the project's materials resolve and ships the folder with the game; a player on the same GPU and driver then starts with zero shader compiles (warm start measured in PR-C: 0 compiles, 29 binary loads), and any other GPU or driver misses the file name and compiles normally. Measured on the warehouse project: 46 materials, 0 failures, 101 program binaries from an empty cache (first call), 0 compiles on a repeat call.

## Acceptance matrix (2026-12-20, RX 480 8 GB, driver 24.9.1, warehouse scene of the VRGame project)
Evidence: `tech-research/gpu-timeout-2026-12-20/capture10..18` in the game repository. Debug = Debug editor, Release = Release editor.

| Metric | Previous | Debug now | Release now |
| --- | --- | --- | --- |
| Warehouse cold load to ready | about 10 min | about 85 s | about 40 s (shader cache empty), 32 s warm |
| `ResolveProjectAssets` | 654.8 s | 66 s | 31 s cold, 26 s warm (materials are 20-25 s of that) |
| Mesh creations | 18,448 | 300 (89 shared) | 191 |
| Shadow pass GPU | 130-220 ms | 1.6 ms when layers redraw, about 0.001 ms unchanged | median 0.00 ms, max 0.99 ms |
| Shader compiles on ordinary save or movement | 0 | 0 | not separately run |
| Shader compiles, warm start | 29 | 0 (29 binary loads) | 0 (11 binary loads) |
| Graph edit of one material | not measured | 1 graph + 1 program compile (98 ms), nothing else | not run |
| Invalid graph | log flood risk | rejected at save, 0 compiles, 0 log lines in 3 attempts | not run |
| Parameter edit | not measured | parameters are uniforms (`uMaterial_*`), no recompile by construction; not timed live | not run |
| Tracked GPU buffers | 66 MB | 66,018,896 bytes / 776 allocations, flat across 4 scene transitions | not run |
| Message thread during cold load | stalled for the whole load | 1 of 30 polls stalled | 0 of 16 polls stalled |
| Scene transition freeze | 20-30 s | 8-15 s per transition; the 4 s scene save and 2-3 s deserialise still on the message thread | not run |
| Fixture persistence | not tested | 1,559 entities identical after save and reopen | |

Not established: the root cause of the earlier GPU timeout. About 10% of sampled main-pass laps in Debug are 100-250 ms with no known cause. `runtime.start` stalls the message thread for about 170 s in Debug while game scripts compile in-process.

## Stability and responsiveness order, 2026-12-21

Measured and changed (Debug and Release, RX 480, warehouse scene):

- **GL object lifetime.** Buffers, vertex arrays and textures record the context that created them and are deleted only
  on that context (`Render/GL/Retirement`); other threads queue the name for the owning context's next frame. The old
  global retired-mesh list deleted names under whichever context drew next. The instance ring is released with its context.
  This is the evidence-based candidate for the `atio6axx.dll` shutdown crash. It was never reproduced directly, so it is
  not proven. 10/10 client open/close cycles were stable on the final build.
- **Open defect.** The game client still logs bursts of `GL_INVALID_OPERATION` on `glBindVertexArray`,
  `glVertexAttribPointer` and `glDrawElements` when it opens. `AssetCatalog::GetOrUploadMesh` hands one `Mesh` (VAO plus
  buffers owned by one context) to every viewport, but the editor and the client use separate non-shared contexts.
  Each context needs its own VAO over shared data or its own mesh upload. Not fixed.
- **Diagnostics were the "main pass spike".** The render diagnostics flushed to disk on the render thread for every
  record (about 25 ms), so section times and GPU timestamp gaps contained the file stall. Records now go to a writer
  thread. Idle warehouse, Release: CPU frame median 7.9 ms, p95 13.2, p99 15.5, max 46.3; GPU median 2.5, p95 5.3, p99 9.5,
  max 13.7. Debug: CPU median 12.9, p95 20.5, p99 28.4, max 56.9; GPU median 2.2, p95 8.3, p99 14.3, max 40.7.
  The GPU-timeout root cause (memory exhaustion) is still not established; no timeout was observed in these runs.
- **Shadow invalidation.** No change: 0 redraws. Moving a caster or a light: exactly 1 redraw each.
- **Message thread.** Log flush is off-thread with a bounded backlog. Script compilation for Play runs in a child
  process (cold ~3.5 min, not on the message thread) with a persistent content-keyed cache by default. VFS service
  discovery is cached (it cost ~17 s per game-client open). The import watcher keeps its subscription across scene loads.
  Scene open and save still run on the message thread (Release open ~2.9 s, save ~2.4 s; Debug open ~6-8 s, save ~4-5 s);
  `ProjectSession` is not thread-safe, so moving them needs a snapshot-then-persist design. Not done.
  A first scene save after startup took 36 s once in Debug with the resolve worker running; not diagnosed.
- **Plugins.** Descriptors carry `sourceHash`; `project.code.read/write` return `sha256`; a stale or damaged installed
  module is refused with an explicit message. Other projects must reinstall the portal plugin (2.1.0).
- **Not done:** 19-material reference comparison, normal-map and seam image checks, packaged-game artifact test,
  glow render verification in a game client, automated threshold tests beyond the plugin hash test.

### Follow-up 2026-12-21 (second pass)

- **GL errors at game-client open: root cause found and fixed.** The game-client viewport's GL context is closed and created
  again on the same `ViewportComponent` and the same `juce::OpenGLContext` object several times while the client closes. GL
  wrappers kept the old incarnation's names (the grid buffer was uploaded to a name the new context never generated,
  meshes drew with dead VAOs), and the retirement code keyed owners by context address, so an old name could even be
  deleted inside the new incarnation. Owners are now generation numbers (`gl::Owner`, `gl::OwnerGone`): buffers, VAOs and
  textures notice a closed incarnation and re-create themselves, or are skipped when drawn. A mesh from a closed incarnation
  draws nothing until it is uploaded again (the CPU data is not kept for unskinned meshes). `ShaderComposer` generations
  now start in a range of their own, because a composer rebuilt after re-creation restarted at 1 and materials kept dead
  program pointers (`glUseProgram: GL_INVALID_VALUE`). GL error lines now carry the context, the last finished pass and a stack.
  After the fixes 0 `[gl] error` lines in 6+5+4 client cycles (Debug) and 5+2 (Release). The re-creation is intermittent, so
  a clean run is evidence, not proof.
- **Scene save.** Debug save: scene serialise 0.37 s, encode 0.38 s, write 0.03 s, **manifest commit 3.65 s** (the manifest is
  1.2 MB, 1,125 catalog entries, read + merged + written back with a second parse of the answer). The commit now writes
  conditionally on the revision this session last saw and only falls back to read-merge-write on a conflict: Debug save median
  4.4 s to 2.9 s, Release 2.4 s to 1.7 s; opens Release 2.8/2.9 s to 2.0/1.9 s. A scene save or load no longer waits for the
  asset-resolve worker (it reads a copy of the session taken when the job was queued); that wait was the 31-36 s first save.
  Still on the message thread, and still dominated by the 1.2 MB manifest write: a delta manifest endpoint in the VFS service
  is the remaining fix. ProjectSession is not thread-safe, so no worker was added.
- **Release, final build, idle warehouse** (`scripts/acceptance_thresholds.py`): CPU frame median 8.1 ms, p95 13.1, p99 15.7, max 40;
  GPU median 2.0, p95 7.4, p99 10.1, max 18. 0 stalled health polls in 20, warm start to Ready 10 s with 0 shader compiles
  (13 binary loads), 5 of 5 client cycles stable.
- **P4 image checks** (`game/materials/production/checks/material_texture_checks.py`, game repo): 16 texture materials, basecolor seam
  ratio 0.8-1.8 against a limit of 2.0; normal maps unit length (1.00), blue dominant (z 0.67-0.96), centred. The height and normal
  maps are uncorrelated so the green-channel convention cannot be established from the images (reported as undetermined). Constant
  occlusion maps on 7 materials and a constant roughness map on dark_walnut are reported as warnings. The 3 artworks have no normal map.
  There are no approved reference renders in the repository; `tech-research/gpu-timeout-2026-12-20/baseline-views-debug` holds 6
  Debug views of the warehouse (brick and fieldstone checked by eye: no visible seams) as a candidate baseline awaiting approval.

### Follow-up 2026-12-22

- **Delta manifest commit** (Suite PR 273): the VFS service has `POST /project/manifest/delta`; `ProjectSession::commit` sends only the
  changed descriptors, removed keys and changed top-level fields and falls back to the full conditional write on a missing route,
  conflict or failure. Debug scene save: manifest commit 3.65 s to 1.8 s (client diff 1.2 s in Debug, service 0.6 s), save median
  4.4 s to about 2.6 s. Scene save and open are still on the message thread (they touch the non-thread-safe ProjectSession and the
  GL-owned world); moving them needs a session snapshot design and is not done.
- **Packaged game**: the exporter now ships `shader-cache/*.glbin` and its manifest when the runtime template holds them, and the
  client reads `shader-cache` beside its executable (warm start: 0 compiles, 13 binary loads, verified in the editor). No
  distribution runtime templates are built on this machine, so a real export and a start of the exported game were not run.
- **Return-portal glow**: not implemented in the game (WAREHOUSE_ACCEPTANCE says so) and no specification of the effect exists.
  The ring uses the shared portal builder and renders with its dormant tint in the editor view. Needs a design decision.
- **Client shutdown, Debug vs Release**: 16 Debug and 7 Release start/stop cycles, all stable, 0 GL errors; the original
  `atio6axx.dll` access violation has not recurred but was never reproduced on purpose either.

### Background scene save and the return-portal glow (2026-12-22)

- **Background save (Ctrl+S, `scene.save {background:true}`)**: `SaveActiveSceneInBackground` captures the world into an independent
  `ValueTree` on the message thread (0.3 s Debug), copies the `ProjectSession` (a value type) and hands both to a worker that
  encodes, writes the scene asset and commits the manifest (delta). On the message thread `FinishBackgroundSave` joins the worker and
  `ProjectSession::adoptCommitted` applies what the copy changed (descriptors by delta) and, when nothing else committed meanwhile,
  takes the new revision; otherwise the next commit merges as before. A request during a running save queues exactly one more.
  Every synchronous consumer (`scene.save` without `background`, scene open/create, game switch, run, export, project open,
  shutdown) calls `WaitForSaveIdle` first, so nothing reads a half-saved project. Debug: the background call returns in 0.05-0.5 s
  instead of about 2.6 s; revisions stay consistent over three queued saves with edits in between, and an edit persisted across a
  scene reopen. Not moved: scene **open** (decode and instantiate run on the message thread, 4.8 s Debug / 2 s Release); a worker
  could read and decode the scene XML but populating the world and GL assets is message-thread work and needs a staged open.
  Not run: the Release build of this change.
- **Return-portal glow**: the FX (motes, spark burst, point light) were already in the warehouse scene; what was wrong was the
  portal kit's `tint_parts`, which read the first 50 of the scene's 1,559 entities, so the way-back ring, veil and lettering stayed
  untinted grey. It pages now, the live warehouse scene was retinted from the reception portal and its veil set to the warm
  "return" colour (style in `portal_styles.json`). Verified in a desktop client
  (`baseline-views-debug/return_portal_desktop_client.png`): warm veil, drifting motes, glow on the floor. The pulsing is the
  client's existing veil breathing and the burst on crossing, unchanged; to adjust the look edit the `return` style in
  `game/assets/portals/portal_styles.json` and re-run `portal_kit.py`.


## Uniform edits compile nothing (test, 2026-12-23)

`MaterialUniformEditSmoke` (`tests/MaterialUniformEditSmoke.cpp`, target `CreationEngineMaterialUniformEditSmoke`) renders three compiled materials on a real GL context (a Vector Parameter, a Scalar Parameter, a Texture Sample), then applies 20 edits (five rounds of scalar value, vector value, texture swap and in-place texture pixel replacement) and checks that the picture responds each time while `ce::material::MaterialGraphCompilationCount()`, the shader composer's compiles, misses and binary writes, the program count, the program objects and every persistent `.glbin` entry (name and modification time) stay exactly as they were. A structural graph edit is the control: it compiles one graph and one program and adds one cache entry.
