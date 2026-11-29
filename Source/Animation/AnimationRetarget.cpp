#include "Animation/AnimationRetarget.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>

namespace ce::animation
{
namespace
{
struct V3
{
    double x = 0, y = 0, z = 0;
};
V3 operator+(V3 a, V3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
V3 operator-(V3 a, V3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
V3 operator*(V3 a, double s) { return { a.x * s, a.y * s, a.z * s }; }
double Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 Cross(V3 a, V3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
double Length(V3 a) { return std::sqrt(Dot(a, a)); }
V3 Normalized(V3 a)
{
    const double l = Length(a);
    return l > 1e-12 ? a * (1.0 / l) : V3{};
}

struct Q
{
    double x = 0, y = 0, z = 0, w = 1;
};
Q Mul(Q a, Q b)
{
    return { a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
             a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z };
}
Q Conj(Q q) { return { -q.x, -q.y, -q.z, q.w }; }
Q Normalized(Q q)
{
    const double l = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (l < 1e-12) return {};
    return { q.x / l, q.y / l, q.z / l, q.w / l };
}
double Dot(Q a, Q b) { return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w; }
Q Slerp(Q a, Q b, double t)
{
    double d = Dot(a, b);
    if (d < 0) { b = { -b.x, -b.y, -b.z, -b.w }; d = -d; }
    if (d > 0.9995) return Normalized({ a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t });
    const double theta = std::acos(d);
    const double sa = std::sin((1 - t) * theta) / std::sin(theta);
    const double sb = std::sin(t * theta) / std::sin(theta);
    return { a.x * sa + b.x * sb, a.y * sa + b.y * sb, a.z * sa + b.z * sb, a.w * sa + b.w * sb };
}
V3 Rotate(Q q, V3 v)
{
    const V3 u{ q.x, q.y, q.z };
    const V3 t = Cross(u, v) * 2.0;
    return v + t * q.w + Cross(u, t);
}
// Shortest rotation taking unit vector a to unit vector b.
Q ShortestArc(V3 a, V3 b)
{
    const double d = Dot(a, b);
    if (d < -0.999999)
    {
        V3 axis = Cross(V3{ 1, 0, 0 }, a);
        if (Length(axis) < 1e-6) axis = Cross(V3{ 0, 1, 0 }, a);
        axis = Normalized(axis);
        return { axis.x, axis.y, axis.z, 0 };
    }
    const V3 c = Cross(a, b);
    return Normalized({ c.x, c.y, c.z, 1.0 + d });
}

// Row-major 3x3.
struct M3
{
    std::array<double, 9> m{ 1, 0, 0, 0, 1, 0, 0, 0, 1 };
    double& at(int r, int c) { return m[static_cast<std::size_t>(r * 3 + c)]; }
    double at(int r, int c) const { return m[static_cast<std::size_t>(r * 3 + c)]; }
};
M3 Mul(const M3& a, const M3& b)
{
    M3 r;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            r.at(i, j) = a.at(i, 0) * b.at(0, j) + a.at(i, 1) * b.at(1, j) + a.at(i, 2) * b.at(2, j);
    return r;
}
M3 Transposed(const M3& a)
{
    M3 r;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) r.at(i, j) = a.at(j, i);
    return r;
}
V3 Apply(const M3& a, V3 v)
{
    return { a.at(0, 0) * v.x + a.at(0, 1) * v.y + a.at(0, 2) * v.z, a.at(1, 0) * v.x + a.at(1, 1) * v.y + a.at(1, 2) * v.z,
             a.at(2, 0) * v.x + a.at(2, 1) * v.y + a.at(2, 2) * v.z };
}
M3 ToM3(Q q)
{
    M3 r;
    const double x = q.x, y = q.y, z = q.z, w = q.w;
    r.at(0, 0) = 1 - 2 * (y * y + z * z); r.at(0, 1) = 2 * (x * y - z * w); r.at(0, 2) = 2 * (x * z + y * w);
    r.at(1, 0) = 2 * (x * y + z * w); r.at(1, 1) = 1 - 2 * (x * x + z * z); r.at(1, 2) = 2 * (y * z - x * w);
    r.at(2, 0) = 2 * (x * z - y * w); r.at(2, 1) = 2 * (y * z + x * w); r.at(2, 2) = 1 - 2 * (x * x + y * y);
    return r;
}
Q ToQ(const M3& m)
{
    const double trace = m.at(0, 0) + m.at(1, 1) + m.at(2, 2);
    Q q;
    if (trace > 0)
    {
        const double s = std::sqrt(trace + 1.0) * 2.0;
        q = { (m.at(2, 1) - m.at(1, 2)) / s, (m.at(0, 2) - m.at(2, 0)) / s, (m.at(1, 0) - m.at(0, 1)) / s, 0.25 * s };
    }
    else if (m.at(0, 0) > m.at(1, 1) && m.at(0, 0) > m.at(2, 2))
    {
        const double s = std::sqrt(1.0 + m.at(0, 0) - m.at(1, 1) - m.at(2, 2)) * 2.0;
        q = { 0.25 * s, (m.at(0, 1) + m.at(1, 0)) / s, (m.at(0, 2) + m.at(2, 0)) / s, (m.at(2, 1) - m.at(1, 2)) / s };
    }
    else if (m.at(1, 1) > m.at(2, 2))
    {
        const double s = std::sqrt(1.0 + m.at(1, 1) - m.at(0, 0) - m.at(2, 2)) * 2.0;
        q = { (m.at(0, 1) + m.at(1, 0)) / s, 0.25 * s, (m.at(1, 2) + m.at(2, 1)) / s, (m.at(0, 2) - m.at(2, 0)) / s };
    }
    else
    {
        const double s = std::sqrt(1.0 + m.at(2, 2) - m.at(0, 0) - m.at(1, 1)) * 2.0;
        q = { (m.at(0, 2) + m.at(2, 0)) / s, (m.at(1, 2) + m.at(2, 1)) / s, 0.25 * s, (m.at(1, 0) - m.at(0, 1)) / s };
    }
    return Normalized(q);
}

// 4x4 affine matrix, column-major like juce::Matrix3D (element row r, column c at [c * 4 + r]).
struct M4
{
    std::array<double, 16> m{ 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    double& at(int r, int c) { return m[static_cast<std::size_t>(c * 4 + r)]; }
    double at(int r, int c) const { return m[static_cast<std::size_t>(c * 4 + r)]; }
};
M4 FromJuce(const juce::Matrix3D<float>& source)
{
    M4 r;
    for (int i = 0; i < 16; ++i) r.m[static_cast<std::size_t>(i)] = source.mat[i];
    return r;
}
M4 Mul(const M4& a, const M4& b)
{
    M4 r;
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
        {
            double sum = 0;
            for (int k = 0; k < 4; ++k) sum += a.at(i, k) * b.at(k, j);
            r.at(i, j) = sum;
        }
    return r;
}
V3 Position(const M4& a) { return { a.at(0, 3), a.at(1, 3), a.at(2, 3) }; }
V3 TransformPoint(const M4& a, V3 p)
{
    return { a.at(0, 0) * p.x + a.at(0, 1) * p.y + a.at(0, 2) * p.z + a.at(0, 3),
             a.at(1, 0) * p.x + a.at(1, 1) * p.y + a.at(1, 2) * p.z + a.at(1, 3),
             a.at(2, 0) * p.x + a.at(2, 1) * p.y + a.at(2, 2) * p.z + a.at(2, 3) };
}
// Rotation of a matrix whose upper 3x3 is a rotation times a (positive) per-axis scale.
Q RotationOf(const M4& a)
{
    M3 r;
    for (int c = 0; c < 3; ++c)
    {
        V3 column{ a.at(0, c), a.at(1, c), a.at(2, c) };
        const double l = Length(column);
        if (l > 1e-12) column = column * (1.0 / l);
        r.at(0, c) = column.x; r.at(1, c) = column.y; r.at(2, c) = column.z;
    }
    return ToQ(r);
}
// Inverse of an affine matrix (general 3x3 block).
M4 AffineInverse(const M4& a)
{
    const double a00 = a.at(0, 0), a01 = a.at(0, 1), a02 = a.at(0, 2), a10 = a.at(1, 0), a11 = a.at(1, 1), a12 = a.at(1, 2),
                 a20 = a.at(2, 0), a21 = a.at(2, 1), a22 = a.at(2, 2);
    const double det = a00 * (a11 * a22 - a12 * a21) - a01 * (a10 * a22 - a12 * a20) + a02 * (a10 * a21 - a11 * a20);
    M4 r;
    if (std::abs(det) < 1e-18) return r;
    const double inv = 1.0 / det;
    r.at(0, 0) = (a11 * a22 - a12 * a21) * inv; r.at(0, 1) = (a02 * a21 - a01 * a22) * inv; r.at(0, 2) = (a01 * a12 - a02 * a11) * inv;
    r.at(1, 0) = (a12 * a20 - a10 * a22) * inv; r.at(1, 1) = (a00 * a22 - a02 * a20) * inv; r.at(1, 2) = (a02 * a10 - a00 * a12) * inv;
    r.at(2, 0) = (a10 * a21 - a11 * a20) * inv; r.at(2, 1) = (a01 * a20 - a00 * a21) * inv; r.at(2, 2) = (a00 * a11 - a01 * a10) * inv;
    const V3 t{ a.at(0, 3), a.at(1, 3), a.at(2, 3) };
    r.at(0, 3) = -(r.at(0, 0) * t.x + r.at(0, 1) * t.y + r.at(0, 2) * t.z);
    r.at(1, 3) = -(r.at(1, 0) * t.x + r.at(1, 1) * t.y + r.at(1, 2) * t.z);
    r.at(2, 3) = -(r.at(2, 0) * t.x + r.at(2, 1) * t.y + r.at(2, 2) * t.z);
    return r;
}
M4 Local(V3 translation, Q rotation, V3 scale)
{
    const M3 r = ToM3(rotation);
    M4 m;
    for (int row = 0; row < 3; ++row)
    {
        m.at(row, 0) = r.at(row, 0) * scale.x;
        m.at(row, 1) = r.at(row, 1) * scale.y;
        m.at(row, 2) = r.at(row, 2) * scale.z;
    }
    m.at(0, 3) = translation.x; m.at(1, 3) = translation.y; m.at(2, 3) = translation.z;
    return m;
}

// ---------------------------------------------------------------------------------------------------------------------

struct Pose
{
    std::vector<Q> rotation;     // local, per joint
    std::vector<V3> translation; // local, per joint
};

class RigData
{
public:
    explicit RigData(const Rig& rig)
        : skeleton_(*rig.skeleton), basis_(FromJuce(rig.modelSpaceBasis))
    {
        const auto count = skeleton_.joints.size();
        children_.resize(count);
        for (std::size_t i = 0; i < count; ++i)
        {
            const int parent = skeleton_.joints[i].parentIndex;
            if (parent >= 0 && static_cast<std::size_t>(parent) < count) children_[static_cast<std::size_t>(parent)].push_back(static_cast<int>(i));
        }
        bindPose_.rotation.resize(count);
        bindPose_.translation.resize(count);
        for (std::size_t i = 0; i < count; ++i)
        {
            const auto& j = skeleton_.joints[i];
            bindPose_.rotation[i] = Normalized({ j.bindRotation[0], j.bindRotation[1], j.bindRotation[2], j.bindRotation[3] });
            bindPose_.translation[i] = { j.bindTranslation.x, j.bindTranslation.y, j.bindTranslation.z };
        }
        bindWorld_.resize(count);
        for (std::size_t i = 0; i < count; ++i) bindWorld_[i] = WorldMatrix(static_cast<int>(i), bindPose_);
    }

    const scene::Skeleton& skeleton() const { return skeleton_; }
    std::size_t size() const { return skeleton_.joints.size(); }
    const std::vector<int>& children(int joint) const { return children_[static_cast<std::size_t>(joint)]; }
    const Pose& bindPose() const { return bindPose_; }
    const M4& bindWorld(int joint) const { return bindWorld_[static_cast<std::size_t>(joint)]; }
    V3 bindPosition(int joint) const { return Position(bindWorld(joint)); }
    Q bindWorldRotation(int joint) const { return RotationOf(bindWorld(joint)); }

    // Model-space transform that a root joint's chain starts from: model basis * non-joint ancestors.
    M4 RootBase(int joint) const
    {
        return Mul(basis_, FromJuce(skeleton_.joints[static_cast<std::size_t>(joint)].rootParentBindTransform));
    }
    V3 Scale(int joint) const
    {
        const auto& s = skeleton_.joints[static_cast<std::size_t>(joint)].bindScale;
        return { s.x, s.y, s.z };
    }

    M4 WorldMatrix(int joint, const Pose& pose) const
    {
        const int parent = skeleton_.joints[static_cast<std::size_t>(joint)].parentIndex;
        const M4 local = Local(pose.translation[static_cast<std::size_t>(joint)], pose.rotation[static_cast<std::size_t>(joint)], Scale(joint));
        if (parent < 0) return Mul(RootBase(joint), local);
        return Mul(WorldMatrix(parent, pose), local);
    }
    // World rotation of every joint for a pose (rotation part only).
    std::vector<Q> WorldRotations(const Pose& pose) const
    {
        std::vector<Q> result(size());
        std::vector<char> done(size(), 0);
        for (std::size_t i = 0; i < size(); ++i) Resolve(static_cast<int>(i), pose, result, done);
        return result;
    }
    Q ParentWorldRotation(int joint, const std::vector<Q>& world) const
    {
        const int parent = skeleton_.joints[static_cast<std::size_t>(joint)].parentIndex;
        return parent < 0 ? RotationOf(RootBase(joint)) : world[static_cast<std::size_t>(parent)];
    }

    int Find(const juce::String& name) const
    {
        for (std::size_t i = 0; i < size(); ++i)
            if (skeleton_.joints[i].name.equalsIgnoreCase(name)) return static_cast<int>(i);
        return -1;
    }

private:
    void Resolve(int joint, const Pose& pose, std::vector<Q>& result, std::vector<char>& done) const
    {
        const auto index = static_cast<std::size_t>(joint);
        if (done[index]) return;
        const int parent = skeleton_.joints[index].parentIndex;
        Q parentRotation;
        if (parent < 0) parentRotation = RotationOf(RootBase(joint));
        else { Resolve(parent, pose, result, done); parentRotation = result[static_cast<std::size_t>(parent)]; }
        result[index] = Normalized(Mul(parentRotation, pose.rotation[index]));
        done[index] = 1;
    }

    const scene::Skeleton& skeleton_;
    M4 basis_;
    std::vector<std::vector<int>> children_;
    Pose bindPose_;
    std::vector<M4> bindWorld_;
};

// ---------------------------------------------------------------------------------------------------------------------

struct ClipChannels
{
    std::vector<const AnimationChannel*> rotation;
    std::vector<const AnimationChannel*> translation;
};

ClipChannels IndexChannels(const AnimationClip& clip, std::size_t jointCount)
{
    ClipChannels result;
    result.rotation.assign(jointCount, nullptr);
    result.translation.assign(jointCount, nullptr);
    for (const auto& channel : clip.channels)
    {
        if (channel.jointIndex < 0 || static_cast<std::size_t>(channel.jointIndex) >= jointCount || channel.times.empty()) continue;
        if (channel.path == AnimationChannel::Path::Rotation) result.rotation[static_cast<std::size_t>(channel.jointIndex)] = &channel;
        else if (channel.path == AnimationChannel::Path::Translation) result.translation[static_cast<std::size_t>(channel.jointIndex)] = &channel;
    }
    return result;
}

// Keyframe index pair and blend factor for time t.
void Segment(const AnimationChannel& channel, float t, std::size_t& k0, std::size_t& k1, double& blend)
{
    const auto& times = channel.times;
    if (t <= times.front()) { k0 = k1 = 0; blend = 0; return; }
    if (t >= times.back()) { k0 = k1 = times.size() - 1; blend = 0; return; }
    const auto upper = std::upper_bound(times.begin(), times.end(), t);
    k1 = static_cast<std::size_t>(upper - times.begin());
    k0 = k1 - 1;
    const double span = static_cast<double>(times[k1] - times[k0]);
    blend = span > 1e-9 ? static_cast<double>(t - times[k0]) / span : 0.0;
    if (channel.interpolation == AnimationInterpolation::Step) blend = 0;
}

const float* KeyValue(const AnimationChannel& channel, std::size_t key, int components)
{
    const std::size_t stride = channel.interpolation == AnimationInterpolation::CubicSpline ? 3u : 1u;
    const std::size_t offset = channel.interpolation == AnimationInterpolation::CubicSpline ? 1u : 0u;
    return &channel.values[(key * stride + offset) * static_cast<std::size_t>(components)];
}

Q SampleRotation(const AnimationChannel& channel, float t)
{
    std::size_t k0 = 0, k1 = 0;
    double blend = 0;
    Segment(channel, t, k0, k1, blend);
    const float* a = KeyValue(channel, k0, 4);
    const float* b = KeyValue(channel, k1, 4);
    return Normalized(Slerp({ a[0], a[1], a[2], a[3] }, { b[0], b[1], b[2], b[3] }, blend));
}

V3 SampleTranslation(const AnimationChannel& channel, float t)
{
    std::size_t k0 = 0, k1 = 0;
    double blend = 0;
    Segment(channel, t, k0, k1, blend);
    const float* a = KeyValue(channel, k0, 3);
    const float* b = KeyValue(channel, k1, 3);
    return { a[0] + (b[0] - a[0]) * blend, a[1] + (b[1] - a[1]) * blend, a[2] + (b[2] - a[2]) * blend };
}

// Orthonormal frame of a rig from its own bind pose: columns are (left, up, left x up).
struct Frame
{
    M3 basis;
    V3 up;
};

bool BuildFrame(const RigData& rig, int head, int hips, int leftShoulder, int rightShoulder, Frame& frame)
{
    const V3 up = Normalized(rig.bindPosition(head) - rig.bindPosition(hips));
    V3 left = rig.bindPosition(leftShoulder) - rig.bindPosition(rightShoulder);
    left = Normalized(left - up * Dot(left, up));
    if (Length(up) < 0.5 || Length(left) < 0.5) return false;
    const V3 forward = Cross(left, up);
    frame.up = up;
    frame.basis.at(0, 0) = left.x; frame.basis.at(1, 0) = left.y; frame.basis.at(2, 0) = left.z;
    frame.basis.at(0, 1) = up.x; frame.basis.at(1, 1) = up.y; frame.basis.at(2, 1) = up.z;
    frame.basis.at(0, 2) = forward.x; frame.basis.at(1, 2) = forward.y; frame.basis.at(2, 2) = forward.z;
    return true;
}
} // namespace

// ---------------------------------------------------------------------------------------------------------------------

bool RetargetConfig::FromJson(const juce::String& text, RetargetConfig& config, juce::String& error)
{
    const auto parsed = juce::JSON::parse(text);
    auto* object = parsed.getDynamicObject();
    if (object == nullptr)
    {
        error = "The retarget configuration is not a JSON object.";
        return false;
    }
    if (object->hasProperty("matchByName")) config.matchByName = static_cast<bool>(object->getProperty("matchByName"));
    if (object->hasProperty("inPlace")) config.inPlace = static_cast<bool>(object->getProperty("inPlace"));
    if (object->hasProperty("sampleRate")) config.sampleRate = juce::jlimit(1.0f, 240.0f, static_cast<float>(object->getProperty("sampleRate")));
    if (auto* bones = object->getProperty("boneMap").getDynamicObject())
        for (const auto& property : bones->getProperties())
            config.boneMap.emplace_back(property.name.toString(), property.value.toString());
    if (auto* landmarks = object->getProperty("landmarks").getDynamicObject())
    {
        const auto read = [landmarks](const char* key, juce::String& value) {
            if (landmarks->hasProperty(key)) value = landmarks->getProperty(key).toString();
        };
        read("hips", config.hips); read("head", config.head); read("leftShoulder", config.leftShoulder);
        read("rightShoulder", config.rightShoulder); read("foot", config.foot); read("root", config.root);
    }
    if (const auto* clips = object->getProperty("clips").getArray())
        for (const auto& entry : *clips)
            config.clips.push_back({ entry.getProperty("source", {}).toString(), entry.getProperty("target", {}).toString() });
    return true;
}

std::shared_ptr<std::vector<AnimationClip>> RetargetClips(const Rig& sourceRig, const std::vector<AnimationClip>& sourceClips,
                                                          const Rig& targetRig, const RetargetConfig& config, juce::String& error)
{
    if (sourceRig.skeleton == nullptr || targetRig.skeleton == nullptr || sourceRig.skeleton->joints.empty() ||
        targetRig.skeleton->joints.empty())
    {
        error = "Retargeting needs a skeleton on both sides.";
        return nullptr;
    }
    const RigData source(sourceRig);
    const RigData target(targetRig);

    // Pair every target joint with a source joint.
    std::vector<int> sourceOf(target.size(), -1);
    int paired = 0;
    for (std::size_t t = 0; t < target.size(); ++t)
    {
        const auto& name = target.skeleton().joints[t].name;
        for (const auto& [from, to] : config.boneMap)
            if (to.equalsIgnoreCase(name)) { sourceOf[t] = source.Find(from); break; }
        if (sourceOf[t] < 0 && config.matchByName) sourceOf[t] = source.Find(name);
        if (sourceOf[t] >= 0) ++paired;
    }
    const auto landmark = [&](const juce::String& name, int& targetIndex, int& sourceIndex) {
        targetIndex = target.Find(name);
        sourceIndex = targetIndex >= 0 ? sourceOf[static_cast<std::size_t>(targetIndex)] : -1;
        return sourceIndex >= 0;
    };
    int tHips, sHips, tHead, sHead, tLeft, sLeft, tRight, sRight, tFoot, sFoot;
    if (!landmark(config.hips, tHips, sHips) || !landmark(config.head, tHead, sHead) ||
        !landmark(config.leftShoulder, tLeft, sLeft) || !landmark(config.rightShoulder, tRight, sRight) ||
        !landmark(config.foot, tFoot, sFoot))
    {
        error = "A retarget landmark (hips, head, shoulders or foot) is missing from the bone map or a skeleton.";
        return nullptr;
    }
    Frame sourceFrame, targetFrame;
    if (!BuildFrame(source, sHead, sHips, sLeft, sRight, sourceFrame) || !BuildFrame(target, tHead, tHips, tLeft, tRight, targetFrame))
    {
        error = "A skeleton's bind pose does not define a usable up/left frame.";
        return nullptr;
    }
    // F carries source model space into target model space.
    const M3 F = Mul(targetFrame.basis, Transposed(sourceFrame.basis));
    const Q Fq = ToQ(F);

    // Proportions: hip height above the foot, along each rig's own up.
    const double sourceHeight = Dot(sourceFrame.up, source.bindPosition(sHips) - source.bindPosition(sFoot));
    const double targetHeight = Dot(targetFrame.up, target.bindPosition(tHips) - target.bindPosition(tFoot));
    const double proportion = sourceHeight > 1e-6 && targetHeight > 1e-6 ? targetHeight / sourceHeight : 1.0;

    // Per-bone rest-pose correction: when the two rigs rest a bone pointing in different directions, rotate the target's bind
    // orientation so the bone follows the source's absolute direction. Only for bones with exactly one paired child.
    std::vector<Q> correction(target.size());
    for (std::size_t t = 0; t < target.size(); ++t)
    {
        const int s = sourceOf[t];
        if (s < 0) continue;
        int pairedChild = -1, pairedChildren = 0;
        for (const int child : target.children(static_cast<int>(t)))
            if (sourceOf[static_cast<std::size_t>(child)] >= 0) { pairedChild = child; ++pairedChildren; }
        if (pairedChildren != 1) continue;
        const int sChild = sourceOf[static_cast<std::size_t>(pairedChild)];
        const V3 targetDirection = Normalized(target.bindPosition(pairedChild) - target.bindPosition(static_cast<int>(t)));
        const V3 sourceDirection = Normalized(Apply(F, source.bindPosition(sChild) - source.bindPosition(s)));
        if (Length(targetDirection) > 0.5 && Length(sourceDirection) > 0.5) correction[t] = ShortestArc(targetDirection, sourceDirection);
    }

    // Per-target-joint constants.
    std::vector<Q> sourceBindWorld(source.size()), targetBindWorld(target.size());
    for (std::size_t i = 0; i < source.size(); ++i) sourceBindWorld[i] = source.bindWorldRotation(static_cast<int>(i));
    for (std::size_t i = 0; i < target.size(); ++i) targetBindWorld[i] = target.bindWorldRotation(static_cast<int>(i));

    const int sRoot = [&] { const int t = target.Find(config.root); return t >= 0 ? sourceOf[static_cast<std::size_t>(t)] : -1; }();
    const int tRoot = target.Find(config.root);

    auto result = std::make_shared<std::vector<AnimationClip>>();
    std::vector<RetargetConfig::ClipMapping> requested = config.clips;
    if (requested.empty())
        for (const auto& clip : sourceClips) requested.push_back({ clip.name, clip.name });

    for (const auto& mapping : requested)
    {
        const AnimationClip* sourceClip = nullptr;
        for (const auto& clip : sourceClips)
            if (clip.name == mapping.source) { sourceClip = &clip; break; }
        if (sourceClip == nullptr) continue;

        const ClipChannels channels = IndexChannels(*sourceClip, source.size());
        const float duration = sourceClip->duration;
        const int frames = juce::jmax(2, static_cast<int>(std::lround(duration * config.sampleRate)) + 1);

        AnimationClip out;
        out.name = mapping.target;
        out.duration = duration;
        std::vector<AnimationChannel> rotationChannels(target.size());
        for (std::size_t t = 0; t < target.size(); ++t)
        {
            rotationChannels[t].jointIndex = static_cast<int>(t);
            rotationChannels[t].path = AnimationChannel::Path::Rotation;
            rotationChannels[t].interpolation = AnimationInterpolation::Linear;
        }
        AnimationChannel hipsTranslation;
        hipsTranslation.jointIndex = tHips;
        hipsTranslation.path = AnimationChannel::Path::Translation;
        AnimationChannel rootMotion;
        rootMotion.jointIndex = tRoot;
        rootMotion.path = AnimationChannel::Path::Translation;

        V3 rootStart{};
        for (int frame = 0; frame < frames; ++frame)
        {
            const float time = juce::jmin(duration, static_cast<float>(frame) / config.sampleRate);

            // Source pose at this time. The root translation is never part of the playback pose.
            Pose pose = source.bindPose();
            for (std::size_t j = 0; j < source.size(); ++j)
            {
                if (channels.rotation[j] != nullptr) pose.rotation[j] = SampleRotation(*channels.rotation[j], time);
                if (channels.translation[j] != nullptr && !(config.inPlace && static_cast<int>(j) == sRoot))
                    pose.translation[j] = SampleTranslation(*channels.translation[j], time);
            }
            const std::vector<Q> sourceWorld = source.WorldRotations(pose);

            // Target world rotations, parents first through recursion over the hierarchy.
            std::vector<Q> targetWorld(target.size());
            std::vector<char> resolved(target.size(), 0);
            Pose targetPose = target.bindPose();
            const std::function<void(int)> solve = [&](int joint) {
                const auto index = static_cast<std::size_t>(joint);
                if (resolved[index]) return;
                const int parent = target.skeleton().joints[index].parentIndex;
                Q parentWorld;
                if (parent < 0) parentWorld = RotationOf(target.RootBase(joint));
                else { solve(parent); parentWorld = targetWorld[static_cast<std::size_t>(parent)]; }
                const int s = sourceOf[index];
                Q local = target.bindPose().rotation[index];
                if (s >= 0)
                {
                    const auto sIndex = static_cast<std::size_t>(s);
                    // Delta of the source bone from its bind pose, expressed in target model space.
                    const Q delta = Mul(Mul(Fq, Mul(sourceWorld[sIndex], Conj(sourceBindWorld[sIndex]))), Conj(Fq));
                    const Q world = Normalized(Mul(delta, Mul(correction[index], targetBindWorld[index])));
                    local = Normalized(Mul(Conj(parentWorld), world));
                }
                targetPose.rotation[index] = local;
                targetWorld[index] = Normalized(Mul(parentWorld, local));
                resolved[index] = 1;
            };
            for (std::size_t j = 0; j < target.size(); ++j) solve(static_cast<int>(j));

            for (std::size_t j = 0; j < target.size(); ++j)
            {
                auto& channel = rotationChannels[j];
                Q q = targetPose.rotation[j];
                if (!channel.values.empty())
                {
                    const std::size_t last = channel.values.size() - 4;
                    const Q previous{ channel.values[last], channel.values[last + 1], channel.values[last + 2], channel.values[last + 3] };
                    if (Dot(previous, q) < 0) q = { -q.x, -q.y, -q.z, -q.w };
                }
                channel.times.push_back(time);
                channel.values.insert(channel.values.end(), { static_cast<float>(q.x), static_cast<float>(q.y), static_cast<float>(q.z), static_cast<float>(q.w) });
            }

            // Hips translation (proportion-scaled displacement of the animated source hips from its bind position).
            const V3 sourceHips = Position(source.WorldMatrix(sHips, pose));
            const V3 displacement = Apply(F, sourceHips - source.bindPosition(sHips)) * proportion;
            const V3 targetHipsWorld = target.bindPosition(tHips) + displacement;
            const int hipsParent = target.skeleton().joints[static_cast<std::size_t>(tHips)].parentIndex;
            V3 local = targetPose.translation[static_cast<std::size_t>(tHips)];
            if (hipsParent >= 0)
                local = TransformPoint(AffineInverse(target.WorldMatrix(hipsParent, targetPose)), targetHipsWorld);
            hipsTranslation.times.push_back(time);
            hipsTranslation.values.insert(hipsTranslation.values.end(), { static_cast<float>(local.x), static_cast<float>(local.y), static_cast<float>(local.z) });

            // Root motion: the source root's displacement from its bind position, as authored (not part of the pose).
            if (sRoot >= 0 && channels.translation[static_cast<std::size_t>(sRoot)] != nullptr)
            {
                const V3 rootPosition = Position(source.WorldMatrix(sRoot, [&] {
                    Pose withRoot = pose;
                    withRoot.translation[static_cast<std::size_t>(sRoot)] = SampleTranslation(*channels.translation[static_cast<std::size_t>(sRoot)], time);
                    return withRoot;
                }()));
                const V3 moved = Apply(F, rootPosition - source.bindPosition(sRoot)) * proportion;
                if (frame == 0) rootStart = moved;
                const V3 relative = moved - rootStart;
                rootMotion.times.push_back(time);
                rootMotion.values.insert(rootMotion.values.end(), { static_cast<float>(relative.x), static_cast<float>(relative.y), static_cast<float>(relative.z) });
            }
        }

        for (auto& channel : rotationChannels)
            if (!channel.times.empty() && sourceOf[static_cast<std::size_t>(channel.jointIndex)] >= 0) out.channels.push_back(std::move(channel));
        out.channels.push_back(std::move(hipsTranslation));
        if (!rootMotion.times.empty()) out.rootMotion = std::move(rootMotion);
        result->push_back(std::move(out));
    }

    juce::Logger::writeToLog("Animation retarget: " + juce::String(paired) + " of " + juce::String(static_cast<int>(target.size())) +
                             " target joints paired, " + juce::String(static_cast<int>(result->size())) + " clip(s), proportion " +
                             juce::String(proportion, 3));
    if (result->empty())
    {
        error = "None of the requested animation clips exist in the library.";
        return nullptr;
    }
    return result;
}
} // namespace ce::animation
