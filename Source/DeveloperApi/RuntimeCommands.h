#pragma once

#include "Json.h"
#include <functional>

namespace ce::developer
{
inline constexpr int maxStepTicks = 120;

enum class Phase { stopped, running, paused };
enum class Source { authored, fixture };
enum class RuntimeAction { inspect, start, pause, step, resume, stop, uiInspect, uiInput, vrInspect, vrInput, patch,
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
    std::function<Value(const Value&)> inspectClient;
    std::function<bool(const Value&)> injectClient;
    std::function<Value()> captureClient;
    // audio.capture records the next {seconds} (0.1..30) of the newest client's sound mix to logs/captures/*.wav.
    std::function<Value(const Value&)> captureClientAudio;
    // runtime.patch: swaps every changed Behavior Pod and plugin into the running game (docs/LIVE_PATCHING.md) and reports
    // what it did. The editor patches its Play world and every game client; the server patches its world.
    std::function<Value()> patch;
};

// Owned by the host's Engine thread. The editor transport buttons and the
// developer dispatcher use these same operations.
class RuntimeCommands {
public:
    explicit RuntimeCommands(RuntimeOperations operations) : operations_(std::move(operations)) {}
    Value Execute(RuntimeAction action, Source source = Source::authored, int ticks = 0, const Value& arguments = Object());
    [[nodiscard]] bool SupportsUi() const { return static_cast<bool>(operations_.inspectUi); }
    Value InspectUi(const Value& arguments = Object()) const;
    bool InjectUi(const Value& command) const;
    [[nodiscard]] bool SupportsVr() const { return static_cast<bool>(operations_.inspectVr); }
    Value InspectVr(const Value& arguments = Object()) const;
    bool InjectVr(const Value& command) const;
    [[nodiscard]] bool SupportsClients() const { return static_cast<bool>(operations_.openClient); }
    Value Client(RuntimeAction action, const Value& arguments) const;
    [[nodiscard]] bool SupportsPatch() const { return static_cast<bool>(operations_.patch); }
    Value Patch() const;

private:
    Value Inspect(const Value& arguments = Object()) const;
    RuntimeOperations operations_;
    String session_;
    String source_;
    String lastError_;
};
} // namespace ce::developer
