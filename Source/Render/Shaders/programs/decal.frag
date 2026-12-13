#version 410 core
// Projected decal. The scene's depth gives the surface under each pixel the box covers; the decal is drawn where that
// surface lies inside the box, projected along the box's -Y. Its normal comes from the depth itself, so the decal is lit
// (Lit), darkens (Multiply) or adds light (Additive) on the real surface.
#include "library/lighting.glsl"
#include "library/environment.glsl"
#include "library/shadows.glsl"

uniform sampler2D uSceneDepth;
uniform vec2 uViewportSize;
uniform mat4 uInverseViewProjection;
uniform mat4 uInverseModel;       // world to the unit box
uniform vec3 uDecalUp;            // the box's +Y in world space, normalised
uniform vec3 uCameraPos;
uniform vec3 uColour;             // linear
uniform float uOpacity;
uniform float uRoughness;
uniform float uBrightness;
uniform float uCosAngleFade;
uniform float uEdgeFade;
uniform int uRound;
uniform int uBlend;               // 0 lit, 1 multiply, 2 additive
uniform vec3 uFlipbook;           // columns, rows, frame
#ifdef USE_TEXTURE
uniform sampler2D uTexture;
#endif

uniform DirectionalLight uSunLight;
uniform LocalLight uLights[CE_MAX_LOCAL_LIGHTS];
uniform int uLightCount;

out vec4 fragColor;

float MediumSunVisibility(vec3 p) { return SunShadow(p, vec3(0.0, 1.0, 0.0), uCameraPos); }

void main() {
    vec2 screen = gl_FragCoord.xy / uViewportSize;
    float depth = texture(uSceneDepth, screen).r;
    if (depth >= 1.0) discard;
    vec4 clip = vec4(screen * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    vec4 world4 = uInverseViewProjection * clip;
    vec3 worldPos = world4.xyz / world4.w;
    vec3 local = (uInverseModel * vec4(worldPos, 1.0)).xyz;
    if (any(greaterThan(abs(local), vec3(0.5)))) discard;

    // The surface's normal from its depth, turned towards the viewer.
    vec3 N = normalize(cross(dFdx(worldPos), dFdy(worldPos)));
    vec3 V = normalize(uCameraPos - worldPos);
    if (dot(N, V) < 0.0) N = -N;
    float facing = dot(N, uDecalUp);
    if (facing <= uCosAngleFade) discard;
    float angleFade = smoothstep(uCosAngleFade, min(1.0, uCosAngleFade + 0.15), facing);
    float depthFade = uEdgeFade > 0.0 ? smoothstep(0.0, uEdgeFade, 0.5 - abs(local.y)) : 1.0;

    vec2 uv = vec2(local.x + 0.5, 0.5 - local.z);
    vec4 base = vec4(1.0);
#ifdef USE_TEXTURE
    vec2 cells = max(uFlipbook.xy, vec2(1.0));
    float frame = mod(uFlipbook.z, cells.x * cells.y);
    vec2 cell = vec2(mod(frame, cells.x), cells.y - 1.0 - floor(frame / cells.x));
    base = texture(uTexture, (cell + uv) / cells);
#else
    if (uRound == 1) {
        float r = length(uv - 0.5) * 2.0;
        base.a = 1.0 - smoothstep(0.8, 1.0, r);
    }
#endif
    float alpha = base.a * uOpacity * angleFade * depthFade;
    if (alpha <= 0.002) discard;
    vec3 colour = base.rgb * uColour;

    if (uBlend == 1) {
        // Multiply: the surface under it times the decal's colour, by its alpha.
        fragColor = vec4(mix(vec3(1.0), colour, alpha), 1.0);
        return;
    }
    if (uBlend == 2) {
        fragColor = vec4(colour * uBrightness * alpha, 1.0);
        return;
    }
    vec3 lit = AccumulateDirectionalLight(uSunLight, N, V, colour, 0.0, uRoughness) * SunShadow(worldPos, N, uCameraPos) * MediumSunAt(worldPos, N);
    int activeLights = min(uLightCount, CE_MAX_LOCAL_LIGHTS);
    for (int i = 0; i < activeLights; ++i)
        lit += AccumulateLocalLight(uLights[i], worldPos, N, V, colour, 0.0, uRoughness) * SpotShadow(uLights[i].shadowIndex, worldPos, N);
    lit += colour * (max(0.03, uEnvironmentAmbient) + uMediumAmbient);
    fragColor = vec4(FinishLitColour(lit, worldPos, uCameraPos), alpha);
}
