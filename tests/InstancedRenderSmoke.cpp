// Renders repeated objects through the real material host shader two ways, one draw per object and one instanced draw, and
// checks that the pixels agree; then times submitting a larger scene both ways. Needs a window and an OpenGL context, so it
// is not part of the default test run.
#include <JuceHeader.h>

#include "Render/Scene/Material.h"
#include "Render/Scene/Mesh.h"
#include "Render/Shaders/ShaderComposer.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>

using namespace juce::gl;

namespace
{
constexpr int viewSize = 256;

void BuildQuad(std::vector<ce::Vertex>& vertices, std::vector<GLuint>& indices)
{
    const float corners[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
    for (const auto& corner : corners) {
        ce::Vertex vertex{};
        vertex.position[0] = corner[0];
        vertex.position[1] = corner[1];
        vertex.normal[2] = 1.0f;
        vertex.uv[0] = vertex.uv[1] = 0.1f;
        vertices.push_back(vertex);
    }
    indices = {0, 1, 2, 0, 2, 3};
}

// Column-major 4x4: translate(x, y) * rotateX(angle) * uniformScale(scale).
struct Placement { float model[16]; float normal[9]; };
Placement MakePlacement(float x, float y, float angle, float scale)
{
    const float c = std::cos(angle), s = std::sin(angle);
    Placement p{};
    // columns of the upper-left 3x3: scale * Rx(angle)
    p.model[0] = scale;  p.model[1] = 0;          p.model[2] = 0;          p.model[3] = 0;
    p.model[4] = 0;      p.model[5] = scale * c;  p.model[6] = scale * s;  p.model[7] = 0;
    p.model[8] = 0;      p.model[9] = -scale * s; p.model[10] = scale * c; p.model[11] = 0;
    p.model[12] = x;     p.model[13] = y;         p.model[14] = 0;         p.model[15] = 1;
    for (int column = 0; column < 3; ++column) for (int row = 0; row < 3; ++row) p.normal[column * 3 + row] = p.model[column * 4 + row];
    return p;
}

class Harness final : public juce::Component, public juce::OpenGLRenderer
{
public:
    Harness() { context_.setRenderer(this); context_.setContinuousRepainting(true); }
    void attach() { context_.attachTo(*this); }
    void detach() { context_.detach(); }

    void newOpenGLContextCreated() override {}
    void openGLContextClosing() override {}
    void renderOpenGL() override
    {
        if (done_.load()) return;
        try { Run(); } catch (const std::exception& e) { Fail(std::string("exception: ") + e.what()); }
        done_ = true;
    }

    std::atomic<bool> done_{false};
    int failures = 0;

private:
    void Fail(const std::string& what) { std::cerr << "FAIL: " << what << '\n'; ++failures; }
    void Expect(bool ok, const std::string& what) { if (!ok) Fail(what); }

    juce::OpenGLShaderProgram* Prepare(ce::Material& material)
    {
        glBindFramebuffer(GL_FRAMEBUFFER, context_.getFrameBufferID());
        glViewport(0, 0, viewSize, viewSize);
        glEnable(GL_DEPTH_TEST);
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        auto* program = material.Resolve(*composer_, context_, false);
        if (program == nullptr) { Fail("the material's shader program did not compile and link"); return nullptr; }
        const float identity4[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        program->use();
        program->setUniformMat4("uModel", identity4, 1, GL_FALSE);
        program->setUniformMat4("uView", identity4, 1, GL_FALSE);
        program->setUniformMat4("uProjection", identity4, 1, GL_FALSE);
        program->setUniform("uCameraPos", 0.0f, 0.0f, 5.0f);
        program->setUniform("uTime", 0.0f);
        material.ApplyUniforms(*program, juce::Vector3D<float>(1.0f, 1.0f, 1.0f));
        program->setUniform("uSunLight.direction", 0.3f, -0.4f, -1.0f);
        program->setUniform("uSunLight.color", 1.0f, 1.0f, 1.0f);
        program->setUniform("uSunLight.intensity", 3.0f);
        program->setUniform("uPointLightCount", 0);
        return program;
    }

    void DrawEach(juce::OpenGLShaderProgram& program, ce::Mesh& mesh, const std::vector<Placement>& placements)
    {
        program.setUniform("uInstanced", 0);
        for (const auto& p : placements) {
            program.setUniformMat4("uModel", p.model, 1, GL_FALSE);
            program.setUniformMat3("uNormalMatrix", p.normal, 1, GL_FALSE);
            mesh.Draw();
        }
    }
    void DrawInstanced(juce::OpenGLShaderProgram& program, ce::Mesh& mesh, const std::vector<float>& matrices, std::size_t count)
    {
        program.setUniform("uInstanced", 1);
        mesh.DrawInstanced(matrices.data(), count);
        program.setUniform("uInstanced", 0);
    }

    std::vector<std::uint8_t> Read()
    {
        glFinish();
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(viewSize) * viewSize * 4);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, viewSize, viewSize, GL_RGBA, GL_UNSIGNED_BYTE, bytes.data());
        return bytes;
    }

    static double Milliseconds(const std::chrono::steady_clock::time_point& start)
    {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    }

    void Run()
    {
        composer_ = std::make_unique<ce::ShaderComposer>(juce::File(CE_SHADER_SOURCE_DIR));
        {
            // Shader program cache: same inputs share one program, a failing program is built (and logged) once, unused material programs are released.
            auto* a = composer_->GetProgram(context_, "programs/pbr_lit.vert", "programs/pbr_lit.frag");
            auto* b = composer_->GetProgram(context_, "programs/pbr_lit.vert", "programs/pbr_lit.frag");
            Expect(a != nullptr && a == b, "identical shader requests share one program");
            Expect(composer_->GetStats().compiles == 1 && composer_->GetStats().hits >= 1, "an identical request is a cache hit, not a second compile");
            const auto failuresBefore = composer_->GetStats().failures, missesBefore = composer_->GetStats().misses;
            const juce::String broken = "this is not glsl";
            const auto* f1 = composer_->GetProgram(context_, "programs/material_host.vert", "programs/material_host.frag", {}, broken);
            const auto* f2 = composer_->GetProgram(context_, "programs/material_host.vert", "programs/material_host.frag", {}, broken);
            Expect(f1 == nullptr && f2 == nullptr && composer_->GetStats().failures == failuresBefore + 1 && composer_->GetStats().misses == missesBefore + 1,
                   "a program that fails to build is not compiled again");
            const auto generation = composer_->Generation();
            composer_->SetMaterialProgramLimit(0);
            for (int i = 0; i < 5; ++i) composer_->BeginFrame();
            Expect(composer_->TrimUnused(3) == 1 && composer_->Generation() == generation + 1, "unused material programs are released and the generation changes");
            {
                // Persistent program-binary cache: a second session (a new composer over the same directory) loads instead of compiling.
                GLint formats = 0;
                glGetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS, &formats);
                const auto directory = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("ce_shader_cache_smoke");
                directory.deleteRecursively();
                if (formats == 0) std::cout << "program binaries are not supported here; persistent cache check skipped\n";
                else {
                    ce::ShaderComposer first(juce::File(CE_SHADER_SOURCE_DIR));
                    first.SetBinaryCacheDirectory(directory);
                    auto* p1 = first.GetProgram(context_, "programs/pbr_lit.vert", "programs/pbr_lit.frag");
                    Expect(p1 != nullptr && first.GetStats().compiles == 1 && first.GetStats().binaryWrites == 1, "a compiled program is written to the binary cache");
                    ce::ShaderComposer second(juce::File(CE_SHADER_SOURCE_DIR));
                    second.SetBinaryCacheDirectory(directory);
                    auto* p2 = second.GetProgram(context_, "programs/pbr_lit.vert", "programs/pbr_lit.frag");
                    Expect(p2 != nullptr && second.GetStats().compiles == 0 && second.GetStats().binaryLoads == 1, "a new session loads the stored binary without compiling");
                    Expect(p2 != nullptr && glGetUniformLocation(p2->getProgramID(), "uModel") >= 0, "a loaded binary exposes the program's uniforms");
                    for (const auto& file : directory.findChildFiles(juce::File::findFiles, false, "*.glbin")) file.replaceWithText("damaged");
                    ce::ShaderComposer third(juce::File(CE_SHADER_SOURCE_DIR));
                    third.SetBinaryCacheDirectory(directory);
                    auto* p3 = third.GetProgram(context_, "programs/pbr_lit.vert", "programs/pbr_lit.frag");
                    Expect(p3 != nullptr && third.GetStats().compiles == 1 && third.GetStats().binaryLoads == 0, "a damaged binary is ignored and the program is compiled");
                    directory.deleteRecursively();
                }
            }
            Expect(composer_->GetProgram(context_, "programs/pbr_lit.vert", "programs/pbr_lit.frag") == a, "programs that are not material graphs are never released");

            {
                // A graph that stops building: the last good program keeps drawing, a never-built one draws flat, nothing is recompiled or relogged.
                const juce::String good = "void EvaluateMaterial(in vec2 vUV, in vec3 worldPosition, in vec3 worldNormal, in vec3 cameraVector, in float time,\n"
                                          "                      out vec3 baseColor, out float metallic, out float roughness, out vec3 normal) {\n"
                                          "    baseColor = vec3(0.2, 0.4, 0.6); metallic = 0.0; roughness = 0.5; normal = worldNormal;\n}\n"
                                          "vec3 EvaluateWorldPositionOffset(in vec3 localPosition, in vec3 worldPosition, in vec3 worldNormal,\n"
                                          "                                 in vec3 cameraVector, in float time, in vec2 vUV) { return vec3(0.0); }\n";
                ce::Material edited;
                edited.compiledMaterialSource = good;
                auto* goodProgram = edited.Resolve(*composer_, context_, false);
                Expect(goodProgram != nullptr && !edited.UsingFallback() && !edited.UsingLastGood(), "a valid material graph builds");
                edited.compiledMaterialSource = "not glsl at all";
                auto* kept = edited.Resolve(*composer_, context_, false);
                const auto failuresAfterEdit = composer_->GetStats().failures, compilesAfterEdit = composer_->GetStats().compiles;
                Expect(kept == goodProgram && edited.UsingLastGood() && !edited.UsingFallback(), "a graph that no longer builds keeps drawing with its last good program");
                for (int i = 0; i < 20; ++i) edited.Resolve(*composer_, context_, false);
                Expect(composer_->GetStats().failures == failuresAfterEdit && composer_->GetStats().compiles == compilesAfterEdit, "a broken graph is not compiled again on later frames");
                edited.compiledMaterialSource = good;
                Expect(edited.Resolve(*composer_, context_, false) == goodProgram && !edited.UsingLastGood(), "fixing the graph returns to the built program");
                ce::Material neverBuilt;
                neverBuilt.compiledMaterialSource = "also not glsl";
                Expect(neverBuilt.Resolve(*composer_, context_, false) != nullptr && neverBuilt.UsingFallback(), "a graph that never built draws flat instead of disappearing");
            }
            composer_->SetMaterialProgramLimit(512);
        }
        std::vector<ce::Vertex> vertices;
        std::vector<GLuint> indices;
        BuildQuad(vertices, indices);
        ce::Mesh mesh;
        mesh.Upload(vertices, indices);
        {
            // Meshes cut from one vertex array share one GPU vertex buffer; unshared meshes keep their own.
            auto sharedBuffer = std::make_shared<ce::gl::Buffer>();
            ce::Mesh first, second, separate;
            first.Upload(vertices, indices, sharedBuffer);
            const std::vector<GLuint> otherIndices{ indices.begin(), indices.begin() + 3 };
            second.Upload(vertices, otherIndices, sharedBuffer);
            separate.Upload(vertices, indices);
            Expect(first.VertexBufferId() != 0 && first.VertexBufferId() == second.VertexBufferId(), "meshes given one shared vertex buffer must use the same GL buffer");
            Expect(separate.VertexBufferId() != first.VertexBufferId(), "a mesh uploaded without a shared buffer must keep its own GL buffer");
            // Joining two meshes' index lists over one shared vertex array draws exactly what drawing them one by one draws.
            {
                std::vector<GLuint> head(indices.begin(), indices.begin() + 3), tail(indices.begin() + 3, indices.end());
                ce::Mesh partA, partB, joinedMesh;
                auto buffer = std::make_shared<ce::gl::Buffer>();
                partA.Upload(vertices, head, buffer);
                partB.Upload(vertices, tail, buffer);
                joinedMesh.Upload(vertices, indices, buffer);
                ce::Material flat;
                flat.albedo = { 0.8f, 0.5f, 0.2f };
                auto* flatProgram = Prepare(flat);
                if (flatProgram != nullptr) {
                    const float identity[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
                    const float normal[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
                    flatProgram->setUniformMat4("uModel", identity, 1, GL_FALSE);
                    flatProgram->setUniformMat3("uNormalMatrix", normal, 1, GL_FALSE);
                    flatProgram->setUniform("uInstanced", 0);
                    partA.Draw(); partB.Draw();
                    const auto separate2 = Read();
                    Prepare(flat);
                    flatProgram->setUniformMat4("uModel", identity, 1, GL_FALSE);
                    flatProgram->setUniformMat3("uNormalMatrix", normal, 1, GL_FALSE);
                    flatProgram->setUniform("uInstanced", 0);
                    joinedMesh.Draw();
                    Expect(Read() == separate2, "a mesh with joined index lists must draw the same pixels as its parts drawn separately");
                }
            }
            Expect(second.IndexCount() == 3 && first.IndexCount() == indices.size(), "shared vertex buffers must not change each mesh's own index data");
        }
        ce::Material material; // the fixed albedo/metallic/roughness path
        material.albedo = {0.8f, 0.5f, 0.2f};

        // 1. Pixels: a 12 x 12 grid of tilted, scaled copies, drawn one by one and then in one instanced draw.
        std::vector<Placement> placements;
        std::vector<float> matrices;
        for (int row = 0; row < 12; ++row)
            for (int column = 0; column < 12; ++column) {
                placements.push_back(MakePlacement(-0.88f + column * 0.16f, -0.88f + row * 0.16f, 0.15f * static_cast<float>((row * 12 + column) % 9) - 0.6f,
                                                   0.03f + 0.002f * static_cast<float>((row + column) % 5)));
                matrices.insert(matrices.end(), placements.back().model, placements.back().model + 16);
            }
        auto* program = Prepare(material);
        if (program == nullptr) return;
        DrawEach(*program, mesh, placements);
        const auto each = Read();
        Prepare(material);
        DrawInstanced(*program, mesh, matrices, placements.size());
        const auto instanced = Read();
        int covered = 0, maxDifference = 0, differing = 0;
        for (std::size_t i = 0; i < each.size(); i += 4) {
            if (each[i] > 8 || each[i + 1] > 8 || each[i + 2] > 8) ++covered;
            int difference = 0;
            for (int channel = 0; channel < 3; ++channel) difference = std::max(difference, std::abs(static_cast<int>(each[i + channel]) - static_cast<int>(instanced[i + channel])));
            maxDifference = std::max(maxDifference, difference);
            if (difference > 2) ++differing;
        }
        std::cout << "pixels: " << covered << " covered by 144 copies, largest channel difference between one-by-one and instanced " << maxDifference
                  << ", " << differing << " pixels differ by more than 2\n";
        Expect(covered > 144 * 4, "the copies draw something");
        Expect(differing == 0, "an instanced draw is pixel-identical to drawing each copy on its own");
        // After an instanced draw a plain draw must read no instance data.
        Prepare(material);
        DrawEach(*program, mesh, {placements.front()});
        const auto single = Read();
        int singleCovered = 0;
        for (std::size_t i = 0; i < single.size(); i += 4) if (single[i] > 8 || single[i + 1] > 8 || single[i + 2] > 8) ++singleCovered;
        Expect(singleCovered > 0 && singleCovered < covered / 20, "a plain draw after an instanced one still draws one copy");

        // 2. Time: submitting 4,000 copies one by one and as one instanced draw.
        const int count = 4000;
        std::vector<Placement> many;
        std::vector<float> manyMatrices;
        for (int i = 0; i < count; ++i) {
            many.push_back(MakePlacement(-0.95f + 1.9f * static_cast<float>(i % 80) / 80.0f, -0.95f + 1.9f * static_cast<float>(i / 80) / 50.0f, 0.1f * static_cast<float>(i % 7), 0.01f));
            manyMatrices.insert(manyMatrices.end(), many.back().model, many.back().model + 16);
        }
        const int frames = 8;
        Prepare(material);
        double eachMs = 0, instancedMs = 0;
        for (int frame = 0; frame < frames; ++frame) {
            Prepare(material);
            auto start = std::chrono::steady_clock::now();
            DrawEach(*program, mesh, many);
            glFinish();
            eachMs += Milliseconds(start);
            Prepare(material);
            start = std::chrono::steady_clock::now();
            DrawInstanced(*program, mesh, manyMatrices, many.size());
            glFinish();
            instancedMs += Milliseconds(start);
        }
        std::cout << "timing: " << count << " copies: " << eachMs / frames << " ms with one draw each, " << instancedMs / frames << " ms instanced ("
                  << eachMs / std::max(instancedMs, 1.0e-6) << "x), submit and finish, Debug build\n";
        Expect(instancedMs < eachMs, "one instanced draw is faster than " + std::to_string(count) + " separate draws");
    }

    juce::OpenGLContext context_;
    std::unique_ptr<ce::ShaderComposer> composer_;
};
} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI juceInitialiser;
    Harness harness;
    harness.setSize(256, 256);
    harness.addToDesktop(juce::ComponentPeer::windowIsTemporary);
    harness.setVisible(true);
    harness.attach();
    for (int i = 0; i < 200 && !harness.done_.load(); ++i) juce::MessageManager::getInstance()->runDispatchLoopUntil(50);
    harness.detach();
    if (!harness.done_.load()) { std::cerr << "FAIL: the GL context never rendered\n"; return 1; }
    if (harness.failures == 0) std::cout << "instanced render smoke passed\n";
    return harness.failures == 0 ? 0 : 1;
}
