#include "WorldSession.h"

#include "Frust/EngineFrustHost.h"
#include "Scene/Components.h"
#include "Scene/FieldGeometry.h"
#include "Scene/GeometryDocument.h"
#include "engine/scalar_field_mesher.h"
#include <cmath>
#include <stdexcept>

namespace ce::gameplay
{
namespace
{
// What a worker produces for one volumetric chunk; installed on the simulation thread. Built by the same function the editor's
// terrain tools use.
using FieldBuild = scene::FieldGeometry;

// An absolute world position. The only limit is the spatial address range of the region grid, which rejects what it cannot address.
std::optional<engine::DVec3> Position(double x, double y, double z)
{
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return {};
    return engine::DVec3{x, y, z};
}

bool ValidVertex(const Vertex& vertex)
{
    const auto valid = [](float value) { return std::isfinite(value) && std::abs(value) <= 1000000.0f; };
    for (auto value : vertex.position) if (!valid(value)) return false;
    for (auto value : vertex.normal) if (!valid(value)) return false;
    for (auto value : vertex.uv) if (!valid(value)) return false;
    return true;
}
} // namespace

void WorldSession::BindSpatial()
{
    if (!spatial_) return;
    frust_.setObjectBindings({
        [this](const std::string& definition, double x, double y, double z) {
            const auto position = Position(x, y, z);
            if (!position || !runner_.IsPlaying()) return std::string{};
            juce::String error;
            const auto id = spatial_->Spawn(objects_, juce::String(definition), *position, error);
            if (id.isEmpty()) { juce::Logger::writeToLog("Object spawn failed: " + error); return std::string{}; }
            addedRuntimeEntities_ = true;
            return id.toStdString();
        },
        [this] {
            std::vector<std::string> ids;
            for (const auto& id : objects_.ids()) ids.push_back(id.toStdString());
            return ids;
        }
    });
    frust_.setSpatialBindings({
        [this](double x, double y, double z) {
            const auto region = spatial_->Locate(x, y, z);
            return region ? RegionName(*region).toStdString() : std::string{};
        },
        [this](const std::string& id) {
            const auto region = spatial_->EntityRegion(juce::String(id));
            return region ? RegionName(*region).toStdString() : std::string{};
        },
        [this](const std::string& name, double x, double y, double z, const std::string& behavior, const std::string& wanted) {
            const auto position = Position(x, y, z);
            if (!position || !runner_.IsPlaying() || (!behavior.empty() && !frust_.isObjectBehaviorLoaded(behavior)))
                return std::string{};
            const auto id = spatial_->Create(juce::String(name), *position, juce::String(behavior), juce::String(wanted));
            if (id.isNotEmpty()) addedRuntimeEntities_ = true;
            return id.toStdString();
        },
        [this](const std::string& id) { return runner_.IsPlaying() && spatial_->QueueDestroy(juce::String(id)); },
        [this](const std::string& id, double x, double y, double z) {
            const auto position = Position(x, y, z);
            return position && runner_.IsPlaying() && spatial_->Transform(juce::String(id), *position);
        },
        [this](const std::string& id, std::int64_t kind, const std::string& material) {
            if (!runner_.IsPlaying() || !Identifier(juce::String(id), 128) || kind < 0 || kind > 2
                || material.size() > 256 || draft_) return false;
            draft_.emplace(GeometryDraft{juce::String(id), kind, {}});
            draft_->data.material = material;
            return true;
        },
        [this](const Vertex& vertex) {
            if (!draft_ || !ValidVertex(vertex) || draft_->data.vertices.size() >= scene::maximumGeneratedVertices)
                return false;
            draft_->data.vertices.push_back(vertex);
            return true;
        },
        [this](std::int64_t index) {
            if (!draft_ || index < 0 || index >= static_cast<std::int64_t>(scene::maximumGeneratedVertices)
                || draft_->data.indices.size() >= scene::maximumGeneratedIndices) return false;
            draft_->data.indices.push_back(static_cast<std::uint32_t>(index));
            return true;
        },
        [this](bool commit) {
            if (!draft_) return false;
            auto draft = std::exchange(draft_, {});
            if (!commit) return true;
            return draft->kind == 0 ? spatial_->SubmitSurface(draft->entity, &draft->data)
                : spatial_->SubmitCollider(draft->entity, &draft->data,
                    draft->kind == 1 ? scene::GeneratedCollisionKind::staticTriangles : scene::GeneratedCollisionKind::dynamicConvex);
        },
        [this](const std::string& id, bool collision) {
            if (!runner_.IsPlaying()) return false;
            return collision ? spatial_->SubmitCollider(juce::String(id), nullptr, scene::GeneratedCollisionKind::staticTriangles)
                             : spatial_->SubmitSurface(juce::String(id), nullptr);
        },
        [this](const std::string& id, const std::string& material, std::vector<float>&& field, std::vector<std::uint16_t>&& materialIds,
               std::array<int, 3> cells, double spacing, std::array<double, 3> origin, std::uint8_t skirtFaces, double skirtDepth) {
            if (!runner_.IsPlaying() || !Identifier(juce::String(id), 128) || material.size() > 256 || !std::isfinite(spacing)
                || spacing <= 0.0 || spacing > 1000.0) return false;
            for (const auto value : origin) if (!std::isfinite(value)) return false;
            const auto count = static_cast<std::size_t>(engine::FieldSamplesPerAxis(cells[0])) * engine::FieldSamplesPerAxis(cells[1])
                * engine::FieldSamplesPerAxis(cells[2]);
            if (field.size() != count || (!materialIds.empty() && materialIds.size() != count)) return false;
            for (const auto value : field) if (!std::isfinite(value)) return false;
            const juce::String entity(id);
            jobs_.Submit<FieldBuild>(0,
                [field = std::move(field), materialIds = std::move(materialIds), cells, spacing, origin, material, skirtFaces, skirtDepth](const engine::JobCancellation& cancel) {
                    if (cancel.Requested()) return FieldBuild{};
                    engine::FieldChunk chunk;
                    chunk.cells = cells;
                    chunk.spacing = static_cast<float>(spacing);
                    chunk.origin = origin;
                    chunk.values = field;
                    chunk.materials = materialIds;
                    chunk.skirtFaces = skirtFaces;
                    chunk.skirtDepth = static_cast<float>(skirtDepth);
                    return scene::BuildFieldGeometry(chunk, material);
                },
                [this, entity](FieldBuild&& build) {
                    if (build.empty) {
                        spatial_->SubmitSurface(entity, nullptr);
                        spatial_->SubmitCollider(entity, nullptr, scene::GeneratedCollisionKind::staticTriangles);
                        return;
                    }
                    scene::GeometryData surface = *build.surface, collision = *build.collision;
                    if (spatial_->SubmitSurface(entity, &surface))
                        spatial_->SubmitCollider(entity, &collision, scene::GeneratedCollisionKind::staticTriangles, std::move(build.cooked));
                },
                [this](const std::string& message) { ++fieldFailures_; fieldError_ = juce::String(message); });
            return true;
        },
        [this](const std::string& id, std::int64_t kind, const std::string& material,
               std::vector<Vertex>&& vertices, std::vector<std::uint32_t>&& indices) {
            if (!runner_.IsPlaying() || !Identifier(juce::String(id), 128) || kind < 0 || kind > 2 || material.size() > 256
                || vertices.size() > scene::maximumGeneratedVertices || indices.size() > scene::maximumGeneratedIndices) return false;
            for (const auto& vertex : vertices) if (!ValidVertex(vertex)) return false;
            scene::GeometryData data;
            data.material = material;
            data.vertices = std::move(vertices);
            data.indices = std::move(indices);
            return kind == 0 ? spatial_->SubmitSurface(juce::String(id), &data)
                : spatial_->SubmitCollider(juce::String(id), &data,
                    kind == 1 ? scene::GeneratedCollisionKind::staticTriangles : scene::GeneratedCollisionKind::dynamicConvex);
        }
    });
}

std::optional<engine::DVec3> WorldSession::PlayerAbsolute(const juce::String& id) const
{
    if (id.isEmpty()) return {};
    std::lock_guard lock(world_.RegistryMutex());
    const auto& registry = world_.Registry();
    const auto entities = registry.view<const scene::InstanceId, const engine::Transform>();
    for (auto entity : entities)
        if (entities.get<const scene::InstanceId>(entity).value == id) return engine::ZoneManager::PositionOf(zones_, registry, entity);
    return {};
}

std::optional<engine::DVec3> WorldSession::ToAbsolute(const juce::String& id, engine::Vec3 local) const
{
    if (id.isEmpty()) return {};
    std::lock_guard lock(world_.RegistryMutex());
    const auto& registry = world_.Registry();
    const auto entities = registry.view<const scene::InstanceId, const engine::Transform>();
    for (auto entity : entities) {
        if (entities.get<const scene::InstanceId>(entity).value != id) continue;
        const auto* member = registry.try_get<engine::ZoneMember>(entity);
        return zones_.FrameOf(member != nullptr ? member->zone : 0).ToWorldPoint(local);
    }
    return {};
}

std::optional<engine::Vec3> WorldSession::PlayerAnchor(const juce::String& id) const
{
    if (id.isEmpty()) return {};
    std::lock_guard lock(world_.RegistryMutex());
    const auto& registry = world_.Registry();
    const auto entities = registry.view<const scene::InstanceId, const engine::Transform>();
    for (auto entity : entities) {
        if (entities.get<const scene::InstanceId>(entity).value == id)
            return entities.get<const engine::Transform>(entity).position;
    }
    return {};
}

void WorldSession::UpdateSpatial(bool waitForPreparation)
{
    if (!spatial_) return;
    jobs_.PumpCompletions(2); // finished terrain chunks install here, on the simulation thread
    std::vector<engine::DVec3> anchors;
    for (const auto& [id, client] : clients_) {
        (void)id;
        if (client.identity.playerId.isEmpty()) continue;
        if (const auto position = PlayerAbsolute(players_.at(client.identity.playerId).entityId)) anchors.push_back(*position);
    }
    spatial_->Update(anchors, {
        [this] { return Snapshot(); },
        [this](const juce::ValueTree& document) {
            RestoreBodyMotion(document);
            TerrainRegionLoaded(document);
            if (!runner_.PrepareAddedEntities()) error_ = runner_.LastError();
            for (const auto entity : document.getChildWithName("Entities"))
                Dispatch("on_region_loaded", {}, entity.getProperty("instanceId").toString());
        },
        [this](std::int64_t entity) {
            const auto tick = static_cast<std::int64_t>(world_.CurrentTick());
            frust_.gameplayEvent(entity, "on_region_unloaded", tick);
            frust_.notifyObjectDestroyed(static_cast<entt::entity>(entity), tick);
        }
    }, waitForPreparation);
    if (std::exchange(addedRuntimeEntities_, false) && !runner_.PrepareAddedEntities()) error_ = runner_.LastError();
    draft_.reset();
}
} // namespace ce::gameplay
