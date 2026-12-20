#include "Render/Scene/Mesh.h"

#include "Diagnostics/RenderDiagnostics.h"
#include "Render/GL/InstanceRing.h"

#include <mutex>

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>

using namespace juce::gl;

namespace ce {

Mesh::VertexInfo Mesh::Analyze(const std::vector<Vertex>& vertices) {
    VertexInfo info;
    for (const auto& vertex : vertices) {
        for (int slot = 0; slot < 4; ++slot)
            if (vertex.materialWeights[slot] > 0.0f && vertex.materialIds[slot] >= 8.0f) info.needsPalette = true;
        if (vertex.boneWeights[0] + vertex.boneWeights[1] + vertex.boneWeights[2] + vertex.boneWeights[3] > 0.0f) info.skinned = true;
    }
    Mesh scratch;
    scratch.MeasureBounds(vertices);
    info.bounds = scratch.bounds_;
    return info;
}

void Mesh::Upload(const std::vector<Vertex>& vertices, const std::vector<GLuint>& indices, std::shared_ptr<gl::Buffer> sharedVertices,
                  const VertexInfo* known) {
    // Preserve legacy 0..7 identity mapping with zero overhead when no vertex addresses layer >= 8.
    // When a volumetric terrain mesh addresses layers in 8..63, build a compact 16-slot per-mesh palette
    // so material_host smoothly interpolates up to 16 active layers per chunk from a 64-layer Texture2DArray.
    bool needsPalette = known != nullptr && known->needsPalette;
    if (known == nullptr) for (const auto& vertex : vertices) {
        for (int slot = 0; slot < 4; ++slot) {
            if (vertex.materialWeights[slot] > 0.0f && vertex.materialIds[slot] >= 8.0f) {
                needsPalette = true;
                break;
            }
        }
        if (needsPalette) break;
    }

    useLayerPalette_ = needsPalette;
    layerPalette_ = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };

    const Vertex* uploadPtr = vertices.data();
    std::vector<Vertex> remapped;
    if (needsPalette) {
        std::unordered_map<int, int> globalToLocal;
        int nextSlot = 0;
        // Count frequency so if a mesh ever exceeds 16 distinct layers, the 16 most common get exact slots.
        std::unordered_map<int, std::size_t> freq;
        for (const auto& v : vertices) {
            for (int s = 0; s < 4; ++s) {
                if (v.materialWeights[s] > 0.0f) {
                    const int id = std::clamp(static_cast<int>(std::lround(v.materialIds[s])), 0, 63);
                    ++freq[id];
                }
            }
        }
        std::vector<std::pair<std::size_t, int>> ordered;
        ordered.reserve(freq.size());
        for (const auto& [id, count] : freq) ordered.emplace_back(count, id);
        std::sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) {
            return a.first != b.first ? a.first > b.first : a.second < b.second;
        });
        for (const auto& [count, id] : ordered) {
            (void)count;
            if (nextSlot >= kMaxMeshPaletteSlots) break;
            layerPalette_[static_cast<std::size_t>(nextSlot)] = id;
            globalToLocal[id] = nextSlot++;
        }
        remapped = vertices;
        for (auto& v : remapped) {
            for (int s = 0; s < 4; ++s) {
                if (v.materialWeights[s] > 0.0f) {
                    const int id = std::clamp(static_cast<int>(std::lround(v.materialIds[s])), 0, 63);
                    const auto it = globalToLocal.find(id);
                    v.materialIds[s] = static_cast<float>(it != globalToLocal.end() ? it->second : (kMaxMeshPaletteSlots - 1));
                } else {
                    v.materialIds[s] = 0.0f;
                }
            }
        }
        uploadPtr = remapped.data();
    }

    const bool shared = sharedVertices != nullptr;
    if (shared) vertexBuffer_ = std::move(sharedVertices);
    if (!shared || vertexBuffer_->Id() == 0) vertexBuffer_->Upload(GL_ARRAY_BUFFER, uploadPtr, vertices.size() * sizeof(Vertex));
    indexBuffer_.Upload(GL_ELEMENT_ARRAY_BUFFER, indices.data(), indices.size() * sizeof(GLuint));
    gpuBytes_ = vertices.size() * sizeof(Vertex) + indices.size() * sizeof(GLuint);
    vertexCount_ = vertices.size();

    CreateLayout();

    indexCount_ = static_cast<GLsizei>(indices.size());
    if (known != nullptr) bounds_ = known->bounds; else MeasureBounds(vertices);
    const bool skinned = known != nullptr ? known->skinned : std::any_of(vertices.begin(), vertices.end(), [](const Vertex& v) {
        return v.boneWeights[0] + v.boneWeights[1] + v.boneWeights[2] + v.boneWeights[3] > 0.0f;
    });
    if (skinned) cpu_ = std::make_shared<const CpuData>(CpuData{ vertices, indices });
    else cpu_.reset();
}

