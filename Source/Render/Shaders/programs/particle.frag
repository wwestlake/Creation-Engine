#version 410 core
// Particle sprites: a texture (or flipbook frame) times the particle's colour, or a soft round spot without a texture.
// Linear output for post-processing, else tone mapped here; fog thins additive particles and fades translucent ones.
in vec2 vUv;
in vec4 vColour;
in vec3 vWorldPos;
uniform vec3 uCameraPos;
uniform int uAdditive;
uniform int uHdrOutput;
uniform vec3 uFogColor;
uniform float uFogDensity;
#ifdef USE_TEXTURE
uniform sampler2D uTexture;
#endif
out vec4 fragColor;

#include "library/medium.glsl"
float MediumSunVisibility(vec3 p) { return 1.0; }

void main() {
#ifdef USE_TEXTURE
    vec4 texel = texture(uTexture, vUv);
#else
    vec2 cellUv = fract(vUv) - 0.5;
    float r = length(cellUv) * 2.0;
    float falloff = clamp(1.0 - r, 0.0, 1.0);
    vec4 texel = vec4(1.0, 1.0, 1.0, falloff * falloff);
#endif
    vec3 colour = vColour.rgb * texel.rgb;
    float alpha = vColour.a * texel.a;
    if (alpha <= 0.002) discard;
    // Environmental volumes: translucent particles are seen through the medium like surfaces; additive ones only dimmed by it.
    vec3 mediumBase = ApplyMedium(vec3(0.0), vWorldPos, uCameraPos);
    vec3 mediumTransmit = ApplyMedium(vec3(1.0), vWorldPos, uCameraPos) - mediumBase;
    colour = uAdditive == 1 ? colour * mediumTransmit : colour * mediumTransmit + mediumBase;
    float d = length(vWorldPos - uCameraPos) * uFogDensity;
    float visibility = clamp(exp(-d * d), 0.0, 1.0);
    if (uHdrOutput != 1) {
        colour = colour / (colour + vec3(1.0));
        colour = pow(colour, vec3(1.0 / 2.2));
        if (uAdditive == 0) colour = mix(uFogColor, colour, visibility);
    } else if (uAdditive == 0) {
        vec3 fogLinear = pow(clamp(uFogColor, 0.0, 0.98), vec3(2.2));
        colour = mix(fogLinear / (1.0 - fogLinear), colour, visibility);
    }
    if (uAdditive == 1) alpha *= visibility;
    fragColor = vec4(colour, alpha);
}
