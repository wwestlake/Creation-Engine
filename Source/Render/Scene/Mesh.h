#pragma once

#include <array>
#include <vector>

#include <JuceHeader.h>

#include "Render/GL/Buffer.h"
#include "Render/GL/VertexArray.h"
#include "Render/Scene/Vertex.h"

namespace ce {

// GPU-resident vertex/index data for one drawable mesh, using the shared
// Vertex layout. Uploaded once from CPU-side data (procedural generation
// today, glTF import from M4 onward) and drawn every frame after.
class Mesh final {
public:
    static constexpr int kMaxMeshPaletteSlots = 16;

    struct Bounds {
        juce::Vector3D<float> minimum{};
        juce::Vector3D<float> maximum{};
    };

    void Upload(const std::vector<Vertex>& vertices, const std::vector<GLuint>& indices);
    void Draw();
    // Draws the mesh once for every transform in `matrices` (16 floats each, column-major, the same layout as uModel). The
    // vertex shader reads them as per-instance attributes at locations 7 to 10 when its uInstanced uniform is set.
    void DrawInstanced(const float* matrices, std::size_t count);

    // Binds this mesh's per-chunk 64-layer geological palette (uUseLayerPalette + uLayerPalette[16]) on a bound program.
    void BindLayerPalette(juce::OpenGLShaderProgram& program) const;
    [[nodiscard]] bool UsesLayerPalette() const noexcept { return useLayerPalette_; }
    [[nodiscard]] const std::array<int, kMaxMeshPaletteSlots>& LayerPalette() const noexcept { return layerPalette_; }

    // CPU-side bounds are retained after upload so placement systems can
    // anchor a visual asset to a physical convention without rereading it.
    [[nodiscard]] const Bounds& bounds() const noexcept { return bounds_; }
    // Vertex and index bytes uploaded (for memory reports), and the counts.
    [[nodiscard]] std::size_t GpuBytes() const noexcept { return gpuBytes_; }
    [[nodiscard]] std::size_t VertexCount() const noexcept { return vertexCount_; }
    [[nodiscard]] std::size_t IndexCount() const noexcept { return static_cast<std::size_t>(indexCount_); }

private:
    gl::Buffer vertexBuffer_;
    gl::Buffer indexBuffer_;
    gl::Buffer instanceBuffer_;
    gl::VertexArray vertexArray_;
    GLsizei indexCount_ = 0;
    Bounds bounds_{};
    std::size_t gpuBytes_ = 0;
    std::size_t vertexCount_ = 0;
    bool useLayerPalette_ = false;
    std::array<int, kMaxMeshPaletteSlots> layerPalette_{ 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };
};

} // namespace ce