void Mesh::CreateLayout() {
    vertexArray_.Bind();
    vertexBuffer_->Bind(GL_ARRAY_BUFFER);
    indexBuffer_.Bind(GL_ELEMENT_ARRAY_BUFFER);
    vertexArray_.SetAttribute(0, 3, sizeof(Vertex), offsetof(Vertex, position));
    vertexArray_.SetAttribute(1, 3, sizeof(Vertex), offsetof(Vertex, normal));
    vertexArray_.SetAttribute(2, 2, sizeof(Vertex), offsetof(Vertex, uv));
    // Bound for every mesh, skinned or not -- harmless for the ordinary
    // PBR/unlit shaders, which never declare locations 3/4, and means
    // AI5's skinning shader variant can start reading real per-vertex
    // bone data the moment it exists without any Mesh-side changes.
    vertexArray_.SetAttribute(3, 4, sizeof(Vertex), offsetof(Vertex, boneIndices));
    vertexArray_.SetAttribute(4, 4, sizeof(Vertex), offsetof(Vertex, boneWeights));
    vertexArray_.SetAttribute(5, 4, sizeof(Vertex), offsetof(Vertex, materialIds));
    vertexArray_.SetAttribute(6, 4, sizeof(Vertex), offsetof(Vertex, materialWeights));
    // Locations 7-10 are the per-instance model matrix (instanced draws only).
    vertexArray_.SetAttribute(11, 4, sizeof(Vertex), offsetof(Vertex, color));
    gl::VertexArray::Unbind();
}

void Mesh::MeasureBounds(const std::vector<Vertex>& vertices) {
    if (vertices.empty()) {
        bounds_ = {};
        return;
    }
    const auto largest = std::numeric_limits<float>::max();
    bounds_.minimum = { largest, largest, largest };
    bounds_.maximum = { -largest, -largest, -largest };
    for (const auto& vertex : vertices) {
        bounds_.minimum.x = juce::jmin(bounds_.minimum.x, vertex.position[0]);
        bounds_.minimum.y = juce::jmin(bounds_.minimum.y, vertex.position[1]);
        bounds_.minimum.z = juce::jmin(bounds_.minimum.z, vertex.position[2]);
        bounds_.maximum.x = juce::jmax(bounds_.maximum.x, vertex.position[0]);
        bounds_.maximum.y = juce::jmax(bounds_.maximum.y, vertex.position[1]);
        bounds_.maximum.z = juce::jmax(bounds_.maximum.z, vertex.position[2]);
    }
}

void Mesh::Stage(std::vector<Vertex> vertices, std::vector<GLuint> indices) {
    MeasureBounds(vertices);
    vertexCount_ = vertices.size();
    indexCount_ = static_cast<GLsizei>(indices.size());
    gpuBytes_ = vertices.size() * sizeof(Vertex) + indices.size() * sizeof(GLuint);
    staged_ = std::make_unique<CpuData>(CpuData{ std::move(vertices), std::move(indices) });
}

namespace {
struct RetiredGl {
    std::shared_ptr<gl::Buffer> vertices;
    gl::Buffer indices, instances;
    gl::VertexArray array;
};
std::mutex& RetiredMutex() { static std::mutex mutex; return mutex; }
// Never destroyed: whatever is left at exit has no GL context to be deleted in.
std::vector<std::unique_ptr<RetiredGl>>& Retired() { static auto* retired = new std::vector<std::unique_ptr<RetiredGl>>(); return *retired; }

void DeleteRetired() {
    std::vector<std::unique_ptr<RetiredGl>> doomed;
    {
        const std::lock_guard<std::mutex> lock(RetiredMutex());
        if (Retired().empty()) return;
        doomed.swap(Retired());
    }
    doomed.clear();   // here, on the GL thread
}
} // namespace

