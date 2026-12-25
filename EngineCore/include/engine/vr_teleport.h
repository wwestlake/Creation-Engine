#pragma once

#include "engine/vr_gameplay.h"
#include <array>

namespace ce::engine::vr
{
// The teleport arc: a ballistic path from the aiming controller. The client previews it and the authority resolves the same
// path (from the same aim pose) when the request arrives, so what the player sees is what the server checks.
inline constexpr int kTeleportSegments = 24;
inline constexpr float kTeleportSpeed = 8.0f, kTeleportGravity = 9.81f, kTeleportStep = 0.045f;

inline std::array<Vec3,kTeleportSegments+1> TeleportArc(Vec3 origin, Vec3 direction)
{
    std::array<Vec3,kTeleportSegments+1> points{};
    const auto unit=Unit(direction);
    for (int i=0;i<=kTeleportSegments;++i) {
        const float t=static_cast<float>(i)*kTeleportStep;
        points[static_cast<std::size_t>(i)]={origin.x+unit.x*kTeleportSpeed*t,
            origin.y+unit.y*kTeleportSpeed*t-0.5f*kTeleportGravity*t*t,origin.z+unit.z*kTeleportSpeed*t};
    }
    return points;
}

// The same landing rules the authority applies (slope, step, travel); false for any reason the teleport would be refused.
// The authority also checks permissions, interest and capsule clearance, which the client cannot see.
inline bool TeleportLandingAllowed(float normalY, bool movable, Vec3 landing, Vec3 feet, float travel)
{
    return normalY>=0.72f && !movable && std::abs(landing.y-feet.y)<=2.5f && Length(Subtract(landing,feet))<=travel;
}
}
