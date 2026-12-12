# Particles and VFX

The Engine's particle system: emitters authored as scene components, simulated and drawn wherever the scene is drawn
(the editor viewport, every game client), and controlled from the editor, the Developer API, client FRust plugins and
the server.

## The emitter

A `ParticleEmitter` component (`Source/Scene/Components.h`) on any entity. **Create > Particle Emitter** in the Built-ins
panel, or `scene.entity.create {"kind": "particleEmitter"}`, makes one with a marker (editor-only, like a light's).
Emission runs along the entity's local +Y, so rotate the entity to aim it. Settings, all in the Properties panel and
`scene.entity.set {"components": {"ParticleEmitter": {...}}}`:

| Group | Fields |
|---|---|
| Timing | `playing`, `looping`, `duration` (seconds per loop), `prewarm` (a looping emitter starts with a full loop in the air) |
| Emission | `rate` (per second), `burst` (at the start of each loop), `maxParticles` (up to 10,000 per emitter), `seed` |
| Shape | `shape` Point / Sphere / Box / Cone, `radius`, `boxSize`, `coneAngleDegrees` |
| Motion | `lifetimeMin/Max`, `speedMin/Max`, `gravityScale` (× 9.81 m/s² down), `force` (constant acceleration, world: wind, buoyancy), `drag`, `spinMin/Max` (°/s) |
| Collision | `collide` (world-space particles bounce off the scene's collision geometry and a horizontal plane), `collisionHeight` (world Y of that plane), `bounce` |
| Look over life | `sizeStart/End`, `colorStart/End` (linear), `alphaStart/End`, `brightness` (above 1 glows through bloom) |
| Drawing | `renderMode` Billboard / Stretched / Horizontal / Mesh, `blend` Additive / Translucent, `stretch`, `texture` (an image asset, `asset:<id or version id>` as a material's Texture Sample takes it; empty is a soft round sprite; A Suite catalog id already begins with `asset:` (`asset:f4a7...`) and is its own reference: write `asset:f4a7...`, never `asset:asset:f4a7...` (refused since Step 9; Djehuti Texture still returns the doubled form, so drop its first `asset:`). Checked in a running client (2026-12-10) with an image rendered by Djehuti Texture into the game project.), `flipbookColumns/Rows` (the texture as frames over each particle's life), `mesh` (a render asset's id or version id, for Mesh mode) |
| Space | `worldSpace` (particles stay where they were emitted when the entity moves; off: they move with it) |

An emitter's mesh and texture are loaded with the scene's other assets. They are also loaded when an edit names a new
one, and they go into an exported package with the scenes that use them. A reference that doesn't resolve is reported in
the Engine log, and the emitter draws without it.

## Simulation and drawing

`ParticleSystem` (`Source/Render/Particles/`), on the render thread. It's presentation only: the server never simulates
particles, and each client simulates its own.

- Emitters are advanced once per frame, so both VR eyes draw the same particles. In the stopped editor they run
  continuously, so a change in the Properties panel shows at once (live preview).
- **Sprites** are instanced quads: camera-facing (rotated by spin), stretched along velocity, or lying flat (ripples,
  scorch). Additive or translucent. Translucent particles are sorted back to front within an emitter. Emitters are sorted
  between themselves, and drawn after the opaque and blended meshes. Depth is tested but not written. Fog applies. With
  post-processing they are linear HDR, so bright particles bloom.
- **Mesh particles** are drawn through the normal lit mesh pass, instanced, with the mesh asset's own material. They are
  lit, cast and receive shadows, and tumble about a random axis per particle. Colour-over-life does not apply to them;
  size-over-life does.
- **Collision** (`collide`, world-space particles): the scene's collision geometry, the same shapes the physics world
  uses. That means authored colliders (box, sphere and capsule, placed by their entity's position and rotation as physics
  places them; sensors are skipped) and generated static triangle colliders (terrain, generated meshes; each mesh gets a
  grid, so a particle tests only the triangles beside it). There is also a horizontal plane at `collisionHeight`. A particle
  is pushed back out of what it entered during its step, and its velocity is reflected: `bounce` keeps that share of the
  speed into the surface, and 80% of the speed along it is kept. A render model with no collider doesn't stop particles,
  just as it doesn't stop the player. `game.client.inspect` `particleColliders` counts the shapes in use.

## Control

One implementation (`scene::ControlParticles`, `Source/Scene/ParticleControl.*`) serves every route. Actions: `play`,
`stop`, `burst` (count now), `restart`, `spawn` (a one-shot copy of the emitter at a world position, for impacts; count
0 uses the emitter's burst), `rate` (set the rate).

- **Editor / Developer API:** `scene.particles {entity, action, count, position, value}` (editor, runtime stopped).
- **Client FRust plugins:** `engine_client_particles_play(entity, bool)`, `engine_client_particles_burst(entity, count)`,
  `engine_client_particles_restart(entity)`, `engine_client_particles_rate(entity, rate)`,
  `engine_client_particles_spawn(entity, x, y, z, count)`. Find the entity with `engine_entity_find_by_name`.
- **Server (gameplay plugins):** these take the emitter's name or instance id:
  - `engine_gameplay_vfx_play(emitter, bool)`
  - `engine_gameplay_vfx_rate(emitter, rate)`
  - `engine_gameplay_vfx_burst(emitter, count)`
  - `engine_gameplay_vfx_restart(emitter)`
  - `engine_gameplay_vfx_spawn(emitter, x, y, z, count)`

  They send the built-in event `engine.vfx` to every player present (the C-7 lane: reliable, ordered). Each client
  applies it to its own copy of the emitter. Client plugins do not see `engine.vfx`. `game.client.inspect`
  `presentation.events.vfx` counts them.

  **State reaches players who join later.** Play, stop and rate are state: they are also set on the server's own
  emitter. The replicated scene carries that emitter, so a player who joins, or reconnects, after a looping effect was
  started sees it running. Every replication keyframe re-applies the server's state. Bursts, restarts and spawns are
  moments, so they go only to the players present.
- Particles survive a game client's keyframe scene restore: emitters are keyed by instance id, and a restart is only a
  rise in the restart count.

`game.client.inspect` reports `particles` (live particles), `particleEmitters` and `particleColliders`.

## Not implemented yet

- Collision for local-space particles (`worldSpace` off): they only collide when world-space.
- Collision with dynamic generated convex colliders (authored colliders on moving bodies do collide).
- Soft particles (fading where a sprite meets geometry).
- Lit sprites (sprites are emissive).
- Curves beyond start-to-end interpolation (multi-key size, colour or speed curves).
- GPU simulation (CPU; 10,000 per emitter, 64 one-shot copies at once).
