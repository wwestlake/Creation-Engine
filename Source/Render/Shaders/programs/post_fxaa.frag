#version 410 core
// FXAA (fast approximate anti-aliasing) on the tone-mapped picture, luma in alpha: blurs along the local edge direction
// where contrast is high. Writes the scene depth for overlays drawn afterwards.
in vec2 vUv;
uniform sampler2D uSource;
uniform sampler2D uDepth;
uniform vec2 uTexel;
out vec4 fragColor;

const float kReduceMin = 1.0 / 128.0;
const float kReduceMul = 1.0 / 8.0;
const float kSpanMax = 8.0;

void main() {
    float lumaNW = texture(uSource, vUv + vec2(-1.0, -1.0) * uTexel).a;
    float lumaNE = texture(uSource, vUv + vec2(1.0, -1.0) * uTexel).a;
    float lumaSW = texture(uSource, vUv + vec2(-1.0, 1.0) * uTexel).a;
    float lumaSE = texture(uSource, vUv + vec2(1.0, 1.0) * uTexel).a;
    vec4 centre = texture(uSource, vUv);
    float lumaM = centre.a;
    float lumaMin = min(lumaM, min(min(lumaNW, lumaNE), min(lumaSW, lumaSE)));
    float lumaMax = max(lumaM, max(max(lumaNW, lumaNE), max(lumaSW, lumaSE)));
    gl_FragDepth = texture(uDepth, vUv).r;
    if (lumaMax - lumaMin < max(0.0312, lumaMax * 0.125)) { fragColor = vec4(centre.rgb, 1.0); return; }

    vec2 direction = vec2(-((lumaNW + lumaNE) - (lumaSW + lumaSE)), (lumaNW + lumaSW) - (lumaNE + lumaSE));
    float reduce = max((lumaNW + lumaNE + lumaSW + lumaSE) * 0.25 * kReduceMul, kReduceMin);
    float scale = 1.0 / (min(abs(direction.x), abs(direction.y)) + reduce);
    direction = clamp(direction * scale, vec2(-kSpanMax), vec2(kSpanMax)) * uTexel;

    vec3 a = 0.5 * (texture(uSource, vUv + direction * (1.0 / 3.0 - 0.5)).rgb + texture(uSource, vUv + direction * (2.0 / 3.0 - 0.5)).rgb);
    vec3 b = a * 0.5 + 0.25 * (texture(uSource, vUv - direction * 0.5).rgb + texture(uSource, vUv + direction * 0.5).rgb);
    float lumaB = dot(b, vec3(0.299, 0.587, 0.114));
    fragColor = vec4((lumaB < lumaMin || lumaB > lumaMax) ? a : b, 1.0);
}
