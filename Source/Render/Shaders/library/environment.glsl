// Atmospheric fog (Order 005, Phase 5): exponential-squared in the distance to the camera, blended toward the sky's horizon
// colour. Density zero (the default) is exactly the unfogged result.
uniform vec3 uFogColor;
uniform float uFogDensity;
uniform float uEnvironmentAmbient;

vec3 ApplyFog(vec3 litColour, vec3 worldPos, vec3 cameraPos) {
    float d = length(worldPos - cameraPos) * uFogDensity;
    float visibility = exp(-d * d);
    return mix(uFogColor, litColour, clamp(visibility, 0.0, 1.0));
}
