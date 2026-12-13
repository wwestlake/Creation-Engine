// AnimationRig checks (docs/ANIMATION_RIG.md): IK chains reach, look-at faces, masks select subtrees, blending and additive
// layers, and a rig evaluated on a registry entity fires its events and places its hit boxes.
#include "Animation/AnimationRig.h"

#include <cmath>
#include <cstdio>

using namespace ce;
using animation::Vec3;

namespace
{
int failures = 0;
void Check(bool ok, const char* what, double value = 0.0)
{
    std::printf("%s %s (%.5f)\n", ok ? "PASS" : "FAIL", what, value);
    if (!ok) ++failures;
}

// A straight chain along +Y: joint i at height i, each the child of the one before.
scene::Skeleton Chain(int joints)
{
    scene::Skeleton s;
    for (int i = 0; i < joints; ++i) {
        scene::Skeleton::Joint j;
        j.name = "j" + juce::String(i);
        j.parentIndex = i - 1;
        j.bindTranslation = { 0.0f, i == 0 ? 0.0f : 1.0f, 0.0f };
        s.joints.push_back(j);
    }
    return s;
}

Vec3 PositionOf(const scene::Skeleton& s, const animation::Pose& p, int joint)
{
    const auto m = animation::JointModelMatrices(s, p);
    return { m[static_cast<std::size_t>(joint)].mat[12], m[static_cast<std::size_t>(joint)].mat[13], m[static_cast<std::size_t>(joint)].mat[14] };
}

AnimationChannel RotationChannel(int joint, float angleAtEnd)
{
    AnimationChannel c;
    c.jointIndex = joint;
    c.path = AnimationChannel::Path::Rotation;
    c.times = { 0.0f, 1.0f };
    const float h = angleAtEnd * 0.5f;
    c.values = { 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, std::sin(h), std::cos(h) };   // about Z
    return c;
}
} // namespace

