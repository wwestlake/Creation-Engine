#include "engine/job_scheduler.h"

#include <atomic>
#include <chrono>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>

using namespace std::chrono_literals;

namespace
{
int failures = 0;
void expect(bool ok, const char* what) { if (!ok) { std::cerr << "FAIL: " << what << '\n'; ++failures; } }
} // namespace

int main()
{
    // Priority: with one worker held busy, queued jobs start by priority, then submission order.
    {
        ce::engine::JobScheduler scheduler(1);
        std::atomic<bool> release{false};
        std::mutex orderMutex;
        std::vector<int> started;
        scheduler.Submit(0, [&](const ce::engine::JobCancellation&) { while (!release) std::this_thread::sleep_for(1ms); });
        const auto job = [&](int tag) {
            return [&, tag](const ce::engine::JobCancellation&) { std::lock_guard lock(orderMutex); started.push_back(tag); };
        };
        scheduler.Submit(5, job(50));
        scheduler.Submit(1, job(10));
        scheduler.Submit(3, job(30));
        scheduler.Submit(1, job(11));
        release = true;
        scheduler.Drain();
        expect((started == std::vector<int>{10, 11, 30, 50}), "jobs start by priority then submission order");
    }

    // Delivery is in submission order even when later jobs finish first.
    {
        ce::engine::JobScheduler scheduler(4);
        std::vector<int> delivered;
        for (int i = 0; i < 8; ++i)
            scheduler.Submit<int>(0, [i](const ce::engine::JobCancellation&) { std::this_thread::sleep_for(std::chrono::milliseconds(40 - i * 5)); return i; },
                                  [&](int&& value) { delivered.push_back(value); });
        scheduler.Drain();
        expect((delivered == std::vector<int>{0, 1, 2, 3, 4, 5, 6, 7}), "results are delivered in submission order");
    }

    // Parallelism: several workers run jobs at the same time.
    {
        ce::engine::JobScheduler scheduler(4);
        std::atomic<int> running{0}, peak{0};
        for (int i = 0; i < 8; ++i)
            scheduler.Submit(0, [&](const ce::engine::JobCancellation&) {
                const int now = ++running;
                int seen = peak.load();
                while (now > seen && !peak.compare_exchange_weak(seen, now)) {}
                std::this_thread::sleep_for(30ms);
                --running;
            });
        scheduler.Drain();
        expect(peak > 1, "jobs run in parallel on several workers");
    }

    // Cancellation before start drops the job; a running job can observe its token and stop.
    {
        ce::engine::JobScheduler scheduler(1);
        std::atomic<bool> release{false}, sawCancel{false};
        bool deliveredCancelled = false, deliveredRunning = false;
        const auto running = scheduler.Submit<int>(0, [&](const ce::engine::JobCancellation& cancel) {
            while (!release) { if (cancel.Requested()) { sawCancel = true; return -1; } std::this_thread::sleep_for(1ms); }
            return 1;
        }, [&](int&&) { deliveredRunning = true; });
        const auto queued = scheduler.Submit<int>(0, [](const ce::engine::JobCancellation&) { return 2; }, [&](int&&) { deliveredCancelled = true; });
        std::this_thread::sleep_for(20ms);
        queued.Cancel();
        running.Cancel();
        scheduler.Drain();
        expect(sawCancel, "a running job observes cancellation");
        expect(!deliveredCancelled && !deliveredRunning, "cancelled jobs deliver nothing");
        expect(scheduler.Stats().cancelled == 2, "cancelled jobs are counted");
    }

    // A job that throws reports through fail and does not deliver a result.
    {
        ce::engine::JobScheduler scheduler(2);
        std::string message;
        bool delivered = false;
        scheduler.Submit<int>(0, [](const ce::engine::JobCancellation&) -> int { throw std::runtime_error("boom"); },
                              [&](int&&) { delivered = true; }, [&](const std::string& error) { message = error; });
        scheduler.Drain();
        expect(!delivered && message == "boom", "a throwing job reports its error");
    }

    // PumpCompletions delivers only what has finished, preserving order, and respects the maximum.
    {
        ce::engine::JobScheduler scheduler(1);
        int count = 0;
        for (int i = 0; i < 5; ++i) scheduler.Submit<int>(0, [i](const ce::engine::JobCancellation&) { return i; }, [&](int&&) { ++count; });
        while (scheduler.Stats().running + scheduler.Stats().queued > 0) std::this_thread::sleep_for(1ms);
        expect(scheduler.PumpCompletions(2) == 2 && count == 2, "pump honors the maximum");
        expect(scheduler.PumpCompletions() == 3 && count == 5, "pump delivers the rest");
    }

    // Destroying a scheduler with queued work neither hangs nor runs the queued jobs.
    {
        std::atomic<int> ran{0};
        {
            ce::engine::JobScheduler scheduler(1);
            std::atomic<bool> release{false};
            scheduler.Submit(0, [&](const ce::engine::JobCancellation&) { while (!release) std::this_thread::sleep_for(1ms); ++ran; });
            for (int i = 0; i < 20; ++i) scheduler.Submit(1, [&](const ce::engine::JobCancellation&) { ++ran; });
            std::this_thread::sleep_for(10ms);
            release = true;
        }
        expect(ran >= 1 && ran < 21, "shutdown drops queued jobs");
    }

    if (failures == 0) std::cout << "job scheduler passed\n";
    return failures == 0 ? 0 : 1;
}
