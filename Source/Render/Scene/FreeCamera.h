#pragma once

#include <atomic>
#include <mutex>

#include <JuceHeader.h>

#include "Input/RawMouseInput.h"

namespace ce {

// Fly camera: hold the right mouse button over the viewport to look
// around (mouse delta -> yaw/pitch) and use WASD to move, Q/E for
// down/up -- the standard "hold right-click to fly" convention.
//
// Two different systems own the mouse at two different times, and the
// handoff between them is deliberate, not incidental: before fly mode
// starts, JUCE owns it -- mouseDown (below) is a normal JUCE event and
// is how entry is detected, same as any other click in the app. During
// flying, RawMouseInput consumes relative hardware dx/dy reports; it never
// moves the desktop cursor to manufacture a camera delta. Release is still
// polled as a defensive backstop, because capture can end outside the view.
//
// isLooking_ is set true by mouseDown (message thread) and set false by
// Update() (render thread) -- a real cross-thread write in each
// direction, but a rare, single one-shot flip each way, not a
// contended, high-frequency lock, so a plain atomic<bool> is enough, no
// mutex needed. yaw_/pitch_/position_ are touched only from Update(), so
// they stay plain members.
class FreeCamera final : private juce::MouseListener {
public:
    explicit FreeCamera(juce::Component& viewport);
    ~FreeCamera() override;

    // Call once per frame from the render thread -- polls real mouse/key
    // state and advances position_/yaw_/pitch_ accordingly.
    void Update(float deltaSeconds);
    void AdjustSpeed(float wheelDeltaY);
    void EnableFirstPersonMode() { firstPersonMode_.store(true, std::memory_order_relaxed); }

    // Possessable Designer Character plan, Phase 4: a third mode, alongside
    // fly and firstPersonMode_ above -- position_ is no longer integrated
    // from WASD/fake-gravity here at all while possessed. The real
    // PhysicsWorld::CharacterVirtual (driven elsewhere, via
    // PossessedCharacter::Update) owns movement; SetPossessedFeetPosition
    // below is how its result reaches this camera every tick.
    void EnterPossessedMode() { possessedMode_.store(true, std::memory_order_relaxed); }
    void ExitPossessedMode() { possessedMode_.store(false, std::memory_order_relaxed); }
    // Unlike isLooking_'s rare one-shot cross-thread flip, this is written
    // every possessed tick from whatever thread drives PhysicsWorld
    // (MainComponent's message-thread timer, not this class's own render
    // thread -- see the class comment above on threading), so it needs a
    // real lock, not just an atomic bool. feetPosition is the character
    // capsule's base (Jolt's own convention, see PhysicsWorld::UpdateCharacter);
    // kPossessedEyeHeight lifts it to eye height for the camera itself.
    void SetPossessedFeetPosition(juce::Vector3D<float> feetPosition);
    // CameraDirector supplies an explicit pose for follow/top-down/drone
    // views. The render thread consumes the newest pose atomically at the
    // start of Update(), keeping all modes on this one camera object.
    // orient false: only the position is directed and the camera keeps its own look (first person, where the mouse
    // or headset owns where the eyes point; re-deriving it from a target every tick would discard the mouse's turn).
    void SetDirectedPose(juce::Vector3D<float> position, juce::Vector3D<float> target, bool orient = true);
    void ClearDirectedPose() { hasDirectedPose_.store(false, std::memory_order_release); }
    // Game look (desktop play): a left click in the view locks the mouse to looking, with no button held, until Escape
    // or the app loses the foreground. degreesPerCount is the turn per raw mouse count.
    void SetGameLook(bool enabled, float degreesPerCount);
    // Developer automation: mouse counts applied on the next Update exactly as raw mouse movement while looking.
    void InjectLook(float countsX, float countsY);

    juce::Vector3D<float> Position() const { return position_; }
    juce::Vector3D<float> Target() const { return position_ + Forward(); }

private:
    void mouseDown(const juce::MouseEvent& event) override;
    void mouseUp(const juce::MouseEvent& event) override;

    juce::Vector3D<float> Forward() const;
    juce::Vector3D<float> FlatForward() const;

    juce::Component& viewport_;

    // Angled slightly down by default so a scene sitting near the origin
    // (like the seeded demo entity, at ground level) is actually in view
    // on launch -- pitch 0 from this height looks dead level, past it.
    juce::Vector3D<float> position_{ 0.0f, 1.6f, 5.0f };
    float yaw_ = 0.0f;     // radians; 0 looks down -Z.
    float pitch_ = -0.25f;
    std::atomic<bool> isLooking_{ false };
    input::RawMouseInput rawMouse_;
    std::atomic<bool> firstPersonMode_{ false };
    std::atomic<float> speedMultiplier_{ 1.0f };

    std::atomic<bool> possessedMode_{ false };
    std::mutex possessedPositionMutex_;
    juce::Vector3D<float> possessedFeetPosition_{};
    static constexpr float kPossessedEyeHeight = 1.6f;
    std::atomic<bool> gameLook_{ false };
    std::atomic<float> injectedLookX_{ 0.0f }, injectedLookY_{ 0.0f };
    std::atomic<float> gameLookRadians_{ 0.0026f };
    std::atomic<bool> hasDirectedPose_{ false };
    bool directedOrient_ = true;
    std::mutex directedPoseMutex_;
    juce::Vector3D<float> directedPosition_{};
    juce::Vector3D<float> directedTarget_{ 0.0f, 0.0f, -1.0f };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(FreeCamera)
};

} // namespace ce
