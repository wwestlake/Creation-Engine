# Djehuti Engine: consolidated report on the CE order "Engine Completion and Capability Verification"

Order of 2026-12-09, Steps 0 to 10. Report date 2026-12-13. Baseline: `ENGINE_REQUIREMENTS_BASELINE_2026-12-10.md`
(workspace root), which holds the per-step evidence. This report reconciles every baseline ID (rule P2).

**Nothing in this report is ACCEPTED.** Only the reviewer marks a requirement accepted (rule P1, section 6). Under rule P3 the
Engine is **not complete**: the open IDs are listed first, below. "Verified" here means shown working in the launched editor,
its game client, the Player or the dedicated server, driven through the Developer API, with evidence in the baseline. It does
not mean accepted.

Status words: **Verified** (shown working in the running program this order), **Partial** (some shown working, the missing
part named), **Not done** (no implementation), **Unverified** (code exists from before this order; not exercised in this
order), **Diverges** (needs a CE decision).

## Step 10 summary

- First Release builds of the editor, Player, dedicated server and runtime templates (2e5e904): all link.
- Release frame rates were measured in the game launched from the editor, and the packaged Player was run in Release and Debug.
- The packaged dedicated server was run with two packaged clients and the simulated headset.
- Three integration defects were found and are **not fixed**: the dedicated server refuses players in the Reception unless
  region streaming is on, the Debug Player crashes when it leaves a server session, and remote players get no character in
  the Reception. They are listed in 1.1 under C-9.
- The physical headset, a clean Windows PC and an older-GPU PC were not tested.

## 1. Open items (everything not verified or not done)

### 1.1 Baseline IDs still open

