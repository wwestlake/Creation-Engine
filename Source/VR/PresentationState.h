#pragma once
#include "engine/vr_gameplay.h"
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
struct PointerHint {
    engine::Vec3 from,to;
    std::optional<engine::vr::Pose> hand;
    float trigger{}, grip{};
    bool visible{}, hit{}, target{}, pressed{};
};
}
