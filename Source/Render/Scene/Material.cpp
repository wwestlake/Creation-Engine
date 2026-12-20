#include "Render/Scene/Material.h"

namespace ce {

juce::OpenGLShaderProgram* Material::Resolve(ShaderComposer& composer, const juce::OpenGLContext& context, bool skinned) {
    auto& variant = variants_[skinned ? 1 : 0];
    std::vector<juce::String> defines;
    if (skinned) defines.push_back("USE_SKINNING");
    if (compiledMaterialSource.isNotEmpty()) {
        if (variant.resolved && compiledMaterialSource == variant.materialSource && variant.generation == composer.Generation()) {
            composer.Touch(variant.program);
            return variant.program;
        }
        variant.program = composer.GetProgram(context, "programs/material_host.vert", "programs/material_host.frag",
                                              defines, compiledMaterialSource);
        variant.materialSource = compiledMaterialSource;
        variant.generation = composer.Generation();
        variant.resolved = true;
        return variant.program;
    }

    const bool hasTexture = albedoTexture != nullptr && albedoTexture->IsValid();
    if (variant.resolved && variant.materialSource.isEmpty() && hasTexture == variant.hadTexture) return variant.program;
    if (hasTexture) defines.push_back("USE_ALBEDO_TEXTURE");
    variant.program = composer.GetProgram(context, vertexEntry, fragmentEntry, defines);
    variant.hadTexture = hasTexture;
    variant.materialSource.clear();
    variant.resolved = true;
    return variant.program;
}

void Material::ApplyUniforms(juce::OpenGLShaderProgram& program, juce::Vector3D<float> tint) const {
    // A compiled material graph's EvaluateMaterial computes
    // albedo/metallic/roughness internally -- nothing to set here for
    // that path (its own parameter/texture uniforms, once graphs use
    // them, are a Stage 2 concern -- see docs/MATERIAL_SYSTEM_PLAN.md).
    // Transparency applies to both paths: the host shaders compute alpha themselves.
    program.setUniform("uOpacity", blendMode == BlendMode::opaque || blendMode == BlendMode::masked ? 1.0f : juce::jlimit(0.0f, 1.0f, opacity));
    program.setUniform("uAlphaCutoff", blendMode == BlendMode::masked ? juce::jlimit(0.0f, 1.0f, alphaCutoff) : -1.0f);
    if (compiledMaterialSource.isNotEmpty()) {
        return;
    }

    program.setUniform("uAlbedo", albedo.x * tint.x, albedo.y * tint.y, albedo.z * tint.z);
    program.setUniform("uMetallic", metallic);
    program.setUniform("uRoughness", roughness);

    if (albedoTexture != nullptr && albedoTexture->IsValid()) {
        albedoTexture->Bind(0);
        program.setUniform("uAlbedoTexture", 0);
    }
}

} // namespace ce
