#pragma once
#include "engine/vr_gameplay.h"
#include "engine/vr_teleport.h"
#include <string>

namespace ce::vr
{
struct GameplayFrame {
    engine::vr::FrameState tracking;
    engine::vr::SessionState state{engine::vr::SessionState::unavailable};
    std::string runtime, referenceSpace, error;
    bool simulated{};
    std::uint64_t samples{}, frames{}, eyePasses{}, missed{};
    std::int64_t preparationUs{}, submissionUs{}, gpuUs{};
};
// The teleport arc a hand is aiming: the path, where it lands and whether the landing is allowed.
struct TeleportPreview {
    bool active{}, valid{};
    int count{};
    std::array<engine::Vec3,engine::vr::kTeleportSegments+1> arc{};
    engine::Vec3 landing{};
};
struct PointerHint {
    TeleportPreview teleport;
    engine::Vec3 from,to;
    std::optional<engine::vr::Pose> hand;
    float trigger{}, grip{};
    bool visible{}, hit{}, target{}, pressed{};
};
}
