#pragma once

#include "Character/HumanMorph.h"
#include "Character/MorphCatalogue.h"
#include "Scene/Components.h"

#include <array>
#include <cstdint>
#include <cmath>
#include <vector>

#include <entt/entt.hpp>
#include <juce_core/juce_core.h>

namespace ce::character
{
inline constexpr const char* kRuntimeSpawned = "runtimeSpawned";

namespace appearance_detail
{
inline scene::CharacterInstanceRef* SpawnedInstance(entt::registry& registry, entt::entity root)
{
    if (!registry.valid(root)) return nullptr;
    auto* instance = registry.try_get<scene::CharacterInstanceRef>(root);
    return instance != nullptr && static_cast<bool>(instance->state.getWithDefault(kRuntimeSpawned, false)) ? instance : nullptr;
}

inline void Bump(scene::CharacterInstanceRef& instance)
{
    instance.state.set("appearanceSerial", static_cast<juce::int64>(instance.state.getWithDefault("appearanceSerial", 0)) + 1);
}

inline juce::StringArray Entries(const juce::String& text)
{
    juce::StringArray items;
    items.addTokens(text, ";", "");
    items.trim();
    items.removeEmptyStrings();
    return items;
}

inline juce::String WithEntry(const juce::String& list, const juce::String& pattern, const juce::String& entry)
{
    auto items = Entries(list);
    for (int i = items.size(); --i >= 0;)
        if (items[i].upToFirstOccurrenceOf("=", false, false).trim().equalsIgnoreCase(pattern)) items.remove(i);
    if (entry.isNotEmpty()) items.add(entry);
    return items.joinIntoString(";");
}

inline std::vector<entt::entity> BodyParts(const entt::registry& registry, entt::entity root)
{
    std::vector<entt::entity> parts;
    for (const auto entity : registry.view<const scene::CharacterBodyPart, const scene::Parent>())
        if (registry.get<const scene::Parent>(entity).value == root) parts.push_back(entity);
    return parts;
}
} // namespace appearance_detail

// Appearance (docs/PLAYER_BODY.md). Gameplay writes it into the root's CharacterInstanceRef.state, which is saved with the
// world and replicated; every client applies it to the body it draws (RefreshCharacterBodies). Each setter bumps
// "appearanceSerial". The caller must hold world.RegistryMutex(); all return false for an entity that is no character.
inline bool SetCharacterBody(entt::registry& registry, entt::entity root, const juce::String& characterAssetId)
{
    auto* instance = appearance_detail::SpawnedInstance(registry, root);
    if (instance == nullptr) return false;
    instance->state.set("bodyAssetId", characterAssetId);
    appearance_detail::Bump(*instance);
    return true;
}

inline bool SetCharacterScale(entt::registry& registry, entt::entity root, float height, float width)
{
    auto* instance = appearance_detail::SpawnedInstance(registry, root);
    if (instance == nullptr || !std::isfinite(height) || !std::isfinite(width)) return false;
    instance->state.set("bodyHeightScale", juce::jlimit(kMinimumBodyHeightScale, 1.25f, height));
    instance->state.set("bodyWidthScale", juce::jlimit(0.8f, 1.25f, width));
    appearance_detail::Bump(*instance);
    return true;
}

inline bool SetCharacterPartVisible(entt::registry& registry, entt::entity root, const juce::String& pattern, bool visible)
{
    auto* instance = appearance_detail::SpawnedInstance(registry, root);
    const auto key = pattern.trim();
    if (instance == nullptr || key.isEmpty() || key.containsAnyOf(";=")) return false;
    instance->state.set("partHide", appearance_detail::WithEntry(instance->state.getWithDefault("partHide", "").toString(), key, visible ? "" : key));
    appearance_detail::Bump(*instance);
    return true;
}

inline bool SetCharacterPartTint(entt::registry& registry, entt::entity root, const juce::String& pattern, float r, float g, float b)
{
    auto* instance = appearance_detail::SpawnedInstance(registry, root);
    const auto key = pattern.trim();
    if (instance == nullptr || key.isEmpty() || key.containsAnyOf(";=") || !std::isfinite(r) || !std::isfinite(g) || !std::isfinite(b))
        return false;
    // A negative channel clears the tint.
    const auto entry = r < 0.0f || g < 0.0f || b < 0.0f ? juce::String()
        : key + "=" + juce::String(juce::jlimit(0.0f, 4.0f, r), 4) + "," + juce::String(juce::jlimit(0.0f, 4.0f, g), 4) + ","
              + juce::String(juce::jlimit(0.0f, 4.0f, b), 4);
    instance->state.set("partTint", appearance_detail::WithEntry(instance->state.getWithDefault("partTint", "").toString(), key, entry));
    appearance_detail::Bump(*instance);
    return true;
}

// One complete profile update is saved and replicated with the character root.
// Units are integer controls, independent of the game's profile or storage layout.
inline bool SetCharacterHumanMorphs(entt::registry& registry, entt::entity root,
                                    const std::array<std::int64_t, 9>& controls)
{
    auto* instance = appearance_detail::SpawnedInstance(registry, root);
    if (instance == nullptr) return false;
    juce::StringArray values;
    for (std::size_t i = 0; i < controls.size(); ++i) {
        const std::int64_t maximum = i < 6 ? 100 : i == 6 ? 2 : 16;
        if (controls[i] < 0 || controls[i] > maximum) return false;
        values.add(juce::String(static_cast<juce::int64>(controls[i])));
    }
    const auto value = values.joinIntoString(",");
    if (instance->state.getWithDefault("humanMorphs", "").toString() != value) {
        instance->state.set("humanMorphs", value);
        appearance_detail::Bump(*instance);
    }
    return true;
}

// A morph catalogue profile (Character/MorphCatalogue.h): "id=value,id=value", saved and replicated with the root. The text
// is validated here (ids, finite values, entry and length limits) so a peer can only send what ParseProfileText accepts;
// the catalogue itself decides each value's range when the body is built. Empty clears it.
inline bool SetCharacterMorphProfile(entt::registry& registry, entt::entity root, const juce::String& profile)
{
    auto* instance = appearance_detail::SpawnedInstance(registry, root);
    if (instance == nullptr) return false;
    if (profile.isNotEmpty()) {
        MorphProfile parsed;
        if (!ParseProfileText(profile.toStdString(), parsed)) return false;
    }
    if (instance->state.getWithDefault("morphProfile", "").toString() == profile) return true;
    if (profile.isEmpty()) instance->state.remove("morphProfile");
    else instance->state.set("morphProfile", profile);
    appearance_detail::Bump(*instance);
    return true;
}

// The garments a character wears (docs/EQUIPMENT.md, "Worn garments"): a JSON array of {"item", "layers"} written by the
// authority from the worn items' definitions, saved and replicated with the root; every viewer builds them on the body it
// draws. Empty: none. Equipment owns it, so ClearCharacterAppearance leaves it.
inline bool SetCharacterGarments(entt::registry& registry, entt::entity root, const juce::String& garments)
{
    auto* instance = appearance_detail::SpawnedInstance(registry, root);
    if (instance == nullptr) return false;
    if (instance->state.getWithDefault("garments", "").toString() == garments) return true;
    if (garments.isEmpty()) instance->state.remove("garments");
    else instance->state.set("garments", garments);
    appearance_detail::Bump(*instance);
    return true;
}

inline bool ClearCharacterAppearance(entt::registry& registry, entt::entity root)
{
    auto* instance = appearance_detail::SpawnedInstance(registry, root);
    if (instance == nullptr) return false;
    for (const char* key : { "bodyAssetId", "bodyHeightScale", "bodyWidthScale", "partHide", "partTint", "humanMorphs", "morphProfile" }) instance->state.remove(key);
    appearance_detail::Bump(*instance);
    return true;
}

inline juce::String CharacterPartNames(const entt::registry& registry, entt::entity root)
{
    juce::StringArray names;
    if (registry.valid(root))
        for (const auto part : appearance_detail::BodyParts(registry, root)) names.add(registry.get<const scene::CharacterBodyPart>(part).node);
    return names.joinIntoString(";");
}
} // namespace ce::character
