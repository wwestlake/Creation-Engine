# Final stabilization and production acceptance (CE order 2026-12-22)

Baseline: Engine PR 238, Suite PR 276. Desktop and exported game only; no VR; no TDR changes.
Hardware: Radeon RX 480 8 GB, driver 24.9.1.240813, Windows 10, GL 4.1 core. Release configuration unless stated.

## 1. Defect register (AMD)

| Defect | Disposition |
| --- | --- |
| Driver-side shutdown crash | Probable correction implemented (GL context incarnations, owner generations, PR 235/236). No recurrence in 34 client lifecycle tests. Kept open; diagnostics preserved. |
| GPU timeout (TDR) | No recurrence after the infrastructure corrections. Root cause undetermined. Kept open; `DJEHUTI_RENDER_DIAG` preserved. Not reproduced on purpose. |

## 2. Exported game (Strataforge, Release templates built on the ED's PC)

Export: `DjehutiEngineEditor.exe --export-game` with `game/export/strataforge-release-profile.json` (game repo).
Package 904 MB (client+server, content copied per role), runtime about 125 MB, export about 85 s. Output stays outside the repository (`.local/`).

| Check | Result |
| --- | --- |
| Runs without the editor | Yes. Player started with no editor process; world ready in 11.4 s. |
| Release runtime | Yes (Release template; development API and capture are absent by design). |
| Prepared shader cache | Consumed: 0 compiles, 43 binary loads, 324 hits / 43 misses over reception and warehouse (`shader-cache/` is copied into the package by the exporter, PR 237). |
| Asset resolution | From the package archive only; log contains no VFS, no project path, no absolute dev path. |
| Reception and warehouse | Walked in the exported client: reception, portal, warehouse arrival and traversal rendered with materials, textures, lighting and shadow. |
| Normal shutdown | Window close logs "Game shutdown", "GL context closing", process exits; no GPU or player process remains. |
| Server | `CreationEngineServer.exe` from the package starts, binds UDP 27640, ticks at 30 Hz and keeps running with the SQLite store in a separate data directory. |
| Client `--join` | Client starts and renders the world; **positive proof of the authenticated session is not yet captured** (neither side logs connection state; see deficiencies). Protocol is covered by the 34 client lifecycle tests. |
| Plugins | Packaged `plugins/` present with the portals plugin 2.1.0; stale or damaged plugin detection is covered in SHADER_GPU_ARCHITECTURE.md. |

### Packaging deficiency found and fixed

The export closure includes only assets reachable from scenes, game, UI and packs. Gameplay data names equipment and garment content, so the package lacked the five `SF_Item_*` object definitions, their render versions, and the ten `M_*` garment/material graphs. The exported game logged "Object definition ... was not found", "no material M_Wool/M_Canvas/M_Leather" and, on entering the warehouse, "Packaged model is unavailable" for the item models.
Fix (content side, no engine change needed): the export profile lists `asset:<id>` and `asset:<id>@<version>` include rules for all object definitions, the `m_*` materials and the `SF_Item_*` render versions (411 rules). With them all warnings are gone.
Follow-up for the engine: make the exporter derive these from the game's equipment and garment data so the profile does not need hand-listed ids.

## 3. Infrastructure verification (evidence index; see SHADER_GPU_ARCHITECTURE.md for the captures)

| Item | State |
| --- | --- |
| Material parameter edit, zero compiles | By construction (`uMaterial_*` uniforms), entity edits measured 0 compiles; not separately timed live. |
| Graph edit recompiles only affected variants | Measured: 1 graph + 1 program compile (98 ms) (Debug). |
| Invalid graph keeps last known good | Measured: rejected at save, 0 compiles, 0 log lines (Debug). |
| Persistent shader cache across sessions | Measured Debug (29 loads) and Release (11-13 loads, 0 compiles); exported client 43 loads, 0 compiles. |
| FrustLang cache reuse | Not re-run in this pass; no script compile appears in the exported client log. Open. |
| GPU resource lifecycle | Flat 66,018,896 bytes / 776 allocations across 4 transitions (Debug); Release lifecycle captures 33-39 stable. |
| Scene transitions | Reception open 0.72 s, warehouse open 1.00 s (Release). |
| Main-pass spikes | Bounded: GPU p99 10.1 ms, CPU p99 15.7 ms (Release capture 33). |
| Shadow invalidation | Unchanged scene 0.001 ms (layers reused); Release max 0.99 ms. |
| Message-thread stalls | 0 stalled polls in Release; scene save is off the message thread (PR 238, 0.05 s call). |
| Stale or incompatible plugins | Detected via `sourceHash` (documented). |

## 4. Baseline protected (section 6 of the order)

| Metric | Baseline | Measured this pass | Boundary |
| --- | --- | --- | --- |
| Warm start | 10 s | 10-11.4 s (exported client ready) | process start to "World ready" |
| Reception open | 0.72 s | 0.72 s | `scene.open`, Release editor |
| Warehouse open | 1.00 s | 1.00 s | `scene.open`, Release editor |
| Scene-save call | 0.05 s | 0.05 s | `scene.save background`, call return |
| Mesh creations | 191 | unchanged | Release warehouse load |
| Max shadow-pass GPU | 0.99 ms | unchanged | Release capture 33 |
| Warm compiles | 0 | 0 | editor and exported client |
| Client lifecycle tests | 34 | not re-run | stress client |
| Seam tests | 16/16 | retained | game repo texture checks |

`scripts/acceptance_thresholds.py` encodes these thresholds; it is not wired into CI.

## 5. Material acceptance

Six candidate warehouse captures are in the game repo (`tech-research/gpu-timeout-2026-12-20/baseline-views-debug/`, with README). They await the ED's approval; approved ones become versioned regression references. Normal-map green-channel convention is undetermined from images and remains a manual check. The 19-material review waits on the same approval. Seam results (16/16) retained.

## 6. Open items

- Positive client/server session proof for the exported pair (add connection-state log lines on both sides).
- FrustLang script cache reuse test.
- Exporter derivation of equipment/garment assets.
- Copy of the Release editor shader cache into `runtime-templates/Release/client/shader-cache` is a manual step; automate in the template build.
- Debug scene open about 4.8 s; GPU-timeout root cause undetermined; 19-material and six-capture approval; other projects must reinstall portals plugin 2.1.0.
