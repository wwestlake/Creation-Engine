# Order 003 completion report

Order 003 built the shared runtime and editor infrastructure for large, volumetric, authorable and modifiable worlds. Thirteen steps, all merged. This report states what exists, where it was verified, and what is not true yet. Measurements are Windows 10, Intel Core i5-6500, 16 GiB, Radeon RX 480, **Debug** builds throughout (the project default); nothing here was measured in Release.

## 1. Implemented and verified capabilities

| # | Capability | Verified by | Document |
|---|---|---|---|
| 1 | Bulk geometry submission | spatial streaming fixture, `engine_geometry_submit` | `SPATIAL_WORLD.md` |
| 2 | Per-vertex material attributes, blending, triplanar mapping | `LayeredMaterialRenderSmoke` (GL), exported material in the Player | `MATERIAL_LAYERS.md` |
| 3 | Scalar-field meshing (Surface Nets, 4-material blend) | `scalar_field_mesher_smoke` | `SCALAR_FIELD_TERRAIN.md` |
| 4 | Background job scheduling | `JobSchedulerSmoke`, jobs in every terrain path | `RUNTIME_JOBS.md` |
| 5 | Large generated terrain collision | `terrain_collision_smoke`; a Jolt capsule walks the baked terrain on the Server | `SCALAR_FIELD_TERRAIN.md` |
| 6 | Keyed persistence and synchronization (typed arrays) | `authoritative_gameplay`; the terrain edit log | `AUTHORITATIVE_GAMEPLAY.md` |
| 7 | Server-authoritative modification (typed requests, edit, re-mesh, collision, replication, persistence) | `spatial_streaming` terrain edit; the demonstration's dig and raise | `AUTHORITATIVE_GAMEPLAY.md` |
| 8 | FRust deterministic numerics | `deterministic_math_smoke` | `DETERMINISTIC_NUMERICS.md` |
| 9 | Large-world spatial architecture (zones, bodies, gravity, frames) | `zone_manager_smoke` (a 3.6 km walk at 4e9 m), session suites | `ORDER_003_STATUS.md` |
| 10 | Instancing and terrain level of detail with seam flanges | `instancing_smoke`, `instanced_render_smoke`, `terrain_lod_smoke` | `INSTANCING_AND_LOD.md` |
| 11 | Material graph persistence as VFS assets, one loader for Editor, Player, Server | `material_assets_smoke`, `material_assets_project`, standalone distribution | `MATERIAL_GRAPH_ASSETS.md` |
| 12 | Editor terrain debugger and authoring | `terrain_volume_smoke`, `terrain_editor_desktop` (30 checks, 10 captures in the running editor) | `TERRAIN_AUTHORING.md` |
| 13 | Integrated demonstration: authored terrain baked into a scene, loaded by Player, Server and VR, edited authoritatively by a running FRust script | `terrain_demo` (below) | `TERRAIN_RUNTIME.md` |

### Step 13 evidence (`tests/TerrainDemo.py`, one run, all assertions passed)

1. **Authoring in the running editor** (10 checks): a 128 m geological terrain generated from the Terrain panel; a hill, a valley and a flattened spawn pad sculpted through the viewport's pointer path; sand painted into the valley (vertices carry layer 2). Ground heights: pad 12.5 m, hill 22.2 m, valley 5.2 m. The terrain packs into an asset (111 KB) and unpacks to the same volume.
2. **Baking**: 16 chunk entities, 10,674 surface and 10,674 collision triangles, 171 ms; the scene fragment is 1.4 MB and loads back with every surface and collider. The baked surfaces and colliders equal an independent meshing of the volume.
3. **Export**: the game (terrain asset, baked scene, a five-texture triplanar material graph asset, the Pod) exports as a Server and a Player distribution in 112 s.
4. **Server, character traversal and collision**: a Jolt capsule walked 87.8 m over the baked terrain (1,661 ticks) across 6.6 m of elevation; every tick the Pod compared the capsule with the volume's own height and it stayed within -0.09 to +0.27 m of the ground.
5. **Authoritative modification and rebuild**: a client request (four typed arguments) was handled by the running Pod, which found the ground itself with `engine_terrain_raycast` (12.547 m against the 12.55 m the client saw), dug with `engine_terrain_edit`, and the server rebuilt 16 chunk meshes and their collision on workers: the ground at the character fell from 12.55 m to 10.78 m, the capsule fell onto the rebuilt collision and rested on it, 5 chunk meshes changed on the client. A raise built a mound (12.57 m to 14.84 m by the next ray). Five invalid requests (radius, mode, argument count and kinds, off-terrain position) were refused and counted, changed nothing and rebuilt nothing; a malformed list was refused by the engine before the Pod ran. Server jobs: 57 delivered, 0 failed.
6. **Persistence**: after a graceful restart all 16 chunk meshes came back from the checkpoint with the edits in them, and the volume replayed its log (an edit at the second dig site saw the lowered ground).
7. **FRust**: the Pod used `engine_terrain_load`, `engine_terrain_raycast`, `engine_terrain_edit` and `engine_terrain_height` while running on the Server.
8. **Player**: the standalone Player ran the game locally (16 generated meshes, the material and its textures loaded from the package, 26 s to a running world), joined the Server as a desktop client (16 meshes, materials installed), and joined it as a simulated-headset VR client (1,024 VR frames, 16 meshes, walked 6.4 m with the thumbstick). Each wrote a capture.

