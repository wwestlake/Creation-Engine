# Animation rig

An `AnimationRig` component on a skinned entity says what plays on top of the Animator's base clip and how the pose is
corrected afterwards. It is saved with the scene (`AnimationRig` node), set with `scene.entity.set`, and evaluated where the
entity is drawn: the editor viewport, every game client and the standalone Player. Code: `Source/Animation/AnimationRig.*`,
called from `ViewportComponent`'s per-entity pass. Checks: `tests/AnimationRigSmoke.cpp`.

Decisions stay in FRust, as `ANIMATION_MODEL.md` requires: a **state machine is a Pod or client plugin** that calls the
`engine_anim_*` functions below. The rig holds the data a state machine drives (layers, weights, parameters, IK targets) and
the moments it reacts to (animation events). There is no animation blueprint asset.

## Evaluation order (every drawn frame)

1. **Base**: the Animator's active clip, with its crossfade (`engine_anim_crossfade_to`, `engine_anim_play`). A clip that does
   not loop fires `complete` when it ends.
2. **Layers**, in order, each over the result of those below:
   - `clip`, or `blend`: a 1D blend tree, `"Idle@0 Walk@1.4 Run@4"`. The two clips around `parameter` are mixed and played at
     one shared phase, so feet stay in step while the speed changes.
   - `mask`: joint names whose subtrees the layer affects (`"chest"` = the upper body). Empty = every joint.
   - `weight` (0..1, fades with `engine_anim_layer_weight`), `additive` (adds the clip's motion relative to its first frame),
     `speed`, `loop`.
3. **Events**: each `Event` (`clip`, `at` seconds, `name`) fires when that clip plays past `at`, on the base or on a layer
   whose weight is above 0.05 (for a blend tree, the clip with the larger share).
4. **IK**, in order, on the layered pose:
   - Chain (`lookAt` false): joints `root` .. `tip` turn so the tip reaches the target. Three joints are solved exactly, bending
     toward `pole`; longer chains use FABRIK (`iterations`). Bones keep their length.
   - Look-at (`lookAt` true): `root` .. `tip` share the turn that points `forward` (the tip's facing in the bind pose) at the
     target, at most `maxAngle` degrees from where the animation faces.
   - Target: the entity named by `target` plus `offset`, or `offset` in this entity's space, or a world position set from
     FRust (`engine_anim_ik_target`). `weight` blends the result with the animated pose and fades.
5. **Hit boxes**: capsules from `joint` to `to` (or spheres at `joint`) with `radius`, placed from the final pose in world
   space. `engine_anim_hit_ray` tests them.

Joint and clip names are matched exactly, then case-insensitively; a clip may carry an armature prefix (`Armature|Walk`).
Unknown names are listed under `problems` when inspected.

## Authoring (`scene.entity.set`)

```json
{"components": {"AnimationRig": {"playing": true, "baseClip": "Idle", "items": [
  {"type": "Layer", "name": "Locomotion", "blend": "Idle@0 Walk@1.4 Run@4", "parameter": 0},
  {"type": "Layer", "name": "UpperBody", "clip": "Idle", "mask": "chest", "weight": 0},
  {"type": "Event", "clip": "Walk", "at": 0.25, "name": "footstep"},
  {"type": "Ik", "name": "ReachL", "root": "upper_arm.L", "tip": "hand.L", "poleX": 0, "poleY": -1, "poleZ": -1},
  {"type": "Ik", "name": "Look", "lookAt": true, "root": "neck", "tip": "head", "maxAngle": 70},
  {"type": "HitBox", "name": "head", "joint": "head", "radius": 0.18}]}}}
```

Vectors are written as three fields (`offsetX`, `offsetY`, `offsetZ`; `pole*`; `forward*`).

## FRust (client plugins and Pods)

The entity may be a placed object's root; its animated mesh part is used. Values cross as `f64`.

| Function | Does |
| --- | --- |
| `engine_anim_play(entity, clip, blendSeconds, loop) -> bool` | Crossfade the base to `clip` and play it (a state's entry). No-op when already playing it. |
| `engine_anim_layer_weight(entity, layer, weight, seconds) -> bool` | Fade a layer. |
| `engine_anim_layer_param(entity, layer, value) -> bool` | Set a blend tree's parameter. |
| `engine_anim_layer_get(entity, layer) -> f64` | A layer's current weight. |
| `engine_anim_ik_weight(entity, ik, weight, seconds) -> bool` | Fade an IK or look-at. |
| `engine_anim_ik_target(entity, ik, x, y, z) -> bool`, `engine_anim_ik_target_clear(entity, ik)` | Set a world target; clear it. |
| `engine_anim_event_take(entity, name) -> i64` | Remove the pending events with this name; how many there were. |
| `engine_anim_event_next(entity) -> String` | The oldest pending event's name, or empty. |
| `engine_anim_set_loop(entity, loop) -> bool` | Loop the base clip, or play it once. |
| `engine_anim_hit_ray(ox, oy, oz, dx, dy, dz, maxDistance) -> String` | The nearest hit box on the ray, `"entityName:hitBox"`, or empty. |

The older `engine_anim_set_active_clip`, `engine_anim_crossfade_to`, `engine_anim_set_playback_speed_permille` and the queries
remain (`ANIMATION_MODEL.md`).

## Inspection

`game.client.inspect` returns `animation`: per rig, the base clip and time, each layer's weight, phase and blend weights, IK
weight, target, tip and error (metres; for look-at, how far the facing line passes from the target), hit boxes in world
space, events fired and the most recent, hit queries and the last hit, and problems.

## Verified (Step 7, 2026-12-11)

In the game client opened from the editor, Engine Feature Demos, Demo_Robot (the Humanoid_Robot): the FRust state machine
`examples/animation-state-machine.frust` ran Locomotion (blend tree idle, walk, run), the masked upper body, the left-hand
reach (IK error 0.000 m at full weight), Jump to its `complete` event, and Crouch, with look-at at the player, footstep
events playing a sound and the head-height ray hitting `head` (or `chest` while the robot rises from a crouch).
Jump, crouch, reach, run with upper body idle:

![states](images/step7-animation-states.png)

## Not done

- Hit boxes exist only where the entity is drawn (clients, editor). The server does not pose skeletons, so server-side hit
  detection against animated hit boxes is not available.
- Animation events do not play sounds by themselves; a plugin plays them (`engine_client_audio_play`) when it takes them.
- No 2D blend spaces, no root motion from layers, no IK joint limits beyond the look-at angle, no full-body IK solve.
- No graphical state-machine or blend-tree editor; the node domain is Step 9 (O-4.1-a).
- Scene loads: a skinned model loaded with a scene now receives its Skeleton and Animator when its mesh resolves (before,
  only models placed in the session animated).
