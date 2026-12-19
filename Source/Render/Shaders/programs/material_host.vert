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
uniform vec3 uCameraPos;
uniform float uTime;

out vec3 vWorldPos;
out vec3 vNormal;
out vec2 vUV;
out vec4 vColor;

// Tells the compiled material text it is running in the vertex stage, where screen-space derivatives do not exist.
#define CE_VERTEX_STAGE

// Filled with the SAME compiled text material_host.frag receives (see
// ShaderComposer::GetProgram splicing the identical materialSource into
// both stages, and Material::Resolve() requesting this file + it
// together) -- this host only calls EvaluateWorldPositionOffset out of
// it, ignoring the EvaluateMaterial function sitting alongside it in the
// same compiled unit, harmlessly unused here. worldPosition/worldNormal/
// cameraVector/time below are all computed the same way pbr_lit.vert
// already computes vWorldPos/vNormal -- genuinely valid per-vertex
// quantities, not fragment-only approximations.
//$MATERIAL_SOURCE$

// Per-vertex material blend, present only when the compiled graph reads it (it defines CE_USES_VERTEX_LAYERS and
// declares vertexLayerWeights0..3). Up to 16 active local layer slots per mesh are interpolated cleanly and mapped
// via uLayerPalette[slot] to any of 64 Texture2DArray layers (0..63).
#ifdef CE_USES_VERTEX_LAYERS
layout(location = 5) in vec4 aMaterialIds;
layout(location = 6) in vec4 aMaterialWeights;
out vec4 vLayerWeights0;
out vec4 vLayerWeights1;
out vec4 vLayerWeights2;
out vec4 vLayerWeights3;
#endif

void main() {
    vec4 localPosition = vec4(aPosition, 1.0);
    vec3 localNormal = aNormal;

#ifdef USE_SKINNING
    // The same body shape as pbr_lit.vert: a material graph can dress a skinned, morphed body (a worn garment).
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
    vec3 worldNormal = normalize(normalMatrix * localNormal);
    vec3 cameraVector = normalize(uCameraPos - worldPos.xyz);

    // Normal is intentionally left as the unperturbed geometric normal
    // even when an offset displaces the vertex -- correctly re-deriving
    // it (analytic surface derivatives, or resampling neighboring
    // vertices) is real additional work, deferred rather than faked here.
    worldPos.xyz += EvaluateWorldPositionOffset(localPosition.xyz, worldPos.xyz, worldNormal, cameraVector, uTime, aUV);

#ifdef CE_USES_VERTEX_LAYERS
    vLayerWeights0 = vec4(0.0);
    vLayerWeights1 = vec4(0.0);
    vLayerWeights2 = vec4(0.0);
    vLayerWeights3 = vec4(0.0);
    for (int slot = 0; slot < 4; ++slot) {
        int layer = int(aMaterialIds[slot] + 0.5);
        float weight = aMaterialWeights[slot];
        if (layer >= 0 && layer < 4) vLayerWeights0[layer] += weight;
        else if (layer >= 4 && layer < 8) vLayerWeights1[layer - 4] += weight;
        else if (layer >= 8 && layer < 12) vLayerWeights2[layer - 8] += weight;
        else if (layer >= 12 && layer < 16) vLayerWeights3[layer - 12] += weight;
    }
#endif

    vWorldPos = worldPos.xyz;
    vNormal = worldNormal;
    vUV = aUV;
    vColor = aColor;
    gl_Position = uProjection * uView * worldPos;
}
