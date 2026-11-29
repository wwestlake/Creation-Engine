#include "Character/HumanoidLocomotionClips.h"

#include <array>
#include <cmath>
#include <functional>
#include <string>
#include <unordered_map>

namespace ce::character
{
namespace
{
struct Quat
{
    float x = 0.0f, y = 0.0f, z = 0.0f, w = 1.0f;
};

Quat Mul(const Quat& a, const Quat& b)
{
    return { a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
             a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
             a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
             a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z };
}

Quat Conj(const Quat& q) { return { -q.x, -q.y, -q.z, q.w }; }

Quat Normalized(Quat q)
{
    const float length = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (length > 0.0f) { q.x /= length; q.y /= length; q.z /= length; q.w /= length; }
    return q;
}

Quat AxisAngle(float ax, float ay, float az, float radians)
{
    const float half = radians * 0.5f;
    const float s = std::sin(half);
    return { ax * s, ay * s, az * s, std::cos(half) };
}

// World-axis rotations in the skeleton's source frame (+Z up, -Y forward,
// +X toward the character's left).
Quat RotX(float radians) { return AxisAngle(1.0f, 0.0f, 0.0f, radians); }
Quat RotY(float radians) { return AxisAngle(0.0f, 1.0f, 0.0f, radians); }
Quat RotZ(float radians) { return AxisAngle(0.0f, 0.0f, 1.0f, radians); }

// Rotation part of a (possibly uniformly scaled) matrix, JUCE column-major.
Quat RotationOf(const juce::Matrix3D<float>& matrix)
{
    const auto column = [&matrix](int start) {
        const float length = std::sqrt(matrix.mat[start] * matrix.mat[start] +
                                       matrix.mat[start + 1] * matrix.mat[start + 1] +
                                       matrix.mat[start + 2] * matrix.mat[start + 2]);
        const float inverse = length > 0.0f ? 1.0f / length : 1.0f;
        return std::array<float, 3>{ matrix.mat[start] * inverse, matrix.mat[start + 1] * inverse,
                                     matrix.mat[start + 2] * inverse };
    };
    const auto c0 = column(0), c1 = column(4), c2 = column(8);
    const float m00 = c0[0], m10 = c0[1], m20 = c0[2];
    const float m01 = c1[0], m11 = c1[1], m21 = c1[2];
    const float m02 = c2[0], m12 = c2[1], m22 = c2[2];
    const float trace = m00 + m11 + m22;
    Quat q;
    if (trace > 0.0f)
    {
        const float s = std::sqrt(trace + 1.0f) * 2.0f;
        q = { (m21 - m12) / s, (m02 - m20) / s, (m10 - m01) / s, 0.25f * s };
    }
    else if (m00 > m11 && m00 > m22)
    {
        const float s = std::sqrt(1.0f + m00 - m11 - m22) * 2.0f;
        q = { 0.25f * s, (m01 + m10) / s, (m02 + m20) / s, (m21 - m12) / s };
    }
    else if (m11 > m22)
    {
        const float s = std::sqrt(1.0f + m11 - m00 - m22) * 2.0f;
        q = { (m01 + m10) / s, 0.25f * s, (m12 + m21) / s, (m02 - m20) / s };
    }
    else
    {
        const float s = std::sqrt(1.0f + m22 - m00 - m11) * 2.0f;
        q = { (m02 + m20) / s, (m12 + m21) / s, 0.25f * s, (m10 - m01) / s };
    }
    return Normalized(q);
}

constexpr float kPi = 3.14159265358979f;
constexpr float kArmDown = 1.25f; // T-pose arms to the sides of the body.

// A pose delta per joint name for one clip at phase p in [0, 2*pi).
using DeltaFn = std::function<Quat(const std::string& joint, float phase)>;

struct ClipSpec
{
    const char* name;
    float duration;
    DeltaFn delta;
};

Quat ArmDown(const std::string& joint)
{
    return joint == "upperarm_l" ? RotY(kArmDown) : RotY(-kArmDown);
}

bool IsArm(const std::string& joint) { return joint == "upperarm_l" || joint == "upperarm_r"; }

Quat LocomotionDelta(const std::string& joint, float phase, float legSwing, float knee, float armSwing,
                     float elbow, float lean, float twist)
{
    const float s = std::sin(phase);
    const float c = std::cos(phase);
    if (joint == "thigh_l") return RotX(-legSwing * s);
    if (joint == "thigh_r") return RotX(legSwing * s);
    if (joint == "calf_l") return RotX(knee * (0.5f + 0.5f * c) + 0.05f);
    if (joint == "calf_r") return RotX(knee * (0.5f - 0.5f * c) + 0.05f);
    if (joint == "upperarm_l") return Mul(RotX(armSwing * s), ArmDown(joint));
    if (joint == "upperarm_r") return Mul(RotX(-armSwing * s), ArmDown(joint));
    if (joint == "lowerarm_l" || joint == "lowerarm_r") return RotX(-elbow);
    if (joint == "spine_02") return RotX(lean);
    if (joint == "spine_03") return RotZ(twist * s);
    if (joint == "pelvis") return RotZ(-twist * s);
    return {};
}

std::vector<ClipSpec> Specs()
{
    return {
        { "Idle", 3.0f,
          [](const std::string& joint, float phase) {
              if (IsArm(joint)) return ArmDown(joint);
              if (joint == "lowerarm_l" || joint == "lowerarm_r") return RotX(-0.12f);
              if (joint == "spine_03") return RotX(0.025f * std::sin(phase));
              if (joint == "head") return RotX(-0.015f * std::sin(phase));
              return Quat{};
          } },
        { "Walk", 1.0f,
          [](const std::string& joint, float phase) {
              return LocomotionDelta(joint, phase, 0.5f, 0.9f, 0.4f, 0.3f, 0.03f, 0.10f);
          } },
        { "Run", 0.7f,
          [](const std::string& joint, float phase) {
              return LocomotionDelta(joint, phase, 0.9f, 1.5f, 0.8f, 1.3f, 0.22f, 0.18f);
          } },
        { "Jump", 1.0f,
          [](const std::string& joint, float) {
              if (joint == "thigh_l" || joint == "thigh_r") return RotX(-0.6f);
              if (joint == "calf_l" || joint == "calf_r") return RotX(1.0f);
              if (IsArm(joint)) return Mul(RotX(-0.9f), ArmDown(joint));
              if (joint == "lowerarm_l" || joint == "lowerarm_r") return RotX(-0.4f);
              return Quat{};
          } },
        { "Fall", 1.0f,
          [](const std::string& joint, float phase) {
              const float flutter = 0.05f * std::sin(phase);
              if (joint == "thigh_l") return RotX(-0.25f + flutter);
              if (joint == "thigh_r") return RotX(0.1f - flutter);
              if (joint == "calf_l" || joint == "calf_r") return RotX(0.4f);
              if (joint == "upperarm_l") return RotY(0.65f + flutter);
              if (joint == "upperarm_r") return RotY(-0.65f - flutter);
              if (joint == "lowerarm_l" || joint == "lowerarm_r") return RotX(-0.3f);
              return Quat{};
          } },
    };
}
} // namespace

std::shared_ptr<std::vector<AnimationClip>> BuildHumanoidLocomotionClips(const scene::Skeleton& skeleton)
{
    std::unordered_map<std::string, int> indexByName;
    for (std::size_t i = 0; i < skeleton.joints.size(); ++i)
        indexByName[skeleton.joints[i].name.toStdString()] = static_cast<int>(i);
    for (const char* required : { "pelvis", "thigh_l", "thigh_r", "calf_l", "calf_r", "upperarm_l", "upperarm_r" })
        if (indexByName.find(required) == indexByName.end())
            return nullptr;

    // World bind rotation of every joint's PARENT, in the chain frame. A root
    // joint's parent frame is its rootParentBindTransform.
    std::vector<Quat> worldBind(skeleton.joints.size());
    std::vector<bool> resolved(skeleton.joints.size(), false);
    const std::function<Quat(int)> resolve = [&](int index) -> Quat {
        if (resolved[static_cast<std::size_t>(index)]) return worldBind[static_cast<std::size_t>(index)];
        const auto& joint = skeleton.joints[static_cast<std::size_t>(index)];
        const Quat local{ joint.bindRotation[0], joint.bindRotation[1], joint.bindRotation[2], joint.bindRotation[3] };
        const Quat parent = joint.parentIndex >= 0 ? resolve(joint.parentIndex)
                                                    : RotationOf(joint.rootParentBindTransform);
        worldBind[static_cast<std::size_t>(index)] = Normalized(Mul(parent, local));
        resolved[static_cast<std::size_t>(index)] = true;
        return worldBind[static_cast<std::size_t>(index)];
    };
    for (std::size_t i = 0; i < skeleton.joints.size(); ++i) resolve(static_cast<int>(i));

    auto clips = std::make_shared<std::vector<AnimationClip>>();
    constexpr int kKeys = 16;
    for (const auto& spec : Specs())
    {
        AnimationClip clip;
        clip.name = spec.name;
        clip.duration = spec.duration;
        for (std::size_t i = 0; i < skeleton.joints.size(); ++i)
        {
            const auto& joint = skeleton.joints[i];
            const auto name = joint.name.toStdString();
            AnimationChannel channel;
            channel.jointIndex = static_cast<int>(i);
            channel.path = AnimationChannel::Path::Rotation;
            channel.interpolation = AnimationInterpolation::Linear;

            const Quat parentWorld = joint.parentIndex >= 0 ? worldBind[static_cast<std::size_t>(joint.parentIndex)]
                                                             : RotationOf(joint.rootParentBindTransform);
            const Quat bindLocal{ joint.bindRotation[0], joint.bindRotation[1], joint.bindRotation[2],
                                  joint.bindRotation[3] };
            bool animated = false;
            Quat previous;
            for (int key = 0; key <= kKeys; ++key)
            {
                const float phase = 2.0f * kPi * static_cast<float>(key) / static_cast<float>(kKeys);
                const Quat delta = spec.delta(name, phase);
                if (delta.x != 0.0f || delta.y != 0.0f || delta.z != 0.0f) animated = true;
                // local = parent^-1 * delta * parent * bindLocal: the world-frame
                // delta expressed in this joint's parent space.
                Quat local = Normalized(Mul(Mul(Mul(Conj(parentWorld), delta), parentWorld), bindLocal));
                if (key > 0 && (local.x * previous.x + local.y * previous.y + local.z * previous.z +
                                local.w * previous.w) < 0.0f)
                    local = { -local.x, -local.y, -local.z, -local.w };
                previous = local;
                channel.times.push_back(spec.duration * static_cast<float>(key) / static_cast<float>(kKeys));
                channel.values.insert(channel.values.end(), { local.x, local.y, local.z, local.w });
            }
            if (animated) clip.channels.push_back(std::move(channel));
        }
        clips->push_back(std::move(clip));
    }
    return clips;
}

} // namespace ce::character
