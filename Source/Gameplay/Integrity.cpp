#include "Integrity.h"

#include <algorithm>
#include <cmath>

namespace ce::gameplay
{
namespace
{
juce::String Clip(const juce::String& text, int length) { return text.substring(0, length); }
juce::var Rounded(double value) { return std::round(value * 10.0) / 10.0; }
}

double IntegrityMonitor::Decayed(const Record_& record, double rate, double now)
{
    const auto elapsed = std::max(0.0, now - record.updated);
    return std::max(0.0, record.score - rate * elapsed);
}

double IntegrityMonitor::Record(const juce::String& player, const juce::String& kind, int weight, const juce::String& detail,
                                std::uint64_t tick, double now, bool notify)
{
    ++total_;
    if (player.isEmpty()) { ++anonymous_; return 0.0; }
    if (!players_.contains(player) && players_.size() >= maximumPlayers) {
        // Forget the record that has been quiet longest (and is not over the limit) to make room.
        auto oldest = players_.end();
        for (auto it = players_.begin(); it != players_.end(); ++it)
            if (oldest == players_.end() || it->second.last < oldest->second.last) oldest = it;
        if (oldest != players_.end()) { players_.erase(oldest); ++evicted_; }
    }
    auto& record = players_[player];
    const int clamped = std::clamp(weight, 0, maximumWeight);
    record.score = Decayed(record, policy_.decayPerSecond, now) + clamped;
    record.updated = record.last = now;
    record.peak = std::max(record.peak, record.score);
    ++record.incidents;
    const auto name = Clip(kind, 48);
    if (record.kinds.size() < 32 || record.kinds.contains(name)) ++record.kinds[name];
    Incident incident{tick, player, name, Clip(detail, 160), clamped, record.score};
    record.recent.push_back(incident);
    while (record.recent.size() > maximumRecent) record.recent.pop_front();
    if (notify) pending_.push_back(std::move(incident));
    while (pending_.size() > maximumPending) { pending_.pop_front(); ++droppedPending_; }
    return record.score;
}

double IntegrityMonitor::Score(const juce::String& player, double now) const
{
    const auto found = players_.find(player);
    return found == players_.end() ? 0.0 : Decayed(found->second, policy_.decayPerSecond, now);
}

bool IntegrityMonitor::OverLimit(const juce::String& player, double now) const
{
    return policy_.limit > 0.0 && Score(player, now) >= policy_.limit;
}

std::vector<Incident> IntegrityMonitor::TakePending()
{
    std::vector<Incident> taken(pending_.begin(), pending_.end());
    pending_.clear();
    return taken;
}

void IntegrityMonitor::NoteRemoved(const juce::String& player, const juce::String& reason, double now)
{
    ++removals_;
    auto& record = players_[player];
    record.removed = Clip(reason, 64);
    record.last = now;
}

juce::var IntegrityMonitor::Report(double now) const
{
    auto* root = new juce::DynamicObject();
    root->setProperty("limit", policy_.limit);
    root->setProperty("decayPerSecond", policy_.decayPerSecond);
    root->setProperty("incidents", static_cast<juce::int64>(total_));
    root->setProperty("unadmitted", static_cast<juce::int64>(anonymous_));
    root->setProperty("removals", static_cast<juce::int64>(removals_));
    root->setProperty("droppedPending", static_cast<juce::int64>(droppedPending_));
    root->setProperty("evicted", static_cast<juce::int64>(evicted_));
    juce::Array<juce::var> list;
    for (const auto& [id, record] : players_) {
        auto* entry = new juce::DynamicObject();
        entry->setProperty("player", id);
        entry->setProperty("score", Rounded(Decayed(record, policy_.decayPerSecond, now)));
        entry->setProperty("peak", Rounded(record.peak));
        entry->setProperty("incidents", static_cast<juce::int64>(record.incidents));
        entry->setProperty("removed", record.removed);
        auto* kinds = new juce::DynamicObject();
        for (const auto& [kind, count] : record.kinds) kinds->setProperty(kind, static_cast<juce::int64>(count));
        entry->setProperty("kinds", juce::var(kinds));
        juce::Array<juce::var> recent;
        for (const auto& incident : record.recent) {
            auto* item = new juce::DynamicObject();
            item->setProperty("tick", static_cast<juce::int64>(incident.tick));
            item->setProperty("kind", incident.kind);
            item->setProperty("weight", incident.weight);
            item->setProperty("detail", incident.detail);
            item->setProperty("score", Rounded(incident.score));
            recent.add(juce::var(item));
        }
        entry->setProperty("recent", recent);
        list.add(juce::var(entry));
    }
    root->setProperty("players", list);
    return juce::var(root);
}
} // namespace ce::gameplay
