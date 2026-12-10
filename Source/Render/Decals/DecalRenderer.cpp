#include "Render/Decals/DecalRenderer.h"

#include <algorithm>
#include <cmath>

#include "Render/GL/Texture2D.h"
#include "Render/Shaders/ShaderComposer.h"

using namespace juce::gl;

namespace ce {

namespace {
// Inverse of an affine column-major matrix. Identity when singular.
juce::Matrix3D<float> AffineInverse(const juce::Matrix3D<float>& m)
{
    const float a = m.mat[0], b = m.mat[4], c = m.mat[8];
    const float d = m.mat[1], e = m.mat[5], f = m.mat[9];
    const float g = m.mat[2], h = m.mat[6], i = m.mat[10];
    const float A = e * i - f * h, B = -(d * i - f * g), C = d * h - e * g;
    const float det = a * A + b * B + c * C;
    juce::Matrix3D<float> r;
    if (std::abs(det) < 1e-12f) return r;
    const float s = 1.0f / det;
    const float inv[9] = { A * s, -(b * i - c * h) * s, (b * f - c * e) * s,
                           B * s, (a * i - c * g) * s, -(a * f - c * d) * s,
                           C * s, -(a * h - b * g) * s, (a * e - b * d) * s };
    for (int row = 0; row < 3; ++row)
        for (int col = 0; col < 3; ++col) r.mat[col * 4 + row] = inv[row * 3 + col];
    for (int row = 0; row < 3; ++row)
        r.mat[12 + row] = -(inv[row * 3 + 0] * m.mat[12] + inv[row * 3 + 1] * m.mat[13] + inv[row * 3 + 2] * m.mat[14]);
    r.mat[3] = r.mat[7] = r.mat[11] = 0.0f;
    r.mat[15] = 1.0f;
    return r;
}

// a * b for column-major matrices (b applied first).
juce::Matrix3D<float> Multiply(const juce::Matrix3D<float>& a, const juce::Matrix3D<float>& b)
{
    juce::Matrix3D<float> r;
    for (int col = 0; col < 4; ++col)
        for (int row = 0; row < 4; ++row) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) sum += a.mat[k * 4 + row] * b.mat[col * 4 + k];
            r.mat[col * 4 + row] = sum;
        }
    return r;
}

