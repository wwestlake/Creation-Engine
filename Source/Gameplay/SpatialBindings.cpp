#include "WorldSession.h"

#include "Frust/EngineFrustHost.h"
#include "Scene/Components.h"
#include <cmath>

namespace ce::gameplay
{
namespace
{
std::optional<engine::Vec3> Position(double x, double y, double z)
{
    const auto valid = [](double value) { return std::isfinite(value) && std::abs(value) <= 16000000.0; };
    if (!valid(x) || !valid(y) || !valid(z)) return {};
    return engine::Vec3{static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)};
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
    frust_.setSpatialBindings({
        [this](double x, double y, double z) {
            const auto region = spatial_->Locate(x, y, z);
            return region ? RegionName(*region).toStdString() : std::string{};
        },
        [this](const std::string& id) {
            const auto region = spatial_->EntityRegion(juce::String(id));
            return region ? RegionName(*region).toStdString() : std::string{};
        },
        [this](const std::string& name, double x, double y, double z, const std::string& behavior) {
            const auto position = Position(x, y, z);
            if (!position || !runner_.IsPlaying() || (!behavior.empty() && !frust_.isObjectBehaviorLoaded(behavior)))
                return std::string{};
            const auto id = spatial_->Create(juce::String(name), *position, juce::String(behavior));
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
    std::vector<engine::Vec3> anchors;
    for (const auto& [id, client] : clients_) {
        (void)id;
        if (client.identity.playerId.isEmpty()) continue;
        if (const auto position = PlayerAnchor(players_.at(client.identity.playerId).entityId)) anchors.push_back(*position);
    }
    spatial_->Update(anchors, {
        [this] { return Snapshot(); },
        [this](const juce::ValueTree& document) {
            RestoreBodyMotion(document);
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
