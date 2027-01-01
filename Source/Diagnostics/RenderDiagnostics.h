#pragma once

// Optional render and stall diagnostics (see docs/RENDER_DIAGNOSTICS.md). Disabled by default: nothing is measured, allocated
// or written unless the environment variable DJEHUTI_RENDER_DIAG names a directory. When it does, every record is one JSON
// line appended to <dir>/render_diag.jsonl and flushed to disk immediately, so the file survives a GPU driver reset or a
// killed process; composed shader sources go to <dir>/glsl/. GPU timing uses asynchronous GL_TIMESTAMP queries read back a
// few frames later (no glFinish, no stalls added); GL debug messages come from KHR_debug when the driver offers it.

#include <juce_core/juce_core.h>
#include <juce_opengl/juce_opengl.h>

#include <atomic>
#include <condition_variable>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <map>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace ce::diagnostics {

using DiagFields = std::initializer_list<std::pair<const char*, juce::var>>;

namespace detail {
// Evaluated once at static-initialisation time: the only cost when diagnostics are off is reading this flag.
inline const bool kRenderDiagEnabled = std::getenv("DJEHUTI_RENDER_DIAG") != nullptr && std::getenv("DJEHUTI_RENDER_DIAG")[0] != '\0';
} // namespace detail

class RenderDiagnostics {
public:
    static bool Enabled() { return detail::kRenderDiagEnabled; }
    static RenderDiagnostics& Instance() { static RenderDiagnostics instance; return instance; }

    // Appends one JSON line {"t": ms since start, "wall", "thread", "cat", ...fields}. Thread-safe; written and flushed by a writer thread.
    void Event(const char* category, DiagFields fields) {
        if (!Enabled()) return;
        auto* object = new juce::DynamicObject();
        juce::var line(object);
        object->setProperty("t", MillisecondsSinceStart());
        object->setProperty("wall", juce::Time::getCurrentTime().toISO8601(true));
        object->setProperty("thread", static_cast<juce::int64>(reinterpret_cast<std::uintptr_t>(juce::Thread::getCurrentThreadId())));
        object->setProperty("cat", juce::String(category));
        for (const auto& [key, value] : fields) object->setProperty(key, value);
        Append(juce::JSON::toString(line, true));
    }

    // Writes text (a composed shader, say) to <dir>/<relativeName> and returns the full path ("" when disabled or on failure).
    juce::String DumpText(const juce::String& relativeName, const juce::String& text) {
        if (!Enabled()) return {};
        const std::lock_guard<std::mutex> lock(mutex_);
        const auto file = Directory().getChildFile(relativeName);
        file.getParentDirectory().createDirectory();
        return file.replaceWithText(text) ? file.getFullPathName() : juce::String();
    }

    // ---- GL-thread API -------------------------------------------------------------------------------------------------

