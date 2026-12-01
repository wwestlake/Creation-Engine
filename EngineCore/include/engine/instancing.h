#pragma once

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace ce::engine
{
// Instanced drawing groups the repeated objects of a frame so each distinct mesh and material is drawn once with a list of
// transforms, instead of once per object. This header is the pure part: it decides the groups. Drawing them is the renderer's.
//
// What may share a draw is exactly what the draw does not vary by: the same mesh, the same material, the same tint and no
// per-object state the draw would have to set (skinning, per-object material parameter overrides). Draw order inside a frame
// is not otherwise significant for these opaque draws, so a batch is drawn where its first member was.

struct InstanceKey
{
    const void* mesh = nullptr;
    const void* material = nullptr;
    std::uint32_t tint = 0;            // the tint, packed; equal tints share
    [[nodiscard]] bool operator==(const InstanceKey& other) const noexcept { return mesh == other.mesh && material == other.material && tint == other.tint; }
};
struct InstanceKeyHash
{
    [[nodiscard]] std::size_t operator()(const InstanceKey& key) const noexcept
    {
        std::size_t h = reinterpret_cast<std::uintptr_t>(key.mesh) * 0x9E3779B97F4A7C15ull;
        h ^= reinterpret_cast<std::uintptr_t>(key.material) + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
        h ^= key.tint + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
        return h;
    }
};

struct InstanceCandidate
{
    InstanceKey key;
    bool eligible = true;              // false for anything that needs per-object draw state: skinned, per-object parameter overrides, generated surfaces
};

// One draw: the member indices (into the candidate list) drawn together. A batch of one is an ordinary draw.
struct InstanceBatch
{
    InstanceKey key;
    std::vector<std::uint32_t> members;
    bool instanced = false;            // two or more members share the draw
};

// Groups `candidates` into batches in first-appearance order. Ineligible candidates and singletons come out as single-member,
// non-instanced batches in their original position; `minimumInstances` (at least 2) is how many equal candidates make an
// instanced batch.
[[nodiscard]] inline std::vector<InstanceBatch> BuildInstanceBatches(const std::vector<InstanceCandidate>& candidates, std::size_t minimumInstances = 2)
{
    if (minimumInstances < 2) minimumInstances = 2;
    std::unordered_map<InstanceKey, std::vector<std::uint32_t>, InstanceKeyHash> groups;
    groups.reserve(candidates.size());
    for (std::size_t i = 0; i < candidates.size(); ++i)
        if (candidates[i].eligible) groups[candidates[i].key].push_back(static_cast<std::uint32_t>(i));
    std::vector<InstanceBatch> batches;
    batches.reserve(candidates.size());
    std::unordered_map<InstanceKey, bool, InstanceKeyHash> emitted;
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        const auto& c = candidates[i];
        if (c.eligible) {
            auto& members = groups[c.key];
            if (members.size() >= minimumInstances) {
                if (emitted.emplace(c.key, true).second) batches.push_back({c.key, members, true});
                continue;
            }
        }
        batches.push_back({c.key, {static_cast<std::uint32_t>(i)}, false});
    }
    return batches;
}
} // namespace ce::engine
