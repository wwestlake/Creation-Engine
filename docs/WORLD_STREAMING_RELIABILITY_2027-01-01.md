# World streaming reliability (Creation-Engine #284), 2027-01-01

## Defect found and fixed

A connection was meant to tolerate 6 s of silence. On a fast link it was dropped after about 2.3 s, because ENet's
retransmission rule (`timeoutLimit` 8 with a 1 s minimum) fired long before the 6 s maximum. Both ends now use the
whole allowance and nothing shorter (`AllowSilence`, `GameplayTransport.cpp`).

Measured before the fix: a healthy client frozen for 3 s was dropped (server log: silent 2424 ms). Clients that had
just joined went up to 1.84 s without servicing the connection, in runs that passed.

The change to protocol 2 (#282) exposed this: the server withdraws the 90 s loading allowance as soon as the client
acknowledges the loaded state, so the short limit applies while a newly joined client is still doing first-time work.

## What is and is not proven

The original failure (one full run, client "bob" lost just after joining) predates the logging and was not reproduced,
either under the full suite with streaming runs alongside or with the processor loaded. That this defect caused it is an
inference from the measurements above. Any later disconnect now records its cause.

Under one busy loop per core the streaming test can time out because the clients are starved; no disconnect was seen.

## Instrumentation (kept)

- A deliberate close carries its reason to the other end (leaving, world closing, denied, client rejected).
- A timeout records silence, unanswered time, limits, round trip, bytes in flight and the local end's service gaps.
- Either end logs when its connection goes unserviced for 500 ms or more, and changes to the silence limit.
- A failing `creation_engine_spatial_streaming` run prints each client's network lines.

## Trade-off

A client or server that has really vanished is now noticed after 6 s, not about 2 s.

## Tests

- New in `creation_engine_spatial_streaming`: a client frozen for 4 s stays connected and can still move. It failed
  before the fix.
- Fixed in the same test: predicates read `application` before a resynchronizing client had it.
- Two complete runs: 95 of 95 run tests passed in each. Seven further streaming runs alongside the first all passed.

## Excluded tests

**`creation_suite_vfs_largefile_smoke` — disabled in CTest.** Turned off by request on 2026-09-07 (`shared/VFS/CMakeLists.txt`
in Creation-Suite): it writes and reads 4.6 GB and took most of the time of every run. It still builds. Run by hand on
this date: all checks passed (4600 MB round trip), 153 s.

**`creation_engine_openxr_runtime_smoke` — skipped at run time.** The test returns 77 when no OpenXR runtime or headset
is available. On this machine the Oculus 1.210.0 runtime loads and `xrGetSystem` returns
`XR_ERROR_FORM_FACTOR_UNAVAILABLE`: no headset is connected. It is not verified until it runs with one.
