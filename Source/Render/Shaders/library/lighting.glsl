#include "library/pbr_brdf.glsl"

// Light accumulation chunk: turns a light description into a radiance
// contribution via the Cook-Torrance BRDF above. One directional light
// (the "sun") plus point lights covers the M2 lighting requirement;
// spot lights and shadowing are future work.

struct DirectionalLight {
    vec3 direction; // direction the light travels, i.e. surface-to-light = -direction.
    vec3 color;
    float intensity;
};

struct PointLight {
    vec3 position;
    vec3 color;
    float intensity;
};

// A point or spot light. cosOuter below -1 makes it a point light; range 0 means no cut-off.
#define CE_MAX_LOCAL_LIGHTS 16
struct LocalLight {
    vec3 position;
    vec3 direction;
    vec3 color;
    float intensity;
    float range;
    float cosInner;
    float cosOuter;
    int shadowIndex;   // its spot shadow map, or -1
};

vec3 AccumulateDirectionalLight(DirectionalLight light, vec3 N, vec3 V, vec3 albedo, float metallic,
                                 float roughness) {
    vec3 L = normalize(-light.direction);
    vec3 radiance = light.color * light.intensity;
    return CookTorranceBRDF(N, V, L, albedo, metallic, roughness, radiance);
}

vec3 AccumulateLocalLight(LocalLight light, vec3 worldPos, vec3 N, vec3 V, vec3 albedo, float metallic, float roughness) {
    vec3 toLight = light.position - worldPos;
    float dist = length(toLight);
    vec3 L = toLight / max(dist, 0.0001);
    float attenuation = 1.0 / max(dist * dist, 0.0001);
    if (light.range > 0.0) {
        // Smooth window to exactly zero at range, so a light's reach is bounded and lights can be culled by distance.
        float ratio = dist / light.range;
        float window = clamp(1.0 - ratio * ratio * ratio * ratio, 0.0, 1.0);
        attenuation *= window * window;
    }
    if (light.cosOuter >= -1.0) {
        float cosAngle = dot(-L, normalize(light.direction));
        attenuation *= smoothstep(light.cosOuter, max(light.cosInner, light.cosOuter + 0.0001), cosAngle);
    }
    if (attenuation <= 0.0) return vec3(0.0);
    return CookTorranceBRDF(N, V, L, albedo, metallic, roughness, light.color * light.intensity * attenuation);
}

vec3 AccumulatePointLight(PointLight light, vec3 worldPos, vec3 N, vec3 V, vec3 albedo, float metallic,
                           float roughness) {
    vec3 toLight = light.position - worldPos;
    float dist = length(toLight);
    vec3 L = toLight / max(dist, 0.0001);
    float attenuation = 1.0 / max(dist * dist, 0.0001);
    vec3 radiance = light.color * light.intensity * attenuation;
    return CookTorranceBRDF(N, V, L, albedo, metallic, roughness, radiance);
}
