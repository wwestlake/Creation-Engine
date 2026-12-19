#include "RuntimeCommands.h"

#include <algorithm>
#include <set>

namespace ce::developer
{
namespace
{
bool IsFull(const Value& arguments)
{
    return Get(arguments, "detail").toString() == "full";
}

std::set<std::string> IncludeSet(const Value& arguments)
{
    std::set<std::string> out;
    if (const auto* list = Get(arguments, "include").getArray())
        for (const auto& item : *list) out.insert(item.toString().toStdString());
    return out;
}

bool Wants(const std::set<std::string>& include, bool full, const char* name)
{
    return full || include.contains(name);
}

bool HasProp(const Value& value, const char* name)
{
    const auto* object = value.getDynamicObject();
    return object != nullptr && object->hasProperty(juce::Identifier(name));
}

void CopyIfPresent(const Value& from, Value& to, const char* name)
{
    if (HasProp(from, name)) Put(to, name, Get(from, name));
}
} // namespace

Value RuntimeCommands::InspectUi(const Value& arguments) const
{
    if (!operations_.inspectUi) Reject("unsupported","This runtime has no game UI.",409);
    const auto full = IsFull(arguments);
    const auto include = IncludeSet(arguments);
    const auto instanceFilter = Get(arguments, "instance").toString();
    const auto componentFilter = Get(arguments, "component").toString();
    const auto kindFilter = Get(arguments, "kind").toString();
    const auto searchFilter = Get(arguments, "search").toString();
    const bool visibleOnly = static_cast<bool>(Get(arguments, "visibleOnly"));
    const bool hasLimit = HasProp(arguments, "limit");
    const int limit = hasLimit ? std::clamp(static_cast<int>(Get(arguments, "limit")), 1, 500) : 50;
    const int offset = HasProp(arguments, "offset") ? std::max(0, static_cast<int>(Get(arguments, "offset"))) : 0;

    const auto raw = operations_.inspectUi();
    if (full && instanceFilter.isEmpty() && componentFilter.isEmpty() && kindFilter.isEmpty()
        && searchFilter.isEmpty() && !visibleOnly && !hasLimit && offset == 0)
        return raw;

    const bool targeted = instanceFilter.isNotEmpty() || componentFilter.isNotEmpty()
        || kindFilter.isNotEmpty() || searchFilter.isNotEmpty();
    const bool includeComponents = full || include.contains("components") || targeted;

    auto out = Object();
    for (const auto* key : { "viewportWidth", "viewportHeight", "immersive", "virtualKeyboard",
                             "scriptError", "packageError", "validationError", "callbacks", "requests", "submitted" })
        CopyIfPresent(raw, out, key);

    if (Wants(include, full, "timing")) {
        for (const auto* key : { "localValues", "publishedValues", "instantiateUs", "bindingUs", "inputUs", "renderUs", "worldTextures" })
            CopyIfPresent(raw, out, key);
    }
    if (Wants(include, full, "resources")) CopyIfPresent(raw, out, "resources");
    if (Wants(include, full, "localization")) CopyIfPresent(raw, out, "localization");

    const auto* rawInstances = Get(raw, "instances").getArray();
    int totalInstances = 0;
    int visibleCount = 0;
    juce::Array<Value> matchedInstances;
    if (rawInstances != nullptr) {
        totalInstances = rawInstances->size();
        for (const auto& inst : *rawInstances) {
            const bool shown = static_cast<bool>(Get(inst, "visible"));
            if (shown) ++visibleCount;
            const auto id = Get(inst, "id").toString();
            if (instanceFilter.isNotEmpty() && id != instanceFilter) continue;
            if (visibleOnly && !shown) continue;

            const auto* rawComponents = Get(inst, "components").getArray();
            const int compTotal = rawComponents != nullptr ? rawComponents->size() : 0;

            juce::Array<Value> filteredComponents;
            int compMatchedTotal = compTotal;
            if (includeComponents && rawComponents != nullptr) {
                juce::Array<Value> allMatching;
                const bool hasCompFilter = componentFilter.isNotEmpty() || kindFilter.isNotEmpty() || searchFilter.isNotEmpty();
                for (const auto& comp : *rawComponents) {
                    const auto cid = Get(comp, "id").toString();
                    const auto ckind = Get(comp, "kind").toString();
                    if (componentFilter.isNotEmpty() && cid != componentFilter) continue;
                    if (kindFilter.isNotEmpty() && !ckind.equalsIgnoreCase(kindFilter)) continue;
                    if (searchFilter.isNotEmpty()) {
                        const auto textVal = Get(Get(comp, "properties"), "text").toString();
                        if (!cid.containsIgnoreCase(searchFilter) && !textVal.containsIgnoreCase(searchFilter)
                            && !id.containsIgnoreCase(searchFilter))
                            continue;
                    }
                    allMatching.add(comp);
                }
                if (hasCompFilter && allMatching.isEmpty() && instanceFilter.isEmpty()) continue;
                compMatchedTotal = allMatching.size();
                if (instanceFilter.isNotEmpty() && (hasLimit || offset > 0)) {
                    for (int i = offset; i < allMatching.size() && filteredComponents.size() < limit; ++i)
                        filteredComponents.add(allMatching[i]);
                } else {
                    filteredComponents = std::move(allMatching);
                }
            } else if (searchFilter.isNotEmpty() && !id.containsIgnoreCase(searchFilter)) {
                continue;
            }

            if (full && !hasLimit && offset == 0 && !targeted) {
                matchedInstances.add(inst);
                continue;
            }
            auto row = Object();
            for (const auto* key : { "id", "canvas", "mode", "visible", "layer", "anchor", "vrAttachment", "focus", "hovered" }) {
                if (HasProp(inst, key)) {
                    const auto v = Get(inst, key);
                    if (!v.isString() || v.toString().isNotEmpty() || std::string_view(key) == "id")
                        Put(row, key, v);
                }
            }
            if (full || targeted) {
                for (const auto* key : { "width", "height", "vrScale", "vrInteractive", "captured", "layoutUs" })
                    CopyIfPresent(inst, row, key);
            }
            Put(row, "componentCount", compTotal);
            if (includeComponents) {
                if (instanceFilter.isNotEmpty() && (hasLimit || offset > 0)) {
                    Put(row, "componentTotal", compMatchedTotal);
                    Put(row, "offset", offset);
                    Put(row, "limit", limit);
                    Put(row, "hasMore", offset + filteredComponents.size() < compMatchedTotal);
                }
                Put(row, "components", Value(std::move(filteredComponents)));
            }
            matchedInstances.add(row);
        }
    }

    Put(out, "instanceCount", totalInstances);
    Put(out, "visibleCount", visibleCount);
    if (instanceFilter.isEmpty() && (hasLimit || offset > 0 || matchedInstances.size() > limit)) {
        const int matchedTotal = matchedInstances.size();
        juce::Array<Value> page;
        for (int i = offset; i < matchedTotal && page.size() < limit; ++i) page.add(matchedInstances[i]);
        Put(out, "total", matchedTotal);
        Put(out, "count", page.size());
        Put(out, "offset", offset);
        Put(out, "limit", limit);
        Put(out, "hasMore", offset + page.size() < matchedTotal);
        if (offset + page.size() < matchedTotal) Put(out, "nextOffset", offset + page.size());
        Put(out, "instances", Value(std::move(page)));
    } else {
        Put(out, "instances", Value(std::move(matchedInstances)));
    }
    return out;
}

bool RuntimeCommands::InjectUi(const Value& command) const
{
    if (!operations_.injectUi) Reject("unsupported","This runtime has no game UI input.",409);
    return operations_.injectUi(command);
}

Value RuntimeCommands::InspectVr(const Value& arguments) const
{
    if (!operations_.inspectVr) Reject("unsupported","This runtime has no VR presentation.",409);
    const auto full = IsFull(arguments);
    const auto include = IncludeSet(arguments);
    auto raw = operations_.inspectVr();

    // Never duplicate the full UI tree inside vr.inspect unless the caller explicitly requests include:["ui"].
    if (full) {
        if (!include.contains("ui")) {
            if (auto* obj = raw.getDynamicObject()) obj->removeProperty("ui");
        } else if (!HasProp(raw, "ui") && operations_.inspectUi) {
            Put(raw, "ui", operations_.inspectUi());
        }
        return raw;
    }

    auto out = Object();
    for (const auto* key : { "requested", "simulated", "presentation", "session", "error",
                             "headTracked", "leftTracked", "rightTracked", "origin", "yaw", "frames", "uiSummary" }) {
        if (HasProp(raw, key)) {
            const auto v = Get(raw, key);
            if (std::string_view(key) == "error" && v.isString() && v.toString().isEmpty()) continue;
            Put(out, key, v);
        }
    }
    // Compact per-hand actions (retains select/trigger/grip for polling & VrGameplayIntegration compatibility).
    if (include.contains("actions")) {
        CopyIfPresent(raw, out, "actions");
    } else if (const auto* rawActions = Get(raw, "actions").getArray()) {
        juce::Array<Value> compactActions;
        for (const auto& hand : *rawActions) {
            auto a = Object();
            CopyIfPresent(hand, a, "select");
            CopyIfPresent(hand, a, "trigger");
            CopyIfPresent(hand, a, "grip");
            compactActions.add(a);
        }
        Put(out, "actions", Value(std::move(compactActions)));
    }
    if (include.contains("tracking")) {
        CopyIfPresent(raw, out, "tracking");
        CopyIfPresent(raw, out, "follow");
        CopyIfPresent(raw, out, "referenceSpace");
    }
    if (include.contains("eyes")) {
        CopyIfPresent(raw, out, "leftEye");
        CopyIfPresent(raw, out, "rightEye");
        CopyIfPresent(raw, out, "displayPeriodMs");
        CopyIfPresent(raw, out, "predictedDisplayTime");
    }
    if (include.contains("timing")) {
        for (const auto* key : { "samples", "eyePasses", "missed", "prepareUs", "submitUs", "gpuUs", "processUs",
                                 "runtime", "runtimeDiscovered", "configured" })
            CopyIfPresent(raw, out, key);
    }
    if (include.contains("controls")) CopyIfPresent(raw, out, "controls");
    if (include.contains("interaction")) CopyIfPresent(raw, out, "interaction");
    if (include.contains("ui")) {
        if (HasProp(raw, "ui")) CopyIfPresent(raw, out, "ui");
        else if (operations_.inspectUi) Put(out, "ui", operations_.inspectUi());
    }
    return out;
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
    case RuntimeAction::clientInspect: return operations_.inspectClient(arguments);
    case RuntimeAction::clientInput: return Object({{"handled",operations_.injectClient(arguments)}});
    case RuntimeAction::clientCapture: return operations_.captureClient();
    case RuntimeAction::clientAudioCapture:
        if (!operations_.captureClientAudio) Reject("unsupported","This runtime cannot record client audio.",409);
        return operations_.captureClientAudio(arguments);
    default: Reject("unsupported","Not a game client command.",400);
    }
    return {};
}

