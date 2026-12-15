#include "Scene/FieldGeometry.h"

#include "Scene/GeometryDocument.h"

#include <chrono>
#include <stdexcept>

namespace ce::scene
{
namespace
{
double Micros(const std::chrono::steady_clock::time_point& start)
{
    return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
}
} // namespace

FieldGeometry BuildFieldGeometry(const engine::FieldChunk& chunk, const std::string& material)
{
    const auto meshStart = std::chrono::steady_clock::now();
    engine::FieldMesh mesh;
    std::string error;
    if (!engine::MeshScalarField(chunk, mesh, error)) throw std::runtime_error(error);
    FieldGeometry result;
    if (mesh.indices.empty()) { result.meshMicros = Micros(meshStart); return result; }
    GeometryData data;
    data.material = material;
    data.vertices.resize(mesh.VertexCount());
    for (std::size_t i = 0; i < data.vertices.size(); ++i) {
        auto& vertex = data.vertices[i];
        for (int axis = 0; axis < 3; ++axis) { vertex.position[axis] = mesh.positions[i * 3 + axis]; vertex.normal[axis] = mesh.normals[i * 3 + axis]; }
        vertex.uv[0] = vertex.position[0];
        vertex.uv[1] = vertex.position[2];
        if (!mesh.materials.empty()) {
            for (int slot = 0; slot < 4; ++slot) {
                vertex.materialIds[slot] = static_cast<float>(mesh.materials[i].ids[slot]);
                vertex.materialWeights[slot] = mesh.materials[i].weights[slot];
            }
        }
        if (!mesh.skyVisibility.empty()) {
            vertex.color[3] = std::clamp(mesh.skyVisibility[i], 0.0f, 1.0f);
        }
    }
    // Level-of-detail seams are closed in the mesh itself, so the visible surface is the ground: collision is the same mesh.
    result.vertices = data.vertices.size();
    result.surfaceTriangles = mesh.indices.size() / 3;
    data.indices = std::move(mesh.indices);
    juce::String validation;
    auto validated = ValidateGeometry(std::move(data), validation);
    if (!validated) throw std::runtime_error(validation.toStdString());
    const Geometry collisionGeometry = validated;
    result.meshMicros = Micros(meshStart);
    const auto cookStart = std::chrono::steady_clock::now();
    result.empty = false;
    result.surface = validated;
    result.collision = collisionGeometry;
    result.cooked = physics::PhysicsWorld::CookGeneratedCollision({collisionGeometry, GeneratedCollisionKind::staticTriangles});
    if (!result.cooked) throw std::runtime_error("The terrain chunk could not be cooked into collision.");
    result.cookMicros = Micros(cookStart);
    return result;
}
} // namespace ce::scene
