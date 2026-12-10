#include "Render/Particles/ParticleCollision.h"

#include <algorithm>
#include <cmath>

namespace ce {

namespace {
using Vec = juce::Vector3D<float>;
using Kind = render::ParticleColliderSnapshot::Kind;
constexpr float kSkin = 0.005f;   // how far outside a surface a particle is put back

Vec Point(const juce::Matrix3D<float>& m, Vec p)
{
    return { m.mat[0] * p.x + m.mat[4] * p.y + m.mat[8] * p.z + m.mat[12],
             m.mat[1] * p.x + m.mat[5] * p.y + m.mat[9] * p.z + m.mat[13],
             m.mat[2] * p.x + m.mat[6] * p.y + m.mat[10] * p.z + m.mat[14] };
}

Vec Unit(Vec v, Vec fallback = { 0.0f, 1.0f, 0.0f })
{
    const float length = v.length();
    return length > 1e-6f ? v / length : fallback;
}

// Inverse of an affine column-major matrix (3x3 part inverted, translation undone). Identity when singular.
juce::Matrix3D<float> AffineInverse(const juce::Matrix3D<float>& m)
{
    const float a = m.mat[0], b = m.mat[4], c = m.mat[8];
    const float d = m.mat[1], e = m.mat[5], f = m.mat[9];
    const float g = m.mat[2], h = m.mat[6], i = m.mat[10];
    const float A = e * i - f * h, B = -(d * i - f * g), C = d * h - e * g;
    const float det = a * A + b * B + c * C;
    juce::Matrix3D<float> r;
    if (std::abs(det) < 1e-12f) return r;
    const float s = 1.0f / det;
    const float inv[9] = { A * s, -(b * i - c * h) * s, (b * f - c * e) * s,
                           B * s, (a * i - c * g) * s, -(a * f - c * d) * s,
                           C * s, -(a * h - b * g) * s, (a * e - b * d) * s };
    // inv is row-major [row][col]; store column-major.
    for (int row = 0; row < 3; ++row)
        for (int col = 0; col < 3; ++col) r.mat[col * 4 + row] = inv[row * 3 + col];
    const Vec t{ m.mat[12], m.mat[13], m.mat[14] };
    for (int row = 0; row < 3; ++row)
        r.mat[12 + row] = -(inv[row * 3 + 0] * t.x + inv[row * 3 + 1] * t.y + inv[row * 3 + 2] * t.z);
    r.mat[3] = r.mat[7] = r.mat[11] = 0.0f;
    r.mat[15] = 1.0f;
    return r;
}

void Reflect(Vec& velocity, Vec normal, float bounce)
{
    const float along = velocity * normal;
    if (along >= 0.0f) return;
    const Vec tangent = velocity - normal * along;
    velocity = tangent * 0.8f - normal * (along * std::clamp(bounce, 0.0f, 1.0f));
}

bool Outside(Vec p, Vec q, Vec minimum, Vec maximum)
{
    return std::max(p.x, q.x) < minimum.x || std::min(p.x, q.x) > maximum.x || std::max(p.y, q.y) < minimum.y
        || std::min(p.y, q.y) > maximum.y || std::max(p.z, q.z) < minimum.z || std::min(p.z, q.z) > maximum.z;
}
} // namespace

void ParticleCollision::Prepare(const std::vector<render::ParticleColliderSnapshot>& colliders)
{
    shapes_.clear();
    for (auto& [key, grid] : grids_) grid.used = false;
    shapes_.reserve(colliders.size());
    for (const auto& source : colliders) {
        Shape shape;
        shape.kind = source.kind;
        shape.world = source.world;
        const Vec origin{ source.world.mat[12], source.world.mat[13], source.world.mat[14] };
        if (source.kind == Kind::triangles) {
            if (!source.geometry || source.geometry->indices.size() < 3) continue;
            auto& grid = grids_[source.geometry.get()];
            if (!grid.data) {
                // A mesh is immutable once made, so its grid is built once and kept while the mesh stays in the scene.
                const auto& data = *source.geometry;
                grid.data = source.geometry;
                grid.minimum = { data.minimum.x, data.minimum.y, data.minimum.z };
                grid.maximum = { data.maximum.x, data.maximum.y, data.maximum.z };
                const auto triangles = data.indices.size() / 3;
                const int side = std::clamp(static_cast<int>(std::sqrt(static_cast<double>(triangles) / 8.0)), 1, 64);
                grid.columns = grid.rows = side;
                grid.cells.assign(static_cast<std::size_t>(side * side), {});
                const float sizeX = std::max(1e-4f, grid.maximum.x - grid.minimum.x), sizeZ = std::max(1e-4f, grid.maximum.z - grid.minimum.z);
                const auto cellOf = [&](float v, float low, float size) { return std::clamp(static_cast<int>((v - low) / size * side), 0, side - 1); };
                for (std::size_t t = 0; t < triangles; ++t) {
                    float lowX = 1e30f, highX = -1e30f, lowZ = 1e30f, highZ = -1e30f;
                    bool valid = true;
                    for (int k = 0; k < 3; ++k) {
                        const auto index = data.indices[t * 3 + k];
                        if (index >= data.vertices.size()) { valid = false; break; }
                        const auto& v = data.vertices[index].position;
                        lowX = std::min(lowX, v[0]); highX = std::max(highX, v[0]);
                        lowZ = std::min(lowZ, v[2]); highZ = std::max(highZ, v[2]);
                    }
                    if (!valid) continue;
                    for (int z = cellOf(lowZ, grid.minimum.z, sizeZ); z <= cellOf(highZ, grid.minimum.z, sizeZ); ++z)
                        for (int x = cellOf(lowX, grid.minimum.x, sizeX); x <= cellOf(highX, grid.minimum.x, sizeX); ++x)
                            grid.cells[static_cast<std::size_t>(z * side + x)].push_back(static_cast<std::uint32_t>(t));
                }
            }
            grid.used = true;
            shape.grid = &grid;
            shape.inverse = AffineInverse(source.world);
            shape.minimum = Vec{ 1e30f, 1e30f, 1e30f };
            shape.maximum = Vec{ -1e30f, -1e30f, -1e30f };
            for (int corner = 0; corner < 8; ++corner) {
                const Vec local{ corner & 1 ? grid.maximum.x : grid.minimum.x, corner & 2 ? grid.maximum.y : grid.minimum.y,
                                 corner & 4 ? grid.maximum.z : grid.minimum.z };
                const Vec w = Point(source.world, local);
                shape.minimum = { std::min(shape.minimum.x, w.x), std::min(shape.minimum.y, w.y), std::min(shape.minimum.z, w.z) };
                shape.maximum = { std::max(shape.maximum.x, w.x), std::max(shape.maximum.y, w.y), std::max(shape.maximum.z, w.z) };
            }
        } else {
            shape.centre = origin;
            shape.axes[0] = Unit({ source.world.mat[0], source.world.mat[1], source.world.mat[2] }, { 1.0f, 0.0f, 0.0f });
            shape.axes[1] = Unit({ source.world.mat[4], source.world.mat[5], source.world.mat[6] }, { 0.0f, 1.0f, 0.0f });
            shape.axes[2] = Unit({ source.world.mat[8], source.world.mat[9], source.world.mat[10] }, { 0.0f, 0.0f, 1.0f });
            shape.half = { std::max(0.0f, source.halfExtents[0]), std::max(0.0f, source.halfExtents[1]), std::max(0.0f, source.halfExtents[2]) };
            shape.radius = std::max(0.0f, source.radius);
            shape.halfHeight = std::max(0.0f, source.halfHeight);
            Vec reach;
            if (source.kind == Kind::box) {
                for (int axis = 0; axis < 3; ++axis) {
                    const float h = axis == 0 ? shape.half.x : axis == 1 ? shape.half.y : shape.half.z;
                    reach += Vec{ std::abs(shape.axes[axis].x), std::abs(shape.axes[axis].y), std::abs(shape.axes[axis].z) } * h;
                }
            } else if (source.kind == Kind::sphere) {
                reach = { shape.radius, shape.radius, shape.radius };
            } else {
                const Vec a = shape.axes[1] * shape.halfHeight;
                reach = Vec{ std::abs(a.x), std::abs(a.y), std::abs(a.z) } + Vec{ shape.radius, shape.radius, shape.radius };
            }
            shape.minimum = shape.centre - reach;
            shape.maximum = shape.centre + reach;
        }
        shapes_.push_back(shape);
    }
    for (auto it = grids_.begin(); it != grids_.end();) it = it->second.used ? std::next(it) : grids_.erase(it);
}

bool ParticleCollision::Resolve(Vec previous, Vec& position, Vec& velocity, float bounce) const
{
    bool hit = false;
    for (const auto& shape : shapes_) {
        if (Outside(previous, position, shape.minimum, shape.maximum)) continue;
        switch (shape.kind) {
        case Kind::box: {
            const Vec offset = position - shape.centre;
            const float local[3] = { offset * shape.axes[0], offset * shape.axes[1], offset * shape.axes[2] };
            const float half[3] = { shape.half.x, shape.half.y, shape.half.z };
            int axis = -1;
            float least = 1e30f;
            for (int k = 0; k < 3; ++k) {
                const float depth = half[k] - std::abs(local[k]);
                if (depth <= 0.0f) { axis = -1; break; }
                if (depth < least) { least = depth; axis = k; }
            }
            if (axis < 0) break;
            // Out through the face the particle came in by when its previous position says which; else the nearest face.
            const Vec before = previous - shape.centre;
            for (int k = 0; k < 3; ++k)
                if (std::abs(before * shape.axes[k]) >= half[k]) { axis = k; least = half[k] - std::abs(local[k]); break; }
            const Vec normal = shape.axes[axis] * (local[axis] >= 0.0f ? 1.0f : -1.0f);
            position += normal * (least + kSkin);
            Reflect(velocity, normal, bounce);
            hit = true;
            break;
        }
        case Kind::sphere:
        case Kind::capsule: {
            Vec nearest = shape.centre;
            if (shape.kind == Kind::capsule) {
                const float along = std::clamp((position - shape.centre) * shape.axes[1], -shape.halfHeight, shape.halfHeight);
                nearest = shape.centre + shape.axes[1] * along;
            }
            const Vec away = position - nearest;
            if (away.length() >= shape.radius) break;
            const Vec normal = Unit(away, Unit(previous - nearest));
            position = nearest + normal * (shape.radius + kSkin);
            Reflect(velocity, normal, bounce);
            hit = true;
            break;
        }
        case Kind::triangles:
            hit = ResolveTriangles(shape, previous, position, velocity, bounce) || hit;
            break;
        }
    }
    return hit;
}

bool ParticleCollision::ResolveTriangles(const Shape& shape, Vec previous, Vec& position, Vec& velocity, float bounce) const
{
    const auto& grid = *shape.grid;
    const auto& data = *grid.data;
    const Vec a = Point(shape.inverse, previous), b = Point(shape.inverse, position);
    const Vec direction = b - a;
    if (direction.lengthSquared() < 1e-12f) return false;
    const int side = grid.columns;
    const float sizeX = std::max(1e-4f, grid.maximum.x - grid.minimum.x), sizeZ = std::max(1e-4f, grid.maximum.z - grid.minimum.z);
    const auto cellOf = [&](float v, float low, float size) { return std::clamp(static_cast<int>((v - low) / size * side), 0, side - 1); };
    float nearestT = 2.0f;
    Vec nearestNormal;
    for (int z = cellOf(std::min(a.z, b.z), grid.minimum.z, sizeZ); z <= cellOf(std::max(a.z, b.z), grid.minimum.z, sizeZ); ++z)
        for (int x = cellOf(std::min(a.x, b.x), grid.minimum.x, sizeX); x <= cellOf(std::max(a.x, b.x), grid.minimum.x, sizeX); ++x)
            for (const auto t : grid.cells[static_cast<std::size_t>(z * side + x)]) {
                const auto& p0 = data.vertices[data.indices[t * 3]].position;
                const auto& p1 = data.vertices[data.indices[t * 3 + 1]].position;
                const auto& p2 = data.vertices[data.indices[t * 3 + 2]].position;
                const Vec v0{ p0[0], p0[1], p0[2] }, e1 = Vec{ p1[0], p1[1], p1[2] } - v0, e2 = Vec{ p2[0], p2[1], p2[2] } - v0;
                // Moller-Trumbore, for the segment from the previous position to this one.
                const Vec h = direction ^ e2;
                const float det = e1 * h;
                if (std::abs(det) < 1e-9f) continue;
                const float inv = 1.0f / det;
                const Vec s = a - v0;
                const float u = (s * h) * inv;
                if (u < 0.0f || u > 1.0f) continue;
                const Vec q = s ^ e1;
                const float v = (direction * q) * inv;
                if (v < 0.0f || u + v > 1.0f) continue;
                const float hitT = (e2 * q) * inv;
                if (hitT < 0.0f || hitT > 1.0f || hitT >= nearestT) continue;
                nearestT = hitT;
                nearestNormal = e1 ^ e2;
            }
    if (nearestT > 1.0f) return false;
    // The surface faces the side the particle came from. The normal goes to world space by the inverse transpose.
    if (nearestNormal * direction > 0.0f) nearestNormal = -nearestNormal;
    const auto& m = shape.inverse;
    const Vec worldNormal = Unit({ m.mat[0] * nearestNormal.x + m.mat[1] * nearestNormal.y + m.mat[2] * nearestNormal.z,
                                   m.mat[4] * nearestNormal.x + m.mat[5] * nearestNormal.y + m.mat[6] * nearestNormal.z,
                                   m.mat[8] * nearestNormal.x + m.mat[9] * nearestNormal.y + m.mat[10] * nearestNormal.z });
    position = Point(shape.world, a + direction * nearestT) + worldNormal * kSkin;
    Reflect(velocity, worldNormal, bounce);
    return true;
}

} // namespace ce
