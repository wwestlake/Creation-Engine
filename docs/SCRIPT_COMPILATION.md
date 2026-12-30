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
