#include "Render/PostProcessor.h"
#include "Diagnostics/RenderDiagnostics.h"

#include <algorithm>
#include <chrono>
#include <cmath>

#include "Render/Shaders/ShaderComposer.h"

using namespace juce::gl;

namespace ce {

namespace {
enum ProgramIndex { kBloomDown = 0, kBloomUp, kAo, kAoBlur, kComposite, kFxaa };

unsigned int MakeTexture(GLint internalFormat, GLenum format, GLenum type, int width, int height, GLint filter)
{
    unsigned int texture = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, internalFormat, width, height, 0, format, type, nullptr);
    {
        const int bytesPerPixel = internalFormat == GL_RGBA16F ? 8 : internalFormat == GL_R8 ? 1 : 4;
        ce::diagnostics::RenderDiagnostics::Instance().Alloc("render-target", static_cast<std::int64_t>(width) * height * bytesPerPixel,
                                                             juce::String(width) + "x" + juce::String(height) + " format " + juce::String(internalFormat));
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
    return texture;
}

void BindTexture(int unit, unsigned int texture)
{
    glActiveTexture(static_cast<GLenum>(GL_TEXTURE0 + unit));
    glBindTexture(GL_TEXTURE_2D, texture);
}
} // namespace

std::array<float, 3> PostProcessor::DisplayToScene(std::array<float, 3> display)
{
    for (auto& c : display) {
        const float linear = std::pow(std::clamp(c, 0.0f, 0.98f), 2.2f);
        c = linear / (1.0f - linear);
    }
    return display;
}

void PostProcessor::FreeTarget(Target& target)
{
    if (target.framebuffer != 0) glDeleteFramebuffers(1, &target.framebuffer);
    for (auto* texture : { &target.colour, &target.depth, &target.depthCopy, &target.ao, &target.aoBlurred, &target.ldr })
        if (*texture != 0) glDeleteTextures(1, texture);
    for (auto& texture : target.bloom)
        if (texture != 0) glDeleteTextures(1, &texture);
    target = Target{};
}

bool PostProcessor::Ensure(Target& target, int width, int height)
{
    if (target.framebuffer != 0 && target.width == width && target.height == height) return true;
    FreeTarget(target);
    target.width = width;
    target.height = height;
    target.colour = MakeTexture(GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT, width, height, GL_LINEAR);
    target.depth = MakeTexture(GL_DEPTH_COMPONENT24, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, width, height, GL_NEAREST);
    target.ao = MakeTexture(GL_R8, GL_RED, GL_UNSIGNED_BYTE, width, height, GL_LINEAR);
    target.aoBlurred = MakeTexture(GL_R8, GL_RED, GL_UNSIGNED_BYTE, width, height, GL_LINEAR);
    target.ldr = MakeTexture(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, width, height, GL_LINEAR);
    int w = width, h = height;
    for (int level = 0; level < kMaxBloomLevels; ++level) {
        w = std::max(1, w / 2);
        h = std::max(1, h / 2);
        if (std::min(w, h) < 8) break;
        target.bloom[static_cast<std::size_t>(level)] = MakeTexture(GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT, w, h, GL_LINEAR);
        target.bloomSize[static_cast<std::size_t>(level)] = { w, h };
        target.bloomLevels = level + 1;
    }
    glGenFramebuffers(1, &target.framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target.colour, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, target.depth, 0);
    const bool complete = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    if (!complete) {
        FreeTarget(target);
        return false;
    }
    return true;
}

juce::OpenGLShaderProgram* PostProcessor::Program(int index, const char* fragment)
{
    auto& slot = programs_[static_cast<std::size_t>(index)];
    if (slot == nullptr && composer_ != nullptr && context_ != nullptr)
        slot = composer_->GetProgram(*context_, "programs/post.vert", fragment);
    return slot;
}

bool PostProcessor::Begin(ShaderComposer& composer, const juce::OpenGLContext& context, const Settings& settings, int slot,
                          int width, int height, std::array<float, 3> clear)
{
    activeSlot_ = -1;
    composer_ = &composer;
    context_ = &context;
    if (!settings.enabled || slot < 0 || slot >= kSlots || width < 16 || height < 16) return false;
    GLint previous = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previous);
    auto& target = targets_[static_cast<std::size_t>(slot)];
    if (!Ensure(target, width, height)) {
        glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(previous));
        return false;
    }
    // Every program the stack needs must compile, or the view is drawn without it.
    if (Program(kComposite, "programs/post_composite.frag") == nullptr) {
        glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(previous));
        return false;
    }
    settings_ = settings;
    activeSlot_ = slot;
    glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
    glViewport(0, 0, width, height);
    glClearColor(clear[0], clear[1], clear[2], 1.0f);
    glDepthMask(GL_TRUE);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    return true;
}

