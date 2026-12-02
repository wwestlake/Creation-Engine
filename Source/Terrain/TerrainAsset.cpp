#include "Terrain/TerrainAsset.h"

#include <creation/assets/ProjectAssetService.h>

namespace ce::terrain
{
juce::MemoryBlock Pack(const std::vector<std::uint8_t>& raw)
{
    juce::MemoryOutputStream packed;
    {
        juce::GZIPCompressorOutputStream gzip(packed, 6);
        gzip.write(raw.data(), raw.size());
        gzip.flush();
    }
    return juce::MemoryBlock(packed.getData(), packed.getDataSize());
}

bool Unpack(const juce::MemoryBlock& packed, std::vector<std::uint8_t>& raw, std::string& error)
{
    juce::MemoryInputStream input(packed, false);
    juce::GZIPDecompressorInputStream gunzip(&input, false, juce::GZIPDecompressorInputStream::zlibFormat);
    juce::MemoryBlock bytes;
    gunzip.readIntoMemoryBlock(bytes);
    if (bytes.getSize() == 0) { error = "The terrain asset is empty or not compressed data."; return false; }
    raw.assign(static_cast<const std::uint8_t*>(bytes.getData()), static_cast<const std::uint8_t*>(bytes.getData()) + bytes.getSize());
    return true;
}

bool ReadTerrainAsset(const assets::GameResources& resources, const std::string& name, std::vector<std::uint8_t>& raw, std::string& error)
{
    if (!resources || !resources.catalog) { error = "The game has no assets."; return false; }
    for (const auto& descriptor : resources.catalog->query({creation::assets::AssetKind::binary})) {
        if (descriptor.mediaType != mediaType || descriptor.displayName != juce::String(name)) continue;
        juce::MemoryBlock packed;
        if (!resources.read(descriptor.logicalPath, packed)) { error = "The terrain \"" + name + "\" could not be read from the game's assets."; return false; }
        return Unpack(packed, raw, error);
    }
    error = "The game has no terrain named \"" + name + "\".";
    return false;
}
} // namespace ce::terrain
