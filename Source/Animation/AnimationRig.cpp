#include "Animation/AnimationRig.h"

#include "Scene/AnimationSampler.h"
#include "Scene/TransformHierarchy.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>

namespace ce::animation
{
namespace
{
constexpr float kPi = 3.14159265358979f;

Quaternion Mul(const Quaternion& a, const Quaternion& b)
{
    return { a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
             a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
             a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
             a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w };
}

Quaternion Conj(const Quaternion& q) { return { q.w, -q.x, -q.y, -q.z }; }

Quaternion Nlerp(const Quaternion& a, Quaternion b, float t)
{
    if (a.w * b.w + a.x * b.x + a.y * b.y + a.z * b.z < 0.0f) b = { -b.w, -b.x, -b.y, -b.z };
    return Quaternion{ a.w + (b.w - a.w) * t, a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t }.normalized();
}

Vec3 Lerp(Vec3 a, Vec3 b, float t) { return a + (b - a) * t; }

// A fraction of a rotation (the same axis, `share` of the angle).
Quaternion Partial(Quaternion q, float share)
{
    q = q.normalized();
    if (q.w < 0.0f) q = { -q.w, -q.x, -q.y, -q.z };
    const float angle = 2.0f * std::acos(std::clamp(q.w, -1.0f, 1.0f));
    if (angle < 1e-6f) return {};
    return Quaternion::fromAxisAngle({ q.x, q.y, q.z }, angle * share);
}

Vec3 Point(const juce::Matrix3D<float>& m, Vec3 p)
{
    return { m.mat[0] * p.x + m.mat[4] * p.y + m.mat[8] * p.z + m.mat[12],
             m.mat[1] * p.x + m.mat[5] * p.y + m.mat[9] * p.z + m.mat[13],
             m.mat[2] * p.x + m.mat[6] * p.y + m.mat[10] * p.z + m.mat[14] };
}

Vec3 Direction(const juce::Matrix3D<float>& m, Vec3 d)
{
    return { m.mat[0] * d.x + m.mat[4] * d.y + m.mat[8] * d.z,
             m.mat[1] * d.x + m.mat[5] * d.y + m.mat[9] * d.z,
             m.mat[2] * d.x + m.mat[6] * d.y + m.mat[10] * d.z };
}

Vec3 Translation(const juce::Matrix3D<float>& m) { return { m.mat[12], m.mat[13], m.mat[14] }; }

// Inverse of an affine matrix (rotation, scale and translation).
juce::Matrix3D<float> AffineInverse(const juce::Matrix3D<float>& m)
{
    const float a = m.mat[0], b = m.mat[4], c = m.mat[8];
    const float d = m.mat[1], e = m.mat[5], f = m.mat[9];
    const float g = m.mat[2], h = m.mat[6], i = m.mat[10];
    const float A = e * i - f * h, B = -(d * i - f * g), C = d * h - e * g;
    const float det = a * A + b * B + c * C;
    if (std::abs(det) < 1e-12f) return {};
    const float s = 1.0f / det;
    // Rows of the inverse 3x3.
    const float r00 = A * s, r01 = -(b * i - c * h) * s, r02 = (b * f - c * e) * s;
    const float r10 = B * s, r11 = (a * i - c * g) * s, r12 = -(a * f - c * d) * s;
    const float r20 = C * s, r21 = -(a * h - b * g) * s, r22 = (a * e - b * d) * s;
    const float tx = m.mat[12], ty = m.mat[13], tz = m.mat[14];
    float out[16] = { r00, r10, r20, 0.0f, r01, r11, r21, 0.0f, r02, r12, r22, 0.0f,
                      -(r00 * tx + r01 * ty + r02 * tz), -(r10 * tx + r11 * ty + r12 * tz), -(r20 * tx + r21 * ty + r22 * tz), 1.0f };
    return juce::Matrix3D<float>(out);
}

// The rotation of a matrix that may carry scale.
Quaternion RotationOf(const juce::Matrix3D<float>& m)
{
    Vec3 c0{ m.mat[0], m.mat[1], m.mat[2] }, c1{ m.mat[4], m.mat[5], m.mat[6] }, c2{ m.mat[8], m.mat[9], m.mat[10] };
    c0 = c0.normalized(); c1 = c1.normalized(); c2 = c2.normalized();
    const float m00 = c0.x, m10 = c0.y, m20 = c0.z, m01 = c1.x, m11 = c1.y, m21 = c1.z, m02 = c2.x, m12 = c2.y, m22 = c2.z;
    const float trace = m00 + m11 + m22;
    Quaternion q;
    if (trace > 0.0f) {
        const float s = std::sqrt(trace + 1.0f) * 2.0f;
        q = { 0.25f * s, (m21 - m12) / s, (m02 - m20) / s, (m10 - m01) / s };
    } else if (m00 > m11 && m00 > m22) {
        const float s = std::sqrt(1.0f + m00 - m11 - m22) * 2.0f;
        q = { (m21 - m12) / s, 0.25f * s, (m01 + m10) / s, (m02 + m20) / s };
    } else if (m11 > m22) {
        const float s = std::sqrt(1.0f + m11 - m00 - m22) * 2.0f;
        q = { (m02 - m20) / s, (m01 + m10) / s, 0.25f * s, (m12 + m21) / s };
    } else {
        const float s = std::sqrt(1.0f + m22 - m00 - m11) * 2.0f;
        q = { (m10 - m01) / s, (m02 + m20) / s, (m12 + m21) / s, 0.25f * s };
    }
    return q.normalized();
}

juce::Matrix3D<float> Compose(const JointPose& p)
{
    const auto q = p.r.normalized();
    const float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
    const float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
    const float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
    float m[16] = { (1.0f - 2.0f * (yy + zz)) * p.s.x, 2.0f * (xy + wz) * p.s.x, 2.0f * (xz - wy) * p.s.x, 0.0f,
                    2.0f * (xy - wz) * p.s.y, (1.0f - 2.0f * (xx + zz)) * p.s.y, 2.0f * (yz + wx) * p.s.y, 0.0f,
                    2.0f * (xz + wy) * p.s.z, 2.0f * (yz - wx) * p.s.z, (1.0f - 2.0f * (xx + yy)) * p.s.z, 0.0f,
                    p.t.x, p.t.y, p.t.z, 1.0f };
    return juce::Matrix3D<float>(m);
}

juce::Matrix3D<float> ParentModel(const scene::Skeleton& skeleton, const std::vector<juce::Matrix3D<float>>& model, int joint)
{
    const int parent = skeleton.joints[static_cast<std::size_t>(joint)].parentIndex;
    return parent >= 0 && static_cast<std::size_t>(parent) < model.size() ? model[static_cast<std::size_t>(parent)]
                                                                           : skeleton.joints[static_cast<std::size_t>(joint)].rootParentBindTransform;
}

// Turns one joint by `delta`, a rotation in skeleton space.
void RotateJointInModel(const scene::Skeleton& skeleton, Pose& pose, const std::vector<juce::Matrix3D<float>>& model, int joint,
                        const Quaternion& delta)
{
    const auto parent = RotationOf(ParentModel(skeleton, model, joint));
    auto& local = pose[static_cast<std::size_t>(joint)].r;
    local = Mul(Mul(Mul(Conj(parent), delta), parent), local).normalized();
}

Vec3 ToAnimation(const engine::Vec3& v) { return { v.x, v.y, v.z }; }
engine::Vec3 ToEngine(const Vec3& v) { return { v.x, v.y, v.z }; }

entt::entity FindNamedEntity(const entt::registry& registry, const juce::String& reference)
{
    for (const auto [entity, id] : registry.view<const scene::InstanceId>().each())
        if (id.value == reference) return entity;
    for (const auto [entity, name] : registry.view<const scene::Name>().each())
        if (name.value == reference) return entity;
    return entt::null;
}

int FindClip(const std::vector<AnimationClip>& clips, const juce::String& name)
{
    for (std::size_t i = 0; i < clips.size(); ++i)
        if (clips[i].name == name) return static_cast<int>(i);
    for (std::size_t i = 0; i < clips.size(); ++i)   // imported clip names may carry an armature prefix ("Armature|Walk")
        if (clips[i].name.endsWithIgnoreCase("|" + name) || clips[i].name.equalsIgnoreCase(name)) return static_cast<int>(i);
    return -1;
}

juce::String Signature(const scene::AnimationRig& rig, std::size_t joints, std::size_t clips)
{
    juce::String s;
    s << static_cast<int>(joints) << "/" << static_cast<int>(clips) << "|";
    for (const auto& l : rig.layers) s << l.name << ";" << l.clip << ";" << l.blend << ";" << l.mask << "|";
    for (const auto& k : rig.iks) s << k.name << ";" << k.root << ";" << k.tip << ";" << (k.lookAt ? 1 : 0) << "|";
    for (const auto& h : rig.hitBoxes) s << h.joint << ";" << h.to << "|";
    return s;
}

void Parse(const scene::AnimationRig& rig, scene::AnimationRigState& state, const scene::Skeleton& skeleton,
           const std::vector<AnimationClip>& clips)
{
    state.problems.clear();
    state.parsed.assign(rig.layers.size(), {});
    for (std::size_t i = 0; i < rig.layers.size(); ++i) {
        const auto& layer = rig.layers[i];
        auto& parsed = state.parsed[i];
        if (layer.blend.isNotEmpty()) {
            juce::StringArray items;
            items.addTokens(layer.blend, " ,;", "");
            items.removeEmptyStrings();
            for (const auto& item : items) {
                const auto clipName = item.upToFirstOccurrenceOf("@", false, false);
                const int clip = FindClip(clips, clipName);
                if (clip < 0) { state.problems.push_back("layer " + layer.name + ": no clip " + clipName); continue; }
                parsed.samples.emplace_back(clip, item.fromFirstOccurrenceOf("@", false, false).getFloatValue());
            }
            std::sort(parsed.samples.begin(), parsed.samples.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
        } else if (layer.clip.isNotEmpty()) {
            parsed.clip = FindClip(clips, layer.clip);
            if (parsed.clip < 0) state.problems.push_back("layer " + layer.name + ": no clip " + layer.clip);
        }
        if (layer.mask.isNotEmpty()) {
            juce::StringArray unknown;
            parsed.mask = MaskFromRoots(skeleton, layer.mask, unknown);
            for (const auto& u : unknown) state.problems.push_back("layer " + layer.name + ": no joint " + u);
        }
    }
    state.parsedIks.assign(rig.iks.size(), {});
    for (std::size_t i = 0; i < rig.iks.size(); ++i) {
        const auto& ik = rig.iks[i];
        const int tip = FindJoint(skeleton, ik.tip);
        if (tip < 0) { state.problems.push_back("ik " + ik.name + ": no joint " + ik.tip); continue; }
        std::vector<int> chain{ tip };
        if (ik.root.isNotEmpty() && ik.root != ik.tip) {
            const int root = FindJoint(skeleton, ik.root);
            int walk = skeleton.joints[static_cast<std::size_t>(tip)].parentIndex;
            while (walk >= 0 && walk != root) { chain.push_back(walk); walk = skeleton.joints[static_cast<std::size_t>(walk)].parentIndex; }
            if (root < 0 || walk != root) { state.problems.push_back("ik " + ik.name + ": " + ik.root + " is not above " + ik.tip); continue; }
            chain.push_back(root);
        }
        std::reverse(chain.begin(), chain.end());
        if (!ik.lookAt && chain.size() < 2) { state.problems.push_back("ik " + ik.name + ": a chain needs a root above the tip"); continue; }
        state.parsedIks[i].chain = std::move(chain);
    }
    state.parsedHitBoxes.assign(rig.hitBoxes.size(), { -1, -1 });
    for (std::size_t i = 0; i < rig.hitBoxes.size(); ++i) {
        const auto& h = rig.hitBoxes[i];
        const int a = FindJoint(skeleton, h.joint);
        const int b = h.to.isNotEmpty() ? FindJoint(skeleton, h.to) : -1;
        if (a < 0) state.problems.push_back("hit box " + h.name + ": no joint " + h.joint);
        if (h.to.isNotEmpty() && b < 0) state.problems.push_back("hit box " + h.name + ": no joint " + h.to);
        state.parsedHitBoxes[i] = { a, b };
    }
    state.layers.resize(rig.layers.size());
    state.iks.resize(rig.iks.size());
    for (auto& ik : state.iks) ik.lookAxis.clear();
    state.hitBoxes.assign(rig.hitBoxes.size(), {});
}

void Fire(scene::AnimationRigState& state, const juce::String& name, const juce::String& clip)
{
    scene::AnimationRigState::FiredEvent event{ name.toStdString(), clip.toStdString(), ++state.eventsFired };
    state.pending.push_back(event);
    while (state.pending.size() > 64) state.pending.pop_front();
    state.recent.push_back(std::move(event));
    while (state.recent.size() > 12) state.recent.pop_front();
}

// Events authored on `clip` whose time lies in (from, to], with `wrapped` meaning the clip looped past its end.
void FireCrossed(const scene::AnimationRig& rig, scene::AnimationRigState& state, const AnimationClip& clip, float from, float to,
                 bool wrapped)
{
    for (const auto& e : rig.events) {
        if (e.clip != clip.name && !clip.name.endsWithIgnoreCase("|" + e.clip)) continue;
        const bool crossed = wrapped ? (e.at > from || e.at <= to) : (e.at > from && e.at <= to);
        if (crossed) Fire(state, e.name, e.clip);
    }
}

void Advance(float& time, float delta, float duration, bool loop, bool& wrapped, bool& finished)
{
    wrapped = false;
    finished = false;
    time += delta;
    if (duration <= 0.0f) { time = 0.0f; return; }
    if (loop) {
        if (time >= duration) { time = std::fmod(time, duration); wrapped = true; }
        if (time < 0.0f) time += duration;
    } else if (time >= duration) {
        time = duration;
        finished = true;
    }
}

void Ease(float& current, float target, float rate, float dt)
{
    if (rate <= 0.0f) { current = target; return; }
    const float step = rate * dt;
    current = current < target ? std::min(target, current + step) : std::max(target, current - step);
}

float SegmentDistanceToRay(Vec3 a, Vec3 b, Vec3 origin, Vec3 dir, float maxDistance, float& along)
{
    // Sampled along the segment: each point's distance to the ray (dir is unit length), the nearest kept.
    float best = 1e30f;
    along = 0.0f;
    for (int k = 0; k <= 16; ++k) {
        const auto p = Lerp(a, b, static_cast<float>(k) / 16.0f);
        const float t = std::clamp(Dot(p - origin, dir), 0.0f, maxDistance);
        const float d = (p - (origin + dir * t)).length();
        if (d < best) { best = d; along = t; }
    }
    return best;
}
} // namespace

Pose BindPose(const scene::Skeleton& skeleton)
{
    Pose pose(skeleton.joints.size());
    for (std::size_t i = 0; i < skeleton.joints.size(); ++i) {
        const auto& j = skeleton.joints[i];
        pose[i].t = { j.bindTranslation.x, j.bindTranslation.y, j.bindTranslation.z };
        pose[i].r = Quaternion{ j.bindRotation[3], j.bindRotation[0], j.bindRotation[1], j.bindRotation[2] }.normalized();
        pose[i].s = { j.bindScale.x, j.bindScale.y, j.bindScale.z };
    }
    return pose;
}

void SampleClipPose(const AnimationClip& clip, float time, const scene::Skeleton& skeleton, Pose& pose)
{
    pose = BindPose(skeleton);
    for (const auto& channel : clip.channels) {
        if (channel.jointIndex < 0 || static_cast<std::size_t>(channel.jointIndex) >= pose.size()) continue;
        const auto v = scene::SampleChannelValues(channel, time);
        if (v.empty()) continue;
        auto& p = pose[static_cast<std::size_t>(channel.jointIndex)];
        switch (channel.path) {
            case AnimationChannel::Path::Translation: {
                const auto& offset = skeleton.joints[static_cast<std::size_t>(channel.jointIndex)].animatedTranslationOffset;
                p.t = { v[0] + offset.x, v[1] + offset.y, v[2] + offset.z };
                break;
            }
            case AnimationChannel::Path::Scale: p.s = { v[0], v[1], v[2] }; break;
            case AnimationChannel::Path::Rotation: p.r = Quaternion{ v[3], v[0], v[1], v[2] }.normalized(); break;
        }
    }
}

void BlendPoses(Pose& pose, const Pose& other, float weight, const std::vector<float>& mask)
{
    for (std::size_t i = 0; i < pose.size() && i < other.size(); ++i) {
        const float w = std::clamp(weight * (mask.empty() ? 1.0f : (i < mask.size() ? mask[i] : 0.0f)), 0.0f, 1.0f);
        if (w <= 0.0f) continue;
        pose[i].t = Lerp(pose[i].t, other[i].t, w);
        pose[i].r = Nlerp(pose[i].r, other[i].r, w);
        pose[i].s = Lerp(pose[i].s, other[i].s, w);
    }
}

void AddPose(Pose& pose, const Pose& sample, const Pose& reference, float weight, const std::vector<float>& mask)
{
    for (std::size_t i = 0; i < pose.size() && i < sample.size() && i < reference.size(); ++i) {
        const float w = std::clamp(weight * (mask.empty() ? 1.0f : (i < mask.size() ? mask[i] : 0.0f)), 0.0f, 1.0f);
        if (w <= 0.0f) continue;
        const auto delta = Mul(Conj(reference[i].r), sample[i].r);
        pose[i].r = Mul(pose[i].r, Nlerp(Quaternion{}, delta, w)).normalized();
        pose[i].t = pose[i].t + (sample[i].t - reference[i].t) * w;
    }
}

std::vector<juce::Matrix3D<float>> LocalMatrices(const Pose& pose)
{
    std::vector<juce::Matrix3D<float>> out;
    out.reserve(pose.size());
    for (const auto& p : pose) out.push_back(Compose(p));
    return out;
}

std::vector<juce::Matrix3D<float>> JointModelMatrices(const scene::Skeleton& skeleton, const Pose& pose)
{
    const std::size_t count = skeleton.joints.size();
    std::vector<juce::Matrix3D<float>> model(count);
    std::vector<char> done(count, 0);
    std::function<void(std::size_t)> resolve = [&](std::size_t i) {
        if (done[i]) return;
        const int parent = skeleton.joints[i].parentIndex;
        if (parent >= 0 && static_cast<std::size_t>(parent) < count) {
            resolve(static_cast<std::size_t>(parent));
            model[i] = model[static_cast<std::size_t>(parent)] * Compose(pose[i]);
        } else {
            model[i] = skeleton.joints[i].rootParentBindTransform * Compose(pose[i]);
        }
        done[i] = 1;
    };
    for (std::size_t i = 0; i < count && i < pose.size(); ++i) resolve(i);
    return model;
}

int FindJoint(const scene::Skeleton& skeleton, const juce::String& name)
{
    const auto wanted = name.trim();
    for (std::size_t i = 0; i < skeleton.joints.size(); ++i)
        if (skeleton.joints[i].name == wanted) return static_cast<int>(i);
    for (std::size_t i = 0; i < skeleton.joints.size(); ++i)
        if (skeleton.joints[i].name.equalsIgnoreCase(wanted)) return static_cast<int>(i);
    return -1;
}

std::vector<float> MaskFromRoots(const scene::Skeleton& skeleton, const juce::String& roots, juce::StringArray& unknown)
{
    std::vector<float> mask(skeleton.joints.size(), 0.0f);
    juce::StringArray names;
    names.addTokens(roots, ",; ", "");
    names.removeEmptyStrings();
    std::vector<int> rootIndices;
    for (const auto& n : names) {
        const int j = FindJoint(skeleton, n);
        if (j < 0) unknown.add(n);
        else rootIndices.push_back(j);
    }
    for (std::size_t i = 0; i < skeleton.joints.size(); ++i)
        for (int walk = static_cast<int>(i); walk >= 0; walk = skeleton.joints[static_cast<std::size_t>(walk)].parentIndex)
            if (std::find(rootIndices.begin(), rootIndices.end(), walk) != rootIndices.end()) { mask[i] = 1.0f; break; }
    return mask;
}

void SolveChain(const scene::Skeleton& skeleton, Pose& pose, const std::vector<int>& chain, Vec3 target, Vec3 pole, int iterations)
{
    if (chain.size() < 2) return;
    auto model = JointModelMatrices(skeleton, pose);
    std::vector<Vec3> positions;
    for (const int j : chain) positions.push_back(Translation(model[static_cast<std::size_t>(j)]));
    std::vector<float> lengths;
    for (std::size_t k = 0; k + 1 < positions.size(); ++k) lengths.push_back((positions[k + 1] - positions[k]).length());

    std::vector<Vec3> desired = positions;
    if (chain.size() == 3) {
        TwoBoneIKInput input;
        input.rootPosition = positions[0];
        input.targetPosition = target;
        input.poleDirection = pole;
        input.upperLength = lengths[0];
        input.lowerLength = lengths[1];
        const auto solved = SolveTwoBoneIK(input);
        desired[1] = solved.midPosition;
        desired[2] = solved.endPosition;
    } else {
        // FABRIK, starting from the animated pose nudged toward the pole so a straight chain bends the authored way.
        for (std::size_t k = 1; k + 1 < desired.size(); ++k) desired[k] = desired[k] + pole.normalized() * (lengths[k - 1] * 0.05f);
        const Vec3 root = desired.front();
        for (int it = 0; it < std::max(1, iterations); ++it) {
            desired.back() = target;
            for (std::size_t k = desired.size() - 1; k-- > 0;) {
                const auto dir = (desired[k] - desired[k + 1]).normalized();
                desired[k] = desired[k + 1] + dir * lengths[k];
            }
            desired.front() = root;
            for (std::size_t k = 0; k + 1 < desired.size(); ++k) {
                const auto dir = (desired[k + 1] - desired[k]).normalized();
                desired[k + 1] = desired[k] + dir * lengths[k];
            }
            if ((desired.back() - target).length() < 1e-4f) break;
        }
    }
    // Rotations that carry each bone onto its solved direction, root first.
    for (std::size_t k = 0; k + 1 < chain.size(); ++k) {
        model = JointModelMatrices(skeleton, pose);
        const auto current = Translation(model[static_cast<std::size_t>(chain[k + 1])]) - Translation(model[static_cast<std::size_t>(chain[k])]);
        const auto wanted = desired[k + 1] - desired[k];
        RotateJointInModel(skeleton, pose, model, chain[k], Quaternion::fromTo(current, wanted));
    }
}

void SolveLookAt(const scene::Skeleton& skeleton, Pose& pose, const std::vector<int>& chain, const std::vector<Vec3>& axes,
                 Vec3 target, float maxRadians)
{
    if (chain.empty() || axes.size() != chain.size()) return;
    const int tip = chain.back();
    auto model = JointModelMatrices(skeleton, pose);
    const auto forwardOf = [&](const std::vector<juce::Matrix3D<float>>& m) {
        return RotationOf(m[static_cast<std::size_t>(tip)]).rotate(axes.back()).normalized();
    };
    const auto animated = forwardOf(model);
    // The direction to face, no further than maxRadians from where the animation faces.
    auto wanted = (target - Translation(model[static_cast<std::size_t>(tip)])).normalized();
    const float angle = std::acos(std::clamp(Dot(animated, wanted), -1.0f, 1.0f));
    if (angle > maxRadians) {
        const auto axis = Cross(animated, wanted);
        wanted = axis.lengthSquared() > 1e-10f ? Quaternion::fromAxisAngle(axis, maxRadians).rotate(animated) : animated;
    }
    for (std::size_t k = 0; k < chain.size(); ++k) {
        model = JointModelMatrices(skeleton, pose);
        const auto current = forwardOf(model);
        const float share = 1.0f / static_cast<float>(chain.size() - k);
        RotateJointInModel(skeleton, pose, model, chain[k], Partial(Quaternion::fromTo(current, wanted), share));
    }
}

entt::entity AnimatedEntity(const entt::registry& registry, entt::entity entity)
{
    if (!registry.valid(entity)) return entt::null;
    if (registry.all_of<scene::Animator>(entity) || registry.all_of<scene::AnimationRig>(entity)) return entity;
    for (const auto [child, parent] : registry.view<const scene::Parent>().each())
        if (parent.value == entity && registry.all_of<scene::Skeleton>(child)) return child;
    for (const auto [child, parent] : registry.view<const scene::Parent>().each())
        if (parent.value == entity)
            if (const auto found = AnimatedEntity(registry, child); found != entt::null) return found;
    return entt::null;
}

namespace
{
// The character root above a drawn part that carries a BodyPose, or entt::null.
entt::entity BodyPoseRoot(const entt::registry& registry, entt::entity entity)
{
    for (int depth = 0; depth < 8 && entity != entt::null && registry.valid(entity); ++depth) {
        if (registry.all_of<scene::BodyPose>(entity)) return entity;
        const auto* parent = registry.try_get<const scene::Parent>(entity);
        entity = parent != nullptr ? parent->value : entt::null;
    }
    return entt::null;
}

float SignedYaw(Vec3 from, Vec3 to)   // world: the turn about +Y from one level direction to another
{
    from.y = 0.0f; to.y = 0.0f;
    if (from.lengthSquared() < 1e-8f || to.lengthSquared() < 1e-8f) return 0.0f;
    from = from.normalized(); to = to.normalized();
    return std::atan2(Cross(from, to).y, Dot(from, to));
}

float RotationAngle(const Quaternion& q) { return 2.0f * std::acos(std::clamp(std::abs(q.w), 0.0f, 1.0f)); }

// The signed turn about `axis` that carries `from` onto `to`, both taken across the plane square to the axis.
float AngleAbout(Vec3 from, Vec3 to, Vec3 axis)
{
    from = from - axis * Dot(from, axis);
    to = to - axis * Dot(to, axis);
    if (from.lengthSquared() < 1e-10f || to.lengthSquared() < 1e-10f) return 0.0f;
    return std::atan2(Dot(Cross(from, to), axis), Dot(from, to));
}

// docs/PLAYER_BODY.md §5. One arm of a BodyPose, all in skeleton space: `up`, `forward` and `outward` (away from the body
// on this arm's side) are the world's directions there. Joints by the humanoid names with this side's `suffix`:
// clavicle, upperarm, lowerarm, hand, lowerarm_twist_01 and the finger chains thumb/index/middle/ring/pinky _01.._03.
void SolveBodyArm(const scene::Skeleton& skeleton, Pose& pose, const juce::Matrix3D<float>& model, const juce::Matrix3D<float>& inverse,
                  Vec3 up, Vec3 forward, Vec3 outward, const char* suffix, scene::BodyHand& hand, int& solved)
{
    const auto joint = [&](const juce::String& name) { return FindJoint(skeleton, name + suffix); };
    const int clavicle = joint("clavicle"), upper = joint("upperarm"), lower = joint("lowerarm"), wrist = joint("hand");
    if (upper < 0 || lower < 0 || wrist < 0) return;
    const auto at = [](const std::vector<juce::Matrix3D<float>>& mm, int j) { return Translation(mm[static_cast<std::size_t>(j)]); };

    const Vec3 goal = Point(inverse, ToAnimation(hand.wrist));
    const Vec3 along = Direction(inverse, ToAnimation(hand.along)).normalized();
    Vec3 palm = Direction(inverse, ToAnimation(hand.palm));
    palm = (palm - along * Dot(palm, along)).normalized();
    if (along.lengthSquared() < 0.5f || palm.lengthSquared() < 0.5f) return;

    // The hand's own axes, in the hand joint's frame, read from the bind pose: wrist to knuckles, and out of the palm
    // (down in a T or A pose; inward for an arm that hangs straight down).
    const auto bind = JointModelMatrices(skeleton, BindPose(skeleton));
    int knuckle = -1;
    for (const char* name : { "middle_01", "index_01", "ring_01" })
        if ((knuckle = joint(name)) >= 0) break;
    const Vec3 bindAlong = (knuckle >= 0 ? at(bind, knuckle) - at(bind, wrist) : at(bind, wrist) - at(bind, lower)).normalized();
    Vec3 bindPalm = -up - bindAlong * Dot(-up, bindAlong);
    if (bindPalm.lengthSquared() < 0.04f) bindPalm = -outward - bindAlong * Dot(-outward, bindAlong);
    bindPalm = bindPalm.normalized();
    const auto unbind = Conj(RotationOf(bind[static_cast<std::size_t>(wrist)]));
    const Vec3 alongLocal = unbind.rotate(bindAlong), palmLocal = unbind.rotate(bindPalm);

    // 1. The clavicle lifts toward a far reach: none within 80% of the arm's length, up to 25 degrees at 120%.
    auto m = JointModelMatrices(skeleton, pose);
    if (clavicle >= 0) {
        const float length = (at(m, lower) - at(m, upper)).length() + (at(m, wrist) - at(m, lower)).length();
        const float excess = std::clamp(((goal - at(m, upper)).length() - 0.8f * length) / (0.4f * length + 1e-6f), 0.0f, 1.0f);
        if (excess > 0.0f) {
            const auto turn = Quaternion::fromTo(at(m, upper) - at(m, clavicle), goal - at(m, clavicle));
            const float angle = RotationAngle(turn), limit = 25.0f * kPi / 180.0f * excess;
            RotateJointInModel(skeleton, pose, m, clavicle, angle > limit ? Partial(turn, limit / angle) : turn);
            m = JointModelMatrices(skeleton, pose);
        }
    }

    // 2. Shoulder, elbow, wrist: the elbow bends down, out and a little back.
    SolveChain(skeleton, pose, { upper, lower, wrist }, goal, (-up + outward * 0.5f - forward * 0.5f).normalized(), 1);

    // 3. The hand turns to the controller: swing the knuckles onto `along`, then roll the palm onto `palm`.
    m = JointModelMatrices(skeleton, pose);
    const auto current = RotationOf(m[static_cast<std::size_t>(wrist)]);
    const Vec3 palmCarried = current.rotate(palmLocal);   // where the forearm alone carries the palm
    const auto swing = Quaternion::fromTo(current.rotate(alongLocal), along);
    const float roll = AngleAbout(swing.rotate(current.rotate(palmLocal)), palm, along);
    RotateJointInModel(skeleton, pose, m, wrist, Mul(Quaternion::fromAxisAngle(along, roll), swing).normalized());

    // 4. A forearm twist joint carries half the wrist's roll about the forearm, so the skin does not pinch.
    m = JointModelMatrices(skeleton, pose);
    if (const int twist = joint("lowerarm_twist_01"); twist >= 0) {
        const Vec3 forearm = (at(m, wrist) - at(m, lower)).normalized();
        if (const float turn = AngleAbout(palmCarried, palm, forearm); std::abs(turn) > 1e-4f) {
            RotateJointInModel(skeleton, pose, m, twist, Quaternion::fromAxisAngle(forearm, 0.5f * turn));
            m = JointModelMatrices(skeleton, pose);
        }
    }

    // 5. Fingers curl toward the palm: index from the trigger, the rest from the grip, the thumb from both.
    struct Finger { const char* name; float curl; std::array<float, 3> degrees; };
    const float thumb = 0.6f * std::max(hand.trigger, hand.grip);
    for (const Finger& finger : { Finger{ "index", hand.trigger, { 75.0f, 95.0f, 65.0f } }, Finger{ "middle", hand.grip, { 80.0f, 100.0f, 70.0f } },
                                  Finger{ "ring", hand.grip, { 80.0f, 100.0f, 70.0f } }, Finger{ "pinky", hand.grip, { 80.0f, 100.0f, 70.0f } },
                                  Finger{ "thumb", thumb, { 30.0f, 40.0f, 45.0f } } }) {
        const float curl = std::clamp(finger.curl, 0.0f, 1.0f);
        if (curl < 1e-3f) continue;
        for (int k = 0; k < 3; ++k) {
            const int j = joint(juce::String(finger.name) + "_0" + juce::String(k + 1));
            if (j < 0) break;
            const int next = joint(juce::String(finger.name) + "_0" + juce::String(k + 2));
            const int parent = skeleton.joints[static_cast<std::size_t>(j)].parentIndex;
            const Vec3 bone = next >= 0 ? at(m, next) - at(m, j) : (parent >= 0 ? at(m, j) - at(m, parent) : along);
            const Vec3 axis = Cross(bone, palm);
            if (axis.lengthSquared() < 1e-10f) continue;
            RotateJointInModel(skeleton, pose, m, j, Quaternion::fromAxisAngle(axis.normalized(), curl * finger.degrees[static_cast<std::size_t>(k)] * kPi / 180.0f));
            m = JointModelMatrices(skeleton, pose);
        }
    }

    hand.reachError = (Point(model, at(m, wrist)) - ToAnimation(hand.wrist)).length();
    ++solved;
}

// docs/PLAYER_BODY.md. Humanoid joints by the Engine's humanoid names (Character/HumanoidLocomotionClips.h). Everything is
// solved in skeleton space; `model` maps skeleton space to the world, `rootWorld` is the character root's world matrix.
void ApplyBodyPose(const scene::Skeleton& skeleton, Pose& pose, const juce::Matrix3D<float>& model,
                   const juce::Matrix3D<float>& rootWorld, scene::BodyPose& body)
{
    const auto joint = [&](const char* name) { return FindJoint(skeleton, name); };
    const int pelvis = joint("pelvis"), head = joint("head"), neck = joint("neck_01");
    if (pelvis < 0 || head < 0) { body.problem = "no pelvis or head joint"; body.armsSolved = 0; return; }
    body.problem = {};
    const auto inverse = AffineInverse(model);
    const auto toSkeleton = [&](Vec3 world) { return Point(inverse, world); };
    const auto toWorld = [&](Vec3 local) { return Point(model, local); };
    const Vec3 rootForward = Direction(rootWorld, { 0.0f, 0.0f, -1.0f });
    const Vec3 facing = ToAnimation(body.facing);
    const Vec3 upSkeleton = Direction(inverse, { 0.0f, 1.0f, 0.0f }).normalized();

    // 1. The torso turns to the facing, about the pelvis: legs and all, so the body stands the way the viewer looks.
    if (const float turn = SignedYaw(rootForward, facing); std::abs(turn) > 1e-4f) {
        const auto m = JointModelMatrices(skeleton, pose);
        RotateJointInModel(skeleton, pose, m, pelvis, Quaternion::fromAxisAngle(upSkeleton, turn));
    }
    const Vec3 forwardSkeleton = Direction(inverse, Vec3{ facing.x, 0.0f, facing.z }.normalized()).normalized();

    // Feet stay where the animation put them.
    struct Leg { int thigh = -1, calf = -1, foot = -1; Vec3 at{}; Quaternion rotation{}; };
    std::array<Leg, 2> legs{ Leg{ joint("thigh_l"), joint("calf_l"), joint("foot_l") }, Leg{ joint("thigh_r"), joint("calf_r"), joint("foot_r") } };
    auto m = JointModelMatrices(skeleton, pose);
    for (auto& leg : legs)
        if (leg.foot >= 0) { leg.at = Translation(m[static_cast<std::size_t>(leg.foot)]); leg.rotation = RotationOf(m[static_cast<std::size_t>(leg.foot)]); }

    // 2. Crouch: the pelvis drops by how far the head target is below the animated head, at most maxCrouch.
    const Vec3 target = ToAnimation(body.head);
    const Vec3 headWorld = toWorld(Translation(m[static_cast<std::size_t>(head)]));
    const float drop = std::clamp(headWorld.y - target.y, 0.0f, std::max(0.0f, body.maxCrouch));
    body.crouch = drop;
    if (drop > 1e-4f) {
        const auto parent = ParentModel(skeleton, m, pelvis);
        const Vec3 down = Direction(inverse, { 0.0f, -drop, 0.0f });
        pose[static_cast<std::size_t>(pelvis)].t = pose[static_cast<std::size_t>(pelvis)].t + Direction(AffineInverse(parent), down);
        // The legs bend over the planted feet, knees toward the facing.
        for (const auto& leg : legs) {
            if (leg.thigh < 0 || leg.calf < 0 || leg.foot < 0) continue;
            SolveChain(skeleton, pose, { leg.thigh, leg.calf, leg.foot }, leg.at, forwardSkeleton, 1);
            const auto solved = JointModelMatrices(skeleton, pose);
            pose[static_cast<std::size_t>(leg.foot)].r = Mul(Conj(RotationOf(solved[static_cast<std::size_t>(leg.calf)])), leg.rotation).normalized();
        }
    }

    // 3. Lean: the spine bends so the head follows the target sideways and forward, at most maxLean.
    m = JointModelMatrices(skeleton, pose);
    Vec3 reach = target - toWorld(Translation(m[static_cast<std::size_t>(head)]));
    reach.y = 0.0f;
    const float lean = reach.length();
    body.lean = std::min(lean, body.maxLean);
    if (lean > 0.01f) {
        if (lean > body.maxLean) reach = reach * (body.maxLean / lean);
        std::vector<int> spine;
        for (const char* name : { "spine_01", "spine_02", "spine_03" })
            if (const int j = joint(name); j >= 0) spine.push_back(j);
        if (neck >= 0) spine.push_back(neck);
        spine.push_back(head);
        if (spine.size() >= 3) {
            const auto goal = Translation(m[static_cast<std::size_t>(head)]) + Direction(inverse, reach);
            SolveChain(skeleton, pose, spine, goal, forwardSkeleton, 12);
        }
    }

    // 4. The neck and head turn to look.
    {
        std::vector<int> chain;
        if (neck >= 0) chain.push_back(neck);
        chain.push_back(head);
        const auto bind = JointModelMatrices(skeleton, BindPose(skeleton));
        const Vec3 bindForward = Direction(inverse, rootForward).normalized();
        std::vector<Vec3> axes;
        for (const int j : chain) axes.push_back(Conj(RotationOf(bind[static_cast<std::size_t>(j)])).rotate(bindForward));
        m = JointModelMatrices(skeleton, pose);
        const Vec3 look = Direction(inverse, ToAnimation(body.look)).normalized();
        SolveLookAt(skeleton, pose, chain, axes, Translation(m[static_cast<std::size_t>(head)]) + look * 10.0f, 80.0f * kPi / 180.0f);
    }

    m = JointModelMatrices(skeleton, pose);
    body.headError = (toWorld(Translation(m[static_cast<std::size_t>(head)])) - target).length();

    // 5. Tracked hands reach with the body's own arms (docs/PLAYER_BODY.md §5).
    body.armsSolved = 0;
    const Vec3 rightSkeleton = Direction(inverse, Cross(Vec3{ facing.x, 0.0f, facing.z }.normalized(), { 0.0f, 1.0f, 0.0f })).normalized();
    for (int side = 0; side < 2; ++side) {
        auto& hand = body.hands[static_cast<std::size_t>(side)];
        hand.reachError = -1.0f;
        if (hand.active) SolveBodyArm(skeleton, pose, model, inverse, upSkeleton, forwardSkeleton, side == 0 ? -rightSkeleton : rightSkeleton,
                                      side == 0 ? "_l" : "_r", hand, body.armsSolved);
    }

    // 6. First person and VR: the viewer is inside this head, which is collapsed (with everything it carries) for them.
    if (body.hideHead) pose[static_cast<std::size_t>(head)].s = { 1.0e-3f, 1.0e-3f, 1.0e-3f };
    (void)toSkeleton;
}
} // namespace

std::vector<juce::Matrix3D<float>> EvaluateEntityAnimation(entt::registry& registry, entt::entity entity, const scene::Skeleton& skeleton,
                                                          scene::Animator* animator, scene::AnimationRig* rig, float dt,
                                                          const juce::Matrix3D<float>& model, const juce::Matrix3D<float>& entityWorld)
{
    const auto* clips = animator != nullptr && animator->clips != nullptr ? animator->clips.get() : nullptr;
    scene::AnimationRigState* state = nullptr;
    if (rig != nullptr) {
        if (!rig->state) rig->state = std::make_shared<scene::AnimationRigState>();
        state = rig->state.get();
        static const std::vector<AnimationClip> none;
        const auto& clipList = clips != nullptr ? *clips : none;
        const auto signature = Signature(*rig, skeleton.joints.size(), clipList.size());
        if (signature != state->signature) {
            Parse(*rig, *state, skeleton, clipList);
            state->signature = signature;
        }
        if (!state->started) {
            state->started = true;
            if (animator != nullptr && clips != nullptr) {
                if (rig->baseClip.isNotEmpty())
                    if (const int clip = FindClip(*clips, rig->baseClip); clip >= 0) { animator->activeClip = clip; animator->time = 0.0f; }
                animator->playing = rig->playing;
            }
        }
    }

    // Base: the Animator's clip, crossfading from the previous one while a crossfade runs.
    Pose pose = BindPose(skeleton);
    const AnimationClip* active = clips != nullptr && animator->activeClip >= 0 && static_cast<std::size_t>(animator->activeClip) < clips->size()
                                      ? &(*clips)[static_cast<std::size_t>(animator->activeClip)] : nullptr;
    if (active != nullptr) {
        const float before = animator->time;
        bool wrapped = false, finished = false;
        if (animator->playing) {
            Advance(animator->time, dt * animator->playbackSpeed, active->duration, animator->loop, wrapped, finished);
            if (finished) animator->playing = false;
        }
        if (state != nullptr) {
            if (state->baseClip == animator->activeClip && animator->time != before) FireCrossed(*rig, *state, *active, before, animator->time, wrapped);
            if (finished) Fire(*state, "complete", active->name);
            state->baseClip = animator->activeClip;
            state->baseTime = animator->time;
        }
        SampleClipPose(*active, animator->time, skeleton, pose);
        const AnimationClip* from = animator->blendFromClip >= 0 && static_cast<std::size_t>(animator->blendFromClip) < clips->size()
                                        ? &(*clips)[static_cast<std::size_t>(animator->blendFromClip)] : nullptr;
        if (from != nullptr) {
            // A transition is two clips playing at once; a frozen source drags the character back toward one pose.
            if (animator->playing && from->duration > 0.0f) {
                animator->blendFromTime = std::fmod(animator->blendFromTime + dt * animator->playbackSpeed, from->duration);
                if (animator->blendFromTime < 0.0f) animator->blendFromTime += from->duration;
            }
            animator->blendTime += dt;
            const float weight = animator->blendDuration > 0.0f ? std::clamp(animator->blendTime / animator->blendDuration, 0.0f, 1.0f) : 1.0f;
            Pose source;
            SampleClipPose(*from, animator->blendFromTime, skeleton, source);
            BlendPoses(source, pose, weight, {});
            pose = std::move(source);
            if (weight >= 1.0f) {
                animator->blendFromClip = -1;
                animator->blendFromTime = 0.0f;
                animator->blendTime = 0.0f;
                animator->blendDuration = 0.0f;
            }
        }
    }

    // The viewer's own body (docs/PLAYER_BODY.md), after everything the animation does.
    const auto posed = [&](Pose& out) {
        if (const auto root = BodyPoseRoot(registry, entity); root != entt::null) {
            auto& body = registry.get<scene::BodyPose>(root);
            if (body.active) ApplyBodyPose(skeleton, out, model, scene::WorldModelMatrix(registry, root), body);
        }
        return LocalMatrices(out);
    };
    if (state == nullptr || clips == nullptr) return posed(pose);

    // Layers, in order, each over the result of those below.
    for (std::size_t i = 0; i < rig->layers.size() && i < state->parsed.size(); ++i) {
        const auto& layer = rig->layers[i];
        const auto& parsed = state->parsed[i];
        auto& ls = state->layers[i];
        if (ls.weight < 0.0f) { ls.weight = layer.weight; ls.target = layer.weight; }
        Ease(ls.weight, ls.target, ls.rate, dt);
        const float speed = rig->playing ? layer.speed : 0.0f;
        Pose sample;
        const AnimationClip* eventClip = nullptr;
        float eventFrom = 0.0f, eventTo = 0.0f;
        bool wrapped = false, finished = false;
        if (!parsed.samples.empty()) {
            // 1D blend tree: the two samples around the parameter, played at one shared phase.
            const auto& s = parsed.samples;
            std::size_t lo = 0, hi = 0;
            float t = 0.0f;
            if (layer.parameter <= s.front().second) lo = hi = 0;
            else if (layer.parameter >= s.back().second) lo = hi = s.size() - 1;
            else {
                while (hi + 1 < s.size() && s[hi].second < layer.parameter) ++hi;
                lo = hi - 1;
                const float span = s[hi].second - s[lo].second;
                t = span > 1e-6f ? (layer.parameter - s[lo].second) / span : 0.0f;
            }
            ls.sampleWeights.assign(s.size(), 0.0f);
            ls.sampleWeights[lo] += 1.0f - t;
            ls.sampleWeights[hi] += t;
            const auto& clipLo = (*clips)[static_cast<std::size_t>(s[lo].first)];
            const auto& clipHi = (*clips)[static_cast<std::size_t>(s[hi].first)];
            const float cycle = std::max(1e-3f, clipLo.duration * (1.0f - t) + clipHi.duration * t);
            const float beforePhase = ls.phase;
            float phase = ls.phase;
            Advance(phase, dt * speed / cycle, 1.0f, true, wrapped, finished);
            ls.phase = phase;
            SampleClipPose(clipLo, ls.phase * clipLo.duration, skeleton, sample);
            if (hi != lo) {
                Pose other;
                SampleClipPose(clipHi, ls.phase * clipHi.duration, skeleton, other);
                BlendPoses(sample, other, t, {});
            }
            eventClip = t < 0.5f ? &clipLo : &clipHi;
            eventFrom = beforePhase * eventClip->duration;
            eventTo = ls.phase * eventClip->duration;
        } else if (parsed.clip >= 0) {
            const auto& clip = (*clips)[static_cast<std::size_t>(parsed.clip)];
            const float before = ls.time;
            Advance(ls.time, dt * speed, clip.duration, layer.loop, wrapped, finished);
            SampleClipPose(clip, ls.time, skeleton, sample);
            eventClip = &clip;
            eventFrom = before;
            eventTo = ls.time;
            if (finished && !ls.finished) Fire(*state, "complete", clip.name);
            ls.finished = finished;
        } else {
            continue;
        }
        if (ls.weight > 0.05f && eventClip != nullptr && eventTo != eventFrom) FireCrossed(*rig, *state, *eventClip, eventFrom, eventTo, wrapped);
        if (ls.weight <= 0.0f) continue;
        if (layer.additive) {
            Pose reference;
            const auto& refClip = parsed.clip >= 0 ? (*clips)[static_cast<std::size_t>(parsed.clip)]
                                                   : (*clips)[static_cast<std::size_t>(parsed.samples.front().first)];
            SampleClipPose(refClip, 0.0f, skeleton, reference);
            AddPose(pose, sample, reference, ls.weight, parsed.mask);
        } else {
            BlendPoses(pose, sample, ls.weight, parsed.mask);
        }
    }

    // IK and look-at, in the order authored, on the layered pose.
    const auto modelInverse = AffineInverse(model);
    const auto toSkeletonPoint = [&](Vec3 world) { return Point(modelInverse, world); };
    // Entity-space directions and points (as authored) in skeleton space.
    const auto basis = AffineInverse(entityWorld) * model;   // entity space <- skeleton space
    const auto basisInverse = AffineInverse(basis);
    for (std::size_t i = 0; i < rig->iks.size() && i < state->parsedIks.size(); ++i) {
        const auto& ik = rig->iks[i];
        auto& is = state->iks[i];
        const auto& chain = state->parsedIks[i].chain;
        if (is.weight < 0.0f) { is.weight = ik.weight; is.target = ik.weight; }
        Ease(is.weight, is.target, is.rate, dt);
        is.error = -1.0f;
        if (chain.empty()) continue;
        Vec3 targetWorld;
        if (is.targetOverride) targetWorld = ToAnimation(*is.targetOverride);
        else if (ik.target.isNotEmpty()) {
            const auto found = FindNamedEntity(registry, ik.target);
            if (found == entt::null) { is.problem = "no target entity " + ik.target; continue; }
            targetWorld = Point(scene::WorldModelMatrix(registry, found), ToAnimation(ik.offset));
        } else {
            targetWorld = Point(entityWorld, ToAnimation(ik.offset));
        }
        is.problem = {};
        is.targetWorld = ToEngine(targetWorld);
        if (is.weight <= 0.0f) continue;
        const auto target = toSkeletonPoint(targetWorld);
        const Pose before = pose;
        if (ik.lookAt) {
            if (is.lookAxis.size() != chain.size()) {
                // Each joint's forward in its own frame, from the bind pose and the authored entity-space forward.
                const auto bindModel = JointModelMatrices(skeleton, BindPose(skeleton));
                const auto forward = Direction(basisInverse, ToAnimation(ik.forward)).normalized();
                is.lookAxis.clear();
                for (const int j : chain) is.lookAxis.push_back(Conj(RotationOf(bindModel[static_cast<std::size_t>(j)])).rotate(forward));
            }
            SolveLookAt(skeleton, pose, chain, is.lookAxis, target, ik.maxAngle * kPi / 180.0f);
        } else {
            SolveChain(skeleton, pose, chain, target, Direction(basisInverse, ToAnimation(ik.pole)), ik.iterations);
        }
        if (is.weight < 1.0f)
            for (const int j : chain) pose[static_cast<std::size_t>(j)].r = Nlerp(before[static_cast<std::size_t>(j)].r, pose[static_cast<std::size_t>(j)].r, is.weight);
        const auto solved = JointModelMatrices(skeleton, pose);
        const auto tipWorld = Point(model, Translation(solved[static_cast<std::size_t>(chain.back())]));
        is.tipWorld = ToEngine(tipWorld);
        if (ik.lookAt) {
            // Look-at error: the angle (as metres at the target's distance) between where the tip faces and the target.
            const auto facing = Direction(model, RotationOf(solved[static_cast<std::size_t>(chain.back())]).rotate(is.lookAxis.back())).normalized();
            const auto toTarget = targetWorld - tipWorld;
            is.error = (toTarget - facing * Dot(facing, toTarget)).length();
        } else {
            is.error = (tipWorld - targetWorld).length();
        }
    }

    // Hit boxes follow the final pose.
    const auto finalModel = JointModelMatrices(skeleton, pose);
    for (std::size_t i = 0; i < rig->hitBoxes.size() && i < state->parsedHitBoxes.size(); ++i) {
        const auto [a, b] = state->parsedHitBoxes[i];
        auto& hs = state->hitBoxes[i];
        hs.valid = a >= 0;
        if (!hs.valid) continue;
        const auto pa = Point(model, Translation(finalModel[static_cast<std::size_t>(a)]));
        const auto pb = b >= 0 ? Point(model, Translation(finalModel[static_cast<std::size_t>(b)])) : pa;
        hs.a = ToEngine(pa);
        hs.b = ToEngine(pb);
        // The radius is authored in entity space; scale it like the entity.
        const float scale = Direction(entityWorld, { 1.0f, 0.0f, 0.0f }).length();
        hs.radius = rig->hitBoxes[i].radius * (scale > 0.0f ? scale : 1.0f);
    }
    return posed(pose);
}

namespace
{
template <typename Item>
int FindNamed(const std::vector<Item>& items, const juce::String& name)
{
    for (std::size_t i = 0; i < items.size(); ++i)
        if (items[i].name == name) return static_cast<int>(i);
    return -1;
}

scene::AnimationRigState& StateOf(scene::AnimationRig& rig)
{
    if (!rig.state) rig.state = std::make_shared<scene::AnimationRigState>();
    auto& s = *rig.state;
    if (s.layers.size() < rig.layers.size()) s.layers.resize(rig.layers.size());
    if (s.iks.size() < rig.iks.size()) s.iks.resize(rig.iks.size());
    return s;
}
} // namespace

bool SetLayerWeight(scene::AnimationRig& rig, const juce::String& layer, float weight, float seconds)
{
    const int i = FindNamed(rig.layers, layer);
    if (i < 0 || !std::isfinite(weight)) return false;
    auto& ls = StateOf(rig).layers[static_cast<std::size_t>(i)];
    if (ls.weight < 0.0f) ls.weight = rig.layers[static_cast<std::size_t>(i)].weight;
    ls.target = std::clamp(weight, 0.0f, 1.0f);
    ls.rate = seconds > 0.0f ? std::abs(ls.target - ls.weight) / seconds : 0.0f;
    if (ls.rate <= 0.0f) ls.weight = ls.target;
    return true;
}

bool SetLayerParameter(scene::AnimationRig& rig, const juce::String& layer, float value)
{
    const int i = FindNamed(rig.layers, layer);
    if (i < 0 || !std::isfinite(value)) return false;
    rig.layers[static_cast<std::size_t>(i)].parameter = value;
    return true;
}

float LayerWeight(const scene::AnimationRig& rig, const juce::String& layer)
{
    const int i = FindNamed(rig.layers, layer);
    if (i < 0) return -1.0f;
    if (rig.state && static_cast<std::size_t>(i) < rig.state->layers.size() && rig.state->layers[static_cast<std::size_t>(i)].weight >= 0.0f)
        return rig.state->layers[static_cast<std::size_t>(i)].weight;
    return rig.layers[static_cast<std::size_t>(i)].weight;
}

bool SetIkWeight(scene::AnimationRig& rig, const juce::String& ik, float weight, float seconds)
{
    const int i = FindNamed(rig.iks, ik);
    if (i < 0 || !std::isfinite(weight)) return false;
    auto& is = StateOf(rig).iks[static_cast<std::size_t>(i)];
    if (is.weight < 0.0f) is.weight = rig.iks[static_cast<std::size_t>(i)].weight;
    is.target = std::clamp(weight, 0.0f, 1.0f);
    is.rate = seconds > 0.0f ? std::abs(is.target - is.weight) / seconds : 0.0f;
    if (is.rate <= 0.0f) is.weight = is.target;
    return true;
}

bool SetIkTarget(scene::AnimationRig& rig, const juce::String& ik, std::optional<engine::Vec3> world)
{
    const int i = FindNamed(rig.iks, ik);
    if (i < 0) return false;
    StateOf(rig).iks[static_cast<std::size_t>(i)].targetOverride = world;
    return true;
}

std::string TakeEvent(scene::AnimationRig& rig)
{
    auto& s = StateOf(rig);
    if (s.pending.empty()) return {};
    auto name = s.pending.front().name;
    s.pending.pop_front();
    return name;
}

int TakeEvents(scene::AnimationRig& rig, const std::string& name)
{
    auto& s = StateOf(rig);
    const auto before = s.pending.size();
    s.pending.erase(std::remove_if(s.pending.begin(), s.pending.end(), [&](const auto& e) { return e.name == name; }), s.pending.end());
    return static_cast<int>(before - s.pending.size());
}

std::string HitRay(entt::registry& registry, engine::Vec3 origin, engine::Vec3 direction, float maxDistance)
{
    const auto dir = ToAnimation(direction).normalized();
    if (dir.lengthSquared() < 0.5f || !(maxDistance > 0.0f)) return {};
    std::string best;
    float bestAlong = maxDistance + 1.0f;
    scene::AnimationRigState* bestState = nullptr;
    for (const auto [entity, rig] : registry.view<scene::AnimationRig>().each()) {
        if (!rig.state) continue;
        for (std::size_t i = 0; i < rig.state->hitBoxes.size() && i < rig.hitBoxes.size(); ++i) {
            const auto& h = rig.state->hitBoxes[i];
            if (!h.valid) continue;
            float along = 0.0f;
            const float d = SegmentDistanceToRay(ToAnimation(h.a), ToAnimation(h.b), ToAnimation(origin), dir, maxDistance, along);
            if (d <= h.radius && along < bestAlong) {
                bestAlong = along;
                const auto* name = registry.try_get<const scene::Name>(entity);
                best = ((name != nullptr ? name->value : juce::String()) + ":" + rig.hitBoxes[i].name).toStdString();
                bestState = rig.state.get();
            }
        }
        ++rig.state->hitQueries;
    }
    if (bestState != nullptr) bestState->lastHit = juce::String(best);
    return best;
}

juce::var Describe(const entt::registry& registry)
{
    juce::Array<juce::var> rigs;
    const auto vec = [](const engine::Vec3& v) { return juce::var(juce::Array<juce::var>{ v.x, v.y, v.z }); };
    for (const auto [entity, rig] : registry.view<const scene::AnimationRig>().each()) {
        auto* o = new juce::DynamicObject();
        if (const auto* name = registry.try_get<const scene::Name>(entity)) o->setProperty("name", name->value);
        o->setProperty("entity", static_cast<juce::int64>(entt::to_integral(entity)));
        const auto* animator = registry.try_get<const scene::Animator>(entity);
        o->setProperty("skinned", registry.all_of<scene::Skeleton>(entity) && animator != nullptr);
        if (animator != nullptr && animator->clips != nullptr) {
            juce::Array<juce::var> clipNames;
            for (const auto& c : *animator->clips) clipNames.add(c.name);
            o->setProperty("clips", clipNames);
            if (animator->activeClip >= 0 && static_cast<std::size_t>(animator->activeClip) < animator->clips->size())
                o->setProperty("baseClip", (*animator->clips)[static_cast<std::size_t>(animator->activeClip)].name);
            o->setProperty("baseTime", animator->time);
            o->setProperty("basePlaying", animator->playing);
            o->setProperty("blending", animator->blendFromClip >= 0);
        }
        const auto* s = rig.state.get();
        o->setProperty("evaluated", s != nullptr && s->started);
        juce::Array<juce::var> layers;
        for (std::size_t i = 0; i < rig.layers.size(); ++i) {
            auto* l = new juce::DynamicObject();
            l->setProperty("name", rig.layers[i].name);
            l->setProperty("parameter", rig.layers[i].parameter);
            if (s != nullptr && i < s->layers.size()) {
                l->setProperty("weight", s->layers[i].weight);
                l->setProperty("time", s->layers[i].time);
                l->setProperty("phase", s->layers[i].phase);
                juce::Array<juce::var> w;
                for (const auto x : s->layers[i].sampleWeights) w.add(x);
                if (!w.isEmpty()) l->setProperty("blendWeights", w);
            }
            if (s != nullptr && i < s->parsed.size() && !s->parsed[i].mask.empty())
                l->setProperty("maskedJoints", static_cast<int>(std::count_if(s->parsed[i].mask.begin(), s->parsed[i].mask.end(), [](float m) { return m > 0.0f; })));
            layers.add(juce::var(l));
        }
        o->setProperty("layers", layers);
        juce::Array<juce::var> iks;
        for (std::size_t i = 0; i < rig.iks.size(); ++i) {
            auto* k = new juce::DynamicObject();
            k->setProperty("name", rig.iks[i].name);
            k->setProperty("lookAt", rig.iks[i].lookAt);
            if (s != nullptr && i < s->iks.size()) {
                const auto& is = s->iks[i];
                k->setProperty("weight", is.weight);
                k->setProperty("error", is.error);
                k->setProperty("target", vec(is.targetWorld));
                k->setProperty("tip", vec(is.tipWorld));
                k->setProperty("overridden", is.targetOverride.has_value());
                if (is.problem.isNotEmpty()) k->setProperty("problem", is.problem);
                if (i < s->parsedIks.size()) k->setProperty("joints", static_cast<int>(s->parsedIks[i].chain.size()));
            }
            iks.add(juce::var(k));
        }
        o->setProperty("iks", iks);
        juce::Array<juce::var> boxes;
        for (std::size_t i = 0; i < rig.hitBoxes.size(); ++i) {
            auto* h = new juce::DynamicObject();
            h->setProperty("name", rig.hitBoxes[i].name);
            if (s != nullptr && i < s->hitBoxes.size() && s->hitBoxes[i].valid) {
                h->setProperty("a", vec(s->hitBoxes[i].a));
                h->setProperty("b", vec(s->hitBoxes[i].b));
                h->setProperty("radius", s->hitBoxes[i].radius);
            }
            boxes.add(juce::var(h));
        }
        o->setProperty("hitBoxes", boxes);
        if (s != nullptr) {
            o->setProperty("eventsFired", static_cast<juce::int64>(s->eventsFired));
            o->setProperty("eventsPending", static_cast<int>(s->pending.size()));
            juce::Array<juce::var> recent;
            for (const auto& e : s->recent) recent.add(juce::String(e.name + "@" + e.clip));
            o->setProperty("recentEvents", recent);
            o->setProperty("hitQueries", static_cast<juce::int64>(s->hitQueries));
            o->setProperty("lastHit", s->lastHit);
            juce::Array<juce::var> problems;
            for (const auto& p : s->problems) problems.add(p);
            o->setProperty("problems", problems);
        }
        rigs.add(juce::var(o));
    }
    return rigs;
}
} // namespace ce::animation