int main()
{
    {
        auto s = Chain(3);
        auto pose = animation::BindPose(s);
        const Vec3 target{ 1.0f, 1.0f, 0.0f };
        animation::SolveChain(s, pose, { 0, 1, 2 }, target, { 1.0f, 0.0f, 0.0f }, 10);
        const float error = (PositionOf(s, pose, 2) - target).length();
        Check(error < 1e-3f, "two-bone chain reaches", error);
        Check((PositionOf(s, pose, 1) - PositionOf(s, pose, 0)).length() > 0.999f, "two-bone keeps bone length", (PositionOf(s, pose, 1) - PositionOf(s, pose, 0)).length());
        Check(PositionOf(s, pose, 1).x > 0.0f, "two-bone bends toward the pole", PositionOf(s, pose, 1).x);
    }
    {
        auto s = Chain(5);
        auto pose = animation::BindPose(s);
        const Vec3 target{ 2.0f, 2.5f, 0.5f };
        animation::SolveChain(s, pose, { 0, 1, 2, 3, 4 }, target, { 1.0f, 0.0f, 0.0f }, 20);
        const float error = (PositionOf(s, pose, 4) - target).length();
        Check(error < 1e-2f, "FABRIK chain reaches", error);
    }
    {
        auto s = Chain(3);
        auto pose = animation::BindPose(s);
        const Vec3 target{ 5.0f, 2.0f, 5.0f };
        animation::SolveLookAt(s, pose, { 1, 2 }, { { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 1.0f } }, target, 3.0f);
        const auto m = animation::JointModelMatrices(s, pose);
        const Vec3 forward{ m[2].mat[8], m[2].mat[9], m[2].mat[10] };
        const auto want = (target - PositionOf(s, pose, 2)).normalized();
        const float dot = animation::Dot(forward.normalized(), want);
        Check(dot > 0.999f, "look-at faces the target", dot);
        auto limited = animation::BindPose(s);
        animation::SolveLookAt(s, limited, { 2 }, { { 0.0f, 0.0f, 1.0f } }, { 3.0f, 2.0f, -5.0f }, 0.5f);
        const auto lm = animation::JointModelMatrices(s, limited);
        const float turned = std::acos(std::clamp(lm[2].mat[10], -1.0f, 1.0f));
        Check(std::abs(turned - 0.5f) < 1e-3f, "look-at stops at its limit", turned);
    }
    {
        auto s = Chain(4);
        juce::StringArray unknown;
        const auto mask = animation::MaskFromRoots(s, "j2, nothere", unknown);
        Check(mask[0] == 0.0f && mask[1] == 0.0f && mask[2] == 1.0f && mask[3] == 1.0f, "mask covers the subtree");
        Check(unknown.size() == 1, "mask reports unknown joints");

        AnimationClip clip;
        clip.name = "Bend";
        clip.duration = 1.0f;
        clip.channels.push_back(RotationChannel(1, 1.0f));
        animation::Pose base = animation::BindPose(s), sample;
        animation::SampleClipPose(clip, 1.0f, s, sample);
        auto blended = base;
        animation::BlendPoses(blended, sample, 0.5f, {});
        const float half = 2.0f * std::asin(std::abs(blended[1].r.z));
        Check(std::abs(half - 0.5f) < 2e-2f, "blend at half weight", half);
        auto masked = base;
        animation::BlendPoses(masked, sample, 1.0f, mask);
        Check(std::abs(masked[1].r.z) < 1e-6f, "mask keeps unmasked joints");
        animation::Pose reference;
        animation::SampleClipPose(clip, 0.0f, s, reference);
        auto added = sample;   // already bent by 1 rad; adding the same motion bends it to 2 rad
        animation::AddPose(added, sample, reference, 1.0f, {});
        const float twice = 2.0f * std::asin(std::abs(added[1].r.z));
        Check(std::abs(twice - 2.0f) < 1e-3f, "additive adds the motion", twice);
    }
    {
        // A rig on a registry entity: base clip events and the complete event, an IK chain to a target entity, hit boxes.
        entt::registry registry;
        const auto e = registry.create();
        registry.emplace<scene::Name>(e, scene::Name{ "Rigged" });
        auto s = Chain(3);
        registry.emplace<scene::Skeleton>(e, s);
        auto clips = std::make_shared<std::vector<AnimationClip>>();
        AnimationClip clip;
        clip.name = "Wave";
        clip.duration = 1.0f;
        clip.channels.push_back(RotationChannel(1, 0.3f));
        clips->push_back(clip);
        registry.emplace<scene::Animator>(e, scene::Animator{ clips, 0, 0.0f, false, false });
        scene::AnimationRig rig;
        rig.baseClip = "Wave";
        rig.events.push_back({ "Wave", 0.5f, "hit" });
        scene::AnimationRig::Ik ik;
        ik.name = "Reach";
        ik.root = "j0";
        ik.tip = "j2";
        ik.target = "Goal";
        ik.pole = { 1.0f, 0.0f, 0.0f };
        rig.iks.push_back(ik);
        rig.hitBoxes.push_back({ "upper", "j0", "j1", 0.2f });
        registry.emplace<scene::AnimationRig>(e, rig);
        const auto goal = registry.create();
        registry.emplace<scene::Name>(goal, scene::Name{ "Goal" });
        registry.emplace<scene::Transform>(goal, scene::Transform{ { 1.2f, 1.0f, 0.3f } });
        const juce::Matrix3D<float> identity;
        for (int frame = 0; frame < 70; ++frame) {
            auto* animator = registry.try_get<scene::Animator>(e);
            auto* r = registry.try_get<scene::AnimationRig>(e);
            (void)animation::EvaluateEntityAnimation(registry, e, registry.get<scene::Skeleton>(e), animator, r, 1.0f / 60.0f, identity, identity);
        }
        auto& r = registry.get<scene::AnimationRig>(e);
        const auto first = animation::TakeEvent(r);
        const auto second = animation::TakeEvent(r);
        Check(first == "hit" && second == "complete", "events: authored, then complete");
        Check(r.state->iks[0].error >= 0.0f && r.state->iks[0].error < 1e-3f, "rig IK reaches the target entity", r.state->iks[0].error);
        Check(r.state->hitBoxes[0].valid, "hit box placed");
        const auto hit = animation::HitRay(registry, { 0.5f, 0.05f, -2.0f }, { 0.0f, 0.0f, 1.0f }, 10.0f);
        Check(hit == "Rigged:upper", "ray hits the hit box");
        const auto miss = animation::HitRay(registry, { 0.5f, 1.0f, -2.0f }, { 0.0f, 0.0f, 1.0f }, 10.0f);
        Check(miss.empty(), "ray beside the hit box misses");
        animation::SetIkWeight(r, "Reach", 0.0f, 0.5f);
        for (int frame = 0; frame < 40; ++frame)
            (void)animation::EvaluateEntityAnimation(registry, e, registry.get<scene::Skeleton>(e), registry.try_get<scene::Animator>(e), &r, 1.0f / 60.0f, identity, identity);
        Check(r.state->iks[0].weight == 0.0f, "IK weight fades out", r.state->iks[0].weight);
    }
    std::printf("%s: %d failure(s)\n", failures == 0 ? "AnimationRigSmoke passed" : "AnimationRigSmoke FAILED", failures);
    return failures == 0 ? 0 : 1;
}
