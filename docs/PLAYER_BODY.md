# Player Body, First-Person Camera, IK & Arrival Areas

## 1. Single Character Body Per Player

`ce::character::SpawnPlayerCharacters` enforces **exactly one runtime character root per player slot** on scene start, restore, and scene transitions:

- World checkpoints serialize the character root (`CharacterInstanceRef` with `runtimeSpawned=true`, position, yaw, and appearance state), never its `CharacterBodyPart` children (`SceneWriteMode::persistent`).
- On restore, the first character root per slot is adopted and given a fresh body (`BuildCharacterBody`); any duplicate restored roots from older checkpoints are removed cleanly.
- Missing slots are spawned from their scene `PossessionSpawn` marker.

## 2. Game-Defined Arrival Areas

A `PossessionSpawn` marker supports optional `possessionAreaWidth` and `possessionAreaDepth` (metres, clamped `0..100`).
`ce::character::ChooseArrivalSpot` places each player slot at a deterministic spot inside that oriented rectangle with at least `0.9 m` clearance from other character roots, keeping the marker's ground height and facing yaw.

## 3. First-Person & VR Body Visibility, Eye Point & Full-Body IK

Configured per game in `GameplayPresentation` (`Source/VR/PresentationConfig.h`, `EngineCore/include/engine/vr_gameplay.h`):

| Field | Default | Range | Purpose |
|---|---:|---|---|
| `firstPersonBody` | `true` | `bool` | Draw the player's own animated body in first-person desktop and VR (`false` hides the local body). |
| `eyeUp` | `0.04` | `-0.3..0.4 m` | Vertical eye offset relative to the character's bind-pose `head` joint (scaled with `bodyHeightScale`). |
| `eyeAhead` | `0.09` | `-0.3..0.4 m` | Forward eye offset ahead of the `head` joint along level facing (scaled with `bodyHeightScale`). |
| `crouchDepth` | `0.45` | `0.0..0.8 m` | Desktop `Crouch` vertical eye/head drop. |
| `leanDistance` | `0.30` | `0.0..0.6 m` | Desktop `LeanLeft` / `LeanRight` lateral eye/head displacement. |

- `BuildCharacterBody` records `headHeightMeters` and `headForwardMeters` from the asset's `head` joint.
- `CharacterEye` computes the scaled eye height and forward offset for both `CameraDirector` (desktop) and `engine::vr::Rig::setEyeAhead` (VR).
- Each frame in first-person desktop or VR (`firstPersonBody = true`), the client writes `scene::BodyPose` on the possessed root:
  - **Crouch IK** drops the pelvis and bends both legs over planted feet.
  - **Lean IK** bends the spine chain (`spine_01..03`, `neck`, `head`) sideways/forward toward the head target.
  - **LookAt IK** turns neck and head toward the view direction.
  - **Head Hiding** collapses the `head` joint scale to `1e-3` for the local viewer only, preventing interior head clipping while keeping the torso, arms, legs, and feet visible.
  - In VR, `BodyPose` reads the live HMD world pose without ever overriding independent headset tracking.

## 4. Character Appearance FRust Server API

Server plugins customize any spawned player character via `engine_character_*` (stored in `CharacterInstanceRef::state`, persisted in checkpoints, replicated to clients, and applied automatically by `RefreshCharacterBodies`):

- `engine_character_set_body(entity: i64, asset_id: String) -> bool`
- `engine_character_set_scale(entity: i64, height: f64, width: f64) -> bool` (`0.8..1.25`)
- `engine_character_set_part_visible(entity: i64, pattern: String, visible: bool) -> bool`
- `engine_character_set_part_tint(entity: i64, pattern: String, r: f64, g: f64, b: f64) -> bool` (linear RGB; negative clears)
- `engine_character_set_human_morphs(entity, mass, muscle, legs, jaw, nose, chin, frame, head, hair) -> bool` sets a complete shape on the built-in MakeHuman avatars. The first six controls range from 0 to 100. Mass, legs, jaw, nose, and chin are neutral at 50. Muscle is neutral at zero. Frame is 0–2, and the head and hair choices are 0–16.
- `engine_character_clear_appearance(entity: i64) -> bool`

Human morph values travel in the same character-instance state as body ID, scale and colours. The lit and shadow shaders use the profile in bind space before skinning. Set the original scale and part tint fields separately.

**Adaptive skeleton.** `RefreshCharacterBodies` runs the same shape function on the CPU (`Character/HumanMorphSkeleton.h`, `MorphHumanPoint`) at every joint's bind position and rebuilds each body part's `scene::Skeleton` from the imported original (`HumanMorphRestSkeleton`):

