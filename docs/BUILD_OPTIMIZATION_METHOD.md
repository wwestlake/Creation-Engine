# Build optimization method (for agents working on any Suite or standalone application)

Written 2026-12-03 from the Engine work. **Status: Engine is build-optimized; other applications have NOT been reviewed.**
Engine specifics are in `BUILD.md`; this file is the reusable method.

## Method

1. **Find where the time really goes before changing anything.** Count targets per kind, read the generated project files
   (`build/*.vcxproj`, the CMake cache) and one build log. In the Engine the cost was not "libraries rebuilding": it was the same
   ~70 engine sources compiled once per program (Editor, Player, Server), JUCE's module sources compiled per JUCE program, and a
   build-all habit that built ~80 programs. State findings only after checking them; this investigation first got several facts wrong.
2. **Build one named target, never "all".** Provide a script (`scripts/Build-Target.ps1`): one target, one core
   (`--parallel 1`), below-normal priority, full log to a file, print only error lines. Heavy builds must not freeze the machine.
3. **Compile shared sources once.** Programs that compile the same sources with the same settings take them from one **static**
   library. Only files whose behaviour differs between programs (here: reads `CE_STANDALONE_RUNTIME`) stay per-program.
4. **Precompiled header of stable headers only.** `target_precompile_headers` with the standard library plus third-party headers
   (JUCE module headers). Never project headers that change often. The `.pch` lives in the build tree and persists.
5. **Keep Debug links incremental.** `/INCREMENTAL` plus `/DEBUG:FASTLINK`. Check that nothing disables incremental linking
   (`/OPT:REF`, `/OPT:ICF`, LTO/`/LTCG`).
6. **Do not reconfigure, regenerate or clean without a reason.** Re-run CMake only after a `CMakeLists.txt` edit.

## Implementation patterns (CMake / MSVC / JUCE)

* Shared library of engine sources: take the programs' common source list, remove the per-program files, `add_library(... STATIC ...)`.
  Give it the JUCE modules' include dirs and definitions through `$<TARGET_PROPERTY:juce::<module>,INTERFACE_INCLUDE_DIRECTORIES>`
  and `...INTERFACE_COMPILE_DEFINITIONS`, plus the program's own definitions (`JUCE_GLOBAL_MODULE_SETTINGS_INCLUDED`, ...).
* Remove the shared files from the other program with `get_target_property(SOURCES)` + `list(REMOVE_ITEM)` + `set_property`.
* JUCE module `.cpp` files must skip the pch: `get_target_property(x juce::<module> INTERFACE_JUCE_MODULE_SOURCES)` then
  `set_source_files_properties(... DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} PROPERTIES SKIP_PRECOMPILE_HEADERS ON)`. Verify in the
  generated `.vcxproj`: those files show `PrecompiledHeader NotUsing`.
* A `JUCE_MODULE_SOURCES`-style source list is not in the target's `SOURCES` at configure time (JUCE attaches them at the end of
  the directory), so do not test membership with `IN_LIST` against `SOURCES`.

## Constraints and traps found

* **OBJECT library**: JUCE attaches module `.cpp` files as INTERFACE sources to executables, and an OBJECT library that links a
  static library pulls `juce_core.cpp` in through it, giving duplicate symbols. Use a **STATIC** library.
* **Whole-archive linking** (`$<LINK_LIBRARY:WHOLE_ARCHIVE,...>`) applies to every transitive library and collides with
  `juce_core.obj`. Dropped: the Engine has no self-registering translation units. If one is ever added it must be referenced
  explicitly or the linker removes it.
* Static libraries that link `juce_core` publicly (`engine_material_assets`, `engine_deployment_common`) each compile
  `juce_core.cpp` themselves.
* A program built with different definitions (Engine Server: no OpenGL) cannot share the objects without a restructure.
* PCH and compile settings are per target: a change to a target's definitions rebuilds its pch.
* Post-build "stage the suite VFS service" can fail when the VFS service is running and locks its executable. That is a staging
  step, not a compile failure; stop the service and rebuild that target.
* PowerShell `Process.ExitCode` reads empty unless `$null = $process.Handle` is touched first (see `Build-Target.ps1`).
* Never touch LLVM/vcpkg in any of this (AGENTS.md rule): none of the above requires it.

## Outstanding Engine opportunities (explicit)

1. Server compiles its own copy of the shared sources (needs an OpenGL-free split or unified definitions).
2. Each JUCE program compiles its own JUCE module sources; a shared JUCE-modules static library would remove that and the extra
   `juce_core.cpp` copies in static libraries. Needs care with per-module flags.
3. Linking Editor/Player in Debug is still the largest single step; unity builds or fewer/larger static libraries may help.
4. Smoke-test executables each link what they need; not reviewed.
5. Project headers that are included everywhere (for example plugin/scene headers) cause wide rebuilds when edited; splitting them
   or forward-declaring would help more than any compiler flag.

## Lessons learned

* Measure by reading the build graph, not by guessing from elapsed time; do not report "libraries rebuilt" without checking.
* "Build all" is never the answer for verification; build the affected target, run the matching check.
* Remove duplication (same source compiled N times) before tuning compiler flags.
* Keep the heavy first build one-time: after the pch and shared library exist, incremental builds are the normal case.
* Do not run benchmarks to prove an optimization; a one-off measurement after the change is enough.

## Other applications

Not reviewed. Apply this method per application when the user schedules it; do not start from this file alone.

## Cloud Release build (Order 006 additions)

* A Release link behaves differently from Debug: `/INCREMENTAL:NO`, `/OPT:REF`, and a full symbol resolution. Duplicate-symbol failures that
  never show in Debug can appear only there. Rehearse Release in the cloud before tagging.
* **JUCE module sources are INTERFACE sources**: every target that links a JUCE module, including static libraries, compiles those `.cpp`
  files itself. All of them must use identical JUCE definitions. The Engine defines `JUCE_INCLUDE_ZLIB_CODE=0` globally and adds the zlib
  include directory globally; mixing the two modes made the linker pull a static library's whole `juce_core.obj` (via `deflate`).
* A generated header used by more than one target (`JuceHeader.h`) must be a listed source of each consumer, or clean builds race.
* Diagnose with evidence: the first hypothesis (LTO flags) was wrong; a verbose relink (`-- /v:d`, linker `/VERBOSE`) showed the
  real symbol. Remove such tracing once solved.
* Rehearsal-only build-object cache cuts retry time; release builds from a tag never use it.
* Known trade-off: `juce_recommended_lto_flags` no longer applied to Editor/Server in Release.
