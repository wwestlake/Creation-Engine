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

## Orphan reclamation (2026-12-23)

Entries are keyed by AST content hash, so an edit leaves the old entry behind. FrustLang `FrustPluginHost.cpp` now reclaims them:

- Once per process, on a background thread that first waits 30 s (so this session's own loads are marked first; process exit wakes it at once), the cache directory is scanned. The message thread is never involved.
- Removed: entries unused for the maximum age (default 30 days, `FRUST_JIT_CACHE_MAX_AGE_DAYS`), legacy-format keys, half-written pairs, abandoned `.tmp` files; then, if the directory is over the cap (default 1024 MB, `FRUST_JIT_CACHE_MAX_MB`), the least recently used entries.
- Never removed: an entry this process loaded or stored (a disk hit also refreshes its file time, at most hourly), or anything modified within the 10 minute grace period (another process's fresh store, an in-flight write).
- `FRUST_JIT_CACHE_MAINTENANCE=0` disables it; `frust_plugin_host_cache_reclaim` runs one pass synchronously; counters via `frust_plugin_host_cache_maintenance_stats`.
- Test (`DjehutiSuiteFrustScriptCacheSmoke`, same file): planted old/legacy/half-written/temp entries removed, fresh entry kept; size cap evicts only unprotected LRU entries; a 90-day-old entry in use survives and is refreshed; an edited script's superseded entry is reclaimed (exactly one). After every pass a warm session shows 0 compiles and 2 disk hits.
