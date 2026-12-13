// Implausible-behaviour hook (Source/Gameplay/Integrity.h, docs/AUTHORITATIVE_GAMEPLAY.md): scoring, decay, the removal limit,
// the pending queue the game is told about, flags raised while the game handles an incident, and the memory bounds.
#include "Gameplay/Integrity.h"

#include <cmath>
#include <iostream>

namespace
{
int failures = 0;
void Check(bool ok, const char* what)
{
    if (!ok) { ++failures; std::cerr << "FAIL: " << what << std::endl; }
}
bool Near(double a, double b) { return std::abs(a - b) < 1e-6; }
}

int main()
{
    using namespace ce::gameplay;
    {
        IntegrityMonitor monitor({100.0, 5.0});
        Check(Near(monitor.Record("alice", "request_out_of_reach", 2, "open door", 10, 0.0), 2.0), "first incident scores its weight");
        Check(Near(monitor.Record("alice", "input_invalid", 10, "", 11, 1.0), 10.0), "score decays 5 per second before adding");
        Check(Near(monitor.Score("alice", 2.0), 5.0), "score keeps decaying");
        Check(Near(monitor.Score("alice", 60.0), 0.0), "score never goes below zero");
        Check(Near(monitor.Score("bob", 0.0), 0.0), "unknown player has no score");
        const auto pending = monitor.TakePending();
        Check(pending.size() == 2 && pending[0].kind == "request_out_of_reach" && pending[1].weight == 10, "pending incidents in order");
        Check(monitor.TakePending().empty(), "pending is taken once");
    }
    {
        IntegrityMonitor monitor({100.0, 0.0});
        for (int i = 0; i < 9; ++i) monitor.Record("cheater", "message_flood", 10, "", i, 0.0);
        Check(!monitor.OverLimit("cheater", 0.0), "below the limit");
        monitor.Record("cheater", "message_flood", 10, "", 9, 0.0);
        Check(monitor.OverLimit("cheater", 0.0), "at the limit");
        Check(Near(monitor.Record("cheater", "huge", 5000, "", 10, 0.0), 100.0 + IntegrityMonitor::maximumWeight), "weight clamped");
        Check(Near(monitor.Record("cheater", "negative", -50, "", 11, 0.0), 1100.0), "negative weight is zero");
        monitor.NoteRemoved("cheater", "implausible_behaviour", 0.0);
        const auto report = monitor.Report(0.0);
        Check(static_cast<int>(report["removals"]) == 1, "removal counted");
        const auto players = report["players"];
        Check(players.size() == 1 && players[0]["removed"].toString() == "implausible_behaviour", "removal reason reported");
        Check(static_cast<int>(players[0]["kinds"]["message_flood"]) == 10, "kind counted");
        Check(players[0]["recent"].size() == static_cast<int>(IntegrityMonitor::maximumRecent), "recent incidents bounded");
    }
    {
        IntegrityMonitor monitor({0.0, 0.0});
        monitor.Record("p", "k", 1000, "", 0, 0.0);
        Check(!monitor.OverLimit("p", 0.0), "limit 0 never removes");
        monitor.Record("p", "game.during_hook", 1, "", 1, 0.0, false);
        Check(monitor.TakePending().size() == 1, "a flag raised during on_implausible is recorded but not queued");
        Check(Near(monitor.Score("p", 0.0), 1001.0), "and it still scores");
        monitor.Record("", "malformed", 25, "", 2, 0.0);
        Check(static_cast<int>(monitor.Report(0.0)["unadmitted"]) == 1 && monitor.Players() == 1, "unadmitted connection counted, not scored");
    }
    {
        IntegrityMonitor monitor;
        for (int i = 0; i < 2000; ++i)
            monitor.Record("player" + juce::String(i), "k", 1, juce::String::repeatedString("x", 500), static_cast<std::uint64_t>(i), i);
        Check(monitor.Players() == IntegrityMonitor::maximumPlayers, "player records bounded");
        Check(monitor.TakePending().size() == IntegrityMonitor::maximumPending, "pending queue bounded");
        const auto report = monitor.Report(2000.0);
        Check(static_cast<int>(report["evicted"]) == 2000 - static_cast<int>(IntegrityMonitor::maximumPlayers), "evictions counted");
        Check(static_cast<int>(report["droppedPending"]) == 2000 - static_cast<int>(IntegrityMonitor::maximumPending), "dropped counted");
        Check(report["players"][0]["recent"][0]["detail"].toString().length() == 160, "detail truncated");
        Check(report["players"][0]["player"].toString().startsWith("player"), "newest records kept");
    }
    std::cout << (failures == 0 ? "IntegritySmoke: all checks passed" : "IntegritySmoke: FAILED") << std::endl;
    return failures == 0 ? 0 : 1;
}
