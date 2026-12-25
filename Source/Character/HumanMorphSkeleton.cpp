#include "Character/HumanMorphSkeleton.h"

#include "Animation/AnimationRig.h"

#include <algorithm>
#include <cmath>

namespace ce::character
{
namespace
{
float SmoothStep(float edge0, float edge1, float x)
{
    const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

float Band(float x, float a, float b, float c, float d)
{
    return SmoothStep(a, b, x) * (1.0f - SmoothStep(c, d, x));
}

juce::Vector3D<float> Apply(const juce::Matrix3D<float>& m, const juce::Vector3D<float>& p)
{
    return { m.mat[0] * p.x + m.mat[4] * p.y + m.mat[8] * p.z + m.mat[12],
             m.mat[1] * p.x + m.mat[5] * p.y + m.mat[9] * p.z + m.mat[13],
             m.mat[2] * p.x + m.mat[6] * p.y + m.mat[10] * p.z + m.mat[14] };
}

juce::Vector3D<float> ApplyLinear(const juce::Matrix3D<float>& m, const juce::Vector3D<float>& v)
{
    return { m.mat[0] * v.x + m.mat[4] * v.y + m.mat[8] * v.z,
             m.mat[1] * v.x + m.mat[5] * v.y + m.mat[9] * v.z,
             m.mat[2] * v.x + m.mat[6] * v.y + m.mat[10] * v.z };
}

// Inverse of an affine matrix; identity when singular.
juce::Matrix3D<float> Inverse(const juce::Matrix3D<float>& m)
{
    const float a = m.mat[0], b = m.mat[4], c = m.mat[8];
    const float d = m.mat[1], e = m.mat[5], f = m.mat[9];
    const float g = m.mat[2], h = m.mat[6], i = m.mat[10];
    const float A = e * i - f * h, B = -(d * i - f * g), C = d * h - e * g;
    const float det = a * A + b * B + c * C;
    if (std::abs(det) < 1e-12f) return {};
    const float s = 1.0f / det;
    const float r00 = A * s, r01 = -(b * i - c * h) * s, r02 = (b * f - c * e) * s;
    const float r10 = B * s, r11 = (a * i - c * g) * s, r12 = -(a * f - c * d) * s;
    const float r20 = C * s, r21 = -(a * h - b * g) * s, r22 = (a * e - b * d) * s;
    const float tx = m.mat[12], ty = m.mat[13], tz = m.mat[14];
    float out[16] = { r00, r10, r20, 0.0f, r01, r11, r21, 0.0f, r02, r12, r22, 0.0f,
                      -(r00 * tx + r01 * ty + r02 * tz), -(r10 * tx + r11 * ty + r12 * tz),
                      -(r20 * tx + r21 * ty + r22 * tz), 1.0f };
    return juce::Matrix3D<float>(out);
}
} // namespace

juce::Vector3D<float> MorphHumanPoint(const HumanMorph& morph, juce::Vector3D<float> p)
{
    const float span = morph.basis[0];
    if (span <= 0.0f) return p;
    const float bottom = morph.basis[1];
    float qx = p.x / span, qy = (p.z - bottom) / span, qz = -p.y / span;
    const float y = qy;
    const float torso = Band(y, 0.43f, 0.54f, 0.79f, 0.889f);
    const float waist = Band(y, 0.48f, 0.54f, 0.64f, 0.75f);
    const float shoulders = Band(y, 0.60f, 0.72f, 0.81f, 0.88f);
    const float thighs = Band(y, 0.12f, 0.22f, 0.42f, 0.55f);
    const float jaw = Band(y, 0.873f, 0.894f, 0.920f, 0.947f);
    const float centre = 1.0f - SmoothStep(0.0f, 0.00045f, qx * qx);
    const float front = SmoothStep(0.018f, 0.044f, qz);
    const float nose = front * centre * Band(y, 0.902f, 0.914f, 0.926f, 0.945f);
    const float arm = 1.0f - SmoothStep(0.15f, 0.24f, std::abs(qx));
    const auto& body = morph.body;
    const auto& face = morph.face;
    const float xScale = 1.0f + arm * (body[0] * (waist * 0.25f + thighs * 0.12f) + shoulders * (0.18f * body[1] + body[3]))
                         + jaw * (0.24f * face[0] + face[3]);
    const float zScale = 1.0f + arm * (body[0] * 0.23f * torso + body[1] * 0.12f * shoulders);
    qx *= xScale;
    qz = qz * zScale + nose * face[1] * 0.025f;
    qy += body[2] * 0.065f * Band(y, 0.01f, 0.36f, 0.53f, 0.92f) - face[2] * 0.015f * jaw * front * centre;
    if (morph.basis[2] > 0.5f) {
        const float crop = 0.82f + morph.basis[3] * 0.055f;
        const float sweep = (std::fmod(morph.basis[3], 3.0f) - 1.0f) * SmoothStep(0.861f, 0.913f, y) * 0.012f;
        qx = qx * crop + sweep;
        qy = 0.935f + (qy - 0.935f) * crop;
        qz *= crop;
    }
    return { qx * span, -qz * span, qy * span + bottom };
}

int AdaptSkeletonToHumanMorph(const scene::Skeleton& original, const HumanMorph& morph, scene::Skeleton& adapted)
{
    adapted = original;
    HumanMorph bodyShape = morph;
    bodyShape.basis[2] = 0.0f;   // the skeleton follows the body, never the hair crop
    const auto count = original.joints.size();
    if (count == 0 || bodyShape.basis[0] <= 0.0f) return 0;

    std::vector<juce::Vector3D<float>> meshDelta(count);
    for (std::size_t j = 0; j < count; ++j) {
        const auto bindInMesh = Apply(Inverse(original.joints[j].inverseBindMatrix), {});
        meshDelta[j] = MorphHumanPoint(bodyShape, bindInMesh) - bindInMesh;
    }
    return AdaptSkeletonToMeshDeltas(original, meshDelta, adapted);
}

int AdaptSkeletonToMeshDeltas(const scene::Skeleton& original, const std::vector<juce::Vector3D<float>>& meshDelta, scene::Skeleton& adapted)
{
    adapted = original;
    const auto count = original.joints.size();
    if (count == 0 || meshDelta.size() != count) return 0;
    const auto model = animation::JointModelMatrices(original, animation::BindPose(original));
    if (model.size() != count) return 0;
    // Per joint: the move in skeleton (model) space.
    std::vector<juce::Vector3D<float>> modelDelta(count);
    int moved = 0;
    for (std::size_t j = 0; j < count; ++j) {
        const auto& joint = original.joints[j];
        // Bind skinning matrix: mesh space to model space for this joint.
        const auto skin = model[j] * joint.inverseBindMatrix;
        modelDelta[j] = ApplyLinear(skin, meshDelta[j]);
        if (modelDelta[j].length() > 1.0e-4f) ++moved;
    }
    for (std::size_t j = 0; j < count; ++j) {
        const auto& joint = original.joints[j];
        auto& out = adapted.joints[j];
        const int parent = joint.parentIndex;
        const bool hasParent = parent >= 0 && static_cast<std::size_t>(parent) < count;
        const auto& parentModel = hasParent ? model[static_cast<std::size_t>(parent)] : joint.rootParentBindTransform;
        const auto relative = modelDelta[j] - (hasParent ? modelDelta[static_cast<std::size_t>(parent)] : juce::Vector3D<float>{});
        const auto local = ApplyLinear(Inverse(parentModel), relative);
        out.bindTranslation = joint.bindTranslation + local;
        out.animatedTranslationOffset = joint.animatedTranslationOffset + local;
        out.localBindTransform.mat[12] += local.x;
        out.localBindTransform.mat[13] += local.y;
        out.localBindTransform.mat[14] += local.z;
        // inverseBind'(x) = inverseBind(x - meshDelta): the bind skin matrix stays as imported.
        const auto shift = ApplyLinear(joint.inverseBindMatrix, meshDelta[j]);
        out.inverseBindMatrix.mat[12] -= shift.x;
        out.inverseBindMatrix.mat[13] -= shift.y;
        out.inverseBindMatrix.mat[14] -= shift.z;
    }
    return moved;
}
} // namespace ce::character
