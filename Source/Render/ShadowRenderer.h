#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <functional>
#include <vector>

#include <JuceHeader.h>

#include "Render/Scene/Camera.h"
#include "Render/Scene/Light.h"

namespace ce {

class ShaderComposer;

// Real-time shadows: cascaded shadow maps for the sun and one perspective shadow map per shadow-casting spot light.
//
// Each frame, Render() places the sun's cascades around the camera's view (each cascade a bounding sphere of a slice of
// the view frustum, snapped to whole shadow texels so shadows do not shimmer as the camera moves), picks up to
// kMaxSpotShadows spot lights that ask for shadows (LocalLight::castsShadows, in the order they were ranked), gives each its
// shadowIndex, and draws the depth of every shadow caster into the maps through the caller's drawCasters. Bind() then
// hands the maps and their matrices to a lit program: library/shadows.glsl reads them.
//
// Depth maps are GL_DEPTH_COMPONENT32F texture arrays with comparison sampling (sampler2DArrayShadow), filtered with a
// 3x3 percentage-closer kernel in the shader. Casters are drawn without face culling, so a one-sided pane casts from
// either side, with a polygon offset plus a normal offset in the shader against acne.
class ShadowRenderer final {
public:
    static constexpr int kCascades = 3;
    static constexpr int kMaxSpotShadows = 4;
    static constexpr int kMaxPointShadows = 2;
    static constexpr int kPointShadowIndexBase = 100; // LocalLight.shadowIndex >= 100 selects omnidirectional point shadow (index - 100)
    static constexpr int kPointUnit0 = 12;            // texture units 12 & 13 hold omnidirectional point-light shadow cubemaps
    static constexpr int kPointUnit1 = 13;
    static constexpr int kSunUnit = 14;               // texture units the maps are bound to; material textures count up from 0
    static constexpr int kSpotUnit = 15;

    struct Settings {
        bool enabled = true;
        int sunResolution = 2048;
        int spotResolution = 1024;
        int pointResolution = 512;
        float sunDistance = 60.0f;   // metres from the camera the sun's shadows reach
    };

    using Matrix = std::array<float, 16>;   // column-major, as GL takes it

    // What a caster draw needs: the light's view-projection, and the depth program for a variant.
    struct DepthPass {
        const Matrix& viewProjection;
        std::function<juce::OpenGLShaderProgram*(bool skinned, bool masked, bool textured)> program;   // masked: cuts holes by alpha (textured implies masked)
        bool isPoint = false;
        juce::Vector3D<float> lightPos{};
        float lightFar = 50.0f;
    };

    struct Frame {
        bool sun = false;
        std::array<Matrix, kCascades> sunMatrices{};
        std::array<float, kCascades> cascadeEnds{};   // view depth where each cascade ends
        int spotCount = 0;
        std::array<Matrix, kMaxSpotShadows> spotMatrices{};
        int pointCount = 0;
        std::array<juce::Vector3D<float>, kMaxPointShadows> pointPositions{};
        std::array<float, kMaxPointShadows> pointRanges{};
        float milliseconds = 0.0f;                    // CPU time of the depth passes
        int casterDraws = 0;
        int layersDrawn = 0;      // shadow map layers redrawn this frame
        int layersReused = 0;     // layers whose light matrix and casters were unchanged, so last frame's depth was kept
    };

    // `casterSignature` (non-zero) identifies everything the casters' depth depends on besides the light: a layer drawn last frame
    // with the same light matrix and signature is kept as it is. Zero redraws every layer.
    // Draws this frame's shadow maps. `lights` are the frame's ranked lights; shadow-casting spots get a shadowIndex.
    // Restores the framebuffer and viewport that were bound on entry.
    Frame Render(ShaderComposer& composer, const juce::OpenGLContext& context, const Settings& settings, const Camera& camera,
                 juce::Vector3D<float> sunDirection, float sunIntensity, std::vector<LocalLight>& lights,
                 const std::function<int(const DepthPass&)>& drawCasters, std::uint64_t casterSignature = 0);

    // Binds the maps to kSunUnit / kSpotUnit and sets the shadow uniforms of a lit program (pbr_lit, material_host).
    void Bind(juce::OpenGLShaderProgram& program, const Frame& frame, const Camera& camera) const;

    // Deletes the GL objects; call with the context current, before it closes.
    void Release();

private:
    void Ensure(const Settings& settings);
    // layer (texture, index) -> hash of the light matrix and caster signature it was last drawn with
    std::map<std::pair<unsigned int, int>, std::uint64_t> layerKeys_;
    juce::OpenGLShaderProgram* DepthProgram(ShaderComposer& composer, const juce::OpenGLContext& context, bool skinned, bool masked, bool textured);
    juce::OpenGLShaderProgram* PointDepthProgram(ShaderComposer& composer, const juce::OpenGLContext& context, bool skinned, bool masked, bool textured);

    unsigned int framebuffer_ = 0, sunMaps_ = 0, spotMaps_ = 0;
    std::array<unsigned int, kMaxPointShadows> pointMaps_{};
    int sunResolution_ = 0, spotResolution_ = 0, pointResolution_ = 0;
    std::array<juce::OpenGLShaderProgram*, 8> depthPrograms_{};
    std::array<juce::OpenGLShaderProgram*, 8> pointDepthPrograms_{};
};

} // namespace ce