- Joint positions move with the body; joint orientations and skin weights stay as imported. Inverse bind matrices are rebuilt so the bind pose skins to exactly the morphed mesh.
- Clip translation keys get the change in rest offset (`Joint::animatedTranslationOffset`), so clips authored on the original anatomy keep their motion on the new bone lengths. Both samplers (render and rig) apply it.
- IK chain lengths, look-at, hit boxes, crouch/lean body IK and anything that reads joint matrices therefore follow the customized proportions.
- `headHeightMeters` / `headForwardMeters` are re-measured from the adapted `head` joint, so the first-person and VR eye point follows the body.
- Clearing the morphs restores the original rig exactly. The hair crop never moves the skeleton.
- The adaptation runs on every client and the server from the replicated morph values; no geometry is sent.
- Developer API `game.state` with `appearance` lists `adaptedSkeletonParts` and `headHeightMeters`.
- Verified by `CreationEngineHumanMorphSkeletonSmoke`, which also checks that 200000 re-adaptations leave the process working set flat (under 8 MB growth).
- `engine_character_part_names(entity: i64) -> String` (`;`-separated mesh node names)

## 5. Tracked Arms & Hands (VR)

In VR the body's own arms reach for the controllers. `scene::BodyHand` (two per `BodyPose`, left then right) holds a world wrist target, the hand's `along` (wrist to knuckles) and `palm` (out of the palm) directions, and `trigger` / `grip` finger curl. `Character/TrackedBody.h` fills them from tracking for every viewer:

- `BodyHandFromGrip`: OpenXR grip pose, `-Z` along the closed fist, `+X` out of the left palm and into the right one. The wrist sits 8 cm behind the grip centre and 2 cm toward the back of the hand (`kGripToWristLeft`, mirrored for the right hand). A controller with no grip pose falls back to its aim pose.
- `PoseBodyFromTracking`: head, look, facing and both hands from one `engine::vr::Tracking`, with an offset for tracking relative to a player's feet. The local player's VR body uses it with live trigger/grip (`GameplayVr::handCurls`).
- `PoseOtherBodies`: other players' bodies follow their replicated tracking (`replicateTracking`), head drawn. On a peer it reads the `vr_players` rows (`GameplayClient::ObservedVrPlayers`); on the host it reads `WorldSession::RemoteTracking`. A body with no fresh row stops following. Finger curl (`Tracking::curl`, `{ trigger, grip }` per hand, 0..1) rides in the tracking message as hundredths (`leftCurl` / `rightCurl`; out-of-range values are clamped on send and refused on receive), so remote hands close like the owner's. Verified by `CreationEngineTrackingProtocolSmoke`.

After crouch, lean and look, `ApplyBodyPose` solves each active hand (joints by the humanoid names with `_l` / `_r`):

- **Clavicle**: lifts toward reaches past 80% of the arm's length, up to 25 degrees at 120%.
- **Arm**: `upperarm`, `lowerarm`, `hand` two-bone solve on the current (morph-adapted) bone lengths, elbow down, out and a little back. Out-of-reach targets get a straight arm pointing at them; bones never stretch.
- **Hand**: turns so its bind wrist-to-knuckle axis (`middle_01`, else `index_01` / `ring_01`, else the forearm) meets `along` and its bind palm (down in a T or A pose) meets `palm`.
- **Forearm twist**: `lowerarm_twist_01` takes half the wrist roll about the forearm.
- **Fingers**: `index_01..03` curl from `trigger`; `middle`, `ring`, `pinky` from `grip`; `thumb` from 60% of the larger.
- `armsSolved` counts the hands reached. While it is non-zero the local viewer's stand-in gloves (`ViewportComponent::SetBodyHands`) are not drawn. A rig without the arm joints solves nothing and keeps the gloves.
- Developer API `game.state` lists `bodyPose.armsSolved` and `leftHand` / `rightHand` (`active`, `reachError`, `trigger`, `grip`).
- Verified by `CreationEngineBodyArmsSmoke` on a Y-up and a Z-up rig.

## 6. Body calibration, tracking guard and remote smoothing (VR)

