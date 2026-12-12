#version 410 core
in vec2 vNdc;
uniform mat4 uView;
uniform mat4 uProjection;
uniform vec3 uCameraPos;
uniform vec3 uZenith;
uniform vec3 uHorizon;
uniform vec3 uSunDirection; // the way sunlight travels
uniform vec3 uSunColor;
uniform float uSunIntensity;
uniform int uHdrOutput;   // 1: linear scene colour for post-processing (Render/PostProcessor.h)
uniform float uCloudCover;   // weather (docs/WEATHER.md): 0 clear .. 1 covered
out vec4 fragColor;

#define CE_MEDIUM_ANALYTIC   // the sky is too far for a per-pixel march: it would only add noise
#include "library/medium.glsl"
float MediumSunVisibility(vec3 p) { return 1.0; }

void main() {
    // The pixel's view ray from the projection (asymmetric VR frustums included), turned to world space by the view rotation.
    vec3 viewRay = vec3((vNdc.x - uProjection[2][0]) / uProjection[0][0], (vNdc.y - uProjection[2][1]) / uProjection[1][1], -1.0);
    vec3 ray = normalize(transpose(mat3(uView)) * viewRay);
    float up = clamp(ray.y, -1.0, 1.0);
    // Horizon to zenith, with the ground below the horizon fading to the horizon colour.
    float t = pow(clamp(up, 0.0, 1.0), 0.55);
    vec3 sky = mix(uHorizon, uZenith, t);
    sky = mix(sky, uHorizon * 0.6, clamp(-up * 4.0, 0.0, 1.0));
    vec3 toSun = normalize(-uSunDirection);
    float cosine = max(dot(ray, toSun), 0.0);
    float disc = smoothstep(0.9993, 0.9998, cosine);
    float glow = pow(cosine, 24.0) * 0.35;
    float visible = clamp(uSunIntensity / 3.0, 0.0, 1.0);
    sky += uSunColor * (disc * 4.0 + glow) * visible;
    // Clouds: a drifting layer 1500 m up, thicker with cover, lit by the sun from above and grey beneath.
    if (uCloudCover > 0.001 && ray.y > 0.01) {
        vec2 q = (uCameraPos.xz + ray.xz * (1500.0 / ray.y)) / 900.0 + vec2(uMediumTime * 0.004, uMediumTime * 0.0015);
        float n = MediumNoise(vec3(q, 0.0)) * 0.5 + MediumNoise(vec3(q * 2.1, 1.7)) * 0.3 + MediumNoise(vec3(q * 4.3, 3.1)) * 0.2;
        float cover = smoothstep(1.0 - uCloudCover, 1.0 - uCloudCover + 0.25, n) * smoothstep(0.01, 0.12, ray.y);
        vec3 lit = mix(vec3(0.35, 0.37, 0.4), vec3(1.0), clamp(-uSunDirection.y, 0.0, 1.0) * (1.0 - 0.6 * uCloudCover));
        sky = mix(sky, lit * max(visible, 0.04) + uHorizon * 0.15, cover);   // dark at night, bright by day
    }
    sky = ApplyMedium(sky, uCameraPos + ray * 1000.0, uCameraPos);
    // Linear for post-processing to tone map; otherwise tone mapped and gamma-encoded here.
    if (uHdrOutput != 1) {
        sky = sky / (sky + vec3(1.0));
        sky = pow(sky, vec3(1.0 / 2.2));
    }
    fragColor = vec4(sky, 1.0);
}