    // Call once when the GL context exists: reports the driver, and routes KHR_debug messages into the log when offered.
    void OnContextCreated() {
        if (!Enabled() || contextReported_) return;
        contextReported_ = true;
        using namespace juce::gl;
        GLint extensionCount = 0;
        glGetIntegerv(GL_NUM_EXTENSIONS, &extensionCount);
        juce::StringArray interesting;
        for (GLint i = 0; i < extensionCount; ++i) {
            const juce::String name(reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, static_cast<GLuint>(i))));
            if (name == "GL_KHR_debug" || name == "GL_ARB_debug_output") hasDebug_ = true;
            if (name == "GL_ATI_meminfo") hasAtiMemInfo_ = true;
            if (name == "GL_ARB_timer_query") hasTimerQuery_ = true;
            if (name.contains("debug") || name.contains("meminfo") || name.contains("timer_query") || name.contains("compress")) interesting.add(name);
        }
        hasTimerQuery_ = hasTimerQuery_ || glQueryCounter != nullptr; // core since GL 3.3, so a core profile may not list the extension
        Event("gl-context", { { "vendor", juce::String(reinterpret_cast<const char*>(glGetString(GL_VENDOR))) },
                              { "renderer", juce::String(reinterpret_cast<const char*>(glGetString(GL_RENDERER))) },
                              { "version", juce::String(reinterpret_cast<const char*>(glGetString(GL_VERSION))) },
                              { "extensionCount", static_cast<int>(extensionCount) },
                              { "extensions", interesting.joinIntoString(" ") }, { "khrDebug", hasDebug_ },
                              { "gpuTimestamps", hasTimerQuery_ }, { "atiMemInfo", hasAtiMemInfo_ } });
        if (hasDebug_ && glDebugMessageCallback != nullptr) {
            glEnable(GL_DEBUG_OUTPUT);
            glDebugMessageCallback(&RenderDiagnostics::DebugCallback, nullptr);
            glDebugMessageControl(GL_DONT_CARE, GL_DONT_CARE, GL_DONT_CARE, 0, nullptr, GL_TRUE);
        }
    }

    // Start of a render frame: collects finished GPU timestamps, resets per-frame counters, samples GPU memory now and then.
    void FrameBegin() {
        if (!Enabled() || !OwnsGpuTiming()) return;
        ++frame_;
        PollGpu();
        draws_ = 0;
        triangles_ = 0;
        lapStart_ = Clock::now();
        frameStart_ = lapStart_;
        sampled_ = frame_ <= 120 || frame_ % 30 == 0;
        IssueTimestamp("frame-begin", 0.0, 0, 0, false);
        const auto sinceSample = std::chrono::duration<double>(lapStart_ - lastMemorySample_).count();
        if (frame_ == 1 || sinceSample >= 2.0) { lastMemorySample_ = lapStart_; SampleGpuMemory(); }
    }

    // Marks the end of a render section: its CPU time, the draws and triangles issued since the previous mark, and (read back
    // a few frames later, asynchronously) its GPU time. Sampled frames and slow sections are logged.
    // The last section a thread finished (any context), so a GL error report can say which pass it followed.
    static const char*& LastSection() { thread_local const char* name = "none"; return name; }

    void Lap(const char* name) {
        if (Enabled()) LastSection() = name;
        if (!Enabled() || !OwnsGpuTiming()) return;
        const auto now = Clock::now();
        const double cpuMs = std::chrono::duration<double, std::milli>(now - lapStart_).count();
        lapStart_ = now;
        const auto draws = draws_;
        const auto triangles = triangles_;
        draws_ = 0;
        triangles_ = 0;
        const bool slow = cpuMs >= 8.0;
        if (sampled_ || slow)
            Event("lap", { { "frame", static_cast<juce::int64>(frame_) }, { "name", name }, { "cpuMs", cpuMs },
                           { "draws", static_cast<juce::int64>(draws) }, { "triangles", static_cast<juce::int64>(triangles) } });
        IssueTimestamp(name, cpuMs, draws, triangles, sampled_ || slow);
    }

    void CountDraw(std::int64_t indices, std::int64_t instances = 1) {
        if (!Enabled()) return;
        ++totalDraws_;
        if (!OwnsGpuTiming()) return;
        ++draws_;
        triangles_ += indices / 3 * instances;
    }

    void CountTextureUpload(std::int64_t bytes) { if (Enabled()) { textureBytes_ += bytes; ++textureUploads_; } }
    // A GPU allocation (buffer, render target, shadow map...) of `bytes`; a free passes a negative size. Per-kind running totals
    // land in every gpu-memory record, and any single allocation of a megabyte or more is logged on its own.
    void Alloc(const char* kind, std::int64_t bytes, const juce::String& detail = {}) {
        if (!Enabled()) return;
        std::int64_t total = 0;
        {
            const std::lock_guard<std::mutex> lock(allocMutex_);
            auto& entry = allocations_[kind];
            entry.first += bytes;
            if (bytes > 0) ++entry.second;
            total = entry.first;
        }
        if (bytes >= 1024 * 1024 || bytes <= -1024 * 1024)
            Event("gpu-alloc", { { "kind", kind }, { "bytes", static_cast<juce::int64>(bytes) }, { "kindTotalBytes", static_cast<juce::int64>(total) }, { "detail", detail } });
    }
    void CountShaderCacheHit() { if (Enabled()) ++shaderCacheHits_; }

    // Free GPU memory in KB (GL_ATI_meminfo): total free, largest free block, per pool; logged with allocation counters.
    void SampleGpuMemory() {
        if (!Enabled() || !OwnsGpuTiming()) return;
        using namespace juce::gl;
        juce::var texture, buffer, renderbuffer;
        if (hasAtiMemInfo_) {
            GLint values[4]{};
            const auto read = [&](GLenum pname) {
                glGetIntegerv(pname, values);
                juce::Array<juce::var> out;
                for (int v : values) out.add(v);
                return juce::var(out);
            };
            buffer = read(0x87FB);        // GL_VBO_FREE_MEMORY_ATI
            texture = read(0x87FC);       // GL_TEXTURE_FREE_MEMORY_ATI
            renderbuffer = read(0x87FD);  // GL_RENDERBUFFER_FREE_MEMORY_ATI
        }
        auto* allocObject = new juce::DynamicObject();
        juce::var allocTotals(allocObject);
        {
            const std::lock_guard<std::mutex> lock(allocMutex_);
            for (const auto& [kind, entry] : allocations_) {
                auto* one = new juce::DynamicObject();
                one->setProperty("bytes", static_cast<juce::int64>(entry.first));
                one->setProperty("allocations", static_cast<juce::int64>(entry.second));
                allocObject->setProperty(juce::Identifier(kind.c_str()), juce::var(one));
            }
        }
        Event("gpu-memory", { { "allocations", allocTotals }, { "frame", static_cast<juce::int64>(frame_) }, { "supported", hasAtiMemInfo_ },
                              { "textureFreeKb", texture }, { "bufferFreeKb", buffer }, { "renderbufferFreeKb", renderbuffer },
                              { "textureUploadsTotal", static_cast<juce::int64>(textureUploads_) },
                              { "textureBytesTotal", static_cast<juce::int64>(textureBytes_) },
                              { "drawsTotal", static_cast<juce::int64>(totalDraws_) },
                              { "shaderCacheHitsTotal", static_cast<juce::int64>(shaderCacheHits_) } });
    }

    // Releases the timestamp query objects (GL thread, before the context goes away).
    void Release() {
        if (!Enabled() || !OwnsGpuTiming()) return;
        using namespace juce::gl;
        for (auto& pending : pending_) if (pending.query != 0) glDeleteQueries(1, &pending.query);
        pending_.clear();
        for (auto query : freeQueries_) glDeleteQueries(1, &query);
        freeQueries_.clear();
    }

    // Times a scope that blocks a thread (a wait on another thread, a synchronous GL read, a long load) and logs it when it lasts
    // at least `thresholdMs`. Costs one flag read when diagnostics are off.
    class ScopedBlock {
    public:
        ScopedBlock(const char* what, double thresholdMs = 5.0) : what_(what), thresholdMs_(thresholdMs) {
            if (Enabled()) start_ = Clock::now();
        }
        ~ScopedBlock() {
            if (!Enabled()) return;
            const double ms = std::chrono::duration<double, std::milli>(Clock::now() - start_).count();
            if (ms >= thresholdMs_) Instance().Event("block", { { "what", what_ }, { "ms", ms }, { "detail", detail_ } });
        }
        void Detail(const juce::String& text) { detail_ = text; }
        ScopedBlock(const ScopedBlock&) = delete;
        ScopedBlock& operator=(const ScopedBlock&) = delete;
    private:
        const char* what_;
        double thresholdMs_;
        juce::String detail_;
        std::chrono::steady_clock::time_point start_{};
    };

    using Clock = std::chrono::steady_clock;

    // For tests: where records go, and an explicit reset of the lazily opened file.
    juce::File LogFile() { return Directory().getChildFile("render_diag.jsonl"); }

