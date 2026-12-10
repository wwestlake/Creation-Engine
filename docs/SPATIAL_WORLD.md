# Spatial worlds and generated geometry

ENG-008 adds residency to the authoritative world session. It shares the ENG-007 tick, player admission and native checkpoint transaction. The player-controlled runtime can enable streaming for an authored game without altering that project's scene assets.

## Addressing and residency

`engine::RegionGrid` uses three signed cell coordinates and a configurable edge length. Cell intervals are half-open and computed with floor division in double precision. The cell at `-1,0,0` spans x coordinates from minus one edge length up to zero. The ECS and Jolt continue to store positions in their existing precision. The grid uses a stable signed coordinate encoding. Querying neighbors uses a bounded radius and produces a reproducible order.

On the server, `SpatialWorld` treats an authored object hierarchy as a region unit. The topmost object's position sets the group's address. Nonspatial groups and authored player anchors are retained so admission and reconnect can find their proper slots. A moving entity retains its Instance ID and application state when its owning group changes regions. Each player's anchor drives a separate neighborhood. The union determines server residency and the individual neighborhood determines which spatial entities that client receives.

The initial authored scene is parsed into a directory and cell records. The steady-state registry holds resident cells and pinned groups. The first durable checkpoint records any imported cell descriptions. Later restorations use the committed directory and prepare cold cells on request, with up to two background reads. Only the owner thread appends entities, dispatches FRust lifecycle hooks, and evicts region objects. Local startup can complete its initial cold reads before accepting its first local request.

Eviction saves current entity state to the session's cold cache, including dynamic body velocities and generated descriptors. Ordinary physics, renderer and behavior cleanup runs when the live representation is removed. A periodic, scene-transition or graceful-close checkpoint commits the directory, changed region records, world head, players and application state together. SQLite and RocksDB retain the last successful transaction across termination. Old single-scene worlds can enter spatial mode on a successful checkpoint. A world with a committed spatial directory requires the same configured cell size on reopen. Stream radius and neighborhood shape can change.

The Engine keeps its existing scene record collection. Region addresses are encoded as namespaced native record IDs within it. Transient Jolt handles and OpenGL buffers are recreated from durable descriptors.

## Enabling a streamed world

Add `--region-size METERS --stream-radius CELLS` to the normal [authoritative server launch](AUTHORITATIVE_GAMEPLAY.md). The same settings are available to normal local Run Client sessions as `DJEHUTI_LOCAL_REGION_SIZE` and `DJEHUTI_LOCAL_STREAM_RADIUS`. Region size can be 1 to 65,536 meters. The radius is 0 to 3 cells along each axis and defaults to 1. A radius of 0 uses the anchor's current cell. Set the neighborhood with `--stream-shape cube|face-distance` or `DJEHUTI_LOCAL_STREAM_SHAPE`. The default cube includes cells within the radius along each axis. The face-distance policy counts the number of cell faces crossed, so a radius of 1 includes the current cell and its six face neighbors.

Author straightforward possession slots. Place scene assets in world space or group nearby descendants beneath a common parent. A group spanning distant cells remains resident with its owner. An individual object with a large bounding box also stays owned by the cell containing its transform. This layout does not perform geometry clipping or origin rebasing.

## Creating and removing runtime objects

Native callers can submit validated geometry through the session's spatial service. FRust hosts receive scoped callbacks when the session enables streaming.

| Function | Purpose |
| --- | --- |
| `engine_spatial_address(x, y, z) -> String` | Return a canonical region address |
| `engine_spatial_entity_region(id) -> String` | Inspect a resident entity's membership |
| `engine_runtime_entity_create(name, x, y, z, behavior) -> String` | Create an entity and return its stable ID |
| `engine_runtime_entity_move(id, x, y, z) -> bool` | Move a runtime entity and its body |
| `engine_runtime_entity_destroy(id) -> bool` | Queue destruction at the authority boundary |
| `engine_geometry_begin(id, kind, material) -> bool` | Begin a surface or collision descriptor |
| `engine_geometry_vertex(x, y, z, nx, ny, nz, u, v) -> bool` | Add a vertex |
| `engine_geometry_index(index) -> bool` | Add a zero-based triangle index |
| `engine_geometry_finish(commit) -> bool` | Validate and atomically replace the selected descriptor |
| `engine_geometry_remove(id, collision) -> bool` | Remove one kind of descriptor |
| `engine_geometry_submit_blended(id, kind, material, vertices, indices, blends) -> bool` | As `engine_geometry_submit`, plus `blends`: a `Vector<f32>` of 8 floats per vertex (four layer ids, then four weights summing to 1; ids 0..7). See `docs/MATERIAL_LAYERS.md` |
| `engine_geometry_submit_colored(id, kind, material, vertices, indices, colors) -> bool` | As `engine_geometry_submit`, plus `colors`: a `Vector<f32>` of 4 floats per vertex, linear RGBA from 0 to 1. The colour multiplies the material's base colour (and, once the transparency pass exists, its opacity). Stored with the geometry only when some vertex is not white. |
| `engine_geometry_submit(id, kind, material, vertices, indices) -> bool` | Replace a whole surface or collision mesh in one call. `vertices` is a `Vector<f32>` of interleaved position (3), normal (3) and UV (2); `indices` is a `Vector<i64>` of triangle indices |
| `engine_field_mesh(id, material, field, materials, cx, cy, cz, spacing, ox, oy, oz, seams) -> bool` | Mesh a sampled scalar field on a worker and install its surface and collision; see [Scalar-field terrain](SCALAR_FIELD_TERRAIN.md) |

