// Environmental volumes (docs/ENVIRONMENT_VOLUMES.md): what fills the space between the eye and what it sees.
//  - The atmosphere: the blended medium of the non-water volumes the camera is in (fog, smoke, dust, magical air), applied
//    along the whole view ray, thinning with height and drifting with noise.
//  - Water: each water body's box, applied along the part of the view ray inside it, so looking into water from above, out
//    of it from below and crossing its surface all follow from the same geometry. Light reaching a point under the surface
//    has crossed (surface - y) metres of water: per colour channel, red first.
// Light shafts: the sun's light, shadowed (where the program has shadows), scattered toward the eye along the view ray.
// A program that includes this defines MediumSunVisibility(p) (1 where it has no shadows).

#define CE_MAX_WATER 4

uniform int uMediumActive;            // 1 when the camera is in a non-water volume
uniform vec3 uMediumExtinction;       // 1/m per channel
uniform vec3 uMediumScatter;
uniform float uMediumAnisotropy;
uniform float uMediumHeightFalloff;
uniform float uMediumHeightBase;
uniform float uMediumNoise;
uniform float uMediumNoiseScale;
uniform vec3 uMediumWind;
uniform float uMediumAmbient;         // extra ambient inside (also lights surfaces)
uniform float uMediumShafts;

uniform int uWaterCount;
uniform vec3 uWaterMin[CE_MAX_WATER];
uniform vec3 uWaterMax[CE_MAX_WATER];   // y is the surface
uniform vec3 uWaterExtinction[CE_MAX_WATER];
uniform vec3 uWaterScatter[CE_MAX_WATER];
uniform float uWaterShafts[CE_MAX_WATER];
uniform float uWaterCaustics[CE_MAX_WATER];

uniform vec3 uMediumSunDirection;     // the way sunlight travels
uniform vec3 uMediumSunColour;        // colour times intensity
uniform float uMediumAmbientLight;    // the scene's ambient level
uniform float uMediumTime;
uniform int uMediumSteps;             // volumetric quality: 0 = analytic only, else ray-march steps for shafts and noise

float MediumSunVisibility(vec3 p);

float MediumHash(vec3 p) {
    p = fract(p * 0.3183099 + vec3(0.1, 0.2, 0.3));
    p *= 17.0;
    return fract(p.x * p.y * p.z * (p.x + p.y + p.z));
}

float MediumNoise(vec3 p) {
    vec3 i = floor(p), f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(mix(MediumHash(i + vec3(0, 0, 0)), MediumHash(i + vec3(1, 0, 0)), f.x),
                   mix(MediumHash(i + vec3(0, 1, 0)), MediumHash(i + vec3(1, 1, 0)), f.x), f.y),
               mix(mix(MediumHash(i + vec3(0, 0, 1)), MediumHash(i + vec3(1, 0, 1)), f.x),
                   mix(MediumHash(i + vec3(0, 1, 1)), MediumHash(i + vec3(1, 1, 1)), f.x), f.y), f.z);
}

// Henyey-Greenstein phase, normalised so isotropic is 1.
float MediumPhase(float cosine, float g) {
    float g2 = g * g;
    return (1.0 - g2) / pow(max(1.0 + g2 - 2.0 * g * cosine, 1e-4), 1.5);
}

// Atmosphere density at a point, relative to its extinction (height falloff and drifting noise).
float AtmosphereDensity(vec3 p) {
    float d = uMediumHeightFalloff > 0.0 ? exp(-uMediumHeightFalloff * max(p.y - uMediumHeightBase, 0.0)) : 1.0;
    if (uMediumNoise > 0.0) {
        vec3 q = (p - uMediumWind * uMediumTime) / max(uMediumNoiseScale, 0.1);
        float n = MediumNoise(q) * 0.65 + MediumNoise(q * 2.03) * 0.35;
        d *= mix(1.0, n * 2.0, uMediumNoise);
    }
    return d;
}

// The atmosphere's optical depth (times extinction) from a to b: exact for the height falloff, noise only when marching.
float AtmosphereDepth(vec3 a, vec3 b) {
    float len = length(b - a);
    if (uMediumHeightFalloff <= 0.0) return len;
    float ya = max(a.y - uMediumHeightBase, 0.0), yb = max(b.y - uMediumHeightBase, 0.0);
    float dy = yb - ya;
    float ea = exp(-uMediumHeightFalloff * ya);
    if (abs(dy) < 1e-3) return len * ea;
    return len * (ea - exp(-uMediumHeightFalloff * yb)) / (uMediumHeightFalloff * dy);
}

// The part [t0, t1] of the ray a + t (b - a), t in 0..1, inside box i; false when it misses.
bool WaterSpan(int i, vec3 a, vec3 b, out float t0, out float t1) {
    vec3 d = b - a;
    vec3 inv = 1.0 / (abs(d) + vec3(1e-6)) * sign(d + vec3(1e-9));
    vec3 lo = (uWaterMin[i] - a) * inv, hi = (uWaterMax[i] - a) * inv;
    vec3 near = min(lo, hi), far = max(lo, hi);
    t0 = max(max(near.x, near.y), max(near.z, 0.0));
    t1 = min(min(far.x, far.y), min(far.z, 1.0));
    return t1 > t0;
}