Regression run after the final change (16 suites, all passed): terrain volume, mesher, LOD, collision, zone manager, runtime parity headless and desktop, authoritative gameplay, spatial streaming (257 s), gameplay desktop clients, game UI desktop, VR gameplay desktop, standalone distribution, terrain editor desktop, material assets project, streamed geometry desktop.

## 2. Editor, Player, Server and VR support

| | Editor | Player (standalone) | Server (dedicated) | VR |
|---|---|---|---|---|
| Author terrain (generate, sculpt, paint, debug views) | yes | - | - | - |
| Bake into a scene; scene viewport | yes (baked scene viewed and round-tripped) | - | - | - |
| Load the baked scene, render with the textured material | yes, with the default material in the fixture editor | yes (local and joined) | loads and collides | simulated headset renders it |
| Character traversal and collision | not run in the editor | local authority shares the Server's code; not walked by a script | yes, verified | simulated headset walks it through the Server |
| FRust terrain functions | tool volume (checked by compilation and the shared edit path) | bound in local authority, not exercised | yes, verified by a running Pod | via the Server |
| Authoritative modification, rebuild, persistence | brush path | - | yes, verified | - |

The Player's local mode and Run Client in the editor use the same `WorldSession` as the Server, which is why they were not separately walked and edited; the standalone Player was verified rendering and joining. VR was verified with the simulated headset only; no physical headset ran.

## 3. Remaining limitations and known defects

**Known issues carried forward by order (not blocking):**
- `creation_suite_asset_system_smoke` fails at its "real project folder on disk" assertion (before this order).
- `creation_engine_spatial_streaming` failed once in a full batch with a timing error and passes alone; it passed in the final regression run.
- LOD flanges are not a watertight join: where a strong edit crosses a level boundary a flange can show as a stepped band (visible in the editor's geological-materials capture).

**Found in this step:**
- **Replication limit.** A whole-view synchronization is capped at 4 MiB and baked geometry travels as document text (about 70 KB per 16-cell chunk). A terrain of 128 chunks at 1 m cells (5.7 MB) cannot be sent to one client, and the Debug client stalled long enough while assembling a large view that the server dropped it. The demonstration is 16 chunks at 2 m (1.4 MB). Larger worlds need smaller per-view interest or a compact chunk replication format; that is engine work, not done.
- **Region churn.** At 32 m regions the server loaded and unloaded regions continuously and one tick took up to 2 s (Debug).
- **Bake is not in the Terrain panel.** It is driven by `--build-terrain-demo`; a Bake button and saving the baked scene through the editor's scene save are not built. Baked chunks are one level of detail.
- **Authoritative terrain is one volume per world**, loaded by name; chunks are marked runtime-managed so they can be replaced.
- **Edits near unloaded regions** are rebuilt when their region loads (implemented, not exercised by a test).
- **Requests are honoured only within 8 m** of their target entity (the session's request distance); the demonstration targets a director on the spawn pad.
- **Ground that rises under a standing character** leaves the capsule embedded.
- **The VR capture is not a useful picture** (the simulated headset's frame shows controller rays on a dark scene); the VR claim rests on frames, meshes and the measured walk, not the image.
- **No shadows, sky or atmosphere** rendering; lighting is directional and point lights with tonemapping. Characters in the dedicated server's scene are capsules with no visible mesh.
- **One fix to older work:** a terrain asset saved by the panel was written zlib-compressed and read as gzip, so a saved terrain could not load; both now use zlib. A terrain saved by an earlier build through the panel would not have loaded back.
- Carried forward from earlier steps: extreme-coordinate (4e9 m) end-to-end verification of the full server and clients, evicted-region simulation, persistent objects at scale, planetary hydrology (a recorded candidate, not authorized), instancing groups exact mesh/material/tint matches only, material blends limited to 8 layers and 4 per vertex.

## 4. Performance observations (Debug build)

- Chunk meshing and cooking on workers: mean 10.8 ms, maximum 13.6 ms per 16-cell chunk (57 rebuild jobs on the Server). A dig touching 16 chunks completed within the test's polling interval.
- Baking all 16 chunks: 171 ms. Terrain asset 111 KB packed; baked scene 1.4 MB.
- Server working set 98 MiB with the terrain; local Player 337 MiB; Player start to a running world 26 s (Debug).
- With 1 m cells (128 chunks) the scene was 5.7 MB, a Debug client could not assemble a view of that size without losing its connection, and a Server tick reached 2 s under region churn. These are Debug figures and were not reproduced in Release; the synchronization cap is a design limit either way.
- Earlier measurements: instancing, LOD and editor viewport figures are in `INSTANCING_AND_LOD.md` and `TERRAIN_AUTHORING.md`.

## 5. Readiness for actual game-world development

**Ready:** authoring a terrain with the Terrain tool, baking it, shipping it in a package, walking characters over it with real collision, and changing it from server-side scripts with persistence and replication are demonstrated end to end, through the editor, the exported Server and the exported Player.

**Not ready, in order of what blocks a real game first:**
1. **World size.** Replicated terrain is limited by the 4 MiB view cap and the text format. Anything much larger than the 128 m demonstration needs the interest tuned (region size, radius) or the chunk replication format replaced. Decide this before designing levels.
2. **Release-build behaviour is unmeasured**; every number above is Debug.
3. **Editor flow:** Bake button and scene save from the Terrain panel; the project material in the editor's baked-scene view; a Play in the editor that walks a baked terrain.
4. **Rendering:** shadows, sky and atmosphere before the world reads as outdoors.
5. **Simulation of regions nobody is in** (water, growth, anything that must advance unattended) does not exist yet; it is a recorded candidate, as is hydrology.
6. A physical VR headset has not run this.
