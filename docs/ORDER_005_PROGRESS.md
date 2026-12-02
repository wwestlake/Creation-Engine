# Order 005 — Engine Development Completion Program: progress

Order issued 2026-12-02. Working branch `feat/order-005-engine-completion` (cut from master `ea46edb`).
This file is the durable record: a context transition is not grounds for redesign; resume from "Immediate next action".

## Current phase

Phase 2 complete (committed). Starting Phase 3 � Client and Server Plugin Architecture.

## Completed capabilities

### Phase 1 (verified)

- **Physics queries** (`Source/Physics/PhysicsWorld.{h,cpp}`): `Overlap` (sphere, box, capsule; sensors optional; per-zone),
  `Contents` (what is inside a volume), `Contains`.
- **Attachments**: `AttachedComponent`; the child follows its parent's pose every step, a body it has becomes kinematic and is
  restored on `Detach`; cycles are refused.
- **Joints**: `JointComponent`/`JointSpec` (fixed, hinge, slider, distance, point), limits, velocity/position motors. Specs are
  pure data with local anchors; the constraint is rebuilt whenever both bodies exist, so joints persist, survive streaming and
  die with their bodies.
- **Entity identity for the physics layer**: `PhysicsWorld::SetEntityIdentity` (the physics layer knows no scene types);
  `RuntimeWorldRunner` installs the instance-id resolver.
- **Persistence**: `Attached` and `Joints` in `EngineSceneSerializer`; `Joints` is stripped from client snapshots.
- **Runtime objects from definitions**: `ObjectDefinition` carries physics (body + collider, incl. sensors);
  `ObjectDefinitionCatalog::LoadAll(GameResources)` / `LoadFrom`; `RuntimeGameSource::readObjectDefinitions`
  (wired in `FromResources`); `WorldSession` holds the catalog; `SpatialWorld::Spawn` instantiates a definition with all its
  parts as runtime-created entities, `QueueDestroy` removes the object and every part parented under it.
- **FRust bindings**: `engine_object_spawn`, `engine_entity_instance_id`, `engine_physics_overlap`, `engine_physics_contents`,
  `engine_physics_contains`, `engine_entity_attach`, `engine_entity_detach`, `engine_joint_create`/`destroy`/`motor`/`position`/`live`
  (plus the existing `engine_runtime_entity_destroy`, which now takes parts with it).

### Phase 2 (verified)

- Private per-player state: `my_*` keyed arrays replicate to their owner only (`WithPrivateState`), persist per player, survive
  restart; server-only keys never leave the server. Server scripts act on another player via `engine_gameplay_scope_player`.
- Enumeration: players (count/id/entity/online), entities (`engine_entity_list`), object definitions.
- General transform get/set (`engine_entity_set_transform`, `engine_entity_transform`).
- UI: arrays readable as `published.<key>.<i>`; drag-and-drop via `dragPayload`/`dropTarget` and a `drop` event.
- Docs: `docs/AUTHORITATIVE_GAMEPLAY.md` section added. Typed requests already existed (arguments).

## Verification

| Item | Result |
| --- | --- |
| `CreationEnginePhysicsInteractionSmoke` (native: overlap, containment, attach/detach, hinge motor, pendulum, joint death) | PASSED (Debug) |
| `CreationEngineServer` build with the Phase 1 changes | PASSED (Debug) |
| `tests/ObjectIntegration.py` (spawn from definitions, overlap/contents/contains, attach, hinge, destroy with parts, restart recovery) | PASSED (Debug, sqlite) |
| `ObjectIntegration.py` extended: two players, private inventory/stats, scoped grant, enumeration, transforms, private state after restart | PASSED (Debug, sqlite) |
| `CreationEngineGameUiSmoke` incl. array binding and drag/drop | PASSED (Debug) |
| Not yet re-run: full regression (reserved for final acceptance) | - |

## Commits and PRs

- `ea656cf` Phase 1 (branch `feat/order-005-engine-completion`, no PR yet; one PR at the end of the order).
- Phase 2 commit follows.

## Known failures

None recorded.

## Backlog (unrelated deficiencies found; not in scope)

- (none yet)

## Remaining work

- Phase 1 note: desktop request (reach-checked) and VR select/grab/release already exist (`VrAuthority.cpp`); the new overlap/attach/joint bindings are what FRust handlers use for use/hold logic. A joint's body state persistence across restart is covered only for object counts, not joint liveness.
- Phases 2–9 as in the order.

## Immediate next action

Phase 3: client/server plugin architecture (see order text); inspect existing plugin loading (`BuiltInPlugins`, `PluginRuntime`, packaging) first.
