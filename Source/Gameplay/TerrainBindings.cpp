#include "WorldSession.h"

#include "Frust/EngineFrustHost.h"
#include "Scene/FieldGeometry.h"
#include "Scene/GeometryDocument.h"
#include "engine/scalar_field_mesher.h"
#include <cmath>
#include <cstring>

namespace ce::gameplay
{
namespace
{
// A chunk entity of the baked terrain is a scene entity with this instance id (the editor's bake names them the same way).
std::string ChunkId(const engine::TerrainChunkCoord& c)
{
    return "terrain-" + std::to_string(c.x) + "-" + std::to_string(c.y) + "-" + std::to_string(c.z);
}

std::optional<engine::TerrainChunkCoord> ParseChunkId(const juce::String& id)
{
    if (!id.startsWith("terrain-")) return {};
    const auto parts = juce::StringArray::fromTokens(id.substring(8), "-", "");
    if (parts.size() != 3) return {};
    for (const auto& part : parts) if (part.isEmpty() || !part.containsOnly("0123456789")) return {};
    return engine::TerrainChunkCoord{parts[0].getIntValue(), parts[1].getIntValue(), parts[2].getIntValue()};
}

// The edits a world keeps (the persisted log) are stored in segments of this many edits, one keyed array each, so an accepted edit
// rewrites only the newest segment and the log is bounded by the store's keyed-byte budget rather than by one array.
constexpr std::size_t editsPerSegment = 4096;
constexpr std::size_t maximumTerrainEdits = 1000000;
std::string SegmentKey(std::size_t segment) { return "terrain_edits_" + std::to_string(segment); }

std::int64_t Bits(double value)
{
    std::int64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}
double FromBits(std::int64_t bits)
{
    double value = 0.0;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

struct BuildInput
{
    std::vector<float> values;
    std::vector<std::uint16_t> materials;
    engine::FieldChunk chunk;
};
} // namespace

// The authoritative terrain. A world's terrain is a project asset (docs/TERRAIN_AUTHORING.md) that the editor baked into the
// scene as one entity per chunk with its geometry. The asset is the volume behind that geometry: a game script loads it with
// engine_terrain_load, and every edit goes through TerrainVolume::Apply (the editor's one validated edit path), rebuilds the
// chunks it touched on a worker, and installs the new surface and its cooked collision through the same spatial service
// engine_field_mesh uses, so region persistence and replication need nothing new. What persists is the log of edits: the
// geometry comes back from the region checkpoint, and the log is replayed on the loaded volume so it agrees with it.
void WorldSession::BindTerrain()
{
    frust_.setTerrainBindings({
        [this](std::int64_t op, double x, double y, double z, double radius, double strength, std::int64_t material) {
            if (!terrain_ || !runner_.IsPlaying() || op < 0 || op > 4 || material < 0 || material > engine::terrainMaximumMaterial
                || terrainEdits_.size() / 8 >= maximumTerrainEdits) { ++terrainRefused_; return false; }
            engine::TerrainEdit edit;
            edit.op = static_cast<engine::TerrainBrushOp>(op);
            edit.centre = {x, y, z};
            edit.radius = radius;
            edit.strength = strength;
            edit.material = static_cast<std::uint16_t>(material);
            std::vector<engine::TerrainChunkCoord> affected;
            std::string error;
            if (!terrain_->Apply(edit, affected, error)) { ++terrainRefused_; return false; }
            terrain_->TakeDirty();
            ++terrainApplied_;
            for (const auto value : {static_cast<std::int64_t>(op), Bits(x), Bits(y), Bits(z), Bits(radius), Bits(strength),
                                     static_cast<std::int64_t>(material), std::int64_t{0}})
                terrainEdits_.push_back(value);
            PersistTerrainEdits();
            RebuildTerrain(affected);
            return true;
        },
        [this](double ox, double oy, double oz, double dx, double dy, double dz, double maxDistance) {
            const auto length = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (!terrain_ || !(length > 1.0e-9) || !std::isfinite(length)) return -1.0;
            const auto hit = terrain_->Raycast({ox, oy, oz}, {dx / length, dy / length, dz / length}, maxDistance);
            return hit ? *hit : -1.0;
        },
        [this](double x, double z) {
            if (!terrain_) return frust::EngineFrustHost::terrainNoHeight;
            const auto& layout = terrain_->GetLayout();
            const double top = layout.origin.y + (terrain_->SampleCounts()[1] - 1) * static_cast<double>(layout.spacing);
            const auto hit = terrain_->Raycast({x, top, z}, {0.0, -1.0, 0.0}, top - layout.origin.y);
            return hit ? top - *hit : frust::EngineFrustHost::terrainNoHeight;
        },
        [this](const std::string& name, const std::string& material) {
            if (!runner_.IsPlaying() || name.empty() || name.size() > 128 || material.size() > 256) return false;
            const juce::ScopedValueSetter world(currentPlayer_, juce::String{}); // the edit log is the world's, whoever's request loads the terrain
            if (terrain_ && terrainName_ == name) { terrainMaterial_ = material; return true; }
            std::vector<std::uint8_t> raw;
            std::string error;
            if (!runner_.LoadTerrain(name, raw, error)) { fieldError_ = juce::String(error); return false; }
            auto volume = std::make_unique<engine::TerrainVolume>(engine::TerrainVolume::Layout{});
            if (!volume->Deserialize(raw.data(), raw.size(), error)) { fieldError_ = juce::String(error); return false; }
            // Bring the volume to where the persisted geometry is: replay the edits this world has already made.
            std::vector<std::int64_t> log;
            for (std::size_t segment = 0;; ++segment) {
                const auto length = KeyedLength(SegmentKey(segment).c_str());
                if (length <= 0) break;
                const auto at = log.size();
                log.resize(at + static_cast<std::size_t>(length));
                ReadKeyed(SegmentKey(segment).c_str(), StoredArray::ints, reinterpret_cast<std::uint8_t*>(log.data() + at), length);
            }
            terrainEdits_.clear();
            std::vector<engine::TerrainChunkCoord> ignored;
            for (std::size_t i = 0; i + 8 <= log.size(); i += 8) {
                engine::TerrainEdit edit;
                edit.op = static_cast<engine::TerrainBrushOp>(log[i]);
                edit.centre = {FromBits(log[i + 1]), FromBits(log[i + 2]), FromBits(log[i + 3])};
                edit.radius = FromBits(log[i + 4]);
                edit.strength = FromBits(log[i + 5]);
                edit.material = static_cast<std::uint16_t>(log[i + 6]);
                if (volume->Apply(edit, ignored, error)) terrainEdits_.insert(terrainEdits_.end(), log.begin() + static_cast<std::ptrdiff_t>(i), log.begin() + static_cast<std::ptrdiff_t>(i + 8));
            }
            volume->TakeDirty();
            terrain_ = std::move(volume);
            terrainName_ = name;
            terrainMaterial_ = material;
            terrainStale_.clear();
            return true;
        }
    });
}

bool WorldSession::PersistTerrainEdits()
{
    if (terrainEdits_.empty()) return true;
    // Only the segment holding the newest edit changed; the older ones are already stored.
    const auto words = editsPerSegment * 8;
    const auto segment = (terrainEdits_.size() - 1) / words;
    const auto begin = segment * words;
    std::vector<std::uint8_t> bytes((terrainEdits_.size() - begin) * sizeof(std::int64_t));
    std::memcpy(bytes.data(), terrainEdits_.data() + begin, bytes.size());
    const juce::ScopedValueSetter world(currentPlayer_, juce::String{}); // the terrain belongs to the world, not to the player whose request edited it
    return WriteKeyed(SegmentKey(segment).c_str(), StoredArray::ints, std::move(bytes), false);
}

void WorldSession::RebuildTerrain(const std::vector<engine::TerrainChunkCoord>& chunks)
{
    if (!terrain_ || !spatial_) return;
    for (const auto& coord : chunks) {
        auto input = std::make_shared<BuildInput>();
        if (!terrain_->ExtractChunk(coord, 0, input->values, input->materials, input->chunk)) { ++fieldFailures_; continue; }
        ++terrainBuilds_;
        const auto id = juce::String(ChunkId(coord));
        jobs_.Submit<scene::FieldGeometry>(0,
            [input, material = terrainMaterial_](const engine::JobCancellation& cancel) -> scene::FieldGeometry {
                if (cancel.Requested()) return {};
                return scene::BuildFieldGeometry(input->chunk, material);
            },
            [this, id, coord](scene::FieldGeometry&& build) {
                bool installed = true;
                if (build.empty) {
                    installed = spatial_->SubmitSurface(id, nullptr);
                    spatial_->SubmitCollider(id, nullptr, scene::GeneratedCollisionKind::staticTriangles);
                } else {
                    scene::GeometryData surface = *build.surface, collision = *build.collision;
                    installed = spatial_->SubmitSurface(id, &surface)
                        && spatial_->SubmitCollider(id, &collision, scene::GeneratedCollisionKind::staticTriangles, std::move(build.cooked));
                }
                // A chunk whose region is not resident keeps the volume's newer state; it is rebuilt when the region loads.
                if (installed) terrainStale_.erase(coord); else terrainStale_.insert(coord);
            },
            [this](const std::string& message) { ++fieldFailures_; fieldError_ = juce::String(message); });
    }
}

void WorldSession::TerrainRegionLoaded(const juce::ValueTree& document)
{
    if (!terrain_ || terrainStale_.empty()) return;
    std::vector<engine::TerrainChunkCoord> due;
    for (const auto entity : document.getChildWithName("Entities")) {
        const auto coord = ParseChunkId(entity.getProperty("instanceId").toString());
        if (coord && terrainStale_.contains(*coord)) due.push_back(*coord);
    }
    if (!due.empty()) RebuildTerrain(due);
}
} // namespace ce::gameplay
