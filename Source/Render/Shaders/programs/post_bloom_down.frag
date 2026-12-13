#version 410 core
// Bloom downsample: a 13-tap filter (four overlapping 2x2 boxes and a centre box) halving the source. The first pass also
// keeps only light above the threshold, with a soft knee, and weights each box by 1/(1+luma) so single very bright pixels
// do not flicker.
in vec2 vUv;
uniform sampler2D uSource;
uniform vec2 uTexel;       // one texel of the source
uniform int uPrefilter;
uniform vec4 uThreshold;   // threshold, threshold - knee, 2 knee, 0.25 / knee
out vec4 fragColor;

float Luma(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }
vec3 Fetch(vec2 offset) { return min(texture(uSource, vUv + offset * uTexel).rgb, vec3(256.0)); }

vec3 Box(vec3 a, vec3 b, vec3 c, vec3 d) {
    vec3 sum = (a + b + c + d) * 0.25;
    if (uPrefilter == 1) sum /= 1.0 + Luma(sum);
    return sum;
}

void main() {
    vec3 A = Fetch(vec2(-2.0, -2.0)), B = Fetch(vec2(0.0, -2.0)), C = Fetch(vec2(2.0, -2.0));
    vec3 D = Fetch(vec2(-1.0, -1.0)), E = Fetch(vec2(1.0, -1.0));
    vec3 F = Fetch(vec2(-2.0, 0.0)), G = Fetch(vec2(0.0, 0.0)), H = Fetch(vec2(2.0, 0.0));
    vec3 I = Fetch(vec2(-1.0, 1.0)), J = Fetch(vec2(1.0, 1.0));
    vec3 K = Fetch(vec2(-2.0, 2.0)), L = Fetch(vec2(0.0, 2.0)), M = Fetch(vec2(2.0, 2.0));
    vec3 colour = Box(D, E, I, J) * 0.5 + (Box(A, B, F, G) + Box(B, C, G, H) + Box(F, G, K, L) + Box(G, H, L, M)) * 0.125;
    if (uPrefilter == 1) {
        colour /= max(1e-4, 1.0 - Luma(colour));   // undo the firefly weighting's average darkening
        float brightness = max(colour.r, max(colour.g, colour.b));
        float soft = clamp(brightness - uThreshold.y, 0.0, uThreshold.z);
        soft = soft * soft * uThreshold.w;
        float contribution = max(soft, brightness - uThreshold.x) / max(brightness, 1e-4);
        colour *= contribution;
    }
    fragColor = vec4(colour, 1.0);
}
