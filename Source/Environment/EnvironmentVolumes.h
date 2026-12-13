#pragma once

#include <array>
#include <map>
#include <string>
#include <vector>

namespace ce::environment
{
// Environmental volumes (docs/ENVIRONMENT_VOLUMES.md): spaces whose medium changes what the camera sees and the listener hears
// while inside them. Fog banks, smoke, dust and sandstorms, magical air and the water under a water body's surface are all
// volumes; water is not special-cased. Pure data and arithmetic: the scene, the renderer, the audio and FRust feed it.

using Colour = std::array<float, 3>;

// What fills a volume. Extinction is per metre and per colour channel (red fades first under water). Scatter is the colour
// the medium glows with when lit (ambient plus the sun); light shafts are that sun light, shadowed, gathered along the view.
struct Medium {
    Colour extinction{ 0.0f, 0.0f, 0.0f };   // 1/m: how fast light is absorbed and scattered out, per channel
    Colour scatter{ 0.5f, 0.55f, 0.6f };     // colour of the light the medium scatters toward the eye
    float anisotropy = 0.3f;                 // -1..1: forward scattering (bright around the sun) above 0
    float heightFalloff = 0.0f;              // 1/m: density halves every ln2/falloff metres above heightBase; 0 = even
    float heightBase = 0.0f;                 // world y
    float noise = 0.0f;                      // 0..1: drifting variation of density (smoke, dust)
    float noiseScale = 4.0f;                 // metres per noise cell
    std::array<float, 3> wind{ 0.0f, 0.0f, 0.0f };   // m/s: how the noise drifts
    float ambient = 0.0f;                    // extra ambient light inside (glowing, magical air)
    float shafts = 0.0f;                     // 0..1: strength of light shafts (shadowed sun scattered in the medium)
    float caustics = 0.0f;                   // 0..1: rippling light on surfaces below a water surface
    // Weather (docs/WEATHER.md): what falls, and how much of the sky is cloud, where the camera is. A global volume is the
    // world's weather; a box is a local storm, a snowy pass, a clear valley.
    // Below 0 a volume leaves that part of the weather as it is beneath it (a fog bank does not clear the sky).
    float precipitation = -1.0f;             // 0..1
    float snow = -1.0f;                      // 0 rain .. 1 snow
    float clouds = -1.0f;                    // 0..1 cover; dims the sun
    // Audio while the listener is inside.
    float lowpassHz = 20000.0f;
    float gain = 1.0f;
    float reverbWet = 0.0f, reverbRoom = 0.5f;
};

[[nodiscard]] Medium Lerp(const Medium& a, const Medium& b, float t);

// A volume: an axis-aligned box in world space, or global (everywhere). Water volumes are boxes whose top is the surface.
struct Volume {
    std::string id;           // the entity's instance id, or the runtime name for one made through FRust
    std::string name;         // the entity's name (FRust finds volumes by it)
    bool global = false;
    Colour minimum{}, maximum{};
    int priority = 0;         // higher wins where volumes overlap; equal priorities blend by weight
    float blendDistance = 1.0f;   // metres inside the boundary over which the volume fades in
    float transition = 0.5f;      // seconds the look and sound take to ease into or out of this volume
    bool water = false;       // the space under a water body's surface
    float surface = 0.0f;     // water: the surface level
    Medium medium;
};

// The volumes a point is in and their blended medium. Weight is 1 deep inside and falls to 0 at the boundary over
// blendDistance; volumes apply in order of priority, each mixed over the result so far by its weight.
struct Evaluation {
    Medium medium;
    bool inside = false;                 // in any volume at all
    bool underwater = false;
    std::vector<std::string> volumes;    // ids of every volume containing the point (weight above 0)
    std::vector<std::string> names;
    float transition = -1.0f;            // of the highest-priority volume containing the point; -1 when in none
};

[[nodiscard]] float Weight(const Volume& volume, const Colour& point);
[[nodiscard]] Evaluation Evaluate(const std::vector<Volume>& volumes, const Colour& point, const Medium& outside = {});

// Moves a current medium toward a target over transitionSeconds (0 = at once), so crossing a boundary is continuous even
// with a hard edge; and reports which volumes were entered and left since the last update.
class Transition {
public:
    // Eases over the target's transition, or, leaving every volume, the last one's.
    void Update(const Evaluation& target, float deltaSeconds);
    [[nodiscard]] const Medium& Current() const noexcept { return current_; }
    [[nodiscard]] const std::vector<std::string>& Entered() const noexcept { return entered_; }
    [[nodiscard]] const std::vector<std::string>& Left() const noexcept { return left_; }
    [[nodiscard]] const std::vector<std::string>& Inside() const noexcept { return inside_; }
    [[nodiscard]] long long Enters() const noexcept { return enters_; }
    [[nodiscard]] long long Exits() const noexcept { return exits_; }

private:
    Medium current_;
    bool started_ = false;
    float transition_ = 0.5f;
    std::vector<std::string> inside_, entered_, left_;
    long long enters_ = 0, exits_ = 0;
};

// Runtime volumes made, changed and removed by FRust (engine_client_volume_*), by name. A key names a Volume or Medium field
// ("global", "minX".."maxZ", "priority", "blend", "extinctionR", "scatterG", "anisotropy", "heightFalloff", "noise",
// "shafts", "lowpass", ...). False for an unknown key.
bool SetField(Volume& volume, const std::string& key, double value);

// The water presets of docs/ENVIRONMENT_VOLUMES.md, as data a WaterBody's fields can be set to: "clear", "muddy", "deepOcean".
[[nodiscard]] bool WaterPreset(const std::string& name, Medium& medium, Colour& surfaceColour);
} // namespace ce::environment
