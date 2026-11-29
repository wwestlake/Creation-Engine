#pragma once
#include "Package.h"

namespace ce::deployment
{
struct ClientLaunch {
    std::shared_ptr<const Package> package;
    juce::File data;
    juce::String world;
    bool simulated{};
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
