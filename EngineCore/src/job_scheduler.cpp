#include "engine/job_scheduler.h"

#include <algorithm>
#include <chrono>

namespace ce::engine
{
namespace
{
unsigned DefaultWorkers()
{
    const unsigned hardware = std::thread::hardware_concurrency();
    return std::clamp(hardware > 1 ? hardware - 1 : 1u, 1u, 4u);
}
} // namespace

JobScheduler::JobScheduler(unsigned workers)
{
    const unsigned count = workers == 0 ? DefaultWorkers() : workers;
    workers_.reserve(count);
    for (unsigned i = 0; i < count; ++i) workers_.emplace_back([this] { WorkerLoop(); });
}

JobScheduler::~JobScheduler()
{
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
        for (auto& [key, job] : queue_) job->cancelled->store(true, std::memory_order_relaxed);
    }
    wake_.notify_all();
    for (auto& worker : workers_) worker.join();
}

JobTicket JobScheduler::Enqueue(int priority, std::function<void(const JobCancellation&)> run, std::function<void()> deliver)
{
    auto job = std::make_shared<Job>();
    job->priority = priority;
    job->cancelled = std::make_shared<std::atomic<bool>>(false);
    job->run = std::move(run);
    job->deliver = std::move(deliver);
    JobTicket ticket(job->cancelled);
    {
        std::lock_guard lock(mutex_);
        job->sequence = nextSequence_++;
        queue_.emplace(std::make_pair(priority, job->sequence), job);
        inOrder_.push_back(job);
        ++stats_.submitted;
        stats_.queued = queue_.size();
    }
    wake_.notify_one();
    return ticket;
}

JobTicket JobScheduler::Submit(int priority, std::function<void(const JobCancellation&)> work, std::function<void()> done)
{
    return Enqueue(priority, std::move(work), std::move(done));
}

void JobScheduler::WorkerLoop()
{
    for (;;) {
        std::shared_ptr<Job> job;
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
            if (queue_.empty()) return; // stopping with nothing left to run
            const auto first = queue_.begin();
            job = first->second;
            queue_.erase(first);
            ++running_;
            stats_.queued = queue_.size();
            stats_.running = running_;
        }
        const bool cancelledBeforeStart = job->cancelled->load(std::memory_order_relaxed);
        bool failed = false;
        double micros = 0.0;
        if (!cancelledBeforeStart) {
            const auto begin = std::chrono::steady_clock::now();
            try { job->run(JobCancellation(job->cancelled)); }
            catch (...) { failed = true; } // Submit's wrapper already captures job exceptions
            micros = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - begin).count();
        }
        {
            std::lock_guard lock(mutex_);
            job->finished = true;
            job->failed = failed;
            --running_;
            ++stats_.completed;
            if (failed) ++stats_.failed;
            if (!cancelledBeforeStart) {
                totalRunMicros_ += micros;
                stats_.maxRunMicros = std::max(stats_.maxRunMicros, micros);
                const auto ran = stats_.completed - stats_.cancelled;
                if (ran > 0) stats_.meanRunMicros = totalRunMicros_ / static_cast<double>(ran);
            }
            stats_.running = running_;
        }
        idle_.notify_all();
    }
}

std::size_t JobScheduler::PumpCompletions(std::size_t maximum)
{
    std::size_t delivered = 0;
    while (delivered < maximum) {
        std::shared_ptr<Job> job;
        {
            std::lock_guard lock(mutex_);
            if (inOrder_.empty() || !inOrder_.front()->finished) break;
            job = std::move(inOrder_.front());
            inOrder_.pop_front();
            if (job->cancelled->load(std::memory_order_relaxed)) ++stats_.cancelled;
            else if (!job->failed) ++stats_.delivered;
        }
        if (!job->cancelled->load(std::memory_order_relaxed) && !job->failed && job->deliver) job->deliver();
        ++delivered;
    }
    return delivered;
}

void JobScheduler::Drain()
{
    {
        std::unique_lock lock(mutex_);
        idle_.wait(lock, [this] { return queue_.empty() && running_ == 0; });
    }
    PumpCompletions();
}

JobStats JobScheduler::Stats() const
{
    std::lock_guard lock(mutex_);
    auto stats = stats_;
    stats.queued = queue_.size();
    stats.running = running_;
    stats.awaitingDelivery = inOrder_.size();
    return stats;
}
} // namespace ce::engine
