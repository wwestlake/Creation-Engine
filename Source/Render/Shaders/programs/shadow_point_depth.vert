#version 410 core
#include "library/skinning.glsl"
#ifdef USE_SKINNING
#include "library/human_morph.glsl"
#endif

// Linear-distance depth of a shadow caster seen from an omnidirectional point light (ShadowRenderer).
layout(location = 0) in vec3 aPosition;
layout(location = 2) in vec2 aUV;
#ifdef USE_SKINNING
layout(location = 3) in vec4 aBoneIndices;
layout(location = 4) in vec4 aBoneWeights;
#endif
layout(location = 7) in mat4 aInstanceModel;
layout(location = 11) in vec4 aColor;

uniform mat4 uModel;
uniform int uInstanced;
uniform mat4 uLightViewProjection;

out vec3 vWorldPos;
out vec2 vUV;
out float vAlpha;

void main() {
    vec4 localPosition = vec4(aPosition, 1.0);
#ifdef USE_SKINNING
    vec3 morphScale;
    localPosition.xyz = MorphHumanVertex(aPosition, morphScale);
    localPosition = SkinMatrix(aBoneIndices, aBoneWeights) * localPosition;
#endif
    mat4 model = uInstanced != 0 ? aInstanceModel : uModel;
    vec4 worldPos = model * localPosition;
    vWorldPos = worldPos.xyz;
    vUV = aUV;
    vAlpha = aColor.a;
    gl_Position = uLightViewProjection * worldPos;
}
