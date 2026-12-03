# Cinematic Production System — audit (CIN-00) and foundation (CIN-01)

Source plan: "Djehuti Engine — Cinematic Production System — UE4.27 Feature Survey and Development Plan v0.1" (2 Dec 2026).
Order 005 Phase 8 asked for the CIN work packages; this records what exists, what was built, and what is not built.

## CIN-00 audit: traceability matrix (state on branch `feat/order-005-engine-completion`)

| Capability | State | Evidence |
| --- | --- | --- |
| Single-frame capture of the main viewport to PNG | **Implemented, verified** (single frame, synchronous `glReadPixels`) | `ViewportComponent::CaptureFrame` (`Source/Render/ViewportComponent.cpp`), used by `PlayerMain.cpp` and `Terrain/TerrainDemo.cpp` (TerrainDemo screenshots) |
| Video encoding / movie output | **Missing** — no encoder, no frame queue, no audio mux | no codec dependency in `CMakeLists.txt` |
| Multiple cameras / camera render targets | **Missing** — one viewport camera; the only camera API is `SetDirectedCameraPose` (position + target) | `ViewportComponent.h` |
| Camera optics (focal length, DoF, exposure, shutter) | **Missing** | renderer has no DoF / exposure / motion blur |
| Sequence asset, evaluator, transport | **Built in this phase** (CIN-01) | `Source/Cinematics/Sequence.{h,cpp}`, `tests/SequenceSmoke.cpp` |
| Timeline editor UI | **Missing** (CIN-02) | — |
| Skeletal clip / blend tracks | Partial: runtime has `engine_anim_*` clip/crossfade; no sequence track adapter | `docs/ANIMATION_MODEL.md` |
| FRust events from a sequence | **Built** (event track → queue, plugin polls `engine_client_sequence_poll`) | `ClientPresentation.cpp` |
| Physics / mechanical actuation from a sequence | Partial: joint servos exist (`engine_joint_servo`, Phase 7); no sequence track adapter yet | `docs/ORDER_005_PROGRESS.md` |
| Audio track | Partial: runtime mixer exists (Phase 6); no sequence track adapter | `Source/Audio/RuntimeMixer.*` |
| Take recording | **Missing** (CIN-05) | — |
| Creation Movie interchange | **Unknown / unverified** — no manifest writer; not assumed | — |

## CIN-01 as built

* **Asset**: `ce::cinematics::Sequence` — bindings → tracks → sections → keyed channels; stable string ids; integer tick time
  (24000 ticks/s, frame rate is display metadata); property, event, camera-cut and nested-sequence tracks; step / linear /
  Hermite-smooth interpolation with tangents; versioned JSON (`ToVar` / `FromVar`, future versions refused with a reason).
* **Validation**: duplicate or empty ids, inverted sections, unordered keys, cuts to missing bindings, missing nested sequences,
  nested cycles.
* **Evaluator**: `Evaluate(sequence, library, tick)` is a pure function (property writes in binding/track order with later-wins
  arbitration, active camera). `EventsCrossed(from, to)` fires each event once per crossing; seeking never fires events.
* **Player**: transport against an `Applier` interface (resolve / read / write / event), so the same sequence runs in the editor, a
  standalone game or a test: baseline capture on first write, end policies hold / restore / loop, seek, pause, missing-binding
  report (required missing → refuses to start; optional → skipped).
* **Runtime integration (client presentation)**: client plugins `engine_client_sequence_play(name, policy)`, `_stop`, `_playing`,
  `_poll`. Sequences come from `cinematics/<name>.sequence.json` under the game's code root. Targets: virtual cameras
  (`camera:<name>`), client decor (`decor:<handle>`), scene objects by instance id; properties `position.xyz`, `rotation.xyz`
  (radians), `scale.xyz`. A sequence with an active camera takes the player camera (`RemoteGameWindow` camera sink) — yaw about
  +Y, zero looks down −Z, positive pitch looks up. It directs presentation only: nothing it does is replicated or written to the
  authoritative world; machinery is commanded through events that a (server-authorised) FRust path acts on.
* **Verification**: `CreationEngineSequenceSmoke` (sampling, cuts, events, save/reload identity, validation, nesting, cycles,
  player baseline/restore/hold/loop/seek/missing targets); `ObjectIntegration.py` (a client plugin plays `intro`, the probe sees the
  camera moving along its path and events queued).

## Not built (stated plainly)

CIN-02 timeline editor UI; CIN-03 optics (needs renderer support: DoF, exposure, shutter) and rails/cranes; CIN-04 skeletal /
physics / audio / material / light track adapters and spawn/lifetime; CIN-05 take recording; CIN-06 multi-camera render targets,
image-sequence / movie / audio export and the Creation Movie manifest (existing capture is one synchronous PNG of the player
viewport); CIN-07 integrated geology production; CIN-08 advanced production. Codec choice and licensing need a decision before
encoding work.
