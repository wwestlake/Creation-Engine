#pragma once

#include <JuceHeader.h>

namespace ce {

// Plain editable light data — mirrors the DirectionalLight/PointLight
// GLSL structs in Source/Render/Shaders/library/lighting.glsl field for
// field, so uploading one to the shader is a direct copy, no translation.
struct DirectionalLight {
    juce::Vector3D<float> direction{ -0.4f, -1.0f, -0.3f };
    juce::Vector3D<float> color{ 1.0f, 0.97f, 0.9f };
    float intensity = 3.0f;
};

struct PointLight {
    juce::Vector3D<float> position{ 2.0f, 1.5f, 2.0f };
    juce::Vector3D<float> color{ 0.3f, 0.5f, 1.0f };
    float intensity = 8.0f;
};

// One light as the shaders take it: the editor's point lights and the scene's light entities (scene::LightSource) both
// become these, and the nearest, brightest kMaxLocalLights of them are drawn each frame. Mirrors LocalLight in
// library/lighting.glsl.
struct LocalLight {
    juce::Vector3D<float> position;
    juce::Vector3D<float> direction{ 0.0f, 0.0f, -1.0f };   // spot only: where the cone points
    juce::Vector3D<float> color{ 1.0f, 1.0f, 1.0f };
    float intensity = 1.0f;
    float range = 0.0f;       // 0: no cut-off, plain inverse-square falloff
    float cosInner = -2.0f;   // spot: cos of the full-brightness half-angle
    float cosOuter = -2.0f;   // spot: cos of the outer half-angle; below -1 means a point light
    bool castsShadows = false;
    int shadowIndex = -1;     // its spot shadow map (ShadowRenderer), or -1
};

// Matches CE_MAX_LOCAL_LIGHTS in library/lighting.glsl.
constexpr int kMaxLocalLights = 16;

// Matches CE_MAX_POINT_LIGHTS in programs/pbr_lit.frag — the shader's
// uPointLights[] array is fixed-size, so the editable light list is
// capped here rather than failing silently past the array bound.
constexpr int kMaxPointLights = 4;

} // namespace ce
