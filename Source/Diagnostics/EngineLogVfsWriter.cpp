#include "Diagnostics/EngineLogVfsWriter.h"

#include <creation/assets/ProjectSession.h>
#include <creation/services/SuiteVfsServiceClient.h>

#include "Diagnostics/EngineLog.h"

namespace ce::diagnostics {

namespace {
const juce::String kLogicalPath = "Logs/engine.log";
}

EngineLogVfsWriter::~EngineLogVfsWriter() {
    stopTimer();
    {
        std::lock_guard<std::mutex> lock(pendingMutex_);
        stopWorker_ = true;
    }
    pendingCv_.notify_all();
    if (worker_.joinable()) worker_.join();
}

void EngineLogVfsWriter::SetSession(creation::assets::ProjectSession* session) {
    if (active_) { // don't drop what's pending against the outgoing project.
        GatherEntries();
        Persist();
    }
    {
        std::lock_guard<std::mutex> io(ioMutex_);
        session_ = session;
        active_ = session != nullptr && session->isValid();
        projectId_ = active_ ? session->getProjectId() : juce::String();
    }
    if (session != nullptr) {
        if (!worker_.joinable()) worker_ = std::thread([this] { WorkerLoop(); });
        startTimer(kFlushIntervalMs);
    } else {
        stopTimer();
    }
}

void EngineLogVfsWriter::timerCallback() {
    FlushNow();
}

void EngineLogVfsWriter::FlushNow() {
    GatherEntries();
    pendingCv_.notify_one();
}

void EngineLogVfsWriter::GatherEntries() {
    const auto newEntries = EngineLog::Instance().ConsumeSince(cursor_);
    if (newEntries.empty()) return;
    std::lock_guard<std::mutex> lock(pendingMutex_);
    for (const auto& entry : newEntries) pending_.push_back(entry.ToLine());
    if (pending_.size() > kMaxPendingLines) {
        const auto drop = pending_.size() - kMaxPendingLines;
        pending_.erase(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(drop));
        droppedLines_ += drop;
    }
}

void EngineLogVfsWriter::WorkerLoop() {
    for (;;) {
        {
            std::unique_lock<std::mutex> lock(pendingMutex_);
            pendingCv_.wait(lock, [this] { return stopWorker_ || !pending_.empty(); });
            if (stopWorker_) return;
        }
        Persist();
        // Do not spin when a flush keeps failing: wait for the next timer tick.
        std::unique_lock<std::mutex> lock(pendingMutex_);
        pendingCv_.wait_for(lock, std::chrono::milliseconds(kFlushIntervalMs), [this] { return stopWorker_; });
        if (stopWorker_) return;
    }
}

void EngineLogVfsWriter::Persist() {
    std::lock_guard<std::mutex> io(ioMutex_);
    std::vector<juce::String> lines;
    std::size_t dropped = 0;
    {
        std::lock_guard<std::mutex> lock(pendingMutex_);
        lines.swap(pending_);
        dropped = droppedLines_;
        droppedLines_ = 0;
    }
    if (lines.empty() && dropped == 0) return;
    if (!active_) return; // diagnostic data: best effort.

    creation::services::SuiteVfsServiceClient client;
    const auto requeue = [&] {   // a failed flush is retried on the next tick; the backlog stays bounded
        std::lock_guard<std::mutex> lock(pendingMutex_);
        pending_.insert(pending_.begin(), lines.begin(), lines.end());
        if (pending_.size() > kMaxPendingLines) {
            droppedLines_ += pending_.size() - kMaxPendingLines;
            pending_.erase(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(pending_.size() - kMaxPendingLines));
        }
    };
    if (!client.discover()) { requeue(); return; }
    juce::MemoryBlock data;
    client.readProjectEntry(projectId_, kLogicalPath, data);
    juce::String added;
    if (dropped > 0) added << "[log] " << juce::String(static_cast<juce::int64>(dropped)) << " lines dropped (backlog bound)" << juce::newLine;
    for (const auto& line : lines) added << line << juce::newLine;
    data.append(added.toRawUTF8(), added.getNumBytesAsUTF8());

    // Size-based rotation on raw bytes: cut at the first line start past the
    // excess, so the file stays valid text. One pass, no per-line copies.
    if (data.getSize() > static_cast<std::size_t>(kMaxLogFileBytes)) {
        const auto keep = static_cast<std::size_t>(kMaxLogFileBytes) * 3 / 4;
        const char* bytes = static_cast<const char*>(data.getData());
        std::size_t cut = data.getSize() - keep;
        while (cut < data.getSize() && bytes[cut - 1] != '\n') ++cut;
        juce::MemoryBlock trimmed(bytes + cut, data.getSize() - cut);
        data = std::move(trimmed);
    }
    if (!client.writeProjectEntry(projectId_, kLogicalPath, data)) requeue();
}

} // namespace ce::diagnostics
