#pragma once

#include <array>
#include <functional>
#include <vector>

#include <JuceHeader.h>

#include "Render/FrameSnapshot.h"
#include "Render/Scene/Camera.h"

namespace ce {

class ShaderComposer;

// Projected decals (scene::Decal). Drawn after the opaque surfaces and before the blended ones, into the post-processing
// target, from a copy of its depth: each decal's box is rasterised (back faces, so the camera may be inside it) and every
// pixel whose surface lies inside the box takes the decal, along the box's -Y. Overlapping decals draw by sortOrder, then
// far to near. Nothing is drawn without the scene depth.
class DecalRenderer final {
public:
    struct DrawContext {
        const Camera& camera;
        juce::Vector3D<float> eyePosition;
        unsigned int sceneDepth = 0;   // a depth texture of the scene so far (PostProcessor::CopyDepth)
        int width = 0, height = 0;
        // Sets the lighting, shadow, fog and output uniforms a lit shader needs, as the mesh pass does.
        std::function<void(juce::OpenGLShaderProgram&)> applyLighting;
    };

    // Returns the decals drawn.
    int Draw(ShaderComposer& composer, const juce::OpenGLContext& context, const std::vector<render::DecalSnapshot>& decals,
             const DrawContext& draw);
    void Release();

private:
    std::array<juce::OpenGLShaderProgram*, 2> programs_{};   // without / with texture
    unsigned int vertexArray_ = 0;
};

} // namespace ce
