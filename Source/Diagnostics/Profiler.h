#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>

#include <juce_core/juce_core.h>

namespace ce::diagnostics
{
// Per-system cost (O-8-b, docs/PROFILER.md): named sections timed inside a repeating unit of work (a drawn frame, a
// simulation tick), kept as the last kWindow units per section in fixed memory. Any thread may add time; one thread
// closes each unit (EndUnit); any thread reads a summary (Describe). At most kSections names; later names are counted
// under "other".
class Profiler final
{
public:
    static constexpr int kSections = 96;
    static constexpr int kWindow = 120;
    using Clock = std::chrono::steady_clock;

    explicit Profiler(juce::String unitName) : unit_(std::move(unitName)) {}

    // The section's index (registering it the first time; the last slot when the table is full).
    int Section(const std::string& name, const char* group = "");
    void Add(int section, double milliseconds, int calls = 1);
    void Add(const std::string& name, const char* group, double milliseconds) { Add(Section(name, group), milliseconds); }
    // Closes the current unit: its section totals become one sample each.
    void EndUnit(double unitMilliseconds);

    // { unit, units, unitMsAverage, unitMsMax, sections: [{name, group, msAverage, msMax, callsAverage, share}] }, the
    // sections sorted by average cost, those with no time in the window left out.
    [[nodiscard]] juce::var Describe() const;

    // Times consecutive stretches of one unit: Lap("x") charges the time since the previous lap (or construction) to x.
    class Laps final
    {
    public:
        explicit Laps(Profiler& profiler) : profiler_(profiler), last_(Clock::now()), start_(last_) {}
        void Lap(const char* name, const char* group = "")
        {
            const auto now = Clock::now();
            profiler_.Add(profiler_.Section(name, group), std::chrono::duration<double, std::milli>(now - last_).count());
            last_ = now;
        }
        [[nodiscard]] double Elapsed() const { return std::chrono::duration<double, std::milli>(Clock::now() - start_).count(); }
    private:
        Profiler& profiler_;
        Clock::time_point last_, start_;
    };

private:
    struct Slot {
        std::atomic<std::int64_t> nanos{ 0 };
        std::atomic<int> calls{ 0 };
        std::array<float, kWindow> ms{};
        std::array<std::uint16_t, kWindow> callCount{};
    };

    juce::String unit_;
    mutable std::mutex mutex_;
    std::unordered_map<std::string, int> index_;
    std::array<std::string, kSections> names_;
    std::array<std::string, kSections> groups_;
    std::atomic<int> count_{ 0 };
    std::array<Slot, kSections> slots_;
    std::array<float, kWindow> unitMs_{};
    int next_ = 0;
    int filled_ = 0;
    std::uint64_t units_ = 0;
};

} // namespace ce::diagnostics
