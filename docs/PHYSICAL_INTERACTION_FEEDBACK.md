# Physical Interaction and Sensory Feedback: survey and design

> This survey records the December 9, 2026 pre-implementation baseline. Follow [Engine PR #192](https://github.com/wwestlake/Creation-Engine/pull/192) for the later rendering, VFX, contact and audio implementation now in `master`. The capability and verification statements below describe the original survey branch.

Engineering Order (Chief Engineer, 2026-12-09) "Material-Dependent Physical Interaction and Sensory Feedback".
Status: **survey complete, design proposed, nothing implemented yet.** Surveyed against branch
`claude/terrain-absolute-orientation` (PR 178 line, includes merged PRs 180, 181, 182). Nothing here was built or run;
every statement below comes from reading the source.

## 1. What already exists (verified in source)

| Area | What is there | Where |
|---|---|---|
| Contact events | Jolt `ContactListener` queues Begin / Persist / End for rigid bodies; character (`CharacterVirtual`) contacts are converted into the same queue. | `Source/Physics/PhysicsWorld.cpp` (`Impl::OnContactAdded` etc., `UpdateCharacter`) |
| Events to FRust | Each tick `EngineFrustHost::postPhysicsTick` drains the queue and calls the Pod hooks `core.physics.onCollisionEnter / Stay / Exit` on the entities involved. Runs on the authority (server, local authority) via `RuntimeWorldRunner`. | `Source/Frust/EngineFrustHost.cpp:473`, `Source/Runtime/RuntimeWorldRunner.cpp:333` |
| Physical response | Jolt does contact resistance, rebound and movement. Per body: mass, friction, restitution, damping, sensor flag. Impulses, forces, velocity, raycast, overlap, joints and attachments are exposed to FRust. | `PhysicsComponents.h`, `engine_physics_*` host functions |
| Held objects (VR) | The authority moves a held dynamic object toward the hand with a capped velocity; Jolt still owns collision, so a held tool already collides physically. | `Source/Gameplay/VrAuthority.cpp`, `docs/VR_GAMEPLAY.md` |
| Audio | Runtime mixer: 64 voices, 256 clips, positioned 3D voices, keys gain / pitch / loop / spatial / min and max distance / bus, voice stealing. Client plugins call `engine_client_audio_play/set/move/stop`. Clips come from registered assets (CreationStation -> asset -> VFS -> Engine). | `Source/Audio/RuntimeMixer.h`, `EngineFrustHost.cpp:1755` |
| Haptics | OpenXR vibration action per hand; amplitude 0..1, 10 ms..1 s, queue of 8, respects the player's "haptics" setting. Reachable only from the **Game UI** FRust script (`engine_vr_call("haptic", ...)`), not from gameplay or client plugins. | `Source/VR/OpenXRProvider.cpp:637`, `ViewportComponent::QueueGameplayHaptic`, `Source/GameUi/GameUiSession.cpp:143` |
| Client presentation | Client plugins (`ClientPresentation`) can spawn client-only decor objects, play audio and sequences, read published values. | `docs/FRUST_PLUGIN_CAPABILITIES.md` |
| Server -> client data | `engine_gameplay_publish_int/floats`: transient values sent with every state message on the unreliable sequenced channel, at most 64 published keys per world. | `docs/AUTHORITATIVE_GAMEPLAY.md` |
| Render materials | Node-graph materials (visual only). Generated and terrain geometry carry up to 4 material ids + weights per vertex. | `docs/MATERIAL_SYSTEM_PLAN.md`, `EngineFrustHost::submitGeometry` |

## 2. What is missing (verified absent)

| # | Gap | Evidence | Impact |
|---|---|---|---|
| G1 | **Collision hooks carry no data.** `CollisionEvent` is only {kind, entityA, entityB}; the hook is called with the tick only. FRust cannot learn the other entity, contact point, normal, relative velocity or impulse. | `PhysicsWorld.h` `struct CollisionEvent`; `OnContactAdded` ignores `ContactManifold`; no `engine_collision_*` host function | Nothing in the order can be driven from FRust today. Core blocker. |
| G2 | **No physical material identity.** Bodies have friction/restitution numbers but no "this is granite / iron / oak / flesh". Terrain collision meshes (`MeshShapeSettings`) carry no per-triangle material. | `RigidBodyComponent`; `PhysicsWorld.cpp:152,162` | Game cannot pick a response by material pair. |
| G3 | **No impact event channel to clients.** Contacts happen on the authority; sound, haptics and effects play on clients. Published values are latest-state-only (64 keys), so short one-shot events can be lost or merged. | `AUTHORITATIVE_GAMEPLAY.md` "Published values" | Missed or doubled impacts in multiplayer. |
| G4 | **No particle / VFX system** anywhere in the Engine, Movie or Texture. Client decor objects exist but are full objects, not lightweight particles. | grep of `Source/Render`, Creation-Movie, Creation-Texture | Sparks, dust, debris, blood, splashes cannot be shown. Largest new build. |
| G5 | **Haptics not reachable from gameplay.** Only the Game UI script can pulse a controller; no frequency control. | `GameUiSession.cpp:143` only | Hits cannot vibrate the hand holding the tool. |
| G6 | **No "which hand holds this" query for client plugins.** The authority knows `held[hand]`; a client plugin does not. | `VrAuthority.cpp` | Haptic routing to the correct controller. |
| G7 | **Impact filtering.** Persist fires every tick for every resting contact; there is no threshold, cooldown or per-pair limit. | `OnContactPersisted` | A sword resting on a table would "hit" 60 times a second. |

Risks to check (unverified):

* R1. `postPhysicsTick` returns before draining the queue when `playActive` is false. If physics advances while not playing,
  the queue grows without bound. Needs a bounded-memory test either way (Bill's rule for runtime work).
* R2. `QueueEvent` reads `bodyToEntity` from Jolt job threads; confirm writes to that map never overlap a physics step.
* R3. Feedback latency: in remote play the impact reaches the client one network trip after it happened on the server.
  Local Run in VR uses an in-process authority, so latency there should be small. Measure on Bill's PC.

## 3. Design proposal

Principle: the **Engine supplies facts and players** (contact data, material ids, event delivery, audio, haptics, effects).
**Strataforge FRust supplies meaning** (interaction profiles: which material pairs make which sound, pulse and effect, and
what physical outcome follows). No weapon, tool or activity names appear in Engine code.

### 3.1 Engine: contact facts (closes G1, G7)

Extend `ce::physics::CollisionEvent` with what Jolt already gives us in `OnContactAdded/Persisted`:

```
entityA, entityB, kind
pointX/Y/Z          // world contact point (manifold centre, zone-local)
normalX/Y/Z         // from A into B
relVelX/Y/Z         // velocity of B relative to A at the point
approachSpeed       // along the normal, m/s
impulse             // estimated: (1 + e) * approachSpeed * reducedMass, N*s (Jolt's listener runs before the solver, so this is an estimate; documented as such)
subShapeA, subShapeB// Jolt sub-shape ids, for per-triangle material lookup (3.2)
materialA, materialB// physical material ids (3.2)
```

Filtering in the Engine (generic, configurable per world, defaults chosen so a resting object is quiet):
Begin always reported; Persist reported as an **impact** only when approach speed jumps past a threshold
(re-strike while touching, e.g. a hammer bouncing on an anvil); a per-pair cooldown; a hard cap of events per tick
(bounded queue, oldest dropped and counted in diagnostics).

FRust access follows the existing pattern used by gameplay request arguments (`engine_gameplay_arg_*`): while a collision
hook runs, the current contact is readable:

```
engine_contact_other() -> i64
engine_contact_point(axis) / engine_contact_normal(axis) / engine_contact_relative_velocity(axis) -> f64
engine_contact_speed() -> f64, engine_contact_impulse() -> f64
engine_contact_material(self_or_other) -> i64
engine_contact_kind() -> i64   // begin / impact / end
```

### 3.2 Engine: physical material ids (closes G2)

A small integer id per collider (`ColliderComponent::physicsMaterial`), defaulting to 0 = unspecified, settable from FRust
(`engine_physics_set_material(entity, id)`) and in the scene. For generated and terrain colliders the Engine stores the
per-vertex material id it already receives (`materialIds[0]`, dominant weight) as a Jolt per-triangle material, so a
contact on terrain reports the material of the triangle hit. The Engine never knows what the numbers mean; Strataforge's
CGEF already owns the material table (granite, sandstone, iron ore...). Alternative if the CE prefers no Engine
change here: the game looks up its own geology at the contact point; this works for terrain but not for crafted objects.

### 3.3 Engine: impact events to clients (closes G3)

A bounded, spatially scoped **transient event** stream: an authoritative plugin calls
`engine_gameplay_emit_event(name, Vector<f32>)` (and an `i64` variant); the server sends it to clients whose interest
region contains the position, on the reliable channel, coalesced per tick; client plugins receive
`on_gameplay_event(name)` and read the payload with the existing `engine_gameplay_arg_*` getters. Generic, so it also
serves later needs (explosions, spell casts, door slams). Capped per tick and per client. This needs a CE decision because
it touches the network protocol.

### 3.4 Engine: haptics for client plugins (closes G5, G6)

`engine_client_haptic(hand, amplitude, seconds, frequency)` on client plugins, routed through the existing
`QueueGameplayHaptic` (which already honours the player's haptics setting). Add `frequency` to the OpenXR call
(currently unspecified). `engine_client_held_hand(entity) -> i64` (-1, 0 left, 1 right) from the VR interaction state the
client already receives. Desktop: no-op, returns false. Gamepads with rumble can be added behind the same call later.

### 3.5 Engine: effects (closes G4)

A generic, data-driven **particle effect** renderer: effect definitions are assets (emitter shape, count, lifetime,
velocity cone, gravity, drag, size and colour over life, texture/material, optional collision with the ground), played by
`engine_client_effect_play(asset, x, y, z, nx, ny, nz, scale) -> handle`. Client-side only, never replicated as entities,
instanced rendering, global particle budget, oldest-first recycling. Debris that must physically persist (rock chips you
can pick up) stays a normal gameplay object spawned by the authority, not a particle. This is the largest new piece; it
belongs in the Engine renderer and should be authored with Bill's tools (effect definitions as assets in the VFS;
CreationStation for sounds; Creation-Texture for sprite textures).

### 3.6 Strataforge (game FRust): interaction profiles

Data, not code per tool. One table keyed by (material of striker, material of target), with fall-back rows by material
class (metal, stone, wood, flesh, soil, water). Each row:

```
sound: clip set + random pick, gain/pitch curves by impulse
haptic: amplitude/duration curve by impulse, for the hand holding the striker
effect: effect asset + scale by impulse
physical: extra outcome hooks for the game (damage, chip off material, cut wood, deform workpiece) — game rules, not Engine
thresholds: minimum impulse to trigger, cooldown
```

Flow: authority Pod's collision hook reads the contact (3.1), looks up the profile, applies game outcomes (damage, mining),
and emits one impact event (3.3) with point, normal, impulse and the two material ids. The client plugin plays sound,
effect and haptic from the same profile table. Same path on desktop and VR; only the haptic step is a no-op on desktop.

### 3.7 Order of work

1. **Phase A (Engine, small):** contact facts + filtering + FRust getters + bounded queue + memory test (3.1); client
   haptics (3.4). Cloud can write it; build and test on Bill's PC when the PM schedules a slot.
2. **Phase B (Engine):** physical material ids incl. per-triangle terrain (3.2); event stream (3.3) after CE decision.
3. **Phase C (Engine):** particle effects (3.5).
4. **Phase D (Strataforge):** profile table + authority and client plugins; demo scene with sword/stone, hammer/anvil,
   pickaxe/rock, axe/wood, object/floor in desktop and VR; bounded-memory soak test; report.

## 4. Questions for the Chief Engineer (one memo)

1. Approve the contact data set and the estimated-impulse approach (Jolt reports contacts before solving).
2. Physical material ids in the Engine (3.2), or game-side lookup only?
3. Approve a generic transient event stream in the network protocol (3.3).
4. Approve a new Engine particle effect system (3.5); nothing usable exists to reuse.
