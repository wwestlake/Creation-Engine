#pragma once
#include "Package.h"

namespace ce::gamedata { class GameDataHost; }

namespace ce::deployment
{
struct ClientLaunch {
    std::shared_ptr<const Package> package;
    juce::File data;
    juce::String world;
    bool simulated{};
    // Game-defined starting parameters for this session (a JSON object as text), read by FRust through engine_session_*.
    std::string sessionParameters;
    // The game's data host, opened once by the player before any world (the menu UI uses it): authored databases, and the
    // installation's application-scope databases. Every world of this run attaches its runtime databases to it.
    std::shared_ptr<gamedata::GameDataHost> gameData;
    explicit operator bool() const { return static_cast<bool>(package); }
};
inline engine::vr::GameplaySettings Presentation(const Profile& p,engine::vr::GameplaySettings settings)
{
    if (p.target=="desktop") settings.presentation=engine::vr::Presentation::desktop;
    else if (p.target=="vr") settings.presentation=engine::vr::Presentation::immersive;
    else if (p.vr()) settings.presentation=engine::vr::Presentation::both;
    return settings;
}
}
