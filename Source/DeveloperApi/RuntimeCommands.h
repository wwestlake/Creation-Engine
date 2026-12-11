#pragma once

#include "Json.h"
#include <functional>

namespace ce::developer
{
inline constexpr int maxStepTicks = 120;

enum class Phase { stopped, running, paused };
enum class Source { authored, fixture };
enum class RuntimeAction { inspect, start, pause, step, resume, stop, uiInspect, uiInput, vrInspect, vrInput,
    clientOpen, clientClose, clientInspect, clientInput, clientCapture, clientAudioCapture };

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
    // Editor only: the game client windows (Game > Run, Game > Run in VR), driven without the operator's mouse or keyboard.
    // open starts one ({vr}); close ends all of them; the rest act on the newest. input holds desktop actions and adds mouse
    // look ({actions:{name:perMille}, lookX, lookY}); capture writes the next drawn frame to a PNG and returns its path.
    std::function<Value(const Value&)> openClient;
    std::function<bool()> closeClients;
    std::function<Value()> inspectClient;
    std::function<bool(const Value&)> injectClient;
    std::function<Value()> captureClient;
    // audio.capture records the next {seconds} (0.1..30) of the newest client's sound mix to logs/captures/*.wav.
    std::function<Value(const Value&)> captureClientAudio;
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
    [[nodiscard]] bool SupportsClients() const { return static_cast<bool>(operations_.openClient); }
    Value Client(RuntimeAction action, const Value& arguments) const;

private:
    Value Inspect() const;
    RuntimeOperations operations_;
    String session_;
    String source_;
    String lastError_;
};
} // namespace ce::developer
