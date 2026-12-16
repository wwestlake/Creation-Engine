// Human shape in the imported MakeHuman bind space, before the skin palette.
// The rest-space pivot zones keep the wrist, feet and head attachment points
// stable while changing the silhouette between the existing joints.
uniform vec4 uHumanMorphBasis;
uniform vec4 uHumanMorphBody;
uniform vec4 uHumanMorphFace;

float HumanBand(float x, vec4 limits) {
    return smoothstep(limits.x, limits.y, x) * (1.0 - smoothstep(limits.z, limits.w, x));
}

vec3 MorphHumanVertex(vec3 p, out vec3 normalScale) {
    normalScale = vec3(1.0);
    float span = uHumanMorphBasis.x;
    if (span <= 0.0) return p;
    float bottom = uHumanMorphBasis.y;
    vec3 q = vec3(p.x, p.z - bottom, -p.y) / span;
    float y = q.y;
    float torso = HumanBand(y, vec4(0.43, 0.54, 0.79, 0.889));
    float waist = HumanBand(y, vec4(0.48, 0.54, 0.64, 0.75));
    float shoulders = HumanBand(y, vec4(0.60, 0.72, 0.81, 0.88));
    float thighs = HumanBand(y, vec4(0.12, 0.22, 0.42, 0.55));
    float jaw = HumanBand(y, vec4(0.873, 0.894, 0.920, 0.947));
    float centre = 1.0 - smoothstep(0.0, 0.00045, q.x * q.x);
    float front = smoothstep(0.018, 0.044, q.z);
    float nose = front * centre * HumanBand(y, vec4(0.902, 0.914, 0.926, 0.945));
    float arm = 1.0 - smoothstep(0.15, 0.24, abs(q.x));
    float xScale = 1.0 + arm * (uHumanMorphBody.x * (waist * 0.25 + thighs * 0.12)
        + shoulders * (0.18 * uHumanMorphBody.y + uHumanMorphBody.w))
        + jaw * (0.24 * uHumanMorphFace.x + uHumanMorphFace.w);
    float zScale = 1.0 + arm * (uHumanMorphBody.x * 0.23 * torso + uHumanMorphBody.y * 0.12 * shoulders);
    q.x *= xScale;
    q.z = q.z * zScale + nose * uHumanMorphFace.y * 0.025;
    q.y += uHumanMorphBody.z * 0.065 * HumanBand(y, vec4(0.01, 0.36, 0.53, 0.92))
           - uHumanMorphFace.z * 0.015 * jaw * front * centre;
    float crop = 1.0;
    if (uHumanMorphBasis.z > 0.5) {
        crop = 0.82 + uHumanMorphBasis.w * 0.055;
        float sweep = (mod(uHumanMorphBasis.w, 3.0) - 1.0) * smoothstep(0.861, 0.913, y) * 0.012;
        q.x = q.x * crop + sweep;
        q.y = 0.935 + (q.y - 0.935) * crop;
        q.z *= crop;
    }
    normalScale = vec3(xScale * crop, zScale * crop, crop);
    return vec3(q.x * span, -q.z * span, q.y * span + bottom);
}
