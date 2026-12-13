#include "Navigation/NavigationMesh.h"

#include <algorithm>
#include <chrono>
#include <cmath>

#include <Jolt/Jolt.h>
#include <Jolt/Math/Quat.h>
#include <Jolt/Math/Vec3.h>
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
}

struct NavigationMesh::Impl {
    dtNavMesh* mesh = nullptr;
    dtNavMeshQuery* query = nullptr;
    dtQueryFilter filter;
    BuildReport last;
    juce::String lastError;
    std::uint64_t queries = 0;
    Impl() { filter.setIncludeFlags(kWalkable); filter.setExcludeFlags(0); }
    ~Impl() { Release(); }
    void Release()
    {
        dtFreeNavMeshQuery(query); query = nullptr;
        dtFreeNavMesh(mesh); mesh = nullptr;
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
    Soup soup;
    int entities = 0;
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
            if (const auto* generated = registry.try_get<scene::GeneratedCollider>(entity)) {
                if (generated->data == nullptr || generated->kind != scene::GeneratedCollisionKind::staticTriangles) continue;
                const int base = soup.Count();
                for (const auto& vertex : generated->data->vertices)
                    soup.Add(centre + rotation * JPH::Vec3(vertex.position[0], vertex.position[1], vertex.position[2]));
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

juce::var NavigationMesh::Describe() const
{
    std::lock_guard lock(mutex_);
    const auto& last = impl_->last;
    auto* result = new juce::DynamicObject();
    result->setProperty("ready", impl_->query != nullptr);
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