- **Physical-height calibration** (`BodyCalibration`, `Character/TrackedBody.h`): the body's head target follows the player's crouch in proportion. With the player's standing eye height `standingEye` (from the VR rig's configured height minus 0.1 m) and the avatar's eye height `avatarEye`, a player at half the standing height puts the avatar at half its own; a rise above standing lifts the body by the same amount. The headset pose is never moved; only the body's target changes. Without a calibration the body follows the tracked eyes unchanged.
- **Tracking guard** (`TrackingGuard`, owned by `GameplayVr`, read through `GameplayVr::bodyTracking()`): a head or hand that jumps further than 20 / 40 m/s allows in one frame, or reports a non-finite pose, keeps its last good pose; a head that stays lost for more than 0.5 s drops the body (the desktop body takes over). Interaction (`tracking()`) is unaffected.
- **Remote smoothing** (`SmoothTracking`, `RemoteTrackingState` on each remote body): replicated samples are eased in (time constant 60 ms; orientations by shortest-path normalized lerp; a move over 3 m snaps) instead of stepping the body at the replication rate.
- Verified by `CreationEngineBodyArmsSmoke`.

## 4a. Morph catalogue (data-driven body controls)

`Character/MorphCatalogue.h`: any number of named modifiers, each with a range, a neutral value and a `positive` and a `negative` sparse vertex-delta target. A profile (modifier id to value) is normalized (unknown ids dropped, values clamped, at most 256 entries), keyed (`ProfileKey`: catalogue identity plus the non-neutral values, for caches and replicated appearance), and applied to a rest mesh on the CPU. `MorphLandmark` gives joints positions from rest-mesh vertices so the skeleton adaptation of �4 can follow any catalogue body. `MorphMeshCache` keeps at most N morphed meshes. Not yet connected to the renderer or to the saved character state: the shader path above still serves the fixed built-in sliders.

## 4b. Clothing proxy fitting

`Character/ClothingFit.h`: a garment vertex is bound to three body vertices (barycentric weights) plus an offset scaled per axis by the morphed/rest body size, so the garment follows the morphed body and keeps its standoff from the skin. `ValidateProxy` and `FitProxy` count and skip bad bindings. Not yet connected to garment assets (no proxy loader) or to skinning.
- Verified by `CreationEngineMorphCatalogueSmoke`, including a bounded-memory run (200000 morph, cache and fit cycles).

## 4c. Catalogue and proxy garment integration

**Viewport mesh decision.** A body part matched by a catalogue (`part` pattern vs the node name) draws a CPU-morphed copy of its rest mesh: positions from `MorphCatalogue::Apply`, normals recomputed, staged as an ordinary `Mesh` (same route garments use). No shader or renderer change. The rest mesh is kept in the runtime `MorphCatalogueBody` for exact restore; morphed position arrays are cached by profile+part in a bounded `MorphMeshCache` (16 entries). The 9 legacy sliders keep their shader path; a part with a catalogue profile is not also given the shader morph.

**State.** Replicated appearance key `morphProfile` = `id=value,id=value` (validated by `ParseProfileText`: ids of letters/digits/`_.-` up to 64 chars, finite values, max 256 entries, 8192 chars). Set with `SetCharacterMorphProfile`. Catalogues are installed with `InstallMorphCatalogue` and parsed from JSON by `ParseMorphCatalogue` (`part`, `targets`, `modifiers`, `landmarks`).

**Skeleton.** Joints follow catalogue `landmarks` (mean of listed vertices); joints without one inherit the parent's delta. Applied through `AdaptSkeletonToMeshDeltas`.

**Garments.** A garment layer may carry an inline `proxy` object (`body`, `vertices[{position,normal,uv,bind,weights,offset}]`, `indices`, optional `scale`). It is fitted with `ClothingFit` against the morphed body and skinned by blending bone weights of the three bound body vertices (top 4), so it deforms with the adapted skeleton. A profile change rebuilds garments.

**Limits.** Only a part's first mesh surface is morphed (multi-section parts are not). No VFS/game-data loader or scripting ABI yet; catalogues/proxies are installed from C++.

**Loading and scripting (4d).** FRust: `engine_character_set_morph_profile(entity, "id=value,...") -> bool`; `engine_content_load_morph_catalogue(name) -> bool` and `engine_content_load_proxy_garment(name) -> bool` read the named game content document (the same provider as `engine_content_text`), parse, validate and install it (proxies are kept in a bounded library of 64). A garment layer's `proxy` may be an object or the name of a loaded proxy; load it before setting the garments (clients load the same names). Multi-surface parts (`MeshRenderer.sections`) are morphed as one: catalogue vertex indices address the first surface, then each section in order. Normals are averaged across vertices that share a position, so UV seams do not show a lighting step.
