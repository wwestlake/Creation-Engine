#pragma once

#include "Character/CharacterSpawn.h"
#include "Character/HumanMorph.h"
#include "Character/TrackedBody.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <utility>
#include <vector>

// docs/PLAYER_BODY.md §5: other players' bodies from their replicated tracking.
namespace ce::character
{
// One other player's replicated tracking: their character's InstanceId and their tracking, relative to their feet.
using PlayerTracking = std::pair<juce::String, engine::vr::Tracking>;

// Other players' bodies follow their replicated tracking (their head drawn: hideHead false). A body that no row names,
// other than `own`, stops following. eyeUp / eyeAhead are the game's eye settings, fitted to each body as for its player.
// Runtime-only, on a remote player's body: the tracking drawn last frame and when, so the next sample is eased in.
struct RemoteTrackingState {
    engine::vr::Tracking drawn;
    std::chrono::steady_clock::time_point at{};
    bool valid = false;
};

inline void PoseOtherBodies(entt::registry& registry, entt::entity own, const std::vector<PlayerTracking>& rows, float eyeUp, float eyeAhead)
{
    std::map<juce::String, const engine::vr::Tracking*> byId;
    for (const auto& [id, tracking] : rows) byId[id] = &tracking;
    for (const auto [entity, id] : registry.view<const scene::InstanceId>().each()) {
        if (entity == own) continue;
        const auto found = byId.find(id.value);
        const auto* transform = registry.try_get<engine::Transform>(entity);
        if (found == byId.end() || transform == nullptr || !found->second->headValid) {
            if (auto* body = registry.try_get<scene::BodyPose>(entity)) {
                body->active = false;
                body->armsSolved = 0;
                if (auto* state = registry.try_get<RemoteTrackingState>(entity)) state->valid = false;
                for (auto& hand : body->hands) hand.active = false;
            }
            continue;
        }
        EyePoint eye{ 0.0f, eyeAhead };
        float up = eyeUp;
        if (CharacterEye(registry, entity, eyeUp, eyeAhead, eye))
            if (const auto* inst = registry.try_get<scene::CharacterInstanceRef>(entity))
                up = eyeUp * std::clamp(static_cast<float>(inst->state.getWithDefault("bodyHeightScale", 1.0)), kMinimumBodyHeightScale, 1.25f);
        // Ease the sample in: tau 60 ms (about three frames at 60 Hz of lag at most), a teleport snaps.
        auto& state = registry.get_or_emplace<RemoteTrackingState>(entity);
        const auto now = std::chrono::steady_clock::now();
        engine::vr::Tracking shown = *found->second;
        if (state.valid) {
            const float seconds = std::clamp(std::chrono::duration<float>(now - state.at).count(), 0.0f, 0.5f);
            shown = SmoothTracking(state.drawn, *found->second, 1.0f - std::exp(-seconds / 0.06f));
        }
        state.drawn = shown;
        state.at = now;
        state.valid = true;
        PoseBodyFromTracking(registry.get_or_emplace<scene::BodyPose>(entity), shown, transform->position, eye.ahead, up, false,
                              shown.curl);
    }
}
} // namespace ce::character
