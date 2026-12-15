#version 410 core

// Writes normalized linear distance [0..1] from point light into depth buffer for samplerCubeShadow lookup.
in vec3 vWorldPos;
in vec2 vUV;
in float vAlpha;

uniform vec3 uLightPos;
uniform float uLightFar;
uniform float uAlphaCutoff;
#ifdef USE_ALBEDO_TEXTURE
uniform sampler2D uAlbedoTexture;
#endif

void main() {
    if (uAlphaCutoff >= 0.0) {
        float alpha = vAlpha;
#ifdef USE_ALBEDO_TEXTURE
        alpha *= texture(uAlbedoTexture, vUV).a;
#endif
        if (alpha < uAlphaCutoff) discard;
    }
    gl_FragDepth = clamp(length(vWorldPos - uLightPos) / max(uLightFar, 0.01), 0.0, 1.0);
}
