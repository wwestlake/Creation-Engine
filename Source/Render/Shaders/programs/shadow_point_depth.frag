#version 410 core

// Writes normalized linear distance [0..1] from point light into depth buffer for samplerCubeShadow lookup.
in vec3 vWorldPos;
in vec2 vUV;
in float vAlpha;

uniform vec3 uLightPos;
uniform float uLightFar;
#ifdef ALPHA_MASK
uniform float uAlphaCutoff;
#endif
#ifdef USE_ALBEDO_TEXTURE
uniform sampler2D uAlbedoTexture;
#endif

void main() {
#ifdef ALPHA_MASK
    {
        float alpha = vAlpha;
#ifdef USE_ALBEDO_TEXTURE
        alpha *= texture(uAlbedoTexture, vUV).a;
#endif
        if (alpha < uAlphaCutoff) discard;
    }
#endif
    gl_FragDepth = clamp(length(vWorldPos - uLightPos) / max(uLightFar, 0.01), 0.0, 1.0);
}
