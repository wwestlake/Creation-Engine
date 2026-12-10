#version 410 core
// Screen-space ambient occlusion from the depth buffer alone. Each pixel's view-space position and normal are rebuilt from
// depth; samples in a hemisphere around the normal (a spiral, rotated per pixel by interleaved gradient noise) count as
// occluded when the depth buffer holds a surface in front of them within the radius. Writes 1 for open, 0 for enclosed.
in vec2 vUv;
uniform sampler2D uDepth;
uniform vec4 uProjection;    // P[0][0], P[1][1], P[2][0], P[2][1]
uniform vec2 uDepthParams;   // P[2][2], P[3][2]
uniform float uRadius;       // metres
uniform vec2 uTexel;
out float fragAo;

const int kSamples = 12;

float ViewZ(float depth) { return -uDepthParams.y / ((depth * 2.0 - 1.0) + uDepthParams.x); }
vec3 ViewPosition(vec2 uv) {
    float z = ViewZ(texture(uDepth, uv).r);
    vec2 ndc = uv * 2.0 - 1.0;
    return vec3(-z * (ndc.x + uProjection.z) / uProjection.x, -z * (ndc.y + uProjection.w) / uProjection.y, z);
}
vec2 ToUv(vec3 p) {
    vec2 ndc = vec2((uProjection.x * p.x + uProjection.z * p.z) / -p.z, (uProjection.y * p.y + uProjection.w * p.z) / -p.z);
    return ndc * 0.5 + 0.5;
}

void main() {
    float depth = texture(uDepth, vUv).r;
    if (depth >= 1.0) { fragAo = 1.0; return; }
    vec3 P = ViewPosition(vUv);
    // Normal from the smaller of the two differences on each axis, so silhouettes do not smear.
    vec3 l = ViewPosition(vUv - vec2(uTexel.x, 0.0)), r = ViewPosition(vUv + vec2(uTexel.x, 0.0));
    vec3 d = ViewPosition(vUv - vec2(0.0, uTexel.y)), u = ViewPosition(vUv + vec2(0.0, uTexel.y));
    vec3 dx = abs(P.z - l.z) < abs(r.z - P.z) ? P - l : r - P;
    vec3 dy = abs(P.z - d.z) < abs(u.z - P.z) ? P - d : u - P;
    vec3 N = normalize(cross(dx, dy));

    float noise = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    vec3 helper = abs(N.z) < 0.9 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
    vec3 T = normalize(cross(helper, N)), B = cross(N, T);
    float occlusion = 0.0;
    for (int i = 0; i < kSamples; ++i) {
        float t = (float(i) + 0.5) / float(kSamples);
        float angle = (float(i) * 2.399963 + noise * 6.2831853);
        float lift = sqrt(1.0 - t);                 // more samples near the surface's horizon
        float spread = sqrt(1.0 - lift * lift);
        vec3 direction = T * (cos(angle) * spread) + B * (sin(angle) * spread) + N * lift;
        float scale = mix(0.15, 1.0, t * t);        // more samples close to the point
        vec3 S = P + direction * (uRadius * scale) + N * 0.02;
        vec2 uv = ToUv(S);
        if (uv.x < 0.0 || uv.y < 0.0 || uv.x > 1.0 || uv.y > 1.0) continue;
        float sceneZ = ViewZ(texture(uDepth, uv).r);
        float range = smoothstep(0.0, 1.0, uRadius / max(1e-3, abs(P.z - sceneZ)));
        occlusion += (sceneZ >= S.z + 0.02 ? 1.0 : 0.0) * range;
    }
    fragAo = 1.0 - occlusion / float(kSamples);
}
