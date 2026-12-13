#pragma once

#include <array>
#include <optional>
#include <string>

#include <entt/entt.hpp>
#include <juce_core/juce_core.h>

namespace ce::scene {

// Runtime control of a ParticleEmitter: the one implementation behind the Developer API, client FRust
// (engine_client_particles_*), the engine.vfx server event and the editor. The caller holds the registry lock.
enum class ParticleAction { play, stop, burst, restart, spawn, rate };

std::optional<ParticleAction> ParticleActionFromName(const std::string& name);
const char* ParticleActionName(ParticleAction action);

// play / stop set playing; burst emits `count` now; restart clears the particles and starts the loop again; spawn plays a
// one-shot copy of the emitter at `position` (world) with `count` particles (0: the emitter's burst); rate sets the
// emission rate to `value`. False when the entity has no emitter or the values are not finite.
bool ControlParticles(entt::registry& registry, entt::entity entity, ParticleAction action, int count = 0,
                      std::array<float, 3> position = {}, double value = 0.0);

// An entity by its name or instance id (names first); entt::null when none.
entt::entity FindEntityByNameOrInstanceId(entt::registry& registry, const juce::String& reference);

} // namespace ce::scene
