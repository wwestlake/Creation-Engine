#version 410 core
#include "library/lighting.glsl"
#include "library/environment.glsl"
#include "library/shadows.glsl"


in vec3 vWorldPos;
in vec3 vNormal;
in vec2 vUV;
in vec4 vColor; // per-vertex colour, white when the mesh has none

uniform vec3 uCameraPos;
uniform DirectionalLight uSunLight;
uniform LocalLight uLights[CE_MAX_LOCAL_LIGHTS];   // point and spot lights, nearest and brightest first
uniform int uLightCount;
uniform float uTime;
uniform float uOpacity;      // 1 unless the material is translucent or additive
uniform float uAlphaCutoff;  // >= 0 only for masked materials: below it the pixel is cut away
uniform int uSkyOcclusionFromAlpha; // 1 for opaque volumetric terrain: vColor.a carries sky visibility [0..1]
uniform float uSkyExposure;         // global outdoor sky exposure [0..1]; default 0 -> treated as 1.0 unless set < 0 or enabled
uniform int uSkyExposureActive;     // 1 when uSkyExposure overrides global sky visibility (underground camera)

out vec4 fragColor;

// Filled by ShaderComposer with a compiled material graph's declarations
// (parameter/texture uniforms, plus a RotateUV/NormalFromHeight helper if
// the graph uses a Rotator/Normal From Height node) and its
// EvaluateMaterial(in vec2, in vec3, in vec3, in vec3, in float, out
// vec3, out float, out float, out vec3) function (see
// ce::material::CompileMaterialGraph) — same "host owns lighting, the
// graph owns surface appearance" split pbr_lit.frag started with a fixed
// material baked in; this is that same lighting code with the fixed part
// replaced by whatever graph is bound. The three extra inputs (world
// position, world normal, camera vector) are just geometricNormal/V/
// vWorldPos already computed below, handed to the graph as plain
// parameters -- UE's World Position/Pixel Normal WS/Camera Vector WS
// nodes need the same per-pixel values this shader already has, just not
// exposed to the graph before. The graph's own `normal` OUTPUT then
// feeds lighting below instead of the raw geometric one, unmodified
// unless something (e.g. Normal From Height) actually wrote to it.
//$MATERIAL_SOURCE$

// Interpolated per-layer weights from the vertex stage; only present when the graph reads vertex material data.
#ifdef CE_USES_VERTEX_LAYERS
in vec4 vLayerWeights0;
in vec4 vLayerWeights1;
in vec4 vLayerWeights2;
in vec4 vLayerWeights3;
#endif

float MediumSunVisibility(vec3 p) { return SunShadow(p, vec3(0.0, 1.0, 0.0), uCameraPos); }

void main() {
    vec3 geometricNormal = normalize(vNormal);
    vec3 V = normalize(uCameraPos - vWorldPos);
#ifdef CE_USES_VERTEX_LAYERS
    vertexLayerWeights0 = vLayerWeights0;
    vertexLayerWeights1 = vLayerWeights1;
    vertexLayerWeights2 = vLayerWeights2;
    vertexLayerWeights3 = vLayerWeights3;
#endif

    vec3 albedo;
    float metallic;
    float roughness;
    vec3 N;
    EvaluateMaterial(vUV, vWorldPos, geometricNormal, V, uTime, albedo, metallic, roughness, N);
    N = normalize(N);
    albedo *= vColor.rgb;
    float skyVis = (uSkyOcclusionFromAlpha != 0) ? clamp(vColor.a, 0.0, 1.0) : 1.0;
    if (uSkyExposureActive != 0) skyVis *= clamp(uSkyExposure, 0.0, 1.0);
    float alpha = (uSkyOcclusionFromAlpha != 0) ? uOpacity : (uOpacity * vColor.a);
    if (uAlphaCutoff >= 0.0) {
        if (alpha < uAlphaCutoff) discard;
        alpha = 1.0;
    }

    vec3 color = vec3(0.0);
    float sunVis = SunShadow(vWorldPos, N, uCameraPos);
    color += AccumulateDirectionalLight(uSunLight, N, V, albedo, metallic, roughness) * sunVis * skyVis * MediumSunAt(vWorldPos, N);

    int activeLights = min(uLightCount, CE_MAX_LOCAL_LIGHTS);
    for (int i = 0; i < activeLights; ++i) {
        color += AccumulateLocalLight(uLights[i], vWorldPos, N, V, albedo, metallic, roughness) * LocalShadow(uLights[i].shadowIndex, vWorldPos, N);
    }

    // Attenuate sky ambient in shadow and underground caves while preserving outdoor baseline (max 0.03 outdoors, 0.008 in deep caves).
    float skyAmbient = uEnvironmentAmbient * skyVis * mix(0.35, 1.0, sunVis);
    float ambientFloor = mix(0.008, 0.03, skyVis);
    color += albedo * (max(ambientFloor, skyAmbient) + uMediumAmbient);

    // Fog, then tone map and gamma here or in post-processing (FinishLitColour).
    color = FinishLitColour(color, vWorldPos, uCameraPos);

    fragColor = vec4(color, alpha);
}
