#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <mutex>

namespace ce
{
// Rolling frame-time statistics over the last kFrames presented frames (fixed memory). The render thread records each
// frame; any thread reads a summary. Used by the performance overlay, client diagnostics and Release measurements.
class FrameTiming final
{
public:
    static constexpr std::size_t kFrames = 240;

    struct Summary {
        int samples = 0;
        double fps = 0.0;            // frames per second over the window
        double frameMsAverage = 0.0; // time between frame starts
        double frameMsP99 = 0.0;
        double frameMsMax = 0.0;
        double cpuMsAverage = 0.0;   // render-thread CPU time inside the frame (preparation and GL submission)
        double cpuMsMax = 0.0;
        std::uint64_t frames = 0;    // frames recorded since start
    };

    using Clock = std::chrono::steady_clock;

    // Call at the start of a frame; returns the start time to pass to End().
    Clock::time_point Begin()
    {
        const auto now = Clock::now();
        std::lock_guard lock(mutex_);
        if (lastStart_ != Clock::time_point{}) {
            interval_[next_] = static_cast<float>(std::chrono::duration<double, std::milli>(now - lastStart_).count());
            haveInterval_[next_] = true;
        }
        lastStart_ = now;
        return now;
    }

    void End(Clock::time_point start)
    {
        const auto cpu = static_cast<float>(std::chrono::duration<double, std::milli>(Clock::now() - start).count());
        std::lock_guard lock(mutex_);
        cpu_[next_] = cpu;
        haveCpu_[next_] = true;
        next_ = (next_ + 1) % kFrames;
        ++frames_;
    }

    Summary Summarise() const
    {
        std::array<float, kFrames> intervals{};
        Summary s;
        int intervalCount = 0, cpuCount = 0;
        double intervalSum = 0.0, cpuSum = 0.0;
        {
            std::lock_guard lock(mutex_);
            s.frames = frames_;
            for (std::size_t i = 0; i < kFrames; ++i) {
                if (haveInterval_[i]) {
                    intervals[static_cast<std::size_t>(intervalCount++)] = interval_[i];
                    intervalSum += interval_[i];
                    s.frameMsMax = std::max(s.frameMsMax, static_cast<double>(interval_[i]));
                }
                if (haveCpu_[i]) {
                    ++cpuCount;
                    cpuSum += cpu_[i];
                    s.cpuMsMax = std::max(s.cpuMsMax, static_cast<double>(cpu_[i]));
                }
            }
        }
        s.samples = intervalCount;
        if (intervalCount > 0) {
            s.frameMsAverage = intervalSum / intervalCount;
            s.fps = s.frameMsAverage > 0.0 ? 1000.0 / s.frameMsAverage : 0.0;
            const auto end = intervals.begin() + intervalCount;
            const auto rank = std::min<std::ptrdiff_t>(intervalCount - 1, static_cast<std::ptrdiff_t>(intervalCount * 0.99));
            std::nth_element(intervals.begin(), intervals.begin() + rank, end);
            s.frameMsP99 = intervals[static_cast<std::size_t>(rank)];
        }
        if (cpuCount > 0) s.cpuMsAverage = cpuSum / cpuCount;
        return s;
    }

private:
    mutable std::mutex mutex_;
    std::array<float, kFrames> interval_{}, cpu_{};
    std::array<bool, kFrames> haveInterval_{}, haveCpu_{};
    std::size_t next_ = 0;
    std::uint64_t frames_ = 0;
    Clock::time_point lastStart_{};
};

// The process's memory use, read from the operating system.
struct ProcessMemory {
    std::uint64_t workingSetBytes = 0;
    std::uint64_t privateBytes = 0;
    std::uint64_t peakWorkingSetBytes = 0;
};
ProcessMemory ReadProcessMemory();
} // namespace ce
