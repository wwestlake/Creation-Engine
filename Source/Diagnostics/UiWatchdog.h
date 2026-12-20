#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>
#include <JuceHeader.h>

#include "StartupStatus.h"
#include "ThreadStackSampler.h"

namespace ce::diagnostics
{
// Writes to the log when the message thread stops answering ("Not Responding" in Windows terms) and again when it
// recovers, with how long it was stuck and the last thing the Engine reported doing. It only observes: a worker thread
// compares the message thread's heartbeat (a 250 ms timer) with the clock every second.
class UiWatchdog final : private juce::Timer
{
public:
    explicit UiWatchdog(double stallSeconds = 3.0) : stallSeconds_(stallSeconds), messageThreadId_(juce::Thread::getCurrentThreadId())
    {
        beat();
        startTimer(250);
        worker_ = std::thread([this] {
            bool stalled = false;
            double since = 0.0, nextSample = 0.0;
            int samples = 0;
            while (!stop_.load()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                const auto now = juce::Time::getMillisecondCounterHiRes() / 1000.0;
                const auto last = lastBeat_.load();
                if (!stalled && now - last >= stallSeconds_) {
                    stalled = true; since = last; samples = 0; nextSample = now;
                    juce::Logger::writeToLog("[watchdog] The message thread has not responded for " + juce::String(now - last, 1)
                        + " s. Last activity: " + lastActivity());
                } else if (stalled && last > since) {
                    stalled = false;
                    juce::Logger::writeToLog("[watchdog] The message thread responded again after " + juce::String(last - since, 1) + " s.");
                    StartupStatus::instance().setStall(0.0, {});
                }
                if (stalled) {
                    // Name what the message thread is doing: sample its stack at the start of a stall and then less and less often.
                    std::string where;
                    if (now >= nextSample && samples < 12) {
                        where = sampleThreadStack(static_cast<unsigned long>(reinterpret_cast<std::uintptr_t>(messageThreadId_)), 24);
                        if (!where.empty()) {
                            juce::Logger::writeToLog("[watchdog] Message thread stack after " + juce::String(now - since, 1) + " s:\n"
                                + juce::String(where).trimEnd());
                            blocking_ = summarise(where);
                        }
                        ++samples;
                        nextSample = now + (samples < 3 ? 2.0 : samples < 6 ? 6.0 : 20.0);
                    }
                    StartupStatus::instance().setStall(now - last, juce::String(blocking_).trim().toStdString());
                }
            }
        });
    }
    ~UiWatchdog() override { stop_.store(true); stopTimer(); if (worker_.joinable()) worker_.join(); }

    // Anything may call this to say what it is about to do; the watchdog quotes the latest one when a stall starts.
    void note(const juce::String& activity) { const juce::ScopedLock guard(lock_); activity_ = activity; }

private:
    // One line for the health endpoint: the innermost frame of the Engine's own code (not JUCE, the C++ library or the OS), with the
    // innermost frame in brackets when that is somewhere else, e.g. "SuiteVfsServiceClient::readProjectEntry [WININET.dll!InternetReadFile]".
    static std::string summarise(const std::string& stack)
    {
        std::string first, own;
        std::size_t start = 0;
        while (start < stack.size()) {
            auto end = stack.find('\n', start);
            if (end == std::string::npos) end = stack.size();
            auto line = stack.substr(start, end - start);
            start = end + 1;
            while (!line.empty() && line.front() == ' ') line.erase(0, 1);
            if (line.empty()) continue;
            if (first.empty()) first = line;
            if (own.empty() && line.rfind("DjehutiEngineEditor.exe!", 0) == 0 && line.find("juce::") == std::string::npos && line.find("std::") == std::string::npos)
                own = line.substr(std::string("DjehutiEngineEditor.exe!").size());
        }
        return own.empty() ? first : own + " [" + first + "]";
    }
    void timerCallback() override { beat(); }
    void beat() { lastBeat_.store(juce::Time::getMillisecondCounterHiRes() / 1000.0); }
    juce::String lastActivity() { const juce::ScopedLock guard(lock_); return activity_.isEmpty() ? juce::String("none reported") : activity_; }

    double stallSeconds_;
    juce::Thread::ThreadID messageThreadId_;
    std::string blocking_; // worker thread only
    std::atomic<double> lastBeat_{0.0};
    std::atomic<bool> stop_{false};
    std::thread worker_;
    juce::CriticalSection lock_;
    juce::String activity_;
};
} // namespace ce::diagnostics
