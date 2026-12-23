// Renders the material graph's layer nodes on real geometry through the real material host shaders and checks pixels:
//   - Layer Texture Sample blends layers by per-vertex material weights (red | blend | green across a quad),
//     with a layer set built from image files of different sizes;
//   - Triplanar Sample textures a surface that has no usable UVs, where an ordinary UV sample of the same
//     texture is flat (the control);
//   - existing materials still render: a compiled constant-colour graph and the fixed PBR path on geometry
//     with no blend data.
// Layer images are project assets, referenced as asset:<id> and read through the same resolver the editor, the Player and the
// Server use (here over an in-memory project whose images are the files written below).
#include <JuceHeader.h>

#include "Material/MaterialAssets.h"
#include "Render/Scene/Material.h"
#include "Render/Scene/Mesh.h"
#include "Render/Shaders/ShaderComposer.h"

#include <creation/material/material_compiler.h>
#include <creation/material/material_nodes.h>

#include <algorithm>
#include <atomic>
#include <iostream>
#include <string>

using namespace juce::gl;
namespace ns = ce::node_system;

namespace
{
constexpr int viewSize = 128;

struct Rgb { int r = 0, g = 0, b = 0; };

juce::File OutputDirectory()
{
    return juce::File(CE_SMOKE_OUTPUT_DIR).getChildFile("layered_material_smoke");
}

bool WriteImage(const juce::File& file, int width, int height, const std::function<juce::Colour(int, int)>& pixel)
{
    juce::Image image(juce::Image::ARGB, width, height, true);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) image.setPixelAt(x, y, pixel(x, y));
    file.deleteFile();
    juce::FileOutputStream stream(file);
    return stream.openedOk() && juce::PNGImageFormat().writeImageToStream(image, stream);
}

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

// baseColor <- `nodeType` with `layers` (or nothing for a constant colour); returns the compiled graph.
ce::material::MaterialCompileResult Compile(const ns::NodeTypeRegistry& registry, const std::string& nodeType, const std::string& layers, float scale)
{
    ns::Graph graph("LayeredMaterialRenderSmoke");
    std::string error;
    auto* node = ns::AddRegisteredNode(graph, registry, nodeType, &error);
    auto* output = ns::AddRegisteredNode(graph, registry, "material.surface.output", &error);
    if (node == nullptr || output == nullptr) return {};
    if (nodeType == "material.constant.color") SetDefault(*node, "value", ns::Vec3Default{0.2f, 0.6f, 0.9f});
    if (!layers.empty()) SetDefault(*node, "layers", layers);
    if (nodeType == "material.texture.triplanar") SetDefault(*node, "scale", scale);
    if (nodeType == "material.texture.layersample" && scale >= 0.0f) SetDefault(*node, "layer", 0.0f); // fixed layer: the control
    if (!graph.Connect(node->Id(), node->Outputs().front().id, output->Id(), InputPin(*output, "baseColor")).has_value()) return {};
    return ce::material::CompileMaterialGraph(graph, registry);
}

// baseColor <- a constant colour; normal <- Normal Map fed by a constant colour (a flat tangent-space map unless `encoded` says otherwise).
float gSunDirection[3] = {0.0f, 0.0f, -1.0f};   // the direction the light travels
bool gVaryingUv = false;   // BuildQuad gives the quad UVs that change across it (a normal map needs a UV gradient for its tangent frame)

bool gFlipGreen = false;   // the Normal Map node's flipGreen option for CompileWithNormalMap
std::string gConvention;    // the Normal Map node's convention option ("", auto, directx, opengl)

ce::material::MaterialCompileResult CompileWithNormalMap(const ns::NodeTypeRegistry& registry, ns::Vec3Default encodedColour = ns::Vec3Default{0.5f, 0.5f, 1.0f})
{
    ns::Graph graph("NormalMapSmoke");
    std::string error;
    auto* colour = ns::AddRegisteredNode(graph, registry, "material.constant.color", &error);
    auto* encoded = ns::AddRegisteredNode(graph, registry, "material.constant.color", &error);
    auto* normalMap = ns::AddRegisteredNode(graph, registry, "material.normalmap", &error);
    auto* output = ns::AddRegisteredNode(graph, registry, "material.surface.output", &error);
    if (colour == nullptr || encoded == nullptr || normalMap == nullptr || output == nullptr) return {};
    SetDefault(*colour, "value", ns::Vec3Default{0.2f, 0.6f, 0.9f});
    SetDefault(*encoded, "value", encodedColour);
    if (gFlipGreen) SetDefault(*normalMap, "flipGreen", true);
    if (!gConvention.empty()) SetDefault(*normalMap, "convention", std::string(gConvention));
    if (!graph.Connect(colour->Id(), colour->Outputs().front().id, output->Id(), InputPin(*output, "baseColor")).has_value()) return {};
    if (!graph.Connect(encoded->Id(), encoded->Outputs().front().id, normalMap->Id(), InputPin(*normalMap, "value")).has_value()) return {};
    if (!graph.Connect(normalMap->Id(), normalMap->Outputs().front().id, output->Id(), InputPin(*output, "normal")).has_value()) return {};
    return ce::material::CompileMaterialGraph(graph, registry);
}

