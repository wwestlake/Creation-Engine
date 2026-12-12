#include "Render/Scene/FreeCamera.h"

#include <cmath>
#include <utility>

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
    requestsApplied_ = false;
    struct Publish { FreeCamera& camera; ~Publish() { camera.PublishView(); } } publish{ *this };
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
    if (isLooking && (appliedViewMode_ == 0 || gameLook || firstPersonMode_.load(std::memory_order_relaxed))) {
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
    if (!firstPerson) {
        ApplyViewRequests(deltaSeconds);
        if (appliedViewMode_ != 0) {
            UpdateOrthographic(deltaSeconds, isLooking);
            return;
        }
    }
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

namespace {
juce::Vector3D<float> ViewForward(EditorViewMode mode) {
    switch (mode) {
        case EditorViewMode::top: return { 0.0f, -1.0f, 0.0f };
        case EditorViewMode::front: return { 0.0f, 0.0f, -1.0f };
        case EditorViewMode::right: return { -1.0f, 0.0f, 0.0f };
        default: return { 0.0f, 0.0f, -1.0f };
    }
}
juce::Vector3D<float> ViewUp(EditorViewMode mode) {
    return mode == EditorViewMode::top ? juce::Vector3D<float>{ 0.0f, 0.0f, -1.0f } : juce::Vector3D<float>{ 0.0f, 1.0f, 0.0f };
}
float Ease(float t) { t = juce::jlimit(0.0f, 1.0f, t); return t * t * (3.0f - 2.0f * t); }
constexpr float kFieldOfView = 3.14159265f / 4.0f;
}

void FreeCamera::SetViewMode(EditorViewMode mode) {
    viewMode_.store(static_cast<int>(mode), std::memory_order_relaxed);
    NoteRequest();
}

void FreeCamera::FocusOn(juce::Vector3D<float> centre, float radius) {
    {
        std::lock_guard<std::mutex> lock(requestMutex_);
        focusRequest_ = std::make_pair(centre, juce::jmax(0.05f, radius));
    }
    NoteRequest();
}

void FreeCamera::SetView(juce::Vector3D<float> position, std::optional<juce::Vector3D<float>> target, std::optional<float> halfHeight) {
    {
        std::lock_guard<std::mutex> lock(requestMutex_);
        placeRequest_ = PlaceRequest{ position, target, halfHeight };
    }
    NoteRequest();
}

void FreeCamera::ApplyViewRequests(float deltaSeconds) {
    const auto requested = requestSeq_.load(std::memory_order_acquire);
    requestsApplied_ = true;
    if (requestPending_.exchange(false, std::memory_order_acquire)) {
        const int mode = viewMode_.load(std::memory_order_relaxed);
        if (mode != appliedViewMode_) {
            if (appliedViewMode_ == 0) {
                // Leaving the fly camera: remember it, and look at what it was looking at.
                savedPerspectivePosition_ = position_;
                savedYaw_ = yaw_;
                savedPitch_ = pitch_;
                hasSavedPerspective_ = true;
                orthoCentre_ = position_ + Forward() * pivotDistance_;
                orthoHalfHeight_ = juce::jmax(1.0f, pivotDistance_ * std::tan(kFieldOfView * 0.5f));
            } else if (mode == 0 && hasSavedPerspective_) {
                position_ = savedPerspectivePosition_;
                yaw_ = savedYaw_;
                pitch_ = savedPitch_;
            }
            appliedViewMode_ = mode;
            focusing_.store(false, std::memory_order_relaxed);
        }
        std::optional<std::pair<juce::Vector3D<float>, float>> focus;
        std::optional<PlaceRequest> place;
        {
            std::lock_guard<std::mutex> lock(requestMutex_);
            focus = std::exchange(focusRequest_, std::nullopt);
            place = std::exchange(placeRequest_, std::nullopt);
            if (appliedViewMode_ != 0) orthoHalfHeight_ = juce::jlimit(0.05f, 20000.0f, orthoHalfHeight_ * zoomRequest_);
            zoomRequest_ = 1.0f;
        }
        if (place) {
            focusing_.store(false, std::memory_order_relaxed);
            if (appliedViewMode_ == 0) {
                position_ = place->position;
                if (place->target) {
                    const auto direction = (*place->target - place->position);
                    if (direction.length() > 1.0e-4f) {
                        const auto d = direction.normalised();
                        yaw_ = std::atan2(d.x, -d.z);
                        pitch_ = juce::jlimit(-1.5f, 1.5f, std::asin(juce::jlimit(-1.0f, 1.0f, d.y)));
                        pivotDistance_ = direction.length();
                    }
                }
            } else {
                orthoCentre_ = place->position;
                if (place->halfHeight) orthoHalfHeight_ = juce::jlimit(0.05f, 20000.0f, *place->halfHeight);
            }
        }
        if (focus) {
            const auto [centre, radius] = *focus;
            focusElapsed_ = 0.0f;
            if (appliedViewMode_ == 0) {
                // Far enough that the sphere fits the vertical field of view, looking the same way as now.
                const float distance = juce::jmax(0.5f, radius / std::sin(kFieldOfView * 0.5f) * 1.1f);
                focusFrom_ = position_;
                focusTo_ = centre - Forward() * distance;
                pivotDistance_ = distance;
            } else {
                focusFrom_ = orthoCentre_;
                focusTo_ = centre;
                focusFromHalfHeight_ = orthoHalfHeight_;
                focusToHalfHeight_ = juce::jmax(0.25f, radius * 1.2f);
            }
            focusing_.store(true, std::memory_order_relaxed);
        }
    }
    if (focusing_.load(std::memory_order_relaxed)) {
        focusElapsed_ += deltaSeconds;
        const float t = Ease(focusElapsed_ / focusSeconds_);
        if (appliedViewMode_ == 0) {
            position_ = focusFrom_ + (focusTo_ - focusFrom_) * t;
        } else {
            orthoCentre_ = focusFrom_ + (focusTo_ - focusFrom_) * t;
            orthoHalfHeight_ = focusFromHalfHeight_ + (focusToHalfHeight_ - focusFromHalfHeight_) * t;
        }
        if (focusElapsed_ >= focusSeconds_) focusing_.store(false, std::memory_order_relaxed);
    }
    handledSeq_ = requested;
}

void FreeCamera::UpdateOrthographic(float deltaSeconds, bool panning) {
    const auto mode = static_cast<EditorViewMode>(appliedViewMode_);
    const auto forward = ViewForward(mode);
    const auto up = ViewUp(mode);
    const auto right = (forward ^ up).normalised();
    const float height = static_cast<float>(juce::jmax(1, viewport_.getHeight()));
    if (panning) {
        // Right-drag moves the view with the mouse: one pixel is (2 * halfHeight / height) metres.
        const auto delta = rawMouse_.consumeDeltas();
        const float metresPerPixel = 2.0f * orthoHalfHeight_ / height;
        orthoCentre_ -= right * (delta.x * metresPerPixel);
        orthoCentre_ += up * (delta.y * metresPerPixel);
    }
    if (!juce::Process::isForegroundProcess() || !(panning || viewport_.hasKeyboardFocus(true))) return;
    const float pan = orthoHalfHeight_ * 1.2f * deltaSeconds * speedMultiplier_.load(std::memory_order_relaxed);
    if (juce::KeyPress::isKeyCurrentlyDown('W')) orthoCentre_ += up * pan;
    if (juce::KeyPress::isKeyCurrentlyDown('S')) orthoCentre_ -= up * pan;
    if (juce::KeyPress::isKeyCurrentlyDown('A')) orthoCentre_ -= right * pan;
    if (juce::KeyPress::isKeyCurrentlyDown('D')) orthoCentre_ += right * pan;
    if (juce::KeyPress::isKeyCurrentlyDown('E')) orthoHalfHeight_ = juce::jmax(0.05f, orthoHalfHeight_ * (1.0f - 1.5f * deltaSeconds));
    if (juce::KeyPress::isKeyCurrentlyDown('Q')) orthoHalfHeight_ = juce::jmin(20000.0f, orthoHalfHeight_ * (1.0f + 1.5f * deltaSeconds));
}

EditorView FreeCamera::CurrentView() const {
    EditorView view;
    const bool directed = hasDirectedPose_.load(std::memory_order_acquire) || possessedMode_.load(std::memory_order_relaxed) ||
                          firstPersonMode_.load(std::memory_order_relaxed);
    if (appliedViewMode_ != 0 && !directed) {
        view.mode = static_cast<EditorViewMode>(appliedViewMode_);
        view.position = orthoCentre_;
        view.forward = ViewForward(view.mode);
        view.up = ViewUp(view.mode);
        view.halfHeight = orthoHalfHeight_;
        return view;
    }
    view.position = position_;
    view.forward = Forward();
    view.halfHeight = pivotDistance_ * std::tan(kFieldOfView * 0.5f);
    return view;
}

void FreeCamera::PublishView() {
    const auto view = CurrentView();
    {
        std::lock_guard<std::mutex> lock(viewMutex_);
        lastView_ = view;
    }
    // A camera that is possessed, directed or first-person leaves view requests for later: nothing is in motion now.
    if (!requestsApplied_) handledSeq_ = requestSeq_.load(std::memory_order_acquire);
    publishedSeq_.store(handledSeq_, std::memory_order_release);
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
    if (ViewMode() != EditorViewMode::perspective) {
        // A parallel view zooms with the wheel (the request is applied on the render thread with the view's own size).
        std::lock_guard<std::mutex> lock(requestMutex_);
        zoomRequest_ *= (1.0f - juce::jlimit(-0.9f, 0.9f, wheelDeltaY * 0.6f));
        NoteRequest();
        return;
    }
    const float current = speedMultiplier_.load(std::memory_order_relaxed);
    const float updated = juce::jlimit(0.1f, 10.0f, current * (1.0f + wheelDeltaY * 0.2f));
    speedMultiplier_.store(updated, std::memory_order_relaxed);
}

} // namespace ce
