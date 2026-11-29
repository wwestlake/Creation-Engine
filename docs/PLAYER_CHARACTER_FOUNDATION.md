# Player Character Foundation (Engineering Order 002)

Status as of 2026-11-29. Verified in the editor (Debug) on the VRGame project, both in Play in Editor and in the editor's Run Game Client window, which runs the same `GameClientContent` and `WorldSession` code as the standalone Player. The Player executable was built with the shared code but not run against an exported package (see Limitations). The dedicated Server does not spawn or animate characters.

## Conventions

- **World**: Y up, metres. Character root entity carries position + yaw only (scale 1, no pitch/roll). A Player Start supplies position and yaw; its scale and tilt are ignored when the character is spawned (`MainComponent.cpp`, spawn block).
- **Imported Blender/glTF characters**: the legacy wrapper node (rotation +90 deg X, scale 0.1) holds Z-up decimetre vertices; bones are Y-up centimetres. `GltfLoader` sets `modelSpaceBasis` = half-turn about Y, then Z-up to Y-up, then wrapper scale, and `RootParentBindTransform` includes every ancestor including the wrapper. Skinning palette = world * inverse bind.
- **One implementation for every host.** `Character/CharacterMotion` (speeds, turn-to-heading, clip choice, playback rate) and `Character/CharacterSpawn` (build the runtime character for a Player Start) are used by Play in Editor (`PossessedCharacter`, `MainComponent`) and by the client (`GameClientContent` through `gameplay::SessionPolicy::spawnCharacters` / `presentCharacter`). The client sends walk as a fraction of run speed and sprint as full strength, so it moves at the same 2.0 / 5.5 m/s and jumps at 4.5 m/s as the editor.
- **Character is split three ways**: visual (skinned child parts + Animator), physical (Jolt `CharacterVirtual` capsule, `PhysicsWorld::UpdateCharacter`), controller (`PossessedCharacter::Update`: input -> velocity, turn-to-heading at 12 rad/s, clip selection).
- **Animation**: clips named `Idle`, `Walk`, `Run`, `Jump`, `Fall`. If the asset has none, `Character/HumanoidLocomotionClips` generates them procedurally from the skeleton (needs pelvis, thigh_l/r, calf_l/r, upperarm_l/r). Clip choice follows resolved Jolt state (grounded, horizontal speed: >0.10 Walk, >3.5 Run, airborne Jump/Fall), crossfaded 200 ms on every skinned part.
- **Engine built-in pack**: `EngineAssetPack::version` is the installed version. Scene loading always maps references to the Engine pack to the installed version (`EngineSceneSerializer.cpp`), so older saved scenes do not warn about missing packs.

## Animation library and retargeting

- **Source**: Quaternius Universal Animation Library (Standard), CC0. Originals and licence are kept untouched in `D:\0000-VRGame\ThirdParty\Quaternius-UAL-Standard\original`. The Engine pack (1.0.13) ships the root-motion glTF as asset `UniversalAnimationLibrary`, kind `animation-library`, with a sidecar `UAL1_Standard_RM.retarget.json`.
- **Retargeting** (`Source/Animation/AnimationRetarget.*`) happens once when a character asset's clips are resolved (`Character/CharacterClips`), never per frame, and the result is cached per character asset. Nothing in it names a rig: joints are paired through the config's `boneMap` (plus case-insensitive name matching), and landmarks (hips, head, shoulders, foot, root) come from the config.
  - Coordinate systems, units and orientation: each rig is placed in a frame derived from its own bind pose (up = hips to head, left = right to left shoulder); the frame change between rigs is applied to every rotation and position.
  - Rest pose and bone orientation: rotations transfer as deltas from each bone's bind pose; where a bone's rest direction differs between rigs (A-pose vs T-pose) a per-bone correction makes it follow the source's absolute direction.
  - Hierarchy: world rotations are solved parent-first, so a target without a source joint (or with a different parent) keeps its bind pose rather than inheriting a wrong local rotation.
  - Proportions: hips translation is scaled by the ratio of the two rigs' hip-to-foot heights.
  - Root motion: the source root's translation is removed from the playback pose and stored in `AnimationClip::rootMotion` (model-space metres relative to the first frame, proportion-scaled). Playback is in place; the character controller (Jolt) stays authoritative over position.
- **Clip mapping**: Idle_Loop->Idle, Walk_Loop->Walk, Jog_Fwd_Loop->Run, Sprint_Loop->Sprint, Jump_Start->Jump, Jump_Loop->Fall, Jump_Land->Land (the Standard pack has no separate Fall).
- **Fallback order** (`ResolveLocomotionClips`): the character asset's own clips, then the retargeted library, then the generated procedural clips.

## Root causes fixed

1. Huge/prone character: wrapper basis and parent bind transform did not account for the legacy wrapper (rotation/scale), and the Player Start's transform scale/tilt was copied onto the character.
2. Facing the camera: wrong yaw in the basis; controller never turned the character toward its heading.
3. No animation: characters had no clips; none generated, Animator not activated.
4. Stale pack: default scene pinned Engine pack 1.0.10 while 1.0.12 was installed.

## Suite VFS service

The VFS service is a suite service, built by every app build through `creation_suite_use_vfs_service(<target>)` (`shared/CMake/CreationSuiteBuildSettings.cmake`) and staged beside the app. Apps look beside their own exe first, then the installed copy; nothing is read from AppData except the VFS root pointer. Wired: Engine editor/server/player, Movie, umbrella. Not yet wired: Station, Live, Modeler, Texture, Developer, Engineer, RemoteReceiver.
A running service locks its staged exe, so close the service before rebuilding an app (the post-build copy fails otherwise).

## Animation state machine (`PresentCharacter`)

- Ground: Idle, Walk (above 0.10 m/s), Run (above 3.5 m/s). Walk and Run play at horizontal speed divided by the clip's own travel speed (taken from its retargeted root motion), clamped 0.5 to 1.8, so feet follow the ground.
- Take-off plays `Jump` (Jump_Start) once, then holds `Fall` (Jump_Loop). Walking off a ledge goes straight to `Fall`. Ground contact plays `Land` (Jump_Land) once; moving cancels it into Walk or Run, standing lets it finish and then returns to Idle. If a rig has no `Land` clip (generated fallback clips), landing goes straight to the ground clip.
- A crossfade is started only when the clip changes. `CrossfadeAnimatorTo` restarts a blend that is still running, so requesting the current clip every tick held it on its first frame.
- The client starts its game only once the viewport's GL context exists (`GameClientContent::Launch`), so the asset catalog is populated when the scene loads and characters can be spawned. Before that, asset resolution is deferred.

## Limitations

- The standalone Player was built but not run against an exported package; the same client code was exercised through the editor's Run Game Client. The dedicated Server has no catalog and does not spawn characters or run `PresentCharacter`.
- Spawned characters are not checkpointed as spawned entities in a persistent gameplay store; a store restore would bring back the entity without its Animators.
- Walk to Idle can flicker for a tick when a key is first pressed, while speed ramps up (no hysteresis yet).
- Foot sliding was reduced by the playback-rate match but not measured.
- Crouch is read but not applied.
- Retargeted clips are produced at character load, not stored as a baked asset.
- Procedural fallback clips only support skeletons with the MakeHuman Game Engine joint names.
