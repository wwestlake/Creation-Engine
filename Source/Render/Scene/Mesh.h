#pragma once

#include <array>
#include <memory>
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

    Mesh() = default;
    // Off the GL thread (a garment rebuilt on the message thread) its GL objects are handed to the GL thread, which
    // deletes them before its next upload or draw.
    ~Mesh();
    Mesh(const Mesh&) = delete;
    Mesh& operator=(const Mesh&) = delete;

    // `sharedVertices`: a vertex buffer several meshes use. Empty -> filled with these vertices; already filled -> reused as is (the
    // caller guarantees it holds exactly `vertices`), so primitives that share one vertex array cost one GPU copy.
    // What an upload derives from the vertices alone (bounds, whether a layer palette is needed, whether bones weigh in). A caller
    // that uploads many meshes over one vertex array computes it once and passes it to each Upload instead of rescanning.
    struct VertexInfo {
        Bounds bounds{};
        bool needsPalette = false;
        bool skinned = false;
    };
    [[nodiscard]] static VertexInfo Analyze(const std::vector<Vertex>& vertices);
    void Upload(const std::vector<Vertex>& vertices, const std::vector<GLuint>& indices, std::shared_ptr<gl::Buffer> sharedVertices = nullptr,
                const VertexInfo* known = nullptr);
    // Keeps the data now and uploads it on the first draw (on the GL thread): for a mesh made on another thread, such as a
    // garment built from the body it covers. Bounds and counts are known at once.
    void Stage(std::vector<Vertex> vertices, std::vector<GLuint> indices);
    // A mesh over a vertex buffer that is already filled (see Upload's sharedVertices): only its indices are kept now and are
    // uploaded, with the vertex array object, on the first draw. Any thread; costs no GL work and no vertex scan.
    void StageShared(std::shared_ptr<gl::Buffer> vertexBuffer, std::size_t vertexCount, const VertexInfo& info, std::vector<GLuint> indices);

    // The vertex and index data of a skinned mesh (one with bone weights), kept after upload: garments are built from the
    // body they cover (Character/Garments.h). Null for an unskinned mesh.
    struct CpuData {
        std::vector<Vertex> vertices;
        std::vector<GLuint> indices;
    };
    [[nodiscard]] std::shared_ptr<const CpuData> Cpu() const noexcept { return cpu_; }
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
    // The GL name of the vertex buffer (equal for meshes uploaded with one shared vertex buffer).
    [[nodiscard]] unsigned int VertexBufferId() const noexcept { return vertexBuffer_->Id(); }
    [[nodiscard]] std::size_t VertexCount() const noexcept { return vertexCount_; }
    [[nodiscard]] std::size_t IndexCount() const noexcept { return static_cast<std::size_t>(indexCount_); }

private:
    void UploadStaged();
    void CreateLayout();
    std::vector<GLuint> stagedIndices_;
    bool stagedShared_ = false;
    void MeasureBounds(const std::vector<Vertex>& vertices);
    std::shared_ptr<const CpuData> cpu_;
    std::unique_ptr<CpuData> staged_;
    std::shared_ptr<gl::Buffer> vertexBuffer_ = std::make_shared<gl::Buffer>();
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