Mesh::~Mesh() {
    if (juce::OpenGLContext::getCurrentContext() != nullptr) return;   // the members delete their GL objects now
    auto retired = std::make_unique<RetiredGl>();
    retired->vertices = std::move(vertexBuffer_);
    retired->indices = std::move(indexBuffer_);
    retired->instances = std::move(instanceBuffer_);
    retired->array = std::move(vertexArray_);
    const std::lock_guard<std::mutex> lock(RetiredMutex());
    Retired().push_back(std::move(retired));
}

void Mesh::StageShared(std::shared_ptr<gl::Buffer> vertexBuffer, std::size_t vertexCount, const VertexInfo& info, std::vector<GLuint> indices) {
    vertexBuffer_ = std::move(vertexBuffer);
    vertexCount_ = vertexCount;
    bounds_ = info.bounds;
    indexCount_ = static_cast<GLsizei>(indices.size());
    gpuBytes_ = indices.size() * sizeof(GLuint);
    cpu_.reset();
    stagedIndices_ = std::move(indices);
    stagedShared_ = true;
}

void Mesh::UploadStaged() {
    DeleteRetired();
    if (stagedShared_) {
        stagedShared_ = false;
        indexBuffer_.Upload(GL_ELEMENT_ARRAY_BUFFER, stagedIndices_.data(), stagedIndices_.size() * sizeof(GLuint));
        std::vector<GLuint>().swap(stagedIndices_);
        CreateLayout();
        return;
    }
    if (!staged_) return;
    const auto data = std::move(staged_);
    Upload(data->vertices, data->indices);
}

void Mesh::DrawInstanced(const float* matrices, std::size_t count) {
    if (count == 0) return;
    UploadStaged();
    // One shared ring per context instead of a glBufferData orphan per draw (see InstanceRing.h).
    const auto slice = gl::InstanceRing::Write(matrices, count * 16 * sizeof(float));
    vertexArray_.Bind();
    glBindBuffer(GL_ARRAY_BUFFER, slice.buffer);
    // A mat4 attribute takes four consecutive locations, one column each.
    for (GLuint column = 0; column < 4; ++column) {
        const GLuint location = 7 + column;
        glEnableVertexAttribArray(location);
        glVertexAttribPointer(location, 4, GL_FLOAT, GL_FALSE, 16 * sizeof(float), reinterpret_cast<const void*>(slice.offset + column * 4 * sizeof(float)));
        glVertexAttribDivisor(location, 1);
    }
    diagnostics::RenderDiagnostics::Instance().CountDraw(indexCount_, static_cast<std::int64_t>(count));
    glDrawElementsInstanced(GL_TRIANGLES, indexCount_, GL_UNSIGNED_INT, nullptr, static_cast<GLsizei>(count));
    // Leave the VAO as an ordinary draw expects it: the per-instance arrays off, so a plain draw reads no instance data.
    for (GLuint column = 0; column < 4; ++column) {
        glVertexAttribDivisor(7 + column, 0);
        glDisableVertexAttribArray(7 + column);
    }
    gl::VertexArray::Unbind();
}

void Mesh::BindLayerPalette(juce::OpenGLShaderProgram& program) const {
    const GLint useLoc = glGetUniformLocation(program.getProgramID(), "uUseLayerPalette");
    if (useLoc < 0) return;
    glUniform1i(useLoc, useLayerPalette_ ? 1 : 0);
    if (useLayerPalette_) {
        const GLint palLoc = glGetUniformLocation(program.getProgramID(), "uLayerPalette[0]");
        if (palLoc >= 0) glUniform1iv(palLoc, kMaxMeshPaletteSlots, layerPalette_.data());
    }
}

void Mesh::Draw() {
    UploadStaged();
    vertexArray_.Bind();
    diagnostics::RenderDiagnostics::Instance().CountDraw(indexCount_);
    glDrawElements(GL_TRIANGLES, indexCount_, GL_UNSIGNED_INT, nullptr);
    gl::VertexArray::Unbind();
}

} // namespace ce
