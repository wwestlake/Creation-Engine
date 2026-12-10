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
out vec4 fragColor;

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
    // Linear for post-processing to tone map; otherwise tone mapped and gamma-encoded here.
    if (uHdrOutput != 1) {
        sky = sky / (sky + vec3(1.0));
        sky = pow(sky, vec3(1.0 / 2.2));
    }
    fragColor = vec4(sky, 1.0);
}
