# Decals

A decal puts an image on whatever surfaces lie inside a box: stains, scorch marks, blood, footprints, signs, road
markings, glowing runes. It is the `Decal` component, created from the Built-ins panel (**Decal**) or with
`scene.entity.create` kind `decal`. Decals draw live in the editor viewport while you edit them, and in every game client.

## The decal

The entity's transform places the box; `size` (metres) gives its extent on the entity's axes: X wide, Z long, Y deep.
The image is projected along the entity's **-Y**, so the entity's +Y is the outward normal of the surface it marks: a
new decal lies flat on a floor, and turning it 90 degrees about X puts it on a wall facing +Z. The entity's scale
multiplies the box.

| Field | Meaning |
| --- | --- |
| `texture` | Image asset (`asset:<id>` or a version id). Empty draws the colour: a square, or a soft disc with `round`. A Suite catalog id already begins with `asset:` (`asset:f4a7...`) and is its own reference: write `asset:f4a7...`, never `asset:asset:f4a7...` (refused since Step 9; Djehuti Texture still returns the doubled form, so drop its first `asset:`). Checked in a running client (2026-12-10) with an image rendered by Djehuti Texture into the game project. |
| `size` | Box size in metres (X, Y depth, Z). |
| `color` | Linear colour; multiplies the texture. |
| `opacity` | 0 to 1. |
| `blend` | `Lit`: lit like a material (sun, lights, shadows, ambient, fog), on top of the surface. `Multiply`: darkens the surface under it by the colour (dirt, scorch, damage), keeping that surface's own lighting. `Additive`: adds light (glows, markings); `brightness` above 1 blooms. |
| `roughness` | Lit decals. |
| `brightness` | Additive decals. |
| `angleFadeDegrees` | Surfaces turned further than this from the decal's +Y are left alone, with a soft edge, so a floor decal does not smear down a wall beside it, and a wall decal stays off the floor inside its box. |
| `edgeFade` | Share of the depth, at each end of the box, over which the decal fades out. |
| `round` | Without a texture: a soft disc. |
| `flipbookColumns`, `flipbookRows`, `frame` | The texture as a sheet of frames; `frame` picks one (cracks that grow, a sign that changes). |
| `sortOrder` | Overlapping decals draw low to high; equal ones far to near. |
| `lifetime` | Seconds an impact mark made from this decal lasts (fading over its last second); 0 keeps it until the mark limit replaces it. The authored decal itself is not affected. |

## Drawing

Decals are drawn after the opaque surfaces and mesh particles, before anything blended, into the post-processing target.
The scene's depth so far is copied (`PostProcessor::CopyDepth`) and each decal's box is rasterised: back faces, without a
depth test, so the decal still draws when the camera is inside its box. For each pixel the world position is rebuilt
from the depth, taken into the box's space, and the pixel is skipped unless it is inside the box. The surface normal
comes from the depth itself, so the decal follows any surface: floors, walls, steps, props. Lit decals share the mesh
pass's lighting uniforms (sun, local lights, shadow maps, ambient, fog). Decals never write depth, so particles and
transparent surfaces drawn after them sort with the real geometry.

Decals need the scene depth, which only the post-processing target keeps. With post-processing off, a frame that has
decals still goes through the post stack with neutral settings (Reinhard, no bloom, AO, grading, vignette or FXAA), so
the picture is the same as without it.

The game client's `game.client.inspect` and the remote client's diagnostics report `decals`, the number drawn last frame.

## Control

Decals are scene state: authored in the editor, saved with the scene, sent to remote clients with the replicated scene
(so a late joiner sees every decal), and exported with their texture assets. Client plugins can change them for that
client:

| Function | Effect |
| --- | --- |
| `engine_client_decal_opacity(entity, opacity)` | Opacity 0..1 (fade a mark in or out). Returns 1 when the entity has a decal. |
| `engine_client_decal_frame(entity, frame)` | Flipbook frame. Returns 1 when the entity has a decal. |

## Impact marks (runtime decals placed by the server)

A mark is a copy of an authored decal (its template) placed at a world point with its +Y along a surface normal, turned
about that normal by an angle taken from the mark's id so repeated marks do not line up. The server places them for
impacts (an `ImpactResponse` with a `decal`, see IMPACT_FEEDBACK.md) and for game code:

| Function (server) | Effect |
| --- | --- |
| `engine_gameplay_decal_spawn(decal, x, y, z, nx, ny, nz, size)` | Places a mark of the decal named `decal` (name or instance id) at the point, facing the normal, its size times `size`. Returns the mark id, or 0. |
| `engine_gameplay_decal_clear()` | Removes every mark. |

The server keeps the live marks (at most 128; the oldest goes first, and expired ones are dropped) and sends each to
every player (`engine.decal`). A player who joins later is sent the live ones as one `engine.decal.batch` per template,
with the time each has left. Clients keep marks outside the replicated world (at most 256), so the client's scene
refresh at each replication keyframe does not remove them. The marks are drawn with the decals; `game.client.inspect`
reports `impactMarks`. Leaving a level clears them.

Marks are presentation: they are not saved with the scene and are not part of the replicated world state.

## Not implemented yet

- Normal-mapped decals (the decal's own surface detail); decals change colour and lighting, not the surface normal.
- A per-surface "receives decals" switch: every opaque surface inside the box takes the decal, moving objects included.
