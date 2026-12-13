#include "Render/ShadowRenderer.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <string>

#include "Render/Shaders/ShaderComposer.h"

using namespace juce::gl;

namespace ce {

namespace {
using Matrix = ShadowRenderer::Matrix;
using Vec = juce::Vector3D<float>;

Matrix Multiply(const Matrix& a, const Matrix& b)   // a * b, column-major
{
    Matrix r{};
    for (int c = 0; c < 4; ++c)
        for (int row = 0; row < 4; ++row) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) sum += a[static_cast<std::size_t>(k * 4 + row)] * b[static_cast<std::size_t>(c * 4 + k)];
            r[static_cast<std::size_t>(c * 4 + row)] = sum;
        }
    return r;
}

Matrix LookAt(Vec eye, Vec target, Vec up)
{
    const auto f = (target - eye).normalised();
    if (std::abs(f * up) > 0.99f) up = std::abs(f.x) < 0.9f ? Vec{ 1, 0, 0 } : Vec{ 0, 0, 1 };
    const auto s = (f ^ up).normalised();
    const auto u = s ^ f;
    return { s.x, u.x, -f.x, 0, s.y, u.y, -f.y, 0, s.z, u.z, -f.z, 0, -(s * eye), -(u * eye), f * eye, 1 };
}

Matrix Orthographic(float r, float nearPlane, float farPlane)   // symmetric box of half-size r
{
    return { 1 / r, 0, 0, 0, 0, 1 / r, 0, 0, 0, 0, -2 / (farPlane - nearPlane), 0, 0, 0, -(farPlane + nearPlane) / (farPlane - nearPlane), 1 };
}

Matrix Perspective(float fovY, float nearPlane, float farPlane)   // square
{
    const float f = 1.0f / std::tan(fovY * 0.5f);
    return { f, 0, 0, 0, 0, f, 0, 0, 0, 0, (farPlane + nearPlane) / (nearPlane - farPlane), -1, 0, 0, 2 * farPlane * nearPlane / (nearPlane - farPlane), 0 };
}

void AllocateArray(unsigned int texture, int resolution, int layers)
{
    glBindTexture(GL_TEXTURE_2D_ARRAY, texture);
    glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_DEPTH_COMPONENT32F, resolution, resolution, layers, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_BORDER);
    const float border[] = { 1.0f, 1.0f, 1.0f, 1.0f };   // outside the map: lit
    glTexParameterfv(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_BORDER_COLOR, border);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
    glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
}

const juce::String& IndexedName(const char* base, int index)
{
    static std::map<std::pair<std::string, int>, juce::String> names;   // render thread only
    auto& name = names[{ base, index }];
    if (name.isEmpty()) name = juce::String(base) + "[" + juce::String(index) + "]";
    return name;
}
} // namespace

void ShadowRenderer::Ensure(const Settings& settings)
{
    if (framebuffer_ == 0) glGenFramebuffers(1, &framebuffer_);
    if (sunMaps_ == 0) glGenTextures(1, &sunMaps_);
    if (spotMaps_ == 0) glGenTextures(1, &spotMaps_);
    const int sun = std::clamp(settings.sunResolution, 256, 8192), spot = std::clamp(settings.spotResolution, 256, 4096);
    if (sun != sunResolution_) { AllocateArray(sunMaps_, sun, kCascades); sunResolution_ = sun; }
    if (spot != spotResolution_) { AllocateArray(spotMaps_, spot, kMaxSpotShadows); spotResolution_ = spot; }
}

juce::OpenGLShaderProgram* ShadowRenderer::DepthProgram(ShaderComposer& composer, const juce::OpenGLContext& context, bool skinned, bool textured)
{
    auto& slot = depthPrograms_[static_cast<std::size_t>((skinned ? 1 : 0) + (textured ? 2 : 0))];
    if (slot == nullptr) {
        std::vector<juce::String> defines;
        if (skinned) defines.push_back("USE_SKINNING");
        if (textured) defines.push_back("USE_ALBEDO_TEXTURE");
        slot = composer.GetProgram(context, "programs/shadow_depth.vert", "programs/shadow_depth.frag", defines);
    }
    return slot;
}

