#include "Scene/ParticleControl.h"

#include <algorithm>
#include <cmath>

#include "Scene/Components.h"

namespace ce::scene {

std::optional<ParticleAction> ParticleActionFromName(const std::string& name)
{
    if (name == "play") return ParticleAction::play;
    if (name == "stop") return ParticleAction::stop;
    if (name == "burst") return ParticleAction::burst;
    if (name == "restart") return ParticleAction::restart;
    if (name == "spawn") return ParticleAction::spawn;
    if (name == "rate") return ParticleAction::rate;
    return std::nullopt;
}

const char* ParticleActionName(ParticleAction action)
{
    switch (action) {
    case ParticleAction::play: return "play";
    case ParticleAction::stop: return "stop";
    case ParticleAction::burst: return "burst";
    case ParticleAction::restart: return "restart";
    case ParticleAction::spawn: return "spawn";
    case ParticleAction::rate: return "rate";
    }
    return "";
}

bool ControlParticles(entt::registry& registry, entt::entity entity, ParticleAction action, int count,
                      std::array<float, 3> position, double value)
{
    if (!registry.valid(entity)) return false;
    auto* emitter = registry.try_get<ParticleEmitter>(entity);
    if (emitter == nullptr) return false;
    constexpr int maximumRequest = 10000;
    switch (action) {
    case ParticleAction::play: emitter->playing = true; return true;
    case ParticleAction::stop: emitter->playing = false; return true;
    case ParticleAction::burst:
        if (count <= 0) return false;
        emitter->pendingBurst = std::min(maximumRequest, emitter->pendingBurst + count);
        return true;
    case ParticleAction::restart: ++emitter->restartSerial; return true;
    case ParticleAction::spawn:
        if (!std::isfinite(position[0]) || !std::isfinite(position[1]) || !std::isfinite(position[2]) || count < 0) return false;
        if (emitter->pendingSpawns.size() >= 64) return false;
        emitter->pendingSpawns.push_back({ position[0], position[1], position[2], static_cast<float>(std::min(count, maximumRequest)) });
        return true;
    case ParticleAction::rate:
        if (!std::isfinite(value) || value < 0.0) return false;
        emitter->rate = static_cast<float>(std::min(value, 100000.0));
        return true;
    }
    return false;
}

entt::entity FindEntityByNameOrInstanceId(entt::registry& registry, const juce::String& reference)
{
    if (reference.isEmpty()) return entt::null;
    for (const auto entity : registry.view<Name>())
        if (registry.get<Name>(entity).value == reference) return entity;
    for (const auto entity : registry.view<InstanceId>())
        if (registry.get<InstanceId>(entity).value == reference) return entity;
    return entt::null;
}

} // namespace ce::scene