Value RuntimeCommands::Inspect(const Value& arguments) const
{
    const auto state = operations_.phase();
    const char* phase = state == Phase::running ? "running" : state == Phase::paused ? "paused" : "stopped";
    Value diag = Object();
    if (operations_.diagnostics) {
        const auto raw = operations_.diagnostics();
        const auto full = IsFull(arguments);
        const auto include = IncludeSet(arguments);
        if (full) {
            diag = raw;
        } else {
            for (const auto* key : { "contextId", "gameId", "sceneId", "stepSeconds", "runtimeError",
                                     "fixtureProbe", "playing", "editorStatus", "tickRateHz", "authoredConfigured",
                                     "gameplay" })
                CopyIfPresent(raw, diag, key);
            if (HasProp(raw, "performance")) {
                if (include.contains("performance")) {
                    Put(diag, "performance", Get(raw, "performance"));
                } else {
                    const auto perf = Get(raw, "performance");
                    auto compact = Object();
                    CopyIfPresent(perf, compact, "fps");
                    CopyIfPresent(perf, compact, "frameMsAverage");
                    CopyIfPresent(perf, compact, "workingSetMB");
                    Put(diag, "performance", compact);
                }
            }
            for (const auto* opt : { "materials", "livePatch", "profile", "trace", "navigation", "gameUi", "vr" }) {
                if (include.contains(opt)) CopyIfPresent(raw, diag, opt);
            }
        }
    }
    return Object({{"session", session_}, {"state", phase}, {"source", source_},
                   {"tick", Decimal(operations_.tick())}, {"lastError", lastError_},
                   {"diagnostics", diag}});
}

Value RuntimeCommands::Patch() const
{
    if (!operations_.patch) Reject("unavailable", "This host cannot patch a running game.", 409);
    return operations_.patch();
}

Value RuntimeCommands::Execute(RuntimeAction action, Source source, int ticks, const Value& arguments)
{
    if (action == RuntimeAction::inspect)
        return Inspect(arguments);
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
