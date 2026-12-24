#pragma once

#include "Render/Vegetation.h"

#include <juce_core/juce_core.h>

#include <cstdint>
#include <deque>
#include <memory>
#include <map>
#include <optional>
#include <set>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ce::gameplay
{
// Stable identity and authoritative per-instance state for the copies a scene::Vegetation entity scatters
// (docs/VEGETATION.md, "Instance identity and state"). The scatter is deterministic from the entity's settings, so copy
// number `index` of entity `E` is the same tree on every machine and across restarts for as long as the settings that shape
// the scatter do not change; the pair (entity instance id, index) is its identity. The settings are summarised by a
// fingerprint, and state recorded under another fingerprint is dropped, because that index would name a different tree.
//
// What is stored is only what differs from "intact": a sparse map from index to a game-defined state byte (1 felled,
// 2 harvested ... the engine gives no state any meaning beyond 0 = intact). Memory is therefore bounded by the number of
// modified copies, which is bounded by the scatter's own cap and by the world-wide limits below, never by forest size.
constexpr std::size_t maximumVegetationEntities = 256;
constexpr std::size_t maximumModifiedPerEntity = 20000;     // the scatter's own cap (Vegetation::count)
constexpr std::size_t maximumModifiedInWorld = 262144;
constexpr std::size_t vegetationChangeLog = 512;            // changes kept per entity to serve a delta
constexpr std::size_t vegetationChangesPerMessage = 2048;   // changes in one replication message (about 16 KiB of text)

// Summarises everything that decides which copy is where: change one and the identities no longer mean the same trees.
[[nodiscard]] std::uint64_t VegetationFingerprint(const render::VegetationSettings& settings);

// The changes a client needs to reach `revision`: from its last known revision, or (full) everything.
struct VegetationDelta {
    juce::String entity;
    std::uint64_t fingerprint = 0;
    std::uint32_t count = 0;
    std::uint64_t revision = 0;
    bool full = false;
    std::vector<std::pair<std::uint32_t, std::uint8_t>> changes;
};

class VegetationWorld
{
public:
    enum class Result { changed, unchanged, refused };

    // Declares the entity's scatter. State kept under a different fingerprint is discarded (and counted as dropped).
    // False when the world already holds the maximum number of entities.
    bool Declare(const juce::String& entity, std::uint64_t fingerprint, std::uint32_t count);
    [[nodiscard]] bool Declared(const juce::String& entity) const;
    [[nodiscard]] std::uint32_t Count(const juce::String& entity) const;
    void Forget(const juce::String& entity);

    // 0 = intact. An unknown entity or an index outside the scatter reads as intact.
    [[nodiscard]] std::uint8_t State(const juce::String& entity, std::uint32_t index) const;
    // Idempotent: setting the state a copy already has changes nothing and reports `unchanged`, so a game can grant a yield
    // exactly when this returns `changed`. `refused`: undeclared entity, index outside the scatter, or a limit reached.
    Result Set(const juce::String& entity, std::uint32_t index, std::uint8_t state);

    [[nodiscard]] std::size_t Modified(const juce::String& entity) const;
    [[nodiscard]] std::size_t TotalModified() const noexcept { return total_; }
    [[nodiscard]] std::uint64_t Revision(const juce::String& entity) const;
    [[nodiscard]] std::uint64_t Fingerprint(const juce::String& entity) const;
    [[nodiscard]] std::vector<juce::String> Entities() const;
    [[nodiscard]] std::size_t LogSize(const juce::String& entity) const;   // changes kept to serve deltas (bounded)
    [[nodiscard]] std::uint64_t Refused() const noexcept { return refused_; }
    [[nodiscard]] std::uint64_t Dropped() const noexcept { return dropped_; }
    // Modified copies of one entity in index order (for tests and diagnostics).
    [[nodiscard]] std::vector<std::pair<std::uint32_t, std::uint8_t>> Entries(const juce::String& entity) const;

    // Replication. Since: what a viewer at `revision` (0 = knows nothing) must apply; nullopt when it is already current.
    [[nodiscard]] std::optional<VegetationDelta> Since(const juce::String& entity, std::uint64_t revision) const;
    // The viewer's side: applies a delta. False when it is malformed or refused (a full one replaces, a partial one adds).
    bool Apply(const VegetationDelta& delta);

    // Persistence: a text document per entity, and its inverse. Load accepts an entity not declared yet and keeps its state
    // until the scene declares it (Declare then keeps or drops it by fingerprint).
    [[nodiscard]] juce::var Document(const juce::String& entity) const;
    bool Load(const juce::String& entity, const juce::var& document, juce::String& error);
    // Entities changed since the last call, for the checkpoint to store.
    [[nodiscard]] std::set<juce::String> TakeDirty();

    // Wire form of a delta, and back. Pieces of at most vegetationChangesPerMessage changes.
    [[nodiscard]] static std::vector<juce::var> ToWire(const VegetationDelta& delta);
    [[nodiscard]] static std::optional<VegetationDelta> FromWire(const juce::var& wire);

    // For a viewer that mirrors the state (the renderer): a token that changes whenever any entity's state does, and the
    // state of every entity with some, shared and immutable.
    [[nodiscard]] std::uint64_t ChangeToken() const;
    [[nodiscard]] std::map<juce::String, std::shared_ptr<const render::VegetationStates>> Snapshot() const;

    void Clear();

private:
    struct Field {
        std::uint64_t fingerprint = 0;
        std::uint32_t count = 0;
        bool declared = false;
        std::uint64_t revision = 0;
        std::uint64_t logFloor = 0;   // the oldest revision the log can serve from (a viewer older than this gets everything)
        std::unordered_map<std::uint32_t, std::uint8_t> states;
        std::deque<std::pair<std::uint64_t, std::pair<std::uint32_t, std::uint8_t>>> log;   // revision, (index, state)
    };
    std::map<juce::String, Field> fields_;
    std::set<juce::String> dirty_;
    std::size_t total_ = 0;
    std::uint64_t refused_ = 0, dropped_ = 0;
};
} // namespace ce::gameplay