PostProcessor::Settings PostProcessor::Neutral()
{
    Settings s;
    s.enabled = true;
    s.bloomIntensity = 0.0f;
    s.vignette = 0.0f;
    s.fxaa = false;
    s.ambientOcclusion = false;
    return s;
}

unsigned int PostProcessor::CopyDepth()
{
    if (activeSlot_ < 0) return 0;
    auto& target = targets_[static_cast<std::size_t>(activeSlot_)];
    if (target.depthCopy == 0)
        target.depthCopy = MakeTexture(GL_DEPTH_COMPONENT24, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, target.width, target.height, GL_NEAREST);
    if (copyFramebuffer_ == 0) {
        glGenFramebuffers(1, &copyFramebuffer_);
        glBindFramebuffer(GL_FRAMEBUFFER, copyFramebuffer_);
        glDrawBuffer(GL_NONE);
        glReadBuffer(GL_NONE);
    }
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, copyFramebuffer_);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, target.depthCopy, 0);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, target.framebuffer);
    glBlitFramebuffer(0, 0, target.width, target.height, 0, 0, target.width, target.height, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
    return target.depthCopy;
}

void PostProcessor::DrawToTexture(unsigned int texture, int width, int height)
{
    glBindFramebuffer(GL_FRAMEBUFFER, passFramebuffer_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
    glViewport(0, 0, width, height);
}

void PostProcessor::End(unsigned int destination, const Camera& camera)
{
    if (activeSlot_ < 0) return;
    const auto start = std::chrono::steady_clock::now();
    auto& target = targets_[static_cast<std::size_t>(activeSlot_)];
    activeSlot_ = -1;
    const auto& s = settings_;
    if (passFramebuffer_ == 0) glGenFramebuffers(1, &passFramebuffer_);
    if (emptyVertexArray_ == 0) glGenVertexArrays(1, &emptyVertexArray_);
    glBindVertexArray(emptyVertexArray_);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glDepthMask(GL_FALSE);
    const auto draw = [] { glDrawArrays(GL_TRIANGLES, 0, 3); };
    const float texelX = 1.0f / static_cast<float>(target.width), texelY = 1.0f / static_cast<float>(target.height);

    // Ambient occlusion: from depth alone, for perspective views (an orthographic editor view skips it).
    const auto& p = camera.ProjectionMatrix().mat;
    const bool perspective = p[15] == 0.0f && p[11] != 0.0f;
    bool ao = false;
    if (s.ambientOcclusion && s.aoIntensity > 0.0f && perspective) {
        auto* aoProgram = Program(kAo, "programs/post_ao.frag");
        auto* blurProgram = Program(kAoBlur, "programs/post_ao_blur.frag");
        if (aoProgram != nullptr && blurProgram != nullptr) {
            DrawToTexture(target.ao, target.width, target.height);
            aoProgram->use();
            BindTexture(0, target.depth);
            aoProgram->setUniform("uDepth", 0);
            aoProgram->setUniform("uProjection", p[0], p[5], p[8], p[9]);
            aoProgram->setUniform("uDepthParams", p[10], p[14]);
            aoProgram->setUniform("uRadius", std::max(0.05f, s.aoRadius));
            aoProgram->setUniform("uTexel", texelX, texelY);
            draw();
            DrawToTexture(target.aoBlurred, target.width, target.height);
            blurProgram->use();
            BindTexture(0, target.ao);
            blurProgram->setUniform("uSource", 0);
            BindTexture(1, target.depth);
            blurProgram->setUniform("uDepth", 1);
            blurProgram->setUniform("uDepthParams", p[10], p[14]);
            blurProgram->setUniform("uTexel", texelX, texelY);
            draw();
            ao = true;
        }
    }

    // Bloom: a soft-thresholded, progressively halved copy of the bright parts, summed back up with a tent filter.
    int bloomLevels = 0;
    if (s.bloomIntensity > 0.0f && target.bloomLevels > 0) {
        auto* down = Program(kBloomDown, "programs/post_bloom_down.frag");
        auto* up = Program(kBloomUp, "programs/post_bloom_up.frag");
        if (down != nullptr && up != nullptr) {
            bloomLevels = target.bloomLevels;
            down->use();
            down->setUniform("uSource", 0);
            const float threshold = std::max(0.0f, s.bloomThreshold), knee = threshold * 0.5f + 1e-4f;
            down->setUniform("uThreshold", threshold, threshold - knee, 2.0f * knee, 0.25f / knee);
            unsigned int source = target.colour;
            int sourceW = target.width, sourceH = target.height;
            for (int level = 0; level < bloomLevels; ++level) {
                const auto size = target.bloomSize[static_cast<std::size_t>(level)];
                DrawToTexture(target.bloom[static_cast<std::size_t>(level)], size[0], size[1]);
                BindTexture(0, source);
                down->setUniform("uTexel", 1.0f / static_cast<float>(sourceW), 1.0f / static_cast<float>(sourceH));
                down->setUniform("uPrefilter", level == 0 ? 1 : 0);
                draw();
                source = target.bloom[static_cast<std::size_t>(level)];
                sourceW = size[0];
                sourceH = size[1];
            }
            up->use();
            up->setUniform("uSource", 0);
            glEnable(GL_BLEND);
            glBlendFunc(GL_ONE, GL_ONE);
            for (int level = bloomLevels - 2; level >= 0; --level) {
                const auto size = target.bloomSize[static_cast<std::size_t>(level)];
                const auto from = target.bloomSize[static_cast<std::size_t>(level + 1)];
                DrawToTexture(target.bloom[static_cast<std::size_t>(level)], size[0], size[1]);
                BindTexture(0, target.bloom[static_cast<std::size_t>(level + 1)]);
                up->setUniform("uTexel", 1.0f / static_cast<float>(from[0]), 1.0f / static_cast<float>(from[1]));
                draw();
            }
            glDisable(GL_BLEND);
        }
    }

    // Composite: grade and tone map, then FXAA when asked; the last pass writes the destination's colour and depth.
    auto* composite = Program(kComposite, "programs/post_composite.frag");
    auto* fxaa = s.fxaa ? Program(kFxaa, "programs/post_fxaa.frag") : nullptr;
    const auto finalPass = [&] {
        glBindFramebuffer(GL_FRAMEBUFFER, destination);
        glViewport(0, 0, target.width, target.height);
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_ALWAYS);
        glDepthMask(GL_TRUE);
    };
    if (fxaa != nullptr) DrawToTexture(target.ldr, target.width, target.height);
    else finalPass();
    composite->use();
    BindTexture(0, target.colour);
    composite->setUniform("uScene", 0);
    BindTexture(1, bloomLevels > 0 ? target.bloom[0] : target.colour);
    composite->setUniform("uBloom", 1);
    BindTexture(2, target.aoBlurred);
    composite->setUniform("uAo", 2);
    BindTexture(3, target.depth);
    composite->setUniform("uDepth", 3);
    composite->setUniform("uAoIntensity", ao ? std::clamp(s.aoIntensity, 0.0f, 1.0f) : 0.0f);
    composite->setUniform("uBloomIntensity", bloomLevels > 0 ? s.bloomIntensity : 0.0f);
    composite->setUniform("uExposure", std::exp2(std::clamp(s.exposure, -16.0f, 16.0f)));
    composite->setUniform("uTint", std::max(0.0f, s.tint[0]), std::max(0.0f, s.tint[1]), std::max(0.0f, s.tint[2]));
    composite->setUniform("uTonemapper", static_cast<int>(s.tonemapper));
    composite->setUniform("uContrast", std::clamp(s.contrast, 0.0f, 4.0f));
    composite->setUniform("uSaturation", std::clamp(s.saturation, 0.0f, 4.0f));
    composite->setUniform("uVignette", std::clamp(s.vignette, 0.0f, 1.0f));
    composite->setUniform("uWriteDepth", fxaa != nullptr ? 0 : 1);
    draw();
    if (fxaa != nullptr) {
        finalPass();
        fxaa->use();
        BindTexture(0, target.ldr);
        fxaa->setUniform("uSource", 0);
        BindTexture(1, target.depth);
        fxaa->setUniform("uDepth", 1);
        fxaa->setUniform("uTexel", texelX, texelY);
        draw();
    }

    for (int unit = 3; unit >= 0; --unit) BindTexture(unit, 0);
    glBindVertexArray(0);
    glDepthFunc(GL_LESS);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glBindFramebuffer(GL_FRAMEBUFFER, destination);
    glViewport(0, 0, target.width, target.height);
    lastAmbientOcclusion_ = ao;
    lastBloomLevels_ = bloomLevels;
    lastMilliseconds_ = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count();
}

void PostProcessor::Release()
{
    for (auto& target : targets_) FreeTarget(target);
    if (passFramebuffer_ != 0) glDeleteFramebuffers(1, &passFramebuffer_);
    if (copyFramebuffer_ != 0) glDeleteFramebuffers(1, &copyFramebuffer_);
    copyFramebuffer_ = 0;
    if (emptyVertexArray_ != 0) glDeleteVertexArrays(1, &emptyVertexArray_);
    passFramebuffer_ = emptyVertexArray_ = 0;
    programs_ = {};   // owned by the shader composer
    activeSlot_ = -1;
}

} // namespace ce
