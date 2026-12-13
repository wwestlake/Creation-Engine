# Environmental volumes

A volume is a space filled with a medium that changes what the camera sees and what the listener hears inside it. Fog banks,
smoke, dust and sandstorms, magical air, and the water under a water body's surface all use the same system
(`Source/Environment/`). Water has no separate code path.

## Authoring

Add an **EnvironmentVolume** component to an entity:

- `global`. If set, the volume applies everywhere. If not, it is a `size` box centred on the entity. The box is axis-aligned
  and rotation is ignored.
- `priority`. Where volumes overlap, higher priorities apply over lower ones. Volumes of equal priority blend by weight.
- `blend`. Over this many metres inside the boundary, the volume fades in from 0 to full weight.
- `transition`. The number of seconds the look and sound take to ease in or out when the camera or listener crosses a hard edge.
- Medium fields:
  - `extinction` (per metre, per colour channel). Red higher than blue gives a blue-green distance.
  - `scatter`. The colour the medium glows when lit.
  - `anisotropy`. Above 0, the medium is brighter toward the sun.
  - `heightFalloff` and `heightOffset`. Ground fog that thins with height.
  - `noise`, `noiseScale` and `wind`. Drifting smoke and dust.
  - `ambient`. Glowing or magical air; it also lights surfaces inside.
  - `shafts`. Shadowed sun light scattered along the view.
- Audio fields:
  - `lowpass` (Hz).
  - `gain`.
  - `reverbWet` and `reverbRoom`. These replace an audio zone's reverb when they are wetter.

A **WaterBody** creates a water volume below its surface, with priority 1000 and a hard edge eased by its `transition`. Its
`preset` sets the look and sound as data. The presets are:

| preset | look |
|---|---|
| `clear` | Red absorbed first, blue-green carries far; strong shafts and caustics. |
| `muddy` | Brown, a few metres of visibility, faint shafts. |
| `deepOcean` | Dark blue; little light comes back up. |

If `preset` is empty, the fields `extinction`, `scatter`, `shafts`, `caustics` and `lowpass` are used instead. Under water,
the medium muffles everything the listener hears (a 900 Hz lowpass for the presets), lowers the gain, and adds reverb.

## Rendering (`Shaders/library/medium.glsl`)

Every lit surface, particle and the sky goes through `ApplyMedium`:

- **Atmosphere.** The blended medium of the volumes the camera is in is applied along the whole view ray. It uses the exact
  height-fog integral, plus a ray-march for noise and light shafts that samples the sun's shadow map.
- **Water.** Each water box nearest the camera (up to four) is applied along the part of the view ray inside it. The same
  geometry therefore covers looking into water from above, out of it from below, and crossing the surface. Light reaching a
  point under the surface is attenuated per channel by its depth, and it ripples with caustics. The surface is drawn
  two-sided, so it is seen from below.
- Point and spot lights are fogged with the surfaces they light. Translucent particles are seen through the medium.
  Additive particles are dimmed by it.

Quality is the presentation key `volumetric_quality`, with values 0 to 3, giving 0, 8, 16 or 32 march steps. Level 0 is
analytic only, with no shafts or noise.

## Run time

- `engine_client_volume_set(name, key, value)` creates or changes a volume by name. A name that matches an authored volume
  starts from that volume and replaces it while the runtime volume exists. Keys:
  - `global`, `minX`..`maxZ`, `priority`, `blend`;
  - `density` (all channels), `extinctionR/G/B`, `scatterR/G/B`, `anisotropy`;
  - `heightFalloff`, `heightBase`, `noise`, `noiseScale`, `windX/Y/Z`;
  - `ambient`, `shafts`, `caustics`;
  - `lowpass`, `gain`, `reverbWet`, `reverbRoom`.
- `engine_client_volume_remove(name)` removes a runtime volume.
- `engine_client_volume_inside(name)` returns 1 while the listener is in the named volume.

`game.client.inspect` reports the following:

- `volumes` gives the camera's state: the names it is inside, the enters and exits so far, `underwater`, and `quality`.
- `presentation.audio.volumes` gives the listener's state: the names it is inside, `underwater`, the enters and exits, the
  current `lowpass` and `gain`, and the number of runtime volumes.

The server ignores volumes; they are presentation only.
