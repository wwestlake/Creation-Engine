#pragma once

#include <cstddef>
#include <cstdint>
#include <list>
#include <map>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

// Data-driven body morphs (docs/PLAYER_BODY.md §4a): a catalogue of named modifiers over sparse vertex-delta targets,
// for any number of body controls instead of the fixed shader sliders. Generic: it knows nothing about a game, a species
// or a mesh; targets are indexed deltas on whatever rest mesh the caller supplies. A modifier has a range and a neutral
// value; moving it past neutral blends its `positive` target in, moving it below neutral blends its `negative` target
// in, linearly with the distance covered. Profiles are bounded and validated so they can be replicated by value.
namespace ce::character
{
struct MorphTarget
{
    std::string id;
    std::vector<std::uint32_t> index; // rest-mesh vertex of each delta
    std::vector<float> delta;         // x, y, z per entry: index.size() * 3 floats
};

struct MorphModifier
{
    std::string id;
    float minimum = 0.0f, neutral = 0.5f, maximum = 1.0f;
    std::string positive; // target id, may be empty
    std::string negative; // target id, may be empty
};

// A saved body: modifier id to value. Unknown ids are dropped and values clamped by MorphCatalogue::Normalize.
struct MorphProfile
{
    std::map<std::string, float> values;
};

// A joint that follows the body: its position is the mean of rest-mesh vertices (MakeHuman-style landmarks).
struct MorphLandmark
{
    std::string joint;
    std::vector<std::uint32_t> vertices;
};

class MorphCatalogue
{
public:
    static constexpr std::size_t kMaximumProfileEntries = 256;
    static constexpr std::size_t kMaximumTargets = 4096;

    // False (and nothing added) for an empty or duplicate id, a mismatched or non-finite delta, or a full catalogue.
    bool AddTarget(MorphTarget target);
    // False for an empty or duplicate id, a range that is not minimum <= neutral <= maximum, or an unknown target id.
    bool AddModifier(MorphModifier modifier);

    // Which body part this catalogue's targets index: a part whose node name contains this text (case ignored) is morphed
    // with it. Empty: the catalogue matches no part.
    void SetPart(std::string part) { part_ = std::move(part); }
    [[nodiscard]] const std::string& Part() const noexcept { return part_; }
    // Joints that follow this part's morphed vertices. False for an empty joint name or a landmark with no vertices.
    bool AddLandmark(MorphLandmark landmark);
    [[nodiscard]] const std::vector<MorphLandmark>& Landmarks() const noexcept { return landmarks_; }

    [[nodiscard]] std::size_t TargetCount() const noexcept { return targets_.size(); }
    [[nodiscard]] std::size_t ModifierCount() const noexcept { return modifiers_.size(); }
    [[nodiscard]] const MorphModifier* FindModifier(const std::string& id) const;
    // Stable across runs: hashes target and modifier content, so a cache or a replicated profile can name its catalogue.
    [[nodiscard]] std::uint64_t Identity() const;

    // Clamps every value into its modifier's range and drops unknown ids and entries beyond the profile limit.
    // Returns how many entries were dropped or changed.
    int Normalize(MorphProfile& profile) const;
    // Hash of the normalized profile with the catalogue identity: the cache key and the replicated appearance identity.
    [[nodiscard]] std::uint64_t ProfileKey(const MorphProfile& profile) const;

    // `rest` is vertexCount * 3 floats. `out` receives the morphed vertices (resized to match). Deltas that name a vertex
    // beyond vertexCount are skipped; the count of skipped deltas is returned.
    std::size_t Apply(const MorphProfile& profile, const float* rest, std::size_t vertexCount, std::vector<float>& out) const;
    // The mean position of a landmark's vertices in `vertices` (vertexCount * 3 floats); false when it names none valid.
    static bool LandmarkPosition(const MorphLandmark& landmark, const float* vertices, std::size_t vertexCount, float out[3]);

private:
    std::vector<MorphTarget> targets_;
    std::vector<MorphModifier> modifiers_;
    std::vector<MorphLandmark> landmarks_;
    std::string part_;
    std::map<std::string, std::size_t> targetByName_, modifierByName_;
};

// A profile as replicated text: "id=value,id=value" with ids of letters, digits and "_.-" (at most 64 characters), finite
// values, at most MorphCatalogue::kMaximumProfileEntries entries and 8192 characters. False (and `profile` unchanged)
// for anything else. Format writes the same text in id order.
bool ParseProfileText(const std::string& text, MorphProfile& profile);
[[nodiscard]] std::string FormatProfileText(const MorphProfile& profile);

// Morphed meshes by profile key, bounded: the least recently used entry goes when `capacity` entries are held, so a
// session that cycles through many appearances holds at most capacity meshes.
class MorphMeshCache
{
public:
    explicit MorphMeshCache(std::size_t capacity = 16) : capacity_(capacity == 0 ? 1 : capacity) {}
    // The cached vertices for `key`, or nullptr. Marks the entry used.
    const std::vector<float>* Find(std::uint64_t key);
    void Store(std::uint64_t key, std::vector<float> vertices);
    [[nodiscard]] std::size_t Size() const noexcept { return entries_.size(); }

private:
    struct Entry { std::vector<float> vertices; std::list<std::uint64_t>::iterator used; };
    std::size_t capacity_;
    std::list<std::uint64_t> order_;
    std::unordered_map<std::uint64_t, Entry> entries_;
};
} // namespace ce::character
