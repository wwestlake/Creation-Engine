# Shader packaging in the export (CE order 2026-12-22, section 4)

Linked GPU programs are cached as driver binaries (`shader-cache/*.glbin`, with `manifest.json` recording renderer and GL version). A packaged game that finds them starts with zero source compiles; without them it compiles from the portable sources in `shaders/`.

## Export behaviour

`Exporter` packages the client's `shader-cache/` from, in order:

1. the runtime template (`build/runtime-templates/Release/client/shader-cache`) when it has `.glbin` files;
2. otherwise the cache the exporting editor keeps beside its own executable, the programs prepared on this machine by `Scene.shadersPrepare` or by use.

No manual copy into the template is needed any more. `metadata/shader-cache.json` in the package records `source` (`template` or `editor`), the renderer and GL version the binaries belong to, binary count and bytes, any zero-length binaries skipped, and the number of portable shader sources shipped alongside.

The package manifest hashes every packaged file, so a package whose binaries were altered after export refuses to start ("Could not start game"): tampering is detected, not run.

## Safety when a binary does not suit the machine

Binaries are keyed by program text and driver; another GPU or driver misses the cache or fails to load a binary, and the runtime links from the portable sources and writes a fresh binary (controlled regeneration). Verified on the exported Strataforge client (`tech-research/export-multiplayer-2026-12-22/`, game repo):

| Case | World ready | Source compiles | Binary loads | Failures |
| --- | --- | --- | --- | --- |
| Intact cache (reception) | 11.0 s | 0 | 26 | 0 |
| 8 binaries replaced with truncated/garbage data (hashes refreshed) | 11.1 s | 1 | 25 | 0 |

## Regenerating

Open the project in the editor and run the dev API call `Scene.shadersPrepare` (or just open the scenes); the editor cache refills, and the next export packages it. Delete the editor's `shader-cache/` to discard obsolete binaries.

## FrustLang

Game plugins compile and load from the packaged source through the plugin runtime at start; the exported client log shows no script compile errors. The patch path (`patchModule`) reuses a loaded module when its source and every sibling it read are unchanged. A dedicated automated test of script cache reuse and dependency invalidation is not yet written (open item in the final report).