// One Texture Sample read by three component masks (a normal map's channels), joined into the base colour.
ce::material::MaterialCompileResult CompileSampleReadThreeTimes(const ns::NodeTypeRegistry& registry)
{
    ns::Graph graph("SingleSampleSmoke");
    std::string error;
    auto* sample = ns::AddRegisteredNode(graph, registry, "material.texture.sample2d", &error);
    auto* append = ns::AddRegisteredNode(graph, registry, "material.append", &error);
    auto* output = ns::AddRegisteredNode(graph, registry, "material.surface.output", &error);
    if (sample == nullptr || append == nullptr || output == nullptr) return {};
    SetDefault(*sample, "texture", std::string("single-sample.png"));
    const char* channels[3] = { "r", "g", "b" };
    const char* pins[3] = { "x", "y", "z" };
    for (int i = 0; i < 3; ++i) {
        auto* mask = ns::AddRegisteredNode(graph, registry, "material.componentmask", &error);
        if (mask == nullptr) return {};
        SetDefault(*mask, "channel", std::string(channels[i]));
        if (!graph.Connect(sample->Id(), sample->Outputs().front().id, mask->Id(), InputPin(*mask, "value")).has_value()) return {};
        if (!graph.Connect(mask->Id(), mask->Outputs().front().id, append->Id(), InputPin(*append, pins[i])).has_value()) return {};
    }
    if (!graph.Connect(append->Id(), append->Outputs().front().id, output->Id(), InputPin(*output, "baseColor")).has_value()) return {};
    return ce::material::CompileMaterialGraph(graph, registry);
}

