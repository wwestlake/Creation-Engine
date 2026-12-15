#pragma once

#include "GameplayProtocol.h"
#include "SpatialWorld.h"
#include "DeveloperApi/DeveloperApi.h"
#include "GameData/GameDataHost.h"
#include <juce_data_structures/juce_data_structures.h>
#include <map>
#include <set>
#include <vector>

namespace ce::gameplay
{
struct StoreSettings {
    juce::String worldId;
    juce::String provider = "memory";
    juce::String directory;
    int checkpointTicks = 30;
    // Game-defined runtime databases of this world: part of the same native session and checkpoint transaction.
    std::shared_ptr<gamedata::RuntimeGameData> gameData;
};

struct PlayerState {
    juce::String entityId;
    juce::String slotId;
};

// A keyed typed array a game stores through engine_gameplay_write_floats / _ints / _text: elements as raw little-endian bytes.
struct StoredArray {
    enum Kind : std::int64_t { floats = 0, ints = 1, text = 2 };
    std::int64_t kind = floats;
    std::vector<std::uint8_t> bytes;
    [[nodiscard]] std::size_t ElementSize() const noexcept { return kind == floats ? sizeof(float) : kind == ints ? sizeof(std::int64_t) : sizeof(std::uint8_t); }
    [[nodiscard]] std::size_t Count() const noexcept { return bytes.size() / ElementSize(); }
};

// Limits on keyed arrays. Rows per checkpoint share the checkpoint transaction with the world, scene, players and
// regions; what does not fit waits for the next checkpoint.
inline constexpr std::size_t maximumKeyedArrays = 4096;
inline constexpr std::size_t maximumKeyedElements = std::size_t{1} << 20;
inline constexpr std::size_t maximumKeyedBytes = std::size_t{256} << 20;
inline constexpr std::size_t keyedRowsPerCheckpoint = 1024;
inline constexpr std::size_t keyedBytesPerCheckpoint = std::size_t{32} << 20;

struct Checkpoint {
    juce::String game;
    juce::String scene;
    std::uint64_t tick = 0;
    juce::ValueTree state;
    std::map<juce::String, PlayerState> players;
    std::map<juce::String, std::int64_t> application;
    RegionDocuments regions;
    // Restore fills `keyed` with every stored array. Commit writes `keyed` (the arrays that changed) and erases `erased`.
    std::map<juce::String, StoredArray> keyed;
    std::set<juce::String> erased;
};

class GameplayStore final
{
public:
    explicit GameplayStore(StoreSettings settings);
    bool Open(juce::String& error);
    bool Restore(Checkpoint& checkpoint, juce::String& error);
    bool ReadScene(const juce::String& scene, juce::ValueTree& state, juce::String& error) const;
    bool ReadRegion(const juce::String& scene, Region region, juce::ValueTree& state, juce::String& error) const;
    bool Commit(const Checkpoint& checkpoint, juce::String& error);

    [[nodiscard]] const StoreSettings& Settings() const noexcept { return settings_; }
    [[nodiscard]] std::uint64_t Revision() const noexcept { return revision_; }
    [[nodiscard]] developer::PersistenceMount InspectableMount() const;

private:
    bool ReadSceneRecord(const juce::String& id, juce::ValueTree& state, juce::String& error) const;
    bool PrepareGameDataSession(juce::String& error);
    StoreSettings settings_;
    std::shared_ptr<persistence::StorageProvider> provider_;
    std::shared_ptr<persistence::Session> session_;
    std::uint64_t revision_ = 0;
    std::string sessionId_;
};
} // namespace ce::gameplay
