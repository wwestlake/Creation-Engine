#pragma once

#include <atomic>
#include <chrono>
#include <thread>
#include <JuceHeader.h>

namespace ce::diagnostics
{
// Writes to the log when the message thread stops answering ("Not Responding" in Windows terms) and again when it
// recovers, with how long it was stuck and the last thing the Engine reported doing. It only observes: a worker thread
// compares the message thread's heartbeat (a 250 ms timer) with the clock every second.
class UiWatchdog final : private juce::Timer
{
public:
    explicit UiWatchdog(double stallSeconds = 3.0) : stallSeconds_(stallSeconds)
    {
        beat();
        startTimer(250);
        worker_ = std::thread([this] {
            bool stalled = false;
            double since = 0.0;
            while (!stop_.load()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                const auto now = juce::Time::getMillisecondCounterHiRes() / 1000.0;
                const auto last = lastBeat_.load();
                if (!stalled && now - last >= stallSeconds_) {
                    stalled = true; since = last;
                    juce::Logger::writeToLog("[watchdog] The message thread has not responded for " + juce::String(now - last, 1)
                        + " s. Last activity: " + lastActivity());
                } else if (stalled && last > since) {
                    stalled = false;
                    juce::Logger::writeToLog("[watchdog] The message thread responded again after " + juce::String(last - since, 1) + " s.");
                }
            }
        });
    }
    ~UiWatchdog() override { stop_.store(true); stopTimer(); if (worker_.joinable()) worker_.join(); }

    // Anything may call this to say what it is about to do; the watchdog quotes the latest one when a stall starts.
    void note(const juce::String& activity) { const juce::ScopedLock guard(lock_); activity_ = activity; }

private:
    void timerCallback() override { beat(); }
    void beat() { lastBeat_.store(juce::Time::getMillisecondCounterHiRes() / 1000.0); }
    juce::String lastActivity() { const juce::ScopedLock guard(lock_); return activity_.isEmpty() ? juce::String("none reported") : activity_; }

    double stallSeconds_;
    std::atomic<double> lastBeat_{0.0};
    std::atomic<bool> stop_{false};
    std::thread worker_;
    juce::CriticalSection lock_;
    juce::String activity_;
};
} // namespace ce::diagnostics
