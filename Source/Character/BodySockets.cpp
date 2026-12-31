#include <set>
#include "Character/BodySockets.h"

#include <cmath>

#include "Animation/AnimationRig.h"
#include "Physics/PhysicsComponents.h"
#include "Scene/Components.h"
#include "Scene/TransformHierarchy.h"

namespace ce::character
{
namespace
{
items::V3 Translation(const juce::Matrix3D<float>& m) { return { m.mat[12], m.mat[13], m.mat[14] }; }
items::V3 Sub(items::V3 a, items::V3 b) { return { a[0] - b[0], a[1] - b[1], a[2] - b[2] }; }
items::V3 Cross(items::V3 a, items::V3 b) { return { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] }; }
float Length(items::V3 a) { return std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]); }
std::optional<items::V3> Unit(items::V3 a)
{
    const float n = Length(a);
    if (!(n > 1e-6f)) return std::nullopt;
    return items::V3{ a[0] / n, a[1] / n, a[2] / n };
}

// The body part under `root` that has this joint posed this frame.
const EvaluatedJoints* PosedPart(const entt::registry& registry, entt::entity root, const juce::String& joint, int& index)
{
    const auto check = [&](entt::entity part) -> const EvaluatedJoints* {
        const auto* skeleton = registry.try_get<const scene::Skeleton>(part);
        const auto* posed = registry.try_get<const EvaluatedJoints>(part);
        if (skeleton == nullptr || posed == nullptr) return nullptr;
        index = animation::FindJoint(*skeleton, joint);
        return index >= 0 && static_cast<std::size_t>(index) < posed->world.size() ? posed : nullptr;
    };
    if (const auto* own = check(root)) return own;
    const auto view = registry.view<const scene::Parent, const EvaluatedJoints>();
    for (auto part : view)
        if (view.get<const scene::Parent>(part).value == root)
            if (const auto* found = check(part)) return found;
    return nullptr;
}

std::optional<items::V3> JointPosition(const entt::registry& registry, entt::entity root, const juce::String& joint)
{
    int index = -1;
    const auto* posed = PosedPart(registry, root, joint, index);
    if (posed == nullptr) return std::nullopt;
    return Translation(posed->world[static_cast<std::size_t>(index)]);
}
} // namespace

const items::Socket* FindSocket(const SocketTable& table, const juce::String& name)
{
    if (const auto found = table.find(name); found != table.end()) return &found->second;
    const auto& defaults = items::ItemWorld::DefaultSockets();
    const auto found = defaults.find(name);
    return found == defaults.end() ? nullptr : &found->second;
}

std::vector<juce::Matrix3D<float>> JointModelFromLocal(const scene::Skeleton& skeleton, const std::vector<juce::Matrix3D<float>>& local)
{
    const std::size_t count = std::min(skeleton.joints.size(), local.size());
    std::vector<juce::Matrix3D<float>> model(count);
    std::vector<char> done(count, 0);
    std::function<void(std::size_t)> resolve = [&](std::size_t i) {
        if (done[i]) return;
        done[i] = 1;
        const int parent = skeleton.joints[i].parentIndex;
        if (parent >= 0 && static_cast<std::size_t>(parent) < count) {
            resolve(static_cast<std::size_t>(parent));
            model[i] = model[static_cast<std::size_t>(parent)] * local[i];
        } else {
            model[i] = skeleton.joints[i].rootParentBindTransform * local[i];
        }
    };
    for (std::size_t i = 0; i < count; ++i) resolve(i);
    return model;
}

