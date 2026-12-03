#include "WorldSession.h"

namespace ce::gameplay
{
using namespace std::chrono_literals;
namespace
{
constexpr std::size_t fragmentBytes = 12000;

Message IntegerWire(std::int64_t value) { return Message(static_cast<juce::int64>(value)); }

std::string CellDocument(const juce::ValueTree& entities, const Poses& poses)
{
    juce::ValueTree root("CreationEngineScene");
    root.appendChild(entities, nullptr);
    return Encode(Object({{"document", root.toXmlString()}, {"poses", EncodePoses(poses)}}));
}
}

bool WorldSession::QueueSpatialBaseline(Client& client, std::int64_t base, engine::Tick tick,
                                       const juce::String& controlled, const juce::ValueTree& document,
                                       const Poses& poses, const Message& application,
                                       const std::map<juce::String, Region>& membership)
{
    struct Cell { juce::ValueTree entities{"Entities"}; Poses poses; };
    std::map<juce::String, Cell> cells;
    const auto entities = document.getChildWithName("Entities");
    for (const auto entity : entities) {
        const auto id = entity.getProperty("instanceId").toString();
        const auto found = membership.find(id);
        if (found != membership.end() && !poses.contains(id) && entity.getChildWithName("Transform").isValid())
            continue;
        const auto label = found == membership.end() ? juce::String("common") : RegionName(found->second);
        auto& cell = cells[label];
        cell.entities.appendChild(entity.createCopy(), nullptr);
        if (const auto pose = poses.find(id); pose != poses.end()) cell.poses.emplace(id, pose->second);
    }

    std::deque<std::string> parts;
    std::size_t bytes = 0;
    for (const auto& [region, cell] : cells) {
        const auto wire = CellDocument(cell.entities, cell.poses);
        bytes += wire.size();
        if (bytes > maximumSpatialSyncBytes) return false;
        for (std::size_t offset = 0; offset < wire.size(); offset += fragmentBytes) {
            if (parts.size() >= maximumSpatialSyncParts) return false;
            const auto length = std::min(fragmentBytes, wire.size() - offset);
            parts.push_back(Encode(Object({{"type", "spatial_part"}, {"base", IntegerWire(base)},
                {"index", static_cast<int>(parts.size())}, {"region", region},
                {"data", juce::Base64::toBase64(wire.data() + offset, length)}})));
        }
    }
    parts.push_front(Encode(Object({{"type", "spatial_begin"}, {"base", IntegerWire(base)},
        {"tick", IntegerWire(static_cast<std::int64_t>(tick))}, {"scene", runner_.Scene().id},
        {"entity", controlled}, {"origin", EncodeOrigin(client.frameOrigin)}, {"count", static_cast<int>(parts.size())}})));
    parts.push_back(Encode(Object({{"type", "spatial_end"}, {"base", IntegerWire(base)}, {"application", application}})));
    client.spatialGeneration = spatial_->Generation();
    client.spatialOutput = std::move(parts);
    client.spatialDeadline = Clock::now() + std::chrono::seconds(spatialSyncSeconds(static_cast<int>(client.spatialOutput.size())));
    return true;
}

void WorldSession::DrainSpatialReplication()
{
    for (auto& [id, client] : clients_) {
        if (client.spatialOutput.empty() || client.identity.playerId.isEmpty()) continue;
        if (Clock::now() >= client.spatialDeadline) {
            client.spatialOutput.clear();
            ++syncFailures_;
            Deny(id, client, "spatial_synchronization_timeout");
            continue;
        }
        for (int sent = 0; sent < 4 && !client.spatialOutput.empty(); ++sent) {
            if (!transport_.Send(id, Lane::control, client.spatialOutput.front())) break;
            client.spatialOutput.pop_front();
        }
    }
}
} // namespace ce::gameplay
