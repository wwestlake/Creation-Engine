#pragma once

#include <juce_core/juce_core.h>

#include <cstdint>
#include <deque>
#include <map>
#include <vector>

namespace ce::gameplay
{
// Implausible-behaviour hook (anti-cheat, O-2.2-f). The authority already refuses what a client may not do; this keeps a record
// of who keeps trying. Each refusal of a connected player (and each flag a server plugin raises for a game rule) is an incident
// with a weight. A player's suspicion score is the sum of weights, decaying over time. Incidents are handed to the game
// (on_implausible) and, when a remote player's score reaches the limit, the session removes that player.
// Memory is bounded: at most `maximumPlayers` records, `maximumRecent` incidents each, `maximumPending` queued for the game.
struct IntegrityPolicy {
    double limit = 100.0;          // a remote player at or above this score is removed; 0 disables removal
    double decayPerSecond = 5.0;   // the score falls by this much each second
};

struct Incident {
    std::uint64_t tick = 0;
    juce::String player, kind, detail;
    int weight = 0;
    double score = 0.0;            // the player's score after this incident
};

class IntegrityMonitor final
{
public:
    static constexpr std::size_t maximumPlayers = 256, maximumRecent = 8, maximumPending = 256;
    static constexpr int maximumWeight = 1000;

    explicit IntegrityMonitor(IntegrityPolicy policy = {}) : policy_(policy) {}

    // Records an incident at `now` (seconds, any monotonic origin). Returns the player's new score. An empty player is an
    // unadmitted connection: counted, not scored. Weight is clamped to 0..maximumWeight; kind and detail are truncated.
    // `notify` false records it without queueing it for the game (a flag raised while the game handles an incident).
    double Record(const juce::String& player, const juce::String& kind, int weight, const juce::String& detail,
                  std::uint64_t tick, double now, bool notify = true);
    [[nodiscard]] double Score(const juce::String& player, double now) const;
    [[nodiscard]] bool OverLimit(const juce::String& player, double now) const;
    // The incidents recorded since the last call, oldest first (at most maximumPending; older ones are dropped and counted).
    std::vector<Incident> TakePending();
    // Notes that the session removed a player, and why ("implausible_behaviour" or a game's reason).
    void NoteRemoved(const juce::String& player, const juce::String& reason, double now);
    [[nodiscard]] const IntegrityPolicy& Policy() const noexcept { return policy_; }
    [[nodiscard]] std::size_t Players() const noexcept { return players_.size(); }
    [[nodiscard]] juce::var Report(double now) const;

private:
    struct Record_ {
        double score = 0.0, peak = 0.0, updated = 0.0, last = 0.0;
        std::uint64_t incidents = 0;
        std::map<juce::String, std::uint64_t> kinds;
        std::deque<Incident> recent;
        juce::String removed;
    };
    static double Decayed(const Record_& record, double rate, double now);

    IntegrityPolicy policy_;
    std::map<juce::String, Record_> players_;
    std::deque<Incident> pending_;
    std::uint64_t total_ = 0, anonymous_ = 0, droppedPending_ = 0, evicted_ = 0, removals_ = 0;
};
} // namespace ce::gameplay
