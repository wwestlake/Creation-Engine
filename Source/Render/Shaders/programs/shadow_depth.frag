#version 410 core

// Depth only. A masked material cuts the same holes in its shadow as in its surface.
in vec2 vUV;
in float vAlpha;

#ifdef ALPHA_MASK
uniform float uAlphaCutoff;   // masked materials only: the opaque program has no discard, so the driver keeps early depth tests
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
}
