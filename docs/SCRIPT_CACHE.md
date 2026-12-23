# FrustLang persistent script cache (verified 2026-12-22)

Test: `DjehutiSuiteFrustScriptCacheSmoke` (Suite `shared/FrustPluginRuntime/tests/ScriptCacheSmoke.cpp`), separate-process sessions, Debug.

| Session | compiles | disk hits | load time |
| --- | --- | --- | --- |
| cold (2 scripts) | 2 | 0 | ~228 ms |
| warm | 0 | 2 | ~18 ms |
| edit script b | 1 | 1 | ~129 ms |
| edit shared helper | 1 (dependent only) | 1 | ~153 ms |
| truncated + bit-flipped objects | 2 (rejected 2) | 0 | ~189 ms |
| incompatible version metadata | 2 (rejected 2) | 0 | ~202 ms |
| warm after repair | 0 | 2 | ~23 ms |

Changes (FrustLang `FrustPluginHost.cpp`): entries now carry size + FNV-1a checksum and a format version; unusable entries are deleted,
counted and recompiled; a cached object that fails to link is retried once from source. Counters: `frust_plugin_host_cache_stats`.

Known gap: entries orphaned by edits are never pruned.
