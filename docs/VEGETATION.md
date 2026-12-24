# Vegetation and scatter

A **Vegetation** component (`scene::Vegetation`, `Source/Render/Vegetation.*`) spreads many copies of a template object over
the area around its entity. Copies are drawn instanced through the mesh-particle path, so they are lit and cast shadows.
Every client scatters the same copies from the seed. Each copy has a stable identity and the server owns its state (felled, harvested ...), which persists and replicates; optional collision keeps trunks solid. See "Instance identity and state" below.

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
| `collisionRadius`, `collisionHeight` | Server collision: each intact copy blocks players as an upright cylinder of this radius and height in metres (before the copy's own scale). `collisionRadius` 0 (the default) = no collision. |

Wind is a per-copy shear computed on the CPU each frame, so shadows sway with the copies and no shader changes are needed.

Diagnostics: the game client's draw stats report `vegetationNear`, `vegetationFar`, `vegetationCulled` and
`vegetationProblems` (a missing template, or a template with no mesh).

## Instance identity and state

The scatter is deterministic from `size`, `count`, `seed`, `minScale`, `maxScale` and `randomYaw`, so copy number *i* of entity *E* is
the same tree on every machine and across restarts. The pair (entity instance id, index) is the copy's identity; the entity needs an
instance id (scenes saved by the editor give every entity one). Those six settings are summarised as a *fingerprint*: if the author
changes any of them the old indices would name different trees, so the state recorded under the old fingerprint is dropped, never
misapplied. Wind, LOD, shadows and collision settings do not change identity.

The server (`gameplay::VegetationWorld`, held by the `WorldSession`) stores only what differs from intact: a sparse map from index to
a state byte. 0 is intact; 1 to 255 mean whatever the game says (1 felled, 2 harvested ...). The engine gives no state a meaning
except that clients do not draw a copy whose state is not 0.

| Concern | Behaviour |
|---|---|
| Authority | Only server-side game code changes state, through `engine_vegetation_set_state`. A client cannot. The change is idempotent: it returns 1 when the state changed and 0 when the copy already had it, so a game grants a yield exactly when it sees 1 (no double harvest, however many requests arrive). |
| Persistence | Changed entities are stored as keyed rows `engine.vegetation.<entity>` in the same checkpoint transaction as the rest of the world (SQLite and RocksDB alike) and restored at start. A text document: fingerprint, count and `index:state` pairs. |
| Replication | Reliable `vegetation` messages on the control lane, only on change. A client is sent what changed since the revision it was last sent (a bounded change log of 512 per entity); a new client, or one left too far behind, is sent everything, in pieces of at most 2,048 changes. The renderer skips copies whose state is not 0 (`ViewportComponent::SetVegetationStates`). |
| Collision | The server keeps a bounded pool of static cylinders (`SessionPolicy::vegetationBodies`, default 1,024) for the intact copies nearest to any player within `vegetationRange` (default 40 m) of entities with `collisionRadius` > 0. They are Jolt bodies with no entity, so they appear in no entity query or event. Reconciled every 6 ticks; a felled copy loses its body at the next one. Clients do not simulate them (prediction extrapolates; the server corrects). |
| Promotion to a dynamic object | Not a separate system: after `engine_vegetation_set_state` returns 1, game code reads the copy's position, yaw and scale and calls `engine_object_spawn` (needs spatial streaming) for the fallen tree. |

Limits: 256 vegetation entities per world, 20,000 changed copies per entity and 262,144 in the world; a change past a limit is refused
(counted in `refused`). Memory is bounded by those limits and by the scatter cache (at most 32 entities' scatters are held on the
server, least recently used first), never by the number of copies in the forest. `runtime.inspect` diagnostics carry
`gameplay.vegetation`: entities, modified, refused, dropped, bodies, bodiesPeak, bodiesAdded, bodiesRemoved, bodiesRefused and
scatterCaches.

Game functions (server only; others report -1 or NaN): see `docs/FRUST_PLUGIN_CAPABILITIES.md` (`engine_vegetation_*`).

Not done:
- Collision bodies for felled-tree remains, and dynamic tree-fall physics, are the game's (`engine_object_spawn`).
- No regrowth.
- Copies do not follow terrain height.
- No frustum culling (distance only).
- Collision is a cylinder per copy (no leaf or branch collision) and exists only near players; a zone rebase rebuilds the pool.
- The far model is not checked separately in game.
- Editing a Vegetation component while a game client runs reaches that client only when it reopens.