private:
    struct Pending {
        GLuint query = 0;
        std::uint64_t frame = 0;
        juce::String name;
        double cpuMs = 0.0;
        std::int64_t draws = 0, triangles = 0;
        bool logIfFast = false;
    };

    RenderDiagnostics() : start_(Clock::now()) {}

    // GPU timestamp queries, frame counters and the pending-query queue belong to one GL context. Another context rendering at
    // the same time (a game client window next to the editor viewport) would read its queries from the wrong context, which
    // fails every poll, and share the queue across threads; found 2026-12-20 when closing a game client hung the editor with
    // the render thread stuck in PollGpu. The first thread to render owns the timing; other contexts are not timed.
    // Owned by context, not thread: JUCE runs several contexts on one shared render thread, so a thread test would let a
    // second context poll queries that belong to the first (found 2026-12-21: GL_INVALID_OPERATION in glGetQueryObjectuiv).
    bool OwnsGpuTiming() {
        const std::size_t me = reinterpret_cast<std::size_t>(juce::OpenGLContext::getCurrentContext()) | 1u;
        std::size_t expected = 0;
        return gpuOwner_.compare_exchange_strong(expected, me) || expected == me;
    }
    std::atomic<std::size_t> gpuOwner_{ 0 };

    double MillisecondsSinceStart() const { return std::chrono::duration<double, std::milli>(Clock::now() - start_).count(); }

    juce::File Directory() {
        if (directory_ == juce::File()) {
            directory_ = juce::File(juce::String::fromUTF8(std::getenv("DJEHUTI_RENDER_DIAG")));
            directory_.createDirectory();
        }
        return directory_;
    }

    // Records are queued here and written by a thread of their own. The writer used to write and FlushFileBuffers every line
    // on the render thread: about 25 ms per record on this machine, several records per sampled frame, which made every
    // section look 25-30 ms long and every "main pass" GPU timestamp gap include the render thread's own file stalls. The
    // measurement was the stall (found 2026-12-21). The writer flushes at least every 200 ms, so a driver hang still
    // leaves its last fraction of a second on disk.
    void Append(const juce::String& line) {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (!writerStarted_) {
                writerStarted_ = true;
                writer_ = std::thread([this] { WriterLoop(); });
            }
            queue_.push_back(line.replaceCharacters("\r\n", "  "));
            if (queue_.size() > 200000) queue_.pop_front();   // bounded: the oldest record goes first
        }
        queueCv_.notify_one();
    }

    void WriterLoop() {
        std::unique_ptr<juce::FileOutputStream> stream;
        for (;;) {
            std::vector<juce::String> batch;
            bool stop = false;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                queueCv_.wait_for(lock, std::chrono::milliseconds(200), [this] { return stopWriter_ || !queue_.empty(); });
                batch.assign(queue_.begin(), queue_.end());
                queue_.clear();
                stop = stopWriter_;
            }
            if (!batch.empty()) {
                if (stream == nullptr) {
                    const auto file = Directory().getChildFile("render_diag.jsonl");
                    stream = std::make_unique<juce::FileOutputStream>(file);
                    if (!stream->openedOk()) stream.reset();
                }
                if (stream != nullptr) {
                    for (const auto& line : batch) stream->writeText(line + "\n", false, false, "\n");
                    stream->flush();
                }
            }
            if (stop) return;
        }
    }

    ~RenderDiagnostics() {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            stopWriter_ = true;
        }
        queueCv_.notify_all();
        if (writer_.joinable()) writer_.join();
    }

    void IssueTimestamp(const char* name, double cpuMs, std::int64_t draws, std::int64_t triangles, bool log) {
        if (!hasTimerQuery_) return;
        using namespace juce::gl;
        if (pending_.size() >= 4096) { // the driver stopped answering: do not grow without bound
            if (pending_.front().query != 0) glDeleteQueries(1, &pending_.front().query);
            pending_.pop_front();
        }
        GLuint query = 0;
        if (!freeQueries_.empty()) { query = freeQueries_.back(); freeQueries_.pop_back(); }
        else glGenQueries(1, &query);
        glQueryCounter(query, GL_TIMESTAMP);
        pending_.push_back({ query, frame_, name, cpuMs, draws, triangles, log });
    }

    // Reads back every finished timestamp, in order; the GPU time of a section is the gap to the previous timestamp.
    void PollGpu() {
        using namespace juce::gl;
        while (!pending_.empty()) {
            auto& front = pending_.front();
            GLuint available = 0;
            glGetQueryObjectuiv(front.query, GL_QUERY_RESULT_AVAILABLE, &available);
            if (!available) break;
            GLuint64 nanoseconds = 0;
            glGetQueryObjectui64v(front.query, GL_QUERY_RESULT, &nanoseconds);
            const bool first = front.name == "frame-begin";
            const double gpuMs = (lastTimestamp_ != 0 && !first && nanoseconds >= lastTimestamp_) ? static_cast<double>(nanoseconds - lastTimestamp_) / 1.0e6 : 0.0;
            if (!first && (front.logIfFast || gpuMs >= 8.0))
                Event("gpu", { { "frame", static_cast<juce::int64>(front.frame) }, { "name", front.name }, { "gpuMs", gpuMs },
                               { "cpuMs", front.cpuMs }, { "draws", front.draws }, { "triangles", front.triangles } });
            lastTimestamp_ = nanoseconds;
            freeQueries_.push_back(front.query);
            pending_.pop_front();
        }
    }

    static void KHRONOS_APIENTRY DebugCallback(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei length,
                                               const GLchar* message, const void*) {
        if (severity == juce::gl::GL_DEBUG_SEVERITY_NOTIFICATION) return;
        Instance().Event("gl-debug", { { "source", static_cast<int>(source) }, { "type", static_cast<int>(type) }, { "id", static_cast<int>(id) },
                                       { "severity", static_cast<int>(severity) },
                                       { "message", juce::String::fromUTF8(message, length > 0 ? length : 0) } });
    }

    std::mutex mutex_;
    std::condition_variable queueCv_;
    std::deque<juce::String> queue_;
    std::thread writer_;
    bool writerStarted_ = false, stopWriter_ = false;
    juce::File directory_;
    Clock::time_point start_, lapStart_{}, frameStart_{};
    std::deque<Pending> pending_;
    std::vector<GLuint> freeQueries_;
    std::mutex allocMutex_;
    std::map<std::string, std::pair<std::int64_t, std::int64_t>> allocations_;   // kind -> {live bytes, allocation count}
    Clock::time_point lastMemorySample_{};
    std::uint64_t lastTimestamp_ = 0;
    std::uint64_t frame_ = 0;
    std::int64_t draws_ = 0, triangles_ = 0;
    std::atomic<std::int64_t> totalDraws_{ 0 }, textureUploads_{ 0 }, textureBytes_{ 0 }, shaderCacheHits_{ 0 };
    bool sampled_ = false, contextReported_ = false, hasDebug_ = false, hasAtiMemInfo_ = false, hasTimerQuery_ = false;
};

} // namespace ce::diagnostics
