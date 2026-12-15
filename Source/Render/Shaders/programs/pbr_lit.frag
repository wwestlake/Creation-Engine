#version 410 core
#include "library/lighting.glsl"
#include "library/environment.glsl"
#include "library/shadows.glsl"
#include "library/texture_sampling.glsl"


in vec3 vWorldPos;
in vec3 vNormal;
in vec2 vUV;
in vec4 vColor; // per-vertex colour, white when the mesh has none

uniform vec3 uCameraPos;
uniform vec3 uAlbedo;
uniform float uMetallic;
uniform float uRoughness;
uniform float uOpacity;      // 1 unless the material is translucent or additive
uniform float uAlphaCutoff;  // >= 0 only for masked materials: below it the pixel is cut away
uniform int uSkyOcclusionFromAlpha;
uniform float uSkyExposure;
uniform int uSkyExposureActive;

#ifdef USE_ALBEDO_TEXTURE
uniform sampler2D uAlbedoTexture;
#endif

uniform DirectionalLight uSunLight;
uniform LocalLight uLights[CE_MAX_LOCAL_LIGHTS];   // point and spot lights, nearest and brightest first
uniform int uLightCount;

out vec4 fragColor;

float MediumSunVisibility(vec3 p) { return SunShadow(p, vec3(0.0, 1.0, 0.0), uCameraPos); }

void main() {
    vec3 N = normalize(vNormal);
    if (!gl_FrontFacing) N = -N;   // two-sided surfaces (water seen from below)
    vec3 V = normalize(uCameraPos - vWorldPos);

    vec3 albedo = uAlbedo;
    float skyVis = (uSkyOcclusionFromAlpha != 0) ? clamp(vColor.a, 0.0, 1.0) : 1.0;
    if (uSkyExposureActive != 0) skyVis *= clamp(uSkyExposure, 0.0, 1.0);
    float alpha = (uSkyOcclusionFromAlpha != 0) ? uOpacity : (uOpacity * vColor.a);
#ifdef USE_ALBEDO_TEXTURE
    vec4 texel = SampleAlbedo(uAlbedoTexture, vUV);
    albedo = texel.rgb;
    alpha *= texel.a;
#endif
    if (uAlphaCutoff >= 0.0) {
        if (alpha < uAlphaCutoff) discard;
        alpha = 1.0;
    }

    vec3 color = vec3(0.0);
    albedo *= vColor.rgb;
    float sunVis = SunShadow(vWorldPos, N, uCameraPos);
    color += AccumulateDirectionalLight(uSunLight, N, V, albedo, uMetallic, uRoughness) * sunVis * skyVis * MediumSunAt(vWorldPos, N);

    int activeLights = min(uLightCount, CE_MAX_LOCAL_LIGHTS);
    for (int i = 0; i < activeLights; ++i) {
        color += AccumulateLocalLight(uLights[i], vWorldPos, N, V, albedo, uMetallic, uRoughness) * LocalShadow(uLights[i].shadowIndex, vWorldPos, N);
    }

    // Attenuate sky ambient in shadow and underground caves while preserving outdoor baseline.
    float skyAmbient = uEnvironmentAmbient * skyVis * mix(0.35, 1.0, sunVis);
    float ambientFloor = mix(0.008, 0.03, skyVis);
    color += albedo * (max(ambientFloor, skyAmbient) + uMediumAmbient);

    // Fog, then tone map and gamma here or in post-processing (FinishLitColour).
    color = FinishLitColour(color, vWorldPos, uCameraPos);

    fragColor = vec4(color, alpha);
}
