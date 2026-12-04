# Building the engine

Build one named target, single core, below-normal priority, errors only:

```powershell
.\scripts\Build-Target.ps1 -Target CreationEngineEditor     # or CreationEnginePlayer, CreationEngineServer, CreationEngineSequenceSmoke ...
```

The full log goes to `build/logs/<target>.log`. **Never build `ALL_BUILD` / "all targets"**: about 80 programs, one hour, and it
buries the machine. `scripts/Build-EditorIncremental.ps1` still exists for the Editor alone.

## Why it is organised this way (2026-12-03)

* `creation_engine_shared_objects` (static library) holds the engine sources the **Editor and the Player share** (about 70 files:
  gameplay, runtime, scene, physics, render, FRust host...). They used to be compiled twice, once into each program. Now a change to
  a shared header recompiles those files once, and each program only relinks. Only four sources differ between the two programs
  (`ViewportComponent`, `RemoteGameWindow`, `GameClientWindow`, `OpenXRProvider` — they read `CE_STANDALONE_RUNTIME`), so those stay
  per-program. Measured after the change: touching `ClientPresentation.h` and rebuilding the Editor took 76 s; the Player
  recompiled one file and relinked.
* The library is linked normally (not whole-archive): the engine has no self-registering translation units. If one is ever added,
  it must be referenced explicitly or the linker will drop it.
* The library takes JUCE's include paths and definitions but is a **static** library, so JUCE's own module sources are not
  compiled into it. Each program still compiles JUCE's modules itself (about ten large files per JUCE program).

## Precompiled headers and linking (2026-12-03)

* `Source/EnginePch.h` is the precompiled header for the shared library, Editor, Player and Server (`target_precompile_headers`
  at the end of `CMakeLists.txt`). It holds **only stable headers**: standard library and JUCE module headers. Never add a
  project header that changes during development — an edit would rebuild the pch and then every file. The pch files live in
  the build tree and persist across incremental builds.
* JUCE's own module `.cpp` files skip the pch (they set per-module flags before their includes).
* Debug links use `/INCREMENTAL` (global) plus `/DEBUG:FASTLINK` on Editor, Player and Server. Nothing in the Debug link line
  disables incremental linking (no `/OPT:REF`, no LTO). A link is still slow when many static-library members change at once.
* Build only the target you need with `scripts/Build-Target.ps1`; it does not reconfigure unless CMake itself decides to.
  Re-run `cmake .` in `build/` only after editing a `CMakeLists.txt`.

## Known remaining costs (not fixed yet)

* The **server** still compiles its own copy of the shared sources (different definitions: no OpenGL, `JUCE_OPENGL3` unset).
* Several static libraries (`engine_material_assets`, `engine_deployment_common`) link `juce_core` publicly, so each compiles
  `juce_core.cpp` into itself as well. A shared JUCE-modules library would remove that and the per-program JUCE copies.
* Precompiled headers exist (see above); only stable headers may be added.
* The other applications in the suite have their own build setups and have not been reviewed.

## Installer

See `docs/INSTALLER.md` (`scripts/Build-Installer.ps1`, `installer/DjehutiEngine.iss`).

## Release (cloud) build requirements (Order 006, 2026-12-03)

Verified by cloud rehearsal run 47235605305 (Release Editor, Player, Server, templates, installer, clean-machine check).

* **`JUCE_INCLUDE_ZLIB_CODE=0` project-wide** (`add_compile_definitions` right after `add_subdirectory(JUCE)`), plus the external
  zlib include directory on every target (`include_directories(SYSTEM "${ZLIB_INCLUDE_DIR}")`). JUCE module sources are INTERFACE
  sources, so *every* consumer (even a static library) compiles `juce_core.cpp` into itself. If the Editor uses external zlib (=0) but a
  static library keeps JUCE's bundled zlib (default), the bundled `deflate` makes the linker load that library's whole `juce_core.obj`
  and the Release link fails with LNK2005/LNK1169. One setting everywhere removes the mismatch.
* **zlib library names**: the runner's vcpkg zlib 1.4 installs `libzs.lib` / `libzsd.lib`; the `find_library` name lists include `zs` / `zsd`.
* **Generated header ordering**: `JuceHeader.h` is generated only by the Player's `juce_generate_juce_header`. Other targets that
  include it (`creation_engine_shared_objects`) list it as a source so a clean build generates it first.
* **Shared libraries**: any static library that compiles JUCE module sources must get the same JUCE definitions as the programs
  (see above); do not mix zlib modes between targets.
* Release links use `/INCREMENTAL:NO`. The Editor and Server no longer link `juce::juce_recommended_lto_flags` (it was removed while
  chasing the duplicate-symbol failure; the real cause was the zlib mismatch). Restoring it is an untested performance option.
* Cloud checkout mirrors the umbrella layout: umbrella repo (`master`) for `shared/`, FrustLang cloned at the umbrella's pinned SHA into
  `third_party/FrustLang`, app in `apps/CreationEngine`. Configure also needs `CE_WINFLEXBISON_DIR` and `FRUST_VCPKG_INSTALLED_DIR`.
* Prebuilt LLVM comes from S3; it is never built in CI.
* Build-object cache (`actions/cache`) is used for manual rehearsals only; tag (release) builds are always clean.
* A rehearsal is `workflow_dispatch` with a `version`; it builds everything and publishes nothing.
* Diagnosing a link duplicate: relink with `-- /v:d` and `/VERBOSE` and read the linker "Found / Referenced in / Loaded" lines
  (MSBuild's minimal verbosity hides them). Not left in the workflow.
