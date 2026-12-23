# Normal-map convention (CE order 2026-12-22, section 6)

## The convention

The Suite's tangent-space normal maps are **OpenGL convention**: red = +X (right), green = **+Y (up, in the direction of increasing texture v as the image reads bottom to top)**, blue = +Z (out of the surface). Stored linear (not sRGB) and decoded as `n = rgb * 2 - 1`. This is the default of every producer and consumer below; a DirectX-convention map (green = down) is the exception and is declared, not guessed.

| Stage | Where | Behaviour |
| --- | --- | --- |
| Generation | Creation-Texture | `directX=false` by default; the texture-set record tags the maps `linear-tangent-opengl` or `linear-tangent-directx`. |
| Import | Asset import / texture assets | Maps arrive as the tag says. An untagged normal map is OpenGL. Nothing is flipped on import. |
| Material graph | `material.normalmap` node (`shared/MaterialSystem/src/material_compiler.cpp`, `NormalMapToWorld`) | Pin `flipGreen` (bool, default **false**). Set it true for a DirectX-convention source: the decoded green is negated before use. |
| Tangent frame | same function | Derivative-based cotangent frame from screen-space derivatives of position and uv (no stored tangents), so mesh tangent/bitangent handedness cannot disagree with the map; mirrored uv islands flip the frame by the sign of the uv determinant. |
| Runtime GLSL | generated fragment shader | Uses the node's code unchanged, so editor viewport, exported game and player share one transform. |

The stale comment in `GltfLoader.h` ("no tangent basis") predates the derivative frame; meshes need no tangent attribute.

## Verification (objective, automated)

`tests/LayeredMaterialRenderSmoke.cpp` renders a flat reference surface with a normal map whose texels all tilt toward +Y, lit by a directional sun above and in front, through the real compiled material:

- green +Y (OpenGL) lights the surface: sample **143**; green −Y: **41**;
- the same +Y map with `flipGreen` set renders **41**, and the −Y map with `flipGreen` renders 143: the flag swaps them exactly;
- a flat normal map renders identically to the no-map control (137,172,186).

So a map authored with the stated convention brightens when its bumps face the light, and `flipGreen` is the only conversion needed for DirectX sources.

## Existing maps

No stored map is inverted by this change. Creation-Texture output and the warehouse materials were generated under the default OpenGL convention and already render correctly with `flipGreen=false`; a map from another tool whose lit side looks inverted is a DirectX map and should have `flipGreen` set on its node, not be re-saved.

### Audit result (final regression order, 2026-12-22)

Every normal map in the Strataforge project was measured against its companion height map (`game/materials/production/checks/normal_map_audit.py`, full write-up `game/materials/production/NORMAL_MAP_AUDIT.md` in the game repository): 19 normal assets, 18 OpenGL, 0 DirectX, 0 ambiguous, 1 invalid. The 18 OpenGL maps now carry `normal:opengl` (asset ids and versions unchanged); no map needed inversion, so no double inversion can arise. `T_Leather_Normal` is a single-channel image from before Creation-Texture PR 41, is unused by any Normal Map node, and must be regenerated.

## Automatic correction (CE order 2026-12-22, closeout section 6)

A texture asset declares its convention with a tag: `normal:opengl` or `normal:directx`. Creation-Texture tags a texture set's normal map from its `linear-tangent-*` colour space when the set is registered as assets (`Source/TextureSetAssets.cpp`). Tags are asset metadata, so they survive import, project save, catalog publication and export (the exporter strips source paths and import settings, never tags).

The `material.normalmap` node has a second pin, `convention` (`auto` default, `opengl`, `directx`), next to `flipGreen`. One function decides the correction for every compiler (`EffectiveNormalMapFlip`, shared/MaterialSystem):

| `flipGreen` | `convention` | declared by the sampled texture | result |
| --- | --- | --- | --- |
| true | any | any | inverted (explicit, always honoured) |
| false | `directx` | any | inverted |
| false | `opengl` | any | not inverted (explicit override of the tag) |
| false | `auto` / absent | `directx` | inverted |
| false | `auto` / absent | `opengl` / undeclared | not inverted |

The answer is one boolean, so a DirectX-tagged map that also has `flipGreen` set is inverted once, never twice. An older graph that lacks the `convention` pin behaves as `auto`. The declared convention comes from `MaterialCompileOptions::normalMapConvention`; the Engine's shared loader (`LoadMaterialLibrary`, used by editor, Player and Server) supplies it from the catalog tags (`CompileOptionsFor`), and its compile caches include `NormalConventionSignature`, so retagging a texture recompiles the materials that read it without touching their documents. The compiler follows the Normal Map node's colour input upstream to its Texture Sample (up to 8 hops).

Verification (2026-12-22): `MaterialSystemSmoke` (GLSL sign for every row above), `MaterialAssetsSmoke` (tag read through the shared loader; retag recompiles) and the directional-light render in `LayeredMaterialRenderSmoke`: a -green map under the convention pin `directx` renders 143 (same as the +green OpenGL map), with `flipGreen` also set 143 (single inversion), `opengl` override 41.

## Open items

- The Strataforge normal maps were audited and tagged (see above). Textures imported from other tools still need the tag set by hand if they are DirectX; `T_Leather_Normal` is invalid and awaits regeneration.
- The six candidate warehouse renders and the 19 production materials are presented to Bill for approval; approved renders become versioned regression references. Approval is pending (`docs/MANUAL_ACCEPTANCE.md`).
