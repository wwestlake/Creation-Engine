# Rendering: transparency, lights and shadows

How the Engine draws surfaces that are not simply opaque, and how scenes are lit. The renderer is forward PBR
(`programs/pbr_lit.*` for fixed materials, `programs/material_host.*` for compiled material graphs); both follow every
rule here.

## Transparency

Every material has a **blend mode** (`ce::BlendMode`, `Source/Render/Scene/Material.h`):

| Mode | Meaning | Typical use |
|---|---|---|
| Opaque | Covers what is behind it. | Walls, props |
| Masked | Covers what is behind it where alpha is at least the cutoff, leaves a hole elsewhere. Drawn with the opaque surfaces. | Foliage, fences, cut-outs |
| Translucent | Mixes with what is behind it by alpha. | Glass, water, smoke |
| Additive | Adds its colour to what is behind it. | Fire, glows, sparks |

Alpha is `opacity × vertex alpha (COLOR_0) × albedo texture alpha`. For masked materials the slider edits the cutoff
(default 0.5); for translucent and additive it edits the opacity.

Drawing order: opaque and masked surfaces first, with depth writes. Then translucent and additive surfaces, farthest
first by object origin, depth-tested against the opaque surfaces but not writing depth, so nearer glass never hides
farther glass. Blended objects are never instanced, so each one sorts on its own. Objects that intersect each other, or
one large object containing many transparent parts, can still sort wrongly: sorting is per object, not per triangle.

Where the mode comes from:

- **glTF import:** `alphaMode` OPAQUE / MASK / BLEND, `alphaCutoff`, and the alpha of `baseColorFactor` (opacity).
- **Editor:** the Material panel's Blend list and Opacity / cutoff slider. Saved with the scene (`Material` node:
  `blendMode`, `opacity`, `alphaCutoff`).
- **Material graphs:** use the material's settings. A graph Opacity output is not implemented yet. It needs the shared
  MaterialSystem output node.

**Per-instance fade:** `engine::Tint::opacity` (saved as `Tint.opacity`) multiplies the material's opacity. Below 1, the
object is drawn in the blended pass, so any object can fade without its own translucent material. From FRust (client side):
`engine_set_material_opacity(entity: i64, opacity: f64) -> i64`.

## Lights

The sun is the directional light (the environment drives it when it is enabled). Every other light is a **local light**:
a point or a spot.

**Scene light entities** carry the `Light` component (`scene::LightSource`, `Source/Scene/Components.h`):