| ID | What is missing |
|---|---|
| O-2.1-a | Production accounts and Steam identity (development credentials only). Not worked in this order. |
| O-2.1-b, O-6.3-b | Content-layer version is checked on connect (item 19). Package patch version beyond layers: not checked. |
| O-2.1-c..g | Connection registry, timeouts, reconnect and catch-up, multiple worlds: not exercised in this order (Unverified). |
| O-2.2-a,c,d,e | Input validation, server physics, constraints, rule graphs: used by every step, never given a scenario of their own (Unverified). |
| O-2.2-b | Server-side hit detection on animated characters: hit boxes exist only on clients (server does not pose skeletons). |
| O-2.3, O-2.4-a,b,d, O-2.5-a..d | Not exercised as scenarios in this order (Unverified). |
| O-2.4-c / N-N2 | Prediction covers horizontal walking only; no jumps, falls or VR; slight overshoot; one untraced snap in 15 min; no real network test. |
| O-3.1-a | Rendering feature set is much larger now, but missing: point-light shadows, auto exposure, depth of field, motion blur, LUTs, IBL/reflection probes (N-R11), soft and lit particles. |
| O-3.1-b | Parallel views have no near plane. Mouse/keyboard path not used on screen. |
| O-3.1-c, O-3.2-a,b,d,e | Unverified (not given scenarios). |
| O-3.2-c | Object snap not done (grid and surface snap done). |
| O-3.3-a,b / O-4.1-c | Visual control-flow graphs: saved event graphs do not compile (shared/ NodeSystem exec-pin type defect). |
| O-3.3-c | Editor cannot play the demo scene (no Possession Spawn); game client from the editor is used instead. |
| O-3.4-a | Diverges: docked panels, not viewport overlays. CE decision still open. |
| O-3.4-b,c, O-3.5-b | Unverified. |
| O-3.5-a / O-4.1-g | Live patching works (item 21). Editor memory grows about 70 KB per patch; Pod save-to-effect 1.3-2.4 s untraced. |
| O-3.5-c | Undo verified through the Developer API only; on-screen mouse/keyboard path not exercised; terrain edits not in history. |
| O-4.1-a / O-4.5-a | Animation and audio node domains: NOT DONE. Blocked by two shared/ NodeSystem defects (baseline item 22). |
| O-4.1-b,d,e,f | Unverified (sub-graphs O-4.1-e never located). |
| O-4.2-a / N-A1 | Blend trees, layers and FRust state machines done; no 2D blend spaces; no graphical state-machine or blend-tree editor. |
| O-4.2-b / N-A2 | No IK joint limits beyond look-at, no full-body IK, no root motion from layers. |
| O-4.2-c | No curve or easing nodes. |
| O-4.2-e, O-4.3-a..e, O-4.4-a..d,f | Unverified as scenarios (materials used throughout; material-graph Opacity output and runtime textures in material slots not shown). |
| O-4.4-e | Event graphs cannot call animation or audio graphs (no such domains). |
| O-4.5-b | Animation events do not play sounds by themselves (a plugin does). |
| O-4.5-d | Executive Director listening test not done. |
| O-5.1-a..c | Tag browsing unverified. |
| O-5.2 / O-6.3-a | Content layers done; packaged Player and packaged server with layers built but not run; Content Layers panel not looked at. |
| O-5.3-a | Unverified as a scenario. |
| O-5.3-b | BC1 only; no BC5/BC7/ASTC; no mesh optimisation; glTF-embedded textures not compressed. |
| O-5.3-c | Texture streaming done; mesh streaming not done; budget holds not exercised. |
| O-5.3-d | Report done; usedBy for kit textures unchecked. |
| O-6.1-a..d, O-6.2-a..c | Export, Player and server export run in section 2 (same content id from Debug and Release exports). Open: the C-9 defects, incremental builds unexercised, byte-for-byte reproducibility unverified. |
| O-7-a / C-10 | Release measured (section 3): 97-135 fps on an older PC. Open: packaged Player frame rate, headset, heavier scenes, long Release memory run, Release Image Graph compile time. |
| O-7-b,c | VFS service still required. |
| O-8-a | Live animation state is in inspect; live node values are not. |
| O-8-d | Unverified. |
| C-3 | Haptics verified in the simulated headset only. Real headset test belongs to the Executive Director. |
| C-6 | Impact sound heard only as a mixer level (no listening test); character-controller contacts make no impact data; held-hand haptics pulse both hands; large-world origin not applied to contacts; no friction or restitution by material pair. |
| C-8 | Desktop and VR controls: VR checked only in the simulated headset in this order. Headset test open. |
| C-9 | Step 10 defects, not fixed: (1) a dedicated server without region streaming refuses every player in the Reception scene with "synchronization_failed", because the first full keyframe of the scene is over the 64 KB packet limit (`maximumPacketBytes`; non-spatial keyframes are sent as one message). With `--region-size 32 --stream-radius 1` the same client joins. (2) The Debug packaged Player crashes (0xC0000005) when it closes after a remote session; seen 3 times, both after a refusal and after an active session. (3) A remote player in the Reception has no controlled entity (`entity` empty), so it sees a fixed view. A Release Player's join cannot be observed: Release packages refuse diagnostics. Not run on a clean Windows PC. |
| N-R1 | No soft particles, lit sprites, multi-key curves, GPU simulation, local-space or dynamic-convex collision. |
| N-R2 | No point-light (cube) shadows. |
| N-R5 | No auto exposure, depth of field, motion blur, LUTs. Shadow and post settings are not saved with the scene. |
| N-R6 | No normal-mapped decals, no per-surface "receives decals" switch. |
| N-R7 | Lakes have no basin walls; volumes are axis-aligned only. Hydrology simulation not done. |
| N-R8 | No rain or wind sounds, wet surfaces, lightning or cloud shadows. Scene sky, time of day and sun not saved with the scene or sent to clients. |
| N-R9 / N-R10 | No terrain-following copies, no frustum culling for scatter; far model not checked separately; general mesh LOD for props and characters not done. |
| N-R11 | Image-based lighting and reflection probes: NOT DONE. |
| N-P1, N-P2, N-P3 | Ragdolls, vehicles, destruction: NOT DONE. |
| N-AI1 | Single tile only; no off-mesh links, area costs, tiled meshes, dynamic obstacles, crowds, editor view, client queries. |
| N-AI2 | Agent behaviour framework: NOT DONE. |
| N-I1 | No physical controller test; XInput only, one controller, no rumble. |
| N-I2 | Runtime rebinding: partial (input presets, bindings window); not worked in this order. |
| N-I3 | Steam integration: not worked in this order. |
| N-U1 | Material acoustic transmission checked by unit test only; values not tuned by ear. |
| N-U2 | Music has no Suite authoring path (Station has no external API); playback verified with a generated tone file. |
| N-U3 | Voice chat: NOT DONE. |
| N-U4 | No string table editor UI, language not kept between runs, no right-to-left, plurals or number formats, no gameplay-script text lookup. |
| N-U5 | Video playback: NOT DONE. |
| N-U6 | Cinematics editor UI and export: NOT DONE. |
| N-N1 | Encrypted transport: NOT DONE. |
| N-N3 | Replay/recording: NOT DONE. |
| N-T2 | Crash reporting with dumps: NOT DONE. |

