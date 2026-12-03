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
