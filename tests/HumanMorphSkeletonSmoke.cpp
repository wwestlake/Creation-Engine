// Adaptive skeleton checks (docs/PLAYER_BODY.md §4): joints move with the human morph, the bind pose still skins to
// exactly the morphed mesh, clip translations keep their motion on the new rest lengths, IK reaches on the adapted
// rig, and a neutral or cleared morph leaves the original anatomy.
#include "Animation/AnimationRig.h"
#include "Character/HumanMorphSkeleton.h"
#include "Scene/AnimationSampler.h"

#include <cmath>
#include <cstdio>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <psapi.h>
#pragma comment(lib, "psapi.lib")
#endif

using namespace ce;

namespace
{
size_t WorkingSetBytes()
{
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS counters{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters))) return counters.WorkingSetSize;
#endif
    return 0;
}
int failures = 0;
void Check(bool ok, const char* what, double value = 0.0)
{
    std::printf("%s %s (%.5f)\n", ok ? "PASS" : "FAIL", what, value);
    if (!ok) ++failures;
}

juce::Vector3D<float> Apply(const juce::Matrix3D<float>& m, juce::Vector3D<float> p)
{
    return { m.mat[0] * p.x + m.mat[4] * p.y + m.mat[8] * p.z + m.mat[12],
             m.mat[1] * p.x + m.mat[5] * p.y + m.mat[9] * p.z + m.mat[13],
             m.mat[2] * p.x + m.mat[6] * p.y + m.mat[10] * p.z + m.mat[14] };
}

juce::Matrix3D<float> Inverse(const juce::Matrix3D<float>& m)
{
    const float a = m.mat[0], b = m.mat[4], c = m.mat[8], d = m.mat[1], e = m.mat[5], f = m.mat[9];
    const float g = m.mat[2], h = m.mat[6], i = m.mat[10];
    const float A = e * i - f * h, B = -(d * i - f * g), C = d * h - e * g;
    const float s = 1.0f / (a * A + b * B + c * C);
    const float r00 = A * s, r01 = -(b * i - c * h) * s, r02 = (b * f - c * e) * s;
    const float r10 = B * s, r11 = (a * i - c * g) * s, r12 = -(a * f - c * d) * s;
    const float r20 = C * s, r21 = -(a * h - b * g) * s, r22 = (a * e - b * d) * s;
    const float tx = m.mat[12], ty = m.mat[13], tz = m.mat[14];
    float out[16] = { r00, r10, r20, 0, r01, r11, r21, 0, r02, r12, r22, 0,
                      -(r00 * tx + r01 * ty + r02 * tz), -(r10 * tx + r11 * ty + r12 * tz), -(r20 * tx + r21 * ty + r22 * tz), 1 };
    return juce::Matrix3D<float>(out);
}

juce::Vector3D<float> Position(const juce::Matrix3D<float>& m) { return { m.mat[12], m.mat[13], m.mat[14] }; }

float MaxDifference(const juce::Matrix3D<float>& a, const juce::Matrix3D<float>& b)
{
    float worst = 0.0f;
    for (int i = 0; i < 16; ++i) worst = std::max(worst, std::abs(a.mat[i] - b.mat[i]));
    return worst;
}

// A MakeHuman-like Z-up figure 1.8 m tall (mesh space = skeleton space, scaled by 0.01 at the armature root like the
// real exports): hips, spine, a shoulder, an elbow off to the side and a hand. The root is turned 90 degrees about Z
// so parent frames are not axis aligned.
scene::Skeleton Figure()
{
    scene::Skeleton s;
    const auto add = [&](const char* name, int parent, juce::Vector3D<float> t, float rotZ) {
        scene::Skeleton::Joint j;
        j.name = name;
        j.parentIndex = parent;
        j.bindTranslation = t;
        j.bindRotation[2] = std::sin(rotZ * 0.5f);
        j.bindRotation[3] = std::cos(rotZ * 0.5f);
        if (parent < 0) {
            float root[16] = { 0.01f, 0, 0, 0, 0, 0.01f, 0, 0, 0, 0, 0.01f, 0, 0, 0, 0, 1 };
            j.rootParentBindTransform = juce::Matrix3D<float>(root);
        }
        s.joints.push_back(j);
    };
    const float quarter = 1.5707963f;
    add("hips", -1, { 0, 0, 100 }, quarter);           // model (0,0,1.0); local +X now points along model +Y
    add("spine", 0, { 0, 0, 35 }, -quarter);            // model (0,0,1.35), axis aligned again
    add("upperarm_l", 1, { 18, 0, 5 }, 0);              // model (0.18,0,1.40): in the shoulder band
    add("lowerarm_l", 2, { 30, 0, 0 }, 0);              // model (0.48,0,1.40): outside the body
    add("hand_l", 3, { 25, 0, 0 }, 0);
    const auto pose = animation::BindPose(s);
    const auto local = animation::LocalMatrices(pose);
    const auto model = animation::JointModelMatrices(s, pose);
    for (std::size_t i = 0; i < s.joints.size(); ++i) {
        s.joints[i].localBindTransform = local[i];
        s.joints[i].inverseBindMatrix = Inverse(model[i]);
    }
    return s;
}

character::HumanMorph Morph(float mass, float muscle, float legs, float frame)
{
    character::HumanMorph m;
    m.basis = { 1.8f, 0.0f, 0.0f, 0.0f };
    m.body = { mass, muscle, legs, frame };
    return m;
}
} // namespace