// General 4x4 inverse (column-major), for the view-projection. Identity when singular.
juce::Matrix3D<float> Inverse4(const juce::Matrix3D<float>& matrix)
{
    const float* m = matrix.mat;
    float inv[16];
    inv[0] = m[5]*m[10]*m[15] - m[5]*m[11]*m[14] - m[9]*m[6]*m[15] + m[9]*m[7]*m[14] + m[13]*m[6]*m[11] - m[13]*m[7]*m[10];
    inv[4] = -m[4]*m[10]*m[15] + m[4]*m[11]*m[14] + m[8]*m[6]*m[15] - m[8]*m[7]*m[14] - m[12]*m[6]*m[11] + m[12]*m[7]*m[10];
    inv[8] = m[4]*m[9]*m[15] - m[4]*m[11]*m[13] - m[8]*m[5]*m[15] + m[8]*m[7]*m[13] + m[12]*m[5]*m[11] - m[12]*m[7]*m[9];
    inv[12] = -m[4]*m[9]*m[14] + m[4]*m[10]*m[13] + m[8]*m[5]*m[14] - m[8]*m[6]*m[13] - m[12]*m[5]*m[10] + m[12]*m[6]*m[9];
    inv[1] = -m[1]*m[10]*m[15] + m[1]*m[11]*m[14] + m[9]*m[2]*m[15] - m[9]*m[3]*m[14] - m[13]*m[2]*m[11] + m[13]*m[3]*m[10];
    inv[5] = m[0]*m[10]*m[15] - m[0]*m[11]*m[14] - m[8]*m[2]*m[15] + m[8]*m[3]*m[14] + m[12]*m[2]*m[11] - m[12]*m[3]*m[10];
    inv[9] = -m[0]*m[9]*m[15] + m[0]*m[11]*m[13] + m[8]*m[1]*m[15] - m[8]*m[3]*m[13] - m[12]*m[1]*m[11] + m[12]*m[3]*m[9];
    inv[13] = m[0]*m[9]*m[14] - m[0]*m[10]*m[13] - m[8]*m[1]*m[14] + m[8]*m[2]*m[13] + m[12]*m[1]*m[10] - m[12]*m[2]*m[9];
    inv[2] = m[1]*m[6]*m[15] - m[1]*m[7]*m[14] - m[5]*m[2]*m[15] + m[5]*m[3]*m[14] + m[13]*m[2]*m[7] - m[13]*m[3]*m[6];
    inv[6] = -m[0]*m[6]*m[15] + m[0]*m[7]*m[14] + m[4]*m[2]*m[15] - m[4]*m[3]*m[14] - m[12]*m[2]*m[7] + m[12]*m[3]*m[6];
    inv[10] = m[0]*m[5]*m[15] - m[0]*m[7]*m[13] - m[4]*m[1]*m[15] + m[4]*m[3]*m[13] + m[12]*m[1]*m[7] - m[12]*m[3]*m[5];
    inv[14] = -m[0]*m[5]*m[14] + m[0]*m[6]*m[13] + m[4]*m[1]*m[14] - m[4]*m[2]*m[13] - m[12]*m[1]*m[6] + m[12]*m[2]*m[5];
    inv[3] = -m[1]*m[6]*m[11] + m[1]*m[7]*m[10] + m[5]*m[2]*m[11] - m[5]*m[3]*m[10] - m[9]*m[2]*m[7] + m[9]*m[3]*m[6];
    inv[7] = m[0]*m[6]*m[11] - m[0]*m[7]*m[10] - m[4]*m[2]*m[11] + m[4]*m[3]*m[10] + m[8]*m[2]*m[7] - m[8]*m[3]*m[6];
    inv[11] = -m[0]*m[5]*m[11] + m[0]*m[7]*m[9] + m[4]*m[1]*m[11] - m[4]*m[3]*m[9] - m[8]*m[1]*m[7] + m[8]*m[3]*m[5];
    inv[15] = m[0]*m[5]*m[10] - m[0]*m[6]*m[9] - m[4]*m[1]*m[10] + m[4]*m[2]*m[9] + m[8]*m[1]*m[6] - m[8]*m[2]*m[5];
    const float det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    juce::Matrix3D<float> r;
    if (std::abs(det) < 1e-20f) return r;
    for (int k = 0; k < 16; ++k) r.mat[k] = inv[k] / det;
    return r;
}
} // namespace

