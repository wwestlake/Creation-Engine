#version 410 core

// Terrain inspection views: reads the same vertex layout generated terrain uses, including the per-vertex material blend
// (locations 5 and 6), and hands the fragment stage what it needs to show normals, material layers or a flat colour.
layout(location = 0) in vec3 aPosition;
layout(location = 1) in vec3 aNormal;
layout(location = 5) in vec4 aMaterialIds;
layout(location = 6) in vec4 aMaterialWeights;

uniform mat4 uModel;
uniform mat4 uView;
uniform mat4 uProjection;
uniform mat3 uNormalMatrix;

out vec3 vNormal;
out vec3 vWorldPos;
out vec4 vLayerWeights0;
out vec4 vLayerWeights1;

void main() {
    vec4 worldPos = uModel * vec4(aPosition, 1.0);
    vWorldPos = worldPos.xyz;
    vNormal = normalize(uNormalMatrix * aNormal);
    // Ids cannot be interpolated across a triangle, so each (id, weight) pair becomes one weight per layer, which can.
    vLayerWeights0 = vec4(0.0);
    vLayerWeights1 = vec4(0.0);
    for (int slot = 0; slot < 4; ++slot) {
        int layer = int(aMaterialIds[slot] + 0.5);
        float weight = aMaterialWeights[slot];
        if (layer < 4) vLayerWeights0[layer] += weight;
        else if (layer < 8) vLayerWeights1[layer - 4] += weight;
    }
    gl_Position = uProjection * uView * worldPos;
}
