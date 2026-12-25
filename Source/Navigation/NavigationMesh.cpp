#include "Navigation/NavigationMesh.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <map>

#include <Jolt/Jolt.h>
#include <Jolt/Math/Quat.h>
#include <Jolt/Math/Vec3.h>
#include <recastnavigation/DetourCrowd.h>
#include <recastnavigation/DetourNavMesh.h>
#include <recastnavigation/DetourNavMeshBuilder.h>
#include <recastnavigation/DetourNavMeshQuery.h>
#include <recastnavigation/Recast.h>

#include "engine/core_components.h"
#include "engine/world.h"
#include "Physics/PhysicsComponents.h"
#include "Scene/GeneratedGeometry.h"

namespace ce::navigation
{
namespace
{
constexpr unsigned short kWalkable = 1;

struct Soup {
    std::vector<float> vertices;
    std::vector<int> triangles;
    void Add(const JPH::Vec3& p) { vertices.insert(vertices.end(), { p.GetX(), p.GetY(), p.GetZ() }); }
    int Count() const { return static_cast<int>(vertices.size() / 3); }
    void Tri(int a, int b, int c) { triangles.insert(triangles.end(), { a, b, c }); }
    JPH::Vec3 At(int i) const { return JPH::Vec3(vertices[i * 3], vertices[i * 3 + 1], vertices[i * 3 + 2]); }
    // Recast's normal is (b - a) x (c - a), walkable when it points up: wind the triangle so that normal points along `outward`.
    void Facing(int a, int b, int c, const JPH::Vec3& outward)
    {
        if ((At(b) - At(a)).Cross(At(c) - At(a)).Dot(outward) < 0.0f) std::swap(b, c);
        Tri(a, b, c);
    }
    // For a convex solid: wind the triangle away from the solid's centre.
    void Out(int a, int b, int c, const JPH::Vec3& centre) { Facing(a, b, c, (At(a) + At(b) + At(c)) / 3.0f - centre); }
};

// A unit-free prism or box: `ring` points around the Y axis at heights -h and +h, closed top and bottom.
void AddPrism(Soup& soup, const JPH::Vec3& centre, const JPH::Quat& rotation, float rx, float rz, float h, int sides)
{
    const int base = soup.Count();
    for (int level = 0; level < 2; ++level)
        for (int i = 0; i < sides; ++i) {
            const float angle = (static_cast<float>(i) + 0.5f) * JPH::JPH_PI * 2.0f / static_cast<float>(sides);
            soup.Add(centre + rotation * JPH::Vec3(std::cos(angle) * rx, level == 0 ? -h : h, std::sin(angle) * rz));
        }
    for (int i = 0; i < sides; ++i) {
        const int a = base + i, b = base + (i + 1) % sides, c = a + sides, d = b + sides;
        soup.Out(a, c, b, centre); soup.Out(b, c, d, centre);   // sides
    }
    for (int i = 1; i + 1 < sides; ++i) {
        soup.Out(base + sides, base + sides + i + 1, base + sides + i, centre);   // top
        soup.Out(base, base + i, base + i + 1, centre);                           // bottom
    }
}

// The world's static, non-sensor colliders as a triangle soup. `region` (minX, minY, minZ, maxX, maxY, maxZ in metres, only X and Z
// are used) keeps just the colliders that can reach it; null keeps everything.
Soup CollectSoup(engine::World& world, const float* region, int& entities)
{
    Soup soup;
    entities = 0;
    {
        std::lock_guard lock(world.RegistryMutex());
        auto& registry = world.Registry();
        auto view = registry.view<physics::RigidBodyComponent, physics::ColliderComponent, engine::Transform>();
        for (const auto entity : view) {
            const auto& body = view.get<physics::RigidBodyComponent>(entity);
            const auto& collider = view.get<physics::ColliderComponent>(entity);
            if (body.motionType != physics::MotionType::Static || collider.isSensor) continue;
            if (registry.all_of<physics::CharacterControllerTag>(entity)) continue;
            const auto& transform = view.get<engine::Transform>(entity);
            const JPH::Vec3 centre(transform.position.x, transform.position.y, transform.position.z);
            const auto rotation = JPH::Quat::sEulerAngles(JPH::Vec3(transform.eulerRotationRadians.x, transform.eulerRotationRadians.y,
                                                                    transform.eulerRotationRadians.z));
            // Streaming: skip what cannot touch the region. Primitives by a bounding radius around their centre.
            if (region != nullptr && !registry.all_of<scene::GeneratedCollider>(entity)) {
                const float reach = collider.shape == physics::ColliderShapeKind::Box
                    ? std::sqrt(collider.halfExtentX * collider.halfExtentX + collider.halfExtentY * collider.halfExtentY + collider.halfExtentZ * collider.halfExtentZ)
                    : collider.radius + collider.halfHeight;
                if (centre.GetX() + reach < region[0] || centre.GetX() - reach > region[3] || centre.GetZ() + reach < region[2]
                    || centre.GetZ() - reach > region[5]) continue;
            }
            if (const auto* generated = registry.try_get<scene::GeneratedCollider>(entity)) {
                if (generated->data == nullptr || generated->kind != scene::GeneratedCollisionKind::staticTriangles) continue;
                const int base = soup.Count();
                float lo[2] = { 1e30f, 1e30f }, hi[2] = { -1e30f, -1e30f };
                for (const auto& vertex : generated->data->vertices) {
                    const auto world = centre + rotation * JPH::Vec3(vertex.position[0], vertex.position[1], vertex.position[2]);
                    soup.Add(world);
                    lo[0] = std::min(lo[0], world.GetX()); hi[0] = std::max(hi[0], world.GetX());
                    lo[1] = std::min(lo[1], world.GetZ()); hi[1] = std::max(hi[1], world.GetZ());
                }
                if (region != nullptr && (hi[0] < region[0] || lo[0] > region[3] || hi[1] < region[2] || lo[1] > region[5])) {
                    soup.vertices.resize(static_cast<std::size_t>(base) * 3);   // does not reach the region: not part of it
                    continue;
                }
                const auto& source = generated->data->vertices;
                const auto& indices = generated->data->indices;
                for (std::size_t i = 0; i + 2 < indices.size(); i += 3) {
                    if (indices[i] >= source.size() || indices[i + 1] >= source.size() || indices[i + 2] >= source.size()) continue;
                    // Wound by the mesh's own vertex normals, whatever winding its renderer uses.
                    JPH::Vec3 normal = JPH::Vec3::sZero();
                    for (int k = 0; k < 3; ++k) {
                        const auto& n = source[indices[i + k]].normal;
                        normal += JPH::Vec3(n[0], n[1], n[2]);
                    }
                    soup.Facing(base + static_cast<int>(indices[i]), base + static_cast<int>(indices[i + 1]),
                                base + static_cast<int>(indices[i + 2]), rotation * normal);
                }
            } else if (collider.shape == physics::ColliderShapeKind::Box) {
                const float x = collider.halfExtentX, y = collider.halfExtentY, z = collider.halfExtentZ;
                const int base = soup.Count();
                for (int i = 0; i < 8; ++i)
                    soup.Add(centre + rotation * JPH::Vec3((i & 1) ? x : -x, (i & 2) ? y : -y, (i & 4) ? z : -z));
                const int faces[6][4] = { {0,2,6,4}, {1,5,7,3}, {0,4,5,1}, {2,3,7,6}, {0,1,3,2}, {4,6,7,5} };
                for (const auto& f : faces) {
                    soup.Out(base + f[0], base + f[1], base + f[2], centre);
                    soup.Out(base + f[0], base + f[2], base + f[3], centre);
                }
            } else if (collider.shape == physics::ColliderShapeKind::Sphere) {
                AddPrism(soup, centre, rotation, collider.radius, collider.radius, collider.radius, 12);
            } else {
                AddPrism(soup, centre, rotation, collider.radius, collider.radius, collider.halfHeight + collider.radius, 12);
            }
            ++entities;
        }
    }
    return soup;
}
}

struct NavigationMesh::Impl {
    dtNavMesh* mesh = nullptr;
    dtNavMeshQuery* query = nullptr;
    dtQueryFilter filter;
    BuildReport last;
    juce::String lastError;
    std::uint64_t queries = 0;
    // Streamed mode: tiles keyed by (x, y) in tile units; ref 0 marks a tile that was built and has nothing walkable.
    struct TileState { dtTileRef ref = 0; std::uint64_t used = 0; };
    bool tiled = false;
    float tileSize = 32.0f;
    int maxTiles = 64;
    std::uint64_t clock = 0;
    std::map<std::pair<int, int>, TileState> tiles;
    dtCrowd* crowd = nullptr;
    std::vector<float> crowdTargets;   // per agent: the requested target (x, y, z), NaN when none
    Impl() { filter.setIncludeFlags(kWalkable); filter.setExcludeFlags(0); }
    ~Impl() { Release(); }
    void Release()
    {
        dtFreeCrowd(crowd); crowd = nullptr; crowdTargets.clear();
        dtFreeNavMeshQuery(query); query = nullptr;
        dtFreeNavMesh(mesh); mesh = nullptr;
        tiled = false;
        tiles.clear();
    }
};

NavigationMesh::NavigationMesh() : impl_(std::make_unique<Impl>()) {}
NavigationMesh::~NavigationMesh() = default;

void NavigationMesh::Clear()
{
    std::lock_guard lock(mutex_);
    impl_->Release();
    impl_->last = {};
}

bool NavigationMesh::Ready() const { std::lock_guard lock(mutex_); return impl_->query != nullptr; }
BuildReport NavigationMesh::LastBuild() const { std::lock_guard lock(mutex_); return impl_->last; }
std::uint64_t NavigationMesh::Queries() const { std::lock_guard lock(mutex_); return impl_->queries; }

BuildReport NavigationMesh::BuildFromWorld(engine::World& world, const AgentSettings& settings)
{
    int entities = 0;
    Soup soup = CollectSoup(world, nullptr, entities);
    auto report = Build(soup.vertices, soup.triangles, settings);
    report.sourceEntities = entities;
    std::lock_guard lock(mutex_);
    if (report.ok) impl_->last.sourceEntities = entities;
    return report;
}

BuildReport NavigationMesh::Build(const std::vector<float>& vertices, const std::vector<int>& triangles, const AgentSettings& settings)
{
    auto report = BuildMesh(vertices, triangles, settings);
    std::lock_guard lock(mutex_);
    impl_->lastError = report.ok ? juce::String() : report.error;
    return report;
}

BuildReport NavigationMesh::BuildMesh(const std::vector<float>& vertices, const std::vector<int>& triangles, const AgentSettings& settings)
{
    const auto started = std::chrono::steady_clock::now();
    BuildReport report;
    report.sourceTriangles = static_cast<int>(triangles.size() / 3);
    const auto fail = [&](const juce::String& error) {
        report.ok = false; report.error = error;
        report.milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        return report;
    };
    if (triangles.empty() || vertices.size() < 9) return fail("The world has no static collision to walk on.");
    const int vertexCount = static_cast<int>(vertices.size() / 3), triangleCount = static_cast<int>(triangles.size() / 3);

    rcConfig config{};
    rcCalcBounds(vertices.data(), vertexCount, config.bmin, config.bmax);
    const float width = config.bmax[0] - config.bmin[0], depth = config.bmax[2] - config.bmin[2];
    config.cs = std::max({ settings.cellSize, 0.05f, width / static_cast<float>(kMaxGridCells), depth / static_cast<float>(kMaxGridCells) });
    config.ch = std::max(settings.cellHeight, 0.02f);
    config.walkableSlopeAngle = std::clamp(settings.maxSlopeDegrees, 0.0f, 89.0f);
    config.walkableHeight = static_cast<int>(std::ceil(settings.height / config.ch));
    config.walkableClimb = static_cast<int>(std::floor(settings.maxClimb / config.ch));
    config.walkableRadius = static_cast<int>(std::ceil(settings.radius / config.cs));
    config.maxEdgeLen = static_cast<int>(12.0f / config.cs);
    config.maxSimplificationError = 1.3f;
    config.minRegionArea = 8 * 8;
    config.mergeRegionArea = 20 * 20;
    config.maxVertsPerPoly = 6;
    config.detailSampleDist = config.cs * 6.0f;
    config.detailSampleMaxError = config.ch;
    rcCalcGridSize(config.bmin, config.bmax, config.cs, &config.width, &config.height);
    report.gridWidth = config.width; report.gridHeight = config.height; report.cellSize = config.cs;
    report.minimum = { config.bmin[0], config.bmin[1], config.bmin[2] };
    report.maximum = { config.bmax[0], config.bmax[1], config.bmax[2] };

    rcContext context(false);
    struct Owned {
        rcHeightfield* solid = rcAllocHeightfield();
        rcCompactHeightfield* compact = rcAllocCompactHeightfield();
        rcContourSet* contours = rcAllocContourSet();
        rcPolyMesh* polygons = rcAllocPolyMesh();
        rcPolyMeshDetail* detail = rcAllocPolyMeshDetail();
        ~Owned() { rcFreeHeightField(solid); rcFreeCompactHeightfield(compact); rcFreeContourSet(contours); rcFreePolyMesh(polygons); rcFreePolyMeshDetail(detail); }
    } owned;
    if (!rcCreateHeightfield(&context, *owned.solid, config.width, config.height, config.bmin, config.bmax, config.cs, config.ch))
        return fail("Could not allocate the navigation voxel grid.");
    std::vector<unsigned char> areas(static_cast<std::size_t>(triangleCount), 0);
    rcMarkWalkableTriangles(&context, config.walkableSlopeAngle, vertices.data(), vertexCount, triangles.data(), triangleCount, areas.data());
    if (!rcRasterizeTriangles(&context, vertices.data(), vertexCount, triangles.data(), areas.data(), triangleCount, *owned.solid, config.walkableClimb))
        return fail("Could not rasterize the world's collision.");
    rcFilterLowHangingWalkableObstacles(&context, config.walkableClimb, *owned.solid);
    rcFilterLedgeSpans(&context, config.walkableHeight, config.walkableClimb, *owned.solid);
    rcFilterWalkableLowHeightSpans(&context, config.walkableHeight, *owned.solid);
    if (!rcBuildCompactHeightfield(&context, config.walkableHeight, config.walkableClimb, *owned.solid, *owned.compact))
        return fail("Could not build the compact heightfield.");
    if (!rcErodeWalkableArea(&context, config.walkableRadius, *owned.compact)) return fail("Could not erode the walkable area.");
    if (!rcBuildDistanceField(&context, *owned.compact)) return fail("Could not build the distance field.");
    if (!rcBuildRegions(&context, *owned.compact, 0, config.minRegionArea, config.mergeRegionArea)) return fail("Could not build regions.");
    if (!rcBuildContours(&context, *owned.compact, config.maxSimplificationError, config.maxEdgeLen, *owned.contours))
        return fail("Could not trace contours.");
    if (!rcBuildPolyMesh(&context, *owned.contours, config.maxVertsPerPoly, *owned.polygons)) return fail("Could not build polygons.");
    if (!rcBuildPolyMeshDetail(&context, *owned.polygons, *owned.compact, config.detailSampleDist, config.detailSampleMaxError, *owned.detail))
        return fail("Could not build the detail mesh.");
    if (owned.polygons->npolys == 0) return fail("Nothing in the world is walkable for this agent.");
    if (owned.polygons->nverts >= 0xffff) return fail("The walkable area has too many vertices for one tile.");
    for (int i = 0; i < owned.polygons->npolys; ++i) {
        if (owned.polygons->areas[i] == RC_WALKABLE_AREA) owned.polygons->areas[i] = 0;
        owned.polygons->flags[i] = kWalkable;
    }

    dtNavMeshCreateParams params{};
    params.verts = owned.polygons->verts; params.vertCount = owned.polygons->nverts;
    params.polys = owned.polygons->polys; params.polyAreas = owned.polygons->areas; params.polyFlags = owned.polygons->flags;
    params.polyCount = owned.polygons->npolys; params.nvp = owned.polygons->nvp;
    params.detailMeshes = owned.detail->meshes; params.detailVerts = owned.detail->verts; params.detailVertsCount = owned.detail->nverts;
    params.detailTris = owned.detail->tris; params.detailTriCount = owned.detail->ntris;
    params.walkableHeight = settings.height; params.walkableRadius = settings.radius; params.walkableClimb = settings.maxClimb;
    rcVcopy(params.bmin, owned.polygons->bmin); rcVcopy(params.bmax, owned.polygons->bmax);
    params.cs = config.cs; params.ch = config.ch; params.buildBvTree = true;
    unsigned char* data = nullptr;
    int dataSize = 0;
    if (!dtCreateNavMeshData(&params, &data, &dataSize)) return fail("Could not create the navigation mesh data.");
    dtNavMesh* mesh = dtAllocNavMesh();
    if (mesh == nullptr || dtStatusFailed(mesh->init(data, dataSize, DT_TILE_FREE_DATA))) {
        dtFree(data); dtFreeNavMesh(mesh);
        return fail("Could not initialise the navigation mesh.");
    }
    dtNavMeshQuery* query = dtAllocNavMeshQuery();
    if (query == nullptr || dtStatusFailed(query->init(mesh, 4096))) {
        dtFreeNavMeshQuery(query); dtFreeNavMesh(mesh);
        return fail("Could not initialise navigation queries.");
    }
    report.ok = true;
    report.polygons = owned.polygons->npolys; report.vertices = owned.polygons->nverts;
    report.dataBytes = static_cast<std::size_t>(dataSize);
    report.milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    std::lock_guard lock(mutex_);
    impl_->Release();
    impl_->mesh = mesh; impl_->query = query;
    impl_->last = report;
    return report;
}

NavigationMesh::Path NavigationMesh::FindPath(engine::Vec3 start, engine::Vec3 end) const
{
    Path path;
    std::lock_guard lock(mutex_);
    ++impl_->queries;
    if (impl_->query == nullptr) return path;
    const float extents[3] = { 2.0f, 4.0f, 2.0f };
    const float from[3] = { start.x, start.y, start.z }, to[3] = { end.x, end.y, end.z };
    dtPolyRef startRef = 0, endRef = 0;
    float startPoint[3], endPoint[3];
    if (dtStatusFailed(impl_->query->findNearestPoly(from, extents, &impl_->filter, &startRef, startPoint)) || startRef == 0) return path;
    const float wide[3] = { 50.0f, 50.0f, 50.0f };
    if (dtStatusFailed(impl_->query->findNearestPoly(to, extents, &impl_->filter, &endRef, endPoint)) || endRef == 0) {
        if (dtStatusFailed(impl_->query->findNearestPoly(to, wide, &impl_->filter, &endRef, endPoint)) || endRef == 0) return path;
    }
    dtPolyRef polygons[kMaxPathPolygons];
    int polygonCount = 0;
    if (dtStatusFailed(impl_->query->findPath(startRef, endRef, startPoint, endPoint, &impl_->filter, polygons, &polygonCount, kMaxPathPolygons))
        || polygonCount == 0) return path;
    if (polygons[polygonCount - 1] != endRef) {   // cut off: stop at the reachable point nearest the end
        impl_->query->closestPointOnPoly(polygons[polygonCount - 1], to, endPoint, nullptr);
    } else {
        // The end was on the mesh within the search box: it is reached if the snapped point is the asked-for one (up to the
        // vertical snap onto the floor).
        path.complete = std::abs(endPoint[0] - to[0]) < 0.05f && std::abs(endPoint[2] - to[2]) < 0.05f;
    }
    float corners[kMaxPathPoints * 3];
    unsigned char flags[kMaxPathPoints];
    dtPolyRef refs[kMaxPathPoints];
    int cornerCount = 0;
    if (dtStatusFailed(impl_->query->findStraightPath(startPoint, endPoint, polygons, polygonCount, corners, flags, refs, &cornerCount, kMaxPathPoints)))
        return {};
    for (int i = 0; i < cornerCount; ++i) {
        path.points.push_back({ corners[i * 3], corners[i * 3 + 1], corners[i * 3 + 2] });
        if (i > 0) {
            const auto& a = path.points[static_cast<std::size_t>(i - 1)];
            const auto& b = path.points.back();
            path.length += std::sqrt((b.x - a.x) * (b.x - a.x) + (b.y - a.y) * (b.y - a.y) + (b.z - a.z) * (b.z - a.z));
        }
    }
    return path;
}

bool NavigationMesh::Nearest(engine::Vec3 point, float reach, engine::Vec3& result) const
{
    std::lock_guard lock(mutex_);
    ++impl_->queries;
    if (impl_->query == nullptr) return false;
    reach = std::clamp(reach, 0.1f, 1000.0f);
    const float extents[3] = { reach, 4.0f, reach }, at[3] = { point.x, point.y, point.z };
    dtPolyRef ref = 0;
    float nearest[3];
    if (dtStatusFailed(impl_->query->findNearestPoly(at, extents, &impl_->filter, &ref, nearest)) || ref == 0) return false;
    result = { nearest[0], nearest[1], nearest[2] };
    return true;
}


// --- Crowd steering -----------------------------------------------------------------------------------------------------------------

bool NavigationMesh::CrowdConfigure(int maxAgents, float maxAgentRadius)
{
    std::lock_guard lock(mutex_);
    if (impl_->mesh == nullptr) return false;
    dtFreeCrowd(impl_->crowd);
    impl_->crowd = nullptr;
    impl_->crowdTargets.clear();
    maxAgents = std::clamp(maxAgents, 1, 512);
    auto* crowd = dtAllocCrowd();
    if (crowd == nullptr || !crowd->init(maxAgents, std::clamp(maxAgentRadius, 0.1f, 4.0f), impl_->mesh)) { dtFreeCrowd(crowd); return false; }
    impl_->crowd = crowd;
    impl_->crowdTargets.assign(static_cast<std::size_t>(maxAgents) * 3, std::numeric_limits<float>::quiet_NaN());
    return true;
}

int NavigationMesh::CrowdAdd(engine::Vec3 position, float radius, float height, float maxSpeed, float maxAcceleration)
{
    std::lock_guard lock(mutex_);
    if (impl_->crowd == nullptr) return -1;
    dtCrowdAgentParams params{};
    params.radius = std::clamp(radius, 0.05f, 4.0f);
    params.height = std::clamp(height, 0.2f, 10.0f);
    params.maxSpeed = std::clamp(maxSpeed, 0.1f, 50.0f);
    params.maxAcceleration = std::clamp(maxAcceleration, 0.1f, 200.0f);
    params.collisionQueryRange = params.radius * 8.0f;
    params.pathOptimizationRange = params.radius * 30.0f;
    params.separationWeight = 2.0f;
    params.updateFlags = DT_CROWD_ANTICIPATE_TURNS | DT_CROWD_OPTIMIZE_VIS | DT_CROWD_OPTIMIZE_TOPO | DT_CROWD_OBSTACLE_AVOIDANCE | DT_CROWD_SEPARATION;
    params.obstacleAvoidanceType = 3;
    const float at[3] = { position.x, position.y, position.z };
    const int id = impl_->crowd->addAgent(at, &params);
    if (id >= 0) for (int axis = 0; axis < 3; ++axis) impl_->crowdTargets[static_cast<std::size_t>(id) * 3 + axis] = std::numeric_limits<float>::quiet_NaN();
    return id;
}

bool NavigationMesh::CrowdRemove(int agent)
{
    std::lock_guard lock(mutex_);
    if (impl_->crowd == nullptr || agent < 0 || agent >= impl_->crowd->getAgentCount() || !impl_->crowd->getAgent(agent)->active) return false;
    impl_->crowd->removeAgent(agent);
    return true;
}

bool NavigationMesh::CrowdTarget(int agent, engine::Vec3 target)
{
    std::lock_guard lock(mutex_);
    if (impl_->crowd == nullptr || impl_->query == nullptr || agent < 0 || agent >= impl_->crowd->getAgentCount() || !impl_->crowd->getAgent(agent)->active) return false;
    const float extents[3] = { 2.0f, 4.0f, 2.0f }, at[3] = { target.x, target.y, target.z };
    dtPolyRef ref = 0;
    float nearest[3];
    if (dtStatusFailed(impl_->query->findNearestPoly(at, extents, &impl_->filter, &ref, nearest)) || ref == 0) return false;
    if (!impl_->crowd->requestMoveTarget(agent, ref, nearest)) return false;
    for (int axis = 0; axis < 3; ++axis) impl_->crowdTargets[static_cast<std::size_t>(agent) * 3 + axis] = nearest[axis];
    return true;
}

bool NavigationMesh::CrowdStop(int agent)
{
    std::lock_guard lock(mutex_);
    if (impl_->crowd == nullptr || agent < 0 || agent >= impl_->crowd->getAgentCount() || !impl_->crowd->getAgent(agent)->active) return false;
    for (int axis = 0; axis < 3; ++axis) impl_->crowdTargets[static_cast<std::size_t>(agent) * 3 + axis] = std::numeric_limits<float>::quiet_NaN();
    return impl_->crowd->resetMoveTarget(agent);
}

int NavigationMesh::CrowdUpdate(float seconds)
{
    std::lock_guard lock(mutex_);
    if (impl_->crowd == nullptr) return 0;
    impl_->crowd->update(std::clamp(seconds, 0.0f, 0.5f), nullptr);
    int active = 0;
    for (int i = 0; i < impl_->crowd->getAgentCount(); ++i) active += impl_->crowd->getAgent(i)->active ? 1 : 0;
    return active;
}

NavigationMesh::CrowdAgentState NavigationMesh::CrowdAgentAt(int agent) const
{
    std::lock_guard lock(mutex_);
    CrowdAgentState state;
    if (impl_->crowd == nullptr || agent < 0 || agent >= impl_->crowd->getAgentCount()) return state;
    const auto* a = impl_->crowd->getAgent(agent);
    if (a == nullptr || !a->active) return state;
    state.valid = true;
    state.position = { a->npos[0], a->npos[1], a->npos[2] };
    state.velocity = { a->vel[0], a->vel[1], a->vel[2] };
    const float* target = &impl_->crowdTargets[static_cast<std::size_t>(agent) * 3];
    if (std::isnan(target[0])) state.arrived = true;
    else {
        const float dx = a->npos[0] - target[0], dz = a->npos[2] - target[2];
        state.arrived = dx * dx + dz * dz <= 0.5f * 0.5f && std::fabs(a->npos[1] - target[1]) < 2.0f;
    }
    return state;
}

int NavigationMesh::CrowdActive() const
{
    std::lock_guard lock(mutex_);
    if (impl_->crowd == nullptr) return 0;
    int n = 0;
    for (int i = 0; i < impl_->crowd->getAgentCount(); ++i) n += impl_->crowd->getAgent(i)->active ? 1 : 0;
    return n;
}

// --- Streamed tiles ---------------------------------------------------------------------------------------------------------------

namespace
{
// Builds one tile's data from the shared triangle soup. Empty `data` with `empty` set: nothing walkable there.
struct TileBuild { unsigned char* data = nullptr; int size = 0; bool empty = false; bool failed = false; juce::String error; int polygons = 0; };

TileBuild BuildTile(const Soup& soup, int tx, int ty, float tileSize, const AgentSettings& settings)
{
    TileBuild out;
    rcConfig config{};
    config.cs = std::max(settings.cellSize, 0.05f);
    config.cs = std::max(config.cs, tileSize / 400.0f);   // at most ~400 cells per tile side
    config.ch = std::max(settings.cellHeight, 0.02f);
    config.walkableSlopeAngle = std::clamp(settings.maxSlopeDegrees, 0.0f, 89.0f);
    config.walkableHeight = static_cast<int>(std::ceil(settings.height / config.ch));
    config.walkableClimb = static_cast<int>(std::floor(settings.maxClimb / config.ch));
    config.walkableRadius = static_cast<int>(std::ceil(settings.radius / config.cs));
    config.maxEdgeLen = static_cast<int>(12.0f / config.cs);
    config.maxSimplificationError = 1.3f;
    config.minRegionArea = 8 * 8;
    config.mergeRegionArea = 20 * 20;
    config.maxVertsPerPoly = 6;
    config.detailSampleDist = config.cs * 6.0f;
    config.detailSampleMaxError = config.ch;
    config.tileSize = static_cast<int>(std::ceil(tileSize / config.cs));
    config.borderSize = config.walkableRadius + 3;
    config.width = config.tileSize + config.borderSize * 2;
    config.height = config.width;
    float lowY = 1e30f, highY = -1e30f;
    for (std::size_t i = 1; i < soup.vertices.size(); i += 3) { lowY = std::min(lowY, soup.vertices[i]); highY = std::max(highY, soup.vertices[i]); }
    if (!(lowY < highY)) { lowY -= 1.0f; highY += 1.0f; }
    const float border = static_cast<float>(config.borderSize) * config.cs;
    config.bmin[0] = static_cast<float>(tx) * tileSize - border; config.bmax[0] = static_cast<float>(tx + 1) * tileSize + border;
    config.bmin[2] = static_cast<float>(ty) * tileSize - border; config.bmax[2] = static_cast<float>(ty + 1) * tileSize + border;
    config.bmin[1] = lowY - 1.0f; config.bmax[1] = highY + 1.0f;
    // Only the triangles that touch this tile's box.
    std::vector<int> mine;
    for (std::size_t t = 0; t + 2 < soup.triangles.size(); t += 3) {
        float lo[2] = { 1e30f, 1e30f }, hi[2] = { -1e30f, -1e30f };
        for (int k = 0; k < 3; ++k) {
            const float x = soup.vertices[static_cast<std::size_t>(soup.triangles[t + k]) * 3], z = soup.vertices[static_cast<std::size_t>(soup.triangles[t + k]) * 3 + 2];
            lo[0] = std::min(lo[0], x); hi[0] = std::max(hi[0], x); lo[1] = std::min(lo[1], z); hi[1] = std::max(hi[1], z);
        }
        if (hi[0] < config.bmin[0] || lo[0] > config.bmax[0] || hi[1] < config.bmin[2] || lo[1] > config.bmax[2]) continue;
        mine.insert(mine.end(), { soup.triangles[t], soup.triangles[t + 1], soup.triangles[t + 2] });
    }
    if (mine.empty()) { out.empty = true; return out; }
    const int vertexCount = static_cast<int>(soup.vertices.size() / 3), triangleCount = static_cast<int>(mine.size() / 3);
    const auto fail = [&](const char* why) { out.failed = true; out.error = why; return out; };
    rcContext context(false);
    struct Owned {
        rcHeightfield* solid = rcAllocHeightfield();
        rcCompactHeightfield* compact = rcAllocCompactHeightfield();
        rcContourSet* contours = rcAllocContourSet();
        rcPolyMesh* polygons = rcAllocPolyMesh();
        rcPolyMeshDetail* detail = rcAllocPolyMeshDetail();
        ~Owned() { rcFreeHeightField(solid); rcFreeCompactHeightfield(compact); rcFreeContourSet(contours); rcFreePolyMesh(polygons); rcFreePolyMeshDetail(detail); }
    } owned;
    if (!rcCreateHeightfield(&context, *owned.solid, config.width, config.height, config.bmin, config.bmax, config.cs, config.ch)) return fail("heightfield");
    std::vector<unsigned char> areas(static_cast<std::size_t>(triangleCount), 0);
    rcMarkWalkableTriangles(&context, config.walkableSlopeAngle, soup.vertices.data(), vertexCount, mine.data(), triangleCount, areas.data());
    if (!rcRasterizeTriangles(&context, soup.vertices.data(), vertexCount, mine.data(), areas.data(), triangleCount, *owned.solid, config.walkableClimb)) return fail("rasterize");
    rcFilterLowHangingWalkableObstacles(&context, config.walkableClimb, *owned.solid);
    rcFilterLedgeSpans(&context, config.walkableHeight, config.walkableClimb, *owned.solid);
    rcFilterWalkableLowHeightSpans(&context, config.walkableHeight, *owned.solid);
    if (!rcBuildCompactHeightfield(&context, config.walkableHeight, config.walkableClimb, *owned.solid, *owned.compact)) return fail("compact");
    if (!rcErodeWalkableArea(&context, config.walkableRadius, *owned.compact)) return fail("erode");
    if (!rcBuildDistanceField(&context, *owned.compact)) return fail("distance field");
    if (!rcBuildRegions(&context, *owned.compact, config.borderSize, config.minRegionArea, config.mergeRegionArea)) return fail("regions");
    if (!rcBuildContours(&context, *owned.compact, config.maxSimplificationError, config.maxEdgeLen, *owned.contours)) return fail("contours");
    if (owned.contours->nconts == 0) { out.empty = true; return out; }
    if (!rcBuildPolyMesh(&context, *owned.contours, config.maxVertsPerPoly, *owned.polygons)) return fail("polygons");
    if (!rcBuildPolyMeshDetail(&context, *owned.polygons, *owned.compact, config.detailSampleDist, config.detailSampleMaxError, *owned.detail)) return fail("detail");
    if (owned.polygons->npolys == 0) { out.empty = true; return out; }
    if (owned.polygons->nverts >= 0xffff) return fail("too many vertices");
    for (int i = 0; i < owned.polygons->npolys; ++i) {
        if (owned.polygons->areas[i] == RC_WALKABLE_AREA) owned.polygons->areas[i] = 0;
        owned.polygons->flags[i] = kWalkable;
    }
    dtNavMeshCreateParams params{};
    params.verts = owned.polygons->verts; params.vertCount = owned.polygons->nverts;
    params.polys = owned.polygons->polys; params.polyAreas = owned.polygons->areas; params.polyFlags = owned.polygons->flags;
    params.polyCount = owned.polygons->npolys; params.nvp = owned.polygons->nvp;
    params.detailMeshes = owned.detail->meshes; params.detailVerts = owned.detail->verts; params.detailVertsCount = owned.detail->nverts;
    params.detailTris = owned.detail->tris; params.detailTriCount = owned.detail->ntris;
    params.walkableHeight = settings.height; params.walkableRadius = settings.radius; params.walkableClimb = settings.maxClimb;
    params.tileX = tx; params.tileY = ty; params.tileLayer = 0;
    rcVcopy(params.bmin, owned.polygons->bmin); rcVcopy(params.bmax, owned.polygons->bmax);
    params.cs = config.cs; params.ch = config.ch; params.buildBvTree = true;
    if (!dtCreateNavMeshData(&params, &out.data, &out.size)) return fail("tile data");
    out.polygons = owned.polygons->npolys;
    return out;
}
}

bool NavigationMesh::ConfigureStreaming(float tileSize, int maxTiles)
{
    if (!(tileSize >= 8.0f && tileSize <= 128.0f) || maxTiles < 1 || maxTiles > 256) return false;
    std::lock_guard lock(mutex_);
    if (impl_->tiled && (impl_->tileSize != tileSize || impl_->maxTiles != maxTiles)) impl_->Release();
    impl_->tileSize = tileSize; impl_->maxTiles = maxTiles;
    return true;
}

bool NavigationMesh::Streamed() const { std::lock_guard lock(mutex_); return impl_->tiled; }

int NavigationMesh::ResidentTiles() const
{
    std::lock_guard lock(mutex_);
    int count = 0;
    for (const auto& [key, tile] : impl_->tiles) if (tile.ref != 0) ++count;
    return count;
}

int NavigationMesh::Invalidate(engine::Vec3 centre, float radius)
{
    std::lock_guard lock(mutex_);
    if (!impl_->tiled) return 0;
    int removed = 0;
    for (auto it = impl_->tiles.begin(); it != impl_->tiles.end();) {
        const float x0 = static_cast<float>(it->first.first) * impl_->tileSize, z0 = static_cast<float>(it->first.second) * impl_->tileSize;
        const float dx = std::max({ x0 - centre.x, 0.0f, centre.x - (x0 + impl_->tileSize) });
        const float dz = std::max({ z0 - centre.z, 0.0f, centre.z - (z0 + impl_->tileSize) });
        if (dx * dx + dz * dz <= radius * radius) {
            if (it->second.ref != 0) { impl_->mesh->removeTile(it->second.ref, nullptr, nullptr); ++removed; }
            it = impl_->tiles.erase(it);
        } else ++it;
    }
    return removed;
}

NavigationMesh::StreamReport NavigationMesh::StreamAround(engine::World& world, engine::Vec3 centre, float radius, const AgentSettings& settings, int maxNewTiles)
{
    const auto started = std::chrono::steady_clock::now();
    StreamReport report;
    float tileSize;
    int maxTiles;
    {
        std::lock_guard lock(mutex_);
        tileSize = impl_->tileSize; maxTiles = impl_->maxTiles;
    }
    radius = std::clamp(radius, 1.0f, 2000.0f);
    // Tiles whose square comes within `radius` of the centre, nearest first, never more than the resident cap.
    struct Want { int x, y; float distance; };
    std::vector<Want> wanted;
    const int x0 = static_cast<int>(std::floor((centre.x - radius) / tileSize)), x1 = static_cast<int>(std::floor((centre.x + radius) / tileSize));
    const int y0 = static_cast<int>(std::floor((centre.z - radius) / tileSize)), y1 = static_cast<int>(std::floor((centre.z + radius) / tileSize));
    for (int y = y0; y <= y1; ++y)
        for (int x = x0; x <= x1; ++x) {
            const float tx0 = static_cast<float>(x) * tileSize, tz0 = static_cast<float>(y) * tileSize;
            const float dx = std::max({ tx0 - centre.x, 0.0f, centre.x - (tx0 + tileSize) });
            const float dz = std::max({ tz0 - centre.z, 0.0f, centre.z - (tz0 + tileSize) });
            const float d = std::sqrt(dx * dx + dz * dz);
            if (d <= radius) wanted.push_back({ x, y, d });
        }
    std::sort(wanted.begin(), wanted.end(), [](const Want& a, const Want& b) { return a.distance < b.distance; });
    if (static_cast<int>(wanted.size()) > maxTiles) wanted.resize(static_cast<std::size_t>(maxTiles));
    std::vector<Want> missing;
    {
        std::lock_guard lock(mutex_);
        if (!impl_->tiled) {
            impl_->Release();
            dtNavMeshParams params{};
            params.orig[0] = params.orig[1] = params.orig[2] = 0.0f;
            params.tileWidth = tileSize; params.tileHeight = tileSize;
            params.maxTiles = maxTiles; params.maxPolys = 16384;
            impl_->mesh = dtAllocNavMesh();
            if (impl_->mesh == nullptr || dtStatusFailed(impl_->mesh->init(&params))) { impl_->Release(); report.error = "Could not create the tiled navigation mesh."; return report; }
            impl_->query = dtAllocNavMeshQuery();
            if (impl_->query == nullptr || dtStatusFailed(impl_->query->init(impl_->mesh, 4096))) { impl_->Release(); report.error = "Could not initialise navigation queries."; return report; }
            impl_->tiled = true;
        }
        for (const auto& want : wanted) {
            auto found = impl_->tiles.find({ want.x, want.y });
            if (found != impl_->tiles.end()) found->second.used = ++impl_->clock;
            else missing.push_back(want);
        }
    }
    if (static_cast<int>(missing.size()) > std::max(maxNewTiles, 0)) missing.resize(static_cast<std::size_t>(std::max(maxNewTiles, 0)));
    if (!missing.empty()) {
        float region[6] = { 1e30f, 0.0f, 1e30f, -1e30f, 0.0f, -1e30f };
        const float margin = static_cast<float>(settings.radius) + 2.0f;
        for (const auto& want : missing) {
            region[0] = std::min(region[0], static_cast<float>(want.x) * tileSize - margin); region[3] = std::max(region[3], static_cast<float>(want.x + 1) * tileSize + margin);
            region[2] = std::min(region[2], static_cast<float>(want.y) * tileSize - margin); region[5] = std::max(region[5], static_cast<float>(want.y + 1) * tileSize + margin);
        }
        int entities = 0;
        const Soup soup = CollectSoup(world, region, entities);
        for (const auto& want : missing) {
            auto built = BuildTile(soup, want.x, want.y, tileSize, settings);
            std::lock_guard lock(mutex_);
            if (built.failed) { ++report.failed; report.error = built.error; dtFree(built.data); continue; }
            Impl::TileState state; state.used = ++impl_->clock;
            if (built.empty || built.data == nullptr) { ++report.empty; }
            else {
                // Make room first: the least recently used resident tile goes (never one just wanted this call).
                int resident = 0;
                for (const auto& [key, tile] : impl_->tiles) if (tile.ref != 0) ++resident;
                while (resident >= impl_->maxTiles) {
                    auto oldest = impl_->tiles.end();
                    for (auto it = impl_->tiles.begin(); it != impl_->tiles.end(); ++it)
                        if (it->second.ref != 0 && (oldest == impl_->tiles.end() || it->second.used < oldest->second.used)) oldest = it;
                    if (oldest == impl_->tiles.end()) break;
                    impl_->mesh->removeTile(oldest->second.ref, nullptr, nullptr);
                    impl_->tiles.erase(oldest);
                    ++report.removed; --resident;
                }
                dtTileRef ref = 0;
                if (dtStatusFailed(impl_->mesh->addTile(built.data, built.size, DT_TILE_FREE_DATA, 0, &ref))) { dtFree(built.data); ++report.failed; report.error = "addTile"; continue; }
                state.ref = ref; ++report.built;
            }
            impl_->tiles[{ want.x, want.y }] = state;
        }
    }
    std::lock_guard lock(mutex_);
    // Forget the oldest "nothing walkable" markers so the map stays bounded.
    const std::size_t markerLimit = static_cast<std::size_t>(impl_->maxTiles) * 16;
    while (impl_->tiles.size() > markerLimit) {
        auto oldest = impl_->tiles.end();
        for (auto it = impl_->tiles.begin(); it != impl_->tiles.end(); ++it)
            if (it->second.ref == 0 && (oldest == impl_->tiles.end() || it->second.used < oldest->second.used)) oldest = it;
        if (oldest == impl_->tiles.end()) break;
        impl_->tiles.erase(oldest);
    }
    for (const auto& [key, tile] : impl_->tiles) if (tile.ref != 0) ++report.resident;
    report.ok = report.failed == 0;
    report.milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    impl_->last.ok = true;
    impl_->last.polygons = 0;
    return report;
}

juce::var NavigationMesh::Describe() const
{
    std::lock_guard lock(mutex_);
    const auto& last = impl_->last;
    auto* result = new juce::DynamicObject();
    result->setProperty("ready", impl_->query != nullptr);
    result->setProperty("streamed", impl_->tiled);
    if (impl_->tiled) {
        int resident = 0;
        for (const auto& [key, tile] : impl_->tiles) if (tile.ref != 0) ++resident;
        result->setProperty("residentTiles", resident);
        result->setProperty("tileSize", impl_->tileSize);
        result->setProperty("maxTiles", impl_->maxTiles);
    }
    result->setProperty("polygons", last.polygons);
    result->setProperty("vertices", last.vertices);
    result->setProperty("sourceEntities", last.sourceEntities);
    result->setProperty("sourceTriangles", last.sourceTriangles);
    result->setProperty("grid", juce::String(last.gridWidth) + "x" + juce::String(last.gridHeight));
    result->setProperty("cellSize", last.cellSize);
    result->setProperty("buildMs", last.milliseconds);
    result->setProperty("dataBytes", static_cast<juce::int64>(last.dataBytes));
    result->setProperty("queries", static_cast<juce::int64>(impl_->queries));
    if (impl_->lastError.isNotEmpty()) result->setProperty("error", impl_->lastError);
    return juce::var(result);
}
} // namespace ce::navigation