ShadowRenderer::Frame ShadowRenderer::Render(ShaderComposer& composer, const juce::OpenGLContext& context, const Settings& settings,
                                             const Camera& camera, juce::Vector3D<float> sunDirection, float sunIntensity,
                                             std::vector<LocalLight>& lights, const std::function<int(const DepthPass&)>& drawCasters)
{
    Frame frame;
    for (auto& light : lights) light.shadowIndex = -1;
    Ensure(settings);
    if (!settings.enabled) return frame;
    const auto start = std::chrono::steady_clock::now();

    GLint previousFramebuffer = 0, previousViewport[4] = {};
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previousFramebuffer);
    glGetIntegerv(GL_VIEWPORT, previousViewport);
    const GLboolean culling = glIsEnabled(GL_CULL_FACE);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer_);
    glDrawBuffer(GL_NONE);
    glReadBuffer(GL_NONE);
    glDisable(GL_CULL_FACE);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(2.0f, 4.0f);
    glDepthMask(GL_TRUE);

    const auto program = [&](bool skinned, bool textured) { return DepthProgram(composer, context, skinned, textured); };
    const auto drawLayer = [&](unsigned int texture, int layer, int resolution, const Matrix& viewProjection) {
        glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, texture, 0, layer);
        glViewport(0, 0, resolution, resolution);
        glClear(GL_DEPTH_BUFFER_BIT);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) return false;
        frame.casterDraws += drawCasters(DepthPass{ viewProjection, program });
        return true;
    };

    // The sun: when it is above the horizon and lit.
    const auto toSun = -sunDirection.normalised();
    if (sunIntensity > 0.0f && toSun.y > 0.02f) {
        const auto& view = camera.ViewMatrix().mat;
        const auto& projection = camera.ProjectionMatrix().mat;
        const Vec eye = camera.Position();
        const Vec right{ view[0], view[4], view[8] }, up{ view[1], view[5], view[9] }, forward{ -view[2], -view[6], -view[10] };
        // Slice half-extents per metre of depth, from the projection (exact for a symmetric frustum, close for a VR eye's).
        const float perMetreX = projection[0] != 0.0f ? 1.0f / projection[0] : 1.0f;
        const float perMetreY = projection[5] != 0.0f ? 1.0f / projection[5] : 1.0f;
        const float nearDepth = 0.1f, farDepth = std::max(5.0f, settings.sunDistance);
        float sliceStart = nearDepth;
        frame.sun = true;
        for (int c = 0; c < kCascades; ++c) {
            // Practical split: between even and logarithmic spacing, so near cascades stay sharp.
            const float t = static_cast<float>(c + 1) / kCascades;
            const float logarithmic = nearDepth * std::pow(farDepth / nearDepth, t);
            const float even = nearDepth + (farDepth - nearDepth) * t;
            const float sliceEnd = 0.7f * logarithmic + 0.3f * even;
            // The slice's bounding sphere, rounded up so its size does not flicker as the view turns.
            Vec centre{};
            Vec corners[8];
            int n = 0;
            for (const float depth : { sliceStart, sliceEnd })
                for (const float sx : { -1.0f, 1.0f })
                    for (const float sy : { -1.0f, 1.0f }) corners[n++] = eye + forward * depth + right * (sx * depth * perMetreX) + up * (sy * depth * perMetreY);
            for (const auto& corner : corners) centre += corner;
            centre = centre * (1.0f / 8.0f);
            float radius = 0.0f;
            for (const auto& corner : corners) radius = std::max(radius, (corner - centre).length());
            radius = std::ceil(radius * 4.0f) / 4.0f;
            // Casters up to 100 m beyond the slice towards the sun still shadow it.
            const float reach = radius + 100.0f;
            const auto lightView = LookAt(centre + toSun * reach, centre, Vec{ 0, 1, 0 });
            auto lightProjection = Orthographic(radius, 0.0f, reach + radius);
            // Snap to whole texels: project the world origin and move the map by the fraction of a texel it falls off.
            const auto viewProjection = Multiply(lightProjection, lightView);
            const float half = static_cast<float>(sunResolution_) * 0.5f;
            const float ox = viewProjection[12] * half, oy = viewProjection[13] * half;
            lightProjection[12] += (std::round(ox) - ox) / half;
            lightProjection[13] += (std::round(oy) - oy) / half;
            frame.sunMatrices[static_cast<std::size_t>(c)] = Multiply(lightProjection, lightView);
            frame.cascadeEnds[static_cast<std::size_t>(c)] = sliceEnd;
            drawLayer(sunMaps_, c, sunResolution_, frame.sunMatrices[static_cast<std::size_t>(c)]);
            sliceStart = sliceEnd;
        }
    }

    // Spot lights that ask for shadows, best-ranked first.
    for (auto& light : lights) {
        if (frame.spotCount >= kMaxSpotShadows) break;
        if (!light.castsShadows || light.cosOuter < -1.0f) continue;
        const float outer = std::acos(std::clamp(light.cosOuter, -1.0f, 1.0f));
        const float farPlane = light.range > 0.0f ? light.range : 50.0f;
        const auto viewProjection = Multiply(Perspective(std::min(2.0f * outer + 0.05f, 3.0f), 0.05f, farPlane),
                                             LookAt(light.position, light.position + light.direction, Vec{ 0, 1, 0 }));
        frame.spotMatrices[static_cast<std::size_t>(frame.spotCount)] = viewProjection;
        light.shadowIndex = frame.spotCount;
        drawLayer(spotMaps_, frame.spotCount, spotResolution_, viewProjection);
        ++frame.spotCount;
    }

    glDisable(GL_POLYGON_OFFSET_FILL);
    if (culling) glEnable(GL_CULL_FACE);
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(previousFramebuffer));
    glViewport(previousViewport[0], previousViewport[1], previousViewport[2], previousViewport[3]);
    frame.milliseconds = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count();
    return frame;
}

