#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>


namespace ce::water
{
// Water, first step of the hydrology contracts (docs/WATER.md; D:\0000-VRGame\notes\Planetary_Hydrology_Architecture_2026-12-01.md
// section 10.6): oceans and still lakes only, but through the contracts that later representations (drainage graph, shallow
// water, cells, particles) also use:
//   (a) authoritative state: a lake's volume (m^3), persisted on its WaterBody; an ocean is a level surface with no ledger;
//   (b) volume exchange: every transfer is an Exchange (source, sink, volume, tick) applied to the Ledger, which conserves;
//   (c) the WaterSampler query below;
//   (d) the level surface: an ocean's level is its entity height; a lake's comes from its volume through LakeLevel;
//   (e) persistence: the volume is saved with the scene (keyed by the entity's instance id).

struct Body {
    std::string id;                   // the entity's instance id (or entity number)
    bool ocean = false;
    float centreX = 0, centreZ = 0;   // world
    float halfX = 10, halfZ = 10;     // lake basin, or an ocean's drawn extent (an ocean samples everywhere)
    float bottom = 0;                 // lake basin floor (world y); oceans are bottomless
    float top = 0;                    // lake basin rim (world y); level never rises above it
    float level = 0;                  // the surface (world y)
    float volume = 0;                 // m^3, lakes
    float buoyancy = 1.0f, drag = 0.5f;
    std::array<float, 3> colour{ 0.05f, 0.25f, 0.3f };
    float opacity = 0.75f;
    float waveHeight = 0.08f, waveLength = 6.0f, waveSpeed = 1.2f;
};

struct Sample {
    bool inWater = false;
    float surface = 0;    // level of the body the point is in (or above)
    float depth = 0;      // how far below the surface the point is (negative above it)
    int body = -1;        // index into the bodies the sampler was built from
    std::array<float, 3> current{ 0, 0, 0 };   // still water today
};

// The level a lake with this volume stands at: its basin is a box (floor area halfX*2 by halfZ*2), capped at the rim.
[[nodiscard]] float LakeLevel(float bottom, float top, float halfX, float halfZ, float volume);

class WaterSampler final {
public:
    void SetBodies(std::vector<Body> bodies) { bodies_ = std::move(bodies); }
    // The deepest body the point is in; otherwise the body it stands above (inWater false), if any.
    [[nodiscard]] Sample At(float x, float y, float z) const;
    [[nodiscard]] const std::vector<Body>& Bodies() const noexcept { return bodies_; }

private:
    std::vector<Body> bodies_;
};

struct Exchange {
    std::string source, sink;   // body ids; an empty source or sink is outside the ledger (rain, a spring, evaporation)
    double volume = 0;          // m^3, positive
    std::int64_t tick = 0;
};

// Volume per body. Apply moves volume and refuses (changing nothing) an exchange that would take more than the source holds.
class Ledger final {
public:
    void Set(const std::string& body, double volume) { volumes_[body] = volume; }
    [[nodiscard]] double Volume(const std::string& body) const;
    bool Apply(const Exchange& exchange);
    [[nodiscard]] double Total() const;   // conserved by any exchange whose source and sink are both bodies
    [[nodiscard]] double External() const noexcept { return external_; }   // net volume added from outside the ledger

private:
    std::map<std::string, double> volumes_;
    double external_ = 0;
};

// How a body of this physical material (ColliderComponent::material) floats: 1 neutral, above 1 floats, below 1 sinks.
[[nodiscard]] float MaterialBuoyancy(const std::string& material);
} // namespace ce::water
