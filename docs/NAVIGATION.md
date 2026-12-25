# Navigation

Each game world (the editor's play mode, a game client's local authority, the Player and the dedicated server) has one
navigation mesh, built with Recast and queried with Detour (`Source/Navigation/NavigationMesh.{h,cpp}`).

## What it is built from

The world's static collision: every entity with a Static rigid body and a collider that is not a sensor. Box, sphere and
capsule colliders are used as their shapes; generated triangle colliders (terrain chunks, generated geometry) are used as their
triangles. Dynamic and kinematic bodies, sensors and characters are not baked in.

The mesh is built for one agent size, by default radius 0.4 m, height 1.8 m, step 0.4 m and slope 45 degrees. The voxel size is
0.2 m, grown so the grid stays within 2048 by 2048 cells: one tile, so a very large world gets a coarser mesh.

It is built by `engine_nav_build`, or by the first path query when no mesh exists, and dropped when the level is released
(scene transition, stop). A game that changes its static collision calls `engine_nav_build` again.

## FRust (server side, plugins and Behavior Pods)

| Function | Signature | Purpose |
|---|---|---|
| `engine_nav_set_agent` | `(radius: f64, height: f64, max_climb: f64, max_slope_degrees: f64) -> bool` | Agent size for the next build. |
| `engine_nav_build` | `() -> bool` | Builds the mesh from the world's static collision now. False when nothing is walkable. |
| `engine_nav_ready` | `() -> bool` | A mesh exists. |
| `engine_nav_find_path` | `(sx, sy, sz, ex, ey, ez: f64) -> i64` | Finds a walkable path; returns its corner count (0: start not near the mesh). |
| `engine_nav_point` | `(index: i64, axis: i64) -> f64` | Corner `index` of the last path, axis 0, 1, 2 for X, Y, Z. Corner 0 is the start on the mesh. |
| `engine_nav_path_complete` | `() -> bool` | The last path reaches the asked-for end. False when the end was off the mesh or cut off; the path then ends at the nearest reachable point. |
| `engine_nav_path_length` | `() -> f64` | Length of the last path in metres. |
| `engine_nav_nearest` | `(x, y, z, reach: f64) -> bool` | The nearest point on the mesh within `reach` metres; read it with `engine_nav_point(0, axis)`. |

The last path belongs to the script callback that asked for it. A path has at most 256 corners and crosses at most 512
polygons. Game plugins declare these functions as capabilities like any other `engine_nav_` server function.

## Crowd steering

`engine_nav_crowd_config(max_agents, max_radius)` creates a Detour crowd on the current mesh (rebuilding the mesh drops it). `engine_nav_crowd_add(x,y,z,radius,speed)` returns an agent id (-1 when full), `engine_nav_crowd_target(id,x,y,z)` sends it to the nearest mesh point, `engine_nav_crowd_stop`, `engine_nav_crowd_remove`. Call `engine_nav_crowd_step(seconds)` once per tick; read `engine_nav_crowd_pos(id,axis)`, `engine_nav_crowd_vel(id,axis)`, `engine_nav_crowd_arrived(id)` and `engine_nav_crowd_active()`. Agents avoid each other and slide along the mesh; applying the positions to entities is the plugin's job. Test: `creation_engine_navigation_crowd` (24 agents, repeated waves, bounded memory).

## Streamed tiles (large worlds)

One mesh cannot cover a planet: the single tile is limited to 2048 by 2048 cells. Streamed mode cuts the world into square tiles
(default 32 m) and keeps only the tiles near where the game is working, at most a resident cap (default 64, up to 256), the least
recently used going first. Tiles are built from the static collision that can reach them (terrain chunks included) when asked.
Paths cross tile borders. Memory is bounded by the cap; a tile with nothing walkable is remembered (bounded) so it is not retried.

| Function | Signature | Purpose |
|---|---|---|
| `engine_nav_stream_config` | `(tile_size: f64, max_tiles: i64) -> bool` | Tile size 8..128 m, resident cap 1..256. Changing either drops the resident tiles. |
| `engine_nav_stream` | `(x, y, z, radius: f64, max_new: i64) -> i64` | Makes the tiles within `radius` of the point resident, nearest first, building at most `max_new` (0..64) this call. Returns the tiles built, -1 on failure. Switches the world to streamed mode (drops a mesh from `engine_nav_build`). Call it from a hook every second or so with the centre of the NPCs or players. |
| `engine_nav_invalidate` | `(x, y, z, radius: f64) -> i64` | Drops resident tiles within `radius` (collision changed: a dug tunnel, a placed wall); the next stream rebuilds them. Returns how many. |
| `engine_nav_tile_count` | `() -> i64` | Resident tiles. |

`engine_nav_find_path` and `engine_nav_nearest` work unchanged; a point on a tile that is not resident has no path, so stream before
asking. Diagnostics report `streamed`, `residentTiles`, `tileSize`, `maxTiles`.

## Diagnostics

`game.client.inspect` and `runtime.inspect` report `diagnostics.navigation`: ready, polygons, vertices, source entities and
triangles, grid, cell size, build time, data size, query count and the last build error.

## Not built yet

Off-mesh links (jumps, ladders), area costs, dynamic obstacles, a navigation view in the editor, and pathfinding on a game client.
