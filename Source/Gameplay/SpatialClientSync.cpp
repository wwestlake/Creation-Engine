#include "GameplayClient.h"

#include <limits>

namespace ce::gameplay
{
namespace
{
constexpr auto wireIntegerLimit = std::numeric_limits<std::int64_t>::max();
}

bool GameplayClient::ReceiveSpatial(const Message& message)
{
    const auto type = Get(message, "type").toString();
    const auto base = Integer(Get(message, "base"), 1, wireIntegerLimit);
    if (!base) return false;
    if (*base <= baseline_) return true;
    if (type == "spatial_begin") {
        if (!ExactFields(message, {"type", "base", "tick", "scene", "entity", "origin", "count"})) return false;
        const auto tick = Integer(Get(message, "tick"), 0, wireIntegerLimit);
        const auto count = Integer(Get(message, "count"), 0, maximumSpatialSyncParts);
        const auto scene = Text(Get(message, "scene"), 128, true), entity = Text(Get(message, "entity"), 128, true);
        engine::DVec3 origin;
        if (!tick || !count || !scene || !entity || !DecodeOrigin(Get(message, "origin"), origin)) return false;
        spatialAssembly_ = Assembly{*base, *tick, static_cast<int>(*count), 0, 0, *scene, *entity, Get(message, "origin"), {},
                                    Clock::now() + std::chrono::seconds(spatialSyncSeconds(static_cast<int>(*count)))};
        connectDeadline_ = spatialAssembly_->deadline;
        return true;
    }

    // A piece of a synchronization that a newer one has superseded (or that already completed) can still arrive: a large view is
    // hundreds of pieces and the world keeps loading regions while it is sent. It is stale, not malformed, so it is dropped.
    if (!spatialAssembly_ || spatialAssembly_->base != *base) return !spatialAssembly_ || *base < spatialAssembly_->base;
    auto& assembly = *spatialAssembly_;
    if (type == "spatial_part") {
        if (!ExactFields(message, {"type", "base", "index", "region", "data"})) return false;
        const auto index = Integer(Get(message, "index"), assembly.next, assembly.next);
        const auto region = Text(Get(message, "region"), 54), data = Text(Get(message, "data"), 16200);
        if (!index || !region || !data || assembly.next >= assembly.count
            || (*region != "common" && !ParseRegion(*region))) return false;
        juce::MemoryOutputStream bytes;
        if (!juce::Base64::convertFromBase64(bytes, *data) || bytes.getDataSize() == 0
            || assembly.bytes + bytes.getDataSize() > maximumSpatialSyncBytes) return false;
        assembly.cells[*region].append(static_cast<const char*>(bytes.getData()), bytes.getDataSize());
        ++assembly.next;
        assembly.bytes += bytes.getDataSize();
        return true;
    }

    if (type != "spatial_end" || !ExactFields(message, {"type", "base", "application"})
        || assembly.next != assembly.count) return false;
    juce::ValueTree root("CreationEngineScene");
    juce::ValueTree entities("Entities");
    Poses poses;
    std::set<juce::String> identities;
    std::set<juce::int64> ordinals;

    for (const auto& [region, bytes] : assembly.cells) {
        (void)region;
        const auto cell = Decode(bytes, maximumSpatialSyncBytes);
        if (!cell || !ExactFields(*cell, {"document", "poses"})) return false;
        const auto xml = Text(Get(*cell, "document"), static_cast<int>(maximumSpatialSyncBytes));
        Poses records;
        if (!xml || !DecodePoses(Get(*cell, "poses"), records) || xml->containsIgnoreCase("<!DOCTYPE")
            || xml->containsIgnoreCase("<!ENTITY")) return false;
        const auto document = juce::ValueTree::fromXml(*xml);
        if (!document.hasType("CreationEngineScene")) return false;
        for (const auto entity : document.getChildWithName("Entities")) {
            const auto id = entity.getProperty("instanceId").toString();
            const auto ordinal = static_cast<juce::int64>(entity.getProperty("id", -1));
            if (!Identifier(id, 128) || ordinal < 0 || !identities.insert(id).second
                || !ordinals.insert(ordinal).second || entities.getNumChildren() >= maximumSpatialEntities) return false;
            entities.appendChild(entity.createCopy(), nullptr);
        }
        for (auto& [id, pose] : records)
            if (!poses.emplace(id, std::move(pose)).second || poses.size() > maximumEntities) return false;
    }
    root.appendChild(entities, nullptr);
    lastSpatialParts_ = assembly.count;
    const auto result = Synchronize(Object({{"type", "keyframe"},
        {"base", Message(static_cast<juce::int64>(assembly.base))},
        {"tick", Message(static_cast<juce::int64>(assembly.tick))}, {"scene", assembly.scene},
        {"entity", assembly.entity}, {"origin", assembly.origin}, {"document", root.toXmlString()},
        {"poses", EncodePoses(poses)}, {"application", Get(message, "application")}}), maximumSpatialSyncBytes);
    spatialAssembly_.reset();
    return result;
}
} // namespace ce::gameplay
