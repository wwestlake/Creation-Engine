# Regression suite recovery (2026-12-31 order, Creation-Engine#281)

## The ten reported failures

| Test | Root cause | Correction |
|---|---|---|
| collection_ownership | The optimised JIT folds `malloc` + zeroing into `calloc`, which the test did not count, and removes an allocation that never escapes. | Test counts `calloc`; the deliberate leak escapes through a host function. |
| scalar_field_mesher | Chunks have closed onto shared face planes since 8820ba8, so "two halves equal the whole" no longer holds. Requirement changed; test was not updated. | Test asserts no duplicate triangles, no cracks, consistent winding. |
| volumetric_integration | About 110,000 script allocations per chunk went to the Debug CRT heap (59-62 ms against a 60 ms budget). The test also used an uninitialised vertex. | The script host binds `malloc/calloc/realloc/free` to the process heap (46-48 ms). Vertex is initialised. Budget unchanged. |
| asset_system_smoke | Used the developer's live storage root, and expected per-project folders that the single-container design does not create. | Each run gets its own storage root and service; asserts the project is listed and no folder is created. |
| services_smoke | Used the developer's live storage root. | Own storage root (`DJEHUTI_SUITE_CONFIG_DIR`, per-root service mutex names). Assertions unchanged. |
| project_handoff_multiprocess | Expected app registration, which is deliberately a no-op now, and raced the owner's start-up. | Pipe name passed to the owner; release request retried until acknowledged; asserts registration is not written. |
| runtime_parity_desktop | Compared live `performance` timings, added to diagnostics after the test was written. | Timings excluded from the state comparison; everything else still compared. |
| game_ui_desktop | `worldTextures` counted screen (HUD) panels as well as world panels. Engine defect. | Counts world panels only. |
| standalone_distribution | A client was treated as "loading" until an input arrived more than 4 s after a scene was sent. A player who quit within that window held their slot for 90 s. Engine defect. | Input carries the baseline the client has loaded; the silence limit returns to 6 s as soon as it matches. Protocol version 2. |
| terrain_demo | Terrain edits buried player B's spawn point; a capsule created inside the ground can never move. Engine defect. | The server lifts a buried character to the first standable height when it creates the capsule. |

## Two intermittent failures found by the full run

| Test | Root cause | Correction |
|---|---|---|
| render_diagnostics_enabled | Log records have been written by a background thread since 163ec0e; the test read the file immediately. | Test waits (bounded) for the writer; assertions unchanged. |
| vr_gameplay_desktop | One teleport step pressed and released without waiting for the press to be seen. | Waits for `teleportAiming`, as the earlier teleport step does. |

## Result

95 of 95 run tests pass. `openxr_runtime_smoke` skips without a headset. `vfs_largefile_smoke` remains disabled in CTest (an earlier request, to save 4-5 minutes per run) and is run directly.

## Known, not addressed here

- Editor start-up freeze with a cold storage service (#283): the service check and project reads now run off the window thread; longest freeze measured fell from 7.5 s to 2.8 s. The remaining 2.8 s is scene setup, which also happens warm.
- `creation_engine_spatial_streaming` can intermittently lose a client connection under a full run; cause not established.
- A terrain edit made on top of an already-joined player can still bury them.
- The live suite storage root holds `Cache`, `Models` and `Scratch` folders, against the single-container plan.
