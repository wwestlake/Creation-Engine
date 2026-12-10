#version 410 core
#include "library/skinning.glsl"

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

out vec3 vWorldPos;
out vec3 vNormal;
out vec2 vUV;
out vec4 vColor;

void main() {
    vec4 localPosition = vec4(aPosition, 1.0);
    vec3 localNormal = aNormal;

#ifdef USE_SKINNING
    mat4 skin = SkinMatrix(aBoneIndices, aBoneWeights);
    localPosition = skin * localPosition;
    localNormal = mat3(skin) * localNormal;
#endif

    mat4 model = uInstanced != 0 ? aInstanceModel : uModel;
    mat3 normalMatrix = uInstanced != 0 ? transpose(inverse(mat3(aInstanceModel))) : uNormalMatrix;
    vec4 worldPos = model * localPosition;
    vWorldPos = worldPos.xyz;
    vNormal = normalize(normalMatrix * localNormal);
    vUV = aUV;
    vColor = aColor;
    gl_Position = uProjection * uView * worldPos;
}
