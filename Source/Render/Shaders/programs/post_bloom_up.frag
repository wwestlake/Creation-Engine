#version 410 core
// Bloom upsample: a 3x3 tent filter of the smaller level, added onto the larger one.
in vec2 vUv;
uniform sampler2D uSource;
uniform vec2 uTexel;   // one texel of the source (the smaller level)
out vec4 fragColor;

void main() {
    vec3 sum = texture(uSource, vUv).rgb * 4.0;
    sum += (texture(uSource, vUv + vec2(-1.0, 0.0) * uTexel).rgb + texture(uSource, vUv + vec2(1.0, 0.0) * uTexel).rgb
          + texture(uSource, vUv + vec2(0.0, -1.0) * uTexel).rgb + texture(uSource, vUv + vec2(0.0, 1.0) * uTexel).rgb) * 2.0;
    sum += texture(uSource, vUv + vec2(-1.0, -1.0) * uTexel).rgb + texture(uSource, vUv + vec2(1.0, -1.0) * uTexel).rgb
         + texture(uSource, vUv + vec2(-1.0, 1.0) * uTexel).rgb + texture(uSource, vUv + vec2(1.0, 1.0) * uTexel).rgb;
    fragColor = vec4(sum / 16.0, 1.0);
}