Coordinates and vertex arguments use `f64` at the FRust boundary. Index and kind arguments use `i64`. Empty strings and false returns indicate failure. A behavior name is optional. A named behavior must already be loaded in the active runtime. Geometry drafts belong to the currently executing callback and are discarded if it returns without finishing. An authoritative game may expose creation or destruction in its own gameplay request handlers. The server enforces admission, request permission, target relevance, distance and request limits before it calls these handlers.

The bulk call reads FRust's own `Vector<T>` (a pointer to `{ data, length, capacity }`) directly. The host checks the header, copies the data during the call, validates every vertex and index, and never keeps a pointer into FRust memory. `Array<T, N>` is a bare pointer, so a host function taking one also takes the element count; see `Source/Frust/HostBuffers.h`. A failed submission leaves the installed descriptor in place.

Kind 0 creates an unskinned render surface with positions, normals, UVs, triangle indices and an optional material name. The engine computes its bounds. The existing viewport uploads the immutable descriptor on its OpenGL thread and releases the buffer when no current snapshot uses it. Kind 1 cooks a static Jolt triangle mesh. Kind 2 cooks a dynamic Jolt convex hull. Both use the same headless physics service. Static collision and visual triangle data can be authored independently. Invalid geometry leaves the installed descriptor and body in place. [Jolt triangle meshes](https://github.com/jrouwe/JoltPhysics/blob/master/Jolt/Physics/Collision/Shape/MeshShape.h) and [Jolt convex hulls](https://github.com/jrouwe/JoltPhysics/blob/master/Jolt/Physics/Collision/Shape/ConvexHullShape.h)

## Replication and inspection

Streamed sessions require clients that support ENG-008 framing. Conventional sessions keep their existing framing. Reliable spatial synchronization sends an ordered begin message, bounded cell pieces and an end message. The client assembles a coherent interest view at completion. Absolute pose differences continue on the unreliable lane. Missing or delayed pieces can be recovered by resynchronization. The original 64 KiB per-packet bound still applies. Relevance and framing cap each recipient's active view and assembly separately from overall world size. Render surface descriptors are included in the region pieces. Authoritative collision data and private behavior state stay on the server.

On Windows, the shared ENet listener disables Winsock's UDP port-unreachable reset reporting on its socket. ENet applies its normal per-peer timeouts when a client exits abruptly. [Winsock UDP reset control](https://learn.microsoft.com/en-us/windows/win32/winsock/winsock-ioctls)

Existing authenticated loopback diagnostics expose `runtime.inspect.diagnostics.gameplay.spatial`. This includes the region directory size, resident cells, pending preparation, entity membership, resource counts, creation and eviction counters, and accumulated timings. Existing portable queries still inspect the native session. A desktop remote client can write a local snapshot diagnostic with `--client-output FILE`. Its `generatedMeshes` field is the live OpenGL cache count.

## Bounds and verification

The first implementation bounds the directory to 3,582 cells, each cell to 1,024 entities, the resident registry to 4,096 entities and each synchronized view to 512 entities. A spatial synchronization assembly is capped at 4 MiB in bounded fragments. A single geometry accepts up to 65,536 vertices and 196,608 indices. Dynamic convex cooking uses at most 256 distinct referenced points. The directory limit reserves room for world, scene, player and application rows in a single native transaction. Region documents and transactions also have independent byte limits. A large initial authored document is parsed once during migration. A dirty region remains in memory after eviction until its state is committed. The first implementation sends each interest view as a complete bounded baseline when structural state changes. Pose updates continue between baselines.

The verification fixture uses independently launched clients, a 4 m grid, authored cells outside the resident set, runtime geometry larger than 64 KiB, and memory, SQLite and RocksDB. The desktop test checks that the normal viewport uploads and drops the streamed OpenGL mesh. The native physics regression checks generated convex shape creation, rejection of malformed replacement and cleanup. The spatial fixture checks a generated triangle platform against a falling dynamic body.


## Measured fixture results

Windows 10 Pro 22H2, Intel Core i5-6500 (4 cores at 3.20 GHz), 16 GiB RAM and Radeon RX 480. This run used Windows Debug binaries, a dedicated server and two independently launched console clients on loopback. The scene had 59 authored entities, 52 authored regions and an interest radius of zero with 4 m cells. CTest ran the streamed-world fixture serially after both builds finished.

| Provider | Loads / unloads | Mean load (ms) | Mean unload per cell (ms) | Mean entity create (us) | Mean geometry operation (us) | Mean server tick (ms) | Median traversal and sync (ms) | Server working set before / after (MiB) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Memory | 14 / 13 | 33.6 | 4.2 | 61 | 320 | 3.0 | 1375 | 62.1 / 68.2 |
| SQLite | 14 / 13 | 49.4 | 5.3 | 69 | 285 | 8.8 | 1500 | 63.3 / 69.2 |
| RocksDB | 14 / 13 | 43.9 | 4.6 | 57 | 271 | 7.3 | 1406 | 67.9 / 74.8 |

Load timing includes scheduled preparation through owner-thread ECS insertion. Unload time is amortized across the cells discarded in a batch. Geometry timing pools successful render and collision operations, including descriptor validation and Jolt cooking where applicable. It excludes FRust vertex construction. Traversal and sync timing starts at the input write and ends at the first complete destination view, so it includes movement to the boundary. Working set was sampled around three create, destroy, load and evict cycles. The process held no remaining runtime surfaces or colliders after those cycles. These measurements cover the fixture and do not establish a memory ceiling or long-duration leak bound.

A separate boundary run committed a 3,582-cell authored directory and rejected a 3,583-cell scene before committing it.
