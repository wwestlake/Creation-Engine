#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace ce::engine
{
// Background work for the shared runtime (editor, Player, Server): terrain meshing, collision cooking, region loads and other
// work that must not run on the simulation or render thread.
//
// Workers run jobs; results never run on a worker. A job's result is delivered by PumpCompletions on the thread that owns the
// consumer (the simulation tick or message thread), so completion code needs no locking against that thread's state.
// Delivery is in submission order, so the same submissions produce the same observable sequence whatever the worker timing.
// Jobs are started by priority (lower value first) and FIFO within a priority. A job can be cancelled before it starts, and a
// running job can poll its token and stop early; a cancelled job's result is dropped, never delivered.

class JobCancellation
{
public:
    [[nodiscard]] bool Requested() const noexcept { return flag_->load(std::memory_order_relaxed); }

private:
    friend class JobScheduler;
    friend class JobTicket;
    explicit JobCancellation(std::shared_ptr<std::atomic<bool>> flag) : flag_(std::move(flag)) {}
    std::shared_ptr<std::atomic<bool>> flag_;
};

class JobTicket
{
public:
    JobTicket() = default;
    void Cancel() const noexcept { if (flag_) flag_->store(true, std::memory_order_relaxed); }
    [[nodiscard]] bool Valid() const noexcept { return flag_ != nullptr; }

private:
    friend class JobScheduler;
    explicit JobTicket(std::shared_ptr<std::atomic<bool>> flag) : flag_(std::move(flag)) {}
    std::shared_ptr<std::atomic<bool>> flag_;
};

struct JobStats
{
    std::uint64_t submitted = 0;
    std::uint64_t completed = 0;  // finished running (delivered, failed or cancelled)
    std::uint64_t delivered = 0;  // results handed to a consumer
    std::uint64_t cancelled = 0;
    std::uint64_t failed = 0;     // the job threw
    std::size_t queued = 0;       // waiting for a worker
    std::size_t running = 0;
    std::size_t awaitingDelivery = 0;
    double meanRunMicros = 0.0;
    double maxRunMicros = 0.0;
};

class JobScheduler
{
public:
    // workers == 0 uses a default derived from the machine (one fewer than the hardware threads, between 1 and 4).
    explicit JobScheduler(unsigned workers = 0);
    ~JobScheduler(); // cancels queued jobs, waits for running ones, drops undelivered results

    JobScheduler(const JobScheduler&) = delete;
    JobScheduler& operator=(const JobScheduler&) = delete;

    // Runs `work` on a worker and passes its result to `deliver` from PumpCompletions. If `work` throws, `fail` (optional) gets
    // the message instead. Neither callback runs if the job is cancelled.
    template <typename Result>
    JobTicket Submit(int priority, std::function<Result(const JobCancellation&)> work,
                     std::function<void(Result&&)> deliver, std::function<void(const std::string&)> fail = {})
    {
        auto outcome = std::make_shared<std::optional<Result>>();
        auto error = std::make_shared<std::string>();
        return Enqueue(priority,
            [work = std::move(work), outcome, error](const JobCancellation& cancel) {
                try { outcome->emplace(work(cancel)); }
                catch (const std::exception& exception) { *error = exception.what(); if (error->empty()) *error = "job failed"; }
                catch (...) { *error = "job failed"; }
            },
            [deliver = std::move(deliver), fail = std::move(fail), outcome, error] {
                if (outcome->has_value()) { if (deliver) deliver(std::move(**outcome)); }
                else if (fail) fail(*error);
            });
    }

    // A job with no result.
    JobTicket Submit(int priority, std::function<void(const JobCancellation&)> work, std::function<void()> done = {});

    // Delivers finished results, in submission order, until one that has not finished yet or `maximum` have been delivered.
    // Call from the owning thread. Returns the number delivered.
    std::size_t PumpCompletions(std::size_t maximum = static_cast<std::size_t>(-1));

    // Blocks until nothing is queued or running, then delivers everything that finished. For shutdown and tests.
    void Drain();

    [[nodiscard]] JobStats Stats() const;
    [[nodiscard]] unsigned WorkerCount() const noexcept { return static_cast<unsigned>(workers_.size()); }

private:
    struct Job
    {
        std::uint64_t sequence = 0;
        int priority = 0;
        std::shared_ptr<std::atomic<bool>> cancelled;
        std::function<void(const JobCancellation&)> run;
        std::function<void()> deliver;
        bool finished = false;
        bool failed = false;
    };

    JobTicket Enqueue(int priority, std::function<void(const JobCancellation&)> run, std::function<void()> deliver);
    void WorkerLoop();

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::condition_variable idle_;
    std::map<std::pair<int, std::uint64_t>, std::shared_ptr<Job>> queue_; // (priority, sequence)
    std::deque<std::shared_ptr<Job>> inOrder_;                          // submission order, for delivery
    std::vector<std::thread> workers_;
    std::uint64_t nextSequence_ = 0;
    std::size_t running_ = 0;
    bool stopping_ = false;
    JobStats stats_;
    double totalRunMicros_ = 0.0;
};
} // namespace ce::engine
