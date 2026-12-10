#include "Render/Scene/FreeCamera.h"

#include <cmath>

namespace ce {

FreeCamera::FreeCamera(juce::Component& viewport) : viewport_(viewport) {
    // Nested too: in a game the Game UI surface lies over the view, and a click on it must still start game look.
    viewport_.addMouseListener(this, true);
}

FreeCamera::~FreeCamera() {
    viewport_.removeMouseListener(this);
}

juce::Vector3D<float> FreeCamera::Forward() const {
    return { std::sin(yaw_) * std::cos(pitch_), std::sin(pitch_), -std::cos(yaw_) * std::cos(pitch_) };
}

juce::Vector3D<float> FreeCamera::FlatForward() const {
    return { std::sin(yaw_), 0.0f, -std::cos(yaw_) };
}

// JUCE-side: entry only. Nothing here reads mouse position or touches
// the cursor -- Update() takes over entirely once isLooking_ flips true.
void FreeCamera::mouseDown(const juce::MouseEvent& event) {
    if (gameLook_.load(std::memory_order_relaxed) && event.mods.isLeftButtonDown() && !rawMouse_.isCapturing()) {
        viewport_.grabKeyboardFocus();
        if (rawMouse_.beginCapture(viewport_)) isLooking_.store(true, std::memory_order_relaxed);
        return;
    }
    if (event.eventComponent != &viewport_) return;   // editor fly look starts only on the view itself
    viewport_.grabKeyboardFocus();
    if (!event.mods.isRightButtonDown()) return;
    if (!rawMouse_.beginCapture(viewport_)) return;
    isLooking_.store(true, std::memory_order_relaxed);
}

void FreeCamera::mouseUp(const juce::MouseEvent& event) {
    if (gameLook_.load(std::memory_order_relaxed)) return;
    if (!event.mods.isRightButtonDown()) {
        isLooking_.store(false, std::memory_order_relaxed);
        rawMouse_.endCapture();
    }
}

void FreeCamera::Update(float deltaSeconds) {
    const bool flaggedLooking = isLooking_.load(std::memory_order_relaxed);

    const bool gameLook = gameLook_.load(std::memory_order_relaxed);
    if (flaggedLooking && gameLook) {
        // Game look holds until Escape or until another app takes the foreground.
        if (!juce::Process::isForegroundProcess() || juce::KeyPress::isKeyCurrentlyDown(juce::KeyPress::escapeKey)) {
            isLooking_.store(false, std::memory_order_relaxed);
            rawMouse_.endCapture();
        }
    } else if (flaggedLooking && !juce::ModifierKeys::getCurrentModifiersRealtime().isRightButtonDown()) {
        // A release outside the viewport can bypass JUCE's mouseUp. Raw
        // capture is ended asynchronously on the message thread.
        isLooking_.store(false, std::memory_order_relaxed);
        rawMouse_.endCapture();
    }

    const bool isLooking = isLooking_.load(std::memory_order_relaxed);
    const float sensitivity = gameLook ? gameLookRadians_.load(std::memory_order_relaxed) : 0.005f;
    if (isLooking) {
        const auto delta = rawMouse_.consumeDeltas();
        yaw_ += delta.x * sensitivity;
        pitch_ = juce::jlimit(-1.5f, 1.5f, pitch_ - delta.y * sensitivity);
    }
    {
        const float injectedX = injectedLookX_.exchange(0.0f, std::memory_order_relaxed);
        const float injectedY = injectedLookY_.exchange(0.0f, std::memory_order_relaxed);
        yaw_ += injectedX * sensitivity;
        pitch_ = juce::jlimit(-1.5f, 1.5f, pitch_ - injectedY * sensitivity);
    }

    if (hasDirectedPose_.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> lock(directedPoseMutex_);
        position_ = directedPosition_;
        if (!directedOrient_) return;
        const auto direction = (directedTarget_ - directedPosition_).normalised();
        yaw_ = std::atan2(direction.x, -direction.z);
        pitch_ = std::asin(juce::jlimit(-1.0f, 1.0f, direction.y));
        return;
    }

    if (possessedMode_.load(std::memory_order_relaxed)) {
        // Look-around above still applies (holding right-click still turns
        // the head); position_ itself comes entirely from whatever was last
        // handed in via SetPossessedFeetPosition -- no WASD/gravity here.
        juce::Vector3D<float> feet;
        {
            std::lock_guard<std::mutex> lock(possessedPositionMutex_);
            feet = possessedFeetPosition_;
        }
        position_ = feet + juce::Vector3D<float>{ 0.0f, kPossessedEyeHeight, 0.0f };
        return;
    }

    const bool firstPerson = firstPersonMode_.load(std::memory_order_relaxed);
    if (!firstPerson && !isLooking) {
        return;
    }

    // isKeyCurrentlyDown polls real OS key state, not JUCE focus/event
    // routing -- without this check, WASD typed into some other app
    // entirely (this chat, a browser, whatever has focus) still moves the
    // camera as long as isLooking_ is (still) true. isForegroundProcess()
    // is JUCE's own mechanism for "is my app actually the active one right
    // now" -- exactly the guard needed here.
    if (!juce::Process::isForegroundProcess()) {
        return;
    }
    if (firstPerson && !viewport_.hasKeyboardFocus(true)) {
        return;
    }

    // W/S fly along the camera's actual look direction (pitch included) --
    // looking up and pressing W climbs, not just walks-while-level. A/D
    // strafing stays derived from the flat (yaw-only) forward, since
    // strafing shouldn't gain a vertical component just because you're
    // looking up or down.
    const auto forward = Forward();
    const auto flatForward = FlatForward();
    const auto right = flatForward ^ juce::Vector3D<float>{ 0.0f, 1.0f, 0.0f };
    const float speed = (firstPerson ? 4.0f : 3.0f) * deltaSeconds * speedMultiplier_.load(std::memory_order_relaxed);

    if (juce::KeyPress::isKeyCurrentlyDown('W')) {
        position_ += (firstPerson ? flatForward : forward) * speed;
    }
    if (juce::KeyPress::isKeyCurrentlyDown('S')) {
        position_ -= (firstPerson ? flatForward : forward) * speed;
    }
    if (juce::KeyPress::isKeyCurrentlyDown('A')) {
        position_ -= right * speed;
    }
    if (juce::KeyPress::isKeyCurrentlyDown('D')) {
        position_ += right * speed;
    }
    if (!firstPerson && juce::KeyPress::isKeyCurrentlyDown('E')) {
        position_.y += speed;
    }
    if (!firstPerson && juce::KeyPress::isKeyCurrentlyDown('Q')) {
        position_.y -= speed;
    }

    if (firstPerson) {
        // The starter room is an axis-aligned 20x20 test space. The camera
        // is the player capsule for this first slice; the bounds become
        // proper collider components when the physics layer lands.
        position_.x = juce::jlimit(-9.35f, 9.35f, position_.x);
        position_.z = juce::jlimit(-9.35f, 9.35f, position_.z);
        position_.y -= 9.8f * deltaSeconds;
        if (position_.y <= 1.6f)
            position_.y = 1.6f;
        if (position_.y < -5.0f)
            position_ = { 0.0f, 1.6f, 5.0f };
    }
}

void FreeCamera::SetGameLook(bool enabled, float degreesPerCount) {
    gameLookRadians_.store(degreesPerCount * 3.14159265f / 180.0f, std::memory_order_relaxed);
    gameLook_.store(enabled, std::memory_order_relaxed);
    if (!enabled && isLooking_.exchange(false, std::memory_order_relaxed)) rawMouse_.endCapture();
}

void FreeCamera::InjectLook(float countsX, float countsY) {
    injectedLookX_.fetch_add(countsX, std::memory_order_relaxed);
    injectedLookY_.fetch_add(countsY, std::memory_order_relaxed);
}

void FreeCamera::SetPossessedFeetPosition(juce::Vector3D<float> feetPosition) {
    std::lock_guard<std::mutex> lock(possessedPositionMutex_);
    possessedFeetPosition_ = feetPosition;
}

void FreeCamera::SetDirectedPose(juce::Vector3D<float> position, juce::Vector3D<float> target, bool orient) {
    std::lock_guard<std::mutex> lock(directedPoseMutex_);
    directedOrient_ = orient;
    directedPosition_ = position;
    directedTarget_ = target;
    hasDirectedPose_.store(true, std::memory_order_release);
}

void FreeCamera::AdjustSpeed(float wheelDeltaY) {
    const float current = speedMultiplier_.load(std::memory_order_relaxed);
    const float updated = juce::jlimit(0.1f, 10.0f, current * (1.0f + wheelDeltaY * 0.2f));
    speedMultiplier_.store(updated, std::memory_order_relaxed);
}

} // namespace ce
