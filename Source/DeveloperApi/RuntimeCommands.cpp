#include "RuntimeCommands.h"

namespace ce::developer
{
Value RuntimeCommands::InspectUi() const
{
    if (!operations_.inspectUi) Reject("unsupported","This runtime has no game UI.",409);
    return operations_.inspectUi();
}
bool RuntimeCommands::InjectUi(const Value& command) const
{
    if (!operations_.injectUi) Reject("unsupported","This runtime has no game UI input.",409);
    return operations_.injectUi(command);
}

Value RuntimeCommands::InspectVr() const
{
    if (!operations_.inspectVr) Reject("unsupported","This runtime has no VR presentation.",409);
    return operations_.inspectVr();
}
bool RuntimeCommands::InjectVr(const Value& command) const
{
    if (!operations_.injectVr) Reject("unsupported","This runtime has no simulated VR input.",409);
    return operations_.injectVr(command);
}
Value RuntimeCommands::Client(RuntimeAction action, const Value& arguments) const
{
    if (!operations_.openClient) Reject("unsupported","This runtime has no game client windows.",409);
    switch (action) {
    case RuntimeAction::clientOpen: return operations_.openClient(arguments);
    case RuntimeAction::clientClose: return Object({{"closed",operations_.closeClients()}});
    case RuntimeAction::clientInspect: return operations_.inspectClient();
    case RuntimeAction::clientInput: return Object({{"handled",operations_.injectClient(arguments)}});
    case RuntimeAction::clientCapture: return operations_.captureClient();
    case RuntimeAction::clientAudioCapture:
        if (!operations_.captureClientAudio) Reject("unsupported","This runtime cannot record client audio.",409);
        return operations_.captureClientAudio(arguments);
    default: Reject("unsupported","Not a game client command.",400);
    }
    return {};
}

Value RuntimeCommands::Inspect() const
{
    const auto state = operations_.phase();
    const char* phase = state == Phase::running ? "running" : state == Phase::paused ? "paused" : "stopped";
    return Object({{"session", session_}, {"state", phase}, {"source", source_},
                   {"tick", Decimal(operations_.tick())}, {"lastError", lastError_},
                   {"diagnostics", operations_.diagnostics ? operations_.diagnostics() : Object()}});
}

Value RuntimeCommands::Patch() const
{
    if (!operations_.patch) Reject("unavailable", "This host cannot patch a running game.", 409);
    return operations_.patch();
}

Value RuntimeCommands::Execute(RuntimeAction action, Source source, int ticks)
{
    if (action == RuntimeAction::inspect)
        return Inspect();
    const auto phase = operations_.phase();
    const auto require = [&](Phase expected) {
        if (phase != expected)
            Reject("invalid_transition", "The command is unavailable in the current runtime state.", 409);
    };
    const auto failed = [&](const char* message) {
        lastError_ = message;
        Reject("operation_failed", message, 409);
    };
    switch (action) {
        case RuntimeAction::start:
            require(Phase::stopped);
            if (!operations_.start(source))
                failed("The Engine could not start the selected runtime source.");
            session_ = juce::Uuid().toString();
            source_ = source == Source::fixture ? "fixture" : "authored";
            break;
        case RuntimeAction::pause:
            require(Phase::running);
            operations_.pause();
            break;
        case RuntimeAction::resume:
            require(Phase::paused);
            if (!operations_.resume())
                failed("The Engine could not resume the runtime.");
            break;
        case RuntimeAction::step: {
            require(Phase::paused);
            if (ticks < 1 || ticks > maxStepTicks)
                Reject("invalid_input", "Ticks must be between 1 and 120.");
            const auto before = operations_.tick();
            for (int i = 0; i < ticks; ++i)
                operations_.frame();
            if (operations_.tick() - before != static_cast<std::uint64_t>(ticks))
                failed("The Engine did not advance the requested tick count.");
            lastError_.clear();
            auto result = Inspect();
            Put(result, "advanced", ticks);
            return result;
        }
        case RuntimeAction::stop:
            if (phase == Phase::stopped)
                Reject("invalid_transition", "There is no active runtime to stop.", 409);
            if (!operations_.stop())
                failed("The Engine could not restore its stopped state.");
            break;
        case RuntimeAction::inspect:
        case RuntimeAction::uiInspect:
        case RuntimeAction::uiInput:
        case RuntimeAction::vrInspect:
        case RuntimeAction::vrInput:
            break;
    }
    lastError_.clear();
    return Inspect();
}
} // namespace ce::developer
