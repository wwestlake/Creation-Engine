# Startup diagnostics and launcher liveness

## What the Engine reports

* `logs\engine.log` (beside the executable) gets a `[startup]` line for every startup stage the splash shows, and
  `[watchdog]` lines when the message (UI) thread stops answering.
* When the UI thread has been silent for 3 s, the watchdog samples that thread's call stack (suspend, unwind with the
  loader's tables, resume, then symbolise) at the start of the stall and again at growing intervals (at most 12 samples per
  stall). The stack is written to the log, innermost frame first. A Debug build or a build with PDBs gives function names.
* `GET /v1/health` on the Developer API (read or control bearer token) is answered on a server thread, so it works while
  the UI thread is busy:

  | field | meaning |
  |---|---|
  | `phase` | `initializing`, `ready` (editor window up) or `failed` |
  | `activity`, `progress` | what the splash / game loading screen last said, and its 0..1 fraction |
  | `secondsSinceStart`, `secondsSinceProgress` | age of the process, and since the activity or progress last changed |
  | `responsive` | whether the UI thread is answering its 250 ms heartbeat |
  | `messageThreadStalledSeconds` | how long it has been silent (0 when responsive) |
  | `blockingOperation` | the Engine function the UI thread is inside while stalled (OS frame in brackets) |

## Launcher states (`Launch-Strataforge.ps1`)

There is no fixed startup timeout. The launcher polls `/v1/health` and prints each state change, and a heartbeat line every
30 s: **Initializing** (progress changing), **Busy** (UI thread occupied but under `-UnresponsiveSeconds`), **Ready**,
**Unresponsive** (silent longer than `-UnresponsiveSeconds`, default 60; reported, the editor is left alone) and **Failed**
(process exited, the Engine reported `failed`, the Developer API never opened within `-NoApiSeconds`, default 300, or the UI
thread has been silent for `-StallLimitSeconds`, default 600). Only Failed closes the editor. Cold script compilation runs in a
child process while the loading screen animates and does not count as a stall.

Launches are desktop unless `-Vr` or `-VrSim` is given. VR needs the Executive Director's go-ahead for engineering tests.

## Known remaining UI-thread work at scene load

`ViewportComponent::ResolveProjectAssets` (models, then materials) and `MainComponent::RefreshGameData` still run on the UI
thread during `scene.open` and game-client start; in a Debug build with the Reception scene they hold it for roughly 20 to 30 s
each. They now publish what they are doing (`Loading model n of N: <asset>`), and the watchdog names them, but decoding the
models off-thread is not done yet.
