#pragma once

#include "engine/vr.h"

#include <array>
#include <cstdint>
#include <vector>
#include <string>

namespace ce::vr {

// PC OpenXR runtime discovery. Graphics-session creation is separate because
// it must be bound to the editor's active OpenGL surface.
class OpenXRProvider final : public engine::vr::Provider {
public:
    OpenXRProvider() = default;
    ~OpenXRProvider() override;

    bool initialize() override;
    // Must be called from the thread with the editor's current OpenGL
    // context. The raw context is the HGLRC returned by JUCE.
    bool initializeOpenGL(void* rawOpenGLContext, bool seated = false);
    bool vibrate(int hand, float amplitude, float seconds);
    const std::string& runtimeName() const noexcept { return runtimeName_; }
    const std::string& diagnostic() const noexcept { return diagnostic_; }
    const std::string& referenceSpace() const noexcept { return referenceSpace_; }
    void shutdown() override;
    engine::vr::SessionState sessionState() const noexcept override { return state_; }
    engine::vr::RenderTargetSize recommendedRenderSize() const noexcept override { return renderSize_; }
    bool beginFrame(engine::vr::FrameState& frame) override;
    bool submitFrame(const engine::vr::FrameState& frame) override;

private:
    engine::vr::SessionState state_ = engine::vr::SessionState::unavailable;
    void* instance_ = nullptr;
    void* system_ = nullptr;
    void* session_ = nullptr;
    void* space_ = nullptr;
    void* viewSpace_ = nullptr;
    engine::vr::RenderTargetSize renderSize_{ 1440, 1600 };
    std::array<std::uint64_t, 2> swapchains_{};
    std::array<std::vector<std::uint32_t>, 2> swapchainImages_{};
    std::array<std::uint32_t, 2> acquiredImages_{};
    std::array<std::uint32_t, 2> framebuffers_{}, depth_{};
    std::array<engine::vr::RenderTargetSize,2> eyeSize_{};
    std::array<void*,2> gripSpaces_{};
    std::string runtimeName_, diagnostic_, referenceSpace_;
    bool stage_{};
    std::int64_t spaceChangeTime_{};
    std::uint64_t spaceGeneration_{};
    std::array<float, 8> fov_{};
    std::array<bool, 2> imageAcquired_{};
    void* actionSet_ = nullptr;
    std::array<void*, 10> actions_{};
    std::array<void*, 2> aimSpaces_{};
    std::int64_t displayTime_ = 0;
    bool frameBegun_ = false;

    bool pollEvents();
    bool endFrameWithoutLayers();
    bool initializeInput();
    void sampleInput(engine::vr::FrameState& frame);
};

} // namespace ce::vr