// Depth below the surface of the water a point is in, and which body (-1 none).
float WaterDepthAt(vec3 p, out int body) {
    body = -1;
    for (int i = 0; i < CE_MAX_WATER; ++i) {
        if (i >= uWaterCount) break;
        if (all(greaterThanEqual(p, uWaterMin[i])) && all(lessThanEqual(p, uWaterMax[i]))) { body = i; return uWaterMax[i].y - p.y; }
    }
    return 0.0;
}

// Sunlight reaching a point: through the water above it (per channel), plus ripples of focused light on the bottom.
vec3 MediumSunAt(vec3 p, vec3 N) {
    int body;
    float depth = WaterDepthAt(p, body);
    if (body < 0) return vec3(1.0);
    vec3 through = exp(-uWaterExtinction[body] * depth);
    float caustic = 0.0;
    if (uWaterCaustics[body] > 0.0) {
        vec2 q = p.xz * 1.7;
        float t = uMediumTime * 0.9;
        float w = sin(q.x + t) * sin(q.y * 1.3 - t * 0.7) + sin((q.x + q.y) * 1.9 + t * 1.3) * 0.6 + sin((q.x - q.y) * 2.6 - t) * 0.4;
        caustic = pow(clamp(w * 0.5 + 0.5, 0.0, 1.0), 6.0) * 2.5 * uWaterCaustics[body] * clamp(N.y, 0.0, 1.0);
    }
    return through * (1.0 + caustic);
}

// The colour of a surface seen from the eye through the media between them. `sky` for rays that end at the sky.
vec3 ApplyMedium(vec3 colour, vec3 worldPos, vec3 cameraPos) {
    vec3 ray = worldPos - cameraPos;
    float len = length(ray);
    if (len < 1e-4) return colour;
    vec3 dir = ray / len;
    float cosine = dot(dir, -normalize(uMediumSunDirection));
    vec3 ambient = vec3(max(uMediumAmbientLight, 0.03) + uMediumAmbient);
    vec3 transmit = vec3(1.0);
    vec3 inscatter = vec3(0.0);
    // Atmosphere.
    if (uMediumActive == 1) {
        vec3 tau = uMediumExtinction * AtmosphereDepth(cameraPos, worldPos);
        vec3 t = exp(-tau);
        vec3 sun = uMediumSunColour * MediumPhase(cosine, uMediumAnisotropy) * 0.25;
        float lit = 1.0;
#ifndef CE_MEDIUM_ANALYTIC
        if (uMediumSteps > 0 && (uMediumShafts > 0.0 || uMediumNoise > 0.0)) {
            // March: shadowed sun and noisy density along the ray.
            float acc = 0.0, densitySum = 0.0;
            float stepLen = len / float(uMediumSteps);
            float jitter = MediumHash(worldPos * 7.13 + uMediumTime);
            for (int s = 0; s < 64; ++s) {
                if (s >= uMediumSteps) break;
                vec3 p = cameraPos + dir * ((float(s) + jitter) * stepLen);
                float density = AtmosphereDensity(p);
                densitySum += density;
                acc += density * mix(1.0, MediumSunVisibility(p), uMediumShafts);
            }
            lit = densitySum > 0.0 ? acc / densitySum : 1.0;
            // Noise changes how much medium the ray crosses, not only how it is lit.
            if (uMediumNoise > 0.0) t = exp(-tau * (densitySum / float(uMediumSteps)) / max(AtmosphereDepth(cameraPos, worldPos) / len, 1e-3));
        }
#endif
        inscatter = uMediumScatter * (ambient + sun * lit) * (1.0 - t);
        transmit = t;
    }
    // Water, body by body, along the stretch of the ray inside it.
    for (int i = 0; i < CE_MAX_WATER; ++i) {
        if (i >= uWaterCount) break;
        float t0, t1;
        if (!WaterSpan(i, cameraPos, worldPos, t0, t1)) continue;
        float inside = (t1 - t0) * len;
        vec3 t = exp(-uWaterExtinction[i] * inside);
        vec3 mid = cameraPos + ray * (0.5 * (t0 + t1));
        vec3 down = exp(-uWaterExtinction[i] * max(uWaterMax[i].y - mid.y, 0.0));   // light left at that depth
        float lit = 1.0;
#ifndef CE_MEDIUM_ANALYTIC
        if (uMediumSteps > 0 && uWaterShafts[i] > 0.0) {
            float acc = 0.0;
            int steps = max(uMediumSteps / 2, 4);
            float jitter = MediumHash(worldPos * 3.7 + uMediumTime);
            for (int s = 0; s < 32; ++s) {
                if (s >= steps) break;
                vec3 p = cameraPos + ray * mix(t0, t1, (float(s) + jitter) / float(steps));
                acc += MediumSunVisibility(p);
            }
            lit = mix(1.0, acc / float(steps), uWaterShafts[i]);
            // Shafts read as moving light: ripple the sun under the surface like the caustics do.
            lit *= 0.75 + 0.25 * sin(dot(mid.xz, vec2(0.8, 1.1)) + uMediumTime * 1.3);
        }
#endif
        vec3 sun = uMediumSunColour * MediumPhase(cosine, 0.6) * 0.25 * lit;
        vec3 s = uWaterScatter[i] * (ambient + sun) * down * (1.0 - t);
        inscatter = inscatter * t + s;   // what was scattered before the water is dimmed by it
        transmit *= t;
    }
    return colour * transmit + inscatter;
}
