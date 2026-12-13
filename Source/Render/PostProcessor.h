#pragma once

#include <array>

#include <JuceHeader.h>

#include "Render/Scene/Camera.h"

namespace ce {

class ShaderComposer;

// The post-processing stack. With it on, a view is drawn into a floating-point (HDR) target in linear, scene-referred
// colour, and End() turns that into the picture: ambient occlusion from the depth buffer, bloom, exposure, white balance
// tint, tone mapping, contrast and saturation, vignette, and FXAA anti-aliasing, in that order. End() also writes the
// scene's depth into the destination, so overlays drawn after it (editor helpers, game UI, VR wands) still sit in the
// scene.
//
// Lit shaders know which kind of output they owe from uHdrOutput (library/environment.glsl, FinishLitColour): 1 while a
// post-processed view is being drawn. Without post-processing they tone map and gamma-encode themselves as before.
//
// Targets are kept per slot (0: the main view or the left eye; 1: the right eye) and resized when the view is.
class PostProcessor final {
public:
    enum class Tonemapper { reinhard = 0, aces = 1 };

    struct Settings {
        bool enabled = true;
        float exposure = 0.0f;                 // stops (EV): the picture is scaled by 2^exposure
        Tonemapper tonemapper = Tonemapper::reinhard;
        float bloomIntensity = 0.05f;          // 0 turns bloom off
        float bloomThreshold = 1.0f;           // scene brightness where bloom starts (soft knee below it)
        float contrast = 1.0f;
        float saturation = 1.0f;
        std::array<float, 3> tint{ 1.0f, 1.0f, 1.0f };   // white balance / colour filter, in linear colour
        float vignette = 0.15f;                // 0..1 darkening towards the corners
        bool fxaa = true;
        bool ambientOcclusion = true;
        float aoRadius = 0.5f;                 // metres
        float aoIntensity = 0.7f;              // 0..1
    };

    static constexpr int kSlots = 2;
    static constexpr int kMaxBloomLevels = 6;

    // Binds the slot's HDR target (width x height), sets the viewport and clears it to `clear` (linear colour) and
    // far depth. False when post-processing is off or the target could not be made: then nothing is bound and the
    // caller draws straight to its own framebuffer, as without the stack.
    bool Begin(ShaderComposer& composer, const juce::OpenGLContext& context, const Settings& settings, int slot, int width,
               int height, std::array<float, 3> clear);

    // Finishes the slot begun last into `target` (viewport 0,0 at the same size), and leaves `target` bound with depth
    // testing and back-face culling on and blending off.
    void End(unsigned int target, const Camera& camera);

    // A copy of the active slot's depth so far, as a texture a pass can read while drawing into the same target (decals);
    // the target stays bound. 0 when no slot is active.
    unsigned int CopyDepth();

    // Settings that make the stack's output the same picture as drawing without it (Reinhard, no bloom, AO, grading,
    // vignette or FXAA): used when a pass needs the target (decals) while post-processing is off.
    static Settings Neutral();

    // Display colour (gamma-encoded, 0..1, as without post-processing) to the linear scene colour that the Reinhard
    // tone map turns back into it: lets colours authored for the display (sky horizon, fog, grid) look the same.
    static std::array<float, 3> DisplayToScene(std::array<float, 3> display);

    float LastMilliseconds() const { return lastMilliseconds_; }
    bool LastAmbientOcclusion() const { return lastAmbientOcclusion_; }
    int LastBloomLevels() const { return lastBloomLevels_; }

    void Release();

private:
    struct Target {
        int width = 0, height = 0;
        unsigned int framebuffer = 0, colour = 0, depth = 0, depthCopy = 0;
        unsigned int ao = 0, aoBlurred = 0, ldr = 0;
        std::array<unsigned int, kMaxBloomLevels> bloom{};
        std::array<std::array<int, 2>, kMaxBloomLevels> bloomSize{};
        int bloomLevels = 0;
    };

    bool Ensure(Target& target, int width, int height);
    void FreeTarget(Target& target);
    juce::OpenGLShaderProgram* Program(int index, const char* fragment);
    void DrawToTexture(unsigned int texture, int width, int height);

    std::array<Target, kSlots> targets_{};
    unsigned int passFramebuffer_ = 0, emptyVertexArray_ = 0, copyFramebuffer_ = 0;
    std::array<juce::OpenGLShaderProgram*, 6> programs_{};
    ShaderComposer* composer_ = nullptr;
    const juce::OpenGLContext* context_ = nullptr;
    Settings settings_{};
    int activeSlot_ = -1;
    float lastMilliseconds_ = 0.0f;
    bool lastAmbientOcclusion_ = false;
    int lastBloomLevels_ = 0;
};

} // namespace ce
