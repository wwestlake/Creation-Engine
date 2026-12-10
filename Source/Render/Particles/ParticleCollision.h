#pragma once

#include <memory>
#include <unordered_map>
#include <vector>

#include <JuceHeader.h>

#include "Render/FrameSnapshot.h"

namespace ce {

// Particle collision against the scene's collision geometry: the same shapes the physics world collides with. Authored
// colliders (box, sphere, capsule) are placed by their entity's position and rotation, as physics places them; generated
// static triangle colliders (terrain, generated meshes) by their entity's full transform, through a grid over each mesh
// so a particle tests only the triangles beside it. Render-thread only. Prepare() takes a snapshot's colliders; Resolve()
// moves one world-space particle back out of anything it entered during its step and reflects its velocity.
class ParticleCollision final {
public:
    using Vec = juce::Vector3D<float>;

    void Prepare(const std::vector<render::ParticleColliderSnapshot>& colliders);
    bool Resolve(Vec previous, Vec& position, Vec& velocity, float bounce) const;
    bool Empty() const { return shapes_.empty(); }
    int ShapeCount() const { return static_cast<int>(shapes_.size()); }

private:
    struct Grid {
        std::shared_ptr<const scene::GeometryData> data;   // keeps the mesh the cells index alive
        Vec minimum, maximum;
        int columns = 1, rows = 1;
        std::vector<std::vector<std::uint32_t>> cells;      // triangle numbers by local XZ cell
        bool used = false;
    };
    struct Shape {
        render::ParticleColliderSnapshot::Kind kind{};
        Vec centre, axes[3];          // analytic shapes: rotation only, as physics
        Vec half;
        float radius = 0.0f, halfHeight = 0.0f;
        juce::Matrix3D<float> world, inverse;   // triangles: the full transform
        const Grid* grid = nullptr;
        Vec minimum, maximum;         // world bounds
    };

    bool ResolveTriangles(const Shape& shape, Vec previous, Vec& position, Vec& velocity, float bounce) const;

    std::vector<Shape> shapes_;
    std::unordered_map<const scene::GeometryData*, Grid> grids_;
};

} // namespace ce
