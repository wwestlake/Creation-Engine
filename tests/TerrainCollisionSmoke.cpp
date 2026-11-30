#include "Physics/PhysicsComponents.h"
#include "Physics/PhysicsWorld.h"
#include "Scene/GeneratedGeometry.h"

#include "engine/core_components.h"
#include "engine/job_scheduler.h"
#include "engine/scalar_field_mesher.h"
#include "engine/world.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

// Generated terrain collision end to end: a scalar field is meshed and its Jolt triangle mesh is cooked on a worker thread while
// the simulation keeps stepping, the result is installed on the simulation thread, and a character walks over the hills.

namespace
{
void Fail(const char* message)
{
    std::fprintf(stderr, "TerrainCollisionSmoke failure: %s\n", message);
    std::exit(1);
}

float Height(double x, double z) { return static_cast<float>(6.0 + 2.0 * std::sin(x * 0.2) + 1.5 * std::cos(z * 0.17)); }

struct Build
{
    ce::scene::Geometry geometry;
    ce::physics::PhysicsWorld::CookedCollisionPtr cooked;
    std::size_t triangles = 0;
};
} // namespace

int main()
{
    constexpr int cellsX = 48, cellsY = 24, cellsZ = 48;
    std::vector<float> field;
    {
        const int sx = ce::engine::FieldSamplesPerAxis(cellsX), sy = ce::engine::FieldSamplesPerAxis(cellsY), sz = ce::engine::FieldSamplesPerAxis(cellsZ);
        field.resize(static_cast<std::size_t>(sx) * sy * sz);
        for (int z = 0; z < sz; ++z) for (int y = 0; y < sy; ++y) for (int x = 0; x < sx; ++x)
            field[(static_cast<std::size_t>(z) * sy + y) * sx + x] = static_cast<float>(y - 2) - Height(x - 2, z - 2); // solid below the surface
    }

    ce::engine::World world;
    ce::physics::PhysicsWorld physics;
    physics.AttachToWorld(world);
    const auto terrain = world.Registry().create();
    world.Registry().emplace<ce::engine::Transform>(terrain).position = {0.0f, 0.0f, 0.0f};

    ce::engine::JobScheduler jobs(2);
    bool installed = false;
    jobs.Submit<Build>(0, [&](const ce::engine::JobCancellation&) {
        ce::engine::FieldChunk chunk;
        chunk.cells = {cellsX, cellsY, cellsZ};
        chunk.spacing = 1.0f;
        chunk.values = field;
        ce::engine::FieldMesh mesh;
        std::string error;
        if (!ce::engine::MeshScalarField(chunk, mesh, error)) throw std::runtime_error(error);
        ce::scene::GeometryData data;
        data.vertices.resize(mesh.VertexCount());
        for (std::size_t i = 0; i < data.vertices.size(); ++i)
            for (int axis = 0; axis < 3; ++axis) { data.vertices[i].position[axis] = mesh.positions[i * 3 + axis]; data.vertices[i].normal[axis] = mesh.normals[i * 3 + axis]; }
        data.indices = std::move(mesh.indices);
        Build build;
        build.triangles = data.indices.size() / 3;
        build.geometry = std::make_shared<const ce::scene::GeometryData>(std::move(data));
        build.cooked = ce::physics::PhysicsWorld::CookGeneratedCollision({build.geometry, ce::scene::GeneratedCollisionKind::staticTriangles});
        return build;
    }, [&](Build&& build) {
        if (!build.cooked || build.triangles < 1000) Fail("the terrain chunk did not cook");
        const ce::scene::GeneratedCollider collider{build.geometry, ce::scene::GeneratedCollisionKind::staticTriangles};
        if (!physics.ReplaceGeneratedCollision(world, static_cast<std::int64_t>(entt::to_integral(terrain)), &collider, build.cooked))
            Fail("installing the cooked terrain failed");
        installed = true;
        std::printf("Terrain cooked on a worker: %zu triangles.\n", build.triangles);
    }, [](const std::string& message) { std::fprintf(stderr, "build failed: %s\n", message.c_str()); Fail("the terrain job failed"); });

    // The simulation keeps stepping while the worker meshes and cooks; the result arrives on this thread.
    int stepsWhileCooking = 0;
    for (int i = 0; i < 6000 && !installed; ++i) {
        physics.Advance(world, 1.0f / 60.0f);
        jobs.PumpCompletions();
        if (!installed) ++stepsWhileCooking;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (!installed) Fail("the terrain was never delivered");

    const auto character = world.Registry().create();
    world.Registry().emplace<ce::engine::Transform>(character).position = {4.0f, 14.0f, 6.0f};
    constexpr float radius = 0.3f, halfHeight = 0.9f;
    if (!physics.CreateCharacter(world, static_cast<std::int64_t>(entt::to_integral(character)), radius, halfHeight)) Fail("CreateCharacter failed");

    int grounded = 0, checked = 0;
    float worst = 0.0f;
    for (int i = 0; i < 480; ++i) {
        physics.Advance(world, 1.0f / 60.0f);
        physics.UpdateCharacter(world, static_cast<std::int64_t>(entt::to_integral(character)), 2.0f, 0.0f, 0.0f, 1.0f / 60.0f); // walk along +x
        if (i < 120) continue; // let it land
        const auto& p = world.Registry().get<ce::engine::Transform>(character).position;
        const auto state = physics.GetCharacterMotionState(static_cast<std::int64_t>(entt::to_integral(character)));
        ++checked;
        if (state.grounded) ++grounded;
        worst = std::fmax(worst, std::fabs(p.y - Height(p.x, p.z))); // a character's transform is at its feet
    }
    const auto& end = world.Registry().get<ce::engine::Transform>(character).position;
    if (end.x < 12.0f) Fail("the character did not walk across the terrain");
    if (grounded < checked * 9 / 10) Fail("the character was not grounded on the terrain");
    if (worst > 0.25f) { std::fprintf(stderr, "worst height error %.2f\n", worst); Fail("the character did not follow the terrain surface"); }
    std::printf("Terrain collision passed: character walked to x=%.1f, grounded %d/%d, worst surface error %.2f m, %d steps ran while cooking.\n",
                end.x, grounded, checked, worst, stepsWhileCooking);
    return 0;
}
