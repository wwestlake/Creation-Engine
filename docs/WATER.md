# Water

A **WaterBody** component makes one of two kinds of water:

- an `ocean`: a level surface at the entity's height, reaching everywhere and without a bottom;
- a `lake`: a box basin `size` across whose rim is at the entity. The water level comes from its `volume` in cubic metres and
  is capped at the rim.

## Server (`Source/Water/`, `Physics/PhysicsWorld`)

- Every dynamic body below a surface gets Jolt buoyancy and drag each step. The effect is scaled by `buoyancy` times its
  collider material's buoyancy: wood floats, stone and metal sink.
- `water::Ledger` keeps the water volume as a conserved quantity: transfers between bodies are recorded exchanges, and the
  total is checked.
- Tested by `CreationEnginePhysicsWorldSmoke`, covering the lake level, floating wood, sinking stone, the ledger, and the cap
  at the rim.

## Client

- The surface is drawn two-sided, with waves set by `waveHeight`, `waveLength` and `waveSpeed`, in the body's `colour` and
  `opacity`.
- The space below the surface is an environmental volume (docs/ENVIRONMENT_VOLUMES.md). It carries:
  - depth-dependent colour and light attenuation;
  - scattering, caustics and light shafts;
  - visibility falloff, seen from above and from below;
  - a muffled, reverberant sound for a listener under the surface.
- `preset` (`clear`, `muddy` or `deepOcean`) sets the look and sound as data. If it is empty, the medium fields are used.
