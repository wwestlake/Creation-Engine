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

## Open items

- Importing a texture whose set tag says `-directx` should set `flipGreen` on the generated material automatically; today the user sets the pin. (Not implemented, not required for the existing content.)
- The six candidate warehouse renders and the 19 production materials are presented to Bill for approval; approved renders become versioned regression references. Approval is pending.
