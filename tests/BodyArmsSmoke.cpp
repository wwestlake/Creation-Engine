// Tracked arms and hands (docs/PLAYER_BODY.md §5): a BodyPose hand puts the wrist on its target, turns the hand to the
// controller, bends the elbow down and out, lifts the clavicle for far reaches, rolls the forearm twist joint and curls
// the fingers; inactive hands leave the arm to the animation. Checked on a Y-up rig and on a Z-up rig.
#include "Animation/AnimationRig.h"
#include "Character/TrackedBody.h"
#include "Scene/TransformHierarchy.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <tuple>

using namespace ce;
using V = juce::Vector3D<float>;

namespace
{
int failures = 0;
void Check(bool ok, const char* what, double value = 0.0)
{
    std::printf("%s %s (%.5f)\n", ok ? "PASS" : "FAIL", what, value);
    if (!ok) ++failures;
}

V Apply(const juce::Matrix3D<float>& m, V p, float w = 1.0f)
{
    return { m.mat[0] * p.x + m.mat[4] * p.y + m.mat[8] * p.z + m.mat[12] * w,
             m.mat[1] * p.x + m.mat[5] * p.y + m.mat[9] * p.z + m.mat[13] * w,
             m.mat[2] * p.x + m.mat[6] * p.y + m.mat[10] * p.z + m.mat[14] * w };
}
float Degrees(V a, V b) { return std::acos(std::clamp((a.normalised() * b.normalised()), -1.0f, 1.0f)) * 57.29578f; }
bool Finite(V v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

// World (Y-up, facing -Z, left is -X) offsets of each joint from its parent; `toSkeleton` maps them into the rig's frame.
struct Figure {
    scene::Skeleton skeleton;
    juce::Matrix3D<float> model;   // skeleton space -> world
};

Figure Build(bool zUp, bool withHands = true)
{
    Figure f;
    // Z-up rig: skeleton (x, y, z) is world (x, z, -y).
    const float zu[16] = { 1, 0, 0, 0, 0, 0, -1, 0, 0, 1, 0, 0, 0, 0, 0, 1 };
    f.model = zUp ? juce::Matrix3D<float>(zu) : juce::Matrix3D<float>();
    const auto toSkeleton = [&](V w) { return zUp ? V{ w.x, -w.z, w.y } : w; };
    auto& s = f.skeleton;
    const auto add = [&](juce::String name, int parent, V offset) {
        scene::Skeleton::Joint j;
        j.name = name;
        j.parentIndex = parent;
        j.bindTranslation = toSkeleton(offset);
        s.joints.push_back(j);
        return static_cast<int>(s.joints.size()) - 1;
    };
    const int pelvis = add("pelvis", -1, { 0, 1.0f, 0 });
    const int spine = add("spine_01", pelvis, { 0, 0.25f, 0 });
    const int neck = add("neck_01", spine, { 0, 0.25f, 0 });
    add("head", neck, { 0, 0.12f, 0 });
    for (int side = 0; side < 2; ++side) {
        const float x = side == 0 ? -1.0f : 1.0f;
        const juce::String sx = side == 0 ? "_l" : "_r";
        const int clavicle = add("clavicle" + sx, spine, { 0.03f * x, 0.17f, 0 });
        const int upper = add("upperarm" + sx, clavicle, { 0.15f * x, 0.03f, 0 });
        const int lower = add("lowerarm" + sx, upper, { 0.28f * x, 0, 0 });
        if (!withHands) continue;
        const int hand = add("hand" + sx, lower, { 0.25f * x, 0, 0 });
        add("lowerarm_twist_01" + sx, lower, { 0.12f * x, 0, 0 });
        const std::tuple<const char*, float, float> fingers[] = { { "index", -0.02f, 0.035f }, { "middle", 0.0f, 0.04f },
                                                                  { "ring", 0.02f, 0.035f }, { "pinky", 0.04f, 0.03f } };
        for (const auto& [name, z, step] : fingers) {
            int j = add(juce::String(name) + "_01" + sx, hand, { 0.09f * x, 0, z });
            j = add(juce::String(name) + "_02" + sx, j, { step * x, 0, 0 });
            add(juce::String(name) + "_03" + sx, j, { step * x, 0, 0 });
        }
        int t = add("thumb_01" + sx, hand, { 0.03f * x, 0, -0.03f });
        t = add("thumb_02" + sx, t, { 0.03f * x, 0, -0.02f });
        add("thumb_03" + sx, t, { 0.025f * x, 0, -0.015f });
    }
    const auto pose = animation::BindPose(s);
    const auto local = animation::LocalMatrices(pose);
    for (std::size_t i = 0; i < s.joints.size(); ++i) s.joints[i].localBindTransform = local[i];
    return f;
}

struct Result {
    std::vector<juce::Matrix3D<float>> joints;   // joint -> world
    scene::BodyPose body;
};

Result Evaluate(const Figure& f, const scene::BodyPose& body)
{
    entt::registry registry;
    const auto root = registry.create();
    registry.emplace<engine::Transform>(root);
    registry.emplace<scene::BodyPose>(root, body);
    const auto part = registry.create();
    registry.emplace<scene::Parent>(part, scene::Parent{ root });
    const auto local = animation::EvaluateEntityAnimation(registry, part, f.skeleton, nullptr, nullptr, 0.0f, f.model, juce::Matrix3D<float>());
    Result r;
    r.body = registry.get<scene::BodyPose>(root);
    std::vector<juce::Matrix3D<float>> model(local.size());
    for (std::size_t i = 0; i < local.size(); ++i) {
        const int p = f.skeleton.joints[i].parentIndex;
        model[i] = p >= 0 ? model[static_cast<std::size_t>(p)] * local[i] : f.skeleton.joints[i].rootParentBindTransform * local[i];
    }
    for (auto& m : model) r.joints.push_back(f.model * m);
    return r;
}

int Joint(const Figure& f, const char* name) { return animation::FindJoint(f.skeleton, name); }
V At(const Result& r, int j) { return { r.joints[static_cast<std::size_t>(j)].mat[12], r.joints[static_cast<std::size_t>(j)].mat[13], r.joints[static_cast<std::size_t>(j)].mat[14] }; }

scene::BodyPose StandingBody(const Figure& f)
{
    scene::BodyPose body;
    body.active = true;
    const auto rest = Evaluate(f, scene::BodyPose{});
    const auto head = At(rest, Joint(f, "head"));
    body.head = { head.x, head.y, head.z };
    body.look = { 0, 0, -1 };
    body.facing = { 0, 0, -1 };
    return body;
}

// The hand's palm normal in the world: the rig's bind palm is "down" with identity bind rotations.
V Palm(const Figure& f, const Result& r, int hand, bool zUp)
{
    const auto& m = r.joints[static_cast<std::size_t>(hand)];
    (void)f;
    return -Apply(m, zUp ? V{ 0, 0, 1 } : V{ 0, 1, 0 }, 0.0f).normalised();
}

void Run(bool zUp)
{
    const char* frame = zUp ? "[z-up]" : "[y-up]";
    std::printf("%s\n", frame);
    const auto f = Build(zUp);
    const int handL = Joint(f, "hand_l"), handR = Joint(f, "hand_r"), lowerL = Joint(f, "lowerarm_l"), upperL = Joint(f, "upperarm_l");
    const int upperR = Joint(f, "upperarm_r"), lowerR = Joint(f, "lowerarm_r"), middleL = Joint(f, "middle_01_l");
    const auto rest = Evaluate(f, StandingBody(f));

    // Inactive hands: the arm is the animation's.
    Check(rest.body.armsSolved == 0, "inactive hands solve no arm", rest.body.armsSolved);
    Check((At(rest, handL) - V{ -0.71f, 1.45f, 0 }).length() < 1e-4f, "inactive left hand stays at its animated place", (At(rest, handL) - V{ -0.71f, 1.45f, 0 }).length());

    // Left hand in front of the chest, pointing forward, palm toward the midline.
    auto body = StandingBody(f);
    auto& left = body.hands[0];
    left.active = true;
    left.wrist = { -0.22f, 1.18f, -0.38f };
    left.along = { 0, 0, -1 };
    left.palm = { 1, 0, 0 };
    const auto reach = Evaluate(f, body);
    const V goal{ -0.22f, 1.18f, -0.38f };
    Check(reach.body.armsSolved == 1, "one hand solved", reach.body.armsSolved);
    Check((At(reach, handL) - goal).length() < 0.005f, "left wrist reaches its target", (At(reach, handL) - goal).length());
    Check(std::abs(reach.body.hands[0].reachError - (At(reach, handL) - goal).length()) < 1e-3f, "reachError reports the wrist miss", reach.body.hands[0].reachError);
    Check(Degrees(At(reach, middleL) - At(reach, handL), { 0, 0, -1 }) < 2.0f, "knuckles point along the controller", Degrees(At(reach, middleL) - At(reach, handL), { 0, 0, -1 }));
    Check(Degrees(Palm(f, reach, handL, zUp), { 1, 0, 0 }) < 2.0f, "palm faces the controller's palm side", Degrees(Palm(f, reach, handL, zUp), { 1, 0, 0 }));
    const auto shoulder = At(reach, upperL), elbow = At(reach, lowerL), mid = (shoulder + goal) * 0.5f;
    Check(elbow.y < mid.y - 0.02f, "elbow bends downward", mid.y - elbow.y);
    Check(elbow.x < mid.x, "elbow bends outward", mid.x - elbow.x);
    const float upperLength = (elbow - shoulder).length(), lowerLength = (At(reach, handL) - elbow).length();
    Check(std::abs(upperLength - 0.28f) < 1e-3f && std::abs(lowerLength - 0.25f) < 1e-3f, "arm bones keep their lengths", std::abs(upperLength - 0.28f) + std::abs(lowerLength - 0.25f));
    Check((At(reach, handR) - At(rest, handR)).length() < 1e-4f, "the other arm is untouched", (At(reach, handR) - At(rest, handR)).length());

    // Right hand far out of reach: the arm points straight at it and the clavicle lifts toward it.
    auto far = StandingBody(f);
    auto& right = far.hands[1];
    right.active = true;
    right.wrist = { 1.0f, 2.4f, -0.2f };
    right.along = { 1, 0, 0 };
    right.palm = { 0, -1, 0 };
    const auto stretched = Evaluate(f, far);
    const auto shoulderR = At(stretched, upperR), wristR = At(stretched, handR);
    Check(Finite(wristR) && Finite(At(stretched, lowerR)), "far reach stays finite", 0);
    Check(std::abs((wristR - shoulderR).length() - 0.53f) < 0.01f, "far reach straightens the arm", (wristR - shoulderR).length());
    Check(Degrees(wristR - shoulderR, V{ 1.0f, 2.4f, -0.2f } - shoulderR) < 2.0f, "far reach points at the target", Degrees(wristR - shoulderR, V{ 1.0f, 2.4f, -0.2f } - shoulderR));
    Check(shoulderR.y > At(rest, upperR).y + 0.01f, "clavicle lifts for a far, high reach", shoulderR.y - At(rest, upperR).y);

    // Fingers: the trigger curls the index finger toward the palm, the grip the others.
    const int indexTip = Joint(f, "index_03_l"), middleTip = Joint(f, "middle_03_l"), thumbTip = Joint(f, "thumb_03_l");
    const auto palmSide = [&](const Result& r, int tip) { return (At(r, tip) - At(r, handL)) * Palm(f, r, handL, zUp); };
    auto curled = body;
    curled.hands[0].trigger = 1.0f;
    const auto trigger = Evaluate(f, curled);
    Check(palmSide(trigger, indexTip) > palmSide(reach, indexTip) + 0.03f, "trigger curls the index finger", palmSide(trigger, indexTip) - palmSide(reach, indexTip));
    Check(std::abs(palmSide(trigger, middleTip) - palmSide(reach, middleTip)) < 1e-4f, "trigger leaves the middle finger", palmSide(trigger, middleTip) - palmSide(reach, middleTip));
    curled.hands[0].trigger = 0.0f;
    curled.hands[0].grip = 1.0f;
    const auto grip = Evaluate(f, curled);
    Check(palmSide(grip, middleTip) > palmSide(reach, middleTip) + 0.03f, "grip curls the middle finger", palmSide(grip, middleTip) - palmSide(reach, middleTip));
    Check(palmSide(grip, thumbTip) > palmSide(reach, thumbTip) + 0.005f, "grip closes the thumb", palmSide(grip, thumbTip) - palmSide(reach, thumbTip));
    Check((At(grip, handL) - goal).length() < 0.005f, "curling keeps the wrist on target", (At(grip, handL) - goal).length());

    // Forearm twist: a palm-up hand rolls the twist joint about the forearm, by about half the wrist's roll.
    auto rolled = body;
    rolled.hands[0].palm = { 0, 1, 0 };
    const auto twisted = Evaluate(f, rolled);
    const int twist = Joint(f, "lowerarm_twist_01_l");
    const auto twistUp = [&](const Result& r) { return Apply(r.joints[static_cast<std::size_t>(twist)], zUp ? V{ 0, 0, 1 } : V{ 0, 1, 0 }, 0.0f); };
    const float twistTurn = Degrees(twistUp(twisted), twistUp(reach));   // the same arm solve: only the roll differs (90 degrees)
    Check(twistTurn > 25.0f && twistTurn < 65.0f, "forearm twist joint carries half the wrist roll", twistTurn);
    Check(Degrees(Palm(f, twisted, handL, zUp), { 0, 1, 0 }) < 2.0f, "rolled palm faces up", Degrees(Palm(f, twisted, handL, zUp), { 0, 1, 0 }));
}
} // namespace

int main()
{
    Run(false);
    Run(true);

    // A rig without hand joints: the hand is reported unsolved and nothing breaks.
    {
        const auto f = Build(false, false);
        auto body = StandingBody(f);
        body.hands[0].active = true;
        body.hands[0].wrist = { -0.3f, 1.2f, -0.3f };
        const auto r = Evaluate(f, body);
        Check(r.body.armsSolved == 0 && r.body.hands[0].reachError < 0.0f, "rig without hands solves no arm", r.body.armsSolved);
    }

    // Controller grip to hand: OpenXR grip axes, the wrist behind the grip, mirrored for the right hand.
    {
        engine::vr::Pose grip;
        grip.position = { 1.0f, 1.0f, 1.0f };
        const auto l = character::BodyHandFromGrip(grip, 0, 0.25f, 0.5f), r = character::BodyHandFromGrip(grip, 1, 0.0f, 0.0f);
        Check(l.active && l.along.z < -0.99f && l.palm.x > 0.99f && r.palm.x < -0.99f, "grip axes map to along and palm", l.palm.x);
        Check(std::abs(l.wrist.x - 0.98f) < 1e-5f && std::abs(r.wrist.x - 1.02f) < 1e-5f && std::abs(l.wrist.z - 1.08f) < 1e-5f,
              "wrist sits behind the grip, toward the back of the hand", l.wrist.z);
        Check(l.trigger == 0.25f && l.grip == 0.5f, "finger curls carried", l.grip);
        engine::vr::Tracking tracking;
        tracking.headValid = true;
        tracking.head.position = { 0.0f, 1.6f, 0.0f };
        tracking.grip[1] = grip;
        scene::BodyPose body;
        character::PoseBodyFromTracking(body, tracking, { 2.0f, 0.0f, 0.0f }, 0.1f, 0.05f, false);
        Check(body.active && !body.hideHead && !body.hands[0].active && body.hands[1].active && std::abs(body.hands[1].wrist.x - 3.02f) < 1e-5f,
              "replicated tracking poses a remote body at its anchor", body.hands[1].wrist.x);
        Check(std::abs(body.head.y - 1.55f) < 1e-5f && std::abs(body.head.z - 0.1f) < 1e-5f, "head joint sits behind and below the eyes", body.head.z);
    }

    // EMB-2: physical-height calibration of the body's head target.
    {
        character::BodyCalibration none;
        Check(none.BodyEyeY(1.4f) == 1.4f, "uncalibrated body follows the tracked eyes unchanged", 1.4f);
        const character::BodyCalibration tall{ 1.6f, 1.9f, 0.0f };
        Check(std::abs(tall.BodyEyeY(1.6f) - 1.9f) < 1e-5f, "standing player puts a taller avatar at its own eye height", tall.BodyEyeY(1.6f));
        Check(std::abs(tall.BodyEyeY(0.8f) - 0.95f) < 1e-5f, "a player halfway down puts the avatar halfway down", tall.BodyEyeY(0.8f));
        Check(std::abs(tall.BodyEyeY(1.7f) - 2.0f) < 1e-5f, "rising on tiptoe lifts the body by the same amount", tall.BodyEyeY(1.7f));
        Check(tall.BodyEyeY(-0.5f) >= 0.0f, "below the floor never sinks the body", tall.BodyEyeY(-0.5f));
        engine::vr::Tracking tracking;
        tracking.headValid = true;
        tracking.head.position = { 0.0f, 1.6f, 0.0f };
        scene::BodyPose body;
        character::PoseBodyFromTracking(body, tracking, {}, 0.0f, 0.1f, false, {}, &tall);
        Check(std::abs(body.head.y - 1.8f) < 1e-5f, "pose uses the calibrated eye height", body.head.y);
    }

    // EMB-3: remote tracking is eased in, not stepped.
    {
        namespace v = engine::vr;
        v::Tracking a, b;
        a.headValid = b.headValid = true;
        a.head.position = { 0, 1.6f, 0 };
        b.head.position = { 1.0f, 1.6f, 0 };
        b.curl[0] = { 1.0f, 0.5f };
        const auto half = character::SmoothTracking(a, b, 0.5f);
        Check(std::abs(half.head.position.x - 0.5f) < 1e-5f && std::abs(half.curl[0][0] - 0.5f) < 1e-5f, "smoothing blends position and curl", half.head.position.x);
        auto far = b;
        far.head.position = { 10.0f, 1.6f, 0 };
        Check(character::SmoothTracking(a, far, 0.1f).head.position.x == 10.0f, "a teleport snaps instead of gliding", 10.0);
        auto turned = b;
        turned.head.orientation = { 0.0f, 0.7071068f, 0.0f, 0.7071068f };
        const auto q = character::SmoothTracking(a, turned, 0.5f).head.orientation;
        Check(std::abs(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w - 1.0f) < 1e-4f && q.y > 0.3f && q.y < 0.5f, "orientation blend stays a unit rotation", q.y);
        auto flipped = a;
        flipped.head.orientation = { 0, 0, 0, -1 };
        const auto r = character::SmoothTracking(flipped, a, 0.5f).head.orientation;
        Check(std::abs(std::abs(r.w) - 1.0f) < 1e-4f, "opposite-sign quaternions take the short path", r.w);
        v::Tracking s = a;
        for (int i = 0; i < 200000; ++i) { b.head.position.x = float(i % 7); s = character::SmoothTracking(s, b, 0.3f); }
        Check(std::isfinite(s.head.position.x), "smoothing stays finite over 200000 samples", s.head.position.x);
    }

    // EMB-2: tracking guard.
    {
        namespace v = engine::vr;
        character::TrackingGuard guard;
        v::Tracking good;
        good.headValid = true;
        good.head.position = { 0.0f, 1.6f, 0.0f };
        good.grip[0] = v::Pose{ { -0.3f, 1.2f, -0.3f }, { 0, 0, 0, 1 } };
        auto out = guard.Filter(good, 0.011f);
        Check(out.headValid && out.grip[0].has_value(), "good tracking passes", 0.0);
        auto jumped = good;
        jumped.head.position = { 5.0f, 1.6f, 0.0f };
        out = guard.Filter(jumped, 0.011f);
        Check(out.headValid && std::abs(out.head.position.x) < 1e-6f, "a 5 m head jump in one frame is held at the last good pose", out.head.position.x);
        auto nan = good;
        nan.grip[0]->position.x = std::nanf("");
        out = guard.Filter(nan, 0.011f);
        Check(out.grip[0] && std::abs(out.grip[0]->position.x + 0.3f) < 1e-6f, "a non-finite hand pose is replaced by the last good one", out.grip[0]->position.x);
        v::Tracking lost;
        int heldFrames = 0;
        for (int i = 0; i < 100 && guard.Filter(lost, 0.011f).headValid; ++i) ++heldFrames;
        Check(heldFrames > 0 && heldFrames < 100, "lost tracking is held briefly, then the body is dropped", heldFrames);
        out = guard.Filter(good, 0.011f);
        Check(out.headValid, "tracking that returns after a long loss is accepted", 0.0);
        // Bounded memory: the guard keeps no history.
        const auto before = sizeof(guard);
        for (int i = 0; i < 200000; ++i) { good.head.position.y = 1.6f + 0.0001f * float(i % 50); (void)guard.Filter(good, 0.011f); }
        Check(sizeof(guard) == before, "guard state is fixed-size", double(before));
    }

    std::printf("%s: %d failure(s)\n", failures == 0 ? "OK" : "FAILED", failures);
    return failures == 0 ? 0 : 1;
}
