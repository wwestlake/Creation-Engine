# Vegetation and scatter

A **Vegetation** component (`scene::Vegetation`, `Source/Render/Vegetation.*`) spreads many copies of a template object over
the area around its entity. Copies are drawn instanced through the mesh-particle path, so they are lit and cast shadows.
It is presentation only: there is no collision and nothing on the server. Every client scatters the same copies from the seed.

| Field | Meaning |
|---|---|
| `model` | Template entity, by name or instance id. The template and every mesh below it are copied (trunk, leaves...). Hide the template; its parts are used even when hidden. |
| `farModel` | Drawn instead of `model` beyond `lodDistance` (a simpler model). Empty = `model` at all distances. |
| `size` (x, z) | Area centred on the entity, in its own space. Copies stand on the entity's plane (y = 0). |
| `count`, `seed` | Copies (up to 20000) on a shuffled jittered grid. |
| `minScale`, `maxScale`, `randomYaw` | Per-copy variation. |
| `lodDistance`, `maxDistance` | Within `lodDistance` of the camera: every copy, near model. Between the two: thinned evenly to none, far model. Beyond: none. |
| `windStrength`, `windSpeed`, `windDirection` | Sway: metres at the model's top, radians per second, and degrees about up (0 = +x). The base stays put. |
| `castShadows` | Whether copies cast shadows. |

Wind is a per-copy shear computed on the CPU each frame, so shadows sway with the copies and no shader changes are needed.

Diagnostics: the game client's draw stats report `vegetationNear`, `vegetationFar`, `vegetationCulled` and
`vegetationProblems` (a missing template, or a template with no mesh).

Not done:
- Copies do not follow terrain height.
- No frustum culling (distance only).
- The far model is not checked separately in game.
- Editing a Vegetation component while a game client runs reaches that client only when it reopens.
