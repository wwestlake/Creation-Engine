#include "WorldSession.h"

namespace ce::gameplay
{
using namespace std::chrono_literals;
namespace
{
constexpr std::size_t fragmentBytes = 12000;

Message IntegerWire(std::int64_t value) { return Message(static_cast<juce::int64>(value)); }

// A region cell is its entity documents only. Poses change every tick and travel in their own part sequence ("poses"), so a
// cell whose entities did not change keeps its content hash and the client keeps its copy of it.
// A fingerprint of a cell's entity documents that does not read mesh payloads: a compact surface carries the serial of its
// encoding (scene::CompactSurface), which identifies its bytes. Equal fingerprints mean an equal cell, so its wire is reused.
std::uint64_t Fingerprint(const juce::ValueTree& tree, std::uint64_t hash = 14695981039346656037ull)
{
    const auto mix = [&hash](const juce::String& text) {
        for (auto p = text.getCharPointer(); !p.isEmpty(); ++p) { hash ^= static_cast<std::uint64_t>(*p); hash *= 1099511628211ull; }
        hash ^= 0xff; hash *= 1099511628211ull;
    };
    mix(tree.getType().toString());
    const bool encoded = tree.hasProperty("encoding");
    for (int i = 0; i < tree.getNumProperties(); ++i) {
        const auto name = tree.getPropertyName(i);
        mix(name.toString());
        if (!(encoded && name == juce::Identifier("bytes"))) mix(tree.getProperty(name).toString());
    }
    for (const auto child : tree) hash = Fingerprint(child, hash);
    return hash;
}

std::string CellDocument(const juce::ValueTree& entities)
{
    juce::ValueTree root("CreationEngineScene");
    root.appendChild(entities, nullptr);
    return Encode(Object({{"document", root.toXmlString()}}));
}
}

bool WorldSession::QueueSpatialBaseline(Client& client, std::int64_t base, engine::Tick tick,
                                       const juce::String& controlled, const juce::ValueTree& document,
                                       const Poses& poses, const Message& application,
                                       const std::map<juce::String, Region>& membership)
{
    std::map<juce::String, juce::ValueTree> cells;
    const auto entities = document.getChildWithName("Entities");
    for (const auto entity : entities) {
        const auto id = entity.getProperty("instanceId").toString();
        const auto found = membership.find(id);
        if (found != membership.end() && !poses.contains(id) && entity.getChildWithName("Transform").isValid())
            continue;
        const auto label = found == membership.end() ? juce::String("common") : RegionName(found->second);
        auto& cell = cells.try_emplace(label, juce::ValueTree("Entities")).first->second;
        cell.appendChild(entity.createCopy(), nullptr);
    }

    std::deque<std::string> parts;
    std::size_t bytes = 0;
    bool fits = true;
    const auto fragment = [&](const juce::String& label, const std::string& wire) {
        bytes += wire.size();
        if (bytes > maximumSpatialSyncBytes) { fits = false; return; }
        for (std::size_t offset = 0; offset < wire.size(); offset += fragmentBytes) {
            if (parts.size() >= maximumSpatialSyncParts) { fits = false; return; }
            const auto length = std::min(fragmentBytes, wire.size() - offset);
            parts.push_back(Encode(Object({{"type", "spatial_part"}, {"base", IntegerWire(base)},
                {"index", static_cast<int>(parts.size())}, {"region", label},
                {"data", juce::Base64::toBase64(wire.data() + offset, length)}})));
        }
    };
    // Only cells that changed since the client's last synchronization are sent; the others are named in "keep" with their hash.
    std::map<juce::String, std::uint64_t> sent;
    juce::Array<Message> keep;
    for (const auto& [region, cell] : cells) {
        const auto print = Fingerprint(cell);
        auto& cached = cellWires_[region];
        if (cached.fingerprint != print || cached.wire.empty()) {
            cached.wire = CellDocument(cell);
            cached.hash = SpatialCellHash(cached.wire);
            cached.fingerprint = print;
            cached.revision = ++cellRevision_; // the cell's authoritative revision: a new one for every content change
        }
        const auto& wire = cached.wire;
        const auto hash = cached.hash;
        sent.emplace(region, hash);
        if (const auto before = client.sentCells.find(region); before != client.sentCells.end() && before->second == hash) {
            keep.add(Message(juce::Array<Message>{region, SpatialCellHashText(hash)}));
            continue;
        }
        fragment(region, wire);
    }
    fragment("poses", Encode(Object({{"poses", EncodePoses(poses)}})));
    if (!fits) return false;
    const auto keptCells = static_cast<std::size_t>(keep.size());
    parts.push_front(Encode(Object({{"type", "spatial_begin"}, {"base", IntegerWire(base)},
        {"tick", IntegerWire(static_cast<std::int64_t>(tick))}, {"scene", runner_.Scene().id},
        {"entity", controlled}, {"origin", EncodeOrigin(client.frameOrigin)}, {"count", static_cast<int>(parts.size())},
        {"keep", Message(std::move(keep))}})));
    parts.push_back(Encode(Object({{"type", "spatial_end"}, {"base", IntegerWire(base)}, {"application", application}})));
    client.sentCells = std::move(sent);
    client.lastCellsSent = cells.size() - keptCells;
    client.lastCellsKept = keptCells;
    client.spatialGeneration = spatial_->Generation();
    client.spatialOutput = std::move(parts);
    client.spatialDeadline = Clock::now() + std::chrono::seconds(spatialSyncSeconds(static_cast<int>(client.spatialOutput.size())));
    ++spatialSyncs_;
    spatialCellsSent_ += cells.size() - keptCells;
    spatialCellsKept_ += keptCells;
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