std::optional<items::Pose> SocketWorld(const entt::registry& registry, entt::entity root, const items::Socket& socket)
{
    if (!registry.valid(root)) return std::nullopt;
    const auto origin = JointPosition(registry, root, socket.joint);
    if (!origin) return std::nullopt;
    items::Pose frame{ *origin, {} };
    if (socket.frame == items::Socket::Frame::hand) {
        // -Z along the fingers, +Y out of the back of the hand (a VR grip's convention), from the knuckles.
        const auto suffix = socket.joint.endsWith("_l") ? juce::String("_l") : juce::String("_r");
        const auto middle = JointPosition(registry, root, "middle_01" + suffix);
        const auto index = JointPosition(registry, root, "index_01" + suffix);
        const auto pinky = JointPosition(registry, root, "pinky_01" + suffix);
        if (!middle || !index || !pinky) return std::nullopt;
        const auto forward = Unit(Sub(*middle, *origin));
        const auto across = Unit(Sub(*index, *pinky)); // toward the thumb
        if (!forward || !across) return std::nullopt;
        const auto up = Unit(suffix == "_r" ? Cross(*forward, *across) : Cross(*across, *forward));
        if (!up) return std::nullopt;
        const items::V3 z{ -(*forward)[0], -(*forward)[1], -(*forward)[2] };
        const auto x = Unit(Cross(*up, z));
        if (!x) return std::nullopt;
        frame.rotation = items::FromAxes(*x, Cross(z, *x), z);
    } else {
        // Upright, facing where the character root faces.
        const auto world = scene::WorldModelMatrix(registry, root);
        const auto ahead = Unit({ -world.mat[8], 0.0f, -world.mat[10] });
        if (!ahead) return std::nullopt;
        const items::V3 z{ -(*ahead)[0], 0.0f, -(*ahead)[2] }, y{ 0.0f, 1.0f, 0.0f };
        frame.rotation = items::FromAxes(Cross(y, z), y, z);
    }
    return items::SocketPose(socket, frame);
}

juce::Matrix3D<float> PoseMatrix(const items::Pose& pose, const juce::Vector3D<float>& scale)
{
    scene::Transform t;
    t.position = { pose.position[0], pose.position[1], pose.position[2] };
    const auto euler = items::ToEuler(pose.rotation);
    t.eulerRotationRadians = { euler[0], euler[1], euler[2] };
    t.scale = { scale.x, scale.y, scale.z };
    return scene::ToModelMatrix(t);
}

std::map<entt::entity, juce::Matrix3D<float>> EquipmentPlacements(const entt::registry& registry, const SocketTable& table,
                                                                  std::vector<entt::entity>& hidden)
{
    std::map<entt::entity, juce::Matrix3D<float>> out;
    const auto view = registry.view<const physics::AttachedComponent, const scene::Transform>();
    if (view.begin() == view.end()) return out;
    // Only the carriers of attached items are looked up, not an index of every entity rebuilt each frame.
    std::map<juce::String, entt::entity> byId;
    std::set<juce::String> wanted;
    for (auto entity : view) {
        const auto& attached = view.get<const physics::AttachedComponent>(entity);
        if (attached.item != 0 && !attached.socket.empty()) wanted.insert(juce::String(attached.parentInstanceId));
    }
    if (wanted.empty()) return out;
    const auto ids = registry.view<const scene::InstanceId>();
    for (auto entity : ids)
        if (const auto& id = ids.get<const scene::InstanceId>(entity).value; wanted.count(id) != 0) byId[id] = entity;
    for (auto entity : view) {
        const auto& attached = view.get<const physics::AttachedComponent>(entity);
        if (attached.item == 0 || attached.socket.empty()) continue;
        const auto parent = byId.find(juce::String(attached.parentInstanceId));
        if (parent == byId.end()) continue;
        const auto* socket = FindSocket(table, juce::String(attached.socket));
        if (socket == nullptr) continue;
        if (const auto* body = registry.try_get<const scene::BodyPose>(parent->second); body != nullptr && body->active && body->hideHead
            && socket->joint == "head") {
            hidden.push_back(entity);
            continue;
        }
        const auto placed = SocketWorld(registry, parent->second, *socket);
        if (!placed) continue;
        const items::Pose item{ { attached.itemX, attached.itemY, attached.itemZ },
                                items::FromEuler({ attached.itemRotX, attached.itemRotY, attached.itemRotZ }) };
        const auto& transform = view.get<const scene::Transform>(entity);
        out[entity] = PoseMatrix(items::Compose(*placed, item), { transform.scale.x, transform.scale.y, transform.scale.z });
    }
    return out;
}

juce::Matrix3D<float> Inverse(const juce::Matrix3D<float>& matrix)
{
    const float* m = matrix.mat;
    float inv[16];
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    const float det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    juce::Matrix3D<float> out;
    if (std::abs(det) < 1e-12f) return out;
    for (int i = 0; i < 16; ++i) out.mat[i] = inv[i] / det;
    return out;
}
} // namespace ce::character