// A quad in the XY plane facing +Z. Four columns of vertices; the left two carry layer 0, the right two layer 1,
// so the middle triangles blend. `blend` false leaves every vertex without material data.
void BuildQuad(bool blend, std::vector<ce::Vertex>& vertices, std::vector<GLuint>& indices)
{
    const float xs[4] = {-1.0f, -0.2f, 0.2f, 1.0f};
    for (int row = 0; row < 2; ++row)
        for (int column = 0; column < 4; ++column) {
            ce::Vertex vertex{};
            vertex.position[0] = xs[column];
            vertex.position[1] = row == 0 ? -1.0f : 1.0f;
            vertex.normal[2] = 1.0f;
            vertex.uv[0] = vertex.uv[1] = 0.1f; // no usable UVs
            if (gVaryingUv) { vertex.uv[0] = 0.5f * (vertex.position[0] + 1.0f); vertex.uv[1] = 0.5f * (vertex.position[1] + 1.0f); }
            if (blend) {
                vertex.materialIds[0] = column < 2 ? 0.0f : 1.0f;
                vertex.materialWeights[0] = 1.0f;
            }
            vertices.push_back(vertex);
        }
    for (GLuint column = 0; column < 3; ++column) {
        const GLuint a = column, b = column + 1, c = 4 + column + 1, d = 4 + column;
        indices.insert(indices.end(), {a, b, c, a, c, d});
    }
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

    std::vector<Rgb> Render(ce::Material& material, bool blend)
    {
        std::vector<ce::Vertex> vertices;
        std::vector<GLuint> indices;
        BuildQuad(blend, vertices, indices);
        ce::Mesh mesh;
        mesh.Upload(vertices, indices);

        glBindFramebuffer(GL_FRAMEBUFFER, context_.getFrameBufferID());
        glViewport(0, 0, viewSize, viewSize);
        glEnable(GL_DEPTH_TEST);
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

        auto* program = material.Resolve(*composer_, context_, false);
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
        int unit = 0;
        for (const auto& [name, layerSet] : material.layerBindings) {
            layerSet->Bind(static_cast<unsigned>(unit));
            program->setUniform(name.c_str(), unit++);
        }
        program->setUniform("uSunLight.direction", gSunDirection[0], gSunDirection[1], gSunDirection[2]);
        program->setUniform("uSunLight.color", 1.0f, 1.0f, 1.0f);
        program->setUniform("uSunLight.intensity", 3.0f);
        program->setUniform("uPointLightCount", 0);
        mesh.Draw();
        glFinish();

        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(viewSize) * viewSize * 4);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, viewSize, viewSize, GL_RGBA, GL_UNSIGNED_BYTE, bytes.data());
        std::vector<Rgb> pixels(static_cast<std::size_t>(viewSize) * viewSize);
        for (std::size_t i = 0; i < pixels.size(); ++i) pixels[i] = {bytes[i * 4], bytes[i * 4 + 1], bytes[i * 4 + 2]};
        return pixels;
    }

    static Rgb At(const std::vector<Rgb>& pixels, int x, int y) { return pixels.empty() ? Rgb{} : pixels[static_cast<std::size_t>(y) * viewSize + x]; }

    // Lightest and darkest red value over the central block.
    static std::pair<int, int> Range(const std::vector<Rgb>& pixels)
    {
        int low = 255, high = 0;
        for (int y = 32; y < 96; ++y)
            for (int x = 32; x < 96; ++x) { low = std::min(low, At(pixels, x, y).r); high = std::max(high, At(pixels, x, y).r); }
        return {low, high};
    }

    void Run()
    {
        composer_ = std::make_unique<ce::ShaderComposer>(juce::File(CE_SHADER_SOURCE_DIR));
        const auto directory = OutputDirectory();
        directory.createDirectory();
        // Different sizes on purpose: the layer set resamples later layers to the first one's size.
        const auto red = directory.getChildFile("red.png"), green = directory.getChildFile("green.png"), checker = directory.getChildFile("checker.png");
        Expect(WriteImage(red, 8, 8, [](int, int) { return juce::Colour(230, 20, 20); })
                   && WriteImage(green, 16, 16, [](int, int) { return juce::Colour(20, 230, 20); })
                   && WriteImage(checker, 64, 64, [](int x, int y) { return ((x / 32) + (y / 32)) % 2 == 0 ? juce::Colour(240, 240, 240) : juce::Colour(16, 16, 16); }),
               "the test images were written");

        ns::NodeTypeRegistry registry;
        ce::material::RegisterMaterialNodes(registry);
        // The project: three texture assets whose payloads are the files above.
        auto catalog = std::make_shared<creation::assets::AssetCatalog>();
        std::map<juce::String, juce::File> payloads;
        for (const auto& [id, file] : {std::pair<const char*, juce::File>{"red", red}, {"green", green}, {"checker", checker}}) {
            creation::assets::AssetDescriptor texture;
            texture.id = id;
            texture.versionId = juce::String(id) + "-v1";
            texture.displayName = id;
            texture.kind = creation::assets::AssetKind::texture;
            texture.logicalPath = juce::String("textures/") + id + ".png";
            catalog->assets.add(texture);
            payloads[texture.logicalPath] = file;
        }
        ce::assets::GameResources resources;
        resources.catalog = catalog;
        resources.read = [payloads](const juce::String& key, juce::MemoryBlock& data) {
            const auto found = payloads.find(key);
            return found != payloads.end() && found->second.loadFileAsData(data);
        };
        resources.entries = [payloads] {
            juce::StringArray names;
            for (const auto& [key, file] : payloads) { (void)file; names.add(key); }
            return names;
        };
        const auto makeMaterial = [&](const ce::material::MaterialCompileResult& compiled) {
            auto material = std::make_unique<ce::Material>();
            if (!compiled.ok) { Fail("a test material graph did not compile"); return material; }
            material->compiledMaterialSource = juce::String(compiled.source.declarations) + "\n" + juce::String(compiled.source.evaluateFunction)
                                             + "\n" + juce::String(compiled.source.vertexFunction);
            for (const auto& set : compiled.source.layerSets) {
                std::vector<juce::MemoryBlock> images;
                std::vector<juce::String> names;
                for (const auto& reference : set.paths) {
                    const auto resolved = ce::material::ResolveTextureReference(resources, reference);
                    juce::MemoryBlock bytes;
                    std::string error;
                    Expect(ce::material::ReadTexture(resources, resolved, bytes, error), "the layer's texture asset resolved and was read: " + error);
                    images.push_back(std::move(bytes));
                    names.push_back(juce::String(reference));
                }
                auto array = std::make_shared<ce::gl::Texture2DArray>();
                Expect(array->LoadFromMemory(images, names) && array->LayerCount() == static_cast<int>(images.size()), "the layer set loaded from its texture assets");
                material->layerBindings[set.uniformName] = array;
            }
            return material;
        };

        // 1. Per-vertex blend: red on the left, green on the right, both in the middle.
        {
            const std::string layers = "asset:red-v1;asset:green-v1";
            auto material = makeMaterial(Compile(registry, "material.texture.layersample", layers, -1.0f));
            const auto pixels = Render(*material, true);
            const auto left = At(pixels, 16, 64), middle = At(pixels, 64, 64), right = At(pixels, 112, 64);
            std::cout << "blend: left(" << left.r << "," << left.g << ") middle(" << middle.r << "," << middle.g << ") right(" << right.r << "," << right.g << ")\n";
            // Lighting and tonemapping compress the channels, so compare differences rather than ratios.
            Expect(left.r > left.g + 40, "the left of the quad shows layer 0 (red)");
            Expect(right.g > right.r + 40, "the right of the quad shows layer 1 (green)");
            Expect(std::abs(middle.r - middle.g) < 20 && middle.r > 60, "the middle blends both layers evenly");
            Expect(left.r > middle.r && right.g > middle.g, "the blend is monotonic across the transition");
        }

        // 2. Triplanar on a surface whose UVs are constant, against an ordinary sample of the same texture.
        {
            auto triplanar = makeMaterial(Compile(registry, "material.texture.triplanar", "asset:checker-v1", 2.0f));
            const auto projected = Range(Render(*triplanar, false));
            auto control = makeMaterial(Compile(registry, "material.texture.layersample", "asset:checker-v1", 0.0f));
            const auto flat = Range(Render(*control, false));
            std::cout << "triplanar range " << projected.first << ".." << projected.second << ", UV control range " << flat.first << ".." << flat.second << "\n";
            Expect(projected.second - projected.first > 60, "triplanar projection shows the pattern without UVs");
            Expect(flat.second - flat.first < 6, "the same texture sampled by constant UVs is flat");
        }

        // 4. Normal Map node: the generated shader builds and links, and a flat map leaves the lit colour as it was.
        {
            auto flatNormal = makeMaterial(CompileWithNormalMap(registry));
            const auto mapped = At(Render(*flatNormal, false), 64, 64);
            auto plain = makeMaterial(Compile(registry, "material.constant.color", "", 0.0f));
            const auto control = At(Render(*plain, false), 64, 64);
            std::cout << "flat normal map: " << mapped.r << "," << mapped.g << "," << mapped.b << " control " << control.r << "," << control.g << "," << control.b << "\n";
            Expect(std::abs(mapped.r - control.r) < 3 && std::abs(mapped.g - control.g) < 3 && std::abs(mapped.b - control.b) < 3 && mapped.b > 40,
                   "a flat Normal Map leaves the surface lit as without one");
        }

        // 4b. With real UVs the tangent frame exists: a map tilted away from the surface turns the normal away from the sun.
        {
            gVaryingUv = true;
            auto flat = makeMaterial(CompileWithNormalMap(registry));
            const auto flatPixel = At(Render(*flat, false), 64, 64);
            auto tilted = makeMaterial(CompileWithNormalMap(registry, ns::Vec3Default{0.95f, 0.5f, 0.55f}));
            const auto tiltedPixel = At(Render(*tilted, false), 64, 64);
            gVaryingUv = false;
            std::cout << "normal map tilted: " << tiltedPixel.g << " vs flat " << flatPixel.g << "\n";
            Expect(tiltedPixel.g + 25 < flatPixel.g, "a tilted tangent-space normal changes the lighting through the derived tangent frame");
        }

        // 4c. Green-channel convention (docs/NORMAL_MAP_CONVENTION.md): green is +Y up, toward increasing V (OpenGL). The quad's V
        // rises with world +Y and the sun is above and in front of it, so a map tilted toward +green must light brighter than one
        // tilted toward -green, and the DirectX option (flipGreen) must swap the two.
        {
            gVaryingUv = true;
            gSunDirection[0] = 0.0f; gSunDirection[1] = -0.5f; gSunDirection[2] = -0.866f;
            auto up = makeMaterial(CompileWithNormalMap(registry, ns::Vec3Default{0.5f, 0.95f, 0.6f}));
            const auto brightUp = At(Render(*up, false), 64, 64);
            auto down = makeMaterial(CompileWithNormalMap(registry, ns::Vec3Default{0.5f, 0.05f, 0.6f}));
            const auto brightDown = At(Render(*down, false), 64, 64);
            gFlipGreen = true;
            auto flipped = makeMaterial(CompileWithNormalMap(registry, ns::Vec3Default{0.5f, 0.95f, 0.6f}));
            const auto brightFlipped = At(Render(*flipped, false), 64, 64);
            gFlipGreen = false;
            // Convention automation: the same -green map declared DirectX (the pin an auto-tagged texture resolves to) reads as +Y,
            // an explicit flipGreen on top of it inverts once not twice, and convention=opengl leaves the map alone.
            gConvention = "directx";
            auto declaredDirectX = makeMaterial(CompileWithNormalMap(registry, ns::Vec3Default{0.5f, 0.05f, 0.6f}));
            const auto brightDeclared = At(Render(*declaredDirectX, false), 64, 64);
            gFlipGreen = true;
            auto declaredAndFlipped = makeMaterial(CompileWithNormalMap(registry, ns::Vec3Default{0.5f, 0.05f, 0.6f}));
            const auto brightDouble = At(Render(*declaredAndFlipped, false), 64, 64);
            gFlipGreen = false;
            gConvention = "opengl";
            auto overridden = makeMaterial(CompileWithNormalMap(registry, ns::Vec3Default{0.5f, 0.05f, 0.6f}));
            const auto brightOverridden = At(Render(*overridden, false), 64, 64);
            gConvention.clear();
            gSunDirection[0] = 0.0f; gSunDirection[1] = 0.0f; gSunDirection[2] = -1.0f;
            gVaryingUv = false;
            std::cout << "DirectX -Y map corrected " << brightDeclared.g << ", with flipGreen too " << brightDouble.g << ", opengl override " << brightOverridden.g << "\n";
            Expect(std::abs(brightDeclared.g - brightUp.g) < 6, "a DirectX-convention map is corrected to the same lighting as the OpenGL +Y map");
            Expect(std::abs(brightDouble.g - brightDeclared.g) < 6, "DirectX convention plus flipGreen inverts once, never twice");
            Expect(std::abs(brightOverridden.g - brightDown.g) < 6, "convention=opengl leaves the map uncorrected");
            std::cout << "green +Y " << brightUp.g << ", green -Y " << brightDown.g << ", +Y with flipGreen " << brightFlipped.g << "\n";
            Expect(brightUp.g > brightDown.g + 20, "a map tilted toward +green (up, increasing V) lights brighter with the sun above: OpenGL convention");
            Expect(std::abs(brightFlipped.g - brightDown.g) < 6, "flipGreen turns a +green map into the DirectX reading (same as a -green map)");
        }

        // 5. One fetch per Texture Sample node, however many nodes read it.
        {
            const auto compiled = CompileSampleReadThreeTimes(registry);
            Expect(compiled.ok, "a sample read by three masks compiles");
            std::size_t fetches = 0;
            for (auto at = compiled.source.evaluateFunction.find("texture("); at != std::string::npos; at = compiled.source.evaluateFunction.find("texture(", at + 1)) ++fetches;
            Expect(fetches == 1, "a Texture Sample is fetched once (" + std::to_string(fetches) + " fetches generated)");
        }

        // 3. Existing materials are unaffected.
        {
            auto constant = makeMaterial(Compile(registry, "material.constant.color", "", 0.0f));
            const auto pixel = At(Render(*constant, false), 64, 64);
            std::cout << "compiled constant colour: " << pixel.r << "," << pixel.g << "," << pixel.b << "\n";
            Expect(pixel.b > pixel.g && pixel.g > pixel.r && pixel.b > 40, "a compiled constant-colour material still renders");

            ce::Material fixedPath; // the fixed albedo/metallic/roughness path
            const auto fixedPixel = At(Render(fixedPath, false), 64, 64);
            std::cout << "fixed PBR path: " << fixedPixel.r << "," << fixedPixel.g << "," << fixedPixel.b << "\n";
            Expect(fixedPixel.r > fixedPixel.g + 20 && fixedPixel.g > 40, "the fixed material path still renders on geometry without blend data");
        }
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
    if (harness.failures == 0) std::cout << "layered material render smoke passed\n";
    return harness.failures == 0 ? 0 : 1;
}
