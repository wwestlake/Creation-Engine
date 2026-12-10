#version 410 core
// Ambient occlusion blur: 4x4 (the noise's period), skipping samples across depth edges.
in vec2 vUv;
uniform sampler2D uSource;
uniform sampler2D uDepth;
uniform vec2 uDepthParams;
uniform vec2 uTexel;
out float fragAo;

float ViewZ(float depth) { return -uDepthParams.y / ((depth * 2.0 - 1.0) + uDepthParams.x); }

void main() {
    float centre = ViewZ(texture(uDepth, vUv).r);
    float sum = 0.0, weight = 0.0;
    for (int y = -2; y < 2; ++y)
        for (int x = -2; x < 2; ++x) {
            vec2 uv = vUv + (vec2(x, y) + 0.5) * uTexel;
            float z = ViewZ(texture(uDepth, uv).r);
            float w = abs(z - centre) < 0.05 * abs(centre) + 0.05 ? 1.0 : 0.0;
            sum += texture(uSource, uv).r * w;
            weight += w;
        }
    fragAo = weight > 0.0 ? sum / weight : texture(uSource, vUv).r;
}