### 1.2 Defects and deficiencies outside the Engine (reported, not worked around)

- shared/NodeSystem: animation-domain value nodes do not compile; saved event graphs fail validation (exec pin read as Float).
- FrustLang: `a > b || c > d` does not parse (CE item M-c).
- FrustPluginRuntime: one process-wide lock; a first Image Graph compile (about 50 s Debug) stalls plugin calls.
- Djehuti Station has no external API (no sound or music through the Suite pipeline without someone at the desktop).
- Djehuti Texture: no image-graph param tool; single-prefix change (PR 37) built but not run.
- Djehuti Movie shows about 25 "Invalid data" warnings when it opens the Engine's 3D assets.
- No way to delete a Pod from a project (two Step 21 test Pods remain in VRGame).

### 1.3 Engine test targets that do not link

- CreationEngineFrustPluginSmoke and CreationEngineObjectBehaviorSmoke: 21 unresolved ce::animation symbols (source lists lack
  the animation sources).

## 2. Integration pass (Step 10)

Builds (Release, `--parallel 1`, head 2e5e904): editor (first Release build of this checkout), CreationEngineServer,
CreationEnginePlayer and CreationEngineDistributionTemplates: all exit 0. The Debug runtime templates were restaged (they dated
from 2026-12-09). Logs: `build/step10-release-*.log`.

| Check | Result |
|---|---|
| Export, Release combined package (Reception, VRGame), editor CLI | OK in 20 s, 122 resources, 226 MB, client and server folders. A Release profile with diagnostics on is refused ("Developer diagnostics require a Debug export"), as designed. |
| Export, Debug combined package | OK in 21 s. Same content id as the Release package (a7df9779...). |
| Release Player, `--play --world reception` | Ran 73 s. "World ready in 2437 ms"; no resolver or error lines; working set 203-226 MB after load; closed cleanly (exit 0). Frame rate not readable: Release builds compile the diagnostics out. |
| Debug Player, same | "World ready in 9915 ms"; 157 objects drawn; 126-134 fps; capture shows the Reception room and the welcome panel; closed by stop file (exit 0). |
| Release packaged server, no region streaming, Debug Player joins | Server ran at 30 Hz and stopped cleanly (checkpoint 14 ms). Player **refused: synchronization_failed** (keyframe over 64 KB). Defect. |
| Same, a build-tree server console client with authored data | Refused: "The server's game content does not match this client. The other side runs a different application." Correct compatibility check. |
| Release packaged server with `--region-size 32 --stream-radius 1`, Release Player and Debug Player | Debug Player **active**, tick 3588, base 31, Reception drawn from the streamed cells (capture). No controlled entity (defect 3). The Release Player stayed running for 2 minutes; its join could not be observed (no diagnostics in Release). Server stopped cleanly, 14 regions in the last checkpoint. |
| Debug Player closing after a remote session | **Crash 0xC0000005**, 3 of 3 runs. Defect. |
| Simulated headset, Release editor (`DJEHUTI_DEV_VR_FIXTURE`) | Game client in VR: session running, head tracked, 2 eye passes a frame (512x512 software eyes), 1535 frames, 1 missed; Feature Demos 127 fps, Reception 134 fps. Not a headset measurement. |
| Physical headset | Not run (Executive Director). |

Scripts and raw results: `D:\Temp\claude\s69614888390\scratchpad` (`perf10.py`, `pkg10.py`, `export10.ps1`, `perf10-*.json`,
`pkg10-*.json`).

## 3. Release-build performance (Step 10, C-10, O-7-a)

PC: Intel Core i5-6500 (4 cores, 2015), AMD Radeon RX 480 (2016), 16 GB, 1920x1080. This PC is older than the
"about 3 years old" target in O-7-a. Game client window 1280x720, post-processing and shadows at their defaults.
The editor and its game client run in one process; the numbers are per window, from `game.client.inspect` `performance`,
over 60 s, sampled every 5 s.

