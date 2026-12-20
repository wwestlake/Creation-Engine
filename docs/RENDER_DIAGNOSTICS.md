# Render and stall diagnostics

Optional instrumentation for tracking down GPU driver timeouts (TDR) and editor stalls. **Disabled by default**: with the
environment variable unset the only cost is one boolean read at each hook.

## Enabling

Set `DJEHUTI_RENDER_DIAG` to a directory before launching the Engine (editor, player or server):

```powershell
$env:DJEHUTI_RENDER_DIAG = 'D:\path\to\diag-output'
```

Nothing else changes. Output goes to that directory:

| Output | Content |
| --- | --- |
| `render_diag.jsonl` | One JSON object per line, appended and flushed to disk (`FlushFileBuffers`) before the call returns, so the file survives a driver reset or a killed process. |
| `glsl/<hash>_<program>.vert` / `.frag` | The exact composed GLSL of every shader program built (includes resolved, defines and the material graph source injected), as the driver received it. |

Every record carries `t` (ms since process start), `wall` (ISO time, to line up with the Windows event log), `thread`, `cat`.

## Records

| `cat` | Meaning |
| --- | --- |
| `gl-context` | Vendor, renderer, version, and whether KHR_debug, GPU timestamps and `GL_ATI_meminfo` are available. |
| `gl-debug` | A KHR_debug message (source, type, id, severity, text). Notifications are skipped. |
| `lap` | CPU time of a render section (`frame setup`, `scene preparation`, `shadows`, `sky and meshes`, `post-processing`, `overlays, UI, capture and submit`) plus the draw calls and triangles issued during it. Logged for the first 120 frames, every 30th frame, and any section over 8 ms. |
| `gpu` | The same sections' **GPU** time, from asynchronous `GL_TIMESTAMP` queries read back on a later frame (no `glFinish`, no added synchronisation). Logged under the same sampling rule, or when a section takes over 8 ms of GPU time. |
| `gpu-memory` | Free GPU memory per pool (AMD `GL_ATI_meminfo`, KB; negative means the driver is over-committed), texture upload count and bytes, draw-call total, shader cache hits, and live bytes per allocation kind (`buffer`, `buffer-stream`, `render-target`, `shadow-map`); every 2 s. |
| `gpu-alloc` | A single GPU allocation or free of 1 MB or more (kind, bytes, running total, detail such as shadow-map resolution). |
| `shader-link` | A program was composed, compiled and linked: cache key, dump path, source line counts, texture-sample and loop counts in the fragment source, compose + link milliseconds. |
| `texture-upload` | A compressed texture went to the GPU (format, levels, bytes). |
| `block` | A scope that blocked a thread: `RunOnGLThread blocking wait`, `glReadPixels (frame capture, synchronous)`, `glTexImage2D upload`, `ResolveProjectAssets`, `ResolveMaterialAssets`, `LoadMaterialLibrary`, `SaveActiveScene`, `PublishFrameSnapshot`, `developer scene command`, `texture derivative save + manifest commit`. Has `ms`, `thread` and a `detail`. Short ones are skipped (thresholds are per hook). |

## Reading a capture

* Correlate `wall` with the Windows System log (`Display` event 4101, `amdwddmg`).
* The last `lap`/`gpu` records before the file stops show what the editor was doing when the driver reset; `gpu-memory`
  shows whether VRAM was exhausted.
* `block` records on the `thread` that is the UI thread show stalls; the same thread id in `lap` records is the GL thread.

## Adding a hook

Include `Diagnostics/RenderDiagnostics.h` (header-only) and use `RenderDiagnostics::ScopedBlock`, `Instance().Event(...)` or
`Instance().CountDraw(...)`. Hooks must stay free when disabled: check `RenderDiagnostics::Enabled()` before any expensive
argument is built.

## Tests

`creation_engine_render_diagnostics_enabled` and `creation_engine_render_diagnostics_disabled` (`tests/RenderDiagnosticsSmoke.cpp`):
off by default and writes nothing; on, each record is one valid JSON line, shader dumps are readable, and blocks below
their threshold are not logged.

## Dumping the GLSL of material graphs offline

`CreationEngineMaterialGlslDump <graphDir> <outDir>` (`tests/MaterialGlslDump.cpp`) reads every `.frgraph` or stored `.material` document in
a directory, compiles it, composes the exact host vertex and fragment shaders around it, and writes `<name>.vert`, `<name>.frag`,
the generated material part, and `usage_summary.json` (line counts, texture calls, bindings, loops). It needs no window or GL context.
