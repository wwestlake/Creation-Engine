// Shadow lookups for the lit programs; the maps and matrices come from ShadowRenderer::Bind.
// Sun: three cascades picked by view depth. Spots: one map per shadow-casting spot (LocalLight.shadowIndex).
// Both sample with a 3x3 percentage-closer filter, from a point pushed out along the normal against acne.

#define CE_SHADOW_CASCADES 3
#define CE_MAX_SPOT_SHADOWS 4

uniform sampler2DArrayShadow uSunShadowMap;
uniform sampler2DArrayShadow uSpotShadowMap;
uniform int uSunShadows;
uniform mat4 uSunShadowMatrices[CE_SHADOW_CASCADES];
uniform vec3 uCascadeEnds;
uniform vec3 uCameraForward;
uniform float uSunShadowTexel;
uniform mat4 uSpotShadowMatrices[CE_MAX_SPOT_SHADOWS];
uniform float uSpotShadowTexel;

float FilteredShadow(sampler2DArrayShadow map, vec3 coord, float layer, float texel) {
    if (coord.z >= 1.0) return 1.0;
    float lit = 0.0;
    for (int x = -1; x <= 1; ++x)
        for (int y = -1; y <= 1; ++y)
            lit += texture(map, vec4(coord.xy + vec2(x, y) * texel, layer, coord.z));
    return lit / 9.0;
}

float SunShadow(vec3 worldPos, vec3 N, vec3 cameraPos) {
    if (uSunShadows == 0) return 1.0;
    float depth = dot(worldPos - cameraPos, uCameraForward);
    int cascade = depth < uCascadeEnds.x ? 0 : depth < uCascadeEnds.y ? 1 : depth < uCascadeEnds.z ? 2 : 3;
    if (cascade > 2) return 1.0;
    // Farther cascades cover more ground per texel, so they need a larger push.
    float push = (cascade == 0 ? 0.02 : cascade == 1 ? 0.05 : 0.12);
    vec4 projected = uSunShadowMatrices[cascade] * vec4(worldPos + N * push, 1.0);
    vec3 coord = projected.xyz * 0.5 + 0.5;
    float shadow = FilteredShadow(uSunShadowMap, coord, float(cascade), uSunShadowTexel);
    // Fade out over the last tenth of the shadow distance, so there is no hard edge where shadows end.
    float fade = clamp((uCascadeEnds.z - depth) / (0.1 * uCascadeEnds.z), 0.0, 1.0);
    return mix(1.0, shadow, fade);
}

float SpotShadow(int index, vec3 worldPos, vec3 N) {
    if (index < 0 || index >= CE_MAX_SPOT_SHADOWS) return 1.0;
    vec4 projected = uSpotShadowMatrices[index] * vec4(worldPos + N * 0.02, 1.0);
    if (projected.w <= 0.0) return 1.0;
    vec3 coord = projected.xyz / projected.w * 0.5 + 0.5;
    return FilteredShadow(uSpotShadowMap, coord, float(index), uSpotShadowTexel);
}