| Field | Meaning |
|---|---|
| kind | 0 point (shines every way), 1 spot (shines along the entity's forward axis, -Z of its world transform, in a cone) |
| r, g, b | Linear colour |
| intensity | Same units as the editor's preview point lights |
| range | Metres. Light fades smoothly to exactly nothing at this distance, so a light's reach is bounded. 0: plain inverse-square, unbounded. |
| innerConeDegrees, outerConeDegrees | Spot only: full brightness inside the inner half-angle, nothing outside the outer one |
| enabled | Off when false |
| castsShadows | Spot lights: casts shadows (see Shadows below) |

Create them from the Scene built-ins panel (**Point Light**, **Spot Light**; a new spot points straight down; rotate the
entity to aim it), through the Developer API (`scene.entity.create` with kind `pointLight` / `spotLight`, then
`scene.entity.set` with `components: {"Light": {...}}`), or by adding a `Light` component to any entity, such as a lamp
model. The built-ins' small marker is editor-only, but like a spawner the light itself works in play. A hidden entity's
light is off.

**Per frame**, the editor's preview point lights and the scene's light entities are ranked by how much light each can
bring near the camera (intensity over squared distance, nothing once more than twice its range away), and the best 16
(`kMaxLocalLights`, `CE_MAX_LOCAL_LIGHTS`) are drawn. `game.client.inspect` reports `lights` (used last frame),
`sceneLights` (light entities in the scene) and `blendedDraws`.

**From FRust** (client presentation, `engine_client_` side rules apply):

- `engine_client_light_set(entity: i64, enabled: bool, intensity: f64) -> i64`
- `engine_client_light_color(entity: i64, r: f64, g: f64, b: f64) -> i64`

Each returns 0 when the entity has no `Light` component.

## Shadows

`ShadowRenderer` (`Source/Render/ShadowRenderer.*`, shaders `programs/shadow_depth.*`, `library/shadows.glsl`).

- **Sun:** three cascaded shadow maps (2048² each by default) covering the view out to the shadow distance (60 m by
  default). The slices are spaced between even and logarithmic, so near shadows stay sharp. Each cascade is the bounding
  sphere of its slice, snapped to whole texels so shadows do not crawl as the camera moves. Shadows fade out over the last
  tenth of the distance. Casters up to 100 m beyond a slice towards the sun still shadow it. The sun casts shadows only
  while it is above the horizon. An enclosed room is dark to the sun: light it with scene lights.
- **Spot lights:** a spot with `castsShadows` gets a perspective shadow map (1024²). Up to four per frame, the
  best-ranked shadow-casting spots first; any others light without shadows. Point-light (cube map) shadows are not
  implemented yet.
- **Casters:** every opaque and masked object, generated terrain included. Masked objects cut the same holes in their
  shadows as in their surfaces (vertex alpha and albedo-texture alpha). Translucent and additive objects cast no shadow.
  Casters are drawn without face culling, so a one-sided pane casts from either side. Skinned meshes cast in their
  current pose. Material-graph world-position offsets are not applied to shadows.
- **Filtering:** 3×3 percentage-closer filtering on hardware depth comparison, with a polygon offset and a normal offset
  against acne.

Settings:

- **Editor:** `scene.presentation.set` `shadows`: `{enabled, sunDistance, sunResolution, spotResolution}`.
- **Game client plugins:** `engine_client_env_set("shadows", 0 or 1)` and `engine_client_env_set("shadow_distance", metres)`.

`game.client.inspect` reports `sunShadows`, `spotShadows`, `shadowCasterDraws` and `shadowMs` (CPU time of the depth
passes).

## Post-processing

`PostProcessor` (`Source/Render/PostProcessor.*`, shaders `programs/post*.{vert,frag}`). On by default, in the editor
viewport, the game client and both VR eyes.

Each view is drawn into a floating-point (RGBA16F) target in linear scene colour, then finished into its framebuffer
before the overlays (editor helpers, game UI, VR wands), which still depth-test against the scene:

1. **Ambient occlusion:** screen-space, from the depth buffer alone (12 hemisphere samples around a normal rebuilt from
   depth, 4×4 depth-aware blur). Perspective views only. It darkens all light, not just ambient light, since there is no
   separate ambient buffer in the forward renderer.
2. **Bloom:** soft-knee threshold with firefly suppression, then up to six half-size levels (13-tap downsample) summed
   back with a tent filter.
3. **Exposure** (stops) and **tint** (white balance / colour filter), in linear colour.
4. **Tone map:** Reinhard (default, the look the Engine had before post-processing) or ACES (fitted curve).
5. **Gamma**, then **contrast**, **saturation** and **vignette**.
6. **FXAA** anti-aliasing on the tone-mapped picture.

Lit shaders end with `FinishLitColour` (`library/environment.glsl`): with post-processing they output linear colour and
fog towards the display fog colour converted to scene colour; without it they tone map and gamma-encode themselves as
before. With the default settings (Reinhard, exposure 0, contrast and saturation 1), a scene looks as it did before,
plus bloom, ambient occlusion, a light vignette and anti-aliasing.

Settings (not saved with the scene; a game sets them from its client plugins):

- **Editor:** `scene.presentation.set` `post`: `{enabled, exposure, tonemapper ("reinhard"|"aces"), bloomIntensity,
  bloomThreshold, contrast, saturation, tint [r,g,b], vignette, fxaa, ambientOcclusion, aoRadius, aoIntensity}`.
- **Game client plugins:** `engine_client_env_set` keys `post`, `exposure`, `tonemapper` (0 Reinhard, 1 ACES), `bloom`,
  `bloom_threshold`, `contrast`, `saturation`, `tint_r`, `tint_g`, `tint_b`, `vignette`, `fxaa`, `ao`, `ao_radius`,
  `ao_intensity`.

`game.client.inspect` reports `post`, `postMs` (CPU time of the passes), `postAmbientOcclusion` and `postBloomLevels`.

Not implemented yet: automatic exposure (eye adaptation), depth of field, motion blur, colour lookup tables.

## Particles

Particle emitters, their drawing, collision and control are described in [PARTICLES.md](PARTICLES.md).

## Decals

Projected decals (stains, scorch marks, signs, markings) and how they are drawn are described in [DECALS.md](DECALS.md).
