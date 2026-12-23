// Material uniform edits must not recompile anything. Editing a compiled material's runtime values - a Scalar Parameter, a
// Vector Parameter, a Texture Sample's bound texture - only changes what is bound to the already linked program, so:
//   - the material graph is not compiled again (ce::material::MaterialGraphCompilationCount stays put),
//   - no shader program is compiled or linked again (ShaderComposer compiles / misses / binary writes stay put, the same
//     program object is returned, no new entry appears in the persistent program-binary cache),
//   - the new value reaches the shader (the rendered pixels respond in the right direction).
// A structural graph edit is the control: it must compile the graph and a new program, which proves the counters measure something.
#include <JuceHeader.h>

#include "Render/Scene/Material.h"
#include "Render/Scene/Mesh.h"
#include "Render/GL/Texture2D.h"
#include "Render/Shaders/ShaderComposer.h"

#include <creation/material/material_compiler.h>
#include <creation/material/material_nodes.h>

#include <algorithm>
#include <atomic>
#include <iostream>
#include <map>
#include <string>

using namespace juce::gl;
namespace ns = ce::node_system;

namespace
{
constexpr int viewSize = 64;

struct Rgb { int r = 0, g = 0, b = 0; };

void SetDefault(ns::Node& node, const char* pinName, ns::PinDefaultValue value)
{
    for (const auto& pin : node.Inputs())
        if (pin.name == pinName) node.FindPin(pin.id)->defaultValue = std::move(value);
}

ns::PinId InputPin(const ns::Node& node, const char* pinName)
{
    for (const auto& pin : node.Inputs()) if (pin.name == pinName) return pin.id;
    return 0;
}

// baseColor <- Vector Parameter "Tint"
ce::material::MaterialCompileResult CompileVectorGraph(const ns::NodeTypeRegistry& registry)
{
    ns::Graph graph("VectorUniform");
    std::string error;
    auto* parameter = ns::AddRegisteredNode(graph, registry, "material.parameter.color", &error);
    auto* output = ns::AddRegisteredNode(graph, registry, "material.surface.output", &error);
    if (parameter == nullptr || output == nullptr) return {};
    SetDefault(*parameter, "name", std::string("Tint"));
    SetDefault(*parameter, "default", ns::Vec3Default{0.2f, 0.2f, 0.2f});
    if (!graph.Connect(parameter->Id(), parameter->Outputs().front().id, output->Id(), InputPin(*output, "baseColor")).has_value()) return {};
    return ce::material::CompileMaterialGraph(graph, registry);
}

// baseColor <- (Scalar Parameter "Level", constant, constant)
ce::material::MaterialCompileResult CompileScalarGraph(const ns::NodeTypeRegistry& registry, float otherChannels)
{
    ns::Graph graph("ScalarUniform");
    std::string error;
    auto* parameter = ns::AddRegisteredNode(graph, registry, "material.parameter.float", &error);
    auto* append = ns::AddRegisteredNode(graph, registry, "material.append", &error);
    auto* output = ns::AddRegisteredNode(graph, registry, "material.surface.output", &error);
    if (parameter == nullptr || append == nullptr || output == nullptr) return {};
    SetDefault(*parameter, "name", std::string("Level"));
    SetDefault(*parameter, "default", 0.2f);
    SetDefault(*append, "y", otherChannels);
    SetDefault(*append, "z", otherChannels);
    if (!graph.Connect(parameter->Id(), parameter->Outputs().front().id, append->Id(), InputPin(*append, "x")).has_value()) return {};
    if (!graph.Connect(append->Id(), append->Outputs().front().id, output->Id(), InputPin(*output, "baseColor")).has_value()) return {};
    return ce::material::CompileMaterialGraph(graph, registry);
}

// baseColor <- Texture Sample "ground.png"
ce::material::MaterialCompileResult CompileTextureGraph(const ns::NodeTypeRegistry& registry)
{
    ns::Graph graph("TextureUniform");
    std::string error;
    auto* sample = ns::AddRegisteredNode(graph, registry, "material.texture.sample2d", &error);
    auto* output = ns::AddRegisteredNode(graph, registry, "material.surface.output", &error);
    if (sample == nullptr || output == nullptr) return {};
    SetDefault(*sample, "texture", std::string("ground.png"));
    if (!graph.Connect(sample->Id(), sample->Outputs().front().id, output->Id(), InputPin(*output, "baseColor")).has_value()) return {};
    return ce::material::CompileMaterialGraph(graph, registry);
}

void BuildQuad(std::vector<ce::Vertex>& vertices, std::vector<GLuint>& indices)
{
    for (int row = 0; row < 2; ++row)
        for (int column = 0; column < 2; ++column) {
            ce::Vertex vertex{};
            vertex.position[0] = column == 0 ? -1.0f : 1.0f;
            vertex.position[1] = row == 0 ? -1.0f : 1.0f;
            vertex.normal[2] = 1.0f;
            vertex.uv[0] = static_cast<float>(column);
            vertex.uv[1] = static_cast<float>(row);
            vertices.push_back(vertex);
        }
    indices = {0, 1, 3, 0, 3, 2};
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

    std::shared_ptr<ce::Material> MakeMaterial(const ce::material::MaterialCompileResult& compiled)
    {
        auto material = std::make_shared<ce::Material>();
        if (!compiled.ok) { Fail("a test material graph did not compile"); return material; }
        material->compiledMaterialSource = juce::String(compiled.source.declarations) + "\n" + juce::String(compiled.source.evaluateFunction)
                                         + "\n" + juce::String(compiled.source.vertexFunction);
        for (const auto& parameter : compiled.source.parameters) {
            if (parameter.type == ns::DataType::Color)
                material->parameterColorValues[parameter.name] = {parameter.defaultColor.x, parameter.defaultColor.y, parameter.defaultColor.z};
            else
                material->parameterFloatValues[parameter.name] = parameter.defaultFloat;
        }
        return material;
    }

    static std::shared_ptr<ce::gl::Texture2D> SolidTexture(std::uint8_t r, std::uint8_t g, std::uint8_t b)
    {
        std::vector<std::uint8_t> pixels(4 * 4 * 3);
        for (std::size_t i = 0; i < pixels.size(); i += 3) { pixels[i] = r; pixels[i + 1] = g; pixels[i + 2] = b; }
        auto texture = std::make_shared<ce::gl::Texture2D>();
        texture->CreateFromPixels(4, 4, 3, pixels.data(), false);
        return texture;
    }

    // Draws like ViewportComponent::renderOpenGL does for a compiled material: the program is resolved, then the material's
    // current parameter values and textures are pushed into it. Returns the centre pixel.
    Rgb Render(ce::Material& material, juce::OpenGLShaderProgram** programOut = nullptr)
    {
        std::vector<ce::Vertex> vertices;
        std::vector<GLuint> indices;
        BuildQuad(vertices, indices);
        ce::Mesh mesh;
        mesh.Upload(vertices, indices);
        glBindFramebuffer(GL_FRAMEBUFFER, context_.getFrameBufferID());
        glViewport(0, 0, viewSize, viewSize);
        glEnable(GL_DEPTH_TEST);
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        auto* program = material.Resolve(*composer_, context_, false);
        if (programOut != nullptr) *programOut = program;
        if (program == nullptr) { Fail("the material's shader program did not compile and link"); return {}; }
        const float identity4[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        const float identity3[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
        program->use();
        program->setUniformMat4("uModel", identity4, 1, GL_FALSE);
        program->setUniformMat4("uView", identity4, 1, GL_FALSE);
        program->setUniformMat4("uProjection", identity4, 1, GL_FALSE);
        program->setUniformMat3("uNormalMatrix", identity3, 1, GL_FALSE);
        program->setUniform("uCameraPos", 0.0f, 0.0f, 5.0f);
        program->setUniform("uTime", 0.0f);
        material.ApplyUniforms(*program);
        for (const auto& [name, value] : material.parameterFloatValues) program->setUniform(("uMaterial_" + name).c_str(), value);
        for (const auto& [name, value] : material.parameterColorValues) program->setUniform(("uMaterial_" + name).c_str(), value.x, value.y, value.z);
        int unit = 0;
        for (const auto& [uniformName, texture] : material.textureBindings) {
            if (texture == nullptr) continue;
            texture->Bind(static_cast<unsigned>(unit));
            program->setUniform(uniformName.c_str(), unit++);
        }
        program->setUniform("uSunLight.direction", 0.0f, 0.0f, -1.0f);
        program->setUniform("uSunLight.color", 1.0f, 1.0f, 1.0f);
        program->setUniform("uSunLight.intensity", 1.0f);
        program->setUniform("uPointLightCount", 0);
        mesh.Draw();
        glFinish();
        std::uint8_t pixel[4] = {};
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(viewSize / 2, viewSize / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
        return {pixel[0], pixel[1], pixel[2]};
    }

    struct Meters
    {
        std::size_t graphCompiles = 0, programs = 0, glbinFiles = 0;
        std::uint64_t compiles = 0, misses = 0, binaryWrites = 0, failures = 0;
        std::map<juce::String, juce::Time> glbinTimes;
        bool operator==(const Meters& o) const
        {
            return graphCompiles == o.graphCompiles && programs == o.programs && glbinFiles == o.glbinFiles && compiles == o.compiles
                && misses == o.misses && binaryWrites == o.binaryWrites && failures == o.failures && glbinTimes == o.glbinTimes;
        }
    };
    Meters Measure() const
    {
        Meters m;
        m.graphCompiles = ce::material::MaterialGraphCompilationCount();
        const auto& stats = composer_->GetStats();
        m.programs = composer_->ProgramCount();
        m.compiles = stats.compiles; m.misses = stats.misses; m.binaryWrites = stats.binaryWrites; m.failures = stats.failures;
        for (const auto& file : cacheDirectory_.findChildFiles(juce::File::findFiles, false, "*.glbin")) {
            ++m.glbinFiles;
            m.glbinTimes[file.getFileName()] = file.getLastModificationTime();
        }
        return m;
    }
    static std::string Describe(const Meters& m)
    {
        return "graphCompiles=" + std::to_string(m.graphCompiles) + " programs=" + std::to_string(m.programs) + " compiles=" + std::to_string(m.compiles)
             + " misses=" + std::to_string(m.misses) + " binaryWrites=" + std::to_string(m.binaryWrites) + " cacheFiles=" + std::to_string(m.glbinFiles);
    }

    void Run()
    {
        cacheDirectory_ = juce::File(CE_SMOKE_OUTPUT_DIR).getChildFile("material_uniform_edit_smoke").getChildFile("shader-cache");
        cacheDirectory_.deleteRecursively();
        cacheDirectory_.createDirectory();
        composer_ = std::make_unique<ce::ShaderComposer>(juce::File(CE_SHADER_SOURCE_DIR));
        composer_->SetBinaryCacheDirectory(cacheDirectory_);

        ns::NodeTypeRegistry registry;
        ce::material::RegisterMaterialNodes(registry);
        const auto graphsBefore = ce::material::MaterialGraphCompilationCount();

        auto vector = MakeMaterial(CompileVectorGraph(registry));
        auto scalar = MakeMaterial(CompileScalarGraph(registry, 0.2f));
        auto texture = MakeMaterial(CompileTextureGraph(registry));
        const auto textureSlots = CompileTextureGraph(registry).source.textures;
        Expect(ce::material::MaterialGraphCompilationCount() == graphsBefore + 4, "the meter counts every graph compilation (four so far)");
        Expect(textureSlots.size() == 1, "the texture graph has one Texture Sample slot");
        const std::string slot = textureSlots.empty() ? std::string() : textureSlots.front().uniformName;
        texture->textureBindings[slot] = SolidTexture(40, 40, 40);

        // First draws compile and link the three programs.
        juce::OpenGLShaderProgram *pVector = nullptr, *pScalar = nullptr, *pTexture = nullptr;
        const auto vector0 = Render(*vector, &pVector), scalar0 = Render(*scalar, &pScalar), texture0 = Render(*texture, &pTexture);
        const auto baseline = Measure();
        std::cout << "after first draws: " << Describe(baseline) << "\n";
        Expect(baseline.compiles >= 3 && baseline.programs >= 3, "the first draws compiled and cached three programs");
        Expect(pVector && pScalar && pTexture, "all three programs resolved");

        // Uniform edits: scalar, vector and texture, repeatedly and in turn. Each must change the picture and compile nothing.
        int checks = 0;
        for (int round = 0; round < 5; ++round) {
            const float level = 0.3f + 0.15f * static_cast<float>(round);
            scalar->parameterFloatValues["Level"] = level;
            const auto scalarNow = Render(*scalar);
            Expect(scalarNow.r > scalar0.r + 10 * (round + 1) / 2 && std::abs(scalarNow.g - scalar0.g) <= 2, "scalar edit " + std::to_string(round) + " raised the red channel only");
            ++checks;

            const float tint = 0.35f + 0.12f * static_cast<float>(round);
            vector->parameterColorValues["Tint"] = {tint, 0.2f, tint};
            const auto vectorNow = Render(*vector);
            Expect(vectorNow.r > vector0.r + 8 && vectorNow.b > vector0.b + 8 && std::abs(vectorNow.g - vector0.g) <= 2, "vector edit " + std::to_string(round) + " raised red and blue only");
            ++checks;

            const std::uint8_t level8 = static_cast<std::uint8_t>(70 + 20 * round);
            texture->textureBindings[slot] = SolidTexture(level8, 40, 40);
            const auto textureNow = Render(*texture);
            Expect(textureNow.r > texture0.r + 10 && std::abs(textureNow.g - texture0.g) <= 2, "texture swap " + std::to_string(round) + " changed the sampled colour");
            ++checks;

            // The same texture object edited in place (pixels replaced) is also only data.
            texture->textureBindings[slot]->CreateFromPixels(4, 4, 3, std::vector<std::uint8_t>(4 * 4 * 3, static_cast<std::uint8_t>(255)).data(), false);
            const auto replaced = Render(*texture);
            Expect(replaced.r > textureNow.r && replaced.g > textureNow.g, "replacing the bound texture's pixels changed the picture");
            ++checks;
        }

        // Per-material edit that returns to a previous value: still nothing compiled.
        scalar->parameterFloatValues["Level"] = 0.2f;
        const auto back = Render(*scalar);
        Expect(std::abs(back.r - scalar0.r) <= 2, "restoring the default value restores the original picture");

        juce::OpenGLShaderProgram *qVector = nullptr, *qScalar = nullptr, *qTexture = nullptr;
        Render(*vector, &qVector); Render(*scalar, &qScalar); Render(*texture, &qTexture);
        const auto afterEdits = Measure();
        std::cout << "after " << checks << " uniform edits: " << Describe(afterEdits) << "\n";
        Expect(afterEdits.graphCompiles == baseline.graphCompiles, "zero material graph compilations during uniform edits");
        Expect(afterEdits.compiles == baseline.compiles && afterEdits.misses == baseline.misses, "zero shader program compilations during uniform edits");
        Expect(afterEdits.binaryWrites == baseline.binaryWrites, "no program binary was written during uniform edits");
        Expect(afterEdits == baseline, "shader cache entries (memory and persistent) are untouched by uniform edits");
        Expect(qVector == pVector && qScalar == pScalar && qTexture == pTexture, "the same linked programs are reused");

        // Control: a structural edit (a constant inside the graph) must compile the graph and a new program.
        auto edited = MakeMaterial(CompileScalarGraph(registry, 0.6f));
        Render(*edited);
        const auto afterStructural = Measure();
        std::cout << "after one structural edit: " << Describe(afterStructural) << "\n";
        Expect(afterStructural.graphCompiles == afterEdits.graphCompiles + 1, "control: the structural edit compiled the graph once");
        Expect(afterStructural.compiles == afterEdits.compiles + 1 && afterStructural.programs == afterEdits.programs + 1, "control: the structural edit compiled one new program");
        Expect(afterStructural.glbinFiles == afterEdits.glbinFiles + 1, "control: the new program was written to the persistent cache, existing entries kept");
    }

    juce::OpenGLContext context_;
    std::unique_ptr<ce::ShaderComposer> composer_;
    juce::File cacheDirectory_;
};
} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI juceInitialiser;
    Harness harness;
    harness.setSize(128, 128);
    harness.addToDesktop(juce::ComponentPeer::windowIsTemporary);
    harness.setVisible(true);
    harness.attach();
    for (int i = 0; i < 200 && !harness.done_.load(); ++i) juce::MessageManager::getInstance()->runDispatchLoopUntil(50);
    harness.detach();
    if (!harness.done_.load()) { std::cerr << "FAIL: the GL context never rendered\n"; return 1; }
    if (harness.failures == 0) std::cout << "material uniform edit smoke passed\n";
    return harness.failures == 0 ? 0 : 1;
}
