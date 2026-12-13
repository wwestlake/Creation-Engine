#version 410 core
// Post-processing composite: ambient occlusion, bloom, exposure and tint in linear scene colour; tone map; gamma; contrast,
// saturation and vignette for display. Writes luma to alpha for FXAA, and the scene depth when it is the last pass.
in vec2 vUv;
uniform sampler2D uScene;
uniform sampler2D uBloom;
uniform sampler2D uAo;
uniform sampler2D uDepth;
uniform float uAoIntensity;
uniform float uBloomIntensity;
uniform float uExposure;     // linear scale (2^EV)
uniform vec3 uTint;
uniform int uTonemapper;     // 0 Reinhard, 1 ACES (fitted)
uniform float uContrast;
uniform float uSaturation;
uniform float uVignette;
uniform int uWriteDepth;
out vec4 fragColor;

vec3 Aces(vec3 x) { return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0); }

void main() {
    vec3 colour = texture(uScene, vUv).rgb;
    if (uAoIntensity > 0.0) colour *= mix(1.0, texture(uAo, vUv).r, uAoIntensity);
    if (uBloomIntensity > 0.0) colour += texture(uBloom, vUv).rgb * uBloomIntensity;
    colour = max(colour * uExposure * uTint, vec3(0.0));
    colour = uTonemapper == 1 ? Aces(colour) : colour / (colour + vec3(1.0));
    colour = pow(colour, vec3(1.0 / 2.2));
    colour = clamp((colour - 0.5) * uContrast + 0.5, 0.0, 1.0);
    float luma = dot(colour, vec3(0.299, 0.587, 0.114));
    colour = clamp(mix(vec3(luma), colour, uSaturation), 0.0, 1.0);
    vec2 centred = vUv - 0.5;
    colour *= 1.0 - uVignette * smoothstep(0.25, 0.75, length(centred) * 1.41421);
    fragColor = vec4(colour, dot(colour, vec3(0.299, 0.587, 0.114)));
    gl_FragDepth = uWriteDepth == 1 ? texture(uDepth, vUv).r : gl_FragCoord.z;
}
