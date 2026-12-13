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

## Diagnostics

`game.client.inspect` and `runtime.inspect` report `diagnostics.navigation`: ready, polygons, vertices, source entities and
triangles, grid, cell size, build time, data size, query count and the last build error.

## Not built yet

Off-mesh links (jumps, ladders), area costs, tiled and streamed meshes for large worlds, dynamic obstacles, crowd steering
(DetourCrowd is installed), a navigation view in the editor, and pathfinding on a game client.
