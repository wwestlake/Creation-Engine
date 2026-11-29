# Background jobs

`engine::JobScheduler` (`EngineCore/include/engine/job_scheduler.h`) runs work off the simulation, render and message threads for the editor, Player and Server. It is generic: terrain meshing, collision cooking, region loads and similar work use it, and it knows nothing about any of them.

- **Workers** run jobs. The default count is one fewer than the hardware threads, between 1 and 4; pass a count to override it.
- **Results never run on a worker.** `PumpCompletions` delivers them on the thread that owns the consumer (the tick or message thread), so completion code needs no locks against that thread's state.
- **Delivery is in submission order**, whatever order the workers finish in, so the same submissions produce the same observable sequence.
- **Priority:** lower values start first, FIFO within a value.
- **Cancellation:** `JobTicket::Cancel` drops a queued job and asks a running job to stop through its `JobCancellation` token. A cancelled job's result is never delivered.
- **Failure:** a job that throws reports its message through the optional `fail` callback and delivers no result.
- **Shutdown:** destroying the scheduler cancels queued jobs, waits for running ones and drops undelivered results. `Drain` waits for everything and delivers it.
- **Diagnostics:** `Stats()` reports submitted, completed, delivered, cancelled and failed counts, queue depth, running jobs, and mean and maximum run time.

A job must not touch state owned by another thread. It receives its inputs by value, and its result is applied only in its delivery callback. `creation_engine_job_scheduler_smoke` covers priority order, ordered delivery, parallelism, cancellation, failure, partial pumping and shutdown.
