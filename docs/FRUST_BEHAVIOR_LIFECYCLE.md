# FRust Behavior Lifecycle

The [common world runtime](RUNTIME_PARITY.md) controls this lifecycle in Play in Editor, local clients and the dedicated server.
Creation Engine owns application and simulation timing. FRust behavior pods
participate in that schedule; they do not create a game loop or present frames.

1. The application registers explicit host capabilities and loads compatible
   FRust pods. FRust runs a pod's `on_init` once at load time.
2. Level setup calls `prepareLevel(tick)`. Each loaded behavior attached to an
   object receives `on_spawn(tick)` once.
3. Entering Play calls `on_begin_play(tick)` once per spawned object/behavior.
4. Every fixed simulation step calls `on_tick(tick)` for behaviors that began
   play. Rendering consumes the completed Engine state afterward.
5. Stopping Play calls `on_end_play(tick)` once per active object/behavior.
   The application and loaded pods remain available for the next Play session.
6. Before an Engine-owned deletion, `notifyObjectDestroyed(entity, tick)` calls
   `on_end_play` when needed, then `on_destroy(tick)`.
7. Reloading or closing a pod runs FRust's `on_unload` at the runtime boundary.

Each named object hook accepts the current Engine tick as an `i64`. During a
hook, `engine_current_object_entity()` identifies the one object receiving the
call. Host capabilities remain the only way a behavior can affect Engine data.

## Panic recovery

FRust code reports a runtime violation (for example an out-of-bounds `Array` or `Vector` access) by printing a message and calling `exit(1)`. A standalone FRust program keeps that behavior. Inside the Engine, the shared plugin runtime (`shared/FrustPluginRuntime`, `creation/frust/PanicGuard.h`) routes that `exit` to a configurable handler so the host process survives.

- `EngineFrustHost` runs every behavior hook and event dispatch through `RunGuarded`. A panic ends only that invocation: the invocation's stack is abandoned and freed, and execution never resumes at the invalid operation.
- The module that panicked is unloaded, so its later hooks do nothing, and the fault is recorded in `EngineFrustHost::moduleFaults()` and the log.
- `SetPanicHandler` replaces the process-wide handler. A handler receives the message, the module label and whether recovery is possible. It returns `terminateInvocation` or `terminateProcess` and cannot resume. An empty handler restores the default, which logs and terminates the invocation.
- A panic outside a guarded invocation, or inside a nested one (a host function that re-entered FRust), cannot be recovered safely and ends the process.
- FRust heap memory allocated by the abandoned invocation is not reclaimed. Hardware faults such as division by zero are not panics and are not handled.

`creation_engine_host_buffers_smoke` covers guarded recovery, repeated faults, a custom handler and the default handler.