int DecalRenderer::Draw(ShaderComposer& composer, const juce::OpenGLContext& context, const std::vector<render::DecalSnapshot>& decals,
                        const DrawContext& draw)
{
    if (decals.empty() || draw.sceneDepth == 0 || draw.width <= 0 || draw.height <= 0) return 0;
    if (vertexArray_ == 0) glGenVertexArrays(1, &vertexArray_);

    std::vector<std::pair<std::pair<int, float>, std::size_t>> order;
    order.reserve(decals.size());
    for (std::size_t i = 0; i < decals.size(); ++i) {
        const auto* m = decals[i].worldTransform.mat;
        const float dx = m[12] - draw.eyePosition.x, dy = m[13] - draw.eyePosition.y, dz = m[14] - draw.eyePosition.z;
        order.push_back({ { decals[i].settings.sortOrder, -(dx * dx + dy * dy + dz * dz) }, i });
    }
    std::sort(order.begin(), order.end());

    const auto viewProjection = Multiply(draw.camera.ProjectionMatrix(), draw.camera.ViewMatrix());
    const auto inverseViewProjection = Inverse4(viewProjection);

    glEnable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_FRONT);
    glBindVertexArray(vertexArray_);
    glActiveTexture(GL_TEXTURE0 + 13);
    glBindTexture(GL_TEXTURE_2D, draw.sceneDepth);
    int drawn = 0;
    for (const auto& [key, index] : order) {
        const auto& decal = decals[index];
        const auto& s = decal.settings;
        const bool textured = decal.texture != nullptr;
        auto& program = programs_[textured ? 1 : 0];
        if (program == nullptr) {
            std::vector<juce::String> defines;
            if (textured) defines.push_back("USE_TEXTURE");
            program = composer.GetProgram(context, "programs/decal.vert", "programs/decal.frag", defines);
            if (program == nullptr) continue;
        }
        program->use();
        if (draw.applyLighting) draw.applyLighting(*program);
        program->setUniformMat4("uModel", decal.worldTransform.mat, 1, GL_FALSE);
        program->setUniformMat4("uView", draw.camera.ViewMatrix().mat, 1, GL_FALSE);
        program->setUniformMat4("uProjection", draw.camera.ProjectionMatrix().mat, 1, GL_FALSE);
        program->setUniformMat4("uInverseViewProjection", inverseViewProjection.mat, 1, GL_FALSE);
        program->setUniformMat4("uInverseModel", AffineInverse(decal.worldTransform).mat, 1, GL_FALSE);
        juce::Vector3D<float> up{ decal.worldTransform.mat[4], decal.worldTransform.mat[5], decal.worldTransform.mat[6] };
        up = up.length() > 1e-6f ? up / up.length() : juce::Vector3D<float>{ 0.0f, 1.0f, 0.0f };
        program->setUniform("uDecalUp", up.x, up.y, up.z);
        program->setUniform("uCameraPos", draw.eyePosition.x, draw.eyePosition.y, draw.eyePosition.z);
        program->setUniform("uSceneDepth", 13);
        program->setUniform("uViewportSize", static_cast<float>(draw.width), static_cast<float>(draw.height));
        program->setUniform("uColour", s.color.x, s.color.y, s.color.z);
        program->setUniform("uOpacity", std::clamp(s.opacity, 0.0f, 1.0f));
        program->setUniform("uRoughness", std::clamp(s.roughness, 0.04f, 1.0f));
        program->setUniform("uBrightness", std::max(0.0f, s.brightness));
        program->setUniform("uCosAngleFade", std::cos(juce::degreesToRadians(std::clamp(s.angleFadeDegrees, 0.0f, 89.0f))));
        program->setUniform("uEdgeFade", std::clamp(s.edgeFade, 0.0f, 0.5f));
        program->setUniform("uRound", s.round ? 1 : 0);
        program->setUniform("uBlend", static_cast<int>(s.blend));
        program->setUniform("uFlipbook", static_cast<float>(std::max(1, s.flipbookColumns)), static_cast<float>(std::max(1, s.flipbookRows)),
                            static_cast<float>(std::max(0, s.frame)));
        if (textured) {
            decal.texture->Bind(12);
            program->setUniform("uTexture", 12);
        }
        switch (s.blend) {
        case scene::Decal::Blend::multiply: glBlendFunc(GL_DST_COLOR, GL_ZERO); break;
        case scene::Decal::Blend::additive: glBlendFunc(GL_ONE, GL_ONE); break;
        case scene::Decal::Blend::lit: glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA); break;
        }
        glDrawArrays(GL_TRIANGLES, 0, 36);
        ++drawn;
    }
    glBindVertexArray(0);
    glActiveTexture(GL_TEXTURE0 + 13);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
    glCullFace(GL_BACK);
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    return drawn;
}

void DecalRenderer::Release()
{
    if (vertexArray_ != 0) glDeleteVertexArrays(1, &vertexArray_);
    vertexArray_ = 0;
    programs_ = {};   // owned by the shader composer
}

} // namespace ce
