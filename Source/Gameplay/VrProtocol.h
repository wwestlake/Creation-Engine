#pragma once
#include "GameplayProtocol.h"
#include "engine/vr_gameplay.h"
#include <chrono>

namespace ce::gameplay
{
struct VrRequest {
    engine::vr::Command command{};
    int hand{};
    juce::String name;   // the declared action's name (Command::action), otherwise empty
    std::int64_t sequence{};
    engine::vr::Tracking tracking;
    std::chrono::steady_clock::time_point received;
};
Message EncodeTracking(const engine::vr::Tracking& tracking);
bool DecodeTracking(const Message&,engine::vr::Tracking&);
const char* CommandName(engine::vr::Command);
std::optional<engine::vr::Command> ParseVrCommand(const juce::String&);
}
