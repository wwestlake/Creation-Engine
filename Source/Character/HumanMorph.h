#pragma once

#include <array>

namespace ce::character
{
inline constexpr float kMinimumBodyHeightScale = 0.75f;
// The source coordinates of the built-in MakeHuman meshes are Z-up, with their faces toward -Y.
// Span zero disables the shader path. All parts of one avatar share the same unscaled bounds.
struct HumanMorph
{
    std::array<float, 4> basis{};     // height span, minimum Z, hair flag, hair style
    std::array<float, 4> body{};      // mass, muscle, leg proportion, frame
    std::array<float, 4> face{};      // jaw, nose, chin, head preset
};
struct HumanMorphBasis
{
    float span{};
    float bottom{};
};
} // namespace ce::character
