#pragma once

#include <juce_core/juce_core.h>

#include <vector>

#include "engine/world.h"
#include "Scene/Components.h"

namespace ce::scene
{
// Entity-level scene authoring shared by the editor's panels and the Developer API. Every operation works on the scene's persisted
// form: an entity is read and written as the "Entity" node a scene save writes (EngineSceneSerializer::writeEntity/applyEntity), so
// what can be authored is exactly what is saved, and nothing here is a second construction path. JSON form of an entity:
//   { "entity": "<ref>", "attributes": { name, instanceId, visible, ... }, "components": { "Transform": { posX, ... }, ... } }
// A component with child nodes (Joints, Behaviors) lists them in "items", each with its node "type".
// A reference ("ref") is the entity's InstanceId, or "#<id>" for an entity without one.
// Callers hold the world's registry lock unless a function says otherwise.
namespace authoring
{
[[nodiscard]] juce::String Reference(entt::registry& registry, entt::entity entity);
[[nodiscard]] entt::entity Find(entt::registry& registry, const juce::String& reference);
[[nodiscard]] bool Authorable(entt::registry& registry, entt::entity entity); // a scene entity (not the synthetic root or terrain tooling)

[[nodiscard]] juce::var ToJson(entt::registry& registry, entt::entity entity);
// A short row for listings: ref, name, parent, kind and what it shows.
[[nodiscard]] juce::var Summary(entt::registry& registry, entt::entity entity);

// Applies a patch: "attributes" (null removes one), "components" (an object merges into that component, creating it; null
// removes it; "items" replaces its child nodes) and "parent" (a ref, or null for the scene root). False with a sentence.
bool Apply(entt::registry& registry, entt::entity entity, const juce::var& patch, juce::String& error);

// The entity and every descendant, parents before children.
[[nodiscard]] std::vector<entt::entity> Subtree(entt::registry& registry, entt::entity root);
// Destroys the entity and its descendants. Returns what was destroyed (for the caller's destruction notices, sent first).
std::vector<entt::entity> Destroy(entt::registry& registry, entt::entity root);
// Copies the entity and its descendants beside it, with fresh instance and spawn ids; references inside the copy (joints,
// attachments) follow it. Returns the new root, or null with a sentence.
entt::entity Duplicate(engine::World& world, entt::entity root, juce::String& error);

// A new entity with no content but a name, flags and a transform (or none, for a folder), under `parent`.
entt::entity CreateEmpty(engine::World& world, const juce::String& name, bool folder, engine::Vec3 position, entt::entity parent);

// Every persisted component and attribute, with its default values and the meaning of its enumerations. No lock needed.
[[nodiscard]] juce::var Catalog();
} // namespace authoring
} // namespace ce::scene
