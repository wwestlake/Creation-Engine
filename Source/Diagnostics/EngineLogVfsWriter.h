#pragma once

#include <JuceHeader.h>

#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

namespace creation::assets { class ProjectSession; }

namespace ce::diagnostics {

// Durable half of EngineLog: periodically drains new entries (via
// EngineLog::ConsumeSince) and appends them, as plain formatted text
// lines, to the active project's VFS at a fixed logical path -- NOT
// registered as a browsable AssetKind (a running log isn't a "thing" the
// Content Browser should list), just a raw entry read back on demand
// (e.g. "open the log file" tooling, not built yet -- this is the
// writing half only, per the instruction not to build more than asked).
//
// Best-effort: a failed flush is silently retried next tick with a
// growing backlog rather than raising an error -- this is diagnostic
// data, not something worth interrupting the user over.
class EngineLogVfsWriter final : private juce::Timer {
public:
    ~EngineLogVfsWriter() override;

    // Pass the newly-opened project's session to start periodic flushing
    // against it (flushing whatever was pending against the PREVIOUS
    // session first, if any); pass nullptr when a project closes to stop.
    void SetSession(creation::assets::ProjectSession* session);

private:
    void timerCallback() override;
    void FlushNow();          // message thread: only gathers new entries (cheap), never touches the VFS.
    void GatherEntries();
    void Persist();           // does the VFS read/trim/write; runs on the worker (or the caller in SetSession).
    void WorkerLoop();

    // The worker never touches the shared ProjectSession (its write path mutates unsynchronised members): it keeps the
    // project id and talks to the VFS service through a client of its own.
    juce::String projectId_;
    bool active_ = false;
    creation::assets::ProjectSession* session_ = nullptr;   // identity only: "is a project attached" for the message thread
    std::size_t cursor_ = 0;

    std::mutex pendingMutex_;
    std::condition_variable pendingCv_;
    std::vector<juce::String> pending_;   // bounded by kMaxPendingLines; oldest dropped first.
    std::size_t droppedLines_ = 0;
    std::mutex ioMutex_;                  // serialises Persist() and guards session_ use.
    std::thread worker_;
    bool stopWorker_ = false;
    static constexpr std::size_t kMaxPendingLines = 20000;

    static constexpr int kFlushIntervalMs = 5000;
    static constexpr std::int64_t kMaxLogFileBytes = 2 * 1024 * 1024; // soft cap; oldest lines trimmed past this.
};

} // namespace ce::diagnostics
