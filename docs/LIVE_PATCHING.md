# Live patching

A running game takes new builds of its FRust code without a restart: Behavior Pods and the game's plugins. The world keeps
running, its entities keep their state, and connected players stay connected.

## What is patched

- **Behavior Pods** that the running world has loaded (an attached Pod, or every Pod when the world preloads them).
- **Server and shared plugins** of the game (`plugins/`, Plugins/GamePlugins.h). A plugin the game now declares is loaded; one it
  no longer declares is unloaded.
- **Client and shared plugins** of a game client started from the editor (Game > Run). A remote client (`--join`) is not patched.

Materials, scenes, object definitions and assets are not part of a patch.

## How a module is replaced

`EngineFrustHost::patchObjectBehaviorSource` and `patchGamePlugin` (Source/Frust/EngineFrustHost.h):

1. Unchanged: the module's source and every sibling module the compiler read for it (`use self::x;`) are the same as the running
   build's. Nothing is compiled. A module that a panic disabled is rebuilt even from the same source.
2. The new build is compiled and loaded beside the running one, under its own runtime key (`<logical key>#<generation>`). A source
   that does not compile leaves the running module as it was; the report names the module and carries the compiler's message.
3. Only then is the old build unloaded (its `on_unload` runs and its game jobs are released) and the new build takes its place in
   every hook the world calls.
4. The new build's optional `fn on_reload(tick: i64) -> i64` runs: once for a plugin, once per attached object for a behavior.

What carries over: everything the world holds (entities, components, `ObjectState` values, physics, the players' sessions).
What does not: the module's own globals, which start fresh (`on_reload` can rebuild them). Lifecycle hooks that already ran for an
object (`on_spawn`, `on_begin_play`) are not run again.

`RuntimeWorldRunner::Patch` re-reads the Pods and plugins from the source the world was started with (the project, a content
layer stack or a fixture folder), patches each loaded one and reports `patched`, `unchanged`, `failed`, `added`, `removed`, one
line per module that did something, and the time it took. It runs on the runtime owner's thread between ticks.

## Triggers

| Host | Trigger |
| --- | --- |
| Editor | Saving a Pod in the Pod editor, or writing or removing a code file (`project.code.write` / `remove`), patches the Play world and every game client on the next message-loop turn. `runtime.patch` does it on request. |
| Server | `runtime.patch` on the Developer API, or `--patch-file <path>`: whenever that file appears the server patches between ticks, writes the report to `<path>.result.json` and deletes the trigger. |

A packaged server reads its rules from its package, which a patch does not replace: a new package is a restart.

## Inspection

`runtime.inspect` reports `diagnostics.livePatch`: `runs` and `last` (the last report). The editor and server log a line for
every patch that changed something.
