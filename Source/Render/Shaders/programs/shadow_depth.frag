#version 410 core

// Depth only. A masked material cuts the same holes in its shadow as in its surface.
in vec2 vUV;
in float vAlpha;

uniform float uAlphaCutoff;   // >= 0 only for masked materials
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
}
