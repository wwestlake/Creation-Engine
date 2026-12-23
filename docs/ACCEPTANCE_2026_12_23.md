# Acceptance 2026-12-23

Measured results for the 2026-12-23 order. Evidence: `D:\0000-VRGame\tech-research\acceptance-2026-12-23\`.

| Requirement | Result |
|---|---|
| Texture publishing (graph render, Surface Map UI save) | Pass. Defect found and fixed: a directX Surface Map normal published from a graph carried no `normal:` tag (Creation-Texture PR 44). Surface Map UI publishes 6 maps + texset metadata; normal tagged `normal:opengl`. |
| Leather graph in isolation | Pass. Normal unit length (1.000), z mean 0.97, OpenGL (corr +0.999 with height gradient); height/rough 16-bit single channel. Temp project deleted. |
| Normal-map before/after | Pass. Six warehouse views: 0 differing pixels with vs. without the 18 `normal:opengl` tags. Positive control (`normal:directx` on red_brick_normal): 90,747 of 429,088 pixels changed. |
| Mesh allocation baseline | Pass, doc corrected. 191 (library loaded, `graphCompiles`=90) and 247 (world ready) are two points of one load; both packages give identical values. `mesh_creations_library_load` added to `perf_baselines.json`. |
| Multiplayer avatar visibility | Pass: each client shows the other's avatar, no floating self-avatar. Finding: a disconnected player's avatar stays in the others' view (`WorldSession::Leave` keeps the entity by design). |
| Client lifecycle | 34/34 start/stop, exit 0, world-ready median 10.7 s, 0 application-error and 0 display events. |
| GPU across scene transitions (Release) | Tracked `buffer` flat, free VRAM flat. `buffer-stream` total grew per frame: a diagnostics accounting artefact, fixed in `Buffer::Upload` (delta accounting, per-kind release). After the fix, 8 scene opens (4 rounds reception/warehouse, Release editor): total tracked 162,966,584 B and 792 allocations constant every open, free VRAM flat (8,077,131-8,085,324 KB), open time 0.82-0.87 s. |
| Material seam/normal checks | 19 materials, 0 problems, 16/16 seams. |
