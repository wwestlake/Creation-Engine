#pragma once

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>

namespace ce::diagnostics
{
// What the Engine is doing while it starts, readable from any thread (the Developer API's /v1/health serves it without
// touching the message thread, so a launcher can tell a busy editor from a dead or hung one).
//   initializing : starting up, still making progress (the activity text and the progress fraction change)
//   ready        : the editor window is up and interactive
//   failed       : startup ended in an error (the activity text says which)
// Responsiveness is reported separately: the UI watchdog records how long the message thread has been silent.
class StartupStatus
{
public:
    enum class Phase { initializing, ready, failed };

    struct Snapshot
    {
        Phase phase = Phase::initializing;
        std::string activity;
        float progress = 0.0f;
        double secondsSinceStart = 0.0;
        double secondsSinceProgress = 0.0; // since the activity text or progress last changed
        double messageThreadStalledSeconds = 0.0; // 0 while the message thread answers
        std::string blockingOperation; // top of the message thread's stack while it is stalled, otherwise empty
    };

    static StartupStatus& instance() { static StartupStatus status; return status; }

    void report(const std::string& activity, float progress)
    {
        std::lock_guard<std::mutex> guard(lock_);
        if (activity != activity_ || progress != progress_) lastProgress_ = Clock::now();
        activity_ = activity; progress_ = progress;
        if (progress >= 1.0f && phase_ == Phase::initializing) phase_ = Phase::ready;
    }
    void setActivity(const std::string& activity) // finer detail inside a stage; keeps the progress fraction
    {
        std::lock_guard<std::mutex> guard(lock_);
        if (activity != activity_) lastProgress_ = Clock::now();
        activity_ = activity;
    }
    void setReady() { std::lock_guard<std::mutex> guard(lock_); if (phase_ == Phase::initializing) phase_ = Phase::ready; lastProgress_ = Clock::now(); }
    void setFailed(const std::string& reason)
    {
        std::lock_guard<std::mutex> guard(lock_);
        phase_ = Phase::failed; activity_ = reason; lastProgress_ = Clock::now();
    }
    // Written by the UI watchdog.
    void setStall(double seconds, const std::string& blocking)
    {
        std::lock_guard<std::mutex> guard(lock_);
        stalled_ = seconds; blocking_ = blocking;
    }
    Snapshot snapshot() const
    {
        std::lock_guard<std::mutex> guard(lock_);
        const auto now = Clock::now();
        Snapshot s;
        s.phase = phase_; s.activity = activity_; s.progress = progress_;
        s.secondsSinceStart = std::chrono::duration<double>(now - started_).count();
        s.secondsSinceProgress = std::chrono::duration<double>(now - lastProgress_).count();
        s.messageThreadStalledSeconds = stalled_; s.blockingOperation = blocking_;
        return s;
    }

private:
    using Clock = std::chrono::steady_clock;
    mutable std::mutex lock_;
    Phase phase_ = Phase::initializing;
    std::string activity_ = "Starting";
    std::string blocking_;
    float progress_ = 0.0f;
    double stalled_ = 0.0;
    Clock::time_point started_ = Clock::now(), lastProgress_ = Clock::now();
};
} // namespace ce::diagnostics
