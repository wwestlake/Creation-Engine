// Atmospheric fog (Order 005, Phase 5): exponential-squared in the distance to the camera, blended toward the sky's horizon
// colour. Density zero (the default) is exactly the unfogged result.
uniform vec3 uFogColor;
uniform float uFogDensity;
uniform float uEnvironmentAmbient;

uniform int uHdrOutput;   // 1 while the view goes through post-processing (Render/PostProcessor.h)

#include "library/medium.glsl"

vec3 ApplyFog(vec3 litColour, vec3 worldPos, vec3 cameraPos) {
    float d = length(worldPos - cameraPos) * uFogDensity;
    float visibility = exp(-d * d);
    return mix(uFogColor, litColour, clamp(visibility, 0.0, 1.0));
}

// Display colour (gamma-encoded) to the linear scene colour that a Reinhard tone map turns back into it.
vec3 DisplayToScene(vec3 display) {
    vec3 linear = pow(clamp(display, 0.0, 0.98), vec3(2.2));
    return linear / (1.0 - linear);
}

// The end of every lit shader: linear scene colour (with fog) for post-processing to finish, or, without it, the
// display colour directly (Reinhard tone map, gamma, fog), as before post-processing existed.
vec3 FinishLitColour(vec3 colour, vec3 worldPos, vec3 cameraPos) {
    colour = ApplyMedium(colour, worldPos, cameraPos);
    if (uHdrOutput == 1) {
        float d = length(worldPos - cameraPos) * uFogDensity;
        return mix(DisplayToScene(uFogColor), colour, clamp(exp(-d * d), 0.0, 1.0));
    }
    colour = colour / (colour + vec3(1.0));
    colour = pow(colour, vec3(1.0 / 2.2));
    return ApplyFog(colour, worldPos, cameraPos);
}
