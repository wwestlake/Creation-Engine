# Script compilation and startup

FRust game scripts are compiled to native code through LLVM and kept in a script cache (`FRUST_JIT_CACHE_DIR`).
The cache key is the script's syntax tree, the optimisation level, the debug-tick setting, the target and a stamp of the
compiler's own sources, so an unchanged script is never compiled twice and a changed compiler never reuses old output.

## Debug builds compile with the Release compiler

A Debug build links the Debug LLVM. Compiling Strataforge's scripts with it took 219 s; the Release LLVM takes 6 s.

- Building `CreationEngineEditor`, `CreationEnginePlayer`, `CreationEngineServer` or the distribution templates in Debug
  also builds the Release server and stages it in `build/script-compiler/` (`cmake/ScriptCompiler.cmake`).
- A Debug program looks for `script-compiler/CreationEngineServer.exe` at or above its own folder and runs
  `--prepare-game-scripts` with `--package DIR` or `--project ID --game ID` before loading scripts
  (`Source/Runtime/ScriptPrecompile.h`). Without it, scripts compile in the program itself, only slower.
- Export runs the same compiler and ships `script-cache/` in each distribution. The program copies it into its
  writable cache on first start.

## Command line

    CreationEngineServer --prepare-game-scripts (--package DIR | --project ID --game ID) [--cache-dir DIR]

## Measurements (30 December 2026, one machine, Debug unless stated)

| Case | Before | After |
|---|---|---|
| Headless world start, empty cache | 228 s | 19.6 s |
| Headless world start, filled cache | 10.4 s | 8.1 s |
| Release headless world start, empty cache | 15 s | unchanged |
| Exported Player, first start to world | about 420 s | 27.7 s |
| Exported Player, second start to world | about 100 s | 18.8 s |
| Package verification | 40 s | under 5 s |
| Export | 290 s | 155 s |

## Other measurements (30 December 2026)

| Case | Result |
|---|---|
| Debug editor, launch to ready | 5 s |
| Release exported Player, first / second start to world | 13.9 s / 9.1 s |
| Multiplayer: first entry to a new world (world process start) | 8.1 s |
| Multiplayer: later entries, and return to the lobby | 0.5 s |
| Gameplay frame rate, exported Player, Debug | 33 fps before, 35 fps after |
| Gameplay frame rate, exported Player, Release | 75 to 81 fps |

The headless server creates no graphics context and loads no meshes or textures.

The Player and editor log a `[perf]` line every 10 s while a game client runs (frame time, render CPU, simulation, memory).

## Known remaining bottlenecks

- **Debug frame rate.** Engine code is built without optimisation and with the MSVC checked iterators. The frame is
  spread across the frame snapshot (about 65 ms), the simulation tick (45 ms), client presentation (20 ms) and the game
  UI (11 ms); there is no single hot spot left. Optimising the engine's Debug build needs a full rebuild.
- **Window stall on start.** Creating the game host and loading the cached script objects runs on the window thread:
  3 to 5 s in Release, 6 to 7 s in Debug.
- **Release script compilation** is single-threaded (about 6 s for Strataforge, once per script change).
- `CreationEngineObjectBehaviorSmoke` does not compile (`JuceHeader.h` is not on its include path).