int main()
{
    const auto original = Figure();
    {
        scene::Skeleton adapted;
        const int moved = character::AdaptSkeletonToHumanMorph(original, Morph(0.0f, 0.0f, 0.0f, 0.0f), adapted);
        Check(moved == 0, "neutral morph moves no joint", moved);
    }

    const auto morph = Morph(1.0f, 1.0f, 1.0f, 0.12f);
    scene::Skeleton adapted;
    const int moved = character::AdaptSkeletonToHumanMorph(original, morph, adapted);
    Check(moved >= 3, "strong morph moves hips, spine and shoulder", moved);

    const auto bindOriginal = animation::BindPose(original);
    const auto bindAdapted = animation::BindPose(adapted);
    const auto modelOriginal = animation::JointModelMatrices(original, bindOriginal);
    const auto modelAdapted = animation::JointModelMatrices(adapted, bindAdapted);
    float jointError = 0.0f, skinError = 0.0f, rotationError = 0.0f;
    const auto skinOriginal = scene::ComputeSkinningMatrices(original, animation::LocalMatrices(bindOriginal));
    const auto skinAdapted = scene::ComputeSkinningMatrices(adapted, animation::LocalMatrices(bindAdapted));
    for (std::size_t j = 0; j < original.joints.size(); ++j) {
        const auto expected = character::MorphHumanPoint(morph, Position(modelOriginal[j]));
        jointError = std::max(jointError, (Position(modelAdapted[j]) - expected).length());
        skinError = std::max(skinError, MaxDifference(skinOriginal[j], skinAdapted[j]));
        for (int k : { 0, 1, 2, 4, 5, 6, 8, 9, 10 })
            rotationError = std::max(rotationError, std::abs(modelOriginal[j].mat[k] - modelAdapted[j].mat[k]));
    }
    Check(jointError < 1e-4f, "every joint sits on the morphed body", jointError);
    Check(skinError < 1e-4f, "bind pose skins to exactly the morphed mesh", skinError);
    Check(rotationError < 1e-5f, "joint orientations are unchanged", rotationError);
    {
        const float before = (Position(modelOriginal[3]) - Position(modelOriginal[2])).length();
        const float after = (Position(modelAdapted[3]) - Position(modelAdapted[2])).length();
        Check(std::abs(after - before) > 0.005f, "upper arm length follows the wider shoulders", after - before);
    }

    // A clip that bobs the hips: the adapted rig keeps the bob on top of its new rest height.
    AnimationClip clip;
    clip.name = "Bob";
    AnimationChannel bob;
    bob.jointIndex = 0;
    bob.path = AnimationChannel::Path::Translation;
    bob.times = { 0.0f, 1.0f };
    bob.values = { 0, 0, 100, 0, 0, 104 };
    clip.channels.push_back(bob);
    {
        animation::Pose po, pa;
        animation::SampleClipPose(clip, 1.0f, original, po);
        animation::SampleClipPose(clip, 1.0f, adapted, pa);
        const float restShift = (bindAdapted[0].t - bindOriginal[0].t).length();
        const float sampledShift = (pa[0].t - po[0].t).length();
        Check(restShift > 1e-3f && std::abs(sampledShift - restShift) < 1e-4f, "rig sampler keeps clip motion on the new rest", sampledShift);
        const auto lo = scene::SampleLocalTransforms(clip, 1.0f, original);
        const auto la = scene::SampleLocalTransforms(clip, 1.0f, adapted);
        const float renderShift = (Position(la[0]) - Position(lo[0])).length();
        Check(std::abs(renderShift - restShift) < 1e-4f, "render sampler keeps clip motion on the new rest", renderShift);
    }

    // IK on the adapted arm: two-bone solve reaches a target inside the new reach.
    {
        auto pose = animation::BindPose(adapted);
        const auto shoulder = Position(modelAdapted[2]);
        const juce::Vector3D<float> goal = shoulder + juce::Vector3D<float>{ 0.25f, -0.25f, -0.2f };
        animation::SolveChain(adapted, pose, { 2, 3, 4 }, { goal.x, goal.y, goal.z }, { 0.0f, -1.0f, 0.0f }, 16);
        const auto tip = Position(animation::JointModelMatrices(adapted, pose)[4]);
        Check((tip - goal).length() < 1e-3f, "two-bone IK reaches on the adapted arm", (tip - goal).length());
    }

    // Clearing: adapting from the original again with a neutral morph restores it exactly.
    {
        scene::Skeleton cleared;
        character::AdaptSkeletonToHumanMorph(original, Morph(0, 0, 0, 0), cleared);
        float worst = 0.0f;
        for (std::size_t j = 0; j < original.joints.size(); ++j)
            worst = std::max(worst, MaxDifference(cleared.joints[j].inverseBindMatrix, original.joints[j].inverseBindMatrix));
        Check(worst < 1e-6f, "neutral morph restores the original rig", worst);
    }

    // Bounded memory: re-adapting the skeleton (every morph change, every spawn) must not grow the process.
    {
        scene::Skeleton scratch;
        for (int i = 0; i < 2000; ++i) character::AdaptSkeletonToHumanMorph(original, Morph(float(i % 7) / 7.0f, 0.5f, 1.0f, 0.1f), scratch);
        const auto before = WorkingSetBytes();
        for (int i = 0; i < 200000; ++i) character::AdaptSkeletonToHumanMorph(original, Morph(float(i % 11) / 11.0f, 0.3f, float(i % 5) / 5.0f, 0.1f), scratch);
        const auto after = WorkingSetBytes();
        const double growthMb = (double(after) - double(before)) / (1024.0 * 1024.0);
        Check(before == 0 || growthMb < 8.0, "200000 skeleton adaptations grow the working set by under 8 MB", growthMb);
    }

    std::printf("%s\n", failures == 0 ? "ALL PASS" : "FAILURES");
    return failures == 0 ? 0 : 1;
}
