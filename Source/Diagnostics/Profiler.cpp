#include "Diagnostics/Profiler.h"

#include <algorithm>
#include <vector>

namespace ce::diagnostics
{

int Profiler::Section(const std::string& name, const char* group)
{
    std::lock_guard lock(mutex_);
    if (const auto found = index_.find(name); found != index_.end()) return found->second;
    int slot = count_.load(std::memory_order_relaxed);
    if (slot >= kSections - 1) {
        // Full: everything further is charged to the last slot.
        slot = kSections - 1;
        if (names_[slot].empty()) { names_[slot] = "other"; groups_[slot] = ""; count_.store(kSections, std::memory_order_relaxed); }
        return slot;
    }
    names_[slot] = name;
    groups_[slot] = group != nullptr ? group : "";
    index_.emplace(name, slot);
    count_.store(slot + 1, std::memory_order_release);
    return slot;
}

void Profiler::Add(int section, double milliseconds, int calls)
{
    if (section < 0 || section >= kSections) return;
    slots_[section].nanos.fetch_add(static_cast<std::int64_t>(milliseconds * 1.0e6), std::memory_order_relaxed);
    slots_[section].calls.fetch_add(calls, std::memory_order_relaxed);
}

void Profiler::EndUnit(double unitMilliseconds)
{
    std::lock_guard lock(mutex_);
    const int count = std::min(count_.load(std::memory_order_acquire), kSections);
    for (int s = 0; s < count; ++s) {
        auto& slot = slots_[s];
        slot.ms[next_] = static_cast<float>(slot.nanos.exchange(0, std::memory_order_relaxed) / 1.0e6);
        slot.callCount[next_] = static_cast<std::uint16_t>(std::min(65535, slot.calls.exchange(0, std::memory_order_relaxed)));
    }
    unitMs_[next_] = static_cast<float>(unitMilliseconds);
    next_ = (next_ + 1) % kWindow;
    filled_ = std::min(kWindow, filled_ + 1);
    ++units_;
}

juce::var Profiler::Describe() const
{
    struct Row { std::string name, group; double average = 0.0, maximum = 0.0, calls = 0.0; };
    std::vector<Row> rows;
    double unitAverage = 0.0, unitMaximum = 0.0;
    int filled = 0;
    std::uint64_t units = 0;
    {
        std::lock_guard lock(mutex_);
        filled = filled_;
        units = units_;
        for (int i = 0; i < filled; ++i) {
            unitAverage += unitMs_[i];
            unitMaximum = std::max(unitMaximum, static_cast<double>(unitMs_[i]));
        }
        if (filled > 0) unitAverage /= filled;
        const int count = std::min(count_.load(std::memory_order_acquire), kSections);
        for (int s = 0; s < count; ++s) {
            Row row{ names_[s], groups_[s] };
            for (int i = 0; i < filled; ++i) {
                row.average += slots_[s].ms[i];
                row.maximum = std::max(row.maximum, static_cast<double>(slots_[s].ms[i]));
                row.calls += slots_[s].callCount[i];
            }
            if (filled > 0) { row.average /= filled; row.calls /= filled; }
            if (row.maximum > 0.0) rows.push_back(std::move(row));
        }
    }
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.average > b.average; });
    juce::Array<juce::var> sections;
    for (const auto& row : rows) {
        auto* object = new juce::DynamicObject();
        object->setProperty("name", juce::String(row.name));
        object->setProperty("group", juce::String(row.group));
        object->setProperty("msAverage", row.average);
        object->setProperty("msMax", row.maximum);
        object->setProperty("callsAverage", row.calls);
        object->setProperty("share", unitAverage > 0.0 ? row.average / unitAverage : 0.0);
        sections.add(juce::var(object));
    }
    auto* result = new juce::DynamicObject();
    result->setProperty("unit", unit_);
    result->setProperty("units", static_cast<juce::int64>(units));
    result->setProperty("window", filled);
    result->setProperty("unitMsAverage", unitAverage);
    result->setProperty("unitMsMax", unitMaximum);
    result->setProperty("sections", sections);
    return juce::var(result);
}

} // namespace ce::diagnostics
