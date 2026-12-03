#pragma once

#include <algorithm>
#include <cmath>

namespace ce {

// The look of the outdoors (Order 005, Phase 5): a time of day drives the sun, the sky and the fog. It is presentation, held by
// whoever draws (the Editor viewport, the Player, a client plugin's control), and never part of the replicated world: a decorative
// effect does not become an entity. `enabled` false leaves the renderer exactly as before (dark clear colour, the editable sun).
struct Environment {
    bool enabled = false;
    float timeOfDay = 12.0f; // hours, 0..24
    float fogDensity = 0.0f; // exp2 density per metre; 0 is no fog
    float overcast = 0.0f;   // 0 clear .. 1 covered: dims the sun and greys the sky
};

// What the shaders need, derived from the Environment. Pure maths, no GL: `creation_engine_environment` checks it.
struct EnvironmentLook {
    float zenith[3]{}, horizon[3]{}, fogColor[3]{};
    float sunDirection[3]{}; // the direction light travels (surface to light is the negative)
    float sunColor[3]{};
    float sunIntensity = 0.0f;
    float ambient = 0.03f;
    float sunElevation = 0.0f; // sine of the sun's angle above the horizon
};

namespace environment_detail {
inline float Smooth(float a, float b, float x)
{
    const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
inline float Mix(float a, float b, float t) { return a + (b - a) * t; }
} // namespace environment_detail

inline EnvironmentLook EvaluateEnvironment(const Environment& environment)
{
    using namespace environment_detail;
    EnvironmentLook look;
    float hours = std::fmod(environment.timeOfDay, 24.0f);
    if (hours < 0.0f) hours += 24.0f;
    const float angle = (hours - 6.0f) / 12.0f * 3.14159265f; // sunrise at 06:00 in the east, sunset at 18:00 in the west
    const float elevation = std::sin(angle);
    look.sunElevation = elevation;
    float toSun[3]{std::cos(angle), elevation, 0.3f};
    const float length = std::sqrt(toSun[0] * toSun[0] + toSun[1] * toSun[1] + toSun[2] * toSun[2]);
    for (int i = 0; i < 3; ++i) look.sunDirection[i] = -toSun[i] / length;

    const float overcast = std::clamp(environment.overcast, 0.0f, 1.0f);
    const float day = Smooth(-0.12f, 0.3f, elevation);
    const float dusk = std::exp(-(elevation / 0.2f) * (elevation / 0.2f)) * (1.0f - 0.7f * overcast);
    const float nightZenith[3]{0.008f, 0.012f, 0.035f}, nightHorizon[3]{0.02f, 0.025f, 0.05f};
    const float dayZenith[3]{0.22f, 0.42f, 0.85f}, dayHorizon[3]{0.62f, 0.76f, 0.92f};
    const float duskHorizon[3]{0.95f, 0.5f, 0.28f};
    const float grey[3]{0.55f, 0.58f, 0.62f};
    for (int i = 0; i < 3; ++i) {
        float zenith = Mix(nightZenith[i], dayZenith[i], day);
        float horizon = Mix(nightHorizon[i], dayHorizon[i], day);
        horizon = Mix(horizon, duskHorizon[i], dusk * 0.8f);
        zenith = Mix(zenith, Mix(nightZenith[i], grey[i], day), overcast);
        horizon = Mix(horizon, Mix(nightHorizon[i], grey[i], day), overcast * 0.7f);
        look.zenith[i] = zenith;
        look.horizon[i] = horizon;
        look.fogColor[i] = horizon;
    }
    const float warm = std::clamp(dusk, 0.0f, 1.0f);
    look.sunColor[0] = 1.0f;
    look.sunColor[1] = Mix(0.97f, 0.62f, warm);
    look.sunColor[2] = Mix(0.9f, 0.4f, warm);
    look.sunIntensity = 3.0f * Smooth(-0.04f, 0.22f, elevation) * (1.0f - 0.8f * overcast);
    look.ambient = Mix(0.012f, 0.06f, day) + 0.01f * overcast;
    return look;
}
} // namespace ce
