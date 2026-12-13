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
    float alpha = uOpacity * vColor.a;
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
    color += AccumulateDirectionalLight(uSunLight, N, V, albedo, uMetallic, uRoughness) * SunShadow(vWorldPos, N, uCameraPos) * MediumSunAt(vWorldPos, N);

    int activeLights = min(uLightCount, CE_MAX_LOCAL_LIGHTS);
    for (int i = 0; i < activeLights; ++i) {
        color += AccumulateLocalLight(uLights[i], vWorldPos, N, V, albedo, uMetallic, uRoughness) * SpotShadow(uLights[i].shadowIndex, vWorldPos, N);
    }

    // Small constant ambient term so unlit-facing areas aren't pure black
    // until real image-based lighting exists (explicitly deferred).
    color += albedo * (max(0.03, uEnvironmentAmbient) + uMediumAmbient);

    // Fog, then tone map and gamma here or in post-processing (FinishLitColour).
    color = FinishLitColour(color, vWorldPos, uCameraPos);

    fragColor = vec4(color, alpha);
}
