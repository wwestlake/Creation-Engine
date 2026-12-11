#pragma once

#include <array>
#include <string>
#include <vector>

namespace ce::audio
{
// Client-side acoustic geometry (docs/AUDIO.md, "Walls"): the level's visible meshes as boxes, built on the client from what it
// already draws. No server collision is needed. A sound is blocked by every box that the straight line from emitter to
// listener crosses, where neither end is inside the box. That rule keeps the room around both of them, the emitter's own
// object and the floor out of the count. Each box lets through its material's share of the sound. Audio Zones still apply on
// top.
struct AcousticBox
{
    std::array<float, 12> toLocal{};   // world -> box space, rows of a 3x4 affine
    std::array<float, 3> minimum{}, maximum{};
    float transmission = 0.3f;         // 0 = blocks everything, 1 = lets everything through
};

struct Obstruction
{
    float transmission = 1.0f;         // product over the blockers, floored at minimumTransmission
    int blockers = 0;
    float gain = 1.0f;
    float lowpassHz = 20000.0f;
};

class AcousticGeometry final
{
public:
    static constexpr float minimumTransmission = 0.05f;
    // Pieces smaller than this along every axis (cups, books, small props) do not block sound.
    static constexpr float minimumBlockerSize = 0.5f;

    void Clear() { boxes_.clear(); }
    // A box from mesh-space bounds and the world matrix that places them (16 floats, column-major, as the renderer's model
    // matrix). False, and nothing added, for a small or degenerate box.
    bool Add(const float* world, const std::array<float, 3>& minimum, const std::array<float, 3>& maximum, float transmission);
    [[nodiscard]] Obstruction Between(const std::array<float, 3>& emitter, const std::array<float, 3>& listener) const;
    [[nodiscard]] std::size_t Size() const noexcept { return boxes_.size(); }

private:
    std::vector<AcousticBox> boxes_;
};

// How much sound a physical material (ColliderComponent::material: wood, stone, metal, glass, ...) lets through.
// Unknown or empty = "default".
[[nodiscard]] float AcousticTransmission(const std::string& material);
} // namespace ce::audio
