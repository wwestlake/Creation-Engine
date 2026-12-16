#version 410 core
#include "library/skinning.glsl"
#ifdef USE_SKINNING
#include "library/human_morph.glsl"
#endif

layout(location = 0) in vec3 aPosition;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUV;
#ifdef USE_SKINNING
layout(location = 3) in vec4 aBoneIndices;
layout(location = 4) in vec4 aBoneWeights;
#endif

uniform mat4 uModel;
// Instanced draw: the model transform comes from the per-instance attribute, one per drawn copy, instead of from uModel. Mesh
// supplies the attribute (locations 7 to 10) only for a draw that sets this.
uniform int uInstanced;
layout(location = 7) in mat4 aInstanceModel;
// Per-vertex colour (linear RGBA, white when the mesh has none): multiplies the base colour and opacity.
layout(location = 11) in vec4 aColor;
uniform mat4 uView;
uniform mat4 uProjection;
uniform mat3 uNormalMatrix;
// A water surface (docs/WATER.md): x height, y wavelength, z speed (all metres), w time. Zero height = not water.
uniform vec4 uWave;

out vec3 vWorldPos;
out vec3 vNormal;
out vec2 vUV;
out vec4 vColor;

void main() {
    vec4 localPosition = vec4(aPosition, 1.0);
    vec3 localNormal = aNormal;

#ifdef USE_SKINNING
    vec3 morphScale;
    localPosition.xyz = MorphHumanVertex(aPosition, morphScale);
    localNormal /= morphScale;
    mat4 skin = SkinMatrix(aBoneIndices, aBoneWeights);
    localPosition = skin * localPosition;
    localNormal = mat3(skin) * localNormal;
#endif

    mat4 model = uInstanced != 0 ? aInstanceModel : uModel;
    mat3 normalMatrix = uInstanced != 0 ? transpose(inverse(mat3(aInstanceModel))) : uNormalMatrix;
    vec4 worldPos = model * localPosition;
    vNormal = normalize(normalMatrix * localNormal);
    if (uWave.x > 0.0) {
        // Three travelling sine waves in world x/z; the normal from their slope.
        const vec2 dirs[3] = vec2[3](vec2(1.0, 0.0), vec2(0.6, 0.8), vec2(-0.7, 0.71));
        const float scales[3] = float[3](1.0, 0.57, 0.31);
        float height = 0.0;
        vec2 slope = vec2(0.0);
        for (int i = 0; i < 3; ++i) {
            float k = 6.2831853 / (uWave.y * scales[i]);
            float phase = k * (dot(dirs[i], worldPos.xz) - uWave.z * uWave.w * scales[i]);
            float amplitude = uWave.x * scales[i];
            height += amplitude * sin(phase);
            slope += amplitude * k * cos(phase) * dirs[i];
        }
        worldPos.y += height;
        vNormal = normalize(vec3(-slope.x, 1.0, -slope.y));
    }
    vWorldPos = worldPos.xyz;
    vUV = aUV;
    vColor = aColor;
    gl_Position = uProjection * uView * worldPos;
}
