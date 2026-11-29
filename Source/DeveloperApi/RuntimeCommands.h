#pragma once

#include "Json.h"
#include <functional>

namespace ce::developer
{
inline constexpr int maxStepTicks = 120;

enum class Phase { stopped, running, paused };
enum class Source { authored, fixture };
enum class RuntimeAction { inspect, start, pause, step, resume, stop, uiInspect, uiInput, vrInspect, vrInput };

struct RuntimeOperations {
    std::function<Phase()> phase;
    std::function<std::uint64_t()> tick;
    std::function<bool(Source)> start;
    std::function<void()> pause;
    std::function<bool()> resume;
    std::function<bool()> stop;
    // Runs the normal simulation frame while leaving the host paused.
    std::function<void()> frame;
    std::function<Value()> diagnostics;
    std::function<Value()> inspectUi;
    std::function<bool(const Value&)> injectUi;
    std::function<Value()> inspectVr;
    std::function<bool(const Value&)> injectVr;
};

// Owned by the host's Engine thread. The editor transport buttons and the
// developer dispatcher use these same operations.
class RuntimeCommands {
public:
    explicit RuntimeCommands(RuntimeOperations operations) : operations_(std::move(operations)) {}
    Value Execute(RuntimeAction action, Source source = Source::authored, int ticks = 0);
    [[nodiscard]] bool SupportsUi() const { return static_cast<bool>(operations_.inspectUi); }
    Value InspectUi() const;
    bool InjectUi(const Value& command) const;
    [[nodiscard]] bool SupportsVr() const { return static_cast<bool>(operations_.inspectVr); }
    Value InspectVr() const;
    bool InjectVr(const Value& command) const;

private:
    Value Inspect() const;
    RuntimeOperations operations_;
    String session_;
    String source_;
    String lastError_;
};
} // namespace ce::developer