void ShadowRenderer::Bind(juce::OpenGLShaderProgram& program, const Frame& frame, const Camera& camera) const
{
    glActiveTexture(GL_TEXTURE0 + kSunUnit);
    glBindTexture(GL_TEXTURE_2D_ARRAY, sunMaps_);
    glActiveTexture(GL_TEXTURE0 + kSpotUnit);
    glBindTexture(GL_TEXTURE_2D_ARRAY, spotMaps_);
    glActiveTexture(GL_TEXTURE0);
    program.setUniform("uSunShadowMap", kSunUnit);
    program.setUniform("uSpotShadowMap", kSpotUnit);
    program.setUniform("uSunShadows", frame.sun ? 1 : 0);
    program.setUniform("uSunShadowTexel", sunResolution_ > 0 ? 1.0f / static_cast<float>(sunResolution_) : 0.0f);
    program.setUniform("uSpotShadowTexel", spotResolution_ > 0 ? 1.0f / static_cast<float>(spotResolution_) : 0.0f);
    const auto& view = camera.ViewMatrix().mat;
    program.setUniform("uCameraForward", -view[2], -view[6], -view[10]);
    if (frame.sun) {
        for (int c = 0; c < kCascades; ++c)
            program.setUniformMat4(IndexedName("uSunShadowMatrices", c).toRawUTF8(), frame.sunMatrices[static_cast<std::size_t>(c)].data(), 1, GL_FALSE);
        program.setUniform("uCascadeEnds", frame.cascadeEnds[0], frame.cascadeEnds[1], frame.cascadeEnds[2]);
    }
    for (int s = 0; s < frame.spotCount; ++s)
        program.setUniformMat4(IndexedName("uSpotShadowMatrices", s).toRawUTF8(), frame.spotMatrices[static_cast<std::size_t>(s)].data(), 1, GL_FALSE);
}

void ShadowRenderer::Release()
{
    if (framebuffer_ != 0) glDeleteFramebuffers(1, &framebuffer_);
    if (sunMaps_ != 0) glDeleteTextures(1, &sunMaps_);
    if (spotMaps_ != 0) glDeleteTextures(1, &spotMaps_);
    framebuffer_ = sunMaps_ = spotMaps_ = 0;
    sunResolution_ = spotResolution_ = 0;
    depthPrograms_ = {};   // owned by the composer, which dies with the context
}

} // namespace ce
