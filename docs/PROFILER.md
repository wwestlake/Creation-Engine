# Profiler and graph trace

**View > Profiler**, or `editor.profile` (`open:true` also opens the window). In a game client, `game.client.inspect`
carries the same data (`renderProfile`, and `profile` / `trace` in its runtime diagnostics).

## Sections

A profiler keeps the last 120 units of work (a drawn frame, a simulation tick) in fixed memory, at most 96 named
sections each. For each section: average and worst time over the window, calls per unit, and its share of the unit.

**Drawn frame** (`render`):

| Section | What it covers |
|---|---|
| frame setup (VR, camera, gizmos) | Camera, XR frame, editor gizmo state. |
| scene preparation (snapshot, lights, particles, decals) | The frame snapshot, light gathering, particle and decal updates. |
| shadows | Sun cascades and spot-light shadow maps. |
| sky and meshes (animation, skinning, draws) | The sky, animation and skinning, every mesh draw. |
| post-processing | Bloom, tone mapping, the HDR resolve. |
| overlays, UI, capture and submit | Debug overlays, game UI, captures, buffer swap. |

**Simulation tick** (`tick`, while the game runs): simulation step, foundation gameplay, scripts before physics, physics,
physics interpolation, host after physics, scripts after physics, scene transition. Inside the two script phases, every
script module is also its own section: `FRust pod <id>` for a behaviour Pod, `FRust plugin <key>` for a game plugin,
charged with the time of each hook call it runs.

## Graph trace

Every call a script makes that changes the world or emits something (gameplay writes and publishes, entity create, move,
destroy and attach, physics forces, material and light changes, particles, decals, audio, animation, scene transitions,
spawns, players, joints, terrain edits, jobs) is recorded with:

* the tick, the module, the hook (`on_tick`, `on_begin_play`, ...), the entity it ran for and that entity's name;
* the function and its arguments;
* for a behaviour Pod authored as a graph, the node(s) that make this call: `exact` when only one node in the graph calls
  that function, otherwise every candidate.

The newest 512 are kept. `editor.profile {function, entity, traceLimit}` filters them. Reads (queries, getters) are not
recorded.
