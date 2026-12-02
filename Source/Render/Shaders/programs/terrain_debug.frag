#version 410 core

in vec3 vNormal;
in vec3 vWorldPos;
in vec4 vLayerWeights0;
in vec4 vLayerWeights1;

// 0 normals, 1 material layers, 2 flat colour with light, 3 flat colour without light (wireframe and overlays)
uniform int uMode;
uniform vec3 uColor;
uniform vec3 uLightDirection;

out vec4 fragColor;

const vec3 palette[8] = vec3[8](
    vec3(0.55, 0.52, 0.50),   // 0 rock
    vec3(0.30, 0.65, 0.25),   // 1 grass
    vec3(0.85, 0.75, 0.45),   // 2 sand
    vec3(0.95, 0.95, 0.98),   // 3 snow
    vec3(0.50, 0.35, 0.20),   // 4 soil
    vec3(0.80, 0.40, 0.20),   // 5 clay
    vec3(0.20, 0.45, 0.80),   // 6 water bed
    vec3(0.70, 0.30, 0.70));  // 7 other

void main() {
    vec3 N = normalize(vNormal);
    float light = max(dot(N, normalize(-uLightDirection)), 0.0) * 0.7 + 0.3;
    if (uMode == 0) {
        fragColor = vec4(N * 0.5 + 0.5, 1.0);
    } else if (uMode == 1) {
        vec3 colour = vec3(0.0);
        float total = 0.0;
        for (int i = 0; i < 4; ++i) {
            colour += palette[i] * vLayerWeights0[i];
            colour += palette[i + 4] * vLayerWeights1[i];
            total += vLayerWeights0[i] + vLayerWeights1[i];
        }
        colour = total > 0.001 ? colour / total : vec3(0.15);
        fragColor = vec4(colour * light, 1.0);
    } else if (uMode == 2) {
        fragColor = vec4(uColor * light, 1.0);
    } else {
        fragColor = vec4(uColor, 1.0);
    }
}
