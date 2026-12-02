#include "Terrain/TerrainBake.h"

#include "Physics/PhysicsComponents.h"
#include "Scene/Components.h"
#include "Scene/FieldGeometry.h"
#include "Scene/GeneratedGeometry.h"

#include <chrono>
#include <mutex>
#include <vector>

namespace ce::terrain
{
namespace
{
std::string ChunkId(const engine::TerrainChunkCoord& c)
{
    return "terrain-" + std::to_string(c.x) + "-" + std::to_string(c.y) + "-" + std::to_string(c.z);
}
} // namespace

bool ParseBakedChunkId(const std::string& id, engine::TerrainChunkCoord& coord)
{
    if (id.rfind("terrain-", 0) != 0) return false;
    int values[3] = {};
    std::size_t at = 8;
    for (int axis = 0; axis < 3; ++axis) {
        std::size_t end = at;
        while (end < id.size() && id[end] >= '0' && id[end] <= '9') ++end;
        if (end == at || end - at > 6) return false;
        values[axis] = std::stoi(id.substr(at, end - at));
        at = end;
        if (axis < 2) { if (at >= id.size() || id[at] != '-') return false; ++at; }
    }
    if (at != id.size()) return false;
    coord = {values[0], values[1], values[2]};
    return true;
}

std::size_t RemoveBakedTerrain(engine::World& world)
{
    std::lock_guard lock(world.RegistryMutex());
    auto& registry = world.Registry();
    std::vector<entt::entity> doomed;
    engine::TerrainChunkCoord ignored;
    for (const auto entity : registry.view<scene::InstanceId>())
        if (ParseBakedChunkId(registry.get<scene::InstanceId>(entity).value.toStdString(), ignored)) doomed.push_back(entity);
    for (const auto entity : doomed) registry.destroy(entity);
    return doomed.size();
}

bool BakeTerrain(const engine::TerrainVolume& volume, const std::string& material, engine::World& world, BakeResult& result, std::string& error)
{
    const auto start = std::chrono::steady_clock::now();
    result = {};
    struct Built { engine::TerrainChunkCoord coord; scene::FieldGeometry geometry; };
    std::vector<Built> built;
    std::vector<float> values;
    std::vector<std::uint16_t> materials;
    for (const auto& coord : volume.AllChunks()) {
        engine::FieldChunk chunk;
        if (!volume.ExtractChunk(coord, 0, values, materials, chunk)) { error = "A terrain chunk could not be sampled."; return false; }
        try {
            built.push_back({coord, scene::BuildFieldGeometry(chunk, material)});
        } catch (const std::exception& failure) {
            error = "Chunk " + ChunkId(coord) + " could not be baked: " + failure.what();
            return false;
        }
    }
    RemoveBakedTerrain(world);
    std::lock_guard lock(world.RegistryMutex());
    auto& registry = world.Registry();
    for (auto& item : built) {
        const auto entity = registry.create();
        const auto origin = volume.ChunkOrigin(item.coord);
        registry.emplace<scene::Name>(entity, scene::Name{"Terrain chunk " + juce::String(item.coord.x) + " " + juce::String(item.coord.y) + " " + juce::String(item.coord.z)});
        registry.emplace<scene::InstanceId>(entity, scene::InstanceId{juce::String(ChunkId(item.coord))});
        // Marked runtime-managed: the spatial service replaces the geometry of such entities (an authoritative terrain edit rebuilds a
        // chunk), and refuses to touch plain authored ones.
        registry.emplace<scene::RuntimeCreated>(entity);
        auto& transform = registry.emplace<engine::Transform>(entity);
        transform.position = {static_cast<float>(origin.x), static_cast<float>(origin.y), static_cast<float>(origin.z)};
        ++result.chunks;
        if (item.geometry.empty) continue;
        registry.emplace<scene::GeneratedSurface>(entity, scene::GeneratedSurface{item.geometry.surface});
        registry.emplace<scene::GeneratedCollider>(entity, scene::GeneratedCollider{item.geometry.collision, scene::GeneratedCollisionKind::staticTriangles});
        // The physics world makes a body for an entity that has both of these; its shape is the generated collider above.
        physics::RigidBodyComponent body;
        body.motionType = physics::MotionType::Static;
        registry.emplace<physics::RigidBodyComponent>(entity, body);
        registry.emplace<physics::ColliderComponent>(entity);
        ++result.meshedChunks;
        result.surfaceTriangles += item.geometry.surface->indices.size() / 3;
        result.collisionTriangles += item.geometry.collision->indices.size() / 3;
    }
    result.millis = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    return true;
}
} // namespace ce::terrain
