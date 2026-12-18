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
- Verified by `CreationEngineHumanMorphSkeletonSmoke`.
- `engine_character_part_names(entity: i64) -> String` (`;`-separated mesh node names)