| Scene | Build | Client fps mean (min) | Frame ms p99 | Render CPU ms | Simulation ms | Editor viewport fps | Scene open |
|---|---|---|---|---|---|---|---|
| Engine Feature Demos | Release | 97.5 (95.3) | 18.4 | 0.50 | 0.50 | 142 | 0.31 s |
| Engine Feature Demos | Debug | 61.7 (59.9) | 23.0 | 3.01 | 4.52 | 139 | 1.49 s |
| Strataforge Reception | Release | 135.2 (132.4) | 16.9 | 1.21 | 1.56 | 144 | 1.29 s |
| Strataforge Reception | Debug | 73.9 (71.1) | 41.5 | 4.08 | 21.47 | 142 | 1.91 s |

Release render frame (Reception, 1581 frames): 1.26 ms CPU on average, 4.78 ms worst; 126 draw calls, 157 objects, 31 instanced
draws; shadows 0.39 ms, post 0.03 ms. With render CPU near 1 ms and a frame near 7-10 ms, both scenes are limited by the GPU.
Memory (editor process with client): Release working set 348-367 MB, private 804-817 MB; Debug 417-439 MB working set.
Packaged Player load: Release 2.4 s, Debug 9.9 s.

Not measured: Release frame rate of the packaged Player (diagnostics compiled out); a physical headset; a heavier scene
(the largest here draws 157 objects); a long Release bounded-memory run; the first Image Graph compile in Release (Step 6 asked
for it); a PC that matches the target exactly.

## 4. What was built and verified in this order (by step)

Full evidence, captures and commits are in the baseline progress log and close-outs.

| Step | Baseline IDs | Verified in the running Engine |
|---|---|---|
| 0 | C-8, C-9 | Controls files preserved; controls and exported-package fix. |
| 1 | C-7, C-1, perf readout | Transient server events with typed arguments; vertex colours from glTF; fps/frame/memory readout in inspect. |
| 2 | N-R2, N-R3, N-R4, N-R5 | Transparency pass (4 blend modes, sorted), spot lights (16 ranked), sun cascades + spot shadows with PCF, HDR post (SSAO, bloom, tonemap, grading, FXAA) in editor, client and both VR eyes. |
| 3 | N-R1, N-R6, O-3.1-d | Particle emitters with editor live preview, FRust and server control, late-join replication, collision, mesh particles; decals with FRust control. |
| 4 | C-3, C-4, C-5, C-6 | Collider materials, Jolt contacts to FRust (`on_impact`), Impact Response (particles, marks, haptics), runtime impact marks, gameplay haptics (simulated headset). |
| 5 | O-4.5-c, N-U1, N-U2 | Per-voice filters, occlusion, Doppler, reverb, streaming, capture; Audio Emitter and Audio Zone. |
| 6 | C-2, N-R7, N-R8, N-R9, N-R10, wall occlusion | Runtime textures (pixels, Image Graph); wall occlusion; vegetation with wind and LOD; water, volumes, underwater, weather; all six CE volume checks passed. |
| 7 | O-4.2-a,b,d, N-A1..3 | AnimationRig: layers and masks, 1D blend trees, events, IK chains, look-at, hit boxes; FRust state machine example; 7 of 7 checks passed. |
| 8 | O-5.3-b,c,d | BC1 compression at import, texture streaming with eviction, assets.report. |
| 9 | O-5.2, O-6.3, O-2.2-f, O-2.4-c, O-3.5-c, O-4.1-g, O-2.5-e, O-3.1-b, O-3.2-c, O-8-b, O-8-c, N-AI1, N-I1, N-U4 | Single-prefix asset references; content layers and mods; anti-cheat hook; client prediction; undo coverage; live patching in editor and server; frame-selected, parallel views, surface snap, profiler detail, graph trace; navigation mesh; XInput gamepad backend; localization. |
| 10 | C-9, C-10, O-7-a | See sections 2 and 3. |

## 5. Waiting on the Executive Director

- Acceptance review of every Verified item (section 6 of the baseline: observed by the Executive Director or a reviewer).
- Physical headset test (C-3, C-8, VR movement and haptics, VR rendering of the Step 2-6 features).
- Listening test (Step 5 audio, impact sounds).
- Decisions: O-3.4-a divergence; which NEW items are kept; P1-P7.
