#pragma once

#include "Assets/GameResources.h"

#include <cstdint>
#include <string>
#include <vector>

namespace ce::terrain
{
// An authored terrain as a project asset (docs/TERRAIN_AUTHORING.md): `AssetKind::binary`, this media type, under the game's
// `terrain/` folder, zlib-compressed `engine::TerrainVolume::Serialize`. The editor saves it, and the runtime (Server, Player, local
// authority) reads the same asset by name from the project or from its package, so the volume a script edits is exactly the one
// that was authored and baked into the scene.
inline constexpr const char* mediaType = "application/x-creation-engine-terrain-volume";

[[nodiscard]] juce::MemoryBlock Pack(const std::vector<std::uint8_t>& raw);
[[nodiscard]] bool Unpack(const juce::MemoryBlock& packed, std::vector<std::uint8_t>& raw, std::string& error);

// The raw volume bytes of the terrain asset named `name` (its display name) in `resources`.
[[nodiscard]] bool ReadTerrainAsset(const assets::GameResources& resources, const std::string& name, std::vector<std::uint8_t>& raw,
                                    std::string& error);
} // namespace ce::terrain
